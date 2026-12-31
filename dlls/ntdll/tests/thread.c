/*
 * Unit test suite for ntdll thread functions
 *
 * Copyright 2021 Paul Gofman for CodeWeavers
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
 *
 */

#include <stdarg.h>

#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "windef.h"
#include "winbase.h"
#include "winternl.h"
#include "wine/test.h"

static BOOL is_wow64;
static BOOL old_wow64;
static BOOL is_arm64_native_machine;

static NTSTATUS (WINAPI *pNtAllocateReserveObject)( HANDLE *, const OBJECT_ATTRIBUTES *, MEMORY_RESERVE_OBJECT_TYPE );
static NTSTATUS (WINAPI *pNtCreateThreadEx)( HANDLE *, ACCESS_MASK, OBJECT_ATTRIBUTES *,
                                             HANDLE, PRTL_THREAD_START_ROUTINE, void *,
                                             ULONG, ULONG_PTR, SIZE_T, SIZE_T, PS_ATTRIBUTE_LIST * );
static NTSTATUS  (WINAPI *pNtSuspendProcess)(HANDLE process);
static NTSTATUS  (WINAPI *pNtResumeProcess)(HANDLE process);
static NTSTATUS  (WINAPI *pNtQueueApcThreadEx)(HANDLE handle, HANDLE reserve_handle, PNTAPCFUNC func,
                                               ULONG_PTR arg1, ULONG_PTR arg2, ULONG_PTR arg3);
static NTSTATUS  (WINAPI *pNtQueueApcThreadEx2)(HANDLE handle, HANDLE reserve_handle, ULONG flags, PNTAPCFUNC func,
                                                ULONG_PTR arg1, ULONG_PTR arg2, ULONG_PTR arg3);
static NTSTATUS  (WINAPI *pRtlWow64GetProcessMachines)(HANDLE, WORD*, WORD*);
static LONGLONG  (WINAPI *pRtlGetSystemTimePrecise)(void);

#ifdef __x86_64__
static NTSTATUS (WINAPI *pNtAllocateVirtualMemoryEx)(HANDLE, PVOID *, SIZE_T *, ULONG, ULONG,
                                                     MEM_EXTENDED_PARAMETER *, ULONG);
#endif

static int * (CDECL *p_errno)(void);

static BOOL (WINAPI *pIsWow64Process)(HANDLE, PBOOL);

static void init_function_pointers(void)
{
    HMODULE hdll;
#define GET_FUNC(name) p##name = (void *)GetProcAddress( hdll, #name );
    hdll = GetModuleHandleA( "ntdll.dll" );
    GET_FUNC( NtAllocateReserveObject );
    GET_FUNC( NtCreateThreadEx );
    GET_FUNC( NtSuspendProcess );
    GET_FUNC( NtQueueApcThreadEx );
    GET_FUNC( NtQueueApcThreadEx2 );
    GET_FUNC( NtResumeProcess );
    GET_FUNC( RtlWow64GetProcessMachines );
    GET_FUNC( RtlGetSystemTimePrecise );
    GET_FUNC( _errno );

#ifdef __x86_64__
    GET_FUNC( NtAllocateVirtualMemoryEx );
#endif

    hdll = GetModuleHandleA( "kernel32.dll" );
    GET_FUNC( IsWow64Process );
#undef GET_FUNC
}

static void CALLBACK test_NtCreateThreadEx_proc(void *param)
{
}

static void test_dbg_hidden_thread_creation(void)
{
    RTL_USER_PROCESS_PARAMETERS *params;
    PS_CREATE_INFO create_info;
    PS_ATTRIBUTE_LIST ps_attr;
    WCHAR path[MAX_PATH + 4];
    HANDLE process, thread;
    UNICODE_STRING imageW;
    BOOLEAN dbg_hidden;
    NTSTATUS status;

    if (!pNtCreateThreadEx)
    {
        win_skip( "NtCreateThreadEx is not available.\n" );
        return;
    }

    status = pNtCreateThreadEx( &thread, THREAD_ALL_ACCESS, NULL, GetCurrentProcess(), test_NtCreateThreadEx_proc,
                                NULL, THREAD_CREATE_FLAGS_CREATE_SUSPENDED, 0, 0, 0, NULL );
    ok( status == STATUS_SUCCESS, "Got unexpected status %#lx.\n", status );

    dbg_hidden = 0xcc;
    status = NtQueryInformationThread( thread, ThreadHideFromDebugger, &dbg_hidden, sizeof(dbg_hidden), NULL );
    ok( status == STATUS_SUCCESS, "Got unexpected status %#lx.\n", status );
    ok( !dbg_hidden, "Got unexpected dbg_hidden %#x.\n", dbg_hidden );

    status = NtResumeThread( thread, NULL );
    ok( status == STATUS_SUCCESS, "Got unexpected status %#lx.\n", status );
    WaitForSingleObject( thread, INFINITE );
    CloseHandle( thread );

    status = pNtCreateThreadEx( &thread, THREAD_ALL_ACCESS, NULL, GetCurrentProcess(), test_NtCreateThreadEx_proc,
                                NULL, THREAD_CREATE_FLAGS_CREATE_SUSPENDED | THREAD_CREATE_FLAGS_HIDE_FROM_DEBUGGER,
                                0, 0, 0, NULL );
    ok( status == STATUS_SUCCESS, "Got unexpected status %#lx.\n", status );

    dbg_hidden = 0xcc;
    status = NtQueryInformationThread( thread, ThreadHideFromDebugger, &dbg_hidden, sizeof(dbg_hidden), NULL );
    ok( status == STATUS_SUCCESS, "Got unexpected status %#lx.\n", status );
    ok( dbg_hidden == 1, "Got unexpected dbg_hidden %#x.\n", dbg_hidden );

    status = NtResumeThread( thread, NULL );
    ok( status == STATUS_SUCCESS, "Got unexpected status %#lx.\n", status );
    WaitForSingleObject( thread, INFINITE );
    CloseHandle( thread );

    lstrcpyW( path, L"\\??\\" );
    GetModuleFileNameW( NULL, path + 4, MAX_PATH );

    RtlInitUnicodeString( &imageW, path );

    memset( &ps_attr, 0, sizeof(ps_attr) );
    ps_attr.Attributes[0].Attribute = PS_ATTRIBUTE_IMAGE_NAME;
    ps_attr.Attributes[0].Size = lstrlenW(path) * sizeof(WCHAR);
    ps_attr.Attributes[0].ValuePtr = path;
    ps_attr.TotalLength = sizeof(ps_attr);

    status = RtlCreateProcessParametersEx( &params, &imageW, NULL, NULL,
                                           NULL, NULL, NULL, NULL,
                                           NULL, NULL, PROCESS_PARAMS_FLAG_NORMALIZED );
    ok( status == STATUS_SUCCESS, "Got unexpected status %#lx.\n", status );

    /* NtCreateUserProcess() may return STATUS_INVALID_PARAMETER with some uninitialized data in create_info. */
    memset( &create_info, 0, sizeof(create_info) );
    create_info.Size = sizeof(create_info);

    status = NtCreateUserProcess( &process, &thread, PROCESS_ALL_ACCESS, THREAD_ALL_ACCESS,
                                  NULL, NULL, 0, THREAD_CREATE_FLAGS_CREATE_SUSPENDED
                                  | THREAD_CREATE_FLAGS_HIDE_FROM_DEBUGGER, params,
                                  &create_info, &ps_attr );
    ok( status == STATUS_INVALID_PARAMETER, "Got unexpected status %#lx.\n", status );
    status = NtCreateUserProcess( &process, &thread, PROCESS_ALL_ACCESS, THREAD_ALL_ACCESS,
                                  NULL, NULL, 0, THREAD_CREATE_FLAGS_CREATE_SUSPENDED, params,
                                  &create_info, &ps_attr );
    ok( status == STATUS_SUCCESS, "Got unexpected status %#lx.\n", status );
    status = NtTerminateProcess( process, 0 );
    ok( status == STATUS_SUCCESS, "Got unexpected status %#lx.\n", status );
    CloseHandle( process );
    CloseHandle( thread );
}

struct unique_teb_thread_args
{
    TEB *teb;
    HANDLE running_event;
    HANDLE quit_event;
};

static void CALLBACK test_unique_teb_proc(void *param)
{
    struct unique_teb_thread_args *args = param;
    args->teb = NtCurrentTeb();
    SetEvent( args->running_event );
    WaitForSingleObject( args->quit_event, INFINITE );
}

static void test_unique_teb(void)
{
    HANDLE threads[2], running_events[2];
    struct unique_teb_thread_args args1, args2;
    NTSTATUS status;

    if (!pNtCreateThreadEx)
    {
        win_skip( "NtCreateThreadEx is not available.\n" );
        return;
    }

    args1.running_event = running_events[0] = CreateEventW( NULL, FALSE, FALSE, NULL );
    ok( args1.running_event != NULL, "CreateEventW failed %lu.\n", GetLastError() );

    args2.running_event = running_events[1] = CreateEventW( NULL, FALSE, FALSE, NULL );
    ok( args2.running_event != NULL, "CreateEventW failed %lu.\n", GetLastError() );

    args1.quit_event = args2.quit_event = CreateEventW( NULL, TRUE, FALSE, NULL );
    ok( args1.quit_event != NULL, "CreateEventW failed %lu.\n", GetLastError() );

    status = pNtCreateThreadEx( &threads[0], THREAD_ALL_ACCESS, NULL, GetCurrentProcess(), test_unique_teb_proc,
                                &args1, 0, 0, 0, 0, NULL );
    ok( status == STATUS_SUCCESS, "Got unexpected status %#lx.\n", status );

    status = pNtCreateThreadEx( &threads[1], THREAD_ALL_ACCESS, NULL, GetCurrentProcess(), test_unique_teb_proc,
                                &args2, 0, 0, 0, 0, NULL );
    ok( status == STATUS_SUCCESS, "Got unexpected status %#lx.\n", status );

    WaitForMultipleObjects( 2, running_events, TRUE, INFINITE );
    SetEvent( args1.quit_event );

    WaitForMultipleObjects( 2, threads, TRUE, INFINITE );
    CloseHandle( threads[0] );
    CloseHandle( threads[1] );
    CloseHandle( args1.running_event );
    CloseHandle( args2.running_event );
    CloseHandle( args1.quit_event );

    ok( NtCurrentTeb() != args1.teb, "Multiple threads have TEB %p.\n", args1.teb );
    ok( NtCurrentTeb() != args2.teb, "Multiple threads have TEB %p.\n", args2.teb );
    ok( args1.teb != args2.teb, "Multiple threads have TEB %p.\n", args1.teb );
}

static void test_errno(void)
{
    int val;

    if (!p_errno)
    {
        win_skip( "_errno not available\n" );
        return;
    }
    ok( NtCurrentTeb()->Peb->TlsBitmap->Buffer[0] & (1 << 16), "TLS entry 16 not allocated\n" );
    *p_errno() = 0xdead;
    val = PtrToLong( TlsGetValue( 16 ));
    ok( val == 0xdead, "wrong value %x\n", val );
    *p_errno() = 0xbeef;
    val = PtrToLong( TlsGetValue( 16 ));
    ok( val == 0xbeef, "wrong value %x\n", val );
}

static void test_NtCreateUserProcess(void)
{
    RTL_USER_PROCESS_PARAMETERS *params;
    PS_CREATE_INFO create_info;
    PS_ATTRIBUTE_LIST ps_attr;
    WCHAR path[MAX_PATH + 4];
    HANDLE process, thread;
    UNICODE_STRING imageW;
    NTSTATUS status;

    lstrcpyW( path, L"\\??\\" );
    GetModuleFileNameW( NULL, path + 4, MAX_PATH );

    RtlInitUnicodeString( &imageW, path );

    memset( &ps_attr, 0, sizeof(ps_attr) );
    ps_attr.Attributes[0].Attribute = PS_ATTRIBUTE_IMAGE_NAME;
    ps_attr.Attributes[0].Size = lstrlenW(path) * sizeof(WCHAR);
    ps_attr.Attributes[0].ValuePtr = path;
    ps_attr.TotalLength = sizeof(ps_attr);

    status = RtlCreateProcessParametersEx( &params, &imageW, NULL, NULL,
                                           NULL, NULL, NULL, NULL,
                                           NULL, NULL, PROCESS_PARAMS_FLAG_NORMALIZED );
    ok( status == STATUS_SUCCESS, "Got unexpected status %#lx.\n", status );

    memset( &create_info, 0, sizeof(create_info) );
    create_info.Size = sizeof(create_info);
    status = NtCreateUserProcess( &process, &thread, PROCESS_TERMINATE | PROCESS_QUERY_INFORMATION, SYNCHRONIZE,
                                  NULL, NULL, 0, THREAD_CREATE_FLAGS_CREATE_SUSPENDED, params,
                                  &create_info, &ps_attr );
    ok( status == STATUS_SUCCESS, "Got unexpected status %#lx.\n", status );
    status = NtTerminateProcess( process, 0 );
    ok( status == STATUS_SUCCESS, "Got unexpected status %#lx.\n", status );
    CloseHandle( process );
    CloseHandle( thread );
}

static void terminate_subprocess( int phase )
{
    NTSTATUS status;

    switch (phase)
    {
    case 1:
        status = NtTerminateProcess( NULL, 0xdead );
        ok( !status, "NtTerminateProcess failed: %#lx\n", status );
        NtTerminateProcess( NULL, 2 );
        break;
    case 2:
        status = NtTerminateProcess( NULL, 2 );
        ok( !status, "NtTerminateProcess failed: %#lx\n", status );
        NtTerminateProcess( GetCurrentProcess(), 0xdead );
        break;
    default:
        NtTerminateProcess( GetCurrentProcess(), 0xdead );
        break;
    }

    ok( 0, "NtTerminateProcess should not return\n" );
}

static void test_NtTerminateProcess(void)
{
    char **argv;
    BOOL res;
    int i;

    winetest_get_mainargs( &argv );

    for (i = 0; i < 3; i++)
    {
        STARTUPINFOA si = { sizeof(si) };
        PROCESS_INFORMATION pi;
        char cmdline[MAX_PATH];
        DWORD exit_code, ret;

        sprintf( cmdline, "%s %s terminate %d", argv[0], argv[1], i );

        res = CreateProcessA( NULL, cmdline, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi );
        ok( res, "CreateProcessA failed: %lu\n", GetLastError() );

        ret = WaitForSingleObject( pi.hProcess, 10000 );
        ok( ret == 0, "wait failed %lx\n", ret );
        GetExitCodeProcess( pi.hProcess, &exit_code );
        ok( exit_code == 0xdead, "wrong exit code %lx\n", exit_code );
        CloseHandle( pi.hProcess );
        CloseHandle( pi.hThread );
    }
}

/* the number of exceptions the child raised and the code of the first one */
static LONG *exit_exceptions;

static LONG CALLBACK exit_exception_handler( EXCEPTION_POINTERS *ptrs )
{
    InterlockedCompareExchange( &exit_exceptions[1], ptrs->ExceptionRecord->ExceptionCode, 0 );
    InterlockedIncrement( &exit_exceptions[0] );
    return EXCEPTION_CONTINUE_SEARCH;
}

static DWORD WINAPI exit_in_call_proc( void *arg )
{
    LONG *started = arg;

    InterlockedIncrement( started );
    for (;;) pRtlGetSystemTimePrecise();
    return 0;
}

static DWORD WINAPI compute_proc( void *arg )
{
    for (;;) InterlockedIncrement( (LONG *)arg );
    return 0;
}

/* terminate threads inside a call, another thread can still be suspended */
static void terminate_in_call(void)
{
    LONG started, computed = 0;
    HANDLE other, thread;
    CONTEXT context;
    unsigned int i;

    if (!(other = CreateThread( NULL, 0, compute_proc, &computed, 0, NULL ))) ExitProcess( 4 );
    for (i = 0; i < 100; i++)
    {
        started = 0;
        if (!(thread = CreateThread( NULL, 0, exit_in_call_proc, &started, 0, NULL ))) ExitProcess( 5 );
        while (!InterlockedCompareExchange( &started, 0, 0 )) Sleep( 0 );
        if (i % 2) Sleep( 1 );
        TerminateThread( thread, 0 );
        if (WaitForSingleObject( thread, 5000 )) ExitProcess( 6 );
        CloseHandle( thread );

        if (SuspendThread( other ) == ~0u) ExitProcess( 7 );
        context.ContextFlags = CONTEXT_CONTROL;
        if (!GetThreadContext( other, &context )) ExitProcess( 8 );
        ResumeThread( other );
    }
}

static void exit_in_call_subprocess( const char *mode, const char *name )
{
    LONG started = 0;
    HANDLE mapping;
    unsigned int i;

    if (!(mapping = OpenFileMappingA( FILE_MAP_WRITE, FALSE, name ))) ExitProcess( 1 );
    if (!(exit_exceptions = MapViewOfFile( mapping, FILE_MAP_WRITE, 0, 0, 0 ))) ExitProcess( 2 );
    AddVectoredExceptionHandler( TRUE, exit_exception_handler );
    if (!strcmp( mode, "terminate_thread" ))
    {
        terminate_in_call();
        TerminateProcess( GetCurrentProcess(), 0x55 );
    }
    for (i = 0; i < 8; i++)
    {
        HANDLE thread = CreateThread( NULL, 0, exit_in_call_proc, &started, 0, NULL );
        if (!thread) ExitProcess( 3 );
        CloseHandle( thread );
    }
    while (InterlockedCompareExchange( &started, 0, 0 ) < 8) Sleep( 1 );

    if (!strcmp( mode, "exit" )) ExitProcess( 0x55 );
    TerminateProcess( GetCurrentProcess(), 0x55 );
}

/* The process ends while its other threads are inside a short call into the
 * system, here the unix call of RtlGetSystemTimePrecise() on Wine. */
static void test_exit_in_call(void)
{
    static const struct
    {
        const char *mode;
        unsigned int runs;
    }
    tests[] =
    {
        { "exit", 200 },
        { "terminate", 100 },
        { "terminate_thread", 1 },
    };
    char cmdline[MAX_PATH + 64], name[64], **argv;
    unsigned int i, j, failed, excepted;
    DWORD code, failed_code, first_exception;
    HANDLE mapping;
    LONG *shared;
    BOOL res, hung = FALSE;

    if (!pRtlGetSystemTimePrecise)
    {
        win_skip( "RtlGetSystemTimePrecise is not available\n" );
        return;
    }

    winetest_get_mainargs( &argv );
    sprintf( name, "winetest_exit_in_call_%lu", GetCurrentProcessId() );
    mapping = CreateFileMappingA( INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, 4096, name );
    ok( mapping != NULL, "CreateFileMappingA failed, error %lu\n", GetLastError() );
    shared = MapViewOfFile( mapping, FILE_MAP_WRITE, 0, 0, 0 );
    ok( shared != NULL, "MapViewOfFile failed, error %lu\n", GetLastError() );
    if (!shared) return;

    /* one child that does not end fails the test, the others are not run */
    for (i = 0; i < ARRAY_SIZE(tests) && !hung; i++)
    {
        failed = excepted = 0;
        failed_code = first_exception = 0;
        for (j = 0; j < tests[i].runs && !hung; j++)
        {
            STARTUPINFOA si = { sizeof(si) };
            PROCESS_INFORMATION pi;
            DWORD ret;

            shared[0] = shared[1] = 0;
            sprintf( cmdline, "%s %s exit_in_call %s %s", argv[0], argv[1], tests[i].mode, name );
            res = CreateProcessA( NULL, cmdline, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi );
            ok( res, "CreateProcessA failed, error %lu\n", GetLastError() );
            if (!res) break;
            ret = WaitForSingleObject( pi.hProcess, 10000 );
            ok( !ret, "%s: run %u did not end, ret %#lx\n", tests[i].mode, j, ret );
            if (ret)
            {
                TerminateProcess( pi.hProcess, 1 );
                WaitForSingleObject( pi.hProcess, 1000 );
                hung = TRUE;
            }
            GetExitCodeProcess( pi.hProcess, &code );
            if (code != 0x55)
            {
                failed++;
                failed_code = code;
            }
            if (shared[0])
            {
                if (!excepted++) first_exception = shared[1];
            }
            CloseHandle( pi.hProcess );
            CloseHandle( pi.hThread );
        }
        ok( !failed, "%s: %u of %u runs ended with another exit code, last %#lx\n",
            tests[i].mode, failed, j, failed_code );
        ok( !excepted, "%s: %u of %u runs raised an exception, first code %#lx\n",
            tests[i].mode, excepted, j, first_exception );
    }

    UnmapViewOfFile( shared );
    CloseHandle( mapping );
}

#ifndef __x86_64__
struct bad_context
{
    CONTEXT *context;
    LONG done;
    BOOL ret;
    DWORD error;
};

static DWORD WINAPI bad_context_proc( void *arg )
{
    struct bad_context *bad = arg;

    SetLastError( 0xdeadbeef );
    bad->ret = SetThreadContext( GetCurrentThread(), bad->context );
    bad->error = GetLastError();
    InterlockedIncrement( &bad->done );
    while (InterlockedCompareExchange( &bad->done, 0, 0 ) == 1) {}
    return 0;
}

static DWORD WINAPI suspend_proc( void *thread )
{
    CONTEXT context = { .ContextFlags = CONTEXT_CONTROL };
    BOOL ret;

    if (SuspendThread( thread ) == ~0u) return 0;
    ret = GetThreadContext( thread, &context );
    ResumeThread( thread );
    return ret;
}

/* a thread that set its context from a bad pointer can still be suspended */
static void test_bad_context(void)
{
#ifdef __i386__
    static const DWORD flags = CONTEXT_EXTENDED_REGISTERS, offset = offsetof( CONTEXT, ExtendedRegisters[256] );
#else
    static const DWORD flags = CONTEXT_FLOATING_POINT, offset = offsetof( CONTEXT, Fpcr );
#endif
    struct bad_context bad = { 0 };
    HANDLE thread, suspend;
    DWORD ret, old;
    char *mem;

    mem = VirtualAlloc( NULL, 0x20000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE );
    ok( mem != NULL, "VirtualAlloc failed, error %lu\n", GetLastError() );
    ret = VirtualProtect( mem + 0x10000, 0x10000, PAGE_NOACCESS, &old );
    ok( ret, "VirtualProtect failed, error %lu\n", GetLastError() );
    bad.context = (CONTEXT *)(mem + 0x10000 - offset);
    bad.context->ContextFlags = flags;

    thread = CreateThread( NULL, 0, bad_context_proc, &bad, 0, NULL );
    ok( thread != NULL, "CreateThread failed, error %lu\n", GetLastError() );
    while (!InterlockedCompareExchange( &bad.done, 0, 0 )) Sleep( 1 );
    ok( !bad.ret, "SetThreadContext succeeded\n" );
    ok( bad.error == ERROR_NOACCESS, "got error %lu\n", bad.error );

    suspend = CreateThread( NULL, 0, suspend_proc, thread, 0, NULL );
    ok( suspend != NULL, "CreateThread failed, error %lu\n", GetLastError() );
    ret = WaitForSingleObject( suspend, 5000 );
    ok( !ret, "the thread was not suspended, ret %#lx\n", ret );
    if (!ret)
    {
        GetExitCodeThread( suspend, &ret );
        ok( ret, "GetThreadContext failed\n" );
    }
    InterlockedIncrement( &bad.done );
    ret = WaitForSingleObject( thread, 5000 );
    ok( !ret, "the thread did not end, ret %#lx\n", ret );
    CloseHandle( suspend );
    CloseHandle( thread );
    VirtualFree( mem, 0, MEM_RELEASE );
}
#endif  /* __x86_64__ */

static void CALLBACK test_thread_bypass_process_freeze_proc(void *param)
{
    pNtSuspendProcess(NtCurrentProcess());
    /* The current process will be suspended forever here if THREAD_CREATE_FLAGS_BYPASS_PROCESS_FREEZE is nonfunctional. */
    pNtResumeProcess(NtCurrentProcess());
}

static void test_thread_bypass_process_freeze(void)
{
    HANDLE thread;
    NTSTATUS status;

    if (is_wow64 && is_arm64_native_machine)
    {
        skip( "Skipping process suspend test broken under ARM64 WOW64.\n" );
        return;
    }

    if (!pNtCreateThreadEx || !pNtSuspendProcess || !pNtResumeProcess)
    {
        win_skip( "NtCreateThreadEx/NtSuspendProcess/NtResumeProcess are not available.\n" );
        return;
    }

    status = pNtCreateThreadEx( &thread, THREAD_ALL_ACCESS, NULL, GetCurrentProcess(), test_thread_bypass_process_freeze_proc,
                                NULL, THREAD_CREATE_FLAGS_BYPASS_PROCESS_FREEZE, 0, 0, 0, NULL );
    ok( status == STATUS_SUCCESS ||
        broken(status == STATUS_INVALID_PARAMETER_7) /* <= Win10-1809 */,
        "Got unexpected status %#lx.\n", status );

    WaitForSingleObject( thread, INFINITE );
    CloseHandle( thread );
}

static void CALLBACK apc_func( ULONG_PTR arg1, ULONG_PTR arg2, ULONG_PTR arg3 )
{
}

static void test_NtQueueApcThreadEx(void)
{
    NTSTATUS status, expected;
    HANDLE reserve;

    if (!pNtQueueApcThreadEx)
    {
        win_skip( "NtQueueApcThreadEx is not available.\n" );
        return;
    }

    status = pNtQueueApcThreadEx( GetCurrentThread(), (HANDLE)QUEUE_USER_APC_CALLBACK_DATA_CONTEXT, apc_func, 0x1234, 0x5678, 0xdeadbeef );
    ok( status == STATUS_INVALID_HANDLE, "got %#lx, expected %#lx.\n", status, STATUS_INVALID_HANDLE );

    status = pNtQueueApcThreadEx( GetCurrentThread(), (HANDLE)QUEUE_USER_APC_FLAGS_SPECIAL_USER_APC, apc_func, 0x1234, 0x5678, 0xdeadbeef );
    todo_wine_if(old_wow64)
    ok( status == STATUS_SUCCESS || status == STATUS_INVALID_HANDLE /* wow64 and win64 on Win version before Win10 1809 */,
        "got %#lx.\n", status );

    status = pNtQueueApcThreadEx( GetCurrentThread(), GetCurrentThread(), apc_func, 0x1234, 0x5678, 0xdeadbeef );
    ok( status == STATUS_OBJECT_TYPE_MISMATCH, "got %#lx.\n", status );

    status = pNtAllocateReserveObject( &reserve, NULL, MemoryReserveObjectTypeUserApc );
    ok( status == STATUS_SUCCESS, "Got unexpected status %#lx.\n", status );
    status = pNtQueueApcThreadEx( GetCurrentThread(), reserve, apc_func, 0x1234, 0x5678, 0xdeadbeef );
    ok( !status, "got %#lx.\n", status );
    status = pNtQueueApcThreadEx( GetCurrentThread(), reserve, apc_func, 0x1234, 0x5678, 0xdeadbeef );
    ok( status == STATUS_INVALID_PARAMETER_2, "got %#lx.\n", status );
    SleepEx( 0, TRUE );
    status = pNtQueueApcThreadEx( GetCurrentThread(), reserve, apc_func, 0x1234, 0x5678, 0xdeadbeef );
    ok( !status, "got %#lx.\n", status );

    NtClose( reserve );

    status = pNtAllocateReserveObject( &reserve, NULL, MemoryReserveObjectTypeIoCompletion );
    ok( status == STATUS_SUCCESS, "Got unexpected status %#lx.\n", status );
    status = pNtQueueApcThreadEx( GetCurrentThread(), reserve, apc_func, 0x1234, 0x5678, 0xdeadbeef );
    ok( status == STATUS_OBJECT_TYPE_MISMATCH, "got %#lx.\n", status );
    NtClose( reserve );

    SleepEx( 0, TRUE );

    if (!pNtQueueApcThreadEx2)
    {
        win_skip( "NtQueueApcThreadEx2 is not available.\n" );
        return;
    }
    expected = is_wow64 ? STATUS_NOT_SUPPORTED : STATUS_SUCCESS;
    status = pNtQueueApcThreadEx2( GetCurrentThread(), NULL, QUEUE_USER_APC_FLAGS_SPECIAL_USER_APC, apc_func, 0x1234, 0x5678, 0xdeadbeef );
    ok( status == expected, "got %#lx, expected %#lx.\n", status, expected );

    status = pNtQueueApcThreadEx2( GetCurrentThread(), (HANDLE)QUEUE_USER_APC_CALLBACK_DATA_CONTEXT, 0, apc_func, 0x1234, 0x5678, 0xdeadbeef );
    ok( status == STATUS_INVALID_HANDLE, "got %#lx.\n", status );

    SleepEx( 0, TRUE );
}

static void extract_resource(const char *name, const char *type, const char *path)
{
    DWORD written;
    HANDLE file;
    HRSRC res;
    void *ptr;

    file = CreateFileA(path, GENERIC_READ|GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, 0);
    ok(file != INVALID_HANDLE_VALUE, "file creation failed, at %s, error %ld\n", path, GetLastError());

    res = FindResourceA(NULL, name, type);
    ok( res != 0, "couldn't find resource\n" );
    ptr = LockResource( LoadResource( GetModuleHandleA(NULL), res ));
    WriteFile( file, ptr, SizeofResource( GetModuleHandleA(NULL), res ), &written, NULL );
    ok( written == SizeofResource( GetModuleHandleA(NULL), res ), "couldn't write resource\n" );
    CloseHandle( file );
}

struct skip_thread_attach_args
{
    BOOL teb_flag;
    PVOID teb_tls_pointer;
    PVOID teb_fls_slots;
};

static void CALLBACK test_skip_thread_attach_proc(void *param)
{
    struct skip_thread_attach_args *args = param;
    args->teb_flag = NtCurrentTeb()->SkipThreadAttach;
    args->teb_tls_pointer = NtCurrentTeb()->ThreadLocalStoragePointer;
    args->teb_fls_slots = NtCurrentTeb()->FlsSlots;
}

static void test_skip_thread_attach(void)
{
    BOOL *seen_thread_attach, *seen_thread_detach;
    struct skip_thread_attach_args args;
    HANDLE thread;
    NTSTATUS status;
    char path_dll_local[MAX_PATH + 11];
    char path_tmp[MAX_PATH];
    HMODULE module;

    if (!pNtCreateThreadEx)
    {
        win_skip( "NtCreateThreadEx is not available.\n" );
        return;
    }

    GetTempPathA(sizeof(path_tmp), path_tmp);

    sprintf(path_dll_local, "%s%s", path_tmp, "testdll.dll");
    extract_resource("testdll.dll", "TESTDLL", path_dll_local);

    module = LoadLibraryA(path_dll_local);
    if (!module) {
        trace("Could not load testdll.\n");
        goto delete;
    }

    seen_thread_attach = (BOOL *)GetProcAddress(module, "seen_thread_attach");
    seen_thread_detach = (BOOL *)GetProcAddress(module, "seen_thread_detach");

    ok( !*seen_thread_attach, "Unexpected\n" );
    ok( !*seen_thread_detach, "Unexpected\n" );

    status = pNtCreateThreadEx( &thread, THREAD_ALL_ACCESS, NULL, GetCurrentProcess(), test_skip_thread_attach_proc,
                                &args, THREAD_CREATE_FLAGS_SKIP_THREAD_ATTACH, 0, 0, 0, NULL );
    ok( status == STATUS_SUCCESS, "Got unexpected status %#lx.\n", status );

    WaitForSingleObject( thread, INFINITE );

    CloseHandle( thread );

    ok( !*seen_thread_attach, "Unexpected\n" );
    ok( !*seen_thread_detach, "Unexpected\n" );
    ok( args.teb_flag, "Unexpected\n" );
    ok( !args.teb_tls_pointer, "Unexpected\n" );
    ok( !args.teb_fls_slots, "Unexpected\n" );

    FreeLibrary(module);
delete:
    DeleteFileA(path_dll_local);
}

struct test_arm64_skip_load_init_args
{
    USHORT teb_same_teb_flags;
};

static void test_arm64_skip_loader_init(void)
{
    static ULONG native_code[] =
    {
        0xd282fdc2, /* mov x2, #0x17ee */
        0x78626a41, /* ldrh w1, [x18, x2]   (NtCurrentTeb()->SameTebFlags) */
        0x79000001, /* strh w1, [x0]        (args->teb_same_teb_flags)     */
        0xd65f03c0, /* ret */
    };

    struct test_arm64_skip_load_init_args args;
    HANDLE thread;
    NTSTATUS status;
    void *code_mem = NULL;
#ifdef __x86_64__
    MEM_EXTENDED_PARAMETER param = { 0 };
    SIZE_T code_size = 0x10000;

    param.Type = MemExtendedParameterAttributeFlags;
    param.ULong64 = MEM_EXTENDED_PARAMETER_EC_CODE;
    if (!pNtAllocateVirtualMemoryEx ||
        pNtAllocateVirtualMemoryEx( GetCurrentProcess(), &code_mem, &code_size, MEM_RESERVE | MEM_COMMIT,
                                    PAGE_EXECUTE_READWRITE, &param, 1 ))
    {
        trace("NtAllocateVirtualMemoryEx failed\n");
        return;

    }
#else
    code_mem = VirtualAlloc( NULL, 65536, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE );
    if (!code_mem)
    {
        trace("VirtualAlloc failed\n");
        return;
    }
#endif
    if (!pNtCreateThreadEx)
    {
        win_skip( "NtCreateThreadEx is not available.\n" );
        return;
    }

    memcpy( code_mem, native_code, sizeof(native_code) );

    status = pNtCreateThreadEx( &thread, THREAD_ALL_ACCESS, NULL, GetCurrentProcess(), (PRTL_THREAD_START_ROUTINE)code_mem,
                                &args, THREAD_CREATE_FLAGS_SKIP_THREAD_ATTACH | THREAD_CREATE_FLAGS_SKIP_LOADER_INIT, 0, 0, 0, NULL );

    ok( status == STATUS_SUCCESS, "Got unexpected status %#lx.\n", status );

    WaitForSingleObject( thread, INFINITE );

    ok( (args.teb_same_teb_flags & 0x4008) == 0x4008, "wrong value %x\n", args.teb_same_teb_flags );

    CloseHandle( thread );
}

#ifdef __aarch64__

static NTSTATUS (WINAPI *p__wine_unix_spawnvp)( char * const argv[], int wait );

struct unix_call
{
    char **argv;
    LONG returned;  /* the unix call returned into unix_call_proc() */
};

static DWORD WINAPI unix_call_proc( void *arg )
{
    struct unix_call *call = arg;

    p__wine_unix_spawnvp( call->argv, TRUE );
    InterlockedExchange( &call->returned, 1 );
    return 0;
}

/* start a thread that waits inside a unix call until the hold file is gone */
static HANDLE start_unix_call( struct unix_call *call, const WCHAR *hold, const WCHAR *started )
{
    HANDLE thread, file;
    unsigned int i;

    file = CreateFileW( hold, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL );
    ok( file != INVALID_HANDLE_VALUE, "CreateFileW failed, error %lu\n", GetLastError() );
    CloseHandle( file );
    DeleteFileW( started );
    thread = CreateThread( NULL, 0, unix_call_proc, call, 0, NULL );
    ok( thread != NULL, "CreateThread failed, error %lu\n", GetLastError() );
    for (i = 0; i < 500 && GetFileAttributesW( started ) == INVALID_FILE_ATTRIBUTES; i++) Sleep( 10 );
    ok( GetFileAttributesW( started ) != INVALID_FILE_ATTRIBUTES, "the unix call did not start\n" );
    return thread;
}

/* A thread killed while it runs the host code of a unix call ends when the
 * call returns, as a thread killed in kernel mode on Windows ends when it
 * returns to user mode. Its object is signaled only then, or after a second
 * when the call does not return. */
static void test_terminate_in_unix_call(void)
{
    WCHAR temp[MAX_PATH], hold[MAX_PATH], started[MAX_PATH];
    char script[3 * MAX_PATH + 128], *unix_hold, *unix_started;
    char *argv[] = { (char *)"/bin/sh", (char *)"-c", script, NULL };
    struct unix_call call1 = { argv }, call2 = { argv };
    char * (CDECL *pwine_get_unix_file_name)( const WCHAR * );
    DWORD ret, code, start, elapsed;
    ULONG terminated;
    NTSTATUS status;
    HANDLE thread;

    p__wine_unix_spawnvp = (void *)GetProcAddress( GetModuleHandleA( "ntdll.dll" ), "__wine_unix_spawnvp" );
    pwine_get_unix_file_name = (void *)GetProcAddress( GetModuleHandleA( "kernel32.dll" ),
                                                       "wine_get_unix_file_name" );
    if (!p__wine_unix_spawnvp || !pwine_get_unix_file_name)
    {
        win_skip( "no unix calls\n" );
        return;
    }

    GetTempPathW( ARRAY_SIZE(temp), temp );
    GetTempFileNameW( temp, L"uch", 0, hold );
    GetTempFileNameW( temp, L"ucs", 0, started );
    unix_hold = pwine_get_unix_file_name( hold );
    unix_started = pwine_get_unix_file_name( started );
    ok( unix_hold && unix_started, "wine_get_unix_file_name failed\n" );
    if (!unix_hold || !unix_started) return;
    /* the shell keeps the call for 10 seconds at most */
    sprintf( script, "touch '%s'; i=0; while [ -e '%s' ] && [ $i -lt 200 ]; do sleep 0.05; i=$((i+1)); done",
             unix_started, unix_hold );

    /* the call returns after the kill */
    thread = start_unix_call( &call1, hold, started );
    start = GetTickCount();
    ok( TerminateThread( thread, 0xdead ), "TerminateThread failed, error %lu\n", GetLastError() );
    ret = WaitForSingleObject( thread, 200 );
    ok( ret == WAIT_TIMEOUT, "the thread was signaled inside its unix call, ret %#lx\n", ret );
    ok( GetExitCodeThread( thread, &code ), "GetExitCodeThread failed, error %lu\n", GetLastError() );
    ok( code == STILL_ACTIVE, "got exit code %#lx\n", code );
    terminated = 0;
    status = NtQueryInformationThread( thread, ThreadIsTerminated, &terminated, sizeof(terminated), NULL );
    ok( !status, "NtQueryInformationThread failed, status %#lx\n", status );
    ok( terminated == 1, "got terminated %lu\n", terminated );
    ret = SuspendThread( thread );
    ok( ret == ~0u, "SuspendThread returned %lu\n", ret );
    ok( GetLastError() == ERROR_ACCESS_DENIED, "got error %lu\n", GetLastError() );
    DeleteFileW( hold );
    ret = WaitForSingleObject( thread, 5000 );
    elapsed = GetTickCount() - start;
    ok( ret == WAIT_OBJECT_0, "the thread did not end after its unix call returned, ret %#lx\n", ret );
    ok( elapsed < 800, "the thread was signaled after %lu ms, not when its call returned\n", elapsed );
    ok( GetExitCodeThread( thread, &code ), "GetExitCodeThread failed, error %lu\n", GetLastError() );
    ok( code == 0xdead, "got exit code %#lx\n", code );
    /* the shell polls every 50 ms */
    Sleep( 300 );
    ok( !call1.returned, "the killed thread returned from its unix call\n" );
    CloseHandle( thread );

    /* the call does not return within the limit */
    thread = start_unix_call( &call2, hold, started );
    ok( TerminateThread( thread, 0xbeef ), "TerminateThread failed, error %lu\n", GetLastError() );
    start = GetTickCount();
    ret = WaitForSingleObject( thread, 5000 );
    elapsed = GetTickCount() - start;
    ok( ret == WAIT_OBJECT_0, "the thread was not signaled after the limit, ret %#lx\n", ret );
    ok( elapsed >= 800 && elapsed < 3000, "the thread was signaled after %lu ms\n", elapsed );
    ok( GetExitCodeThread( thread, &code ), "GetExitCodeThread failed, error %lu\n", GetLastError() );
    ok( code == 0xbeef, "got exit code %#lx\n", code );
    /* the call returns and the thread then ends */
    DeleteFileW( hold );
    Sleep( 300 );
    ok( !call2.returned, "the killed thread returned from its unix call\n" );
    CloseHandle( thread );

    DeleteFileW( started );
    HeapFree( GetProcessHeap(), 0, unix_hold );
    HeapFree( GetProcessHeap(), 0, unix_started );
}

static DWORD WINAPI spin_proc( void *arg )
{
    for (;;) YieldProcessor();
    return 0;
}

static LONG terminate_twice_ready;

/* arg is the thread to end before the process, if any */
static DWORD WINAPI terminate_twice_proc( void *arg )
{
    InterlockedIncrement( &terminate_twice_ready );
    while (ReadNoFence( &terminate_twice_ready ) < 2) YieldProcessor();
    if (arg) NtTerminateThread( arg, 0x41 );
    NtTerminateProcess( GetCurrentProcess(), 0x42 );
    return 0;
}

/* another process, or the job of the process, ends it */
static void terminate_outside_subprocess( const char *mode, const char *exe )
{
    STARTUPINFOA si = { sizeof(si) };
    PROCESS_INFORMATION pi;
    char cmdline[MAX_PATH + 50];
    HANDLE thread, job;
    BOOL ret;

    /* a thread that is in no wait, the other thread is in one or in a server call */
    thread = CreateThread( NULL, 0, spin_proc, NULL, 0, NULL );
    if (!strcmp( mode, "job" ))
    {
        job = CreateJobObjectW( NULL, NULL );
        ret = AssignProcessToJobObject( job, GetCurrentProcess() ) && TerminateJobObject( job, 0x42 );
    }
    else
    {
        sprintf( cmdline, "\"%s\" thread terminate_other %lu", exe, GetCurrentProcessId() );
        ret = CreateProcessA( NULL, cmdline, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi );
    }
    if (thread && ret) Sleep( 10000 );
    NtTerminateProcess( GetCurrentProcess(), 1 );
}

static void terminate_other_subprocess( DWORD pid )
{
    HANDLE process = OpenProcess( PROCESS_TERMINATE, FALSE, pid );

    TerminateProcess( process, 0x42 );
}

static void terminate_twice_subprocess( const char *mode )
{
    BOOL end_both = !strcmp( mode, "thread" );
    HANDLE thread, self = NULL;

    if (end_both) self = OpenThread( THREAD_TERMINATE, FALSE, GetCurrentThreadId() );
    thread = CreateThread( NULL, 0, terminate_twice_proc, self, 0, NULL );
    if (!thread || (end_both && !self)) NtTerminateProcess( GetCurrentProcess(), 1 );
    terminate_twice_proc( strcmp( mode, "process" ) ? thread : NULL );
}

/* The unix process has the exit code too when two threads end it, or each other, at the same moment, or
 * when one ends the thread that is ending the process. That is the exit code of the ended thread then, if
 * it still ends the process. The same goes for a process that is ended from outside. */
static void test_terminate_twice( const char *mode )
{
    char * (CDECL *pwine_get_unix_file_name)( const WCHAR * );
    WCHAR loader[MAX_PATH], exe[MAX_PATH];
    char *argv[] = { NULL, NULL, (char *)"thread", (char *)"terminate_twice", (char *)mode, NULL };
    NTSTATUS status;
    unsigned int i;

    p__wine_unix_spawnvp = (void *)GetProcAddress( GetModuleHandleA( "ntdll.dll" ), "__wine_unix_spawnvp" );
    pwine_get_unix_file_name = (void *)GetProcAddress( GetModuleHandleA( "kernel32.dll" ),
                                                       "wine_get_unix_file_name" );
    if (!p__wine_unix_spawnvp || !pwine_get_unix_file_name ||
        !GetEnvironmentVariableW( L"WINELOADER", loader, ARRAY_SIZE(loader) ))
    {
        win_skip( "no unix calls\n" );
        return;
    }

    GetModuleFileNameW( NULL, exe, ARRAY_SIZE(exe) );
    argv[0] = pwine_get_unix_file_name( loader );
    argv[1] = pwine_get_unix_file_name( exe );
    ok( argv[0] && argv[1], "wine_get_unix_file_name failed\n" );
    for (i = 0; argv[0] && argv[1] && i < 10; i++)
    {
        status = p__wine_unix_spawnvp( argv, TRUE );
        ok( status == 0x42 || (status == 0x41 && !strcmp( mode, "ender" )),
            "%s %u: got unix exit code %#lx\n", mode, i, status );
    }
    HeapFree( GetProcessHeap(), 0, argv[0] );
    HeapFree( GetProcessHeap(), 0, argv[1] );
}

#endif

START_TEST(thread)
{
    char **argv;
    int argc;

    init_function_pointers();

    if (!pIsWow64Process || !pIsWow64Process( GetCurrentProcess(), &is_wow64 )) is_wow64 = FALSE;
    if (is_wow64)
    {
        TEB64 *teb64 = ULongToPtr( NtCurrentTeb()->GdiBatchCount );

        if (teb64)
        {
            PEB64 *peb64 = ULongToPtr(teb64->Peb);
            old_wow64 = !peb64->LdrData;
        }
    }

    if (pRtlWow64GetProcessMachines)
    {
        USHORT current, native;
        is_arm64_native_machine = !pRtlWow64GetProcessMachines( GetCurrentProcess(), &current, &native ) &&
                                  native == IMAGE_FILE_MACHINE_ARM64;
        if (is_arm64_native_machine) test_arm64_skip_loader_init();
    }

    argc = winetest_get_mainargs( &argv );
    if (argc > 3 && !strcmp( argv[2], "terminate" ))
    {
        terminate_subprocess( atoi( argv[3] ));
        return;
    }
    if (argc > 4 && !strcmp( argv[2], "exit_in_call" ))
    {
        exit_in_call_subprocess( argv[3], argv[4] );
        return;
    }
#ifdef __aarch64__
    if (argc > 3 && !strcmp( argv[2], "terminate_twice" ))
    {
        if (!strcmp( argv[3], "other" ) || !strcmp( argv[3], "job" ))
            terminate_outside_subprocess( argv[3], argv[0] );
        else
            terminate_twice_subprocess( argv[3] );
        return;
    }
    if (argc > 3 && !strcmp( argv[2], "terminate_other" ))
    {
        terminate_other_subprocess( atoi( argv[3] ));
        return;
    }
#endif

    test_dbg_hidden_thread_creation();
    test_unique_teb();
    test_errno();
    test_NtCreateUserProcess();
    test_NtTerminateProcess();
    test_exit_in_call();
#ifndef __x86_64__
    test_bad_context();
#endif
    test_thread_bypass_process_freeze();
    test_NtQueueApcThreadEx();
    test_skip_thread_attach();
#ifdef __aarch64__
    test_terminate_in_unix_call();
    test_terminate_twice( "process" );
    test_terminate_twice( "thread" );
    test_terminate_twice( "ender" );
    test_terminate_twice( "other" );
    test_terminate_twice( "job" );
#endif
}
