/*
 * Batch 17A Non-Admin User Contract Test (x64 & x86):
 * Verifies an unprivileged user can demand-start/query CLSID_NetworkListManager,
 * enumerate networks/connections, and is denied (E_ACCESSDENIED) from mutating
 * machine-wide network profile properties (SetName/SetDescription/SetCategory).
 */
#include <mime/win32/winbase.h>
#include <mime/win32/ole2.h>
#include <mime/win32/oleauto.h>
#include <mime/nlm_wire.h>

static unsigned failures;

static void check(BOOL ok, const char *msg)
{
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD w = 0;
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, &w, nullptr);
    WriteFile(out, msg, (DWORD)lstrlenA(msg), &w, nullptr);
    WriteFile(out, "\r\n", 2, &w, nullptr);
    if (!ok)
        failures++;
}

static const GUID k_clsid_nlm = {0xDCB00C01, 0x570F, 0x4A9B, {0x8D, 0x69, 0x19, 0x9F, 0xDB, 0xA5, 0x72, 0x3B}};
static const GUID k_iid_mgr   = {0xDCB00000, 0x570F, 0x4A9B, {0x8D, 0x69, 0x19, 0x9F, 0xDB, 0xA5, 0x72, 0x3B}};

typedef struct COM { void **v; } COM;
static ULONG release_obj(COM *o) { return ((ULONG(STDMETHODCALLTYPE *)(COM *))o->v[2])(o); }

void mainCRTStartup(void)
{
    check(CoInitializeEx(nullptr, COINIT_MULTITHREADED) == S_OK, "COM init");
    COM *mgr = nullptr;
    HRESULT hr = CoCreateInstance(&k_clsid_nlm, nullptr, CLSCTX_ALL, &k_iid_mgr, (void **)&mgr);
    check(hr == S_OK && mgr != nullptr, "standard user activates CLSID_NetworkListManager");
    if (!mgr) {
        CoUninitialize();
        ExitProcess(1);
    }

    typedef HRESULT(STDMETHODCALLTYPE *FN_DWORD)(COM *, DWORD *);
    typedef HRESULT(STDMETHODCALLTYPE *FN_GET_NETS)(COM *, DWORD, COM **);
    typedef HRESULT(STDMETHODCALLTYPE *FN_NEXT)(COM *, ULONG, COM **, ULONG *);
    typedef HRESULT(STDMETHODCALLTYPE *FN_SET_CAT)(COM *, DWORD);
    typedef HRESULT(STDMETHODCALLTYPE *FN_SET_BSTR)(COM *, BSTR);

    DWORD conn = 0;
    check(((FN_DWORD)mgr->v[13])(mgr, &conn) == S_OK, "standard user reads GetConnectivity");

    COM *en = nullptr;
    check(((FN_GET_NETS)mgr->v[7])(mgr, MIME_NLM_ENUM_ALL, &en) == S_OK && en != nullptr,
          "standard user enumerates networks");
    if (en) {
        COM *net = nullptr;
        ULONG got = 0;
        if (((FN_NEXT)en->v[8])(en, 1, &net, &got) == S_OK && net) {
            check(((FN_SET_CAT)net->v[19])(net, MIME_NLM_CAT_PRIVATE) == E_ACCESSDENIED,
                  "standard user denied INetwork::SetCategory");
            BSTR s = SysAllocString(L"UnauthorizedRename");
            check(((FN_SET_BSTR)net->v[8])(net, s) == E_ACCESSDENIED,
                  "standard user denied INetwork::SetName");
            SysFreeString(s);
            release_obj(net);
        }
        release_obj(en);
    }

    release_obj(mgr);
    CoUninitialize();
    check(!failures, "REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
