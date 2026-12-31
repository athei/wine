/*
 * DLL for testing COM self-registration
 *
 * Copyright 2020 Zebediah Figura for CodeWeavers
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
#pragma makedep testdll
#endif

#define COBJMACROS
#include "msxml.h"

/* crash or fail when the test asks for it */
static HRESULT get_result(void)
{
    char result[10] = "";

    GetEnvironmentVariableA("winetest_selfreg", result, sizeof(result));
    if (!strcmp(result, "crash")) RaiseException(0xdeadbeef, EXCEPTION_NONCONTINUABLE, 0, NULL);
    if (!strcmp(result, "fail")) return 0x80041234;
    return S_OK;
}

HRESULT WINAPI DllInstall(BOOL install, const WCHAR *args)
{
    return get_result();
}

HRESULT WINAPI DllRegisterServer(void)
{
    IUnknown *unk;
    HRESULT hr;
    HKEY key;

    if (FAILED(hr = get_result())) return hr;

    if (CoCreateInstance(&CLSID_XMLDocument, NULL, CLSCTX_INPROC_SERVER,
            &IID_IUnknown, (void **)&unk) == S_OK)
    {
        RegCreateKeyA(HKEY_CURRENT_USER, "winetest_setupapi_selfreg", &key);
        RegCloseKey(key);
        IUnknown_Release(unk);
    }
    return S_OK;
}

HRESULT WINAPI DllUnregisterServer(void)
{
    IUnknown *unk;

    if (CoCreateInstance(&CLSID_XMLDocument, NULL, CLSCTX_INPROC_SERVER,
            &IID_IUnknown, (void **)&unk) == S_OK)
    {
        RegDeleteKeyA(HKEY_CURRENT_USER, "winetest_setupapi_selfreg");
        IUnknown_Release(unk);
    }
    return S_OK;
}
