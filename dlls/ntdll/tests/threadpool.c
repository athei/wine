/*
 * Unit test suite for thread pool functions
 *
 * Copyright 2015-2016 Sebastian Lackner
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

#include <stdarg.h>

#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "windef.h"
#include "winbase.h"
#include "winternl.h"
#include "tlhelp32.h"
#include "wine/test.h"

static NTSTATUS (WINAPI *pTpAllocCleanupGroup)(TP_CLEANUP_GROUP **);
static NTSTATUS (WINAPI *pTpAllocIoCompletion)(TP_IO **,HANDLE,PTP_IO_CALLBACK,void *,TP_CALLBACK_ENVIRON *);
static NTSTATUS (WINAPI *pTpAllocPool)(TP_POOL **,PVOID);
static NTSTATUS (WINAPI *pTpAllocTimer)(TP_TIMER **,PTP_TIMER_CALLBACK,PVOID,TP_CALLBACK_ENVIRON *);
static NTSTATUS (WINAPI *pTpAllocWait)(TP_WAIT **,PTP_WAIT_CALLBACK,PVOID,TP_CALLBACK_ENVIRON *);
static NTSTATUS (WINAPI *pTpAllocWork)(TP_WORK **,PTP_WORK_CALLBACK,PVOID,TP_CALLBACK_ENVIRON *);
static NTSTATUS (WINAPI *pTpCallbackMayRunLong)(TP_CALLBACK_INSTANCE *);
static VOID     (WINAPI *pTpCallbackReleaseSemaphoreOnCompletion)(TP_CALLBACK_INSTANCE *,HANDLE,DWORD);
static void     (WINAPI *pTpCancelAsyncIoOperation)(TP_IO *);
static VOID     (WINAPI *pTpDisassociateCallback)(TP_CALLBACK_INSTANCE *);
static BOOL     (WINAPI *pTpIsTimerSet)(TP_TIMER *);
static VOID     (WINAPI *pTpPostWork)(TP_WORK *);
static NTSTATUS (WINAPI *pTpQueryPoolStackInformation)(TP_POOL *,TP_POOL_STACK_INFORMATION *);
static VOID     (WINAPI *pTpReleaseCleanupGroup)(TP_CLEANUP_GROUP *);
static VOID     (WINAPI *pTpReleaseCleanupGroupMembers)(TP_CLEANUP_GROUP *,BOOL,PVOID);
static void     (WINAPI *pTpReleaseIoCompletion)(TP_IO *);
static VOID     (WINAPI *pTpReleasePool)(TP_POOL *);
static VOID     (WINAPI *pTpReleaseTimer)(TP_TIMER *);
static VOID     (WINAPI *pTpReleaseWait)(TP_WAIT *);
static VOID     (WINAPI *pTpReleaseWork)(TP_WORK *);
static VOID     (WINAPI *pTpSetPoolMaxThreads)(TP_POOL *,DWORD);
static NTSTATUS (WINAPI *pTpSetPoolStackInformation)(TP_POOL *,TP_POOL_STACK_INFORMATION *);
static VOID     (WINAPI *pTpSetTimer)(TP_TIMER *,LARGE_INTEGER *,LONG,LONG);
static BOOL     (WINAPI *pTpSetTimerEx)(TP_TIMER *,LARGE_INTEGER *,LONG,LONG);
static VOID     (WINAPI *pTpSetWait)(TP_WAIT *,HANDLE,LARGE_INTEGER *);
static NTSTATUS (WINAPI *pTpSimpleTryPost)(PTP_SIMPLE_CALLBACK,PVOID,TP_CALLBACK_ENVIRON *);
static void     (WINAPI *pTpStartAsyncIoOperation)(TP_IO *);
static void     (WINAPI *pTpWaitForIoCompletion)(TP_IO *,BOOL);
static VOID     (WINAPI *pTpWaitForTimer)(TP_TIMER *,BOOL);
static VOID     (WINAPI *pTpWaitForWait)(TP_WAIT *,BOOL);
static VOID     (WINAPI *pTpWaitForWork)(TP_WORK *,BOOL);

static void (WINAPI *pCancelThreadpoolIo)(TP_IO *);
static void (WINAPI *pCloseThreadpoolIo)(TP_IO *);
static TP_IO *(WINAPI *pCreateThreadpoolIo)(HANDLE, PTP_WIN32_IO_CALLBACK, void *, TP_CALLBACK_ENVIRON *);
static void (WINAPI *pStartThreadpoolIo)(TP_IO *);
static void (WINAPI *pWaitForThreadpoolIoCallbacks)(TP_IO *, BOOL);

#define GET_PROC(func) \
    do \
    { \
        p ## func = (void *)GetProcAddress(module, #func); \
        if (!p ## func) trace("Failed to get address for %s\n", #func); \
    } \
    while (0)

static BOOL init_threadpool(void)
{
    HMODULE module = GetModuleHandleA("ntdll");
    GET_PROC(TpAllocCleanupGroup);
    GET_PROC(TpAllocIoCompletion);
    GET_PROC(TpAllocPool);
    GET_PROC(TpAllocTimer);
    GET_PROC(TpAllocWait);
    GET_PROC(TpAllocWork);
    GET_PROC(TpCallbackMayRunLong);
    GET_PROC(TpCallbackReleaseSemaphoreOnCompletion);
    GET_PROC(TpCancelAsyncIoOperation);
    GET_PROC(TpDisassociateCallback);
    GET_PROC(TpIsTimerSet);
    GET_PROC(TpPostWork);
    GET_PROC(TpQueryPoolStackInformation);
    GET_PROC(TpReleaseCleanupGroup);
    GET_PROC(TpReleaseCleanupGroupMembers);
    GET_PROC(TpReleaseIoCompletion);
    GET_PROC(TpReleasePool);
    GET_PROC(TpReleaseTimer);
    GET_PROC(TpReleaseWait);
    GET_PROC(TpReleaseWork);
    GET_PROC(TpSetPoolMaxThreads);
    GET_PROC(TpSetPoolStackInformation);
    GET_PROC(TpSetTimer);
    GET_PROC(TpSetTimerEx);
    GET_PROC(TpSetWait);
    GET_PROC(TpSimpleTryPost);
    GET_PROC(TpStartAsyncIoOperation);
    GET_PROC(TpWaitForIoCompletion);
    GET_PROC(TpWaitForTimer);
    GET_PROC(TpWaitForWait);
    GET_PROC(TpWaitForWork);

    module = GetModuleHandleA("kernel32");
    GET_PROC(CancelThreadpoolIo);
    GET_PROC(CloseThreadpoolIo);
    GET_PROC(CreateThreadpoolIo);
    GET_PROC(StartThreadpoolIo);
    GET_PROC(WaitForThreadpoolIoCallbacks);

    if (!pTpAllocPool)
    {
        win_skip("Threadpool functions not supported, skipping tests\n");
        return FALSE;
    }

    return TRUE;
}

#undef NTDLL_GET_PROC


static DWORD CALLBACK rtl_work_cb(void *userdata)
{
    HANDLE semaphore = userdata;
    ReleaseSemaphore(semaphore, 1, NULL);
    return 0;
}

static void test_RtlQueueWorkItem(void)
{
    HANDLE semaphore;
    NTSTATUS status;
    DWORD result;

    semaphore = CreateSemaphoreA(NULL, 0, 1, NULL);
    ok(semaphore != NULL, "CreateSemaphoreA failed %lu\n", GetLastError());

    status = RtlQueueWorkItem(rtl_work_cb, semaphore, WT_EXECUTEDEFAULT);
    ok(!status, "RtlQueueWorkItem failed with status %lx\n", status);
    result = WaitForSingleObject(semaphore, 1000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);

    status = RtlQueueWorkItem(rtl_work_cb, semaphore, WT_EXECUTEINIOTHREAD);
    ok(!status, "RtlQueueWorkItem failed with status %lx\n", status);
    result = WaitForSingleObject(semaphore, 1000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);

    status = RtlQueueWorkItem(rtl_work_cb, semaphore, WT_EXECUTEINPERSISTENTTHREAD);
    ok(!status, "RtlQueueWorkItem failed with status %lx\n", status);
    result = WaitForSingleObject(semaphore, 1000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);

    status = RtlQueueWorkItem(rtl_work_cb, semaphore, WT_EXECUTELONGFUNCTION);
    ok(!status, "RtlQueueWorkItem failed with status %lx\n", status);
    result = WaitForSingleObject(semaphore, 1000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);

    status = RtlQueueWorkItem(rtl_work_cb, semaphore, WT_TRANSFER_IMPERSONATION);
    ok(!status, "RtlQueueWorkItem failed with status %lx\n", status);
    result = WaitForSingleObject(semaphore, 1000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);

    CloseHandle(semaphore);
}

struct rtl_wait_info
{
    HANDLE semaphore1;
    HANDLE semaphore2;
    DWORD wait_result;
    DWORD threadid;
    LONG userdata;
};

static void CALLBACK rtl_wait_cb(void *userdata, BOOLEAN timeout)
{
    struct rtl_wait_info *info = userdata;
    DWORD result;

    if (!timeout)
        InterlockedIncrement(&info->userdata);
    else
        InterlockedExchangeAdd(&info->userdata, 0x10000);
    info->threadid = GetCurrentThreadId();
    ReleaseSemaphore(info->semaphore1, 1, NULL);

    if (info->semaphore2)
    {
        result = WaitForSingleObject(info->semaphore2, 200);
        ok(result == info->wait_result, "expected %lu, got %lu\n", info->wait_result, result);
        ReleaseSemaphore(info->semaphore1, 1, NULL);
    }
}

static HANDLE rtl_wait_apc_semaphore;

static void CALLBACK rtl_wait_apc_cb(ULONG_PTR userdata)
{
    if (rtl_wait_apc_semaphore)
        ReleaseSemaphore(rtl_wait_apc_semaphore, 1, NULL);
}

static void test_RtlRegisterWait(void)
{
    HANDLE wait1, event, thread;
    struct rtl_wait_info info;
    HANDLE semaphores[2];
    NTSTATUS status;
    DWORD result, threadid;

    semaphores[0] = CreateSemaphoreW(NULL, 0, 2, NULL);
    ok(semaphores[0] != NULL, "failed to create semaphore\n");
    semaphores[1] = CreateSemaphoreW(NULL, 0, 1, NULL);
    ok(semaphores[1] != NULL, "failed to create semaphore\n");
    info.semaphore1 = semaphores[0];
    info.semaphore2 = NULL;

    event = CreateEventW(NULL, FALSE, FALSE, NULL);
    ok(event != NULL, "failed to create event\n");

    /* basic test for RtlRegisterWait and RtlDeregisterWait */
    wait1 = NULL;
    info.userdata = 0;
    status = RtlRegisterWait(&wait1, semaphores[1], rtl_wait_cb, &info, INFINITE, WT_EXECUTEDEFAULT);
    ok(!status, "RtlRegisterWait failed with status %lx\n", status);
    ok(wait1 != NULL, "expected wait1 != NULL\n");
    status = RtlDeregisterWait(wait1);
    ok(!status, "RtlDeregisterWait failed with status %lx\n", status);
    ok(info.userdata == 0, "expected info.userdata = 0, got %lu\n", info.userdata);

    /* infinite timeout, signal the semaphore two times */
    info.userdata = 0;
    status = RtlRegisterWait(&wait1, semaphores[1], rtl_wait_cb, &info, INFINITE, WT_EXECUTEDEFAULT);
    ok(!status, "RtlRegisterWait failed with status %lx\n", status);
    ReleaseSemaphore(semaphores[1], 1, NULL);
    result = WaitForSingleObject(semaphores[0], 100);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    ok(info.userdata == 1, "expected info.userdata = 1, got %lu\n", info.userdata);
    ReleaseSemaphore(semaphores[1], 1, NULL);
    result = WaitForSingleObject(semaphores[0], 100);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    ok(info.userdata == 2, "expected info.userdata = 2, got %lu\n", info.userdata);
    result = WaitForSingleObject(semaphores[1], 0);
    ok(result == WAIT_TIMEOUT, "WaitForSingleObject returned %lu\n", result);
    Sleep(50);
    status = RtlDeregisterWait(wait1);
    ok(!status, "RtlDeregisterWait failed with status %lx\n", status);

    /* repeat test with WT_EXECUTEONLYONCE */
    info.userdata = 0;
    status = RtlRegisterWait(&wait1, semaphores[1], rtl_wait_cb, &info, INFINITE, WT_EXECUTEONLYONCE);
    ok(!status, "RtlRegisterWait failed with status %lx\n", status);
    ReleaseSemaphore(semaphores[1], 1, NULL);
    result = WaitForSingleObject(semaphores[0], 100);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    ok(info.userdata == 1, "expected info.userdata = 1, got %lu\n", info.userdata);
    ReleaseSemaphore(semaphores[1], 1, NULL);
    result = WaitForSingleObject(semaphores[0], 100);
    ok(result == WAIT_TIMEOUT, "WaitForSingleObject returned %lu\n", result);
    ok(info.userdata == 1, "expected info.userdata = 1, got %lu\n", info.userdata);
    result = WaitForSingleObject(semaphores[1], 0);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    Sleep(50);
    status = RtlDeregisterWait(wait1);
    ok(!status, "RtlDeregisterWait failed with status %lx\n", status);

    /* finite timeout, no event */
    info.userdata = 0;
    status = RtlRegisterWait(&wait1, semaphores[1], rtl_wait_cb, &info, 200, WT_EXECUTEDEFAULT);
    ok(!status, "RtlRegisterWait failed with status %lx\n", status);
    result = WaitForSingleObject(semaphores[0], 100);
    ok(result == WAIT_TIMEOUT, "WaitForSingleObject returned %lu\n", result);
    ok(info.userdata == 0, "expected info.userdata = 0, got %lu\n", info.userdata);
    result = WaitForSingleObject(semaphores[0], 200);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    ok(info.userdata == 0x10000, "expected info.userdata = 0x10000, got %lu\n", info.userdata);
    result = WaitForSingleObject(semaphores[1], 0);
    ok(result == WAIT_TIMEOUT, "WaitForSingleObject returned %lu\n", result);
    Sleep(50);
    status = RtlDeregisterWait(wait1);
    ok(!status, "RtlDeregisterWait failed with status %lx\n", status);

    /* finite timeout, with event */
    info.userdata = 0;
    status = RtlRegisterWait(&wait1, semaphores[1], rtl_wait_cb, &info, 200, WT_EXECUTEDEFAULT);
    ok(!status, "RtlRegisterWait failed with status %lx\n", status);
    result = WaitForSingleObject(semaphores[0], 100);
    ok(result == WAIT_TIMEOUT, "WaitForSingleObject returned %lu\n", result);
    ok(info.userdata == 0, "expected info.userdata = 0, got %lu\n", info.userdata);
    ReleaseSemaphore(semaphores[1], 1, NULL);
    result = WaitForSingleObject(semaphores[0], 100);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    ok(info.userdata == 1, "expected info.userdata = 1, got %lu\n", info.userdata);
    result = WaitForSingleObject(semaphores[1], 0);
    ok(result == WAIT_TIMEOUT, "WaitForSingleObject returned %lu\n", result);
    Sleep(50);
    status = RtlDeregisterWait(wait1);
    ok(!status, "RtlDeregisterWait failed with status %lx\n", status);

    /* test RtlRegisterWait WT_EXECUTEINWAITTHREAD flag */
    info.userdata = 0;
    info.threadid = 0;
    status = RtlRegisterWait(&wait1, semaphores[1], rtl_wait_cb, &info, 200, WT_EXECUTEINWAITTHREAD|WT_EXECUTEONLYONCE);
    ok(!status, "RtlRegisterWait failed with status %lx\n", status);
    ReleaseSemaphore(semaphores[1], 1, NULL);
    result = WaitForSingleObject(semaphores[0], 200);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    ok(info.userdata == 1, "expected info.userdata = 1, got %lu\n", info.userdata);
    ok(info.threadid && info.threadid != GetCurrentThreadId(), "unexpected wait thread id %lx\n", info.threadid);
    threadid = info.threadid;
    result = WaitForSingleObject(semaphores[1], 0);
    ok(result == WAIT_TIMEOUT, "WaitForSingleObject returned %lu\n", result);
    Sleep(50);
    status = RtlDeregisterWait(wait1);
    ok(!status, "RtlDeregisterWait failed with status %lx\n", status);

    info.userdata = 0;
    info.threadid = 0;
    status = RtlRegisterWait(&wait1, semaphores[1], rtl_wait_cb, &info, 200, WT_EXECUTEINWAITTHREAD|WT_EXECUTEONLYONCE);
    ok(!status, "RtlRegisterWait failed with status %lx\n", status);
    ReleaseSemaphore(semaphores[1], 1, NULL);
    result = WaitForSingleObject(semaphores[0], 200);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    ok(info.userdata == 1, "expected info.userdata = 1, got %lu\n", info.userdata);
    ok(info.threadid == threadid, "unexpected different wait thread id %lx\n", info.threadid);
    result = WaitForSingleObject(semaphores[1], 0);
    ok(result == WAIT_TIMEOUT, "WaitForSingleObject returned %lu\n", result);
    Sleep(50);
    status = RtlDeregisterWait(wait1);
    ok(!status, "RtlDeregisterWait failed with status %lx\n", status);

    /* test RtlRegisterWait WT_EXECUTEINWAITTHREAD flag with 0 timeout */
    info.userdata = 0;
    info.threadid = 0;
    status = RtlRegisterWait(&wait1, semaphores[1], rtl_wait_cb, &info, 0, WT_EXECUTEINWAITTHREAD|WT_EXECUTEONLYONCE);
    ok(!status, "RtlRegisterWait failed with status %lx\n", status);
    result = WaitForSingleObject(semaphores[0], 100);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    ok(info.userdata == 0x10000, "expected info.userdata = 0x10000, got %lu\n", info.userdata);
    ok(info.threadid == threadid, "unexpected different wait thread id %lx\n", info.threadid);
    result = WaitForSingleObject(semaphores[1], 0);
    ok(result == WAIT_TIMEOUT, "WaitForSingleObject returned %lu\n", result);
    Sleep(50);
    status = RtlDeregisterWait(wait1);
    ok(!status, "RtlDeregisterWait failed with status %lx\n", status);

    /* test RtlRegisterWait WT_EXECUTEINWAITTHREAD flag with already signaled event */
    info.userdata = 0;
    info.threadid = 0;
    ReleaseSemaphore(semaphores[1], 1, NULL);
    status = RtlRegisterWait(&wait1, semaphores[1], rtl_wait_cb, &info, 200, WT_EXECUTEINWAITTHREAD|WT_EXECUTEONLYONCE);
    ok(!status, "RtlRegisterWait failed with status %lx\n", status);
    result = WaitForSingleObject(semaphores[0], 200);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    ok(info.userdata == 1, "expected info.userdata = 1, got %lu\n", info.userdata);
    ok(info.threadid == threadid, "unexpected different wait thread id %lx\n", info.threadid);
    result = WaitForSingleObject(semaphores[1], 0);
    ok(result == WAIT_TIMEOUT, "WaitForSingleObject returned %lu\n", result);
    Sleep(50);
    status = RtlDeregisterWait(wait1);
    ok(!status, "RtlDeregisterWait failed with status %lx\n", status);

    /* test for IO threads */
    info.userdata = 0;
    info.threadid = 0;
    status = RtlRegisterWait(&wait1, semaphores[1], rtl_wait_cb, &info, INFINITE, WT_EXECUTEINIOTHREAD);
    ok(!status, "RtlRegisterWait failed with status %lx\n", status);
    ReleaseSemaphore(semaphores[1], 1, NULL);
    result = WaitForSingleObject(semaphores[0], 100);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    ok(info.userdata == 1, "expected info.userdata = 1, got %lu\n", info.userdata);
    ok(info.threadid != 0, "expected info.threadid != 0, got %lu\n", info.threadid);
    thread = OpenThread(THREAD_SET_CONTEXT, FALSE, info.threadid);
    ok(thread != NULL, "OpenThread failed with %lu\n", GetLastError());
    rtl_wait_apc_semaphore = semaphores[0];
    result = QueueUserAPC(rtl_wait_apc_cb, thread, 0);
    ok(result != 0, "QueueUserAPC failed with %lu\n", GetLastError());
    result = WaitForSingleObject(semaphores[0], 200);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    rtl_wait_apc_semaphore = 0;
    CloseHandle(thread);
    ReleaseSemaphore(semaphores[1], 1, NULL);
    result = WaitForSingleObject(semaphores[0], 100);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    ok(info.userdata == 2, "expected info.userdata = 2, got %lu\n", info.userdata);
    Sleep(50);
    status = RtlDeregisterWait(wait1);
    ok(!status, "RtlDeregisterWait failed with status %lx\n", status);

    info.userdata = 0;
    info.threadid = 0;
    status = RtlRegisterWait(&wait1, semaphores[1], rtl_wait_cb, &info, INFINITE, WT_EXECUTEDEFAULT);
    ok(!status, "RtlRegisterWait failed with status %lx\n", status);
    ReleaseSemaphore(semaphores[1], 1, NULL);
    result = WaitForSingleObject(semaphores[0], 100);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    ok(info.userdata == 1, "expected info.userdata = 1, got %lu\n", info.userdata);
    ok(info.threadid != 0, "expected info.threadid != 0, got %lu\n", info.threadid);
    thread = OpenThread(THREAD_SET_CONTEXT, FALSE, info.threadid);
    ok(thread != NULL, "OpenThread failed with %lu\n", GetLastError());
    rtl_wait_apc_semaphore = semaphores[0];
    result = QueueUserAPC(rtl_wait_apc_cb, thread, 0);
    ok(result != 0, "QueueUserAPC failed with %lu\n", GetLastError());
    result = WaitForSingleObject(semaphores[0], 200);
    ok(result == WAIT_TIMEOUT || broken(result == WAIT_OBJECT_0) /* >= Win Vista */,
       "WaitForSingleObject returned %lu\n", result);
    rtl_wait_apc_semaphore = 0;
    CloseHandle(thread);
    ReleaseSemaphore(semaphores[1], 1, NULL);
    result = WaitForSingleObject(semaphores[0], 100);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    ok(info.userdata == 2, "expected info.userdata = 2, got %lu\n", info.userdata);
    Sleep(50);
    status = RtlDeregisterWait(wait1);
    ok(!status, "RtlDeregisterWait failed with status %lx\n", status);

    /* test RtlDeregisterWaitEx before wait expired */
    info.userdata = 0;
    status = RtlRegisterWait(&wait1, semaphores[1], rtl_wait_cb, &info, INFINITE, WT_EXECUTEDEFAULT);
    ok(!status, "RtlRegisterWait failed with status %lx\n", status);
    status = RtlDeregisterWaitEx(wait1, NULL);
    ok(!status, "RtlDeregisterWaitEx failed with status %lx\n", status);
    ok(info.userdata == 0, "expected info.userdata = 0, got %lu\n", info.userdata);

    info.userdata = 0;
    status = RtlRegisterWait(&wait1, semaphores[1], rtl_wait_cb, &info, INFINITE, WT_EXECUTEDEFAULT);
    ok(!status, "RtlRegisterWait failed with status %lx\n", status);
    status = RtlDeregisterWaitEx(wait1, INVALID_HANDLE_VALUE);
    ok(!status, "RtlDeregisterWaitEx failed with status %lx\n", status);
    ok(info.userdata == 0, "expected info.userdata = 0, got %lu\n", info.userdata);

    info.userdata = 0;
    status = RtlRegisterWait(&wait1, semaphores[1], rtl_wait_cb, &info, INFINITE, WT_EXECUTEDEFAULT);
    ok(!status, "RtlRegisterWait failed with status %lx\n", status);
    status = RtlDeregisterWaitEx(wait1, event);
    ok(!status, "RtlDeregisterWaitEx failed with status %lx\n", status);
    ok(info.userdata == 0, "expected info.userdata = 0, got %lu\n", info.userdata);
    result = WaitForSingleObject(event, 200);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);

    /* test RtlDeregisterWaitEx after wait expired */
    info.userdata = 0;
    status = RtlRegisterWait(&wait1, semaphores[1], rtl_wait_cb, &info, 0, WT_EXECUTEONLYONCE);
    ok(!status, "RtlRegisterWait failed with status %lx\n", status);
    result = WaitForSingleObject(semaphores[0], 100);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    ok(info.userdata == 0x10000, "expected info.userdata = 0x10000, got %lu\n", info.userdata);
    Sleep(50);
    status = RtlDeregisterWaitEx(wait1, NULL);
    ok(!status, "RtlDeregisterWaitEx failed with status %lx\n", status);
    ok(info.userdata == 0x10000, "expected info.userdata = 0x10000, got %lu\n", info.userdata);

    info.userdata = 0;
    status = RtlRegisterWait(&wait1, semaphores[1], rtl_wait_cb, &info, 0, WT_EXECUTEONLYONCE);
    ok(!status, "RtlRegisterWait failed with status %lx\n", status);
    result = WaitForSingleObject(semaphores[0], 100);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    ok(info.userdata == 0x10000, "expected info.userdata = 0x10000, got %lu\n", info.userdata);
    Sleep(50);
    status = RtlDeregisterWaitEx(wait1, INVALID_HANDLE_VALUE);
    ok(!status, "RtlDeregisterWaitEx failed with status %lx\n", status);
    ok(info.userdata == 0x10000, "expected info.userdata = 0x10000, got %lu\n", info.userdata);

    info.userdata = 0;
    status = RtlRegisterWait(&wait1, semaphores[1], rtl_wait_cb, &info, 0, WT_EXECUTEONLYONCE);
    ok(!status, "RtlRegisterWait failed with status %lx\n", status);
    result = WaitForSingleObject(semaphores[0], 100);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    ok(info.userdata == 0x10000, "expected info.userdata = 0x10000, got %lu\n", info.userdata);
    Sleep(50);
    status = RtlDeregisterWaitEx(wait1, event);
    ok(!status, "RtlDeregisterWaitEx failed with status %lx\n", status);
    ok(info.userdata == 0x10000, "expected info.userdata = 0x10000, got %lu\n", info.userdata);
    result = WaitForSingleObject(event, 200);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);

    /* test RtlDeregisterWaitEx while callback is running */
    info.semaphore2 = semaphores[1];
    info.wait_result = WAIT_OBJECT_0;

    info.userdata = 0;
    status = RtlRegisterWait(&wait1, semaphores[1], rtl_wait_cb, &info, INFINITE, WT_EXECUTEONLYONCE);
    ok(!status, "RtlRegisterWait failed with status %lx\n", status);
    ReleaseSemaphore(semaphores[1], 1, NULL);
    result = WaitForSingleObject(semaphores[0], 1000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    ok(info.userdata == 1, "expected info.userdata = 1, got %lu\n", info.userdata);
    status = RtlDeregisterWait(wait1);
    ok(status == STATUS_PENDING, "expected STATUS_PENDING, got %lx\n", status);
    ReleaseSemaphore(semaphores[1], 1, NULL);
    result = WaitForSingleObject(semaphores[0], 1000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);

    info.userdata = 0;
    status = RtlRegisterWait(&wait1, semaphores[1], rtl_wait_cb, &info, INFINITE, WT_EXECUTEINWAITTHREAD|WT_EXECUTEONLYONCE);
    ok(!status, "RtlRegisterWait failed with status %lx\n", status);
    ReleaseSemaphore(semaphores[1], 1, NULL);
    result = WaitForSingleObject(semaphores[0], 1000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    ok(info.userdata == 1, "expected info.userdata = 1, got %lu\n", info.userdata);
    status = RtlDeregisterWait(wait1);
    ok(status == STATUS_PENDING, "expected STATUS_PENDING, got %lx\n", status);
    ReleaseSemaphore(semaphores[1], 1, NULL);
    result = WaitForSingleObject(semaphores[0], 1000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);

    info.userdata = 0;
    status = RtlRegisterWait(&wait1, semaphores[1], rtl_wait_cb, &info, INFINITE, WT_EXECUTEONLYONCE);
    ok(!status, "RtlRegisterWait failed with status %lx\n", status);
    ReleaseSemaphore(semaphores[1], 1, NULL);
    result = WaitForSingleObject(semaphores[0], 1000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    ok(info.userdata == 1, "expected info.userdata = 1, got %lu\n", info.userdata);
    status = RtlDeregisterWaitEx(wait1, NULL);
    ok(status == STATUS_PENDING, "expected STATUS_PENDING, got %lx\n", status);
    ReleaseSemaphore(semaphores[1], 1, NULL);
    result = WaitForSingleObject(semaphores[0], 1000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);

    info.wait_result = WAIT_TIMEOUT;
    info.userdata = 0;
    status = RtlRegisterWait(&wait1, semaphores[1], rtl_wait_cb, &info, INFINITE, WT_EXECUTEONLYONCE);
    ok(!status, "RtlRegisterWait failed with status %lx\n", status);
    ReleaseSemaphore(semaphores[1], 1, NULL);
    result = WaitForSingleObject(semaphores[0], 1000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    ok(info.userdata == 1, "expected info.userdata = 1, got %lu\n", info.userdata);
    status = RtlDeregisterWaitEx(wait1, INVALID_HANDLE_VALUE);
    ok(!status, "RtlDeregisterWaitEx failed with status %lx\n", status);
    result = WaitForSingleObject(semaphores[0], 0);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);

    info.wait_result = WAIT_TIMEOUT;
    info.userdata = 0;
    status = RtlRegisterWait(&wait1, semaphores[1], rtl_wait_cb, &info, INFINITE, WT_EXECUTEINWAITTHREAD|WT_EXECUTEONLYONCE);
    ok(!status, "RtlRegisterWait failed with status %lx\n", status);
    ReleaseSemaphore(semaphores[1], 1, NULL);
    result = WaitForSingleObject(semaphores[0], 1000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    ok(info.userdata == 1, "expected info.userdata = 1, got %lu\n", info.userdata);
    status = RtlDeregisterWaitEx(wait1, INVALID_HANDLE_VALUE);
    ok(!status, "RtlDeregisterWaitEx failed with status %lx\n", status);
    result = WaitForSingleObject(semaphores[0], 0);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);

    info.wait_result = WAIT_OBJECT_0;
    info.userdata = 0;
    status = RtlRegisterWait(&wait1, semaphores[1], rtl_wait_cb, &info, INFINITE, WT_EXECUTEONLYONCE);
    ok(!status, "RtlRegisterWait failed with status %lx\n", status);
    ReleaseSemaphore(semaphores[1], 1, NULL);
    result = WaitForSingleObject(semaphores[0], 1000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    ok(info.userdata == 1, "expected info.userdata = 1, got %lu\n", info.userdata);
    status = RtlDeregisterWaitEx(wait1, event);
    ok(status == STATUS_PENDING, "expected STATUS_PENDING, got %lx\n", status);
    ReleaseSemaphore(semaphores[1], 1, NULL);
    result = WaitForSingleObject(event, 1000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    result = WaitForSingleObject(semaphores[0], 0);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);

    CloseHandle(semaphores[0]);
    CloseHandle(semaphores[1]);
    CloseHandle(event);
}

struct removed_wait_info
{
    HANDLE wait;
    HANDLE semaphore;
};

static DWORD CALLBACK remove_wait_thread(void *arg)
{
    struct removed_wait_info *info = arg;
    NTSTATUS status;

    status = RtlDeregisterWait(info->wait);
    ok(!status, "RtlDeregisterWait failed with status %lx\n", status);
    ReleaseSemaphore(info->semaphore, 1, NULL);
    return 0;
}

static void CALLBACK wait_thread_cb(void *userdata, BOOLEAN timeout)
{
    struct rtl_wait_info *info = userdata;

    info->threadid = GetCurrentThreadId();
    ReleaseSemaphore(info->semaphore1, 1, NULL);
}

static void CALLBACK removed_wait_cb(void *userdata, BOOLEAN timeout)
{
    ok(0, "unexpected callback\n");
}

static void test_removed_wait(void)
{
    struct removed_wait_info removed;
    struct rtl_wait_info info = {0};
    unsigned int i, lost = 0;
    HANDLE event, wait, thread, helper;
    NTSTATUS status;
    DWORD result;

    removed.semaphore = CreateSemaphoreW(NULL, 0, 1, NULL);
    ok(removed.semaphore != NULL, "failed to create semaphore\n");
    info.semaphore1 = CreateSemaphoreW(NULL, 0, 1, NULL);
    ok(info.semaphore1 != NULL, "failed to create semaphore\n");
    event = CreateEventW(NULL, FALSE, FALSE, NULL);
    ok(event != NULL, "failed to create event\n");

    /* a wait that tells when the wait thread has gone through its list */
    status = RtlRegisterWait(&wait, event, wait_thread_cb, &info, INFINITE, WT_EXECUTEINWAITTHREAD);
    ok(!status, "RtlRegisterWait failed with status %lx\n", status);
    SetEvent(event);
    result = WaitForSingleObject(info.semaphore1, 5000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    thread = OpenThread(THREAD_SUSPEND_RESUME, FALSE, info.threadid);
    ok(thread != NULL, "OpenThread failed with %lu\n", GetLastError());

    for (i = 0; i < 10; i++)
    {
        status = RtlRegisterWait(&removed.wait, removed.semaphore, removed_wait_cb, NULL, INFINITE,
                                 WT_EXECUTEINWAITTHREAD);
        ok(!status, "RtlRegisterWait failed with status %lx\n", status);
        Sleep(20);  /* let the wait thread fall asleep */

        /* The wait thread finds the wait removed and its object signaled when it wakes. If it
         * was suspended while it held a lock, the helper finishes once it runs again. */
        SuspendThread(thread);
        helper = CreateThread(NULL, 0, remove_wait_thread, &removed, 0, NULL);
        ok(helper != NULL, "CreateThread failed with %lu\n", GetLastError());
        WaitForSingleObject(helper, 1000);
        ResumeThread(thread);
        WaitForSingleObject(helper, INFINITE);
        CloseHandle(helper);

        SetEvent(event);
        result = WaitForSingleObject(info.semaphore1, 5000);
        ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
        if (WaitForSingleObject(removed.semaphore, 0) != WAIT_OBJECT_0) lost++;
    }
    /* A signal can still be lost when the thread was stopped between its looks at two objects,
     * but not in most of the tries. */
    ok(lost <= i / 2, "%u of %u signals were taken for the removed wait\n", lost, i);

    status = RtlDeregisterWaitEx(wait, INVALID_HANDLE_VALUE);
    ok(!status, "RtlDeregisterWaitEx failed with status %lx\n", status);
    if (lost) trace("%u of %u signals lost\n", lost, i);
    CloseHandle(thread);
    CloseHandle(event);
    CloseHandle(info.semaphore1);
    CloseHandle(removed.semaphore);
}

static struct
{
    HANDLE waits[60];
    HANDLE blocked, unblock, done, unsignaled, signaled, semaphore;
}
expired_info;

static void CALLBACK block_wait_thread_cb(void *userdata, BOOLEAN timeout)
{
    DWORD result;

    SetEvent(expired_info.blocked);
    result = WaitForSingleObject(expired_info.unblock, 5000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
}

static void CALLBACK release_semaphore_cb(void *userdata, BOOLEAN timeout)
{
    ok(!timeout, "unexpected timeout\n");
    ReleaseSemaphore(expired_info.semaphore, 1, NULL);
}

/* Removes all other waits, and adds as many as there were before this one. */
static void CALLBACK replace_waits_cb(void *userdata, BOOLEAN timeout)
{
    unsigned int i, self = PtrToUlong(userdata);
    NTSTATUS status;

    ok(timeout, "expected a timeout\n");
    for (i = 0; i < ARRAY_SIZE(expired_info.waits); i++)
    {
        if (i == self) continue;
        status = RtlDeregisterWait(expired_info.waits[i]);
        ok(!status, "wait %u: RtlDeregisterWait failed with status %lx\n", i, status);
        expired_info.waits[i] = NULL;
    }
    for (i = 0; i < self; i++)
    {
        status = RtlRegisterWait(&expired_info.waits[i], expired_info.signaled, release_semaphore_cb, NULL,
                                 INFINITE, WT_EXECUTEONLYONCE);
        ok(!status, "wait %u: RtlRegisterWait failed with status %lx\n", i, status);
    }
    SetEvent(expired_info.done);
}

static void CALLBACK remove_next_wait_cb(void *userdata, BOOLEAN timeout)
{
    NTSTATUS status;
    DWORD result;

    ok(timeout, "expected a timeout\n");
    /* the next wait may not be registered yet */
    result = WaitForSingleObject(expired_info.unblock, 5000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    status = RtlDeregisterWait(expired_info.waits[1]);
    ok(!status, "RtlDeregisterWait failed with status %lx\n", status);
    SetEvent(expired_info.done);
}

/* The callback of an expired wait removes the next one in the list of the wait thread. */
static void test_remove_next_wait(void)
{
    static const ULONG flags[] = { WT_EXECUTEINWAITTHREAD, WT_EXECUTEINIOTHREAD };
    unsigned int i;
    NTSTATUS status;
    DWORD result;

    expired_info.unblock = CreateEventW(NULL, FALSE, FALSE, NULL);
    expired_info.done = CreateEventW(NULL, FALSE, FALSE, NULL);
    expired_info.unsignaled = CreateEventW(NULL, TRUE, FALSE, NULL);
    expired_info.signaled = CreateEventW(NULL, TRUE, TRUE, NULL);
    expired_info.semaphore = CreateSemaphoreW(NULL, 0, ARRAY_SIZE(expired_info.waits), NULL);

    for (i = 0; i < ARRAY_SIZE(flags); i++)
    {
        winetest_push_context("flags %#lx", flags[i]);

        status = RtlRegisterWait(&expired_info.waits[0], expired_info.unsignaled, remove_next_wait_cb, NULL,
                                 100, WT_EXECUTEONLYONCE | flags[i]);
        ok(!status, "RtlRegisterWait failed with status %lx\n", status);
        status = RtlRegisterWait(&expired_info.waits[1], expired_info.unsignaled, removed_wait_cb, NULL,
                                 INFINITE, WT_EXECUTEONLYONCE | flags[i]);
        ok(!status, "RtlRegisterWait failed with status %lx\n", status);
        SetEvent(expired_info.unblock);
        result = WaitForSingleObject(expired_info.done, 5000);
        ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);

        /* the wait thread still works */
        status = RtlRegisterWait(&expired_info.waits[1], expired_info.signaled, release_semaphore_cb, NULL,
                                 INFINITE, WT_EXECUTEONLYONCE | flags[i]);
        ok(!status, "RtlRegisterWait failed with status %lx\n", status);
        result = WaitForSingleObject(expired_info.semaphore, 5000);
        ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);

        status = RtlDeregisterWaitEx(expired_info.waits[0], INVALID_HANDLE_VALUE);
        ok(!status, "RtlDeregisterWaitEx failed with status %lx\n", status);
        status = RtlDeregisterWaitEx(expired_info.waits[1], INVALID_HANDLE_VALUE);
        ok(!status, "RtlDeregisterWaitEx failed with status %lx\n", status);

        expired_info.waits[0] = expired_info.waits[1] = NULL;

        winetest_pop_context();
    }

    CloseHandle(expired_info.unblock);
    CloseHandle(expired_info.done);
    CloseHandle(expired_info.unsignaled);
    CloseHandle(expired_info.signaled);
    CloseHandle(expired_info.semaphore);
}

/* The callback of an expired wait removes all others, expired ones too, and adds new ones. */
static void test_replace_waits(void)
{
    const unsigned int replacing = 30, expired = 10;
    unsigned int i;
    HANDLE blocker;
    NTSTATUS status;
    DWORD result;

    expired_info.blocked = CreateEventW(NULL, FALSE, FALSE, NULL);
    expired_info.unblock = CreateEventW(NULL, FALSE, FALSE, NULL);
    expired_info.done = CreateEventW(NULL, FALSE, FALSE, NULL);
    expired_info.unsignaled = CreateEventW(NULL, TRUE, FALSE, NULL);
    expired_info.signaled = CreateEventW(NULL, TRUE, TRUE, NULL);
    expired_info.semaphore = CreateSemaphoreW(NULL, 0, ARRAY_SIZE(expired_info.waits), NULL);

    /* Keep the wait thread in a callback until all the timeouts have passed. */
    status = RtlRegisterWait(&blocker, expired_info.signaled, block_wait_thread_cb, NULL, INFINITE,
                             WT_EXECUTEONLYONCE | WT_EXECUTEINWAITTHREAD);
    ok(!status, "RtlRegisterWait failed with status %lx\n", status);
    result = WaitForSingleObject(expired_info.blocked, 5000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    for (i = 0; i < ARRAY_SIZE(expired_info.waits); i++)
    {
        if (i == replacing)
            status = RtlRegisterWait(&expired_info.waits[i], expired_info.unsignaled, replace_waits_cb,
                                     ULongToPtr(i), 10, WT_EXECUTEONLYONCE | WT_EXECUTEINWAITTHREAD);
        else if (i > replacing && i <= replacing + expired)
            status = RtlRegisterWait(&expired_info.waits[i], expired_info.unsignaled, removed_wait_cb, NULL,
                                     50, WT_EXECUTEONLYONCE | WT_EXECUTEINWAITTHREAD);
        else
            status = RtlRegisterWait(&expired_info.waits[i], expired_info.unsignaled, removed_wait_cb, NULL,
                                     INFINITE, WT_EXECUTEONLYONCE);
        ok(!status, "wait %u: RtlRegisterWait failed with status %lx\n", i, status);
    }
    Sleep(100);
    SetEvent(expired_info.unblock);
    result = WaitForSingleObject(expired_info.done, 5000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);

    for (i = 0; i < replacing; i++)
    {
        result = WaitForSingleObject(expired_info.semaphore, 5000);
        ok(result == WAIT_OBJECT_0, "wait %u: WaitForSingleObject returned %lu\n", i, result);
        if (result != WAIT_OBJECT_0) break;
    }
    for (i = 0; i <= replacing; i++)
    {
        status = RtlDeregisterWaitEx(expired_info.waits[i], INVALID_HANDLE_VALUE);
        ok(!status, "wait %u: RtlDeregisterWaitEx failed with status %lx\n", i, status);
    }
    status = RtlDeregisterWaitEx(blocker, INVALID_HANDLE_VALUE);
    ok(!status, "RtlDeregisterWaitEx failed with status %lx\n", status);

    CloseHandle(expired_info.blocked);
    CloseHandle(expired_info.unblock);
    CloseHandle(expired_info.done);
    CloseHandle(expired_info.unsignaled);
    CloseHandle(expired_info.signaled);
    CloseHandle(expired_info.semaphore);
}

static struct
{
    HANDLE timeouts, signals;
}
repeat_info;

static void CALLBACK repeat_cb(void *userdata, BOOLEAN timeout)
{
    ReleaseSemaphore(timeout ? repeat_info.timeouts : repeat_info.signals, 1, NULL);
}

/* Without WT_EXECUTEONLYONCE the timeout starts again each time the wait completes. */
static void test_repeated_timeout(void)
{
    static const ULONG flags[] = { WT_EXECUTEDEFAULT, WT_EXECUTEINWAITTHREAD, WT_EXECUTEINIOTHREAD };
    DWORD result, start, elapsed, registered, delay;
    HANDLE wait, event;
    unsigned int i, j;
    NTSTATUS status;

    event = CreateEventW(NULL, FALSE, FALSE, NULL);
    ok(event != NULL, "failed to create event\n");

    for (i = 0; i < ARRAY_SIZE(flags); i++)
    {
        winetest_push_context("flags %#lx", flags[i]);
        repeat_info.timeouts = CreateSemaphoreW(NULL, 0, 1000, NULL);
        ok(repeat_info.timeouts != NULL, "failed to create semaphore\n");
        repeat_info.signals = CreateSemaphoreW(NULL, 0, 1000, NULL);
        ok(repeat_info.signals != NULL, "failed to create semaphore\n");

        start = GetTickCount();
        status = RtlRegisterWait(&wait, event, repeat_cb, NULL, 100, flags[i]);
        ok(!status, "RtlRegisterWait failed with status %lx\n", status);
        for (j = 0; j < 3; j++)
        {
            result = WaitForSingleObject(repeat_info.timeouts, 2000);
            ok(result == WAIT_OBJECT_0, "timeout %u: WaitForSingleObject returned %lu\n", j, result);
        }
        elapsed = GetTickCount() - start;
        ok(elapsed >= 250, "3 timeouts of 100 ms after %lu ms\n", elapsed);

        /* the object is still waited for */
        SetEvent(event);
        result = WaitForSingleObject(repeat_info.signals, 2000);
        ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
        result = WaitForSingleObject(event, 0);
        ok(result == WAIT_TIMEOUT, "WaitForSingleObject returned %lu\n", result);
        status = RtlDeregisterWaitEx(wait, INVALID_HANDLE_VALUE);
        ok(!status, "RtlDeregisterWaitEx failed with status %lx\n", status);
        while (!WaitForSingleObject(repeat_info.timeouts, 0));

        /* a signal starts the timeout again */
        registered = GetTickCount();
        status = RtlRegisterWait(&wait, event, repeat_cb, NULL, 600, flags[i]);
        ok(!status, "RtlRegisterWait failed with status %lx\n", status);
        Sleep(300);
        start = GetTickCount();
        SetEvent(event);
        result = WaitForSingleObject(repeat_info.signals, 2000);
        ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
        delay = GetTickCount() - registered;
        result = WaitForSingleObject(repeat_info.timeouts, 3000);
        ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
        elapsed = GetTickCount() - start;
        /* on a busy machine the first timeout can expire before the signal is seen */
        if (delay < 550) ok(elapsed >= 550, "timeout of 600 ms after %lu ms\n", elapsed);
        else trace("signal seen after %lu ms, not checking the timeout\n", delay);
        status = RtlDeregisterWaitEx(wait, INVALID_HANDLE_VALUE);
        ok(!status, "RtlDeregisterWaitEx failed with status %lx\n", status);
        while (!WaitForSingleObject(repeat_info.timeouts, 0));

        /* a timeout of zero does not keep the thread busy, and the object is waited for after it */
        status = RtlRegisterWait(&wait, event, repeat_cb, NULL, 0, flags[i]);
        ok(!status, "RtlRegisterWait failed with status %lx\n", status);
        result = WaitForSingleObject(repeat_info.timeouts, 2000);
        ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
        SetEvent(event);
        result = WaitForSingleObject(repeat_info.signals, 2000);
        ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
        result = WaitForSingleObject(repeat_info.timeouts, 100);
        ok(result == WAIT_TIMEOUT, "WaitForSingleObject returned %lu\n", result);
        status = RtlDeregisterWaitEx(wait, INVALID_HANDLE_VALUE);
        ok(!status, "RtlDeregisterWaitEx failed with status %lx\n", status);

        CloseHandle(repeat_info.timeouts);
        CloseHandle(repeat_info.signals);
        winetest_pop_context();
    }

    CloseHandle(event);
}

static void CALLBACK simple_cb(TP_CALLBACK_INSTANCE *instance, void *userdata)
{
    HANDLE semaphore = userdata;
    ReleaseSemaphore(semaphore, 1, NULL);
}

static void CALLBACK simple2_cb(TP_CALLBACK_INSTANCE *instance, void *userdata)
{
    Sleep(50);
    InterlockedIncrement((LONG *)userdata);
}

static void test_tp_simple(void)
{
    IMAGE_NT_HEADERS *nt = RtlImageNtHeader( NtCurrentTeb()->Peb->ImageBaseAddress );
    TP_POOL_STACK_INFORMATION stack_info;
    TP_CALLBACK_ENVIRON environment;
    TP_CALLBACK_ENVIRON_V3 environment3;
    TP_CLEANUP_GROUP *group;
    HANDLE semaphore;
    NTSTATUS status;
    TP_POOL *pool;
    LONG userdata;
    DWORD result;
    int i;

    semaphore = CreateSemaphoreA(NULL, 0, 1, NULL);
    ok(semaphore != NULL, "CreateSemaphoreA failed %lu\n", GetLastError());

    /* post the callback using the default threadpool */
    memset(&environment, 0, sizeof(environment));
    environment.Version = 1;
    environment.Pool = NULL;
    status = pTpSimpleTryPost(simple_cb, semaphore, &environment);
    ok(!status, "TpSimpleTryPost failed with status %lx\n", status);
    result = WaitForSingleObject(semaphore, 1000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);

    /* allocate new threadpool */
    pool = NULL;
    status = pTpAllocPool(&pool, NULL);
    ok(!status, "TpAllocPool failed with status %lx\n", status);
    ok(pool != NULL, "expected pool != NULL\n");

    /* post the callback using the new threadpool */
    memset(&environment, 0, sizeof(environment));
    environment.Version = 1;
    environment.Pool = pool;
    status = pTpSimpleTryPost(simple_cb, semaphore, &environment);
    ok(!status, "TpSimpleTryPost failed with status %lx\n", status);
    result = WaitForSingleObject(semaphore, 1000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);

    /* test with environment version 3 */
    memset(&environment3, 0, sizeof(environment3));
    environment3.Version = 3;
    environment3.Pool = pool;
    environment3.Size = sizeof(environment3);

    for (i = 0; i < 3; ++i)
    {
        environment3.CallbackPriority = TP_CALLBACK_PRIORITY_HIGH + i;
        status = pTpSimpleTryPost(simple_cb, semaphore, (TP_CALLBACK_ENVIRON *)&environment3);
        ok(!status, "TpSimpleTryPost failed with status %lx\n", status);
        result = WaitForSingleObject(semaphore, 1000);
        ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    }

    environment3.CallbackPriority = 10;
    status = pTpSimpleTryPost(simple_cb, semaphore, (TP_CALLBACK_ENVIRON *)&environment3);
    ok(status == STATUS_INVALID_PARAMETER || broken(!status) /* Vista does not support priorities */,
            "TpSimpleTryPost failed with status %lx\n", status);

    /* test with invalid version number */
    memset(&environment, 0, sizeof(environment));
    environment.Version = 9999;
    environment.Pool = pool;
    status = pTpSimpleTryPost(simple_cb, semaphore, &environment);
    todo_wine
    ok(status == STATUS_INVALID_PARAMETER || broken(!status) /* Vista/2008 */,
       "TpSimpleTryPost unexpectedly returned status %lx\n", status);
    if (!status)
    {
        result = WaitForSingleObject(semaphore, 1000);
        ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    }

    /* allocate a cleanup group for synchronization */
    group = NULL;
    status = pTpAllocCleanupGroup(&group);
    ok(!status, "TpAllocCleanupGroup failed with status %lx\n", status);
    ok(group != NULL, "expected pool != NULL\n");

    /* use cleanup group to wait for a simple callback */
    userdata = 0;
    memset(&environment, 0, sizeof(environment));
    environment.Version = 1;
    environment.Pool = pool;
    environment.CleanupGroup = group;
    status = pTpSimpleTryPost(simple2_cb, &userdata, &environment);
    ok(!status, "TpSimpleTryPost failed with status %lx\n", status);
    pTpReleaseCleanupGroupMembers(group, FALSE, NULL);
    ok(userdata == 1, "expected userdata = 1, got %lu\n", userdata);

    /* test cancellation of pending simple callbacks */
    userdata = 0;
    pTpSetPoolMaxThreads(pool, 10);
    memset(&environment, 0, sizeof(environment));
    environment.Version = 1;
    environment.Pool = pool;
    environment.CleanupGroup = group;
    for (i = 0; i < 100; i++)
    {
        status = pTpSimpleTryPost(simple2_cb, &userdata, &environment);
        ok(!status, "TpSimpleTryPost failed with status %lx\n", status);
    }
    pTpReleaseCleanupGroupMembers(group, TRUE, NULL);
    ok(userdata < 100, "expected userdata < 100, got %lu\n", userdata);

    /* test querying and setting the stack size */
    status = pTpQueryPoolStackInformation(pool, &stack_info);
    ok(!status, "TpQueryPoolStackInformation failed: %lx\n", status);
    ok(stack_info.StackReserve == nt->OptionalHeader.SizeOfStackReserve, "expected default StackReserve, got %Ix\n", stack_info.StackReserve);
    ok(stack_info.StackCommit == nt->OptionalHeader.SizeOfStackCommit, "expected default StackCommit, got %Ix\n", stack_info.StackCommit);

    /* threadpool does not validate the stack size values */
    stack_info.StackReserve = stack_info.StackCommit = 1;
    status = pTpSetPoolStackInformation(pool, &stack_info);
    ok(!status, "TpSetPoolStackInformation failed: %lx\n", status);

    status = pTpQueryPoolStackInformation(pool, &stack_info);
    ok(!status, "TpQueryPoolStackInformation failed: %lx\n", status);
    ok(stack_info.StackReserve == 1, "expected 1 byte StackReserve, got %ld\n", (ULONG)stack_info.StackReserve);
    ok(stack_info.StackCommit == 1, "expected 1 byte StackCommit, got %ld\n", (ULONG)stack_info.StackCommit);

    /* cleanup */
    pTpReleaseCleanupGroup(group);
    pTpReleasePool(pool);
    CloseHandle(semaphore);
}

static void CALLBACK work_cb(TP_CALLBACK_INSTANCE *instance, void *userdata, TP_WORK *work)
{
    Sleep(100);
    InterlockedIncrement((LONG *)userdata);
}

static void CALLBACK work2_cb(TP_CALLBACK_INSTANCE *instance, void *userdata, TP_WORK *work)
{
    Sleep(100);
    InterlockedExchangeAdd((LONG *)userdata, 0x10000);
}

static void CALLBACK release_semaphore_work_cb(TP_CALLBACK_INSTANCE *instance, void *userdata, TP_WORK *work)
{
    ReleaseSemaphore(userdata, 1, NULL);
}

static void test_tp_work(void)
{
    TP_CALLBACK_ENVIRON environment;
    TP_WORK *work;
    TP_POOL *pool;
    NTSTATUS status;
    LONG userdata;
    int i;

    /* allocate new threadpool with only one thread */
    pool = NULL;
    status = pTpAllocPool(&pool, NULL);
    ok(!status, "TpAllocPool failed with status %lx\n", status);
    ok(pool != NULL, "expected pool != NULL\n");
    pTpSetPoolMaxThreads(pool, 1);

    /* allocate new work item */
    work = NULL;
    memset(&environment, 0, sizeof(environment));
    environment.Version = 1;
    environment.Pool = pool;
    status = pTpAllocWork(&work, work_cb, &userdata, &environment);
    ok(!status, "TpAllocWork failed with status %lx\n", status);
    ok(work != NULL, "expected work != NULL\n");

    /* post 5 identical work items at once */
    userdata = 0;
    for (i = 0; i < 5; i++)
        pTpPostWork(work);
    pTpWaitForWork(work, FALSE);
    ok(userdata == 5, "expected userdata = 5, got %lu\n", userdata);

    /* add more tasks and cancel them immediately */
    userdata = 0;
    for (i = 0; i < 10; i++)
        pTpPostWork(work);
    pTpWaitForWork(work, TRUE);
    ok(userdata < 10, "expected userdata < 10, got %lu\n", userdata);

    /* cleanup */
    pTpReleaseWork(work);
    pTpReleasePool(pool);
}

static unsigned int count_threads(void)
{
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32 entry = {.dwSize = sizeof(entry)};
    unsigned int count = 0;
    BOOL ret;

    ok(snapshot != INVALID_HANDLE_VALUE, "CreateToolhelp32Snapshot failed, error %lu\n", GetLastError());
    for (ret = Thread32First(snapshot, &entry); ret; ret = Thread32Next(snapshot, &entry))
        if (entry.th32OwnerProcessID == GetCurrentProcessId()) count++;
    CloseHandle(snapshot);
    return count;
}

/* A cancelled callback occupies no thread of the pool. */
static void test_tp_work_cancelled(void)
{
    TP_CALLBACK_ENVIRON environment;
    unsigned int i, before, after;
    TP_WORK *busy, *work;
    LONG userdata = 0;
    HANDLE semaphore;
    NTSTATUS status;
    TP_POOL *pool;

    semaphore = CreateSemaphoreW(NULL, 0, 50, NULL);
    ok(semaphore != NULL, "failed to create semaphore\n");
    status = pTpAllocPool(&pool, NULL);
    ok(!status, "TpAllocPool failed with status %lx\n", status);
    pTpSetPoolMaxThreads(pool, 1);
    memset(&environment, 0, sizeof(environment));
    environment.Version = 1;
    environment.Pool = pool;
    status = pTpAllocWork(&busy, work_cb, &userdata, &environment);
    ok(!status, "TpAllocWork failed with status %lx\n", status);
    status = pTpAllocWork(&work, release_semaphore_work_cb, semaphore, &environment);
    ok(!status, "TpAllocWork failed with status %lx\n", status);

    pTpPostWork(busy);
    for (i = 0; i < 50; i++)
    {
        pTpPostWork(work);
        pTpWaitForWork(work, TRUE);
    }
    pTpWaitForWork(busy, FALSE);
    ok(userdata == 1, "expected userdata = 1, got %lu\n", userdata);
    pTpSetPoolMaxThreads(pool, 100);

    before = count_threads();
    for (i = 0; i < 50; i++)
    {
        pTpPostWork(work);
        pTpWaitForWork(work, FALSE);
    }
    after = count_threads();
    ok(after < before + 10, "%u threads before, %u threads after\n", before, after);

    pTpReleaseWork(busy);
    pTpReleaseWork(work);
    pTpReleasePool(pool);
    CloseHandle(semaphore);
}

static void test_tp_work_scheduler(void)
{
    TP_CALLBACK_ENVIRON environment;
    TP_CLEANUP_GROUP *group;
    TP_WORK *work, *work2;
    TP_POOL *pool;
    NTSTATUS status;
    LONG userdata;
    int i;

    /* allocate new threadpool with only one thread */
    pool = NULL;
    status = pTpAllocPool(&pool, NULL);
    ok(!status, "TpAllocPool failed with status %lx\n", status);
    ok(pool != NULL, "expected pool != NULL\n");
    pTpSetPoolMaxThreads(pool, 1);

    /* create a cleanup group */
    group = NULL;
    status = pTpAllocCleanupGroup(&group);
    ok(!status, "TpAllocCleanupGroup failed with status %lx\n", status);
    ok(group != NULL, "expected pool != NULL\n");

    /* the first work item has no cleanup group associated */
    work = NULL;
    memset(&environment, 0, sizeof(environment));
    environment.Version = 1;
    environment.Pool = pool;
    status = pTpAllocWork(&work, work_cb, &userdata, &environment);
    ok(!status, "TpAllocWork failed with status %lx\n", status);
    ok(work != NULL, "expected work != NULL\n");

    /* allocate a second work item with a cleanup group */
    work2 = NULL;
    memset(&environment, 0, sizeof(environment));
    environment.Version = 1;
    environment.Pool = pool;
    environment.CleanupGroup = group;
    status = pTpAllocWork(&work2, work2_cb, &userdata, &environment);
    ok(!status, "TpAllocWork failed with status %lx\n", status);
    ok(work2 != NULL, "expected work2 != NULL\n");

    /* the 'work' callbacks are not blocking execution of 'work2' callbacks */
    userdata = 0;
    for (i = 0; i < 10; i++)
        pTpPostWork(work);
    for (i = 0; i < 10; i++)
        pTpPostWork(work2);
    Sleep(500);
    pTpWaitForWork(work, TRUE);
    pTpWaitForWork(work2, TRUE);
    ok(userdata & 0xffff, "expected userdata & 0xffff != 0, got %lu\n", userdata & 0xffff);
    ok(userdata >> 16, "expected userdata >> 16 != 0, got %lu\n", userdata >> 16);

    /* test TpReleaseCleanupGroupMembers on a work item */
    userdata = 0;
    for (i = 0; i < 10; i++)
        pTpPostWork(work);
    for (i = 0; i < 3; i++)
        pTpPostWork(work2);
    pTpReleaseCleanupGroupMembers(group, FALSE, NULL);
    pTpWaitForWork(work, TRUE);
    ok((userdata & 0xffff) < 10, "expected userdata & 0xffff < 10, got %lu\n", userdata & 0xffff);
    ok((userdata >> 16) == 3, "expected userdata >> 16 == 3, got %lu\n", userdata >> 16);

    /* cleanup */
    pTpReleaseWork(work);
    pTpReleaseCleanupGroup(group);
    pTpReleasePool(pool);
}

static void CALLBACK simple_release_cb(TP_CALLBACK_INSTANCE *instance, void *userdata)
{
    HANDLE *semaphores = userdata;
    ReleaseSemaphore(semaphores, 1, NULL);
    Sleep(200); /* wait until main thread is in TpReleaseCleanupGroupMembers */
}

static void CALLBACK work_release_cb(TP_CALLBACK_INSTANCE *instance, void *userdata, TP_WORK *work)
{
    HANDLE semaphore = userdata;
    ReleaseSemaphore(semaphore, 1, NULL);
    Sleep(200); /* wait until main thread is in TpReleaseCleanupGroupMembers */
    pTpReleaseWork(work);
}

static void CALLBACK timer_release_cb(TP_CALLBACK_INSTANCE *instance, void *userdata, TP_TIMER *timer)
{
    HANDLE semaphore = userdata;
    ReleaseSemaphore(semaphore, 1, NULL);
    Sleep(200); /* wait until main thread is in TpReleaseCleanupGroupMembers */
    pTpReleaseTimer(timer);
}

static void CALLBACK wait_release_cb(TP_CALLBACK_INSTANCE *instance, void *userdata,
                                     TP_WAIT *wait, TP_WAIT_RESULT result)
{
    HANDLE semaphore = userdata;
    ReleaseSemaphore(semaphore, 1, NULL);
    Sleep(200); /* wait until main thread is in TpReleaseCleanupGroupMembers */
    pTpReleaseWait(wait);
}

static void test_tp_group_wait(void)
{
    TP_CALLBACK_ENVIRON environment;
    TP_CLEANUP_GROUP *group;
    LARGE_INTEGER when;
    HANDLE semaphore;
    NTSTATUS status;
    TP_TIMER *timer;
    TP_WAIT *wait;
    TP_WORK *work;
    TP_POOL *pool;
    DWORD result;

    semaphore = CreateSemaphoreA(NULL, 0, 1, NULL);
    ok(semaphore != NULL, "CreateSemaphoreA failed %lu\n", GetLastError());

    /* allocate new threadpool */
    pool = NULL;
    status = pTpAllocPool(&pool, NULL);
    ok(!status, "TpAllocPool failed with status %lx\n", status);
    ok(pool != NULL, "expected pool != NULL\n");

    /* allocate a cleanup group */
    group = NULL;
    status = pTpAllocCleanupGroup(&group);
    ok(!status, "TpAllocCleanupGroup failed with status %lx\n", status);
    ok(group != NULL, "expected pool != NULL\n");

    /* release work object during TpReleaseCleanupGroupMembers */
    work = NULL;
    memset(&environment, 0, sizeof(environment));
    environment.Version = 1;
    environment.Pool = pool;
    environment.CleanupGroup = group;
    status = pTpAllocWork(&work, work_release_cb, semaphore, &environment);
    ok(!status, "TpAllocWork failed with status %lx\n", status);
    ok(work != NULL, "expected work != NULL\n");
    pTpPostWork(work);
    result = WaitForSingleObject(semaphore, 1000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    pTpReleaseCleanupGroupMembers(group, FALSE, NULL);

    /* release timer object during TpReleaseCleanupGroupMembers */
    timer = NULL;
    memset(&environment, 0, sizeof(environment));
    environment.Version = 1;
    environment.Pool = pool;
    environment.CleanupGroup = group;
    status = pTpAllocTimer(&timer, timer_release_cb, semaphore, &environment);
    ok(!status, "TpAllocTimer failed with status %lx\n", status);
    ok(timer != NULL, "expected timer != NULL\n");
    when.QuadPart = 0;
    pTpSetTimer(timer, &when, 0, 0);
    result = WaitForSingleObject(semaphore, 1000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    pTpReleaseCleanupGroupMembers(group, FALSE, NULL);

    /* release wait object during TpReleaseCleanupGroupMembers */
    wait = NULL;
    memset(&environment, 0, sizeof(environment));
    environment.Version = 1;
    environment.Pool = pool;
    environment.CleanupGroup = group;
    status = pTpAllocWait(&wait, wait_release_cb, semaphore, &environment);
    ok(!status, "TpAllocWait failed with status %lx\n", status);
    ok(wait != NULL, "expected wait != NULL\n");
    when.QuadPart = 0;
    pTpSetWait(wait, INVALID_HANDLE_VALUE, &when);
    result = WaitForSingleObject(semaphore, 1000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    pTpReleaseCleanupGroupMembers(group, FALSE, NULL);

    /* cleanup */
    pTpReleaseCleanupGroup(group);
    pTpReleasePool(pool);
    CloseHandle(semaphore);
}

static DWORD group_cancel_tid;

static void CALLBACK simple_group_cancel_cb(TP_CALLBACK_INSTANCE *instance, void *userdata)
{
    HANDLE *semaphores = userdata;
    NTSTATUS status;
    DWORD result;
    int i;

    status = pTpCallbackMayRunLong(instance);
    ok(status == STATUS_TOO_MANY_THREADS || broken(status == 1) /* Win Vista / 2008 */,
       "expected STATUS_TOO_MANY_THREADS, got %08lx\n", status);

    ReleaseSemaphore(semaphores[1], 1, NULL);
    for (i = 0; i < 4; i++)
    {
        result = WaitForSingleObject(semaphores[0], 1000);
        ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    }
    ReleaseSemaphore(semaphores[1], 1, NULL);
}

static void CALLBACK work_group_cancel_cb(TP_CALLBACK_INSTANCE *instance, void *userdata, TP_WORK *work)
{
    HANDLE *semaphores = userdata;
    DWORD result;

    ReleaseSemaphore(semaphores[1], 1, NULL);
    result = WaitForSingleObject(semaphores[0], 200);
    ok(result == WAIT_TIMEOUT, "WaitForSingleObject returned %lu\n", result);
}

static void CALLBACK group_cancel_cleanup_release_cb(void *object, void *userdata)
{
    HANDLE *semaphores = userdata;
    group_cancel_tid = GetCurrentThreadId();
    ok(object == (void *)0xdeadbeef, "expected 0xdeadbeef, got %p\n", object);
    ReleaseSemaphore(semaphores[0], 1, NULL);
}

static void CALLBACK group_cancel_cleanup_release2_cb(void *object, void *userdata)
{
    HANDLE *semaphores = userdata;
    group_cancel_tid = GetCurrentThreadId();
    ok(object == userdata, "expected %p, got %p\n", userdata, object);
    ReleaseSemaphore(semaphores[0], 1, NULL);
}

static void CALLBACK group_cancel_cleanup_increment_cb(void *object, void *userdata)
{
    group_cancel_tid = GetCurrentThreadId();
    InterlockedIncrement((LONG *)userdata);
}

static void CALLBACK unexpected_simple_cb(TP_CALLBACK_INSTANCE *instance, void *userdata)
{
    ok(0, "Unexpected callback\n");
}

static void CALLBACK unexpected_work_cb(TP_CALLBACK_INSTANCE *instance, void *userdata, TP_WORK *work)
{
    ok(0, "Unexpected callback\n");
}

static void CALLBACK unexpected_timer_cb(TP_CALLBACK_INSTANCE *instance, void *userdata, TP_TIMER *timer)
{
    ok(0, "Unexpected callback\n");
}

static void CALLBACK unexpected_wait_cb(TP_CALLBACK_INSTANCE *instance, void *userdata,
                                        TP_WAIT *wait, TP_WAIT_RESULT result)
{
    ok(0, "Unexpected callback\n");
}

static void CALLBACK unexpected_group_cancel_cleanup_cb(void *object, void *userdata)
{
    ok(0, "Unexpected callback\n");
}

static void test_tp_group_cancel(void)
{
    TP_CALLBACK_ENVIRON environment;
    TP_CLEANUP_GROUP *group;
    LONG userdata, userdata2;
    HANDLE semaphores[2];
    NTSTATUS status;
    TP_TIMER *timer;
    TP_WAIT *wait;
    TP_WORK *work;
    TP_POOL *pool;
    DWORD result;
    int i;

    semaphores[0] = CreateSemaphoreA(NULL, 0, 4, NULL);
    ok(semaphores[0] != NULL, "CreateSemaphoreA failed %lu\n", GetLastError());
    semaphores[1] = CreateSemaphoreA(NULL, 0, 1, NULL);
    ok(semaphores[1] != NULL, "CreateSemaphoreA failed %lu\n", GetLastError());

    /* allocate new threadpool with only one thread */
    pool = NULL;
    status = pTpAllocPool(&pool, NULL);
    ok(!status, "TpAllocPool failed with status %lx\n", status);
    ok(pool != NULL, "expected pool != NULL\n");
    pTpSetPoolMaxThreads(pool, 1);

    /* allocate a cleanup group */
    group = NULL;
    status = pTpAllocCleanupGroup(&group);
    ok(!status, "TpAllocCleanupGroup failed with status %lx\n", status);
    ok(group != NULL, "expected pool != NULL\n");

    /* test execution of cancellation callback */
    memset(&environment, 0, sizeof(environment));
    environment.Version = 1;
    environment.Pool = pool;
    status = pTpSimpleTryPost(simple_group_cancel_cb, semaphores, &environment);
    ok(!status, "TpSimpleTryPost failed with status %lx\n", status);
    result = WaitForSingleObject(semaphores[1], 1000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);

    memset(&environment, 0, sizeof(environment));
    environment.Version = 1;
    environment.Pool = pool;
    environment.CleanupGroup = group;
    environment.CleanupGroupCancelCallback = group_cancel_cleanup_release_cb;
    status = pTpSimpleTryPost(unexpected_simple_cb, (void *)0xdeadbeef, &environment);
    ok(!status, "TpSimpleTryPost failed with status %lx\n", status);

    work = NULL;
    status = pTpAllocWork(&work, unexpected_work_cb, (void *)0xdeadbeef, &environment);
    ok(!status, "TpAllocWork failed with status %lx\n", status);
    ok(work != NULL, "expected work != NULL\n");

    timer = NULL;
    status = pTpAllocTimer(&timer, unexpected_timer_cb, (void *)0xdeadbeef, &environment);
    ok(!status, "TpAllocTimer failed with status %lx\n", status);
    ok(timer != NULL, "expected timer != NULL\n");

    wait = NULL;
    status = pTpAllocWait(&wait, unexpected_wait_cb, (void *)0xdeadbeef, &environment);
    ok(!status, "TpAllocWait failed with status %lx\n", status);
    ok(wait != NULL, "expected wait != NULL\n");

    group_cancel_tid = 0xdeadbeef;
    pTpReleaseCleanupGroupMembers(group, TRUE, semaphores);
    result = WaitForSingleObject(semaphores[1], 1000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    ok(group_cancel_tid == GetCurrentThreadId(), "expected tid %lx, got %lx\n",
       GetCurrentThreadId(), group_cancel_tid);

    /* test if cancellation callbacks are executed before or after wait */
    work = NULL;
    memset(&environment, 0, sizeof(environment));
    environment.Version = 1;
    environment.Pool = pool;
    environment.CleanupGroup = group;
    environment.CleanupGroupCancelCallback = group_cancel_cleanup_release2_cb;
    status = pTpAllocWork(&work, work_group_cancel_cb, semaphores, &environment);
    ok(!status, "TpAllocWork failed with status %lx\n", status);
    ok(work != NULL, "expected work != NULL\n");
    pTpPostWork(work);
    pTpPostWork(work);

    result = WaitForSingleObject(semaphores[1], 1000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);

    group_cancel_tid = 0xdeadbeef;
    pTpReleaseCleanupGroupMembers(group, TRUE, semaphores);
    result = WaitForSingleObject(semaphores[0], 1000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    ok(group_cancel_tid == GetCurrentThreadId(), "expected tid %lx, got %lx\n",
       GetCurrentThreadId(), group_cancel_tid);

    /* group cancel callback is not executed if object is destroyed while waiting */
    work = NULL;
    memset(&environment, 0, sizeof(environment));
    environment.Version = 1;
    environment.Pool = pool;
    environment.CleanupGroup = group;
    environment.CleanupGroupCancelCallback = unexpected_group_cancel_cleanup_cb;
    status = pTpAllocWork(&work, work_release_cb, semaphores[1], &environment);
    ok(!status, "TpAllocWork failed with status %lx\n", status);
    ok(work != NULL, "expected work != NULL\n");
    pTpPostWork(work);

    result = WaitForSingleObject(semaphores[1], 1000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    pTpReleaseCleanupGroupMembers(group, TRUE, NULL);

    /* terminated simple callbacks should not trigger the group cancel callback */
    memset(&environment, 0, sizeof(environment));
    environment.Version = 1;
    environment.Pool = pool;
    environment.CleanupGroup = group;
    environment.CleanupGroupCancelCallback = unexpected_group_cancel_cleanup_cb;
    status = pTpSimpleTryPost(simple_release_cb, semaphores[1], &environment);
    ok(!status, "TpSimpleTryPost failed with status %lx\n", status);
    result = WaitForSingleObject(semaphores[1], 1000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    pTpReleaseCleanupGroupMembers(group, TRUE, semaphores);

    /* test cancellation callback for objects with multiple instances */
    work = NULL;
    memset(&environment, 0, sizeof(environment));
    environment.Version = 1;
    environment.Pool = pool;
    environment.CleanupGroup = group;
    environment.CleanupGroupCancelCallback = group_cancel_cleanup_increment_cb;
    status = pTpAllocWork(&work, work_cb, &userdata, &environment);
    ok(!status, "TpAllocWork failed with status %lx\n", status);
    ok(work != NULL, "expected work != NULL\n");

    /* post 10 identical work items at once */
    userdata = userdata2 = 0;
    for (i = 0; i < 10; i++)
        pTpPostWork(work);

    /* check if we get multiple cancellation callbacks */
    group_cancel_tid = 0xdeadbeef;
    pTpReleaseCleanupGroupMembers(group, TRUE, &userdata2);
    ok(userdata <= 5, "expected userdata <= 5, got %lu\n", userdata);
    ok(userdata2 == 1, "expected only one cancellation callback, got %lu\n", userdata2);
    ok(group_cancel_tid == GetCurrentThreadId(), "expected tid %lx, got %lx\n",
       GetCurrentThreadId(), group_cancel_tid);

    /* the cancellation callback also runs when pending callbacks are not cancelled */
    status = pTpAllocWork(&work, work_cb, &userdata, &environment);
    ok(!status, "TpAllocWork failed with status %lx\n", status);
    status = pTpAllocTimer(&timer, unexpected_timer_cb, NULL, &environment);
    ok(!status, "TpAllocTimer failed with status %lx\n", status);
    status = pTpAllocWait(&wait, unexpected_wait_cb, NULL, &environment);
    ok(!status, "TpAllocWait failed with status %lx\n", status);
    userdata = userdata2 = 0;
    pTpPostWork(work);
    group_cancel_tid = 0xdeadbeef;
    pTpReleaseCleanupGroupMembers(group, FALSE, &userdata2);
    ok(userdata == 1, "expected userdata = 1, got %lu\n", userdata);
    ok(userdata2 == 3, "expected 3 cancellation callbacks, got %lu\n", userdata2);
    ok(group_cancel_tid == GetCurrentThreadId(), "expected tid %lx, got %lx\n",
       GetCurrentThreadId(), group_cancel_tid);

    /* cleanup */
    pTpReleaseCleanupGroup(group);
    pTpReleasePool(pool);
    CloseHandle(semaphores[0]);
    CloseHandle(semaphores[1]);
}

static void CALLBACK instance_semaphore_completion_cb(TP_CALLBACK_INSTANCE *instance, void *userdata)
{
    HANDLE *semaphores = userdata;
    pTpCallbackReleaseSemaphoreOnCompletion(instance, semaphores[0], 1);
}

static void CALLBACK instance_finalization_cb(TP_CALLBACK_INSTANCE *instance, void *userdata)
{
    HANDLE *semaphores = userdata;
    ReleaseSemaphore(semaphores[1], 1, NULL);
}

static void test_tp_instance(void)
{
    TP_CALLBACK_ENVIRON environment;
    HANDLE semaphores[2];
    NTSTATUS status;
    TP_POOL *pool;
    DWORD result;

    semaphores[0] = CreateSemaphoreW(NULL, 0, 1, NULL);
    ok(semaphores[0] != NULL, "failed to create semaphore\n");
    semaphores[1] = CreateSemaphoreW(NULL, 0, 1, NULL);
    ok(semaphores[1] != NULL, "failed to create semaphore\n");

    /* allocate new threadpool */
    pool = NULL;
    status = pTpAllocPool(&pool, NULL);
    ok(!status, "TpAllocPool failed with status %lx\n", status);
    ok(pool != NULL, "expected pool != NULL\n");

    /* test for TpCallbackReleaseSemaphoreOnCompletion */
    memset(&environment, 0, sizeof(environment));
    environment.Version = 1;
    environment.Pool = pool;
    status = pTpSimpleTryPost(instance_semaphore_completion_cb, semaphores, &environment);
    ok(!status, "TpSimpleTryPost failed with status %lx\n", status);
    result = WaitForSingleObject(semaphores[0], 1000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);

    /* test for finalization callback */
    memset(&environment, 0, sizeof(environment));
    environment.Version = 1;
    environment.Pool = pool;
    environment.FinalizationCallback = instance_finalization_cb;
    status = pTpSimpleTryPost(instance_semaphore_completion_cb, semaphores, &environment);
    ok(!status, "TpSimpleTryPost failed with status %lx\n", status);
    result = WaitForSingleObject(semaphores[0], 1000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    result = WaitForSingleObject(semaphores[1], 1000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);

    /* cleanup */
    pTpReleasePool(pool);
    CloseHandle(semaphores[0]);
    CloseHandle(semaphores[1]);
}

static void CALLBACK disassociate_cb(TP_CALLBACK_INSTANCE *instance, void *userdata, TP_WORK *work)
{
    HANDLE *semaphores = userdata;
    DWORD result;

    pTpDisassociateCallback(instance);
    result = WaitForSingleObject(semaphores[0], 1000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    ReleaseSemaphore(semaphores[1], 1, NULL);
}

static void CALLBACK disassociate2_cb(TP_CALLBACK_INSTANCE *instance, void *userdata, TP_WORK *work)
{
    HANDLE *semaphores = userdata;
    DWORD result;

    pTpDisassociateCallback(instance);
    result = WaitForSingleObject(semaphores[0], 100);
    ok(result == WAIT_TIMEOUT, "WaitForSingleObject returned %lu\n", result);
    ReleaseSemaphore(semaphores[1], 1, NULL);
}

static void CALLBACK disassociate3_cb(TP_CALLBACK_INSTANCE *instance, void *userdata)
{
    HANDLE *semaphores = userdata;
    DWORD result;

    pTpDisassociateCallback(instance);
    result = WaitForSingleObject(semaphores[0], 100);
    ok(result == WAIT_TIMEOUT, "WaitForSingleObject returned %lu\n", result);
    ReleaseSemaphore(semaphores[1], 1, NULL);
}

static void test_tp_disassociate(void)
{
    TP_CALLBACK_ENVIRON environment;
    TP_CLEANUP_GROUP *group;
    HANDLE semaphores[2];
    NTSTATUS status;
    TP_POOL *pool;
    TP_WORK *work;
    DWORD result;

    semaphores[0] = CreateSemaphoreW(NULL, 0, 1, NULL);
    ok(semaphores[0] != NULL, "failed to create semaphore\n");
    semaphores[1] = CreateSemaphoreW(NULL, 0, 1, NULL);
    ok(semaphores[1] != NULL, "failed to create semaphore\n");

    /* allocate new threadpool and cleanup group */
    pool = NULL;
    status = pTpAllocPool(&pool, NULL);
    ok(!status, "TpAllocPool failed with status %lx\n", status);
    ok(pool != NULL, "expected pool != NULL\n");

    group = NULL;
    status = pTpAllocCleanupGroup(&group);
    ok(!status, "TpAllocCleanupGroup failed with status %lx\n", status);
    ok(group != NULL, "expected pool != NULL\n");

    /* test TpDisassociateCallback on work objects without group */
    work = NULL;
    memset(&environment, 0, sizeof(environment));
    environment.Version = 1;
    environment.Pool = pool;
    status = pTpAllocWork(&work, disassociate_cb, semaphores, &environment);
    ok(!status, "TpAllocWork failed with status %lx\n", status);
    ok(work != NULL, "expected work != NULL\n");

    pTpPostWork(work);
    pTpWaitForWork(work, FALSE);

    result = WaitForSingleObject(semaphores[1], 100);
    ok(result == WAIT_TIMEOUT, "WaitForSingleObject returned %lu\n", result);
    ReleaseSemaphore(semaphores[0], 1, NULL);
    result = WaitForSingleObject(semaphores[1], 1000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    pTpReleaseWork(work);

    /* test TpDisassociateCallback on work objects with group (1) */
    work = NULL;
    memset(&environment, 0, sizeof(environment));
    environment.Version = 1;
    environment.Pool = pool;
    environment.CleanupGroup = group;
    status = pTpAllocWork(&work, disassociate_cb, semaphores, &environment);
    ok(!status, "TpAllocWork failed with status %lx\n", status);
    ok(work != NULL, "expected work != NULL\n");

    pTpPostWork(work);
    pTpWaitForWork(work, FALSE);

    result = WaitForSingleObject(semaphores[1], 100);
    ok(result == WAIT_TIMEOUT, "WaitForSingleObject returned %lu\n", result);
    ReleaseSemaphore(semaphores[0], 1, NULL);
    result = WaitForSingleObject(semaphores[1], 1000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    pTpReleaseCleanupGroupMembers(group, FALSE, NULL);

    /* test TpDisassociateCallback on work objects with group (2) */
    work = NULL;
    memset(&environment, 0, sizeof(environment));
    environment.Version = 1;
    environment.Pool = pool;
    environment.CleanupGroup = group;
    status = pTpAllocWork(&work, disassociate2_cb, semaphores, &environment);
    ok(!status, "TpAllocWork failed with status %lx\n", status);
    ok(work != NULL, "expected work != NULL\n");

    pTpPostWork(work);
    pTpReleaseCleanupGroupMembers(group, FALSE, NULL);

    ReleaseSemaphore(semaphores[0], 1, NULL);
    result = WaitForSingleObject(semaphores[1], 1000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    result = WaitForSingleObject(semaphores[0], 1000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);

    /* test TpDisassociateCallback on simple callbacks */
    memset(&environment, 0, sizeof(environment));
    environment.Version = 1;
    environment.Pool = pool;
    environment.CleanupGroup = group;
    status = pTpSimpleTryPost(disassociate3_cb, semaphores, &environment);
    ok(!status, "TpSimpleTryPost failed with status %lx\n", status);

    pTpReleaseCleanupGroupMembers(group, FALSE, NULL);

    ReleaseSemaphore(semaphores[0], 1, NULL);
    result = WaitForSingleObject(semaphores[1], 1000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    result = WaitForSingleObject(semaphores[0], 1000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);

    /* cleanup */
    pTpReleaseCleanupGroup(group);
    pTpReleasePool(pool);
    CloseHandle(semaphores[0]);
    CloseHandle(semaphores[1]);
}

static void CALLBACK timer_cb(TP_CALLBACK_INSTANCE *instance, void *userdata, TP_TIMER *timer)
{
    HANDLE semaphore = userdata;
    ReleaseSemaphore(semaphore, 1, NULL);
}

static void test_tp_timer(void)
{
    TP_CALLBACK_ENVIRON environment;
    DWORD result, ticks;
    LARGE_INTEGER when;
    HANDLE semaphore;
    NTSTATUS status;
    TP_TIMER *timer;
    TP_POOL *pool;
    BOOL success;
    int i;

    semaphore = CreateSemaphoreA(NULL, 0, 1, NULL);
    ok(semaphore != NULL, "CreateSemaphoreA failed %lu\n", GetLastError());

    /* allocate new threadpool */
    pool = NULL;
    status = pTpAllocPool(&pool, NULL);
    ok(!status, "TpAllocPool failed with status %lx\n", status);
    ok(pool != NULL, "expected pool != NULL\n");

    /* allocate new timer */
    timer = NULL;
    memset(&environment, 0, sizeof(environment));
    environment.Version = 1;
    environment.Pool = pool;
    status = pTpAllocTimer(&timer, timer_cb, semaphore, &environment);
    ok(!status, "TpAllocTimer failed with status %lx\n", status);
    ok(timer != NULL, "expected timer != NULL\n");

    success = pTpIsTimerSet(timer);
    ok(!success, "TpIsTimerSet returned TRUE\n");

    /* test timer with a relative timeout */
    when.QuadPart = (ULONGLONG)200 * -10000;
    pTpSetTimer(timer, &when, 0, 0);
    success = pTpIsTimerSet(timer);
    ok(success, "TpIsTimerSet returned FALSE\n");

    pTpWaitForTimer(timer, FALSE);

    result = WaitForSingleObject(semaphore, 100);
    ok(result == WAIT_TIMEOUT, "WaitForSingleObject returned %lu\n", result);
    result = WaitForSingleObject(semaphore, 200);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    success = pTpIsTimerSet(timer);
    ok(success, "TpIsTimerSet returned FALSE\n");

    /* test timer with an absolute timeout */
    NtQuerySystemTime( &when );
    when.QuadPart += (ULONGLONG)200 * 10000;
    pTpSetTimer(timer, &when, 0, 0);
    success = pTpIsTimerSet(timer);
    ok(success, "TpIsTimerSet returned FALSE\n");

    pTpWaitForTimer(timer, FALSE);

    result = WaitForSingleObject(semaphore, 100);
    ok(result == WAIT_TIMEOUT, "WaitForSingleObject returned %lu\n", result);
    result = WaitForSingleObject(semaphore, 200);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    success = pTpIsTimerSet(timer);
    ok(success, "TpIsTimerSet returned FALSE\n");

    /* test timer with zero timeout */
    when.QuadPart = 0;
    pTpSetTimer(timer, &when, 0, 0);
    success = pTpIsTimerSet(timer);
    ok(success, "TpIsTimerSet returned FALSE\n");

    pTpWaitForTimer(timer, FALSE);

    result = WaitForSingleObject(semaphore, 50);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    success = pTpIsTimerSet(timer);
    ok(success, "TpIsTimerSet returned FALSE\n");

    /* unset the timer */
    pTpSetTimer(timer, NULL, 0, 0);
    success = pTpIsTimerSet(timer);
    ok(!success, "TpIsTimerSet returned TRUE\n");
    pTpWaitForTimer(timer, TRUE);

    pTpReleaseTimer(timer);
    CloseHandle(semaphore);

    semaphore = CreateSemaphoreA(NULL, 0, 3, NULL);
    ok(semaphore != NULL, "CreateSemaphoreA failed %lu\n", GetLastError());

    /* allocate a new timer */
    timer = NULL;
    memset(&environment, 0, sizeof(environment));
    environment.Version = 1;
    environment.Pool = pool;
    status = pTpAllocTimer(&timer, timer_cb, semaphore, &environment);
    ok(!status, "TpAllocTimer failed with status %lx\n", status);
    ok(timer != NULL, "expected timer != NULL\n");

    /* test a relative timeout repeated periodically */
    when.QuadPart = (ULONGLONG)200 * -10000;
    pTpSetTimer(timer, &when, 200, 0);
    success = pTpIsTimerSet(timer);
    ok(success, "TpIsTimerSet returned FALSE\n");

    /* wait until the timer was triggered three times */
    ticks = GetTickCount();
    for (i = 0; i < 3; i++)
    {
        result = WaitForSingleObject(semaphore, 1000);
        ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    }
    ticks = GetTickCount() - ticks;
    ok(ticks >= 500 && (ticks <= 700 || broken(ticks <= 750)) /* Win 7 */,
       "expected approximately 600 ticks, got %lu\n", ticks);

    /* unset the timer */
    pTpSetTimer(timer, NULL, 0, 0);
    success = pTpIsTimerSet(timer);
    ok(!success, "TpIsTimerSet returned TRUE\n");
    pTpWaitForTimer(timer, TRUE);
    pTpReleaseTimer(timer);

    /* TpSetTimerEx */
    status = pTpAllocTimer(&timer, timer_cb, semaphore, &environment);
    ok(!status, "TpAllocTimer failed with status %lx\n", status);
    ok(!!timer, "Expected timer != NULL\n");

    success = pTpIsTimerSet(timer);
    ok(!success, "Unexpected value %d.\n", success);
    when.QuadPart = (ULONGLONG)200 * -10000;
    success = pTpSetTimerEx(timer, &when, 200, 0);
    ok(!success, "Unexpected value %d.\n", success);
    success = pTpIsTimerSet(timer);
    ok(success, "Unexpected value %d.\n", success);

    /* unset the timer */
    success = pTpSetTimerEx(timer, NULL, 0, 0);
    ok(success, "Unexpected value %d.\n", success);
    success = pTpIsTimerSet(timer);
    ok(!success, "Unexpected value %d.\n", success);
    pTpWaitForTimer(timer, TRUE);

    /* cleanup */
    pTpReleaseTimer(timer);
    pTpReleasePool(pool);
    CloseHandle(semaphore);
}

struct window_length_info
{
    HANDLE semaphore;
    DWORD ticks;
};

static void CALLBACK window_length_cb(TP_CALLBACK_INSTANCE *instance, void *userdata, TP_TIMER *timer)
{
    struct window_length_info *info = userdata;
    info->ticks = GetTickCount();
    ReleaseSemaphore(info->semaphore, 1, NULL);
}

static void test_tp_window_length(void)
{
    struct window_length_info info1, info2;
    TP_CALLBACK_ENVIRON environment;
    TP_TIMER *timer1, *timer2;
    LARGE_INTEGER when;
    HANDLE semaphore;
    NTSTATUS status;
    TP_POOL *pool;
    DWORD result;
    BOOL merged;

    semaphore = CreateSemaphoreA(NULL, 0, 2, NULL);
    ok(semaphore != NULL, "CreateSemaphoreA failed %lu\n", GetLastError());

    /* allocate new threadpool */
    pool = NULL;
    status = pTpAllocPool(&pool, NULL);
    ok(!status, "TpAllocPool failed with status %lx\n", status);
    ok(pool != NULL, "expected pool != NULL\n");

    /* allocate two identical timers */
    memset(&environment, 0, sizeof(environment));
    environment.Version = 1;
    environment.Pool = pool;

    timer1 = NULL;
    info1.semaphore = semaphore;
    status = pTpAllocTimer(&timer1, window_length_cb, &info1, &environment);
    ok(!status, "TpAllocTimer failed with status %lx\n", status);
    ok(timer1 != NULL, "expected timer1 != NULL\n");

    timer2 = NULL;
    info2.semaphore = semaphore;
    status = pTpAllocTimer(&timer2, window_length_cb, &info2, &environment);
    ok(!status, "TpAllocTimer failed with status %lx\n", status);
    ok(timer2 != NULL, "expected timer2 != NULL\n");

    /* choose parameters so that timers are not merged */
    info1.ticks = 0;
    info2.ticks = 0;

    NtQuerySystemTime( &when );
    when.QuadPart += (ULONGLONG)250 * 10000;
    pTpSetTimer(timer2, &when, 0, 0);
    Sleep(50);
    when.QuadPart -= (ULONGLONG)150 * 10000;
    pTpSetTimer(timer1, &when, 0, 75);

    result = WaitForSingleObject(semaphore, 1000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    result = WaitForSingleObject(semaphore, 1000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    ok(info1.ticks != 0 && info2.ticks != 0, "expected that ticks are nonzero\n");
    ok(info2.ticks >= info1.ticks + 75 || broken(info2.ticks < info1.ticks + 75) /* Win 2008 */,
       "expected that timers are not merged\n");

    /* timers will be merged */
    info1.ticks = 0;
    info2.ticks = 0;

    NtQuerySystemTime( &when );
    when.QuadPart += (ULONGLONG)250 * 10000;
    pTpSetTimer(timer2, &when, 0, 0);
    Sleep(50);
    when.QuadPart -= (ULONGLONG)150 * 10000;
    pTpSetTimer(timer1, &when, 0, 200);

    result = WaitForSingleObject(semaphore, 1000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    result = WaitForSingleObject(semaphore, 1000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    ok(info1.ticks != 0 && info2.ticks != 0, "expected that ticks are nonzero\n");
    merged = info2.ticks >= info1.ticks - 50 && info2.ticks <= info1.ticks + 50;
    ok(merged || broken(!merged) /* Win 10 */, "expected that timers are merged\n");

    /* on Windows the timers also get merged in this case */
    info1.ticks = 0;
    info2.ticks = 0;

    NtQuerySystemTime( &when );
    when.QuadPart += (ULONGLONG)100 * 10000;
    pTpSetTimer(timer1, &when, 0, 200);
    Sleep(50);
    when.QuadPart += (ULONGLONG)150 * 10000;
    pTpSetTimer(timer2, &when, 0, 0);

    result = WaitForSingleObject(semaphore, 1000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    result = WaitForSingleObject(semaphore, 1000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    ok(info1.ticks != 0 && info2.ticks != 0, "expected that ticks are nonzero\n");
    merged = info2.ticks >= info1.ticks - 50 && info2.ticks <= info1.ticks + 50;
    todo_wine
    ok(merged || broken(!merged) /* Win 10 */, "expected that timers are merged\n");

    /* cleanup */
    pTpReleaseTimer(timer1);
    pTpReleaseTimer(timer2);
    pTpReleasePool(pool);
    CloseHandle(semaphore);
}

struct wait_info
{
    HANDLE semaphore;
    LONG userdata;
};

static void CALLBACK wait_cb(TP_CALLBACK_INSTANCE *instance, void *userdata,
                             TP_WAIT *wait, TP_WAIT_RESULT result)
{
    struct wait_info *info = userdata;
    if (result == WAIT_OBJECT_0)
        InterlockedIncrement(&info->userdata);
    else if (result == WAIT_TIMEOUT)
        InterlockedExchangeAdd(&info->userdata, 0x10000);
    else
        ok(0, "unexpected result %lu\n", result);
    ReleaseSemaphore(info->semaphore, 1, NULL);
}

static void test_tp_wait(void)
{
    TP_CALLBACK_ENVIRON environment;
    TP_WAIT *wait1, *wait2;
    struct wait_info info;
    HANDLE semaphores[2];
    LARGE_INTEGER when;
    NTSTATUS status;
    TP_POOL *pool;
    DWORD result;

    semaphores[0] = CreateSemaphoreW(NULL, 0, 2, NULL);
    ok(semaphores[0] != NULL, "failed to create semaphore\n");
    semaphores[1] = CreateSemaphoreW(NULL, 0, 1, NULL);
    ok(semaphores[1] != NULL, "failed to create semaphore\n");
    info.semaphore = semaphores[0];

    /* allocate new threadpool */
    pool = NULL;
    status = pTpAllocPool(&pool, NULL);
    ok(!status, "TpAllocPool failed with status %lx\n", status);
    ok(pool != NULL, "expected pool != NULL\n");

    /* allocate new wait items */
    memset(&environment, 0, sizeof(environment));
    environment.Version = 1;
    environment.Pool = pool;

    wait1 = NULL;
    status = pTpAllocWait(&wait1, wait_cb, &info, &environment);
    ok(!status, "TpAllocWait failed with status %lx\n", status);
    ok(wait1 != NULL, "expected wait1 != NULL\n");

    wait2 = NULL;
    status = pTpAllocWait(&wait2, wait_cb, &info, &environment);
    ok(!status, "TpAllocWait failed with status %lx\n", status);
    ok(wait2 != NULL, "expected wait2 != NULL\n");

    /* infinite timeout, signal the semaphore immediately */
    info.userdata = 0;
    pTpSetWait(wait1, semaphores[1], NULL);
    ReleaseSemaphore(semaphores[1], 1, NULL);
    result = WaitForSingleObject(semaphores[0], 100);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    ok(info.userdata == 1, "expected info.userdata = 1, got %lu\n", info.userdata);
    result = WaitForSingleObject(semaphores[1], 0);
    ok(result == WAIT_TIMEOUT, "WaitForSingleObject returned %lu\n", result);

    /* relative timeout, no event */
    info.userdata = 0;
    when.QuadPart = (ULONGLONG)200 * -10000;
    pTpSetWait(wait1, semaphores[1], &when);
    result = WaitForSingleObject(semaphores[0], 100);
    ok(result == WAIT_TIMEOUT, "WaitForSingleObject returned %lu\n", result);
    ok(info.userdata == 0, "expected info.userdata = 0, got %lu\n", info.userdata);
    result = WaitForSingleObject(semaphores[0], 200);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    ok(info.userdata == 0x10000, "expected info.userdata = 0x10000, got %lu\n", info.userdata);
    result = WaitForSingleObject(semaphores[1], 0);
    ok(result == WAIT_TIMEOUT, "WaitForSingleObject returned %lu\n", result);

    /* repeat test with call to TpWaitForWait(..., TRUE) */
    info.userdata = 0;
    when.QuadPart = (ULONGLONG)200 * -10000;
    pTpSetWait(wait1, semaphores[1], &when);
    result = WaitForSingleObject(semaphores[0], 100);
    ok(result == WAIT_TIMEOUT, "WaitForSingleObject returned %lu\n", result);
    pTpWaitForWait(wait1, TRUE);
    ok(info.userdata == 0, "expected info.userdata = 0, got %lu\n", info.userdata);
    result = WaitForSingleObject(semaphores[0], 200);
    ok(result == WAIT_OBJECT_0 || broken(result == WAIT_TIMEOUT) /* Win 8 */,
       "WaitForSingleObject returned %lu\n", result);
    if (result == WAIT_OBJECT_0)
        ok(info.userdata == 0x10000, "expected info.userdata = 0x10000, got %lu\n", info.userdata);
    else
        ok(info.userdata == 0, "expected info.userdata = 0, got %lu\n", info.userdata);
    result = WaitForSingleObject(semaphores[1], 0);
    ok(result == WAIT_TIMEOUT, "WaitForSingleObject returned %lu\n", result);

    /* relative timeout, with event */
    info.userdata = 0;
    when.QuadPart = (ULONGLONG)200 * -10000;
    pTpSetWait(wait1, semaphores[1], &when);
    result = WaitForSingleObject(semaphores[0], 100);
    ok(result == WAIT_TIMEOUT, "WaitForSingleObject returned %lu\n", result);
    ok(info.userdata == 0, "expected info.userdata = 0, got %lu\n", info.userdata);
    ReleaseSemaphore(semaphores[1], 1, NULL);
    result = WaitForSingleObject(semaphores[0], 100);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    ok(info.userdata == 1, "expected info.userdata = 1, got %lu\n", info.userdata);
    result = WaitForSingleObject(semaphores[1], 0);
    ok(result == WAIT_TIMEOUT, "WaitForSingleObject returned %lu\n", result);

    /* repeat test with call to TpWaitForWait(..., TRUE) */
    info.userdata = 0;
    when.QuadPart = (ULONGLONG)200 * -10000;
    pTpSetWait(wait1, semaphores[1], &when);
    result = WaitForSingleObject(semaphores[0], 100);
    ok(result == WAIT_TIMEOUT, "WaitForSingleObject returned %lu\n", result);
    pTpWaitForWait(wait1, TRUE);
    ok(info.userdata == 0, "expected info.userdata = 0, got %lu\n", info.userdata);
    ReleaseSemaphore(semaphores[1], 1, NULL);
    result = WaitForSingleObject(semaphores[0], 100);
    ok(result == WAIT_OBJECT_0 || broken(result == WAIT_TIMEOUT) /* Win 8 */,
       "WaitForSingleObject returned %lu\n", result);
    if (result == WAIT_OBJECT_0)
    {
        ok(info.userdata == 1, "expected info.userdata = 1, got %lu\n", info.userdata);
        result = WaitForSingleObject(semaphores[1], 0);
        ok(result == WAIT_TIMEOUT, "WaitForSingleObject returned %lu\n", result);
    }
    else
    {
        ok(info.userdata == 0, "expected info.userdata = 0, got %lu\n", info.userdata);
        result = WaitForSingleObject(semaphores[1], 0);
        ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    }

    /* absolute timeout, no event */
    info.userdata = 0;
    NtQuerySystemTime( &when );
    when.QuadPart += (ULONGLONG)200 * 10000;
    pTpSetWait(wait1, semaphores[1], &when);
    result = WaitForSingleObject(semaphores[0], 100);
    ok(result == WAIT_TIMEOUT, "WaitForSingleObject returned %lu\n", result);
    ok(info.userdata == 0, "expected info.userdata = 0, got %lu\n", info.userdata);
    result = WaitForSingleObject(semaphores[0], 200);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    ok(info.userdata == 0x10000, "expected info.userdata = 0x10000, got %lu\n", info.userdata);
    result = WaitForSingleObject(semaphores[1], 0);
    ok(result == WAIT_TIMEOUT, "WaitForSingleObject returned %lu\n", result);

    /* absolute timeout, with event */
    info.userdata = 0;
    NtQuerySystemTime( &when );
    when.QuadPart += (ULONGLONG)200 * 10000;
    pTpSetWait(wait1, semaphores[1], &when);
    result = WaitForSingleObject(semaphores[0], 100);
    ok(result == WAIT_TIMEOUT, "WaitForSingleObject returned %lu\n", result);
    ok(info.userdata == 0, "expected info.userdata = 0, got %lu\n", info.userdata);
    ReleaseSemaphore(semaphores[1], 1, NULL);
    result = WaitForSingleObject(semaphores[0], 100);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    ok(info.userdata == 1, "expected info.userdata = 1, got %lu\n", info.userdata);
    result = WaitForSingleObject(semaphores[1], 0);
    ok(result == WAIT_TIMEOUT, "WaitForSingleObject returned %lu\n", result);

    /* test timeout of zero */
    info.userdata = 0;
    when.QuadPart = 0;
    pTpSetWait(wait1, semaphores[1], &when);
    result = WaitForSingleObject(semaphores[0], 100);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    ok(info.userdata == 0x10000, "expected info.userdata = 0x10000, got %lu\n", info.userdata);
    result = WaitForSingleObject(semaphores[1], 0);
    ok(result == WAIT_TIMEOUT, "WaitForSingleObject returned %lu\n", result);

    /* cancel a pending wait */
    info.userdata = 0;
    when.QuadPart = (ULONGLONG)250 * -10000;
    pTpSetWait(wait1, semaphores[1], &when);
    result = WaitForSingleObject(semaphores[0], 100);
    ok(result == WAIT_TIMEOUT, "WaitForSingleObject returned %lu\n", result);
    pTpSetWait(wait1, NULL, (void *)0xdeadbeef);
    Sleep(50);
    ReleaseSemaphore(semaphores[1], 1, NULL);
    result = WaitForSingleObject(semaphores[0], 100);
    ok(result == WAIT_TIMEOUT, "WaitForSingleObject returned %lu\n", result);
    ok(info.userdata == 0, "expected info.userdata = 0, got %lu\n", info.userdata);
    result = WaitForSingleObject(semaphores[1], 0);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);

    /* test with INVALID_HANDLE_VALUE */
    info.userdata = 0;
    when.QuadPart = 0;
    pTpSetWait(wait1, INVALID_HANDLE_VALUE, &when);
    result = WaitForSingleObject(semaphores[0], 100);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    ok(info.userdata == 0x10000, "expected info.userdata = 0x10000, got %lu\n", info.userdata);

    /* cancel a pending wait with INVALID_HANDLE_VALUE */
    info.userdata = 0;
    when.QuadPart = (ULONGLONG)250 * -10000;
    pTpSetWait(wait1, semaphores[1], &when);
    result = WaitForSingleObject(semaphores[0], 100);
    ok(result == WAIT_TIMEOUT, "WaitForSingleObject returned %lu\n", result);
    when.QuadPart = 0;
    pTpSetWait(wait1, INVALID_HANDLE_VALUE, &when);
    Sleep(50);
    ReleaseSemaphore(semaphores[1], 1, NULL);
    result = WaitForSingleObject(semaphores[0], 100);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    ok(info.userdata == 0x10000, "expected info.userdata = 0x10000, got %lu\n", info.userdata);
    result = WaitForSingleObject(semaphores[1], 0);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);

    CloseHandle(semaphores[1]);
    semaphores[1] = CreateSemaphoreW(NULL, 0, 2, NULL);
    ok(semaphores[1] != NULL, "failed to create semaphore\n");

    /* add two wait objects with the same semaphore */
    info.userdata = 0;
    pTpSetWait(wait1, semaphores[1], NULL);
    pTpSetWait(wait2, semaphores[1], NULL);
    Sleep(50);
    ReleaseSemaphore(semaphores[1], 1, NULL);
    result = WaitForSingleObject(semaphores[0], 100);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    result = WaitForSingleObject(semaphores[0], 100);
    ok(result == WAIT_TIMEOUT, "WaitForSingleObject returned %lu\n", result);
    ok(info.userdata == 1, "expected info.userdata = 1, got %lu\n", info.userdata);
    result = WaitForSingleObject(semaphores[1], 0);
    ok(result == WAIT_TIMEOUT, "WaitForSingleObject returned %lu\n", result);

    /* repeat test above with release count 2 */
    info.userdata = 0;
    pTpSetWait(wait1, semaphores[1], NULL);
    pTpSetWait(wait2, semaphores[1], NULL);
    Sleep(50);
    result = ReleaseSemaphore(semaphores[1], 2, NULL);
    result = WaitForSingleObject(semaphores[0], 100);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    result = WaitForSingleObject(semaphores[0], 100);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    ok(info.userdata == 2, "expected info.userdata = 2, got %lu\n", info.userdata);
    result = WaitForSingleObject(semaphores[1], 0);
    ok(result == WAIT_TIMEOUT, "WaitForSingleObject returned %lu\n", result);

    /* cleanup */
    pTpReleaseWait(wait1);
    pTpReleaseWait(wait2);
    pTpReleasePool(pool);
    CloseHandle(semaphores[0]);
    CloseHandle(semaphores[1]);
}

static struct
{
    HANDLE semaphore;
    DWORD result;
} multi_wait_info;

static void CALLBACK multi_wait_cb(TP_CALLBACK_INSTANCE *instance, void *userdata, TP_WAIT *wait, TP_WAIT_RESULT result)
{
    DWORD index = (DWORD)(DWORD_PTR)userdata;

    if (result == WAIT_OBJECT_0)
        multi_wait_info.result = index;
    else if (result == WAIT_TIMEOUT)
        multi_wait_info.result = 0x10000 | index;
    else
        ok(0, "unexpected result %lu\n", result);
    ReleaseSemaphore(multi_wait_info.semaphore, 1, NULL);
}

static void test_tp_multi_wait(void)
{
    TP_POOL_STACK_INFORMATION stack_info;
    TP_CALLBACK_ENVIRON environment;
    HANDLE semaphores[512];
    TP_WAIT *waits[512];
    LARGE_INTEGER when;
    HANDLE semaphore;
    NTSTATUS status;
    TP_POOL *pool;
    DWORD result;
    int i;

    semaphore = CreateSemaphoreW(NULL, 0, 512, NULL);
    ok(semaphore != NULL, "failed to create semaphore\n");
    multi_wait_info.semaphore = semaphore;

    /* allocate new threadpool */
    pool = NULL;
    status = pTpAllocPool(&pool, NULL);
    ok(!status, "TpAllocPool failed with status %lx\n", status);
    ok(pool != NULL, "expected pool != NULL\n");
    /* many threads -> use the smallest stack possible */
    stack_info.StackReserve = 256 * 1024;
    stack_info.StackCommit = 4 * 1024;
    status = pTpSetPoolStackInformation(pool, &stack_info);
    ok(!status, "TpQueryPoolStackInformation failed: %lx\n", status);

    memset(&environment, 0, sizeof(environment));
    environment.Version = 1;
    environment.Pool = pool;

    /* create semaphores and corresponding wait objects */
    for (i = 0; i < ARRAY_SIZE(semaphores); i++)
    {
        semaphores[i] = CreateSemaphoreW(NULL, 0, 1, NULL);
        ok(semaphores[i] != NULL, "failed to create semaphore %i\n", i);

        waits[i] = NULL;
        status = pTpAllocWait(&waits[i], multi_wait_cb, (void *)(DWORD_PTR)i, &environment);
        ok(!status, "TpAllocWait failed with status %lx\n", status);
        ok(waits[i] != NULL, "expected waits[%d] != NULL\n", i);

        pTpSetWait(waits[i], semaphores[i], NULL);
    }

    /* release all semaphores and wait for callback */
    for (i = 0; i < ARRAY_SIZE(semaphores); i++)
    {
        multi_wait_info.result = 0;
        ReleaseSemaphore(semaphores[i], 1, NULL);

        result = WaitForSingleObject(semaphore, 2000);
        ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
        ok(multi_wait_info.result == i, "expected result %d, got %lu\n", i, multi_wait_info.result);

        pTpSetWait(waits[i], semaphores[i], NULL);
    }

    /* repeat the same test in reverse order */
    for (i = ARRAY_SIZE(semaphores) - 1; i >= 0; i--)
    {
        multi_wait_info.result = 0;
        ReleaseSemaphore(semaphores[i], 1, NULL);

        result = WaitForSingleObject(semaphore, 2000);
        ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
        ok(multi_wait_info.result == i, "expected result %d, got %lu\n", i, multi_wait_info.result);

        pTpSetWait(waits[i], semaphores[i], NULL);
    }

    /* test timeout of wait objects */
    multi_wait_info.result = 0;
    for (i = 0; i < ARRAY_SIZE(semaphores); i++)
    {
        when.QuadPart = (ULONGLONG)50 * -10000;
        pTpSetWait(waits[i], semaphores[i], &when);
    }

    for (i = 0; i < ARRAY_SIZE(semaphores); i++)
    {
        result = WaitForSingleObject(semaphore, 2000);
        ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    }

    ok(multi_wait_info.result >> 16, "expected multi_wait_info.result >> 16 != 0\n");

    /* destroy the wait objects and semaphores while waiting */
    for (i = 0; i < ARRAY_SIZE(semaphores); i++)
    {
        pTpSetWait(waits[i], semaphores[i], NULL);
    }

    Sleep(50);

    for (i = 0; i < ARRAY_SIZE(semaphores); i++)
    {
        pTpReleaseWait(waits[i]);
        NtClose(semaphores[i]);
    }

    pTpReleasePool(pool);
    CloseHandle(semaphore);
}

struct io_cb_ctx
{
    unsigned int count;
    void *ovl;
    NTSTATUS ret;
    ULONG_PTR length;
    TP_IO *io;
};

static void CALLBACK io_cb(TP_CALLBACK_INSTANCE *instance, void *userdata,
        void *cvalue, IO_STATUS_BLOCK *iosb, TP_IO *io)
{
    struct io_cb_ctx *ctx = userdata;
    ++ctx->count;
    ctx->ovl = cvalue;
    ctx->ret = iosb->Status;
    ctx->length = iosb->Information;
    ctx->io = io;
}

static DWORD WINAPI io_wait_thread(void *arg)
{
    TP_IO *io = arg;
    pTpWaitForIoCompletion(io, FALSE);
    return 0;
}

static void test_tp_io(void)
{
    TP_CALLBACK_ENVIRON environment = {.Version = 1};
    OVERLAPPED ovl = {}, ovl2 = {};
    HANDLE client, server, thread;
    struct io_cb_ctx userdata;
    const char out[1] = "";
    char in[1], in2[1];
    NTSTATUS status;
    DWORD ret_size;
    TP_POOL *pool;
    TP_IO *io;
    BOOL ret;

    ovl.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);

    status = pTpAllocPool(&pool, NULL);
    ok(!status, "failed to allocate pool, status %#lx\n", status);

    server = CreateNamedPipeA("\\\\.\\pipe\\wine_tp_test",
            PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED, 0, 1, 1024, 1024, 0, NULL);
    ok(server != INVALID_HANDLE_VALUE, "Failed to create server pipe, error %lu.\n", GetLastError());
    client = CreateFileA("\\\\.\\pipe\\wine_tp_test", GENERIC_READ | GENERIC_WRITE,
            0, NULL, OPEN_EXISTING, 0, 0);
    ok(client != INVALID_HANDLE_VALUE, "Failed to create client pipe, error %lu.\n", GetLastError());

    environment.Pool = pool;
    io = NULL;
    status = pTpAllocIoCompletion(&io, server, io_cb, &userdata, &environment);
    ok(!status, "got %#lx\n", status);
    ok(!!io, "expected non-NULL TP_IO\n");

    pTpWaitForIoCompletion(io, FALSE);

    userdata.count = 0;
    pTpStartAsyncIoOperation(io);

    thread = CreateThread(NULL, 0, io_wait_thread, io, 0, NULL);
    ok(WaitForSingleObject(thread, 100) == WAIT_TIMEOUT, "TpWaitForIoCompletion() should not return\n");

    ret = ReadFile(server, in, sizeof(in), NULL, &ovl);
    ok(!ret, "wrong ret %d\n", ret);
    ok(GetLastError() == ERROR_IO_PENDING, "wrong error %lu\n", GetLastError());

    ret = WriteFile(client, out, sizeof(out), &ret_size, NULL);
    ok(ret, "WriteFile() failed, error %lu\n", GetLastError());

    pTpWaitForIoCompletion(io, FALSE);
    ok(userdata.count == 1, "callback ran %u times\n", userdata.count);
    ok(userdata.ovl == &ovl, "expected %p, got %p\n", &ovl, userdata.ovl);
    ok(userdata.ret == STATUS_SUCCESS, "got status %#lx\n", userdata.ret);
    ok(userdata.length == 1, "got length %Iu\n", userdata.length);
    ok(userdata.io == io, "expected %p, got %p\n", io, userdata.io);

    ok(!WaitForSingleObject(thread, 1000), "wait timed out\n");
    CloseHandle(thread);

    userdata.count = 0;
    pTpStartAsyncIoOperation(io);
    pTpStartAsyncIoOperation(io);

    ret = ReadFile(server, in, sizeof(in), NULL, &ovl);
    ok(!ret, "wrong ret %d\n", ret);
    ok(GetLastError() == ERROR_IO_PENDING, "wrong error %lu\n", GetLastError());
    ret = ReadFile(server, in2, sizeof(in2), NULL, &ovl2);
    ok(!ret, "wrong ret %d\n", ret);
    ok(GetLastError() == ERROR_IO_PENDING, "wrong error %lu\n", GetLastError());

    ret = WriteFile(client, out, sizeof(out), &ret_size, NULL);
    ok(ret, "WriteFile() failed, error %lu\n", GetLastError());
    ret = WriteFile(client, out, sizeof(out), &ret_size, NULL);
    ok(ret, "WriteFile() failed, error %lu\n", GetLastError());

    pTpWaitForIoCompletion(io, FALSE);
    ok(userdata.count == 2, "callback ran %u times\n", userdata.count);
    ok(userdata.ret == STATUS_SUCCESS, "got status %#lx\n", userdata.ret);
    ok(userdata.length == 1, "got length %Iu\n", userdata.length);
    ok(userdata.io == io, "expected %p, got %p\n", io, userdata.io);

    /* The documentation is a bit unclear about passing TRUE to
     * WaitForThreadpoolIoCallbacks()—"pending I/O requests are not canceled"
     * [as with CancelIoEx()], but pending threadpool callbacks are, even those
     * which have not yet reached the completion port [as with
     * TpCancelAsyncIoOperation()]. */
    userdata.count = 0;
    pTpStartAsyncIoOperation(io);

    pTpWaitForIoCompletion(io, TRUE);
    ok(!userdata.count, "callback ran %u times\n", userdata.count);

    pTpStartAsyncIoOperation(io);

    ret = WriteFile(client, out, sizeof(out), &ret_size, NULL);
    ok(ret, "WriteFile() failed, error %lu\n", GetLastError());

    ret = ReadFile(server, in, sizeof(in), NULL, &ovl);
    ok(ret, "wrong ret %d\n", ret);

    pTpWaitForIoCompletion(io, FALSE);
    ok(userdata.count == 1, "callback ran %u times\n", userdata.count);
    ok(userdata.ovl == &ovl, "expected %p, got %p\n", &ovl, userdata.ovl);
    ok(userdata.ret == STATUS_SUCCESS, "got status %#lx\n", userdata.ret);
    ok(userdata.length == 1, "got length %Iu\n", userdata.length);
    ok(userdata.io == io, "expected %p, got %p\n", io, userdata.io);

    userdata.count = 0;
    pTpStartAsyncIoOperation(io);

    ret = ReadFile(server, NULL, 1, NULL, &ovl);
    ok(!ret, "wrong ret %d\n", ret);
    ok(GetLastError() == ERROR_NOACCESS, "wrong error %lu\n", GetLastError());

    pTpCancelAsyncIoOperation(io);
    pTpWaitForIoCompletion(io, FALSE);
    ok(!userdata.count, "callback ran %u times\n", userdata.count);

    userdata.count = 0;
    pTpStartAsyncIoOperation(io);

    ret = ReadFile(server, in, sizeof(in), NULL, &ovl);
    ok(!ret, "wrong ret %d\n", ret);
    ok(GetLastError() == ERROR_IO_PENDING, "wrong error %lu\n", GetLastError());
    ret = CancelIo(server);
    ok(ret, "CancelIo() failed, error %lu\n", GetLastError());

    pTpWaitForIoCompletion(io, FALSE);
    ok(userdata.count == 1, "callback ran %u times\n", userdata.count);
    ok(userdata.ovl == &ovl, "expected %p, got %p\n", &ovl, userdata.ovl);
    ok(userdata.ret == STATUS_CANCELLED, "got status %#lx\n", userdata.ret);
    ok(!userdata.length, "got length %Iu\n", userdata.length);
    ok(userdata.io == io, "expected %p, got %p\n", io, userdata.io);

    userdata.count = 0;
    pTpStartAsyncIoOperation(io);
    pTpCancelAsyncIoOperation(io);
    ret = ReadFile(server, in, sizeof(in), NULL, &ovl);
    ok(!ret, "wrong ret %d\n", ret);
    ret = WriteFile(client, out, sizeof(out), &ret_size, NULL);
    ok(ret, "WriteFile() failed, error %lu\n", GetLastError());
    ok(GetLastError() == ERROR_IO_PENDING, "wrong error %lu\n", GetLastError());

    pTpWaitForIoCompletion(io, FALSE);
    if (0)
    {
        /* Add a sleep to check that callback is not called later. Commented out to
         * save the test time. */
        Sleep(200);
    }
    ok(userdata.count == 0, "callback ran %u times\n", userdata.count);

    pTpReleaseIoCompletion(io);
    CloseHandle(server);

    /* Test TPIO object destruction. */
    server = CreateNamedPipeA("\\\\.\\pipe\\wine_tp_test",
            PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED, 0, 1, 1024, 1024, 0, NULL);
    ok(server != INVALID_HANDLE_VALUE, "Failed to create server pipe, error %lu.\n", GetLastError());
    io = NULL;
    status = pTpAllocIoCompletion(&io, server, io_cb, &userdata, &environment);
    ok(!status, "got %#lx\n", status);

    ret = HeapValidate(GetProcessHeap(), 0, io);
    ok(ret, "Got unexpected ret %#x.\n", ret);
    pTpReleaseIoCompletion(io);
    ret = HeapValidate(GetProcessHeap(), 0, io);
    ok(!ret, "Got unexpected ret %#x.\n", ret);
    CloseHandle(server);
    CloseHandle(client);

    server = CreateNamedPipeA("\\\\.\\pipe\\wine_tp_test",
            PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED, 0, 1, 1024, 1024, 0, NULL);
    ok(server != INVALID_HANDLE_VALUE, "Failed to create server pipe, error %lu.\n", GetLastError());
    client = CreateFileA("\\\\.\\pipe\\wine_tp_test", GENERIC_READ | GENERIC_WRITE,
            0, NULL, OPEN_EXISTING, 0, 0);
    ok(client != INVALID_HANDLE_VALUE, "Failed to create client pipe, error %lu.\n", GetLastError());

    io = NULL;
    status = pTpAllocIoCompletion(&io, server, io_cb, &userdata, &environment);
    ok(!status, "got %#lx\n", status);
    pTpStartAsyncIoOperation(io);
    pTpWaitForIoCompletion(io, TRUE);
    ret = HeapValidate(GetProcessHeap(), 0, io);
    ok(ret, "Got unexpected ret %#x.\n", ret);
    pTpReleaseIoCompletion(io);
    ret = HeapValidate(GetProcessHeap(), 0, io);
    ok(ret, "Got unexpected ret %#x.\n", ret);

    if (0)
    {
        /* Object destruction will wait until one completion arrives (which was started but not cancelled).
         * Commented out to save test time. */
        Sleep(1000);
        ret = HeapValidate(GetProcessHeap(), 0, io);
        ok(ret, "Got unexpected ret %#x.\n", ret);
        ret = ReadFile(server, in, sizeof(in), NULL, &ovl);
        ok(!ret, "wrong ret %d\n", ret);
        ret = WriteFile(client, out, sizeof(out), &ret_size, NULL);
        ok(ret, "WriteFile() failed, error %lu\n", GetLastError());
        Sleep(2000);
        ret = HeapValidate(GetProcessHeap(), 0, io);
        ok(!ret, "Got unexpected ret %#x.\n", ret);
    }

    CloseHandle(server);
    CloseHandle(ovl.hEvent);
    CloseHandle(client);
    pTpReleasePool(pool);
}

static void CALLBACK kernel32_io_cb(TP_CALLBACK_INSTANCE *instance, void *userdata,
        void *ovl, ULONG ret, ULONG_PTR length, TP_IO *io)
{
    struct io_cb_ctx *ctx = userdata;
    ++ctx->count;
    ctx->ovl = ovl;
    ctx->ret = ret;
    ctx->length = length;
    ctx->io = io;
}

static void test_kernel32_tp_io(void)
{
    TP_CALLBACK_ENVIRON environment = {.Version = 1};
    OVERLAPPED ovl = {}, ovl2 = {};
    HANDLE client, server, thread;
    struct io_cb_ctx userdata;
    const char out[1] = "";
    char in[1], in2[1];
    NTSTATUS status;
    DWORD ret_size;
    TP_POOL *pool;
    TP_IO *io;
    BOOL ret;

    ovl.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);

    status = pTpAllocPool(&pool, NULL);
    ok(!status, "failed to allocate pool, status %#lx\n", status);

    server = CreateNamedPipeA("\\\\.\\pipe\\wine_tp_test",
            PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED, 0, 1, 1024, 1024, 0, NULL);
    ok(server != INVALID_HANDLE_VALUE, "Failed to create server pipe, error %lu.\n", GetLastError());
    client = CreateFileA("\\\\.\\pipe\\wine_tp_test", GENERIC_READ | GENERIC_WRITE,
            0, NULL, OPEN_EXISTING, 0, 0);
    ok(client != INVALID_HANDLE_VALUE, "Failed to create client pipe, error %lu.\n", GetLastError());

    environment.Pool = pool;
    io = NULL;
    io = pCreateThreadpoolIo(server, kernel32_io_cb, &userdata, &environment);
    ok(!!io, "expected non-NULL TP_IO\n");

    pWaitForThreadpoolIoCallbacks(io, FALSE);

    userdata.count = 0;
    pStartThreadpoolIo(io);

    thread = CreateThread(NULL, 0, io_wait_thread, io, 0, NULL);
    ok(WaitForSingleObject(thread, 100) == WAIT_TIMEOUT, "TpWaitForIoCompletion() should not return\n");

    ret = ReadFile(server, in, sizeof(in), NULL, &ovl);
    ok(!ret, "wrong ret %d\n", ret);
    ok(GetLastError() == ERROR_IO_PENDING, "wrong error %lu\n", GetLastError());

    ret = WriteFile(client, out, sizeof(out), &ret_size, NULL);
    ok(ret, "WriteFile() failed, error %lu\n", GetLastError());

    pWaitForThreadpoolIoCallbacks(io, FALSE);
    ok(userdata.count == 1, "callback ran %u times\n", userdata.count);
    ok(userdata.ovl == &ovl, "expected %p, got %p\n", &ovl, userdata.ovl);
    ok(userdata.ret == ERROR_SUCCESS, "got status %#lx\n", userdata.ret);
    ok(userdata.length == 1, "got length %Iu\n", userdata.length);
    ok(userdata.io == io, "expected %p, got %p\n", io, userdata.io);

    ok(!WaitForSingleObject(thread, 1000), "wait timed out\n");
    CloseHandle(thread);

    userdata.count = 0;
    pStartThreadpoolIo(io);
    pStartThreadpoolIo(io);

    ret = ReadFile(server, in, sizeof(in), NULL, &ovl);
    ok(!ret, "wrong ret %d\n", ret);
    ok(GetLastError() == ERROR_IO_PENDING, "wrong error %lu\n", GetLastError());
    ret = ReadFile(server, in2, sizeof(in2), NULL, &ovl2);
    ok(!ret, "wrong ret %d\n", ret);
    ok(GetLastError() == ERROR_IO_PENDING, "wrong error %lu\n", GetLastError());

    ret = WriteFile(client, out, sizeof(out), &ret_size, NULL);
    ok(ret, "WriteFile() failed, error %lu\n", GetLastError());
    ret = WriteFile(client, out, sizeof(out), &ret_size, NULL);
    ok(ret, "WriteFile() failed, error %lu\n", GetLastError());

    pWaitForThreadpoolIoCallbacks(io, FALSE);
    ok(userdata.count == 2, "callback ran %u times\n", userdata.count);
    ok(userdata.ret == STATUS_SUCCESS, "got status %#lx\n", userdata.ret);
    ok(userdata.length == 1, "got length %Iu\n", userdata.length);
    ok(userdata.io == io, "expected %p, got %p\n", io, userdata.io);

    userdata.count = 0;
    pStartThreadpoolIo(io);
    pWaitForThreadpoolIoCallbacks(io, TRUE);
    ok(!userdata.count, "callback ran %u times\n", userdata.count);

    pStartThreadpoolIo(io);

    ret = WriteFile(client, out, sizeof(out), &ret_size, NULL);
    ok(ret, "WriteFile() failed, error %lu\n", GetLastError());

    ret = ReadFile(server, in, sizeof(in), NULL, &ovl);
    ok(ret, "wrong ret %d\n", ret);

    pWaitForThreadpoolIoCallbacks(io, FALSE);
    ok(userdata.count == 1, "callback ran %u times\n", userdata.count);
    ok(userdata.ovl == &ovl, "expected %p, got %p\n", &ovl, userdata.ovl);
    ok(userdata.ret == ERROR_SUCCESS, "got status %#lx\n", userdata.ret);
    ok(userdata.length == 1, "got length %Iu\n", userdata.length);
    ok(userdata.io == io, "expected %p, got %p\n", io, userdata.io);

    userdata.count = 0;
    pStartThreadpoolIo(io);

    ret = ReadFile(server, NULL, 1, NULL, &ovl);
    ok(!ret, "wrong ret %d\n", ret);
    ok(GetLastError() == ERROR_NOACCESS, "wrong error %lu\n", GetLastError());

    pCancelThreadpoolIo(io);
    pWaitForThreadpoolIoCallbacks(io, FALSE);
    ok(!userdata.count, "callback ran %u times\n", userdata.count);

    userdata.count = 0;
    pStartThreadpoolIo(io);

    ret = ReadFile(server, in, sizeof(in), NULL, &ovl);
    ok(!ret, "wrong ret %d\n", ret);
    ok(GetLastError() == ERROR_IO_PENDING, "wrong error %lu\n", GetLastError());
    ret = CancelIo(server);
    ok(ret, "CancelIo() failed, error %lu\n", GetLastError());

    pWaitForThreadpoolIoCallbacks(io, FALSE);
    ok(userdata.count == 1, "callback ran %u times\n", userdata.count);
    ok(userdata.ovl == &ovl, "expected %p, got %p\n", &ovl, userdata.ovl);
    ok(userdata.ret == ERROR_OPERATION_ABORTED, "got status %#lx\n", userdata.ret);
    ok(!userdata.length, "got length %Iu\n", userdata.length);
    ok(userdata.io == io, "expected %p, got %p\n", io, userdata.io);

    CloseHandle(ovl.hEvent);
    CloseHandle(client);
    CloseHandle(server);
    pCloseThreadpoolIo(io);
    pTpReleasePool(pool);
}

static void test_tp_wait_early_closure(void)
{
    TP_CALLBACK_ENVIRON environment;
    TP_WAIT *wait1, *wait2;
    struct wait_info info;
    HANDLE semaphores[2];
    LARGE_INTEGER when;
    HANDLE semaphore;
    NTSTATUS status;
    TP_POOL *pool;
    HANDLE timer;
    DWORD result;

    semaphores[0] = CreateSemaphoreW(NULL, 0, 2, NULL);
    ok(semaphores[0] != NULL, "failed to create semaphore\n");
    semaphores[1] = CreateSemaphoreW(NULL, 0, 1, NULL);
    ok(semaphores[1] != NULL, "failed to create semaphore\n");
    semaphore = CreateSemaphoreW(NULL, 0, 1, NULL);
    ok(semaphore != NULL, "failed to create semaphore\n");
    timer = CreateWaitableTimerW(NULL, TRUE, NULL);
    ok(timer != NULL, "failed to create waitable timer\n");
    info.semaphore = semaphore;

    /* allocate new threadpool */
    pool = NULL;
    status = pTpAllocPool(&pool, NULL);
    ok(!status, "TpAllocPool failed with status %lx\n", status);
    ok(pool != NULL, "expected pool != NULL\n");

    /* allocate new wait items */
    memset(&environment, 0, sizeof(environment));
    environment.Version = 1;
    environment.Pool = pool;

    wait1 = NULL;
    status = pTpAllocWait(&wait1, wait_cb, &info, &environment);
    ok(!status, "TpAllocWait failed with status %lx\n", status);
    ok(wait1 != NULL, "expected wait1 != NULL\n");

    wait2 = NULL;
    status = pTpAllocWait(&wait2, wait_cb, &info, &environment);
    ok(!status, "TpAllocWait failed with status %lx\n", status);
    ok(wait2 != NULL, "expected wait2 != NULL\n");

    /* waitable timer closed immediately, and a semaphore */
    when.QuadPart = (ULONGLONG)100 * -10000;
    status = NtSetTimer(timer, &when, NULL, NULL, FALSE, 0, NULL);
    ok(!status, "NtSetTimer returned status %lx\n", status);
    info.userdata = 0;
    pTpSetWait(wait1, timer, NULL);
    CloseHandle(timer);
    pTpSetWait(wait2, semaphores[0], NULL);
    result = WaitForSingleObject(semaphore, 200);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %#lx\n", result);
    ok(info.userdata == 1, "expected info.userdata = 1, got %lu\n", info.userdata);
    ReleaseSemaphore(semaphores[0], 1, NULL);
    result = WaitForSingleObject(semaphore, 200);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %#lx\n", result);
    ok(info.userdata == 2, "expected info.userdata = 2, got %lu\n", info.userdata);
    result = WaitForSingleObject(semaphores[0], 0);
    ok(result == WAIT_TIMEOUT, "WaitForSingleObject returned %#lx\n", result);

    /* two semaphores, the first closed immediately */
    info.userdata = 0;
    when.QuadPart = (ULONGLONG)200 * -10000;
    pTpSetWait(wait1, semaphores[0], &when);
    CloseHandle(semaphores[0]);
    pTpSetWait(wait2, semaphores[1], NULL);
    ReleaseSemaphore(semaphores[1], 1, NULL);
    result = WaitForSingleObject(semaphore, 100);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %#lx\n", result);
    ok(info.userdata == 1, "expected info.userdata = 1, got %lu\n", info.userdata);
    result = WaitForSingleObject(semaphores[1], 0);
    ok(result == WAIT_TIMEOUT, "WaitForSingleObject returned %#lx\n", result);
    result = WaitForSingleObject(semaphore, 300);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %#lx\n", result);
    ok(info.userdata == 0x10001, "expected info.userdata = 0x10001, got %lu\n", info.userdata);

    /* cleanup */
    pTpReleaseWait(wait1);
    pTpReleaseWait(wait2);
    pTpReleasePool(pool);
    CloseHandle(semaphores[1]);
    CloseHandle(semaphore);
}

static LONG stop_busy;

static void CALLBACK busy_wait_cb(TP_CALLBACK_INSTANCE *instance, void *userdata, TP_WAIT *wait, TP_WAIT_RESULT result)
{
    if (!ReadAcquire(&stop_busy)) pTpSetWait(wait, userdata, NULL);
}

static void CALLBACK busy_timer_cb(TP_CALLBACK_INSTANCE *instance, void *userdata, TP_TIMER *timer)
{
    LARGE_INTEGER due;

    due.QuadPart = -1;
    if (!ReadAcquire(&stop_busy)) pTpSetTimer(timer, &due, 0, 0);
}

static void CALLBACK empty_cb(TP_CALLBACK_INSTANCE *instance, void *userdata)
{
}

/* Closes groups whose callbacks are just finishing, while the thread of the waits or of the timers
 * submits callbacks to the same pool. */
static void test_close_busy_groups(BOOL timers)
{
    TP_CALLBACK_ENVIRON environment;
    HANDLE unsignaled, signaled;
    TP_CLEANUP_GROUP *group;
    TP_TIMER *busy_timers[4], *timer;
    TP_WAIT *busy_waits[4], *wait;
    LARGE_INTEGER due;
    NTSTATUS status;
    unsigned int i, j;
    DWORD start;

    unsignaled = CreateEventW(NULL, TRUE, FALSE, NULL);
    ok(unsignaled != NULL, "failed to create event\n");
    signaled = CreateEventW(NULL, TRUE, TRUE, NULL);
    ok(signaled != NULL, "failed to create event\n");

    for (i = 0; i < ARRAY_SIZE(busy_waits); i++)
    {
        if (timers)
        {
            status = pTpAllocTimer(&busy_timers[i], busy_timer_cb, NULL, NULL);
            ok(!status, "TpAllocTimer failed with status %lx\n", status);
            due.QuadPart = -1;
            pTpSetTimer(busy_timers[i], &due, 0, 0);
        }
        else
        {
            status = pTpAllocWait(&busy_waits[i], busy_wait_cb, signaled, NULL);
            ok(!status, "TpAllocWait failed with status %lx\n", status);
            pTpSetWait(busy_waits[i], signaled, NULL);
        }
    }

    start = GetTickCount();
    for (i = 0; i < 5000 && GetTickCount() - start < 2000; i++)
    {
        status = pTpAllocCleanupGroup(&group);
        ok(!status, "TpAllocCleanupGroup failed with status %lx\n", status);
        memset(&environment, 0, sizeof(environment));
        environment.Version = 1;
        environment.CleanupGroup = group;

        for (j = 0; j < 20; j++)
        {
            if (timers)
            {
                status = pTpAllocTimer(&timer, unexpected_timer_cb, NULL, &environment);
                ok(!status, "TpAllocTimer failed with status %lx\n", status);
                due.QuadPart = (ULONGLONG)100000 * -10000;
                pTpSetTimer(timer, &due, 0, 0);
            }
            else
            {
                status = pTpAllocWait(&wait, unexpected_wait_cb, NULL, &environment);
                ok(!status, "TpAllocWait failed with status %lx\n", status);
                pTpSetWait(wait, unsignaled, NULL);
            }
        }
        for (j = 0; j < 8; j++)
        {
            status = pTpSimpleTryPost(empty_cb, NULL, &environment);
            ok(!status, "TpSimpleTryPost failed with status %lx\n", status);
        }

        pTpReleaseCleanupGroupMembers(group, FALSE, NULL);
        pTpReleaseCleanupGroup(group);
    }

    /* After the first wait no callback is left that did not see the flag. */
    WriteRelease(&stop_busy, TRUE);
    for (i = 0; i < ARRAY_SIZE(busy_waits); i++)
    {
        if (timers)
        {
            pTpWaitForTimer(busy_timers[i], FALSE);
            pTpSetTimer(busy_timers[i], NULL, 0, 0);
            pTpWaitForTimer(busy_timers[i], FALSE);
            pTpReleaseTimer(busy_timers[i]);
        }
        else
        {
            pTpWaitForWait(busy_waits[i], FALSE);
            pTpSetWait(busy_waits[i], NULL, NULL);
            pTpWaitForWait(busy_waits[i], FALSE);
            pTpReleaseWait(busy_waits[i]);
        }
    }
    CloseHandle(signaled);
    CloseHandle(unsignaled);
}

struct callback_info
{
    HMODULE library;
    HANDLE semaphore, unblock;
    TP_POOL *pool;
    BOOL notified;
};

static void init_callback_info(struct callback_info *info, TP_CALLBACK_ENVIRON *environment)
{
    memset(info, 0, sizeof(*info));
    info->semaphore = CreateSemaphoreW(NULL, 0, 4, NULL);
    ok(info->semaphore != NULL, "failed to create semaphore\n");
    /* one count for each callback that waits */
    info->unblock = CreateSemaphoreW(NULL, 0, 2, NULL);
    ok(info->unblock != NULL, "failed to create semaphore\n");

    memset(environment, 0, sizeof(*environment));
    environment->Version = 1;
}

/* The library is loaded once, and used by the callbacks of the environment. */
static void load_callback_library(struct callback_info *info, TP_CALLBACK_ENVIRON *environment)
{
    ok(!GetModuleHandleA("version.dll"), "version.dll is already loaded\n");
    info->library = LoadLibraryA("version.dll");
    ok(info->library != NULL, "failed to load version.dll, error %lu\n", GetLastError());
    environment->RaceDll = info->library;
}

static void wait_library_unloaded(void)
{
    unsigned int i;

    for (i = 0; i < 100 && GetModuleHandleA("version.dll"); i++) Sleep(20);
    ok(!GetModuleHandleA("version.dll"), "version.dll is still loaded\n");
}

static void close_callback_info(struct callback_info *info)
{
    CloseHandle(info->semaphore);
    CloseHandle(info->unblock);
}

static void CALLBACK blocked_cb(TP_CALLBACK_INSTANCE *instance, void *userdata)
{
    struct callback_info *info = userdata;
    DWORD result;

    ReleaseSemaphore(info->semaphore, 1, NULL);
    result = WaitForSingleObject(info->unblock, 5000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
}

static void CALLBACK signaled_wait_cb(TP_CALLBACK_INSTANCE *instance, void *userdata, TP_WAIT *wait,
                                      TP_WAIT_RESULT result)
{
    ok(result == WAIT_OBJECT_0, "expected WAIT_OBJECT_0, got %lu\n", result);
    ReleaseSemaphore(userdata, 1, NULL);
}

static void CALLBACK blocked_work_cb(TP_CALLBACK_INSTANCE *instance, void *userdata, TP_WORK *work)
{
    blocked_cb(instance, userdata);
}

struct waiter
{
    TP_WORK *work;
    TP_IO *io;
    HANDLE thread, started, begin, finished;
};

static DWORD CALLBACK waiter_thread(void *param)
{
    struct waiter *waiter = param;

    SetEvent(waiter->started);
    WaitForSingleObject(waiter->begin, INFINITE);
    if (waiter->work) pTpWaitForWork(waiter->work, FALSE);
    else pTpWaitForIoCompletion(waiter->io, FALSE);
    SetEvent(waiter->finished);
    return 0;
}

/* Starts a thread that waits for the callbacks of an object after begin_waiter(). */
static void create_waiter(struct waiter *waiter, TP_WORK *work, TP_IO *io)
{
    DWORD result;

    waiter->work = work;
    waiter->io = io;
    waiter->started = CreateEventW(NULL, TRUE, FALSE, NULL);
    waiter->begin = CreateEventW(NULL, TRUE, FALSE, NULL);
    waiter->finished = CreateEventW(NULL, TRUE, FALSE, NULL);
    waiter->thread = CreateThread(NULL, 0, waiter_thread, waiter, 0, NULL);
    ok(waiter->thread != NULL, "failed to create thread, error %lu\n", GetLastError());
    result = WaitForSingleObject(waiter->started, 5000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
}

static void begin_waiter(struct waiter *waiter)
{
    DWORD result;

    SetEvent(waiter->begin);
    result = WaitForSingleObject(waiter->finished, 200);
    ok(result == WAIT_TIMEOUT, "WaitForSingleObject returned %lu\n", result);
}

static BOOL waiter_finished(struct waiter *waiter)
{
    DWORD result = WaitForSingleObject(waiter->finished, 2000);

    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    return result == WAIT_OBJECT_0;
}

static void close_waiter(struct waiter *waiter)
{
    WaitForSingleObject(waiter->thread, 5000);
    CloseHandle(waiter->thread);
    CloseHandle(waiter->started);
    CloseHandle(waiter->begin);
    CloseHandle(waiter->finished);
}

/* A thread waits for a callback that another one cancels. */
static void test_cancel_waited_work(void)
{
    TP_CALLBACK_ENVIRON environment;
    struct callback_info info;
    struct waiter waiter;
    TP_WORK *busy, *work;
    NTSTATUS status;
    TP_POOL *pool;
    DWORD result;

    init_callback_info(&info, &environment);
    status = pTpAllocPool(&pool, NULL);
    ok(!status, "TpAllocPool failed with status %lx\n", status);
    pTpSetPoolMaxThreads(pool, 1);
    environment.Pool = pool;
    status = pTpAllocWork(&busy, blocked_work_cb, &info, &environment);
    ok(!status, "TpAllocWork failed with status %lx\n", status);
    status = pTpAllocWork(&work, unexpected_work_cb, NULL, &environment);
    ok(!status, "TpAllocWork failed with status %lx\n", status);
    create_waiter(&waiter, work, NULL);

    pTpPostWork(busy);
    result = WaitForSingleObject(info.semaphore, 5000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    pTpPostWork(work);
    begin_waiter(&waiter);
    pTpWaitForWork(work, TRUE);
    /* the thread that hangs uses the object */
    if (!waiter_finished(&waiter)) return;

    ReleaseSemaphore(info.unblock, 1, NULL);
    pTpWaitForWork(busy, FALSE);
    pTpReleaseWork(busy);
    pTpReleaseWork(work);
    pTpReleasePool(pool);
    close_waiter(&waiter);
    close_callback_info(&info);
}

static void test_cancel_waited_io(void)
{
    struct io_cb_ctx userdata = {};
    struct waiter waiter;
    HANDLE server, client;
    OVERLAPPED ovl = {};
    char in[1], name[50];
    NTSTATUS status;
    DWORD size;
    TP_IO *io;
    BOOL ret;

    sprintf(name, "\\\\.\\pipe\\wine_tp_waited_test_%lu", GetCurrentProcessId());
    server = CreateNamedPipeA(name, PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED, 0, 1, 1024, 1024, 0, NULL);
    ok(server != INVALID_HANDLE_VALUE, "failed to create server pipe, error %lu\n", GetLastError());
    client = CreateFileA(name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, 0);
    ok(client != INVALID_HANDLE_VALUE, "failed to create client pipe, error %lu\n", GetLastError());
    status = pTpAllocIoCompletion(&io, server, io_cb, &userdata, NULL);
    ok(!status, "TpAllocIoCompletion failed with status %lx\n", status);
    create_waiter(&waiter, NULL, io);

    pTpStartAsyncIoOperation(io);
    ret = ReadFile(server, in, sizeof(in), NULL, &ovl);
    ok(!ret && GetLastError() == ERROR_IO_PENDING, "got ret %d, error %lu\n", ret, GetLastError());
    begin_waiter(&waiter);
    pTpWaitForIoCompletion(io, TRUE);
    if (!waiter_finished(&waiter)) return;

    ret = WriteFile(client, "", 1, &size, NULL);
    ok(ret, "WriteFile failed, error %lu\n", GetLastError());
    pTpReleaseIoCompletion(io);
    Sleep(100);
    ok(!userdata.count, "callback ran %u times\n", userdata.count);
    close_waiter(&waiter);
    CloseHandle(server);
    CloseHandle(client);
}

/* The callback library of an object is only kept loaded while a callback runs. */
static void test_unload_library(void)
{
    TP_CALLBACK_ENVIRON environment;
    struct callback_info info;
    NTSTATUS status;
    TP_WORK *work;
    DWORD result;

    init_callback_info(&info, &environment);
    load_callback_library(&info, &environment);
    status = pTpAllocWork(&work, blocked_work_cb, &info, &environment);
    ok(!status, "TpAllocWork failed with status %lx\n", status);
    pTpPostWork(work);
    result = WaitForSingleObject(info.semaphore, 5000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    FreeLibrary(info.library);
    ok(GetModuleHandleA("version.dll") == info.library, "version.dll is not loaded\n");
    ReleaseSemaphore(info.unblock, 1, NULL);
    pTpWaitForWork(work, FALSE);
    wait_library_unloaded();

    /* a callback does not run without its library */
    pTpPostWork(work);
    pTpWaitForWork(work, FALSE);
    pTpReleaseWork(work);
    status = pTpSimpleTryPost(blocked_cb, &info, &environment);
    ok(!status, "TpSimpleTryPost failed with status %lx\n", status);
    result = WaitForSingleObject(info.semaphore, 200);
    ok(result == WAIT_TIMEOUT, "WaitForSingleObject returned %lu\n", result);

    /* an object does not keep it */
    load_callback_library(&info, &environment);
    status = pTpAllocWork(&work, blocked_work_cb, &info, &environment);
    ok(!status, "TpAllocWork failed with status %lx\n", status);
    FreeLibrary(info.library);
    ok(!GetModuleHandleA("version.dll"), "version.dll is still loaded\n");
    pTpReleaseWork(work);
    close_callback_info(&info);
}

/* The library is freed before the callbacks of a wait, a timer and an I/O object are due. */
static void test_unload_library_due(void)
{
    TP_CALLBACK_ENVIRON environment;
    struct io_cb_ctx userdata = {};
    struct callback_info info;
    HANDLE server, client, event;
    OVERLAPPED ovl = {};
    LARGE_INTEGER when;
    char in[1], name[50];
    NTSTATUS status;
    TP_TIMER *timer;
    TP_WAIT *wait;
    DWORD size;
    TP_IO *io;
    BOOL ret;

    init_callback_info(&info, &environment);
    load_callback_library(&info, &environment);
    event = CreateEventW(NULL, FALSE, FALSE, NULL);
    ok(event != NULL, "failed to create event\n");
    sprintf(name, "\\\\.\\pipe\\wine_tp_library_test_%lu", GetCurrentProcessId());
    server = CreateNamedPipeA(name, PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED, 0, 1, 1024, 1024, 0, NULL);
    ok(server != INVALID_HANDLE_VALUE, "failed to create server pipe, error %lu\n", GetLastError());
    client = CreateFileA(name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, 0);
    ok(client != INVALID_HANDLE_VALUE, "failed to create client pipe, error %lu\n", GetLastError());

    status = pTpAllocWait(&wait, unexpected_wait_cb, NULL, &environment);
    ok(!status, "TpAllocWait failed with status %lx\n", status);
    pTpSetWait(wait, event, NULL);
    status = pTpAllocTimer(&timer, unexpected_timer_cb, NULL, &environment);
    ok(!status, "TpAllocTimer failed with status %lx\n", status);
    status = pTpAllocIoCompletion(&io, server, io_cb, &userdata, &environment);
    ok(!status, "TpAllocIoCompletion failed with status %lx\n", status);
    pTpStartAsyncIoOperation(io);
    ret = ReadFile(server, in, sizeof(in), NULL, &ovl);
    ok(!ret && GetLastError() == ERROR_IO_PENDING, "got ret %d, error %lu\n", ret, GetLastError());
    when.QuadPart = -500 * 10000;
    pTpSetTimer(timer, &when, 0, 0);

    FreeLibrary(info.library);
    ok(!GetModuleHandleA("version.dll"), "version.dll is still loaded\n");
    SetEvent(event);
    ret = WriteFile(client, "", 1, &size, NULL);
    ok(ret, "WriteFile failed, error %lu\n", GetLastError());
    Sleep(1000);
    pTpWaitForWait(wait, FALSE);
    pTpWaitForTimer(timer, FALSE);
    pTpWaitForIoCompletion(io, FALSE);
    ok(!userdata.count, "callback ran %u times\n", userdata.count);
    pTpReleaseWait(wait);
    pTpReleaseTimer(timer);
    pTpReleaseIoCompletion(io);

    close_callback_info(&info);
    CloseHandle(event);
    CloseHandle(server);
    CloseHandle(client);
}

static void CALLBACK post_unloaded_callback(ULONG reason, LDR_DLL_NOTIFICATION_DATA *data, void *context)
{
    struct callback_info *info = context;
    TP_CALLBACK_ENVIRON environment;
    NTSTATUS status;
    DWORD result;

    if (reason != LDR_DLL_NOTIFICATION_REASON_UNLOADED || data->Unloaded.DllBase != info->library) return;

    memset(&environment, 0, sizeof(environment));
    environment.Version = 1;
    environment.Pool = info->pool;
    environment.RaceDll = info->library;
    status = pTpSimpleTryPost(unexpected_simple_cb, NULL, &environment);
    ok(!status, "TpSimpleTryPost failed with status %lx\n", status);

    /* the only thread of the pool gets to this one after the first */
    environment.RaceDll = NULL;
    status = pTpSimpleTryPost(simple_cb, info->semaphore, &environment);
    ok(!status, "TpSimpleTryPost failed with status %lx\n", status);
    result = WaitForSingleObject(info->semaphore, 2000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    info->notified = TRUE;
}

/* A callback is due while its library is being unloaded, which has no reference left but is still there. */
static void test_unload_library_ending(void)
{
    TP_CALLBACK_ENVIRON environment;
    struct callback_info info;
    NTSTATUS status;
    void *cookie;
    DWORD result;

    init_callback_info(&info, &environment);
    status = pTpAllocPool(&info.pool, NULL);
    ok(!status, "TpAllocPool failed with status %lx\n", status);
    pTpSetPoolMaxThreads(info.pool, 1);
    /* A new thread needs the loader lock, make sure that the pool has its thread. */
    environment.Pool = info.pool;
    status = pTpSimpleTryPost(simple_cb, info.semaphore, &environment);
    ok(!status, "TpSimpleTryPost failed with status %lx\n", status);
    result = WaitForSingleObject(info.semaphore, 5000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);

    load_callback_library(&info, &environment);
    status = LdrRegisterDllNotification(0, post_unloaded_callback, &info, &cookie);
    ok(!status, "LdrRegisterDllNotification failed with status %lx\n", status);
    FreeLibrary(info.library);
    ok(info.notified, "the notification was not called\n");
    ok(!GetModuleHandleA("version.dll"), "version.dll is still loaded\n");
    LdrUnregisterDllNotification(cookie);

    pTpReleasePool(info.pool);
    close_callback_info(&info);
}

static void CALLBACK read_library_cb(TP_CALLBACK_INSTANCE *instance, void *userdata)
{
    const volatile WORD *header = userdata;
    unsigned int i;

    for (i = 0; i < 100; i++)
        if (*header != IMAGE_DOS_SIGNATURE) break;
    ok(i == 100, "the library changed\n");
}

static LONG stop_loading;

static DWORD CALLBACK load_other_thread(void *param)
{
    unsigned int i;

    while (!ReadAcquire(&stop_loading))
    {
        for (i = 0; i < 4; i++) FreeLibrary(LoadLibraryA("lz32.dll"));
        Sleep(1);  /* the loader lock is not fair, let the other thread have it */
    }
    return 0;
}

/* The library is freed while callbacks begin and end, and another thread changes the list of modules. */
static void test_unload_library_race(void)
{
    TP_CALLBACK_ENVIRON environment;
    TP_CLEANUP_GROUP *group;
    unsigned int i, j;
    NTSTATUS status;
    HMODULE library;
    HANDLE thread;

    status = pTpAllocCleanupGroup(&group);
    ok(!status, "TpAllocCleanupGroup failed with status %lx\n", status);
    memset(&environment, 0, sizeof(environment));
    environment.Version = 1;
    environment.CleanupGroup = group;
    thread = CreateThread(NULL, 0, load_other_thread, NULL, 0, NULL);
    ok(thread != NULL, "failed to create thread, error %lu\n", GetLastError());

    for (i = 0; i < 200; i++)
    {
        library = LoadLibraryA("version.dll");
        ok(library != NULL, "failed to load version.dll, error %lu\n", GetLastError());
        environment.RaceDll = library;
        for (j = 0; j < 8; j++)
        {
            status = pTpSimpleTryPost(read_library_cb, library, &environment);
            ok(!status, "TpSimpleTryPost failed with status %lx\n", status);
        }
        if (i % 2) SwitchToThread();
        FreeLibrary(library);
    }

    WriteRelease(&stop_loading, TRUE);
    WaitForSingleObject(thread, 5000);
    CloseHandle(thread);
    pTpReleaseCleanupGroupMembers(group, FALSE, NULL);
    pTpReleaseCleanupGroup(group);
    wait_library_unloaded();
}

struct reload_info
{
    TP_CALLBACK_ENVIRON environment;
    HANDLE started, unblock;
    LONG count, stop;
};

static void CALLBACK reload_library_cb(TP_CALLBACK_INSTANCE *instance, void *userdata)
{
    struct reload_info *info = userdata;
    DWORD result;

    /* the first one runs until the library has been freed again */
    if (InterlockedIncrement(&info->count) != 1) return;
    SetEvent(info->started);
    result = WaitForSingleObject(info->unblock, 10000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
}

static DWORD CALLBACK post_reload_callbacks(void *param)
{
    struct reload_info *info = param;
    NTSTATUS status;
    unsigned int i;

    while (!ReadAcquire(&info->stop) && !ReadAcquire(&info->count))
    {
        status = pTpSimpleTryPost(reload_library_cb, info, &info->environment);
        ok(!status, "TpSimpleTryPost failed with status %lx\n", status);
        for (i = 0; i < 500; i++) YieldProcessor();
    }
    return 0;
}

/* A library is loaded again at the same address while callbacks that name it are due. One that begins
 * while the loader still works on the library keeps it like any other. */
static void test_reload_library(void)
{
    TP_CLEANUP_GROUP *group;
    struct reload_info info;
    HMODULE library, stale;
    unsigned int i;
    NTSTATUS status;
    HANDLE thread;
    DWORD result;

    status = pTpAllocCleanupGroup(&group);
    ok(!status, "TpAllocCleanupGroup failed with status %lx\n", status);
    memset(&info, 0, sizeof(info));
    info.environment.Version = 1;
    info.environment.CleanupGroup = group;
    info.started = CreateEventW(NULL, FALSE, FALSE, NULL);
    info.unblock = CreateEventW(NULL, FALSE, FALSE, NULL);

    for (i = 0; i < 20; i++)
    {
        winetest_push_context("round %u", i);
        stale = LoadLibraryA("version.dll");
        ok(stale != NULL, "failed to load version.dll, error %lu\n", GetLastError());
        FreeLibrary(stale);
        ok(!GetModuleHandleA("version.dll"), "version.dll is still loaded\n");

        info.environment.RaceDll = stale;
        info.count = info.stop = 0;
        thread = CreateThread(NULL, 0, post_reload_callbacks, &info, 0, NULL);
        ok(thread != NULL, "failed to create thread, error %lu\n", GetLastError());
        Sleep(20);
        ok(!ReadAcquire(&info.count), "a callback ran without its library\n");

        library = LoadLibraryA("version.dll");
        ok(library != NULL, "failed to load version.dll, error %lu\n", GetLastError());
        if (library == stale)
        {
            result = WaitForSingleObject(info.started, 5000);
            ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
        }
        WriteRelease(&info.stop, TRUE);
        WaitForSingleObject(thread, 5000);
        CloseHandle(thread);

        FreeLibrary(library);
        if (library == stale)
        {
            ok(GetModuleHandleA("version.dll") == library, "version.dll is not loaded\n");
            SetEvent(info.unblock);
        }
        else skip("version.dll was loaded at another address\n");
        pTpReleaseCleanupGroupMembers(group, FALSE, NULL);
        wait_library_unloaded();
        winetest_pop_context();
    }

    pTpReleaseCleanupGroup(group);
    CloseHandle(info.started);
    CloseHandle(info.unblock);
}

/* The following tests hold the loader lock, as in a DllMain, while a thread of the pool needs it to unload
 * the callback library of an object, or releases such an object. Other objects can be used meanwhile. */
static void test_unload_worker(void)
{
    TP_CALLBACK_ENVIRON environment;
    struct callback_info info;
    ULONG_PTR cookie;
    NTSTATUS status;
    DWORD result;

    init_callback_info(&info, &environment);
    load_callback_library(&info, &environment);
    status = pTpSimpleTryPost(blocked_cb, &info, &environment);
    ok(!status, "TpSimpleTryPost failed with status %lx\n", status);
    result = WaitForSingleObject(info.semaphore, 5000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    FreeLibrary(info.library);

    LdrLockLoaderLock(0, NULL, &cookie);
    ReleaseSemaphore(info.unblock, 1, NULL);
    Sleep(200);
    status = pTpSimpleTryPost(simple_cb, info.semaphore, NULL);
    ok(!status, "TpSimpleTryPost failed with status %lx\n", status);
    ok(GetModuleHandleA("version.dll") == info.library, "version.dll is not loaded\n");
    LdrUnlockLoaderLock(0, cookie);

    result = WaitForSingleObject(info.semaphore, 5000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    wait_library_unloaded();
    close_callback_info(&info);
}

static void test_unload_wait(void)
{
    TP_CALLBACK_ENVIRON environment;
    struct callback_info info;
    HANDLE signaled;
    ULONG_PTR cookie;
    NTSTATUS status;
    TP_WAIT *wait;
    DWORD result;

    init_callback_info(&info, &environment);
    load_callback_library(&info, &environment);
    signaled = CreateEventW(NULL, TRUE, TRUE, NULL);
    ok(signaled != NULL, "failed to create event\n");
    status = pTpAllocWait(&wait, unexpected_wait_cb, NULL, &environment);
    ok(!status, "TpAllocWait failed with status %lx\n", status);
    pTpSetWait(wait, info.unblock, NULL);
    FreeLibrary(info.library);
    /* The wait thread has a reference while it waits for the object. */
    Sleep(200);

    LdrLockLoaderLock(0, NULL, &cookie);
    pTpReleaseWait(wait);
    Sleep(200);
    status = pTpAllocWait(&wait, signaled_wait_cb, info.semaphore, NULL);
    ok(!status, "TpAllocWait failed with status %lx\n", status);
    pTpSetWait(wait, signaled, NULL);
    LdrUnlockLoaderLock(0, cookie);

    result = WaitForSingleObject(info.semaphore, 5000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    pTpWaitForWait(wait, FALSE);
    pTpReleaseWait(wait);
    wait_library_unloaded();
    close_callback_info(&info);
    CloseHandle(signaled);
}

static void test_unload_io(void)
{
    TP_CALLBACK_ENVIRON environment;
    HANDLE server[2], client[2];
    struct io_cb_ctx userdata;
    struct callback_info info;
    OVERLAPPED ovl = {};
    ULONG_PTR cookie;
    unsigned int i;
    NTSTATUS status;
    DWORD size;
    char in[1], name[50];
    TP_IO *io;
    BOOL ret;

    init_callback_info(&info, &environment);
    load_callback_library(&info, &environment);
    sprintf(name, "\\\\.\\pipe\\wine_tp_unload_test_%lu", GetCurrentProcessId());
    for (i = 0; i < ARRAY_SIZE(server); i++)
    {
        server[i] = CreateNamedPipeA(name, PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED, 0,
                                     ARRAY_SIZE(server), 1024, 1024, 0, NULL);
        ok(server[i] != INVALID_HANDLE_VALUE, "failed to create server pipe, error %lu\n", GetLastError());
        client[i] = CreateFileA(name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, 0);
        ok(client[i] != INVALID_HANDLE_VALUE, "failed to create client pipe, error %lu\n", GetLastError());
    }

    status = pTpAllocIoCompletion(&io, server[0], io_cb, &userdata, &environment);
    ok(!status, "TpAllocIoCompletion failed with status %lx\n", status);
    /* A new thread needs the loader lock, make sure that the I/O thread has started. */
    memset(&userdata, 0, sizeof(userdata));
    pTpStartAsyncIoOperation(io);
    ret = ReadFile(server[0], in, sizeof(in), NULL, &ovl);
    ok(!ret && GetLastError() == ERROR_IO_PENDING, "got ret %d, error %lu\n", ret, GetLastError());
    ret = WriteFile(client[0], "", 1, &size, NULL);
    ok(ret, "WriteFile failed, error %lu\n", GetLastError());
    pTpWaitForIoCompletion(io, FALSE);
    ok(userdata.count == 1, "callback ran %u times\n", userdata.count);
    FreeLibrary(info.library);

    /* With the callback cancelled, the object lives until the operation completes. */
    userdata.count = 0;
    pTpStartAsyncIoOperation(io);
    ret = ReadFile(server[0], in, sizeof(in), NULL, &ovl);
    ok(!ret && GetLastError() == ERROR_IO_PENDING, "got ret %d, error %lu\n", ret, GetLastError());
    pTpWaitForIoCompletion(io, TRUE);
    pTpReleaseIoCompletion(io);

    LdrLockLoaderLock(0, NULL, &cookie);
    ret = WriteFile(client[0], "", 1, &size, NULL);
    ok(ret, "WriteFile failed, error %lu\n", GetLastError());
    Sleep(200);
    status = pTpAllocIoCompletion(&io, server[1], io_cb, &userdata, NULL);
    ok(!status, "TpAllocIoCompletion failed with status %lx\n", status);
    LdrUnlockLoaderLock(0, cookie);

    ok(!userdata.count, "callback ran %u times\n", userdata.count);
    pTpStartAsyncIoOperation(io);
    ret = ReadFile(server[1], in, sizeof(in), NULL, &ovl);
    ok(!ret && GetLastError() == ERROR_IO_PENDING, "got ret %d, error %lu\n", ret, GetLastError());
    ret = WriteFile(client[1], "", 1, &size, NULL);
    ok(ret, "WriteFile failed, error %lu\n", GetLastError());
    pTpWaitForIoCompletion(io, FALSE);
    ok(userdata.count == 1, "callback ran %u times\n", userdata.count);
    pTpReleaseIoCompletion(io);

    wait_library_unloaded();
    close_callback_info(&info);
    for (i = 0; i < ARRAY_SIZE(server); i++)
    {
        CloseHandle(server[i]);
        CloseHandle(client[i]);
    }
}

/* A DllMain can wait for a running callback. */
static void test_library_running_callback(void)
{
    TP_CALLBACK_ENVIRON environment;
    struct callback_info info;
    ULONG_PTR cookie;
    NTSTATUS status;
    TP_WORK *work;
    DWORD result;

    init_callback_info(&info, &environment);
    load_callback_library(&info, &environment);
    status = pTpAllocWork(&work, blocked_work_cb, &info, &environment);
    ok(!status, "TpAllocWork failed with status %lx\n", status);
    pTpPostWork(work);
    result = WaitForSingleObject(info.semaphore, 5000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    FreeLibrary(info.library);

    LdrLockLoaderLock(0, NULL, &cookie);
    ReleaseSemaphore(info.unblock, 1, NULL);
    pTpWaitForWork(work, FALSE);
    pTpReleaseWork(work);
    ok(GetModuleHandleA("version.dll") == info.library, "version.dll is not loaded\n");
    LdrUnlockLoaderLock(0, cookie);
    wait_library_unloaded();
    close_callback_info(&info);
}

/* A DllMain can wait for the callback of a wait whose event is set. */
static void test_library_signaled_wait(void)
{
    TP_CALLBACK_ENVIRON environment;
    struct callback_info info;
    ULONG_PTR cookie;
    NTSTATUS status;
    TP_WAIT *wait;
    HANDLE event;
    DWORD result;

    init_callback_info(&info, &environment);
    load_callback_library(&info, &environment);
    event = CreateEventW(NULL, FALSE, TRUE, NULL);
    ok(event != NULL, "failed to create event\n");
    status = pTpAllocWait(&wait, signaled_wait_cb, info.semaphore, &environment);
    ok(!status, "TpAllocWait failed with status %lx\n", status);
    /* A new thread needs the loader lock, make sure that the pool has its threads. */
    pTpSetWait(wait, event, NULL);
    result = WaitForSingleObject(info.semaphore, 5000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    pTpWaitForWait(wait, FALSE);
    pTpSetWait(wait, event, NULL);
    Sleep(200);

    LdrLockLoaderLock(0, NULL, &cookie);
    SetEvent(event);
    result = WaitForSingleObject(info.semaphore, 2000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    if (result == WAIT_OBJECT_0) pTpWaitForWait(wait, FALSE);
    LdrUnlockLoaderLock(0, cookie);

    pTpWaitForWait(wait, FALSE);
    pTpReleaseWait(wait);
    FreeLibrary(info.library);
    wait_library_unloaded();
    close_callback_info(&info);
    CloseHandle(event);
}

static void CALLBACK blocked_io_cb(TP_CALLBACK_INSTANCE *instance, void *userdata, void *cvalue,
                                   IO_STATUS_BLOCK *iosb, TP_IO *io)
{
    blocked_cb(instance, userdata);
}

/* The callbacks of an I/O object that is released with operations outstanding still run. */
static void test_released_io(void)
{
    enum { RELEASE_PENDING, RELEASE_PENDING_TWO, CANCEL_BEFORE_RELEASE, CANCEL_ONE_OF_TWO, MODE_COUNT };
    TP_CALLBACK_ENVIRON environment;
    OVERLAPPED ovl[2] = {};
    unsigned int i, mode, count;
    struct callback_info info;
    HANDLE server, client;
    char in[2], name[50];
    NTSTATUS status;
    DWORD size, result;
    TP_IO *io;
    BOOL ret;

    sprintf(name, "\\\\.\\pipe\\wine_tp_released_test_%lu", GetCurrentProcessId());
    for (i = 0; i < ARRAY_SIZE(ovl); i++)
    {
        ovl[i].hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
        ok(ovl[i].hEvent != NULL, "failed to create event\n");
    }

    for (mode = 0; mode < MODE_COUNT; mode++)
    {
        winetest_push_context("mode %u", mode);
        init_callback_info(&info, &environment);
        server = CreateNamedPipeA(name, PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED, 0, 1, 1024, 1024, 0, NULL);
        ok(server != INVALID_HANDLE_VALUE, "failed to create server pipe, error %lu\n", GetLastError());
        client = CreateFileA(name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, 0);
        ok(client != INVALID_HANDLE_VALUE, "failed to create client pipe, error %lu\n", GetLastError());
        status = pTpAllocIoCompletion(&io, server, blocked_io_cb, &info, &environment);
        ok(!status, "TpAllocIoCompletion failed with status %lx\n", status);

        count = (mode == RELEASE_PENDING_TWO || mode == CANCEL_ONE_OF_TWO) ? 2 : 1;
        for (i = 0; i < count; i++)
        {
            pTpStartAsyncIoOperation(io);
            ret = ReadFile(server, &in[i], 1, NULL, &ovl[i]);
            ok(!ret && GetLastError() == ERROR_IO_PENDING, "got ret %d, error %lu\n", ret, GetLastError());
            if (mode == CANCEL_ONE_OF_TWO && !i) pTpWaitForIoCompletion(io, TRUE);
        }

        if (mode == CANCEL_BEFORE_RELEASE)
        {
            pTpWaitForIoCompletion(io, TRUE);
            ret = WriteFile(client, "", 1, &size, NULL);
            ok(ret, "WriteFile failed, error %lu\n", GetLastError());
            ret = GetOverlappedResult(server, &ovl[0], &size, TRUE);
            ok(ret, "GetOverlappedResult failed, error %lu\n", GetLastError());
            /* the pool handles the completion */
            Sleep(100);
            pTpReleaseIoCompletion(io);
        }
        else
        {
            pTpReleaseIoCompletion(io);
            for (i = 0; i < count; i++)
            {
                ret = WriteFile(client, "", 1, &size, NULL);
                ok(ret, "WriteFile failed, error %lu\n", GetLastError());
            }
            for (i = 0; i < (mode == RELEASE_PENDING_TWO ? 2 : 1); i++)
            {
                result = WaitForSingleObject(info.semaphore, 5000);
                ok(result == WAIT_OBJECT_0, "callback %u: WaitForSingleObject returned %lu\n", i, result);
                ReleaseSemaphore(info.unblock, 1, NULL);
            }
        }
        result = WaitForSingleObject(info.semaphore, 100);
        ok(result == WAIT_TIMEOUT, "WaitForSingleObject returned %lu\n", result);

        close_callback_info(&info);
        CloseHandle(server);
        CloseHandle(client);
        winetest_pop_context();
    }

    for (i = 0; i < ARRAY_SIZE(ovl); i++) CloseHandle(ovl[i].hEvent);
}

static SIZE_T used_heap_size(void)
{
    PROCESS_HEAP_ENTRY entry = {0};
    SIZE_T size = 0;

    HeapLock(GetProcessHeap());
    while (HeapWalk(GetProcessHeap(), &entry))
        if (entry.wFlags & PROCESS_HEAP_ENTRY_BUSY) size += entry.cbData;
    HeapUnlock(GetProcessHeap());
    return size;
}

static void CALLBACK count_io_cb(TP_CALLBACK_INSTANCE *instance, void *userdata, void *cvalue,
                                 IO_STATUS_BLOCK *iosb, TP_IO *io)
{
    InterlockedIncrement(userdata);
}

static void CALLBACK semaphore_io_cb(TP_CALLBACK_INSTANCE *instance, void *userdata, void *cvalue,
                                     IO_STATUS_BLOCK *iosb, TP_IO *io)
{
    ReleaseSemaphore(userdata, 1, NULL);
}

/* I/O objects are freed, however the release and the completion of their operation follow each other. */
static void test_released_io_memory(void)
{
    enum { WAIT_AND_RELEASE, RELEASE_PENDING, RELEASE_COMPLETED, RELEASE_CANCELLED, MODE_COUNT };
    static const unsigned int warmup = 50, rounds = 400;
    HANDLE server, client, sync_server, sync_client, semaphore;
    OVERLAPPED ovl = {}, sync_ovl = {};
    unsigned int i, mode;
    SIZE_T before, after;
    LONG calls, expected;
    char in[1], name[50];
    TP_IO *io, *sync_io;
    DWORD size, result;
    NTSTATUS status;
    BOOL ret;

    sprintf(name, "\\\\.\\pipe\\wine_tp_memory_sync_%lu", GetCurrentProcessId());
    sync_server = CreateNamedPipeA(name, PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED, 0, 1, 1024, 1024, 0, NULL);
    ok(sync_server != INVALID_HANDLE_VALUE, "failed to create server pipe, error %lu\n", GetLastError());
    sync_client = CreateFileA(name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, 0);
    ok(sync_client != INVALID_HANDLE_VALUE, "failed to create client pipe, error %lu\n", GetLastError());
    semaphore = CreateSemaphoreW(NULL, 0, 1, NULL);
    ok(semaphore != NULL, "failed to create semaphore\n");
    status = pTpAllocIoCompletion(&sync_io, sync_server, semaphore_io_cb, semaphore, NULL);
    ok(!status, "TpAllocIoCompletion failed with status %lx\n", status);

    sprintf(name, "\\\\.\\pipe\\wine_tp_memory_test_%lu", GetCurrentProcessId());
    ovl.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    ok(ovl.hEvent != NULL, "failed to create event\n");
    for (mode = 0; mode < MODE_COUNT; mode++)
    {
        winetest_push_context("mode %u", mode);
        calls = 0;
        before = 0;
        for (i = 0; i < warmup + rounds; i++)
        {
            if (i == warmup)
            {
                Sleep(200);
                before = used_heap_size();
            }
            server = CreateNamedPipeA(name, PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED, 0, 1, 1024, 1024, 0, NULL);
            ok(server != INVALID_HANDLE_VALUE, "failed to create server pipe, error %lu\n", GetLastError());
            client = CreateFileA(name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, 0);
            ok(client != INVALID_HANDLE_VALUE, "failed to create client pipe, error %lu\n", GetLastError());
            status = pTpAllocIoCompletion(&io, server, count_io_cb, &calls, NULL);
            ok(!status, "TpAllocIoCompletion failed with status %lx\n", status);

            pTpStartAsyncIoOperation(io);
            ret = ReadFile(server, in, sizeof(in), NULL, &ovl);
            ok(!ret && GetLastError() == ERROR_IO_PENDING, "got ret %d, error %lu\n", ret, GetLastError());
            if (mode == RELEASE_PENDING) pTpReleaseIoCompletion(io);
            if (mode == RELEASE_CANCELLED) pTpWaitForIoCompletion(io, TRUE);
            ret = WriteFile(client, "", 1, &size, NULL);
            ok(ret, "WriteFile failed, error %lu\n", GetLastError());
            ret = GetOverlappedResult(server, &ovl, &size, TRUE);
            ok(ret, "GetOverlappedResult failed, error %lu\n", GetLastError());
            if (mode == WAIT_AND_RELEASE) pTpWaitForIoCompletion(io, FALSE);
            if (mode == RELEASE_CANCELLED) Sleep(2);
            if (mode != RELEASE_PENDING) pTpReleaseIoCompletion(io);
            CloseHandle(server);
            CloseHandle(client);

            /* The heap keeps some of the memory of objects that existed at the same time after they are
             * freed. Wait until the pool has handled the completion, so that a slow pool gets no backlog. */
            pTpStartAsyncIoOperation(sync_io);
            ret = ReadFile(sync_server, in, sizeof(in), NULL, &sync_ovl);
            ok(!ret && GetLastError() == ERROR_IO_PENDING, "got ret %d, error %lu\n", ret, GetLastError());
            ret = WriteFile(sync_client, "", 1, &size, NULL);
            ok(ret, "WriteFile failed, error %lu\n", GetLastError());
            result = WaitForSingleObject(semaphore, 5000);
            ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
        }
        Sleep(500);
        after = used_heap_size();
        expected = mode == RELEASE_CANCELLED ? 0 : warmup + rounds;
        ok(calls == expected, "expected %ld callbacks, got %ld\n", expected, calls);
        /* the array of completions alone needs 96 bytes, a free group of blocks can add some KB */
        ok(after < before + rounds * 60, "%Iu bytes before, %Iu bytes after\n", before, after);
        trace("%Id bytes for %u objects\n", (SSIZE_T)(after - before), rounds);
        winetest_pop_context();
    }
    pTpWaitForIoCompletion(sync_io, FALSE);
    pTpReleaseIoCompletion(sync_io);
    CloseHandle(sync_server);
    CloseHandle(sync_client);
    CloseHandle(semaphore);
    CloseHandle(ovl.hEvent);
}

/* A cleanup group is closed after one of its I/O objects was released with an operation pending. */
static void test_released_io_group(BOOL cancel)
{
    static const char *names[] = { "wine_tp_group_test_a", "wine_tp_group_test_b" };
    TP_CALLBACK_ENVIRON environment;
    HANDLE server[2], client[2];
    struct callback_info info;
    TP_CLEANUP_GROUP *group;
    OVERLAPPED ovl[2] = {};
    char in[2], name[60];
    TP_IO *io, *other;
    NTSTATUS status;
    DWORD size, result;
    unsigned int i;
    BOOL ret;

    init_callback_info(&info, &environment);
    for (i = 0; i < ARRAY_SIZE(server); i++)
    {
        sprintf(name, "\\\\.\\pipe\\%s_%lu", names[i], GetCurrentProcessId());
        server[i] = CreateNamedPipeA(name, PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED, 0, 1, 1024, 1024, 0, NULL);
        ok(server[i] != INVALID_HANDLE_VALUE, "failed to create server pipe, error %lu\n", GetLastError());
        client[i] = CreateFileA(name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, 0);
        ok(client[i] != INVALID_HANDLE_VALUE, "failed to create client pipe, error %lu\n", GetLastError());
        ovl[i].hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
        ok(ovl[i].hEvent != NULL, "failed to create event\n");
    }

    status = pTpAllocCleanupGroup(&group);
    ok(!status, "TpAllocCleanupGroup failed with status %lx\n", status);
    environment.CleanupGroup = group;
    status = pTpAllocIoCompletion(&io, server[0], blocked_io_cb, &info, &environment);
    ok(!status, "TpAllocIoCompletion failed with status %lx\n", status);
    /* an object outside the group */
    status = pTpAllocIoCompletion(&other, server[1], blocked_io_cb, &info, NULL);
    ok(!status, "TpAllocIoCompletion failed with status %lx\n", status);

    pTpStartAsyncIoOperation(io);
    ret = ReadFile(server[0], &in[0], 1, NULL, &ovl[0]);
    ok(!ret && GetLastError() == ERROR_IO_PENDING, "got ret %d, error %lu\n", ret, GetLastError());
    pTpReleaseIoCompletion(io);
    if (cancel) pTpReleaseCleanupGroupMembers(group, TRUE, NULL);
    ret = WriteFile(client[0], "", 1, &size, NULL);
    ok(ret, "WriteFile failed, error %lu\n", GetLastError());
    if (!cancel)
    {
        ReleaseSemaphore(info.unblock, 1, NULL);
        pTpReleaseCleanupGroupMembers(group, FALSE, NULL);
        result = WaitForSingleObject(info.semaphore, 0);
        ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    }
    pTpReleaseCleanupGroup(group);
    /* the pool handles the completion */
    Sleep(100);

    /* the completions of the other object still arrive */
    pTpStartAsyncIoOperation(other);
    ret = ReadFile(server[1], &in[1], 1, NULL, &ovl[1]);
    ok(!ret && GetLastError() == ERROR_IO_PENDING, "got ret %d, error %lu\n", ret, GetLastError());
    ret = WriteFile(client[1], "", 1, &size, NULL);
    ok(ret, "WriteFile failed, error %lu\n", GetLastError());
    result = WaitForSingleObject(info.semaphore, 5000);
    ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
    ReleaseSemaphore(info.unblock, 1, NULL);
    pTpWaitForIoCompletion(other, FALSE);
    pTpReleaseIoCompletion(other);

    close_callback_info(&info);
    for (i = 0; i < ARRAY_SIZE(server); i++)
    {
        CloseHandle(server[i]);
        CloseHandle(client[i]);
        CloseHandle(ovl[i].hEvent);
    }
}

/* An operation fails to start after its callback was cancelled, as by another thread. */
static void test_cancel_skipped_io(void)
{
    TP_CALLBACK_ENVIRON environment;
    struct io_cb_ctx userdata = {};
    struct callback_info info;
    HANDLE server, client;
    OVERLAPPED ovl = {};
    char in[1], name[50];
    NTSTATUS status;
    DWORD size;
    TP_IO *io;
    BOOL ret;

    init_callback_info(&info, &environment);
    sprintf(name, "\\\\.\\pipe\\wine_tp_skipped_test_%lu", GetCurrentProcessId());
    server = CreateNamedPipeA(name, PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED, 0, 1, 1024, 1024, 0, NULL);
    ok(server != INVALID_HANDLE_VALUE, "failed to create server pipe, error %lu\n", GetLastError());
    client = CreateFileA(name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, 0);
    ok(client != INVALID_HANDLE_VALUE, "failed to create client pipe, error %lu\n", GetLastError());
    status = pTpAllocIoCompletion(&io, server, io_cb, &userdata, &environment);
    ok(!status, "TpAllocIoCompletion failed with status %lx\n", status);

    pTpStartAsyncIoOperation(io);
    pTpWaitForIoCompletion(io, TRUE);
    ret = ReadFile(server, NULL, 1, NULL, &ovl);
    ok(!ret && GetLastError() == ERROR_NOACCESS, "got ret %d, error %lu\n", ret, GetLastError());
    pTpCancelAsyncIoOperation(io);
    pTpWaitForIoCompletion(io, FALSE);
    ok(!userdata.count, "callback ran %u times\n", userdata.count);

    pTpStartAsyncIoOperation(io);
    ret = ReadFile(server, in, sizeof(in), NULL, &ovl);
    ok(!ret && GetLastError() == ERROR_IO_PENDING, "got ret %d, error %lu\n", ret, GetLastError());
    ret = WriteFile(client, "", 1, &size, NULL);
    ok(ret, "WriteFile failed, error %lu\n", GetLastError());
    pTpWaitForIoCompletion(io, FALSE);
    ok(userdata.count == 1, "callback ran %u times\n", userdata.count);
    pTpReleaseIoCompletion(io);

    close_callback_info(&info);
    CloseHandle(server);
    CloseHandle(client);
}

struct open_group_info
{
    struct callback_info callback;
    HANDLE client;
    BOOL release;
    LONG completed, cancelled;
};

static void CALLBACK open_group_io_cb(TP_CALLBACK_INSTANCE *instance, void *userdata, void *cvalue,
                                      IO_STATUS_BLOCK *iosb, TP_IO *io)
{
    struct open_group_info *info = userdata;

    ReleaseSemaphore(info->callback.semaphore, 1, NULL);
    /* the group waits for this callback */
    Sleep(200);
    if (info->release) pTpReleaseIoCompletion(io);
    InterlockedIncrement(&info->completed);
}

static void CALLBACK open_group_cancel_cb(void *object, void *userdata)
{
    struct open_group_info *info = object;

    InterlockedIncrement(&info->cancelled);
}

static DWORD CALLBACK complete_read_thread(void *param)
{
    struct open_group_info *info = param;
    DWORD size;
    BOOL ret;

    Sleep(200);
    ret = WriteFile(info->client, "", 1, &size, NULL);
    ok(ret, "WriteFile failed, error %lu\n", GetLastError());
    return 0;
}

/* A cleanup group is closed while its open I/O object, the only one of the process, has an operation
 * pending, or has a callback running that releases the object. */
static void test_open_io_group(BOOL cancel, BOOL release)
{
    static const char *names[] = { "wine_tp_open_test_a", "wine_tp_open_test_b" };
    struct open_group_info info = {.release = release};
    TP_CALLBACK_ENVIRON environment;
    HANDLE server[2], client[2], thread;
    TP_CLEANUP_GROUP *group;
    struct io_cb_ctx userdata;
    OVERLAPPED ovl[2] = {};
    char in[2], name[60];
    NTSTATUS status;
    DWORD size, result;
    unsigned int i;
    TP_IO *io;
    BOOL ret;

    init_callback_info(&info.callback, &environment);
    for (i = 0; i < ARRAY_SIZE(server); i++)
    {
        sprintf(name, "\\\\.\\pipe\\%s_%lu", names[i], GetCurrentProcessId());
        server[i] = CreateNamedPipeA(name, PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED, 0, 1, 1024, 1024, 0, NULL);
        ok(server[i] != INVALID_HANDLE_VALUE, "failed to create server pipe, error %lu\n", GetLastError());
        client[i] = CreateFileA(name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, 0);
        ok(client[i] != INVALID_HANDLE_VALUE, "failed to create client pipe, error %lu\n", GetLastError());
    }
    info.client = client[0];

    status = pTpAllocCleanupGroup(&group);
    ok(!status, "TpAllocCleanupGroup failed with status %lx\n", status);
    environment.CleanupGroup = group;
    environment.CleanupGroupCancelCallback = open_group_cancel_cb;
    status = pTpAllocIoCompletion(&io, server[0], open_group_io_cb, &info, &environment);
    ok(!status, "TpAllocIoCompletion failed with status %lx\n", status);

    pTpStartAsyncIoOperation(io);
    ret = ReadFile(server[0], &in[0], 1, NULL, &ovl[0]);
    ok(!ret && GetLastError() == ERROR_IO_PENDING, "got ret %d, error %lu\n", ret, GetLastError());
    if (cancel)
    {
        pTpReleaseCleanupGroupMembers(group, TRUE, NULL);
        ok(info.cancelled == 1, "cancel callback ran %ld times\n", info.cancelled);
    }
    else
    {
        thread = CreateThread(NULL, 0, complete_read_thread, &info, 0, NULL);
        ok(thread != NULL, "failed to create thread, error %lu\n", GetLastError());
        if (release)
        {
            result = WaitForSingleObject(info.callback.semaphore, 5000);
            ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
        }
        pTpReleaseCleanupGroupMembers(group, FALSE, NULL);
        ok(info.completed == 1, "callback completed %ld times\n", info.completed);
        ok(info.cancelled == !release, "cancel callback ran %ld times\n", info.cancelled);
        result = WaitForSingleObject(thread, 5000);
        ok(result == WAIT_OBJECT_0, "WaitForSingleObject returned %lu\n", result);
        CloseHandle(thread);
    }
    pTpReleaseCleanupGroup(group);

    /* a new object gets its own completion, and no other */
    memset(&userdata, 0, sizeof(userdata));
    status = pTpAllocIoCompletion(&io, server[1], io_cb, &userdata, NULL);
    ok(!status, "TpAllocIoCompletion failed with status %lx\n", status);
    pTpStartAsyncIoOperation(io);
    ret = ReadFile(server[1], &in[1], 1, NULL, &ovl[1]);
    ok(!ret && GetLastError() == ERROR_IO_PENDING, "got ret %d, error %lu\n", ret, GetLastError());
    if (cancel)
    {
        ret = WriteFile(client[0], "", 1, &size, NULL);
        ok(ret, "WriteFile failed, error %lu\n", GetLastError());
        result = WaitForSingleObject(info.callback.semaphore, 400);
        ok(result == WAIT_TIMEOUT, "WaitForSingleObject returned %lu\n", result);
        ok(!userdata.count, "callback ran %u times\n", userdata.count);
    }
    ret = WriteFile(client[1], "", 1, &size, NULL);
    ok(ret, "WriteFile failed, error %lu\n", GetLastError());
    pTpWaitForIoCompletion(io, FALSE);
    ok(userdata.count == 1, "callback ran %u times\n", userdata.count);
    ok(userdata.ovl == &ovl[1], "expected %p, got %p\n", &ovl[1], userdata.ovl);
    pTpReleaseIoCompletion(io);

    close_callback_info(&info.callback);
    for (i = 0; i < ARRAY_SIZE(server); i++)
    {
        CloseHandle(server[i]);
        CloseHandle(client[i]);
    }
}

/* Callbacks that become due after their pool was closed do not run. */
static void test_closed_pool(void)
{
    TP_CALLBACK_ENVIRON environment;
    struct io_cb_ctx userdata = {};
    HANDLE server, client, event;
    OVERLAPPED ovl[2] = {};
    LARGE_INTEGER due;
    char in[2], name[50];
    NTSTATUS status;
    unsigned int i;
    TP_TIMER *timer;
    TP_WORK *work;
    TP_WAIT *wait;
    TP_POOL *pool;
    DWORD size;
    TP_IO *io;
    BOOL ret;

    sprintf(name, "\\\\.\\pipe\\wine_tp_closed_test_%lu", GetCurrentProcessId());
    server = CreateNamedPipeA(name, PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED, 0, 1, 1024, 1024, 0, NULL);
    ok(server != INVALID_HANDLE_VALUE, "failed to create server pipe, error %lu\n", GetLastError());
    client = CreateFileA(name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, 0);
    ok(client != INVALID_HANDLE_VALUE, "failed to create client pipe, error %lu\n", GetLastError());
    event = CreateEventW(NULL, TRUE, FALSE, NULL);
    ok(event != NULL, "failed to create event\n");

    status = pTpAllocPool(&pool, NULL);
    ok(!status, "TpAllocPool failed with status %lx\n", status);
    memset(&environment, 0, sizeof(environment));
    environment.Version = 1;
    environment.Pool = pool;
    status = pTpAllocWork(&work, unexpected_work_cb, NULL, &environment);
    ok(!status, "TpAllocWork failed with status %lx\n", status);
    status = pTpAllocTimer(&timer, unexpected_timer_cb, NULL, &environment);
    ok(!status, "TpAllocTimer failed with status %lx\n", status);
    status = pTpAllocWait(&wait, unexpected_wait_cb, NULL, &environment);
    ok(!status, "TpAllocWait failed with status %lx\n", status);
    status = pTpAllocIoCompletion(&io, server, io_cb, &userdata, &environment);
    ok(!status, "TpAllocIoCompletion failed with status %lx\n", status);

    due.QuadPart = -200 * 10000;
    pTpSetTimer(timer, &due, 0, 0);
    pTpSetWait(wait, event, NULL);
    pTpStartAsyncIoOperation(io);
    ret = ReadFile(server, &in[0], 1, NULL, &ovl[0]);
    ok(!ret && GetLastError() == ERROR_IO_PENDING, "got ret %d, error %lu\n", ret, GetLastError());
    pTpReleasePool(pool);

    pTpPostWork(work);
    SetEvent(event);
    ret = WriteFile(client, "", 1, &size, NULL);
    ok(ret, "WriteFile failed, error %lu\n", GetLastError());
    Sleep(400);

    pTpStartAsyncIoOperation(io);
    ret = ReadFile(server, &in[1], 1, NULL, &ovl[1]);
    ok(!ret && GetLastError() == ERROR_IO_PENDING, "got ret %d, error %lu\n", ret, GetLastError());
    ret = WriteFile(client, "", 1, &size, NULL);
    ok(ret, "WriteFile failed, error %lu\n", GetLastError());

    /* Windows waits forever for the callbacks that are not cancelled. */
    for (i = winetest_platform_is_wine ? 0 : 1; i < 2; i++)
    {
        pTpWaitForWork(work, i);
        pTpWaitForTimer(timer, i);
        pTpWaitForWait(wait, i);
        pTpWaitForIoCompletion(io, i);
    }
    ok(!userdata.count, "callback ran %u times\n", userdata.count);

    /* the pool lives as long as one of its objects */
    status = pTpSimpleTryPost(unexpected_simple_cb, NULL, &environment);
    ok(!status, "TpSimpleTryPost failed with status %lx\n", status);
    pTpReleaseWork(work);
    pTpReleaseTimer(timer);
    pTpReleaseWait(wait);
    pTpReleaseIoCompletion(io);

    CloseHandle(event);
    CloseHandle(server);
    CloseHandle(client);
}

/* for tests that would hang or end the process when they fail */
static void run_in_child_process(const char *name)
{
    STARTUPINFOA startup = {.cb = sizeof(startup)};
    char cmdline[MAX_PATH + 40], **argv;
    PROCESS_INFORMATION process;
    DWORD result;
    BOOL ret;

    winetest_get_mainargs(&argv);
    sprintf(cmdline, "\"%s\" threadpool %s", argv[0], name);
    ret = CreateProcessA(NULL, cmdline, NULL, NULL, FALSE, 0, NULL, NULL, &startup, &process);
    ok(ret, "CreateProcess failed with %lu\n", GetLastError());
    if (!ret) return;

    result = WaitForSingleObject(process.hProcess, 20000);
    ok(result == WAIT_OBJECT_0, "%s: WaitForSingleObject returned %lu\n", name, result);
    if (result != WAIT_OBJECT_0) TerminateProcess(process.hProcess, 1);
    wait_child_process(&process);
}

START_TEST(threadpool)
{
    char **argv;

    if (winetest_get_mainargs(&argv) > 2)
    {
        if (!init_threadpool()) return;
        if (!strcmp(argv[2], "close_groups_waits")) test_close_busy_groups(FALSE);
        else if (!strcmp(argv[2], "close_groups_timers")) test_close_busy_groups(TRUE);
        else if (!strcmp(argv[2], "remove_next_wait")) test_remove_next_wait();
        else if (!strcmp(argv[2], "replace_waits")) test_replace_waits();
        else if (!strcmp(argv[2], "repeated_timeout")) test_repeated_timeout();
        else if (!strcmp(argv[2], "cancel_waited_work")) test_cancel_waited_work();
        else if (!strcmp(argv[2], "cancel_waited_io")) test_cancel_waited_io();
        else if (!strcmp(argv[2], "unload_library")) test_unload_library();
        else if (!strcmp(argv[2], "unload_worker")) test_unload_worker();
        else if (!strcmp(argv[2], "unload_wait")) test_unload_wait();
        else if (!strcmp(argv[2], "unload_library_due")) test_unload_library_due();
        else if (!strcmp(argv[2], "unload_library_ending")) test_unload_library_ending();
        else if (!strcmp(argv[2], "unload_library_race")) test_unload_library_race();
        else if (!strcmp(argv[2], "reload_library")) test_reload_library();
        else if (!strcmp(argv[2], "library_running_callback")) test_library_running_callback();
        else if (!strcmp(argv[2], "library_signaled_wait")) test_library_signaled_wait();
        else if (!strcmp(argv[2], "unload_io")) test_unload_io();
        else if (!strcmp(argv[2], "released_io_memory")) test_released_io_memory();
        else if (!strcmp(argv[2], "released_io")) test_released_io();
        else if (!strcmp(argv[2], "released_io_group")) test_released_io_group(FALSE);
        else if (!strcmp(argv[2], "released_io_group_cancel")) test_released_io_group(TRUE);
        else if (!strcmp(argv[2], "cancel_skipped_io")) test_cancel_skipped_io();
        else if (!strcmp(argv[2], "open_io_group")) test_open_io_group(FALSE, FALSE);
        else if (!strcmp(argv[2], "open_io_group_cancel")) test_open_io_group(TRUE, FALSE);
        else if (!strcmp(argv[2], "open_io_group_release")) test_open_io_group(FALSE, TRUE);
        else if (!strcmp(argv[2], "closed_pool")) test_closed_pool();
        return;
    }

    test_RtlQueueWorkItem();
    test_RtlRegisterWait();
    test_removed_wait();
    run_in_child_process("remove_next_wait");
    run_in_child_process("replace_waits");
    test_repeated_timeout();

    if (!init_threadpool())
        return;

    test_tp_simple();
    test_tp_work();
    test_tp_work_cancelled();
    test_tp_work_scheduler();
    test_tp_group_wait();
    test_tp_group_cancel();
    test_tp_instance();
    test_tp_disassociate();
    test_tp_timer();
    test_tp_window_length();
    test_tp_wait();
    test_tp_multi_wait();
    test_tp_io();
    test_kernel32_tp_io();
    test_tp_wait_early_closure();
    run_in_child_process("close_groups_waits");
    run_in_child_process("close_groups_timers");
    run_in_child_process("cancel_waited_work");
    run_in_child_process("cancel_waited_io");
    run_in_child_process("unload_library");
    run_in_child_process("unload_worker");
    run_in_child_process("unload_wait");
    run_in_child_process("unload_library_due");
    run_in_child_process("unload_library_ending");
    run_in_child_process("unload_library_race");
    run_in_child_process("reload_library");
    run_in_child_process("library_running_callback");
    run_in_child_process("library_signaled_wait");
    run_in_child_process("unload_io");
    run_in_child_process("released_io_memory");
    run_in_child_process("released_io");
    run_in_child_process("released_io_group");
    run_in_child_process("released_io_group_cancel");
    run_in_child_process("cancel_skipped_io");
    run_in_child_process("open_io_group");
    run_in_child_process("open_io_group_cancel");
    run_in_child_process("open_io_group_release");
    run_in_child_process("closed_pool");
}
