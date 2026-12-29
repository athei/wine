/*
 * mach semaphore-based synchronization objects
 *
 * Copyright (C) 2018 Zebediah Figura
 * Copyright (C) 2023 Marc-Aurel Zent
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA
 */

#if 0
#pragma makedep unix
#endif

#ifdef __APPLE__

#include "config.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#ifdef HAVE_SYS_STAT_H
# include <sys/stat.h>
#endif
#include <mach/mach_init.h>
#include <mach/mach_port.h>
#include <mach/mach_vm.h>
#include <mach/vm_page_size.h>
#include <mach/message.h>
#include <mach/port.h>
#include <mach/task.h>
#include <mach/semaphore.h>
#include <mach/mach_error.h>
#include <servers/bootstrap.h>
#include <os/lock.h>
#include <AvailabilityMacros.h>
#include <dlfcn.h>
#include <time.h>
#include <unistd.h>

#include "ntstatus.h"
#include "windef.h"
#include "winternl.h"
#include "wine/debug.h"
#include "wine/server.h"

#include "unix_private.h"
#include "msync.h"

WINE_DEFAULT_DEBUG_CHANNEL(sync);

/* the end of a wait, in 100 ns units; a relative timeout counts on the
 * monotonic clock, as with ntsync, an absolute one on the system time */
struct deadline
{
    ULONGLONG end;
    BOOL      monotonic;
};

static ULONGLONG deadline_now( BOOL monotonic )
{
    LARGE_INTEGER now;

    if (monotonic)
    {
        struct timespec ts;

        clock_gettime( CLOCK_MONOTONIC, &ts );
        return (ULONGLONG)ts.tv_sec * 10000000 + ts.tv_nsec / 100;
    }
    NtQuerySystemTime( &now );
    return now.QuadPart;
}

/* the time left, limited so that it can be converted to ns */
static LONGLONG update_timeout( const struct deadline *deadline )
{
    LONGLONG timeleft = deadline->end - deadline_now( deadline->monotonic );

    if (timeleft < 0) timeleft = 0;
    return min( timeleft, MAXLONGLONG / 100 );
}

#define UL_COMPARE_AND_WAIT_SHARED  0x3
/* compares 64 bits; used for every wait on and wake of an event, since the
 * kernel fails a wake with EDOM whose operation differs from the waiters' */
#define UL_COMPARE_AND_WAIT64_SHARED 0x6
#define ULF_WAKE_ALL                0x00000100
#define ULF_NO_ERRNO                0x01000000
extern int __ulock_wake( uint32_t operation, void *addr, uint64_t wake_value );
extern int __ulock_wait( uint32_t operation, void *addr, uint64_t value, uint32_t timeout ); /* timeout is specified in microseconds */
#ifdef MAC_OS_VERSION_11_0
extern int __ulock_wait2( uint32_t operation, void *addr, uint64_t value, uint64_t timeout_ns, uint64_t value2 ) __attribute__((weak_import));
#endif

static inline int ulock_wait( uint32_t operation, void *addr, uint64_t value, uint64_t timeout_ns )
{
#ifdef MAC_OS_VERSION_11_0
    if (__builtin_available( macOS 11.0, * ))
    {
        return __ulock_wait2( operation, addr, value, timeout_ns, 0 );
    }
    else
#endif
    {
        uint32_t timeout_us = timeout_ns / 1000;
        /* Avoid a 0 timeout for small timeout_ns values */
        uint32_t adjust = (timeout_us == 0) & (timeout_ns != 0);
        return __ulock_wait( operation, addr, value, timeout_us + adjust );
    }
}

/*
 * Faster to directly do the syscall and inline everything, taken and slightly adapted
 * from xnu/libsyscall/mach/mach_msg.c
 */

#define LIBMACH_OPTIONS64 (MACH_SEND_INTERRUPT|MACH_RCV_INTERRUPT)
#define MACH64_SEND_MQ_CALL 0x0000000400000000ull

typedef mach_msg_return_t (*mach_msg2_trap_ptr_t)( void *data, uint64_t options,
    uint64_t msgh_bits_and_send_size, uint64_t msgh_remote_and_local_port,
    uint64_t msgh_voucher_and_id, uint64_t desc_count_and_rcv_name,
    uint64_t rcv_size_and_priority, uint64_t timeout );

static mach_msg2_trap_ptr_t mach_msg2_trap;

static inline mach_msg_return_t mach_msg2_internal( void *data, uint64_t option64, uint64_t msgh_bits_and_send_size,
    uint64_t msgh_remote_and_local_port, uint64_t msgh_voucher_and_id, uint64_t desc_count_and_rcv_name,
    uint64_t rcv_size_and_priority, uint64_t timeout)
{
    mach_msg_return_t mr;

    mr = mach_msg2_trap( data, option64 & ~LIBMACH_OPTIONS64, msgh_bits_and_send_size,
             msgh_remote_and_local_port, msgh_voucher_and_id, desc_count_and_rcv_name,
             rcv_size_and_priority, timeout );

    if (mr == MACH_MSG_SUCCESS)
        return MACH_MSG_SUCCESS;

    while (mr == MACH_SEND_INTERRUPTED)
        mr = mach_msg2_trap( data, option64 & ~LIBMACH_OPTIONS64, msgh_bits_and_send_size,
                 msgh_remote_and_local_port, msgh_voucher_and_id, desc_count_and_rcv_name,
                 rcv_size_and_priority, timeout );

    while (mr == MACH_RCV_INTERRUPTED)
        mr = mach_msg2_trap( data, option64 & ~LIBMACH_OPTIONS64, msgh_bits_and_send_size & 0xffffffffull,
                 msgh_remote_and_local_port, msgh_voucher_and_id, desc_count_and_rcv_name,
                 rcv_size_and_priority, timeout);

    return mr;
}

static inline mach_msg_return_t mach_msg2( mach_msg_header_t *data, uint64_t option64,
    mach_msg_size_t send_size, mach_msg_size_t rcv_size, mach_port_t rcv_name, uint64_t timeout,
    uint32_t priority)
{
    mach_msg_base_t *base;
    mach_msg_size_t descriptors;

    if (!mach_msg2_trap)
        return mach_msg( data, (mach_msg_option_t)option64, send_size,
                         rcv_size, rcv_name, timeout, priority );

    base = (mach_msg_base_t *)data;

    if ((option64 & MACH_SEND_MSG) &&
        (base->header.msgh_bits & MACH_MSGH_BITS_COMPLEX))
        descriptors = base->body.msgh_descriptor_count;
    else
        descriptors = 0;

#define MACH_MSG2_SHIFT_ARGS(lo, hi) ((uint64_t)hi << 32 | (uint32_t)lo)
    return mach_msg2_internal(data, option64 | MACH64_SEND_MQ_CALL,
               MACH_MSG2_SHIFT_ARGS(data->msgh_bits, send_size),
               MACH_MSG2_SHIFT_ARGS(data->msgh_remote_port, data->msgh_local_port),
               MACH_MSG2_SHIFT_ARGS(data->msgh_voucher_port, data->msgh_id),
               MACH_MSG2_SHIFT_ARGS(descriptors, rcv_name),
               MACH_MSG2_SHIFT_ARGS(rcv_size, priority), timeout);
#undef MACH_MSG2_SHIFT_ARGS
}

struct semaphore
{
    int count;
    int max;
    unsigned short msync_type;
    unsigned short refcount;
    int multiple_waiters;
};
C_ASSERT(sizeof(struct semaphore) == 16);

struct event
{
    int signaled;        /* the lowest bit; see msync.h for the others */
    unsigned int pulse;  /* see msync_pulse_event_obj(); part of the state of an auto-reset event */
    unsigned short msync_type;
    unsigned short refcount;
    int multiple_waiters;
};
C_ASSERT(sizeof(struct event) == 16);

static inline BOOL is_event( const void *obj_shm )
{
    switch (((const struct event *)obj_shm)->msync_type)
    {
    case MSYNC_AUTO_EVENT:
    case MSYNC_MANUAL_EVENT:
    case MSYNC_AUTO_SERVER:
    case MSYNC_MANUAL_SERVER:
        return TRUE;
    }
    return FALSE;
}

static inline BOOL is_auto_event( const void *obj_shm )
{
    unsigned short type = ((const struct event *)obj_shm)->msync_type;

    return type == MSYNC_AUTO_EVENT || type == MSYNC_AUTO_SERVER;
}

/* the signaled state of an event and the word after it */
static inline uint64_t load_event_state( const void *obj_shm )
{
    return __atomic_load_n( (const uint64_t *)obj_shm, __ATOMIC_SEQ_CST );
}

/* Loads the state and writes it back in one instruction. A set that changes
 * nothing has to write as well, or a thread that takes the event later might
 * not see what the caller wrote before. A compare-and-swap that fails does not
 * write. */
static inline uint64_t load_and_store_event_state( void *obj_shm )
{
    return __atomic_fetch_or( (uint64_t *)obj_shm, 0, __ATOMIC_SEQ_CST );
}

/* on failure this reloads *state */
static inline BOOL change_event_state( void *obj_shm, uint64_t *state, uint64_t new )
{
    return __atomic_compare_exchange_n( (uint64_t *)obj_shm, state, new, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST );
}

struct mutex
{
    int tid;
    int count;  /* recursion count */
    unsigned short msync_type;
    unsigned short refcount;
    int multiple_waiters;
};
C_ASSERT(sizeof(struct mutex) == 16);

/* The owner and the count of a mutex change together: the server can abandon
 * the mutexes of a killed thread, and another thread take one, before the
 * killed thread runs its next instruction. */
static inline uint64_t mutex_state( int tid, unsigned int count )
{
    return ((uint64_t)count << 32) | (unsigned int)tid;
}

/* on failure this reloads *state */
static inline BOOL change_mutex_state( struct mutex *mutex, uint64_t *state, uint64_t new )
{
    return __atomic_compare_exchange_n( (uint64_t *)mutex, state, new, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST );
}

/* Change the count of a mutex that the thread owns; with a count of 0 it is
 * free. Returns the new count, or -1 if the thread does not own the mutex. */
static int add_mutex_count( struct mutex *mutex, int tid, int add )
{
    uint64_t state = __atomic_load_n( (uint64_t *)mutex, __ATOMIC_SEQ_CST );
    int count;

    do
    {
        if ((int)state != tid) return -1;
        count = (int)(state >> 32) + add;
    } while (!change_mutex_state( mutex, &state, count ? mutex_state( tid, count ) : 0 ));
    return count;
}

/* take a mutex that no other thread owns */
static BOOL take_mutex( struct mutex *mutex, int tid, BOOL *abandoned )
{
    uint64_t new, state = __atomic_load_n( (uint64_t *)mutex, __ATOMIC_SEQ_CST );
    int owner;

    do
    {
        owner = state;
        if (owner == tid) new = mutex_state( tid, (state >> 32) + 1 );
        else if (!owner || owner == ~0) new = mutex_state( tid, 1 );
        else return FALSE;
    } while (!change_mutex_state( mutex, &state, new ));
    *abandoned = owner == ~0;
    return TRUE;
}

typedef struct
{
    mach_msg_header_t header;
    unsigned int shm_idx[MAXIMUM_WAIT_OBJECTS + 1];
} mach_register_message_t;

static mach_port_t server_port;

static int *shm_tid_map;

static const mach_msg_bits_t msgh_bits_send = MACH_MSGH_BITS_REMOTE(MACH_MSG_TYPE_COPY_SEND);

/* A wait of msync_wait_multiple() as server_register_wait() registered it,
 * named in the thread data while it is registered: a thread that is killed
 * in the wait never gets to server_remove_wait(), so msync_abort_thread()
 * calls it. abort_thread() runs on the same thread, in a signal handler, so
 * a compiler barrier orders the thread data against the wait. */
struct msync_wait
{
    unsigned int msgh_id;
    const int   *objs;
    void       **objs_shm;
    int          alert_obj;
    void        *alert_obj_shm;
    int          count;
};

static inline mach_msg_return_t server_register_wait( struct thread_data *data, const struct msync_wait *wait )
{
    const int *objs = wait->objs;
    void **objs_shm = wait->objs_shm, *alert_obj_shm = wait->alert_obj_shm;
    int i, is_mutex, alert_obj = wait->alert_obj, count = wait->count;
    mach_msg_return_t mr;
    mach_register_message_t message;

    message.header = (mach_msg_header_t){ .msgh_bits = msgh_bits_send, .msgh_remote_port = server_port,
                                          .msgh_id = wait->msgh_id };

    for (i = 0; i < count; i++)
    {
        struct event *obj = (struct event *)objs_shm[i];

        is_mutex = obj->msync_type == MSYNC_MUTEX ? 1 : 0;
        message.shm_idx[i] = objs[i]| (is_mutex << 28);
        __atomic_add_fetch( &obj->multiple_waiters, 1, __ATOMIC_SEQ_CST);
    }

    if (alert_obj)
    {
        struct event *obj = (struct event *)alert_obj_shm;

        message.shm_idx[count++] = alert_obj;
        __atomic_add_fetch( &obj->multiple_waiters, 1, __ATOMIC_SEQ_CST);
    }

    /* Named once the counts are raised, whether or not the server gets the
     * registration: a removal of one it never got lowers the counts all the
     * same, and the server's remove_tid() finds nothing to remove. */
    __atomic_signal_fence( __ATOMIC_SEQ_CST );
    data->msync_wait = wait;
    __atomic_signal_fence( __ATOMIC_SEQ_CST );

    message.header.msgh_size = sizeof(mach_msg_header_t) +
                               count * sizeof(unsigned int);

    mr = mach_msg2( (mach_msg_header_t *)&message, MACH_SEND_MSG, message.header.msgh_size,
                     0, MACH_PORT_NULL, MACH_MSG_TIMEOUT_NONE, 0 );

    if (mr != MACH_MSG_SUCCESS)
    {
        ERR("Failed to send server register wait: %#x\n", mr);
        data->msync_wait = NULL;
    }

    return mr;
}

static inline void server_remove_wait( struct thread_data *data, const struct msync_wait *wait )
{
    const int *objs = wait->objs;
    void **objs_shm = wait->objs_shm, *alert_obj_shm = wait->alert_obj_shm;
    int i, alert_obj = wait->alert_obj, count = wait->count;
    mach_msg_return_t mr;
    mach_register_message_t message;

    message.header = (mach_msg_header_t){ .msgh_bits = msgh_bits_send, .msgh_remote_port = server_port,
                                          .msgh_id = wait->msgh_id };

    data->msync_wait = NULL;
    __atomic_signal_fence( __ATOMIC_SEQ_CST );

    for (i = 0; i < count; i++)
    {
        struct event *obj = (struct event *)objs_shm[i];

        int refs = __atomic_sub_fetch( &obj->multiple_waiters, 1, __ATOMIC_SEQ_CST);
        if (refs < 0)
            __atomic_store_n( &obj->multiple_waiters, 0, __ATOMIC_SEQ_CST);
        message.shm_idx[i] = objs[i];
    }

    if (alert_obj)
    {
        struct event *obj = (struct event *)alert_obj_shm;

        int refs = __atomic_sub_fetch( &obj->multiple_waiters, 1, __ATOMIC_SEQ_CST);
        if (refs < 0)
            __atomic_store_n( &obj->multiple_waiters, 0, __ATOMIC_SEQ_CST);
        message.shm_idx[count++] = alert_obj;
    }

    message.shm_idx[0] |= (1 << 29);

    message.header.msgh_size = sizeof(mach_msg_header_t) +
                               count * sizeof(unsigned int);

    mr = mach_msg2( (mach_msg_header_t *)&message, MACH_SEND_MSG, message.header.msgh_size,
                     0, MACH_PORT_NULL, MACH_MSG_TIMEOUT_NONE, 0 );

    if (mr != MACH_MSG_SUCCESS)
        ERR("Failed to send server remove wait: %#x\n", mr);
}

static inline void signal_all( void *shm, unsigned int shm_idx );

/*
 * A wait for any of several objects, or for one.
 *
 * A set of an auto-reset event wakes every thread that sleeps on it, and the
 * first to run takes it. The threads therefore count themselves in the event
 * before they sleep, until the wait ends: a second set that comes before a
 * woken thread has run finds no thread asleep, and has to know that one more
 * is waiting (see msync_set_auto_event()).
 *
 * The first two words of the event tell which releases a thread may take; see
 * msync.h. A wait for all of several objects is never counted, since a set
 * does not release it before the other objects are signaled.
 *
 * A release that only this thread may take goes before the other objects and
 * the alert, and before the end of the wait: no later waiter may get it, so it
 * would be lost.
 *
 * Each count has a record in memory shared with the server, which takes it
 * back when it ends the thread; see msync.h. The thread changes its count only
 * while the record is marked as changing. A thread killed in between would
 * leave a count that nobody takes back, and two later sets would release two
 * threads that wait one after the other. The signals that kill or suspend it
 * are therefore put off meanwhile.
 *
 * A thread that is suspended in the wait does not wait for auto-reset events, as
 * with the server's own synchronization, so a pulse of one does not release it.
 * msync_suspend_wait() ends its counts, except where a release is there for it,
 * and msync_resume_wait() counts it again. Both run in a signal handler of the
 * thread, so any->counted and any->seen can change wherever the signals are not
 * put off.
 *
 * A pulse of a manual-reset event still releases a suspended thread, unlike with
 * the server's own synchronization: once the thread runs, it cannot tell a pulse
 * that came while it was suspended from one that came just before.
 */
struct msync_any_wait
{
    struct msync_any_wait *prev;    /* the wait this one interrupted, in a system APC */
    struct thread_data *data;       /* NULL until the thread is about to be counted */
    unsigned int        tid;
    uint64_t           *counts;     /* its records, NULL if there are none for its tid */
    const int          *objs;
    void              **objs_shm;
    uint64_t            counted;    /* the auto-reset events that count the thread */
    /* the counts of the manual-reset events, and the epochs in which the
     * auto-reset events counted the thread */
    unsigned int        seen[MAXIMUM_WAIT_OBJECTS];
};

/* returns the state before, or 0 if the event is not available */
static inline uint64_t take_auto_event( void *obj_shm, uint64_t flags )
{
    uint64_t state = load_event_state( obj_shm );

    do
    {
        if (!msync_event_available( state )) return 0;
    } while (!change_event_state( obj_shm, &state, msync_event_take( state ) | flags ));
    return state;
}

/* Put off the signals that kill or suspend the thread. A thread that ends or
 * stops between the change of an object and the wake of its waiters would
 * leave them asleep. Calls can nest. The caller must not touch memory of the
 * program meanwhile, since a fault there would leave the signals put off. */
static inline void defer_signals( struct thread_data *data )
{
    data->msync_changing++;
    __atomic_signal_fence( __ATOMIC_SEQ_CST );
}

static inline void allow_signals( struct thread_data *data )
{
    __atomic_signal_fence( __ATOMIC_SEQ_CST );
    if (--data->msync_changing) return;
    __atomic_signal_fence( __ATOMIC_SEQ_CST );
    if (__atomic_load_n( &data->msync_deferred, __ATOMIC_RELAXED ))
        pthread_kill( pthread_self(), __atomic_exchange_n( &data->msync_deferred, 0, __ATOMIC_RELAXED ) );
}

/* Called by the handler of a signal that may end the thread. If it returns
 * TRUE, the thread gets the signal again once it may end. */
BOOL msync_defer_signal( struct thread_data *data, int signal )
{
    if (!data->msync_changing) return FALSE;
    if (data->msync_deferred != SIGQUIT) data->msync_deferred = signal;
    return TRUE;
}

static inline uint64_t count_changing( const struct msync_any_wait *any, int i )
{
    return MSYNC_COUNT_CHANGING | any->objs[i];
}

static inline uint64_t count_valid( const struct msync_any_wait *any, int i )
{
    return ((uint64_t)any->seen[i] << 32) | MSYNC_COUNT_VALID | any->objs[i];
}

/* Mark the thread's count as changing. If this returns FALSE, the server has
 * taken it back. */
static BOOL begin_count_change( struct msync_any_wait *any, int i )
{
    uint64_t record;

    defer_signals( any->data );
    record = count_valid( any, i );
    if (__atomic_compare_exchange_n( &any->counts[i], &record, count_changing( any, i ),
                                     0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST ))
        return TRUE;
    any->counted &= ~(1ull << i);
    allow_signals( any->data );
    return FALSE;
}

/* the event no longer counts the thread */
static void clear_count( struct msync_any_wait *any, int i )
{
    any->counted &= ~(1ull << i);
    __atomic_store_n( &any->counts[i], 0, __ATOMIC_SEQ_CST );
    allow_signals( any->data );
}

/* A thread that leaves without a release may be the only one that was woken
 * for one that is still there. */
static inline void wake_for_release( struct msync_any_wait *any, int i, uint64_t state )
{
    if ((state & MSYNC_EVENT_SIGNALED) || msync_event_releases( state ))
        signal_all( any->objs_shm[i], any->objs[i] );
}

/* The event counts the thread. If the server has ended the thread meanwhile,
 * it left the count to the thread. */
static void keep_count( struct msync_any_wait *any, int i )
{
    uint64_t record = count_changing( any, i );

    if (__atomic_compare_exchange_n( &any->counts[i], &record, count_valid( any, i ),
                                     0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST ))
        any->counted |= 1ull << i;
    else
    {
        uint64_t new, state = load_event_state( any->objs_shm[i] );

        any->counted &= ~(1ull << i);
        do new = msync_event_leave( state, any->seen[i] );
        while (!change_event_state( any->objs_shm[i], &state, new ));
        wake_for_release( any, i, new );
    }
    allow_signals( any->data );
}

static BOOL take_any_wait_event( struct msync_any_wait *any, int i )
{
    uint64_t state;

    if (!(any->counted & (1ull << i))) return !!take_auto_event( any->objs_shm[i], 0 );

    state = load_event_state( any->objs_shm[i] );
    if (!msync_event_has_release( state, any->seen[i] )) return FALSE;
    if (!begin_count_change( any, i )) return !!take_auto_event( any->objs_shm[i], 0 );
    do
    {
        if (!msync_event_has_release( state, any->seen[i] ))
        {
            keep_count( any, i );
            return FALSE;
        }
    } while (!change_event_state( any->objs_shm[i], &state, msync_event_take_release( state, any->seen[i] ) ));
    clear_count( any, i );
    return TRUE;
}

/* take a release that is bound to the thread, if there is one, and return its index */
static int take_bound_release( struct msync_any_wait *any )
{
    uint64_t left;
    int i;

    for (left = any->counted; left; left &= left - 1)
    {
        i = __builtin_ctzll( left );
        if (msync_event_has_bound_release( load_event_state( any->objs_shm[i] ), any->seen[i] ) &&
            take_any_wait_event( any, i ))
            return i;
    }
    return -1;
}

/* Count the thread as a waiter of an auto-reset event, unless it can take
 * the event right away. A thread that was suspended is counted in any case. It
 * may be about to sleep on a state it read before, and other threads can bring
 * that state back. Asleep without being counted it could miss a set. */
static inline BOOL count_waiter( struct msync_any_wait *any, int i, uint64_t *state, BOOL resumed )
{
    uint64_t new;

    *state = load_event_state( any->objs_shm[i] );
    if (!resumed && msync_event_available( *state )) return FALSE;

    if (!any->data)
    {
        any->data = get_thread_data();
        any->counts = msync_thread_counts( shm_tid_map, any->tid );
        any->prev = any->data->msync_any_wait;
        __atomic_signal_fence( __ATOMIC_SEQ_CST );
        any->data->msync_any_wait = any;
    }
    /* Wait without. A thread that was killed runs on until its unix call returns,
     * and its tid, with the records, may be another thread's by then. */
    if (!any->counts || any->data->aborted) return TRUE;

    defer_signals( any->data );
    __atomic_store_n( &any->counts[i], count_changing( any, i ), __ATOMIC_SEQ_CST );
    /* once this is set, the server looks at the records for the last time */
    if (__atomic_load_n( shm_tid_map + any->tid + 1, __ATOMIC_SEQ_CST ))
    {
        clear_count( any, i );
        return TRUE;
    }
    do
    {
        if ((!resumed && msync_event_available( *state )) || msync_event_waiters( *state ) == MSYNC_EVENT_MAX)
        {
            clear_count( any, i );
            return !msync_event_available( *state );  /* if there is no room, wait without */
        }
        new = *state + MSYNC_EVENT_NEW;
    } while (!change_event_state( any->objs_shm[i], state, new ));
    *state = new;
    any->seen[i] = new & MSYNC_EVENT_EPOCHS;
    keep_count( any, i );
    return TRUE;
}

/* read once, as a suspend may change it at any time */
static inline uint64_t counted_events( const struct msync_any_wait *any )
{
    return __atomic_load_n( &any->counted, __ATOMIC_RELAXED );
}

/* what a thread takes from an event before the event no longer counts it */
enum leave_with { LEAVE_WITH_NOTHING, LEAVE_WITH_BOUND_RELEASE, LEAVE_WITH_ANY_RELEASE };

/* No longer count the thread. Returns whether it took a release. */
static BOOL uncount_waiter( struct msync_any_wait *any, int i, enum leave_with with )
{
    uint64_t new, state;
    BOOL take;

    if (!begin_count_change( any, i )) return FALSE;
    state = load_event_state( any->objs_shm[i] );
    do
    {
        take = (with == LEAVE_WITH_ANY_RELEASE && msync_event_has_release( state, any->seen[i] )) ||
               (with == LEAVE_WITH_BOUND_RELEASE && msync_event_has_bound_release( state, any->seen[i] ));
        new = take ? msync_event_take_release( state, any->seen[i] ) : msync_event_leave( state, any->seen[i] );
    } while (!change_event_state( any->objs_shm[i], &state, new ));
    if (!take) wake_for_release( any, i, new );
    clear_count( any, i );
    return take;
}

/* End the wait of a thread that no object has released yet. Returns the index
 * of an event that did at the last moment, or -1. */
static int leave_any_wait( struct msync_any_wait *any, enum leave_with with )
{
    int next, i = take_bound_release( any );
    uint64_t counted;

    while (i < 0 && (counted = counted_events( any )))
    {
        next = __builtin_ctzll( counted );
        if (uncount_waiter( any, next, with )) i = next;
    }
    return i;
}

/* The thread is not counted again after this. */
static void end_any_wait( struct msync_any_wait *any )
{
    uint64_t counted;

    while ((counted = counted_events( any )))
        uncount_waiter( any, __builtin_ctzll( counted ), LEAVE_WITH_NOTHING );
    if (!any->data) return;
    __atomic_signal_fence( __ATOMIC_SEQ_CST );
    any->data->msync_any_wait = any->prev;
}

/* Called in a signal handler of the thread before it is suspended. Returns the
 * events that no longer count it, for msync_resume_wait(). */
uint64_t msync_suspend_wait( struct thread_data *data )
{
    struct msync_any_wait *any = data->msync_any_wait;
    uint64_t new, state, left, suspended = 0;
    int i;

    if (!any) return 0;
    for (left = any->counted; left; left &= left - 1)
    {
        i = __builtin_ctzll( left );
        if (!begin_count_change( any, i )) continue;
        state = load_event_state( any->objs_shm[i] );
        do new = msync_event_suspend( state, any->seen[i] );
        while (new != state && !change_event_state( any->objs_shm[i], &state, new ));
        if (new == state)
        {
            keep_count( any, i );
            continue;
        }
        wake_for_release( any, i, new );
        clear_count( any, i );
        suspended |= 1ull << i;
    }
    return suspended;
}

/* Called once the thread runs again. */
void msync_resume_wait( struct thread_data *data, uint64_t suspended )
{
    uint64_t state;

    for (; suspended; suspended &= suspended - 1)
        count_waiter( data->msync_any_wait, __builtin_ctzll( suspended ), &state, TRUE );
}

/* Whether the thread has to wait for the event, as long as its state is the
 * one returned. any is NULL in a wait for all of several objects. */
static BOOL must_wait_for_event( void *obj_shm, struct msync_any_wait *any, int i, uint64_t *state )
{
    if (is_auto_event( obj_shm ))
    {
        if (any && !(any->counted & (1ull << i))) return count_waiter( any, i, state, FALSE );
        *state = load_event_state( obj_shm );
        if (any) return !msync_event_has_release( *state, any->seen[i] );
        return !msync_event_available( *state );
    }
    *state = load_event_state( obj_shm );
    return !(int)*state && (!any || *state >> 32 == any->seen[i]);
}

/* Sleep on an event. A thread that wakes often finds nothing of its wait in the
 * cache, and as the changes of its count are ordered, it would wait for one
 * cache line after the other before it can signal the next thread. Ask for all
 * of them at once. That includes *any, so its members are read before the wait.
 * If a suspend ends the count meanwhile, the prefetches are only of no use. */
static inline int wait_for_event_change( void *obj_shm, struct msync_any_wait *any, uint64_t state,
                                         uint64_t timeout_ns )
{
    struct thread_data *data = NULL;
    const uint64_t *counts = NULL;
    const int *ended = NULL;
    int ret;

    if (any && counted_events( any ))
    {
        data = any->data;
        counts = any->counts;
        ended = shm_tid_map + any->tid + 1;
    }
    ret = ulock_wait( UL_COMPARE_AND_WAIT64_SHARED | ULF_NO_ERRNO, obj_shm, state, timeout_ns );
    if (data)
    {
        __builtin_prefetch( obj_shm, 1 );
        __builtin_prefetch( counts, 1 );
        __builtin_prefetch( &data->msync_changing, 1 );
        __builtin_prefetch( &data->msync_any_wait, 1 );
        __builtin_prefetch( any, 1 );
        __builtin_prefetch( any->seen, 1 );
        __builtin_prefetch( ended );  /* for the next wait */
    }
    return ret;
}

static inline NTSTATUS msync_wait_single( int obj, void *obj_shm, struct msync_any_wait *any,
                                          const struct deadline *end, int tid )
{
    int ret, val = 0;
    ULONGLONG ns_timeleft = 0;
    uint64_t state;

    do
    {
        if (is_event( obj_shm ))
        {
            /* Wait on the signaled state and the word after it together, so
             * that a release or a pulse, which changes only that word, ends
             * the wait as well. */
            if (!must_wait_for_event( obj_shm, any, 0, &state )) return STATUS_PENDING;
        }
        else
        {
            if (((struct mutex *)obj_shm)->msync_type == MSYNC_MUTEX)
            {
                val = __atomic_load_n( (int *)obj_shm, __ATOMIC_ACQUIRE );
                if (!val || val == ~0)
                    val = tid;
            }

            if (__atomic_load_n( (int *)obj_shm, __ATOMIC_ACQUIRE ) != val)
                return STATUS_PENDING;
        }

        if (end)
        {
            ns_timeleft = update_timeout( end ) * 100;
            if (!ns_timeleft) return STATUS_TIMEOUT;
        }
        if (is_event( obj_shm ))
            ret = wait_for_event_change( obj_shm, any, state, ns_timeleft );
        else
            ret = ulock_wait( UL_COMPARE_AND_WAIT_SHARED | ULF_NO_ERRNO, obj_shm, val, ns_timeleft );
    } while (ret == -EINTR || ret == -EFAULT);

    if (ret == -ETIMEDOUT)
        return STATUS_TIMEOUT;

    return STATUS_SUCCESS;
}

static inline int check_shm_contention( void **objs_shm, void *alert_obj_shm, int count, int tid )
{
    int i, val;

    for (i = 0; i < count; i++)
    {
        val = __atomic_load_n((int *)objs_shm[i], __ATOMIC_SEQ_CST);
        if (is_event( objs_shm[i] )) val &= MSYNC_EVENT_SIGNALED;
        if (((struct mutex *)objs_shm[i])->msync_type == MSYNC_MUTEX)
        {
            if (val == 0 || val == ~0 || val == tid) return 1;
        }
        else
        {
            if (val != 0)  return 1;
        }
    }

    if (alert_obj_shm)
    {
        val = __atomic_load_n((int *)alert_obj_shm, __ATOMIC_SEQ_CST);
        if (val != 0)  return 1;
    }

    return 0;
}

static NTSTATUS msync_wait_multiple( const int *objs, void **objs_shm, struct msync_any_wait *any,
                                     int alert_obj, void *alert_obj_shm,
                                     int count, const struct deadline *end, int tid )
{
    int i, ret, val;
    uint64_t state;
    int *addr = shm_tid_map + tid;
    ULONGLONG ns_timeleft = 0;
    mach_msg_return_t mr;
    struct thread_data *data = get_thread_data();
    struct msync_wait wait = { (tid << 8) | (count + (alert_obj ? 1 : 0)), objs, objs_shm,
                               alert_obj, alert_obj_shm, count };

    __atomic_store_n( addr, 2, __ATOMIC_RELEASE );
    mr = server_register_wait( data, &wait );

    if (mr != MACH_MSG_SUCCESS)
        return STATUS_PENDING;

    while (__atomic_load_n( addr, __ATOMIC_ACQUIRE ) == 2)
    {
        if (check_shm_contention( objs_shm, alert_obj_shm, count, tid ))
        {
            server_remove_wait( data, &wait );
            return STATUS_PENDING;
        }
    }

    /* A release or a pulse that read multiple_waiters before
     * server_register_wait() raised it did not ask the server to wake us;
     * check for one here. A later one does ask, also one for this thread,
     * which the events count from here on. */
    for (i = 0; i < count; i++)
    {
        if (is_event( objs_shm[i] ) && !must_wait_for_event( objs_shm[i], any, i, &state ))
        {
            server_remove_wait( data, &wait );
            return STATUS_PENDING;
        }
    }

    do
    {
        if (end)
        {
            ns_timeleft = update_timeout( end ) * 100;
            if (!ns_timeleft)
            {
                server_remove_wait( data, &wait );
                return STATUS_TIMEOUT;
            }
        }
        ret = ulock_wait( UL_COMPARE_AND_WAIT_SHARED | ULF_NO_ERRNO, addr, 1, ns_timeleft );
        val = __atomic_load_n( addr, __ATOMIC_ACQUIRE );
        if (!val)
            break;
    } while (ret == -EINTR || ret == -EFAULT);

    server_remove_wait( data, &wait );

    if (ret == -ETIMEDOUT) return STATUS_TIMEOUT;

    return STATUS_SUCCESS;
}

/* called by abort_thread() for a thread that is killed */
void msync_abort_thread( struct thread_data *data )
{
    if (data->msync_wait) server_remove_wait( data, data->msync_wait );
}

/* The server decides: it reads WINEMSYNC (see do_msync() in server/msync.c)
 * and gives its clients an inproc device fd only when msync is on. Valid
 * once server_init_process() has run. */
int do_msync(void)
{
    return inproc_device_fd >= 0;
}

static const mach_vm_size_t shm_tid_size = MSYNC_SHM_TID_SIZE;
/* reserved for every possible slot in msync_init(), so that it never moves
 * while get_shm() reads it without the lock */
static void **shm_addrs;
static int shm_addrs_size;  /* length of the allocated shm_addrs array */
static long pagesize;

typedef struct
{
    mach_msg_header_t header;
    int entry;
} mach_map_message_t;

typedef struct
{
    mach_msg_header_t header;
    mach_msg_body_t body;
    mach_msg_port_descriptor_t descriptor;
    mach_msg_trailer_t trailer;
} mach_map_message_reply_t;

static void *request_shm_from_server( int entry, int tid )
{
    mach_map_message_t send_message;
    mach_map_message_reply_t receive_message;
    mach_msg_return_t mr;
    kern_return_t kr;
    mach_port_t reply_port;
    mach_vm_address_t map_address = 0;

    TRACE( "requesting shm entry %d from server\n", entry );

    kr = mach_port_allocate( mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &reply_port );

    if (kr != KERN_SUCCESS)
    {
        ERR( "Failed to allocate reply port: %s\n", mach_error_string( kr ) );
        return NULL;
    }

    kr = mach_port_insert_right( mach_task_self(), reply_port, reply_port, MACH_MSG_TYPE_MAKE_SEND );

    if (kr != KERN_SUCCESS)
    {
        ERR( "Failed to insert right into reply port: %s\n", mach_error_string( kr ) );
        mach_port_mod_refs( mach_task_self(), reply_port, MACH_PORT_RIGHT_RECEIVE, -1 );
        return NULL;
    }

    send_message.header.msgh_bits = MACH_MSGH_BITS_SET( MACH_MSG_TYPE_COPY_SEND, MACH_MSG_TYPE_COPY_SEND, 0, 0 );
    send_message.header.msgh_id = tid;
    send_message.header.msgh_size = sizeof(send_message);
    send_message.header.msgh_remote_port = server_port;
    send_message.header.msgh_local_port = reply_port;
    send_message.header.msgh_voucher_port = MACH_PORT_NULL;
    send_message.entry = entry;

    mr = mach_msg_overwrite( &send_message.header, MACH_SEND_MSG | MACH_RCV_MSG,
               send_message.header.msgh_size, sizeof(receive_message), reply_port,
               MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL, &receive_message.header, 0 );

    if (mr != MACH_MSG_SUCCESS)
    {
        ERR( "Failed to send/receive shm map request: %#x\n", mr );
    }
    else if (receive_message.descriptor.name == MACH_PORT_NULL)
    {
        /* mapping it would give a private page that the server never sees */
        ERR( "Server has no shm entry %d\n", entry );
    }
    else
    {
        mach_vm_size_t size = tid ? shm_tid_size : pagesize;

        TRACE( "mapping shm entry %u with size %llu\n", receive_message.descriptor.name, size );

        kr = mach_vm_map( mach_task_self(), &map_address, size, 0, VM_FLAGS_ANYWHERE,
                          receive_message.descriptor.name, 0, FALSE, VM_PROT_DEFAULT,
                          VM_PROT_DEFAULT, VM_INHERIT_NONE );

        if (kr != KERN_SUCCESS)
        {
            ERR( "Failed to map shm entry: %u: %d (%s)\n", receive_message.descriptor.name, kr, mach_error_string( kr ) );
            map_address = 0;
        }
        mach_port_deallocate( mach_task_self(), receive_message.descriptor.name );
    }

    /* the send right, then the receive right */
    mach_port_deallocate( mach_task_self(), reply_port );
    mach_port_mod_refs( mach_task_self(), reply_port, MACH_PORT_RIGHT_RECEIVE, -1 );
    return (void *)map_address;
}

static os_unfair_lock shm_addrs_lock = OS_UNFAIR_LOCK_INIT;

static void *get_shm_slow( unsigned int idx )
{
    int entry  = (idx * 16) / pagesize;
    int offset = (idx * 16) % pagesize;
    sigset_t sigset;
    void *ret;

    if (idx >= MSYNC_MAX_SLOTS || entry >= shm_addrs_size)
    {
        ERR( "slot index %#x out of range\n", idx );
        abort();
    }

    /* A thread killed with the lock held would leave it held for good, and
     * the next thread that maps a page would abort. */
    pthread_sigmask( SIG_BLOCK, &server_block_set, &sigset );
    os_unfair_lock_lock( &shm_addrs_lock );

    if (!shm_addrs[entry])
    {
        void *addr = request_shm_from_server( entry, 0 );
        if (!addr)
        {
            /* the server gave out a slot on this page, so it has to be there */
            ERR( "Failed to map page %d (offset %#lx).\n", entry, entry * pagesize );
            abort();
        }

        TRACE("Mapping page %d at %p.\n", entry, addr);

        if (__sync_val_compare_and_swap( &shm_addrs[entry], 0, addr ))
            mach_vm_deallocate( mach_task_self(), (mach_vm_address_t)addr, pagesize ); /* someone beat us to it */
    }

    ret = (void *)((unsigned long)shm_addrs[entry] + offset);

    os_unfair_lock_unlock( &shm_addrs_lock );
    pthread_sigmask( SIG_SETMASK, &sigset, NULL );

    return ret;
}

static inline void *get_shm( const unsigned int idx )
{
    int entry = idx >> (vm_kernel_page_shift - 4);
    int offset = (idx << 4) & vm_kernel_page_mask;

    if (entry >= shm_addrs_size || !shm_addrs[entry])
        return get_shm_slow( idx );

    return (void *)((unsigned long)shm_addrs[entry] + offset);
}

typedef struct
{
    mach_msg_header_t header;
    unsigned int args[2];
} mach_op_message_t;

/* drop the reference the server gave this process with get_inproc_sync_fd */
void msync_close( int obj )
{
    mach_op_message_t message;
    mach_msg_return_t mr;

    TRACE( "obj=%d.\n", obj );

    message.header = (mach_msg_header_t){ .msgh_bits = msgh_bits_send, .msgh_size = sizeof(message),
                                          .msgh_remote_port = server_port, .msgh_id = MSYNC_OP_RELEASE << 8 };
    message.args[0] = GetCurrentProcessId();
    message.args[1] = obj;

    mr = mach_msg2( &message.header, MACH_SEND_MSG, message.header.msgh_size,
                    0, MACH_PORT_NULL, MACH_MSG_TIMEOUT_NONE, 0);

    if (mr != MACH_MSG_SUCCESS)
        ERR( "Failed to send message to server to close msync object %d: %#x\n", obj, mr );
}

void msync_init(void)
{
    struct stat st;
    mach_port_t bootstrap_port;
    void *dlhandle;
    name_t message_port_name;

    if (!do_msync()) return;

    if (stat( config_dir, &st ) == -1)
    {
        ERR( "cannot stat %s\n", config_dir );
        exit(1);
    }

    /* the config dir's device and inode, as wineserver names the service */
    snprintf( message_port_name, sizeof(message_port_name), "wine-%llx-%llx-msync",
              (unsigned long long)st.st_dev, (unsigned long long)st.st_ino );

    pagesize = (long)vm_kernel_page_size;

    shm_addrs_size = (int)((unsigned long long)MSYNC_MAX_SLOTS * 16 / pagesize);
    if (!(shm_addrs = calloc( shm_addrs_size, sizeof(shm_addrs[0]) )))
    {
        ERR( "cannot allocate the msync page table\n" );
        exit(1);
    }

    /* Bootstrap mach wineserver communication */

    dlhandle = dlopen( NULL, RTLD_NOW );
    mach_msg2_trap = (mach_msg2_trap_ptr_t)dlsym( dlhandle, "mach_msg2_trap" );
    if (!mach_msg2_trap)
        WARN("Using mach_msg instead of mach_msg2\n");
    dlclose( dlhandle );

    if (task_get_special_port(mach_task_self(), TASK_BOOTSTRAP_PORT, &bootstrap_port) != KERN_SUCCESS)
    {
        ERR("Failed task_get_special_port\n");
        exit(1);
    }

    if (bootstrap_look_up(bootstrap_port, message_port_name, &server_port) != KERN_SUCCESS)
    {
        ERR( "wineserver runs msync, but its service %s is not reachable from this process; "
             "a process in another bootstrap namespace than wineserver cannot use msync, "
             "set WINEMSYNC=0 for wineserver to turn it off\n", message_port_name );
        exit(1);
    }

    shm_tid_map = request_shm_from_server( 0, 1 );

    if (!shm_tid_map)
    {
        ERR("Failed to map tid shared memory");
        exit(1);
    }
}

static inline void signal_all( void *shm, unsigned int shm_idx )
{
    mach_msg_header_t send_header;
    struct event *event_obj = (struct event *)shm;

    __ulock_wake( (is_event( shm ) ? UL_COMPARE_AND_WAIT64_SHARED : UL_COMPARE_AND_WAIT_SHARED) |
                  ULF_WAKE_ALL | ULF_NO_ERRNO, shm, 0 );

    if (!__atomic_load_n( &event_obj->multiple_waiters, __ATOMIC_SEQ_CST ))
        return;

    send_header = (mach_msg_header_t){ .msgh_bits = msgh_bits_send, .msgh_size = sizeof(send_header),
                                       .msgh_remote_port = server_port, .msgh_id = shm_idx };

    mach_msg2( &send_header, MACH_SEND_MSG, send_header.msgh_size, 0,
               MACH_PORT_NULL, MACH_MSG_TIMEOUT_NONE, 0 );
}

NTSTATUS msync_release_semaphore_obj( int obj, ULONG count, ULONG *prev_count )
{
    struct semaphore *semaphore = get_shm( obj );
    struct thread_data *data = get_thread_data();
    ULONG current;

    defer_signals( data );
    do
    {
        current = semaphore->count;
        if (count + current > semaphore->max)
        {
            allow_signals( data );
            return STATUS_SEMAPHORE_LIMIT_EXCEEDED;
        }
    } while (__sync_val_compare_and_swap( &semaphore->count, current, count + current ) != current);
    signal_all( (void *)semaphore, obj );
    allow_signals( data );

    if (prev_count) *prev_count = current;
    return STATUS_SUCCESS;
}

NTSTATUS msync_query_semaphore_obj( int obj, SEMAPHORE_BASIC_INFORMATION *info )
{
    struct semaphore *semaphore = get_shm( obj );

    info->CurrentCount = semaphore->count;
    info->MaximumCount = semaphore->max;

    return STATUS_SUCCESS;
}

NTSTATUS msync_set_event_obj( int obj, LONG *prev_state )
{
    struct event *event = get_shm( obj );
    struct thread_data *data = get_thread_data();
    uint64_t new, state;

    defer_signals( data );
    do
    {
        new = state = load_and_store_event_state( event );
        if (msync_set_keeps_state( state )) break;
        new = is_auto_event( event ) ? msync_set_auto_event( state ) : msync_set_manual_event( state );
    } while (new != state && !change_event_state( event, &state, new ));
    if (new != state) signal_all( (void *)event, obj );
    allow_signals( data );

    if (prev_state) *prev_state = state & MSYNC_EVENT_SIGNALED;

    return STATUS_SUCCESS;
}

/* put an event back that a wait for all took; the signals are put off */
static void put_back_auto_event( int obj, void *obj_shm, uint64_t taken )
{
    uint64_t new, state = load_event_state( obj_shm );

    do new = msync_event_put_back( state, taken );
    while (new != state && !change_event_state( obj_shm, &state, new ));
    if (new != state) signal_all( obj_shm, obj );
}

NTSTATUS msync_reset_event_obj( int obj, LONG *prev_state )
{
    struct event *event = get_shm( obj );
    LONG current;

    if (is_auto_event( event ))
    {
        uint64_t state = load_event_state( event );

        /* the threads that sets have released stay released */
        while (!change_event_state( event, &state, msync_reset_auto_event( state, 0 ) )) {}
        current = state & MSYNC_EVENT_SIGNALED;
    }
    else current = __atomic_exchange_n( &event->signaled, 0, __ATOMIC_SEQ_CST );

    if (prev_state) *prev_state = current;

    return STATUS_SUCCESS;
}

/*
 * A pulse cannot set the event and reset it again: a waiter that the set
 * wakes runs only after the reset, finds the event not signaled and waits
 * again. Instead a pulse of an auto-reset event releases one of the threads
 * the event counts, and a pulse of a manual-reset event raises the count in
 * its second word, as a set does. A waiter reads that count when it starts to
 * wait and is released once the count has changed. Events are waited on with
 * a 64-bit compare of the signaled state and the second word together, so a
 * pulse wakes waiters that are asleep and keeps those that are about to sleep
 * awake.
 */
NTSTATUS msync_pulse_event_obj( int obj, LONG *prev_state )
{
    struct event *event = get_shm( obj );
    struct thread_data *data = get_thread_data();
    LONG current;

    defer_signals( data );
    /* if the event is signaled, the set has released the threads that waited
     * on it, and the pulse only resets it */
    if (is_auto_event( event ))
    {
        uint64_t state = load_event_state( event );
        BOOL pulse;

        do pulse = !(state & MSYNC_EVENT_SIGNALED) && msync_event_waiters( state ) > msync_event_releases( state );
        while (!change_event_state( event, &state, msync_reset_auto_event( state, pulse ) ));
        if (pulse) signal_all( (void *)event, obj );
        current = state & MSYNC_EVENT_SIGNALED;
    }
    else if (!(current = __atomic_exchange_n( &event->signaled, 0, __ATOMIC_SEQ_CST )))
    {
        __atomic_add_fetch( &event->pulse, 1, __ATOMIC_SEQ_CST );
        signal_all( (void *)event, obj );
    }
    allow_signals( data );

    if (prev_state) *prev_state = current;

    return STATUS_SUCCESS;
}

NTSTATUS msync_query_event_obj( int obj, EVENT_BASIC_INFORMATION *info )
{
    struct event *event = get_shm( obj );

    info->EventState = event->signaled & MSYNC_EVENT_SIGNALED;
    info->EventType = (event->msync_type == MSYNC_AUTO_EVENT ? SynchronizationEvent : NotificationEvent);

    return STATUS_SUCCESS;
}

NTSTATUS msync_release_mutex_obj( int obj, LONG *prev_count )
{
    struct mutex *mutex = get_shm( obj );
    struct thread_data *data = get_thread_data();
    int count;

    defer_signals( data );
    count = add_mutex_count( mutex, GetCurrentThreadId(), -1 );
    if (!count) signal_all( (void *)mutex, obj );
    allow_signals( data );

    if (count < 0) return STATUS_MUTANT_NOT_OWNED;

    /* the previous mutant count, as NtQueryMutant reports it */
    if (prev_count) *prev_count = -count;
    return STATUS_SUCCESS;
}

NTSTATUS msync_query_mutex_obj( int obj, MUTANT_BASIC_INFORMATION *info )
{
    struct mutex *mutex = get_shm( obj );
    uint64_t state = __atomic_load_n( (uint64_t *)mutex, __ATOMIC_SEQ_CST );
    int tid = state;

    /* an abandoned mutex keeps the count of its last owner */
    info->CurrentCount = tid && tid != ~0 ? 1 - (int)(state >> 32) : 1;
    info->OwnedByCaller = (tid == GetCurrentThreadId());
    info->AbandonedState = (tid == ~0);

    return STATUS_SUCCESS;
}

/* whether a wait for all of several objects can take the object, which is no mutex */
static inline BOOL is_available( const void *obj_shm )
{
    if (is_auto_event( obj_shm )) return msync_event_available( load_event_state( obj_shm ) );
    return !!__atomic_load_n( (const int *)obj_shm, __ATOMIC_SEQ_CST );
}

/* Whether two of the objects are the same.
 * This runs in every wait for all, so it compares an object with the earlier
 * ones only if one of them has the same low bits, and the inner loop has no
 * branch, for the compiler to use vector instructions. */
static BOOL has_duplicates( const int *objs, int count )
{
    int i, j, found = 0;
    uint64_t seen = 0;

    for (i = 0; i < count; i++)
    {
        uint64_t bit = 1ull << (objs[i] & 63);

        if (seen & bit) for (j = 0; j < i; j++) found |= objs[i] == objs[j];
        seen |= bit;
    }
    return found;
}

/* Whether two of the handles are for the same object. The input and the screen
 * buffers of a console are signaled together and share one object here, but they
 * are different ones to the server. A wait takes nothing from such an object, so
 * it can name it twice. */
BOOL msync_has_duplicates( const HANDLE *handles, const int *objs, int count )
{
    int i, j;

    if (!has_duplicates( objs, count )) return FALSE;

    for (i = 1; i < count; i++)
    {
        for (j = 0; j < i; j++)
        {
            if (objs[i] != objs[j]) continue;
            if (((struct event *)get_shm( objs[i] ))->msync_type != MSYNC_MANUAL_SERVER) return TRUE;
            if (NtCompareObjects( handles[i], handles[j] ) != STATUS_NOT_SAME_OBJECT) return TRUE;
        }
    }
    return FALSE;
}

static NTSTATUS do_single_wait( int obj, void *obj_shm, int alert_obj, void *alert_obj_shm,
                                const struct deadline *end, int tid )
{
    NTSTATUS status;

    if (alert_obj)
    {
        if (__atomic_load_n( (int *)alert_obj_shm, __ATOMIC_SEQ_CST ))
            return STATUS_USER_APC;

        status = msync_wait_multiple( &obj, &obj_shm, NULL, alert_obj, alert_obj_shm, 1, end, tid );

        if (__atomic_load_n( (int *)alert_obj_shm, __ATOMIC_SEQ_CST ))
            return STATUS_USER_APC;
    }
    else
    {
        status = msync_wait_single( obj, obj_shm, NULL, end, tid );
    }
    return status;
}

static NTSTATUS wait_objs( const DWORD count, const int *objs, void **objs_shm, BOOLEAN wait_any,
                           int alert_obj, const LARGE_INTEGER *timeout, struct msync_any_wait *any )
{
    static const LARGE_INTEGER zero = {0};

    int current_tid = 0;
    int *alert_obj_shm = NULL;
    int single_wait = 0;
    LARGE_INTEGER time;
    struct deadline end;
    int i, ret;

    current_tid = GetCurrentThreadId();

    if (alert_obj)
    {
        alert_obj_shm = get_shm( alert_obj );
        if (!count) single_wait = 1;
    }
    else
    {
        if (count == 1) single_wait = 1;
    }

    if (timeout)
    {
        /* a fault on the caller's memory once the thread is counted would leave
         * the counts behind */
        time = *timeout;
        timeout = &time;
        if (timeout->QuadPart == TIMEOUT_INFINITE)
            timeout = NULL;
        else if (timeout->QuadPart > 0)
        {
            end.monotonic = FALSE;
            end.end = timeout->QuadPart;
        }
        else
        {
            end.monotonic = TRUE;
            /* the time left has to fit into a LONGLONG */
            end.end = deadline_now( TRUE ) - max( timeout->QuadPart, -MAXLONGLONG );
        }
    }

    for (i = 0; i < count; i++)
    {
        objs_shm[i] = (struct event *)get_shm( objs[i] );
        /* a set or a pulse of a manual-reset event from here on releases this wait */
        if (is_event( objs_shm[i] ))
            any->seen[i] = __atomic_load_n( &((struct event *)objs_shm[i])->pulse, __ATOMIC_SEQ_CST );
    }

    if (wait_any || count <= 1)
    {
        while (1)
        {
            /* Try to grab anything. */

            if (any->counted && (i = take_bound_release( any )) >= 0) return i;

            if (alert_obj)
            {
                /* We must check this first! The server may set an event that
                 * we're waiting on, but we need to return STATUS_USER_APC. */
                if (__atomic_load_n( alert_obj_shm, __ATOMIC_SEQ_CST ))
                    goto userapc;
            }

            for (i = 0; i < count; i++)
            {
                switch (((struct event *)objs_shm[i])->msync_type)
                {
                case MSYNC_SEMAPHORE:
                {
                    struct semaphore *semaphore = objs_shm[i];
                    int current, new;

                    new = __atomic_load_n( &semaphore->count, __ATOMIC_SEQ_CST );
                    while ((current = new))
                    {
                        if ((new = __sync_val_compare_and_swap( &semaphore->count, current, current - 1 )) == current)
                            return i;
                    }
                    break;
                }
                case MSYNC_MUTEX:
                {
                    BOOL abandoned;

                    if (take_mutex( objs_shm[i], current_tid, &abandoned ))
                        return abandoned ? STATUS_ABANDONED_WAIT_0 + i : i;
                    break;
                }
                case MSYNC_AUTO_EVENT:
                case MSYNC_AUTO_SERVER:
                    if (take_any_wait_event( any, i )) return i;
                    break;
                case MSYNC_MANUAL_EVENT:
                case MSYNC_MANUAL_SERVER:
                {
                    struct event *event = objs_shm[i];

                    if (__atomic_load_n(&event->signaled, __ATOMIC_SEQ_CST))
                        return i;
                    if (__atomic_load_n(&event->pulse, __ATOMIC_SEQ_CST) != any->seen[i])
                        return i;

                    break;
                }
                default:
                    ERR("Invalid type %#x for obj %d.\n", ((struct event *)objs_shm[i])->msync_type, objs[i]);
                    assert(0);
                }
            }

            /* Looks like everything is contended, so wait. */

            if (timeout && !timeout->QuadPart)
            {
                /* Unlike esync, we already know that we've timed out, so we
                 * can avoid a syscall. */
                return STATUS_TIMEOUT;
            }

            if (alert_obj && single_wait)
                ret = msync_wait_single( alert_obj, alert_obj_shm, NULL, timeout ? &end : NULL, current_tid );
            else if (single_wait)
                ret = msync_wait_single( objs[0], objs_shm[0], any, timeout ? &end : NULL, current_tid );
            else
                ret = msync_wait_multiple( objs, objs_shm, any, alert_obj, alert_obj_shm, count,
                                           timeout ? &end : NULL, current_tid );

            if (ret == STATUS_TIMEOUT) return STATUS_TIMEOUT;
        } /* while (1) */
    }
    else
    {
        /* Wait-all is a little trickier to implement correctly. Fortunately,
         * it's not as common.
         *
         * The idea is basically just to wait in sequence on every object in the
         * set. Then when we're done, try to grab them all in a tight loop. If
         * that fails, release any resources we've grabbed (and yes, we can
         * reliably do this—it's just mutexes and semaphores that we have to
         * put back, and in both cases we just put back 1), and if any of that
         * fails we start over.
         *
         * What makes this inherently bad is that we might temporarily grab a
         * resource incorrectly. Hopefully it'll be quick (and hey, it won't
         * block on wineserver) so nobody will notice. Besides, consider: if
         * object A becomes signaled but someone grabs it before we can grab it
         * and everything else, then they could just as well have grabbed it
         * before it became signaled. Similarly if object A was signaled and we
         * were blocking on object B, then B becomes available and someone grabs
         * A before we can, then they might have grabbed A before B became
         * signaled. In either case anyone who tries to wait on A or B will be
         * waiting for an instant while we put things back. */

        struct thread_data *data = get_thread_data();
        NTSTATUS status = STATUS_SUCCESS;
        /* the states of the auto-reset events before this attempt took them */
        uint64_t events[MAXIMUM_WAIT_OBJECTS];

        while (1)
        {
            /* the mutexes this attempt took, a bit for each; the thread may
             * have owned others before */
            uint64_t taken, abandoned;

tryagain:
            taken = abandoned = 0;

            /* First step: try to wait on each object in sequence. */

            for (i = 0; i < count; i++)
            {
                if (((struct mutex *)objs_shm[i])->msync_type == MSYNC_MUTEX)
                {
                    struct mutex *mutex = (struct mutex *)objs_shm[i];

                    int tid;

                    /* an abandoned mutex is available too */
                    while ((tid = __atomic_load_n( &mutex->tid, __ATOMIC_SEQ_CST )) &&
                           tid != ~0 && tid != current_tid)
                    {
                        status = do_single_wait( objs[i], objs_shm[i], alert_obj, alert_obj_shm, timeout ? &end : NULL, current_tid );
                        if (status != STATUS_PENDING)
                            break;
                    }
                }
                else
                {
                    /* this works for semaphores too */
                    while (!is_available( objs_shm[i] ))
                    {
                        status = do_single_wait( objs[i], objs_shm[i], alert_obj, alert_obj_shm, timeout ? &end : NULL, current_tid );
                        if (status != STATUS_PENDING)
                            break;
                    }
                }

                if (status == STATUS_TIMEOUT) return STATUS_TIMEOUT;
                if (status == STATUS_USER_APC) goto userapc;
            }

            /* If we got here and we haven't timed out, that means all of the
             * handles were signaled. Check to make sure they still are. */
            for (i = 0; i < count; i++)
            {

                if (((struct mutex *)objs_shm[i])->msync_type == MSYNC_MUTEX)
                {
                    struct mutex *mutex = (struct mutex *)objs_shm[i];
                    int tid = __atomic_load_n( &mutex->tid, __ATOMIC_SEQ_CST );

                    if (tid && tid != ~0 && tid != current_tid)
                        goto tryagain;
                }
                else
                {
                    if (!is_available( objs_shm[i] ))
                        goto tryagain;
                }
            }

            /* Yep, still signaled. Now quick, grab everything. */
            defer_signals( data );
            for (i = 0; i < count; i++)
            {
                switch (((struct event *)objs_shm[i])->msync_type)
                {
                case MSYNC_MUTEX:
                {
                    struct mutex *mutex = (struct mutex *)objs_shm[i];
                    BOOL was_abandoned;

                    if (__atomic_load_n( &mutex->tid, __ATOMIC_SEQ_CST ) == current_tid)
                        break;
                    if (!take_mutex( mutex, current_tid, &was_abandoned ))
                        goto tooslow;
                    taken |= (uint64_t)1 << i;
                    if (was_abandoned)
                        abandoned |= (uint64_t)1 << i;
                    break;
                }
                case MSYNC_SEMAPHORE:
                {
                    struct semaphore *semaphore = (struct semaphore *)objs_shm[i];
                    int current, new;

                    new = __atomic_load_n( &semaphore->count, __ATOMIC_SEQ_CST );
                    while ((current = new))
                    {
                        if ((new = __sync_val_compare_and_swap( &semaphore->count, current, current - 1 )) == current)
                            break;
                    }
                    if (!current)
                        goto tooslow;
                    break;
                }
                case MSYNC_AUTO_EVENT:
                case MSYNC_AUTO_SERVER:
                    if (!(events[i] = take_auto_event( objs_shm[i], MSYNC_EVENT_TAKEN )))
                        goto tooslow;
                    break;
                default:
                    /* If a manual-reset event changed between there and
                     * here, it's shouldn't be a problem. */
                    break;
                }
            }

            /* If the thread was killed meanwhile, the server has abandoned
             * its mutexes already. Keep none that it took since. */
            if (__atomic_load_n( &data->msync_deferred, __ATOMIC_RELAXED ) == SIGQUIT) goto tooslow;

            /* If we got here, we successfully waited on every object.
             * Count the mutexes that we owned before once more. */
            for (i = 0; i < count; i++)
            {
                if (((struct mutex *)objs_shm[i])->msync_type == MSYNC_MUTEX && !(taken & ((uint64_t)1 << i)))
                    add_mutex_count( objs_shm[i], current_tid, 1 );
            }
            allow_signals( data );

            if (abandoned) return STATUS_ABANDONED;

            return STATUS_SUCCESS;

tooslow:
            for (--i; i >= 0; i--)
            {
                switch (((struct event *)objs_shm[i])->msync_type)
                {
                case MSYNC_MUTEX:
                {
                    uint64_t state = mutex_state( current_tid, 1 );

                    if (!(taken & ((uint64_t)1 << i)))
                        break;
                    /* a thread may have started to wait on it since */
                    if (change_mutex_state( objs_shm[i], &state, abandoned & ((uint64_t)1 << i) ? mutex_state( ~0, 0 ) : 0 ))
                        signal_all( objs_shm[i], objs[i] );
                    break;
                }
                case MSYNC_SEMAPHORE:
                {
                    struct semaphore *semaphore = (struct semaphore *)objs_shm[i];
                    int current = __atomic_load_n( &semaphore->count, __ATOMIC_SEQ_CST );

                    /* a release may have filled it up since */
                    while (current < semaphore->max &&
                           !__atomic_compare_exchange_n( &semaphore->count, &current, current + 1,
                                                         0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST )) {}
                    signal_all( semaphore, objs[i] );
                    break;
                }
                case MSYNC_AUTO_EVENT:
                case MSYNC_AUTO_SERVER:
                    put_back_auto_event( objs[i], objs_shm[i], events[i] );
                    break;
                default:
                    /* doesn't need to be put back */
                    break;
                }
            }
            allow_signals( data );
        } /* while (1) */
    } /* else (wait-all) */

    assert(0);  /* shouldn't reach here... */

userapc:
    if ((i = leave_any_wait( any, LEAVE_WITH_BOUND_RELEASE )) >= 0) return i;
    end_any_wait( any );

    /* We have to make a server call anyway to get the APC to execute, so just
     * delegate down to server_wait(). */
    ret = server_wait( NULL, 0, SELECT_INTERRUPTIBLE | SELECT_ALERTABLE, &zero );

    /* This can happen if we received a system APC, and the APC fd was woken up
     * before we got SIGUSR1. poll() doesn't return EINTR in that case. The
     * right thing to do seems to be to return STATUS_USER_APC anyway. */
    if (ret == STATUS_TIMEOUT) ret = STATUS_USER_APC;
    return ret;
}

NTSTATUS msync_wait_objs( const DWORD count, const int *objs, BOOLEAN wait_any,
                          int alert_obj, const LARGE_INTEGER *timeout )
{
    void *objs_shm[MAXIMUM_WAIT_OBJECTS];
    struct msync_any_wait any;
    NTSTATUS ret;
    int i;

    any.data = NULL;
    any.objs = objs;
    any.objs_shm = objs_shm;
    any.tid = GetCurrentThreadId();
    any.counted = 0;
    ret = wait_objs( count, objs, objs_shm, wait_any, alert_obj, timeout, &any );
    if (ret == STATUS_TIMEOUT && (i = leave_any_wait( &any, LEAVE_WITH_ANY_RELEASE )) >= 0) ret = i;
    end_any_wait( &any );
    return ret;
}

#else /* __APPLE__ */

int do_msync(void)
{
    return 0;
}

void msync_init(void)
{
}

void msync_close( int obj )
{
}

void msync_abort_thread( struct thread_data *data )
{
}

BOOL msync_defer_signal( struct thread_data *data, int signal )
{
    return FALSE;
}

uint64_t msync_suspend_wait( struct thread_data *data )
{
    return 0;
}

void msync_resume_wait( struct thread_data *data, uint64_t suspended )
{
}

BOOL msync_has_duplicates( const HANDLE *handles, const int *objs, int count )
{
    return FALSE;
}

#endif /* __APPLE__ */
