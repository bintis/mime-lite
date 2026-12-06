#include <mime/win32/iphlpapi.h>
#include <mime/win32/winbase.h>
#include <mime/win32/winsock2.h>

static unsigned failures;
static void check(BOOL ok, const char *s) {
  HANDLE o = GetStdHandle(STD_OUTPUT_HANDLE);
  WriteFile(o, ok ? "PASS " : "FAIL ", 5, 0, 0);
  WriteFile(o, s, lstrlenA(s), 0, 0);
  WriteFile(o, "\r\n", 2, 0, 0);
  failures += !ok;
}

static void write_u64(HANDLE o, ULONGLONG v) {
  char buf[32];
  int i = 0;
  if (!v)
    buf[i++] = '0';
  else {
    char tmp[32];
    int n = 0;
    while (v) {
      tmp[n++] = (char)('0' + (v % 10));
      v /= 10;
    }
    while (n)
      buf[i++] = tmp[--n];
  }
  WriteFile(o, buf, (DWORD)i, 0, 0);
}

static ULONGLONG parse_u64(const WCHAR *s) {
  ULONGLONG v = 0;
  while (*s >= L'0' && *s <= L'9')
    v = v * 10 + (ULONGLONG)(*s++ - L'0');
  return v;
}

static const WCHAR *next_arg(const WCHAR *p, WCHAR *out, DWORD cap) {
  while (*p == L' ' || *p == L'\t')
    p++;
  if (!*p) {
    out[0] = 0;
    return p;
  }
  DWORD n = 0;
  if (*p == L'"') {
    p++;
    while (*p && *p != L'"') {
      if (n + 1 < cap)
        out[n++] = *p;
      p++;
    }
    if (*p == L'"')
      p++;
  } else {
    while (*p && *p != L' ' && *p != L'\t') {
      if (n + 1 < cap)
        out[n++] = *p;
      p++;
    }
  }
  out[n] = 0;
  return p;
}

void mainCRTStartup(void) {
  WCHAR exe[260], want_idx_s[32], want_srv[64], want_lease_s[32], want_obt_s[32];
  const WCHAR *cmd = GetCommandLineW();
  cmd = next_arg(cmd, exe, 260);
  cmd = next_arg(cmd, want_idx_s, 32);
  cmd = next_arg(cmd, want_srv, 64);
  cmd = next_arg(cmd, want_lease_s, 32);
  cmd = next_arg(cmd, want_obt_s, 32);

  DWORD want_idx = (DWORD)parse_u64(want_idx_s);
  ULONGLONG want_lease = parse_u64(want_lease_s);
  ULONGLONG want_obt = parse_u64(want_obt_s);
  char want_srv_a[64] = {0};
  for (int i = 0; want_srv[i] && i < 63; i++)
    want_srv_a[i] = (char)want_srv[i];

  ULONG sz = 0;
  GetAdaptersInfo(0, &sz);
  PIP_ADAPTER_INFO info = sz ? HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sz) : 0;
  check(info && GetAdaptersInfo(info, &sz) == ERROR_SUCCESS, "GetAdaptersInfo succeeds");
  BOOL found_adapter = FALSE;
  for (PIP_ADAPTER_INFO a = info; a; a = a->Next) {
    if (a->Index != want_idx)
      continue;
    found_adapter = TRUE;
    if (!lstrcmpA(want_srv_a, "NONE")) {
      check(!a->DhcpEnabled || !a->DhcpServer.IpAddress.String[0] || !lstrcmpA(a->DhcpServer.IpAddress.String, "0.0.0.0"),
            "corrupted/absent lease has no DHCP server");
      check(a->LeaseObtained == 0 && a->LeaseExpires == 0, "corrupted/absent lease has 0 obtained/expires");
    } else {
      check(a->DhcpEnabled != 0, "DhcpEnabled is true");
      check(!lstrcmpA(a->DhcpServer.IpAddress.String, want_srv_a), "DhcpServer matches lease file");
      if (want_obt)
        check((ULONGLONG)a->LeaseObtained == want_obt, "LeaseObtained exact match");
      else
        check(a->LeaseObtained > 1000000000ULL, "LeaseObtained populated from mtime");
      check((ULONGLONG)(a->LeaseExpires - a->LeaseObtained) == want_lease,
            "LeaseExpires - LeaseObtained matches lease lifetime");
    }
  }
  check(found_adapter, "target adapter index found in GetAdaptersInfo");
  HeapFree(GetProcessHeap(), 0, info);

  ULONG ga_sz = 0;
  GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_INCLUDE_ALL_INTERFACES, 0, 0, &ga_sz);
  PIP_ADAPTER_ADDRESSES ga = ga_sz ? HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, ga_sz) : 0;
  check(ga && GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_INCLUDE_ALL_INTERFACES, 0, ga, &ga_sz) == ERROR_SUCCESS,
        "GetAdaptersAddresses succeeds");
  BOOL found_ga = FALSE;
  for (PIP_ADAPTER_ADDRESSES p = ga; p; p = p->Next) {
    if (p->IfIndex != want_idx)
      continue;
    found_ga = TRUE;
    if (!lstrcmpA(want_srv_a, "NONE")) {
      check(!p->Dhcpv4Server.lpSockaddr, "GetAdaptersAddresses Dhcpv4Server null on corrupt/absent lease");
    } else {
      check((p->Flags & IP_ADAPTER_DHCP_ENABLED) != 0, "GetAdaptersAddresses DHCP_ENABLED flag set");
      check(p->Dhcpv4Server.lpSockaddr && p->Dhcpv4Server.iSockaddrLength >= (INT)sizeof(SOCKADDR_IN),
            "GetAdaptersAddresses Dhcpv4Server populated");
      if (p->Dhcpv4Server.lpSockaddr) {
        SOCKADDR_IN *sin = (SOCKADDR_IN *)p->Dhcpv4Server.lpSockaddr;
        const BYTE *b = (const BYTE *)&sin->sin_addr;
        char got[32];
        int pos = 0;
        for (int k = 0; k < 4; k++) {
          unsigned v = b[k];
          if (k) got[pos++] = '.';
          if (v >= 100) got[pos++] = (char)('0' + v / 100);
          if (v >= 10) got[pos++] = (char)('0' + (v / 10) % 10);
          got[pos++] = (char)('0' + v % 10);
        }
        got[pos] = 0;
        check(!lstrcmpA(got, want_srv_a), "GetAdaptersAddresses Dhcpv4Server IP matches lease");
      }
    }
  }
  check(found_ga, "target adapter index found in GetAdaptersAddresses");
  HeapFree(GetProcessHeap(), 0, ga);

  PMIB_IF_TABLE2 tbl = 0;
  check(GetIfTable2(&tbl) == NO_ERROR && tbl, "GetIfTable2 succeeds");
  BOOL found_if = FALSE;
  for (ULONG i = 0; tbl && i < tbl->NumEntries; i++) {
    if (tbl->Table[i].InterfaceIndex != want_idx)
      continue;
    found_if = TRUE;
    HANDLE o = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(o, "COUNTERS ", 9, 0, 0);
    write_u64(o, tbl->Table[i].InOctets);
    WriteFile(o, " ", 1, 0, 0);
    write_u64(o, tbl->Table[i].OutOctets);
    WriteFile(o, "\r\n", 2, 0, 0);
  }
  check(found_if, "target interface found in GetIfTable2");
  if (tbl)
    FreeMibTable(tbl);

  check(!failures, "BATCH9C DHCP CONTRACT REGRESSION PASS");
  ExitProcess(failures ? 1 : 0);
}
