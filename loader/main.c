/*
 * Emulator initialisation code
 *
 * Copyright 2000 Alexandre Julliard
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

#include "config.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <unistd.h>
#include <dlfcn.h>
#include <limits.h>
#ifdef HAVE_SYS_SYSCTL_H
# include <sys/sysctl.h>
#endif
#ifdef __APPLE__
# include <crt_externs.h>
# include <dlfcn.h>
# include <mach-o/dyld.h>
# include <mach-o/getsect.h>
# include <spawn.h>
#endif

#include "main.h"

#if defined(__APPLE__) && !defined(HAVE_WINE_PRELOADER)

/* Not using the preloader (ARM64, or x86_64 with Xcode 15.3+):
 * On x86_64, PAGEZERO is one 4K page and then a zero-fill WINE_RESERVE
 * section is used to reserve the low 8GB of address space.
 *
 * On ARM64, PAGEZERO is used to reserve the low 8GB of address space.
 */
#ifdef __x86_64__
__asm__(".zerofill WINE_RESERVE,WINE_RESERVE");
static char __wine_reserve[0x1fffff000] __attribute__((section("WINE_RESERVE, WINE_RESERVE")));
#endif

static struct wine_preload_info preload_info[] =
{
#ifdef __x86_64__
    { __wine_reserve,  sizeof(__wine_reserve)  }, /*         0x1000 -    0x200000000: low 8GB */
#else
    { (void *)0x1000, 0 },                        /*         0x1000 - end of PAGEZERO */
#endif
    { 0, 0 }                                      /* end of list */
};

__attribute((visibility("default"))) struct wine_preload_info *wine_main_preload_info = preload_info;

static void init_reserved_areas(void)
{
    int i;

#ifndef __x86_64__
    Dl_info dli;
    /* Fill in the size of PAGEZERO */
    if (dladdr( __func__, &dli ))
    {
        unsigned long size = 0;
        getsegmentdata( dli.dli_fbase, "__PAGEZERO", &size );
        if (size)
            wine_main_preload_info[0].size = size - (intptr_t)wine_main_preload_info[0].addr;
    }
#endif

    for (i = 0; wine_main_preload_info[i].size != 0; i++)
    {
        /* Match how the preloader maps reserved areas: */
        if (mmap(wine_main_preload_info[i].addr, wine_main_preload_info[i].size, PROT_NONE,
                 MAP_FIXED | MAP_NORESERVE | MAP_PRIVATE | MAP_ANON, -1, 0) != wine_main_preload_info[i].addr)
        {
            fprintf( stderr, "wine: could not reserve the address space %p-%p: %s\n",
                     wine_main_preload_info[i].addr,
                     (char *)wine_main_preload_info[i].addr + wine_main_preload_info[i].size,
                     strerror( errno ));
            /* ntdll takes every listed area for reserved, so end the list here */
            wine_main_preload_info[i].size = 0;
            break;
        }
    }
}

#else

/* the preloader will set this variable */
const __attribute((visibility("default"))) struct wine_preload_info *wine_main_preload_info = NULL;

static void init_reserved_areas(void)
{
}

#endif

/* canonicalize path and return its directory name */
static char *realpath_dirname( const char *name )
{
    char *p, *fullpath = realpath( name, NULL );

    if (fullpath)
    {
        p = strrchr( fullpath, '/' );
        if (p == fullpath) p++;
        if (p) *p = 0;
    }
    return fullpath;
}

/* if string ends with tail, remove it */
static char *remove_tail( const char *str, const char *tail )
{
    size_t len = strlen( str );
    size_t tail_len = strlen( tail );
    char *ret;

    if (len < tail_len) return NULL;
    if (strcmp( str + len - tail_len, tail )) return NULL;
    ret = malloc( len - tail_len + 1 );
    memcpy( ret, str, len - tail_len );
    ret[len - tail_len] = 0;
    return ret;
}

/* build a path from the specified dir and name */
static char *build_path( const char *dir, const char *name )
{
    size_t len = strlen( dir );
    char *ret = malloc( len + strlen( name ) + 2 );

    memcpy( ret, dir, len );
    if (len && ret[len - 1] != '/') ret[len++] = '/';
    strcpy( ret + len, name );
    return ret;
}

static const char *get_self_exe(void)
{
#if defined(__linux__) || defined(__FreeBSD_kernel__) || defined(__NetBSD__)
    return "/proc/self/exe";
#elif defined (__FreeBSD__) || defined(__DragonFly__)
    static int pathname[] = { CTL_KERN, KERN_PROC, KERN_PROC_PATHNAME, -1 };
    size_t path_size = PATH_MAX;
    char *path = malloc( path_size );
    if (path && !sysctl( pathname, sizeof(pathname)/sizeof(pathname[0]), path, &path_size, NULL, 0 ))
        return path;
    free( path );
#elif defined(__APPLE__)
    uint32_t path_size = PATH_MAX;
    char *path = malloc( path_size );
    if (path && !_NSGetExecutablePath( path, &path_size ))
        return path;
    free( path );
#endif
    return NULL;
}

static void *try_dlopen( const char *argv0 )
{
    char *dir, *path, *p;
    void *handle;

    if (!argv0) return NULL;
    if (!(dir = realpath_dirname( argv0 ))) return NULL;

    if ((p = remove_tail( dir, "/loader" )))
        path = build_path( p, "dlls/ntdll/ntdll.so" );
#if defined(__APPLE__) && defined(__aarch64__)
    else if ((p = remove_tail( dir, "/loader/wine.app/Contents/MacOS" )))
        path = build_path( p, "dlls/ntdll/ntdll.so" );
    else if ((p = remove_tail( dir, "/Contents/MacOS" )))
        path = build_path( p, WINE_APP_TREE_DIR "/lib/wine/aarch64-unix/ntdll.so" );
#endif
    else
        path = build_path( dir, "ntdll.so" );

    handle = dlopen( path, RTLD_NOW | RTLD_NODELETE );
    free( p );
    free( dir );
    free( path );
    return handle;
}


#if defined(__APPLE__) && defined(__aarch64__)

extern char **environ;

static const char exec_marker[] = "__WINE_4K_EXEC";

/* exec the loader with 4K pages and exec_marker set; returns an error on failure */
static int exec_self_4k( char *argv[], const char **call )
{
    posix_spawnattr_t attr;
    char *exe;
    int err;

    errno = 0;
    *call = "executable path";
    /* keep the path the loader was started with, not its resolved path inside wine.app:
     * macOS takes the process's bundle from that path, and a loader started through a
     * symlink in another app has to stay part of that app. Outside a bundle, the process
     * takes its identifier from the Info.plist embedded in the loader. */
    if (!(exe = (char *)get_self_exe()))
        return errno ? errno : ENAMETOOLONG;  /* _NSGetExecutablePath sets no errno */

    *call = "posix_spawnattr_init";
    if (!(err = posix_spawnattr_init( &attr )))
    {
        if ((err = posix_spawnattr_setflags( &attr, POSIX_SPAWN_SETEXEC )))
            *call = "posix_spawnattr_setflags";
        else if ((err = posix_spawnattr_set_4k_page_size_np( &attr )))
            *call = "posix_spawnattr_set_4k_page_size_np";
        else if (setenv( exec_marker, "1", 1 ))
        {
            *call = "setenv";
            err = errno;
        }
        else
        {
            *call = "posix_spawn";
            err = posix_spawn( NULL, exe, NULL, &attr, argv, environ );
            unsetenv( exec_marker );
        }
        posix_spawnattr_destroy( &attr );
    }
    free( exe );
    return err;
}

/* Windows code expects 4K pages, and on 16K pages Wine has to merge four of them into one
 * host page. The kernel grants a process 4K pages at exec time when its binary has the
 * cross-architecture entitlement, so re-exec the loader with them, before anything is
 * mapped. A forked child keeps the page size; a plain exec drops it and comes back here.
 * ntdll starts new Wine processes with 4K pages, so this exec only runs for a loader started
 * from outside Wine, or through a plain exec such as a Unix spawn. A binary without the
 * entitlement would be killed in that exec, with no message, so first check that the low
 * reserved area can be mapped, which only the entitlement allows, and exit with an error
 * saying so otherwise. __WINE_4K_EXEC marks a re-exec'd loader, so that it stops instead of
 * exec'ing again if the page size did not change. It is removed at once, so no child
 * inherits it. */
static void exec_with_4k_pages( char *argv[] )
{
    const char *call, *reason = NULL;
    int err = 0, reexec = getenv( exec_marker ) != NULL;
    void *probe = (void *)0x10000;

    unsetenv( exec_marker );
    if (sysconf( _SC_PAGESIZE ) == 0x1000) return;

    errno = 0;
    if (reexec)
    {
        call = "exec with 4K pages";
        reason = "the page size is still not 4K";
    }
    else if (mmap( probe, 0x4000, PROT_NONE, MAP_FIXED | MAP_PRIVATE | MAP_ANON, -1, 0 ) != probe)
    {
        call = "mmap in the low reserved area";
        err = errno;
    }
    else err = exec_self_4k( argv, &call );

    fprintf( stderr, "wine: %s failed: %s\n", call, reason ? reason : strerror( err ));
    fprintf( stderr, "wine: the loader must run from the signed wine.app "
             "with the cross-architecture entitlement\n" );
    exit(1);
}

#endif

/**********************************************************************
 *           main
 */
int main( int argc, char *argv[] )
{
    void *handle;

#if defined(__APPLE__) && defined(__aarch64__)
    exec_with_4k_pages( argv );
#endif
    init_reserved_areas();

    if ((handle = try_dlopen( get_self_exe() )) ||
        (handle = try_dlopen( argv[0] )))
    {
        void (*init_func)(int, char **) = dlsym( handle, "__wine_main" );
        if (init_func) init_func( argc, argv );
        fprintf( stderr, "wine: __wine_main function not found in ntdll.so\n" );
        exit(1);
    }

    fprintf( stderr, "wine: could not load ntdll.so: %s\n", dlerror() );
    pthread_detach( pthread_self() );  /* force importing libpthread for OpenGL */
    exit(1);
}
