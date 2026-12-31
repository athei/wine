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

#include "windef.h"
#include "winbase.h"

#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(mscoree);

/***********************************************************************
 *            CorExitProcess   (mscorwks.@)
 *
 * mscoree.dll knows which runtimes run in the process. Microsoft's passes the call back to the runtime
 * it picked, which can be this one. Nothing runs in it, so the process ends then.
 */
void WINAPI CorExitProcess( int code )
{
    static LONG called;
    void (WINAPI *exit_process)(int);
    HMODULE mscoree;

    TRACE( "%d\n", code );

    if (!InterlockedExchange( &called, 1 ) && (mscoree = LoadLibraryW( L"mscoree.dll" )) &&
        (exit_process = (void *)GetProcAddress( mscoree, "CorExitProcess" )))
        exit_process( code );
    ExitProcess( code );
}

/***********************************************************************
 *            DllRegisterServerInternal   (mscorwks.@)
 *
 * DllRegisterServer() of Microsoft's mscoree.dll passes the call on to the runtime it finds, with its
 * own module and the directory of the runtime, and returns what this returns. A prefix that has both
 * Wine Mono's support package and .NET Framework 4 gets here at each update. Wine has no classes to
 * register for these runtimes.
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
