/*
 * realloc for the loader app on ARM64 macOS
 *
 * Copyright 2026 Alexander Theißen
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

#if defined(__APPLE__) && defined(__aarch64__)

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <malloc/malloc.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>

/* libmalloc grows a block of over 2 MB in place with mach_vm_reallocate(), which the
 * kernel refuses in a process with 4K pages, as the loader runs: every realloc() that
 * grows such a block copies it. A buffer that grows in small steps then costs time
 * quadratic in its size; Metal reads the index of its shader cache that way, which
 * takes seconds once the cache is large. So a realloc() that grows a block to over 2 MB
 * asks for at least half again its old size, and one that shrinks a block of over 2 MB
 * to no less than half of it keeps the block as it is, where libmalloc would give back
 * the slack. A call for 1 MB or less, or one where both sizes are 2 MB or less, goes to
 * libmalloc as it is. */
#define HUGE_BLOCK_SIZE (2 * 1024 * 1024)

/* the size to ask libmalloc for, or 0 to keep the block */
static size_t realloc_size( void *ptr, size_t size )
{
    size_t old;

    if (!ptr || size <= HUGE_BLOCK_SIZE / 2) return size;
    old = malloc_size( ptr );
    if (old <= HUGE_BLOCK_SIZE && size <= HUGE_BLOCK_SIZE) return size;
    if (size <= old) return size >= old / 2 ? 0 : size;
    /* from the old size, as realloc() and malloc_type_realloc() reach each other
     * through the interposed symbols and a call can pass through here twice */
    if (old < SIZE_MAX / 3 && old + old / 2 > size) return old + old / 2;
    return size;
}

static void *wine_realloc( void *ptr, size_t size )
{
    size_t ask = realloc_size( ptr, size );
    void *ret;

    if (!ask) return ptr;
    if (ask != size && (ret = realloc( ptr, ask ))) return ret;
    return realloc( ptr, size );
}

static void *wine_malloc_type_realloc( void *ptr, size_t size, malloc_type_id_t type_id )
{
    size_t ask = realloc_size( ptr, size );
    void *ret;

    if (!ask) return ptr;
    if (ask != size && (ret = malloc_type_realloc( ptr, ask, type_id ))) return ret;
    return malloc_type_realloc( ptr, size, type_id );
}

/* dyld applies these to every image of the process, as the loader links this library */
static const struct
{
    const void *replacement;
    const void *replacee;
} interposers[] __attribute__((used, section("__DATA,__interpose"))) =
{
    { (const void *)wine_realloc, (const void *)realloc },
    { (const void *)wine_malloc_type_realloc, (const void *)malloc_type_realloc },
};

/* Grow a block of 1.5 MB to just over 2 MB with reallocf() and return its new size, or
 * 0 on failure. Our own calls to realloc() are not interposed, but reallocf() calls it
 * from libmalloc in the shared cache, through a binding that dyld patches as it does
 * Metal's: the block gets half again its old size only if the interposers apply. */
static size_t grow_past_huge( void )
{
    char *ptr = malloc( HUGE_BLOCK_SIZE * 3 / 4 );
    size_t ret;

    if (!ptr) return 0;
    memset( ptr, 1, HUGE_BLOCK_SIZE * 3 / 4 );
    if (!(ptr = reallocf( ptr, HUGE_BLOCK_SIZE + 0x18000 ))) return 0;
    ret = malloc_size( ptr );
    free( ptr );
    return ret;
}

/* With WINE_REALLOC_PROBE set, the loader process with 4K pages reports whether the
 * interposers apply, grows a mapping of over 2 MB the way libmalloc does, prints what
 * the kernel returned and exits, so that the bundle's smoke test notices when this
 * library stops working or is no longer needed. The value "simulate-fixed" reports
 * success whatever the kernel returned, to test that check. */
static void __attribute__((constructor)) realloc_probe( void )
{
    const char *probe = getenv( "WINE_REALLOC_PROBE" );
    const int flags = VM_FLAGS_ANYWHERE | VM_MAKE_TAG( VM_MEMORY_MALLOC_LARGE );
    mach_vm_address_t addr = 0, dst;
    mach_vm_size_t size = HUGE_BLOCK_SIZE + 0x4000;
    size_t grown;
    kern_return_t kr;

    if (!probe || sysconf( _SC_PAGESIZE ) != 0x1000) return;

    if (!(grown = grow_past_huge()))
    {
        fprintf( stderr, "winerealloc: reallocf failed\n" );
        _exit( 1 );
    }
    /* without the interposers, libmalloc gives the request rounded as malloc_good_size() says */
    fprintf( stderr, "winerealloc: interposers %s: a block of %d bytes grown to %d has %zu\n",
             grown > malloc_good_size( HUGE_BLOCK_SIZE + 0x18000 ) ? "applied" : "not applied",
             HUGE_BLOCK_SIZE * 3 / 4, HUGE_BLOCK_SIZE + 0x18000, grown );

    if ((kr = mach_vm_map( mach_task_self(), &addr, size, 0x3fffff, flags, MEMORY_OBJECT_NULL, 0,
                           FALSE, VM_PROT_DEFAULT, VM_PROT_ALL, VM_INHERIT_DEFAULT )))
    {
        fprintf( stderr, "winerealloc: mach_vm_map failed: %d (%s)\n", kr, mach_error_string( kr ));
        _exit( 1 );
    }
    memset( (void *)addr, 1, size );
    dst = addr;
    kr = mach_vm_reallocate( mach_task_self(), addr, size, &dst, size + 0x4000, 0x3fffff, 0, flags );
    if (!strcmp( probe, "simulate-fixed" )) kr = KERN_SUCCESS;
    fprintf( stderr, "winerealloc: mach_vm_reallocate with 4K pages: %d (%s)\n",
             kr, mach_error_string( kr ));
    _exit( 0 );
}

#endif /* __APPLE__ && __aarch64__ */
