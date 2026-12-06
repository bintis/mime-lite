/* Controlled raw HTTP fixture on 18450/18451; the response body is the exact
 * request as the server received it. */
#include <mime/win32/winbase.h>
#include <mime/win32/winhttp.h>
static unsigned failures;
static void check(BOOL ok, const char *s) {
  HANDLE o = GetStdHandle(STD_OUTPUT_HANDLE);
  WriteFile(o, ok ? "PASS " : "FAIL ", 5, 0, 0);
  WriteFile(o, s, lstrlenA(s), 0, 0);
  WriteFile(o, "\r\n", 2, 0, 0);
  failures += !ok;
}
static const char *find(const char *inside, const char *what) {
  for (const char *p = inside; *p; p++) {
    const char *a = p, *b = what;
    while (*a && *b && *a == *b) {
      a++;
      b++;
    }
    if (!*b)
      return p;
  }
  return 0;
}
static BOOL before(const char *body, const char *a, const char *b) {
  const char *pa = find(body, a), *pb = find(body, b);
  return pa && pb && pa < pb;
}
static void dump(const char *body) {
  HANDLE o = GetStdHandle(STD_OUTPUT_HANDLE);
  WriteFile(o, "BODY\r\n", 6, 0, 0);
  WriteFile(o, body, lstrlenA(body), 0, 0);
}
static DWORD get(const WCHAR *host, USHORT port, const WCHAR *path,
                 const WCHAR *extra, const WINHTTP_PROXY_INFO *proxy,
                 char *body, DWORD capacity) {
  HINTERNET session = WinHttpOpen(L"Batch9 raw header order",
                                  WINHTTP_ACCESS_TYPE_NO_PROXY, 0, 0, 0);
  DWORD length = 0;
  if (session && proxy)
    check(WinHttpSetOption(session, WINHTTP_OPTION_PROXY, (void *)proxy,
                           sizeof(*proxy)),
          "set WinHTTP proxy");
  HINTERNET connection = session ? WinHttpConnect(session, host, port, 0) : 0,
            request = connection
                          ? WinHttpOpenRequest(connection, L"GET", path, 0, 0,
                                               0, 0)
                          : 0;
  if (request && extra)
    check(WinHttpAddRequestHeaders(request, extra, (DWORD)-1L,
                                   WINHTTP_ADDREQ_FLAG_ADD),
          "add ordered request headers");
  if (request && WinHttpSendRequest(request, 0, 0, 0, 0, 0, 0) &&
      WinHttpReceiveResponse(request, 0)) {
    DWORD used = 0, read = 0;
    while (used + 1 < capacity &&
           WinHttpReadData(request, body + used, capacity - used - 1, &read) &&
           read)
      used += read;
    body[used] = 0;
    length = used;
  }
  if (request)
    WinHttpCloseHandle(request);
  if (connection)
    WinHttpCloseHandle(connection);
  if (session)
    WinHttpCloseHandle(session);
  return length;
}
void mainCRTStartup(void) {
  char body[4096];
  const WCHAR *headers = L"X-One: first\r\nX-Two: second\r\n";
  check(get(L"127.0.0.1", 18451, L"/order", headers, 0, body, sizeof(body)) > 0,
        "direct request reached the raw server");
  check(find(body, "GET /order HTTP/1.1") == body,
        "direct request uses origin-form target");
  BOOL direct_order = before(body, "Connection: Keep-Alive", "User-Agent:") &&
                      before(body, "User-Agent:", "X-One: first") &&
                      before(body, "X-One: first", "X-Two: second") &&
                      before(body, "X-Two: second", "Host: 127.0.0.1");
  if (!direct_order)
    dump(body);
  check(direct_order, "application headers keep insertion order after Host");

  WCHAR proxy_name[] = L"127.0.0.1:18450";
  WINHTTP_PROXY_INFO proxy = {WINHTTP_ACCESS_TYPE_NAMED_PROXY, proxy_name, 0};
  check(get(L"gr-target.test", 80, L"/through-proxy", headers, &proxy, body,
            sizeof(body)) > 0,
        "proxied request reached the proxy");
  check(find(body, "GET http://gr-target.test/through-proxy HTTP/1.1") == body,
        "named proxy receives the absolute target");
  check(before(body, "X-One: first", "X-Two: second"),
        "headers keep order through the proxy");

  WCHAR bypass[] = L"127.0.0.1";
  WINHTTP_PROXY_INFO bypassed = {WINHTTP_ACCESS_TYPE_NAMED_PROXY, proxy_name,
                                 bypass};
  check(get(L"127.0.0.1", 18451, L"/bypass", headers, &bypassed, body,
            sizeof(body)) > 0,
        "bypassed request reached the direct server");
  check(find(body, "GET /bypass HTTP/1.1") == body,
        "bypass list sends an origin-form request directly");
  check(!find(body, "GET http://127.0.0.1:18451/bypass"),
        "bypass list does not contact the proxy");
  check(!failures, "BATCH9C WINHTTP ORDER REGRESSION PASS");
  ExitProcess(failures ? 1 : 0);
}
