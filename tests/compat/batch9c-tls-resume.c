/* Controlled loopback TLS fixture; a second connection on one WinHTTP
 * session must reuse the cached TLS 1.2 or 1.3 session. */
#include <mime/win32/winbase.h>
#include <mime/win32/wincrypt.h>
#include <mime/win32/winhttp.h>
static unsigned failures;
static void check(BOOL ok, const char *s) {
  HANDLE o = GetStdHandle(STD_OUTPUT_HANDLE);
  WriteFile(o, ok ? "PASS " : "FAIL ", 5, 0, 0);
  WriteFile(o, s, lstrlenA(s), 0, 0);
  WriteFile(o, "\r\n", 2, 0, 0);
  failures += !ok;
}
static DWORD load(const WCHAR *name, BYTE *buf, DWORD cap) {
  WCHAR path[1024];
  GetModuleFileNameW(0, path, 1024);
  WCHAR *p = path + lstrlenW(path);
  while (p > path && p[-1] != L'\\')
    --p;
  lstrcpyW(p, name);
  HANDLE f =
      CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, 0, OPEN_EXISTING, 0, 0);
  DWORD n = 0;
  if (f != INVALID_HANDLE_VALUE) {
    ReadFile(f, buf, cap, &n, 0);
    CloseHandle(f);
  }
  return n;
}
static BOOL request(HINTERNET session, USHORT port) {
  HINTERNET c = WinHttpConnect(session, L"localhost", port, 0),
            r = c ? WinHttpOpenRequest(c, L"GET", L"/", 0, 0, 0,
                                       WINHTTP_FLAG_SECURE)
                  : 0;
  BOOL ok = r && WinHttpSendRequest(r, 0, 0, 0, 0, 0, 0) &&
            WinHttpReceiveResponse(r, 0);
  char body[64] = {0};
  DWORD n = 0, end = 1;
  if (ok)
    ok = WinHttpReadData(r, body, sizeof(body) - 1, &n) &&
         n == lstrlenA("batch9-tls-ok") &&
         !lstrcmpA(body, "batch9-tls-ok") &&
         WinHttpReadData(r, body, sizeof(body), &end) && end == 0;
  if (r)
    WinHttpCloseHandle(r);
  if (c)
    WinHttpCloseHandle(c);
  return ok;
}
void mainCRTStartup(void) {
  BYTE der[8192];
  DWORD n = load(L"server.der", der, sizeof(der));
  HCERTSTORE roots = CertOpenSystemStoreW(0, L"ROOT");
  PCCERT_CONTEXT added = 0;
  check(n && roots &&
            CertAddEncodedCertificateToStore(roots, X509_ASN_ENCODING, der, n,
                                             CERT_STORE_ADD_ALWAYS, &added),
        "server root installed in the isolated store");
  for (unsigned i = 0; i < 2; i++) {
    HINTERNET session = WinHttpOpen(L"Batch9 TLS resumption",
                                    WINHTTP_ACCESS_TYPE_NO_PROXY, 0, 0, 0);
    DWORD protocol = i ? WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3
                       : WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
    check(session != 0, "WinHTTP session");
    if (!session)
      continue;
    WinHttpSetOption(session, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocol,
                     sizeof(protocol));
    WinHttpSetTimeouts(session, 4000, 4000, 4000, 4000);
    USHORT port = i ? 18444 : 18443;
    check(request(session, port), "first TLS connection and exact body");
    check(request(session, port), "second TLS connection and exact body");
    check(request(session, port), "third TLS connection after ticket renewal");
    WinHttpCloseHandle(session);
  }
  if (added)
    CertDeleteCertificateFromStore(added);
  if (roots)
    CertCloseStore(roots, 0);
  check(!failures, "BATCH9C TLS RESUME REGRESSION PASS");
  ExitProcess(failures ? 1 : 0);
}
