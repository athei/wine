/*
 * Placeholder for the runtime of .NET Framework 1.1 and 2.0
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

#define COBJMACROS

#include "windef.h"
#include "winbase.h"
#include "initguid.h"
#include "ole2.h"
#include "corerror.h"
#include "metahost.h"

#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(mscoree);

/* Wine's mscoree.dll finds the runtime itself, so what this dll gets goes there. Microsoft's passes the
 * same calls on to the runtime it picked. That is this dll when .NET Framework 4 is installed next to
 * Wine Mono's support package, which registers .NET Framework 1.1 to 3.5. Calling the same function of
 * Microsoft's mscoree.dll from here would go in circles, so its version 4 gets the call. */

static HINSTANCE instance;

static BOOL is_builtin( HMODULE module )
{
    static const char signature[] = "Wine builtin DLL";
    return !memcmp( (const IMAGE_DOS_HEADER *)module + 1, signature, sizeof(signature) );
}

/* Return a function of Wine's mscoree.dll, or NULL if mscoree.dll is Microsoft's. */
static void *get_mscoree_proc( const char *name )
{
    HMODULE mscoree = LoadLibraryW( L"mscoree.dll" );

    if (mscoree && is_builtin( mscoree )) return GetProcAddress( mscoree, name );
    WARN( "mscoree.dll is not Wine's, not calling its %s\n", debugstr_a(name) );
    return NULL;
}

/* Return a function of the runtime of .NET Framework 4, which Microsoft's mscoree.dll loads next to the
 * one it picked, or NULL without one. */
static void *get_runtime4_proc( const char *name )
{
    HRESULT (WINAPI *create_instance)(REFCLSID, REFIID, void **);
    HMODULE mscoree = GetModuleHandleW( L"mscoree.dll" );
    ICLRRuntimeInfo *info;
    ICLRMetaHost *host;
    void *proc = NULL;
    HRESULT hr;

    if (!mscoree || is_builtin( mscoree )) return NULL;
    if (!(create_instance = (void *)GetProcAddress( mscoree, "CLRCreateInstance" ))) return NULL;
    if (FAILED(hr = create_instance( &CLSID_CLRMetaHost, &IID_ICLRMetaHost, (void **)&host ))) return NULL;
    if (SUCCEEDED(hr = ICLRMetaHost_GetRuntime( host, L"v4.0.30319", &IID_ICLRRuntimeInfo, (void **)&info )))
    {
        if (FAILED(hr = ICLRRuntimeInfo_GetProcAddress( info, name, &proc ))) proc = NULL;
        ICLRRuntimeInfo_Release( info );
    }
    ICLRMetaHost_Release( host );
    TRACE( "%s: %p, hr %#lx\n", debugstr_a(name), proc, hr );
    return proc;
}

static void *get_runtime_proc( const char *name )
{
    void *proc = get_mscoree_proc( name );
    return proc ? proc : get_runtime4_proc( name );
}

BOOL WINAPI DllMain( HINSTANCE inst, DWORD reason, void *reserved )
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        instance = inst;
        DisableThreadLibraryCalls( inst );
    }
    return TRUE;
}

static int no_runtime( HMODULE module )
{
    WCHAR program[MAX_PATH] = L"", runtime[MAX_PATH] = L"";

    GetModuleFileNameW( module, program, ARRAY_SIZE(program) );
    GetModuleFileNameW( instance, runtime, ARRAY_SIZE(runtime) );
    ERR( "%s needs the version of .NET Framework that %s is a placeholder for. Install that version or "
         "version 4.\n", debugstr_w(program), debugstr_w(runtime) );
    return -1;  /* as Wine's mscoree.dll without a runtime */
}

/***********************************************************************
 *            _CorExeMain   (mscorwks.@)
 */
__int32 WINAPI _CorExeMain(void)
{
    __int32 (WINAPI *func)(void) = get_runtime_proc( "_CorExeMain" );
    return func ? func() : no_runtime( NULL );
}

/***********************************************************************
 *            _CorExeMain2   (mscorwks.@)
 */
__int32 WINAPI _CorExeMain2( BYTE *memory, DWORD size, WCHAR *image, WCHAR *loader, WCHAR *cmdline )
{
    __int32 (WINAPI *func)(BYTE *, DWORD, WCHAR *, WCHAR *, WCHAR *) = get_runtime_proc( "_CorExeMain2" );
    return func ? func( memory, size, image, loader, cmdline ) : no_runtime( NULL );
}

/***********************************************************************
 *            _CorDllMain   (mscorwks.@)
 */
BOOL WINAPI _CorDllMain( HINSTANCE inst, DWORD reason, void *reserved )
{
    BOOL (WINAPI *func)(HINSTANCE, DWORD, void *) = get_runtime_proc( "_CorDllMain" );

    if (func) return func( inst, reason, reserved );
    if (reason == DLL_PROCESS_ATTACH) no_runtime( inst );
    return FALSE;
}

/***********************************************************************
 *            CorExitProcess   (mscorwks.@)
 *
 * The C runtime calls this in mscoree.dll at the end of a process that has it loaded. Microsoft's ends the
 * runtimes that run before it gets here, so this doesn't load version 4 for it.
 */
void WINAPI CorExitProcess( int code )
{
    void (WINAPI *func)(int) = get_mscoree_proc( "CorExitProcess" );

    if (func) func( code );
    ExitProcess( code );
}

/***********************************************************************
 *            DllRegisterServerInternal   (mscorwks.@)
 *
 * DllRegisterServer() of Microsoft's mscoree.dll calls this with its own module and the directory of the
 * runtime it picked, and returns what this returns. An update of such a prefix gets here. There are no
 * classes to register.
 */
HRESULT WINAPI DllRegisterServerInternal( HINSTANCE mscoree, const WCHAR *directory )
{
    TRACE( "%p, %s\n", mscoree, debugstr_w(directory) );
    return S_OK;
}

/***********************************************************************
 *            DllUnregisterServerInternal   (mscorwks.@)
 */
HRESULT WINAPI DllUnregisterServerInternal( HINSTANCE mscoree, const WCHAR *directory )
{
    TRACE( "%p, %s\n", mscoree, debugstr_w(directory) );
    return S_OK;
}

/***********************************************************************
 *            DllGetClassObjectInternal   (mscorwks.@)
 *
 * What CorBindToRuntimeEx() of Microsoft's mscoree.dll gets the interfaces of the runtime from.
 */
HRESULT WINAPI DllGetClassObjectInternal( REFCLSID clsid, REFIID iid, void **object )
{
    HRESULT (WINAPI *func)(REFCLSID, REFIID, void **) = get_runtime_proc( "DllGetClassObjectInternal" );

    if (func) return func( clsid, iid, object );
    *object = NULL;
    return CLR_E_SHIM_RUNTIMELOAD;
}

/***********************************************************************
 *            DllCanUnloadNowInternal   (mscorwks.@)
 */
HRESULT WINAPI DllCanUnloadNowInternal(void)
{
    HRESULT (WINAPI *func)(void) = get_runtime_proc( "DllCanUnloadNowInternal" );
    return func ? func() : S_FALSE;
}

/***********************************************************************
 *            CoInitializeCor   (mscorwks.@)
 */
HRESULT WINAPI CoInitializeCor( DWORD flags )
{
    HRESULT (WINAPI *func)(DWORD) = get_runtime_proc( "CoInitializeCor" );
    return func ? func( flags ) : CLR_E_SHIM_RUNTIMELOAD;
}

/***********************************************************************
 *            CoEEShutDownCOM   (mscorwks.@)
 */
void WINAPI CoEEShutDownCOM(void)
{
    void (WINAPI *func)(void) = get_runtime_proc( "CoEEShutDownCOM" );
    if (func) func();
}

/***********************************************************************
 *            ClrCreateManagedInstance   (mscorwks.@)
 */
HRESULT WINAPI ClrCreateManagedInstance( const WCHAR *type, REFIID iid, void **object )
{
    HRESULT (WINAPI *func)(const WCHAR *, REFIID, void **) = get_runtime_proc( "ClrCreateManagedInstance" );
    return func ? func( type, iid, object ) : CLR_E_SHIM_RUNTIMELOAD;
}

/***********************************************************************
 *            GetAssemblyMDImport   (mscorwks.@)
 */
HRESULT WINAPI GetAssemblyMDImport( const WCHAR *file, REFIID iid, IUnknown **object )
{
    HRESULT (WINAPI *func)(const WCHAR *, REFIID, IUnknown **) = get_runtime_proc( "GetAssemblyMDImport" );
    return func ? func( file, iid, object ) : CLR_E_SHIM_RUNTIMELOAD;
}

/***********************************************************************
 *            LoadStringRC   (mscorwks.@)
 */
HRESULT WINAPI LoadStringRC( UINT id, WCHAR *buffer, int size, int quiet )
{
    HRESULT (WINAPI *func)(UINT, WCHAR *, int, int) = get_runtime_proc( "LoadStringRC" );
    return func ? func( id, buffer, size, quiet ) : CLR_E_SHIM_RUNTIMELOAD;
}

/***********************************************************************
 *            LoadStringRCEx   (mscorwks.@)
 */
HRESULT WINAPI LoadStringRCEx( LCID locale, UINT id, WCHAR *buffer, int size, int quiet, int *len )
{
    HRESULT (WINAPI *func)(LCID, UINT, WCHAR *, int, int, int *) = get_runtime_proc( "LoadStringRCEx" );
    return func ? func( locale, id, buffer, size, quiet, len ) : CLR_E_SHIM_RUNTIMELOAD;
}

/***********************************************************************
 *            StrongNameErrorInfo   (mscorwks.@)
 *
 * The error of the last function that returned FALSE.
 */
DWORD WINAPI StrongNameErrorInfo(void)
{
    DWORD (WINAPI *func)(void) = get_runtime_proc( "StrongNameErrorInfo" );
    return func ? func() : CLR_E_SHIM_RUNTIMELOAD;
}

/***********************************************************************
 *            StrongNameFreeBuffer   (mscorwks.@)
 */
void WINAPI StrongNameFreeBuffer( BYTE *buffer )
{
    void (WINAPI *func)(BYTE *) = get_runtime_proc( "StrongNameFreeBuffer" );
    if (func) func( buffer );
}

/***********************************************************************
 *            StrongNameSignatureVerification   (mscorwks.@)
 */
BOOLEAN WINAPI StrongNameSignatureVerification( const WCHAR *file, DWORD flags, DWORD *out_flags )
{
    BOOLEAN (WINAPI *func)(const WCHAR *, DWORD, DWORD *) = get_runtime_proc( "StrongNameSignatureVerification" );
    return func ? func( file, flags, out_flags ) : FALSE;
}

/***********************************************************************
 *            StrongNameSignatureVerificationEx   (mscorwks.@)
 */
BOOLEAN WINAPI StrongNameSignatureVerificationEx( const WCHAR *file, BOOLEAN force, BOOLEAN *verified )
{
    BOOLEAN (WINAPI *func)(const WCHAR *, BOOLEAN, BOOLEAN *) =
        get_runtime_proc( "StrongNameSignatureVerificationEx" );
    return func ? func( file, force, verified ) : FALSE;
}

/***********************************************************************
 *            StrongNameTokenFromAssembly   (mscorwks.@)
 */
BOOLEAN WINAPI StrongNameTokenFromAssembly( const WCHAR *file, BYTE **token, ULONG *size )
{
    BOOLEAN (WINAPI *func)(const WCHAR *, BYTE **, ULONG *) = get_runtime_proc( "StrongNameTokenFromAssembly" );
    return func ? func( file, token, size ) : FALSE;
}
