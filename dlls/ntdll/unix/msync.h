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

extern int do_msync(void);
extern void msync_init(void);
extern void msync_close( int obj );
extern void msync_abort_thread( struct thread_data *data );
extern BOOL msync_defer_signal( struct thread_data *data, int signal );
extern uint64_t msync_suspend_wait( struct thread_data *data );
extern void msync_resume_wait( struct thread_data *data, uint64_t suspended );
extern BOOL msync_has_duplicates( const HANDLE *handles, const int *objs, int count );

#ifdef __APPLE__

/* slot indices have 28 bits; messages use the bits above as flags */
#define MSYNC_MAX_SLOTS (1u << 28)

/* Operations on the clients' references, sent to wineserver's message
 * thread with the operation in msgh_id bits 8 and up, the low byte 0, and
 * the process id and slot index as the body. server/msync.h has the same
 * values. */
enum msync_op
{
    MSYNC_OP_GRAB = 1,
    MSYNC_OP_RELEASE = 2,
    MSYNC_OP_EXIT = 3,
};

enum msync_type
{
    MSYNC_SEMAPHORE = 1,
    MSYNC_AUTO_EVENT,
    MSYNC_MANUAL_EVENT,
    MSYNC_MUTEX,
    MSYNC_AUTO_SERVER,
    MSYNC_MANUAL_SERVER,
};

/* The first 64 bits of an auto-reset event, which are always changed
 * together. The event counts the threads that wait on it. A set or a pulse
 * releases one of them, as long as there are more of them than releases that
 * no thread has taken yet; any other set signals the event.
 *
 * The release of a set is open: any thread may take it, as it could take the
 * signaled state. That of a pulse, or of a set once a reset follows, is bound:
 * it is only for the threads that wait at that time, the old waiters. A thread
 * that starts to wait later is a new one. There are never more bound releases
 * than old waiters. When one more has to be bound, every old waiter is
 * released for good: the event no longer counts them, the new waiters become
 * the old ones, and the epoch goes up. A waiter remembers the epoch in which
 * it started to wait, so it can tell from the state alone whether there is a
 * release for it, and may sleep as long as the state stays the same. That
 * fails only for a thread that does not run while the epoch goes up by a
 * multiple of 2^23, or by one more.
 *
 * A wait for all that took the event puts it back if it cannot take the other
 * objects. It must not signal the event again after a reset or a pulse, so these
 * are counted, also when they find the event not signaled. The count wraps
 * around soon, so they also clear a flag that such a wait sets when it takes the
 * event. A reset is missed only if there were a multiple of 8 of them meanwhile
 * and another wait for all took the event after the last one.
 *
 * Whether an event is signaled is therefore the lowest bit of the slot's
 * first int, not the whole int. server/msync.h has the same. */
#define MSYNC_EVENT_SIGNALED  0x0000000000000001ull
#define MSYNC_EVENT_EPOCH     0x0000000000000002ull  /* wraps around within its bits */
#define MSYNC_EVENT_EPOCHS    0x0000000000fffffeull
#define MSYNC_EVENT_OPEN      0x0000000001000000ull  /* counts of 9 bits: open releases, */
#define MSYNC_EVENT_BOUND     0x0000000200000000ull  /* bound releases, */
#define MSYNC_EVENT_OLD       0x0000040000000000ull  /* old waiters */
#define MSYNC_EVENT_NEW       0x0008000000000000ull  /* and new waiters */
#define MSYNC_EVENT_MAX       0x1ffull
#define MSYNC_EVENT_TAKEN     0x1000000000000000ull  /* a wait for all took it since the last reset */
#define MSYNC_EVENT_RESET     0x2000000000000000ull  /* wraps around within its bits */
#define MSYNC_EVENT_RESETS    0xe000000000000000ull

static inline uint64_t msync_event_count( uint64_t state, uint64_t unit )
{
    return (state / unit) & MSYNC_EVENT_MAX;
}

static inline uint64_t msync_event_waiters( uint64_t state )
{
    return msync_event_count( state, MSYNC_EVENT_OLD ) + msync_event_count( state, MSYNC_EVENT_NEW );
}

static inline uint64_t msync_event_releases( uint64_t state )
{
    return msync_event_count( state, MSYNC_EVENT_OPEN ) + msync_event_count( state, MSYNC_EVENT_BOUND );
}

/* the state after a set */
static inline uint64_t msync_set_auto_event( uint64_t state )
{
    if (msync_event_waiters( state ) > msync_event_releases( state )) return state + MSYNC_EVENT_OPEN;
    return state | MSYNC_EVENT_SIGNALED;
}

/* Whether a set changes nothing, as the event is signaled and no waiter needs a
 * release. This holds for both types of events, so a set need not read the
 * type, which another thread's set may have moved to its core's cache again. In
 * a manual-reset event the count in the second word may look like waiters. */
static inline int msync_set_keeps_state( uint64_t state )
{
    return (state & MSYNC_EVENT_SIGNALED) && msync_event_waiters( state ) <= msync_event_releases( state );
}

/* The state with count more bound releases. There have to be as many waiters
 * without a release. */
static inline uint64_t msync_bind_releases( uint64_t state, uint64_t count )
{
    uint64_t room = msync_event_count( state, MSYNC_EVENT_OLD ) - msync_event_count( state, MSYNC_EVENT_BOUND );

    if (count <= room) return state + count * MSYNC_EVENT_BOUND;
    return (state & (MSYNC_EVENT_SIGNALED | MSYNC_EVENT_MAX * MSYNC_EVENT_OPEN | MSYNC_EVENT_TAKEN | MSYNC_EVENT_RESETS)) |
           ((state + MSYNC_EVENT_EPOCH) & MSYNC_EVENT_EPOCHS) |
           msync_event_count( state, MSYNC_EVENT_NEW ) * MSYNC_EVENT_OLD |
           (count - room) * MSYNC_EVENT_BOUND;
}

/* the state after a reset, or after a pulse that releases one more waiter; never the same as before */
static inline uint64_t msync_reset_auto_event( uint64_t state, int pulse )
{
    uint64_t count = msync_event_count( state, MSYNC_EVENT_OPEN ) + pulse;

    state &= ~(MSYNC_EVENT_SIGNALED | MSYNC_EVENT_MAX * MSYNC_EVENT_OPEN | MSYNC_EVENT_TAKEN);
    return msync_bind_releases( state + MSYNC_EVENT_RESET, count );
}

/* whether a thread that the event does not count may take it */
static inline int msync_event_available( uint64_t state )
{
    return !!(state & (MSYNC_EVENT_SIGNALED | MSYNC_EVENT_MAX * MSYNC_EVENT_OPEN));
}

/* the state after it did */
static inline uint64_t msync_event_take( uint64_t state )
{
    if (state & MSYNC_EVENT_SIGNALED) return state & ~MSYNC_EVENT_SIGNALED;
    return state - MSYNC_EVENT_OPEN;
}

/* The state after a wait for all put the event back, which had the state taken
 * before the wait took it. If the event was reset since, it stays that way, and
 * only the release of a thread that waited for it before is still due. */
static inline uint64_t msync_event_put_back( uint64_t state, uint64_t taken )
{
    if ((state & MSYNC_EVENT_TAKEN) && !((state ^ taken) & MSYNC_EVENT_RESETS)) return msync_set_auto_event( state );
    if ((taken & MSYNC_EVENT_SIGNALED) || msync_event_waiters( state ) <= msync_event_releases( state )) return state;
    return msync_bind_releases( state, 1 );
}

/* 0 for a new waiter, 1 for an old one, and more for one released for good */
static inline uint64_t msync_event_age( uint64_t state, unsigned int epoch )
{
    return ((state - epoch) & MSYNC_EVENT_EPOCHS) / MSYNC_EVENT_EPOCH;
}

/* whether a bound release is for a waiter that remembers the epoch */
static inline int msync_event_has_bound_release( uint64_t state, unsigned int epoch )
{
    uint64_t age = msync_event_age( state, epoch );

    return age > 1 || (age && msync_event_count( state, MSYNC_EVENT_BOUND ));
}

/* whether that waiter may take the event */
static inline int msync_event_has_release( uint64_t state, unsigned int epoch )
{
    return msync_event_has_bound_release( state, epoch ) || msync_event_available( state );
}

/* the state after it did */
static inline uint64_t msync_event_take_release( uint64_t state, unsigned int epoch )
{
    uint64_t age = msync_event_age( state, epoch );

    if (age > 1) return state;
    /* the others may not be allowed to take a bound one */
    if (age && msync_event_count( state, MSYNC_EVENT_BOUND )) return state - MSYNC_EVENT_OLD - MSYNC_EVENT_BOUND;
    state -= age ? MSYNC_EVENT_OLD : MSYNC_EVENT_NEW;
    if (msync_event_count( state, MSYNC_EVENT_OPEN )) return state - MSYNC_EVENT_OPEN;
    return state & ~MSYNC_EVENT_SIGNALED;
}

/* The state after a waiter left without the event. A bound release that no
 * other old waiter is left for goes with it: a new waiter must not get it, as
 * the event was not signaled since that began to wait. */
static inline uint64_t msync_event_leave( uint64_t state, unsigned int epoch )
{
    uint64_t age = msync_event_age( state, epoch );

    if (age > 1) return state;
    state -= age ? MSYNC_EVENT_OLD : MSYNC_EVENT_NEW;
    if (msync_event_count( state, MSYNC_EVENT_BOUND ) > msync_event_count( state, MSYNC_EVENT_OLD ))
        state -= MSYNC_EVENT_BOUND;
    /* an open release that no waiter is left for */
    if (msync_event_releases( state ) > msync_event_waiters( state ))
        state = (state - MSYNC_EVENT_OPEN) | MSYNC_EVENT_SIGNALED;
    return state;
}

/* The state once a waiter is suspended. It does not wait then. It stays counted
 * if there is a bound release for it, or if an open one would go with it: that
 * may be the one of a set or a pulse from before it was suspended. Another old
 * waiter does not make up for a bound one, as it may be about to leave with
 * another object. */
static inline uint64_t msync_event_suspend( uint64_t state, unsigned int epoch )
{
    uint64_t left;

    if (msync_event_has_bound_release( state, epoch )) return state;
    left = msync_event_leave( state, epoch );
    return msync_event_releases( left ) == msync_event_releases( state ) ? left : state;
}

/* The map of the tids, which the server shares with every client, has 16 bytes
 * for each thread, as tids are multiples of 4: the first int is for waits that
 * the server wakes, and the second is set once the server has ended the thread.
 *
 * Behind it is a record of the auto-reset events that count the thread, one
 * for each object of its wait, so that the server can take a thread's counts
 * back when it ends the thread, however that ends, and before others can see
 * that it did. A record has the slot index in its low bits and the epoch the
 * waiter remembers in its high int. Threads with a tid beyond the map's end
 * wait without being counted.
 *
 * While a record is marked as changing, the thread may or may not be counted.
 * The server then only clears the record, and the thread, which finds that,
 * ends the count itself once it runs. Others may see before that that the
 * thread ended. A process that ends itself waits for such threads, one that
 * another process ends does not. */
#define MSYNC_TID_MAP_SIZE    (64 * 1024 * 1024)  /* 24 bit tids */
#define MSYNC_COUNTED_THREADS 65536
#define MSYNC_COUNT_CHANGING  0x10000000ull
#define MSYNC_COUNT_VALID     0x20000000ull
#define MSYNC_SHM_TID_SIZE    (MSYNC_TID_MAP_SIZE + MSYNC_COUNTED_THREADS * MAXIMUM_WAIT_OBJECTS * sizeof(uint64_t))

static inline uint64_t *msync_thread_counts( int *tid_map, unsigned int tid )
{
    if (tid / 4 >= MSYNC_COUNTED_THREADS) return NULL;
    return (uint64_t *)((char *)tid_map + MSYNC_TID_MAP_SIZE) + tid / 4 * MAXIMUM_WAIT_OBJECTS;
}

/* The second int of a manual-reset event counts its pulses and the sets that
 * signaled it. A waiter is released once the count has changed, also if the
 * event was reset before it ran. The count changes together with the signaled
 * state, or a thread that starts to wait after the reset could still see it
 * change. */
#define MSYNC_EVENT_COUNT        0x0000000100000000ull

static inline uint64_t msync_set_manual_event( uint64_t state )
{
    if (state & MSYNC_EVENT_SIGNALED) return state;
    return (state + MSYNC_EVENT_COUNT) | MSYNC_EVENT_SIGNALED;
}

extern NTSTATUS msync_release_semaphore_obj( int obj, ULONG count, ULONG *prev_count );
extern NTSTATUS msync_query_semaphore_obj( int obj, SEMAPHORE_BASIC_INFORMATION *info );
extern NTSTATUS msync_set_event_obj( int obj, LONG *prev_state );
extern NTSTATUS msync_reset_event_obj( int obj, LONG *prev_state );
extern NTSTATUS msync_pulse_event_obj( int obj, LONG *prev_state );
extern NTSTATUS msync_query_event_obj( int obj, EVENT_BASIC_INFORMATION *info );
extern NTSTATUS msync_release_mutex_obj( int obj, LONG *prev_count );
extern NTSTATUS msync_query_mutex_obj( int obj, MUTANT_BASIC_INFORMATION *info );
extern NTSTATUS msync_wait_objs( const DWORD count, const int *objs, BOOLEAN wait_any,
                                 int alert_obj, const LARGE_INTEGER *timeout );

#endif /* __APPLE__ */
