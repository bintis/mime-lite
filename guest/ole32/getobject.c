/*
 * CoGetObject for names that stand for a class: "new:" makes an instance, "clsid:" gets the class factory, and the
 * COM elevation moniker prefix is stripped. other names need file, item and composite monikers and a display name
 * parser, which are missing here, so they fail as a syntax error.
 */
#include "ole32_private.h"

#define MK_E_SYNTAX_ ((HRESULT)0x800401E4L)

/* case insensitive prefix match, the remainder goes in *rest. */
static BOOL strip(PCWSTR text, PCWSTR prefix, PCWSTR *rest)
{
    SIZE_T length = wcslen(prefix);
    if (_wcsnicmp(text, prefix, length))
        return FALSE;
    *rest = text + length;
    return TRUE;
}

/* a braced guid or a ProgID, with an optional trailing colon. */
static HRESULT parse_class(PCWSTR text, CLSID *clsid)
{
    WCHAR copy[256];
    SIZE_T length = wcslen(text);
    if (!length || length >= RTL_NUMBER_OF(copy))
        return MK_E_SYNTAX_;
    wcscpy(copy, text);
    if (copy[length - 1] == L':')
        copy[length - 1] = 0;
    HRESULT hr = copy[0] == L'{' ? CLSIDFromString(copy, clsid) : CLSIDFromProgID(copy, clsid);
    return FAILED(hr) ? MK_E_SYNTAX_ : S_OK;
}

/* dwClassContext of BIND_OPTS2, when given. */
static DWORD context_of(const BIND_OPTS *options)
{
    if (options && options->cbStruct >= sizeof(BIND_OPTS2)) {
        DWORD context = ((const BIND_OPTS2 *)options)->dwClassContext;
        if (context)
            return context;
    }
    return CLSCTX_ALL;
}

WINOLEAPI HRESULT WINAPI CoGetObject(LPCWSTR name, BIND_OPTS *options, REFIID riid, void **object)
{
    if (!object)
        return E_POINTER;
    *object = nullptr;
    if (!name || !riid)
        return E_INVALIDARG;
    if (options && options->cbStruct < sizeof(BIND_OPTS))
        return E_INVALIDARG;
    /* the elevation moniker asks for an administrator, which the session already is. */
    PCWSTR rest = name;
    if (strip(name, L"Elevation:Administrator!", &rest) || strip(name, L"Elevation:Highest!", &rest))
        name = rest;
    CLSID clsid;
    HRESULT hr;
    if (strip(name, L"new:", &rest)) {
        hr = parse_class(rest, &clsid);
        if (FAILED(hr))
            return hr;
        return CoCreateInstance(&clsid, nullptr, context_of(options), riid, object);
    }
    if (strip(name, L"clsid:", &rest)) {
        hr = parse_class(rest, &clsid);
        if (FAILED(hr))
            return hr;
        return CoGetClassObject(&clsid, context_of(options), nullptr, riid, object);
    }
    if (strip(name, L"winmgmts:", &rest)) {
        /* Syntax: winmgmts:[{security}][!][//server/namespace[:objectpath]] */
        if (*rest == L'{') {
            while (*rest && *rest != L'}')
                rest++;
            if (*rest == L'}')
                rest++;
            if (*rest == L'!')
                rest++;
        } else if (*rest == L'!') {
            rest++;
        }
        WCHAR server[128] = L".";
        WCHAR ns[256] = L"root\\cimv2";
        WCHAR objpath[256] = L"";
        if (*rest) {
            PCWSTR p = rest;
            if ((p[0] == L'\\' && p[1] == L'\\') || (p[0] == L'/' && p[1] == L'/')) {
                p += 2;
                SIZE_T i = 0;
                while (*p && *p != L'\\' && *p != L'/' && *p != L':' && i + 1 < RTL_NUMBER_OF(server))
                    server[i++] = *p++;
                server[i] = 0;
                while (*p == L'\\' || *p == L'/')
                    p++;
            }
            if (*p && *p != L':') {
                SIZE_T i = 0;
                while (*p && *p != L':' && i + 1 < RTL_NUMBER_OF(ns)) {
                    ns[i++] = (*p == L'/') ? L'\\' : *p;
                    p++;
                }
                ns[i] = 0;
            }
            if (*p == L':') {
                p++;
                SIZE_T i = 0;
                while (*p && i + 1 < RTL_NUMBER_OF(objpath))
                    objpath[i++] = *p++;
                objpath[i] = 0;
            }
        }
        static const CLSID clsid_swbem = {
            0x76A64158, 0xCB41, 0x11D1, {0x8B, 0x02, 0x00, 0x60, 0x08, 0x06, 0xD9, 0xB6}};
        IDispatch *loc = nullptr;
        hr = CoCreateInstance(&clsid_swbem, nullptr, context_of(options), &IID_IDispatch, (void **)&loc);
        if (FAILED(hr))
            return hr;
        LPOLESTR m_conn = (LPOLESTR)L"ConnectServer";
        DISPID dispid = DISPID_UNKNOWN;
        hr = loc->lpVtbl->GetIDsOfNames(loc, &IID_NULL, &m_conn, 1, LOCALE_USER_DEFAULT, &dispid);
        if (FAILED(hr)) {
            loc->lpVtbl->Release(loc);
            return hr;
        }
        /* Invoke ConnectServer(server, ns) — arguments in reverse order */
        typedef BSTR(WINAPI * SYS_ALLOC)(const OLECHAR *);
        typedef void(WINAPI * SYS_FREE)(BSTR);
        HMODULE oleaut = LoadLibraryW(L"oleaut32.dll");
        SYS_ALLOC sys_alloc = oleaut ? (SYS_ALLOC)(void *)GetProcAddress(oleaut, "SysAllocString") : nullptr;
        SYS_FREE sys_free = oleaut ? (SYS_FREE)(void *)GetProcAddress(oleaut, "SysFreeString") : nullptr;
        if (!sys_alloc || !sys_free) {
            loc->lpVtbl->Release(loc);
            return E_UNEXPECTED;
        }
        VARIANT args[2];
        memset(args, 0, sizeof(args));
        args[0].vt = VT_BSTR;
        args[0].bstrVal = sys_alloc(ns);
        args[1].vt = VT_BSTR;
        args[1].bstrVal = sys_alloc(server);
        DISPPARAMS dp = {args, nullptr, 2, 0};
        VARIANT res;
        memset(&res, 0, sizeof(res));
        hr = loc->lpVtbl->Invoke(loc, dispid, &IID_NULL, LOCALE_USER_DEFAULT, DISPATCH_METHOD, &dp, &res, nullptr,
                                 nullptr);
        sys_free(args[0].bstrVal);
        sys_free(args[1].bstrVal);
        loc->lpVtbl->Release(loc);
        if (FAILED(hr))
            return hr;
        if (res.vt != VT_DISPATCH || !res.pdispVal)
            return E_FAIL;
        IDispatch *target = res.pdispVal;
        if (objpath[0]) {
            LPOLESTR m_get = (LPOLESTR)L"Get";
            DISPID getid = DISPID_UNKNOWN;
            hr = target->lpVtbl->GetIDsOfNames(target, &IID_NULL, &m_get, 1, LOCALE_USER_DEFAULT, &getid);
            if (SUCCEEDED(hr)) {
                VARIANT gargs[1];
                memset(gargs, 0, sizeof(gargs));
                gargs[0].vt = VT_BSTR;
                gargs[0].bstrVal = sys_alloc(objpath);
                DISPPARAMS gdp = {gargs, nullptr, 1, 0};
                VARIANT gres;
                memset(&gres, 0, sizeof(gres));
                hr = target->lpVtbl->Invoke(target, getid, &IID_NULL, LOCALE_USER_DEFAULT, DISPATCH_METHOD, &gdp, &gres,
                                            nullptr, nullptr);
                sys_free(gargs[0].bstrVal);
                target->lpVtbl->Release(target);
                if (FAILED(hr))
                    return hr;
                if (gres.vt != VT_DISPATCH || !gres.pdispVal)
                    return E_FAIL;
                target = gres.pdispVal;
            } else {
                target->lpVtbl->Release(target);
                return hr;
            }
        }
        hr = target->lpVtbl->QueryInterface(target, riid, object);
        target->lpVtbl->Release(target);
        return hr;
    }
    return MK_E_SYNTAX_;
}
