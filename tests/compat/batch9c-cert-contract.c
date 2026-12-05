#include <mime/win32/objbase.h>
#include <mime/win32/roapi.h>
#include <mime/win32/winbase.h>
#include <mime/win32/wincrypt.h>
#include <mime/win32/wininet.h>
#include <mime/win32/winrt_async.h>
static unsigned failures;
static void check(BOOL ok, const char *s) {
  HANDLE o = GetStdHandle(STD_OUTPUT_HANDLE);
  WriteFile(o, ok ? "PASS " : "FAIL ", 5, 0, 0);
  WriteFile(o, s, lstrlenA(s), 0, 0);
  WriteFile(o, "\r\n", 2, 0, 0);
  failures += !ok;
}
#define FN(p, n, T) ((T)((*(void ***)(p))[n]))
typedef HRESULT(STDMETHODCALLTYPE *GET)(void *, void **);
typedef HRESULT(STDMETHODCALLTYPE *STR)(void *, HSTRING);
typedef HRESULT(STDMETHODCALLTYPE *ARR)(void *, UINT32 *, BYTE **);
static HSTRING hs(const WCHAR *s) {
  HSTRING h = 0;
  WindowsCreateString(s, lstrlenW(s), &h);
  return h;
}
static void rel(void *p) {
  if (p)
    ((IUnknown *)p)->lpVtbl->Release(p);
}
static const GUID buffer_iid = {
    0x71af914d,
    0xc10f,
    0x484b,
    {0xbc, 0x50, 0x14, 0xbc, 0x62, 0x3b, 0x3a, 0x27}};
static const GUID bytes_iid = {
    0x905a0fef, 0xbc53, 0x11df, {0x8c, 0x49, 0, 0x1e, 0x4f, 0xc6, 0x86, 0xda}};
static const GUID cert_iid = {
    0x17b4221c, 0x4baf, 0x44a2, {0x96, 8, 4, 0xfb, 0x62, 0xb1, 0x69, 0x42}};
static const GUID cert2_iid = {
    0x17b8374c,
    0x8a25,
    0x4d96,
    {0xa4, 0x92, 0x8f, 0xc2, 0x9a, 0xc4, 0xfd, 0xa6}};
static void *factory(const WCHAR *s, const GUID *i) {
  HSTRING h = hs(s);
  void *f = 0;
  check(RoGetActivationFactory(h, i, &f) == S_OK && f, "factory");
  WindowsDeleteString(h);
  return f;
}
static void *activate(const WCHAR *s) {
  HSTRING h = hs(s);
  void *p = 0;
  check(RoActivateInstance(h, (IInspectable **)&p) == S_OK && p,
        "activate extension");
  WindowsDeleteString(h);
  return p;
}
static DWORD fixture(const WCHAR *name, BYTE *data, DWORD cap) {
  WCHAR file[1024];
  GetModuleFileNameW(0, file, 1024);
  WCHAR *p = file + lstrlenW(file);
  while (p > file && p[-1] != L'\\')
    p--;
  lstrcpyW(p, name);
  HANDLE h =
      CreateFileW(file, GENERIC_READ, FILE_SHARE_READ, 0, OPEN_EXISTING, 0, 0);
  DWORD n = 0;
  check(h != INVALID_HANDLE_VALUE && ReadFile(h, data, cap, &n, 0) && n,
        "read DER fixture");
  if (h != INVALID_HANDLE_VALUE)
    CloseHandle(h);
  return n;
}
static void query_cert(const BYTE *der, DWORD n) {
  CRYPT_DATA_BLOB b = {n, (BYTE *)der};
  DWORD enc = 0, content = 0, fmt = 0;
  const void *c = 0;
  check(
      CryptQueryObject(CERT_QUERY_OBJECT_BLOB, &b, CERT_QUERY_CONTENT_FLAG_CERT,
                       CERT_QUERY_FORMAT_FLAG_ALL, 0, &enc, &content, &fmt, 0,
                       0, &c) &&
          c && enc == X509_ASN_ENCODING && content == CERT_QUERY_CONTENT_CERT &&
          fmt == CERT_QUERY_FORMAT_BINARY,
      "single DER certificate exact query fields");
  if (c) {
    WCHAR alg[32] = {0};
    DWORD len = sizeof(alg);
    check(CertGetCertificateContextProperty(c, CERT_SIGN_HASH_CNG_ALG_PROP_ID,
                                            alg, &len) &&
              !lstrcmpW(alg, L"RSA/SHA256") && len == 22,
          "exact CNG RSA/SHA256 and byte length");
    CertFreeCertificateContext(c);
  }
  BYTE junk[] = {0x30, 3, 1, 2, 3};
  b = (CRYPT_DATA_BLOB){sizeof(junk), junk};
  SetLastError(0);
  check(!CryptQueryObject(CERT_QUERY_OBJECT_BLOB, &b,
                          CERT_QUERY_CONTENT_FLAG_PKCS7_SIGNED,
                          CERT_QUERY_FORMAT_FLAG_BINARY, 0, 0, 0, 0, 0, 0, 0) &&
            GetLastError() == (DWORD)CRYPT_E_NO_MATCH,
        "unknown bytes are CRYPT_E_NO_MATCH");
}
static void encoded_query(const BYTE *der, DWORD dern) {
  const WCHAR *names[] = {L"cert.pem", L"cert.b64"};
  for (int i = 0; i < 2; i++) {
    BYTE data[8192];
    DWORD n = fixture(names[i], data, sizeof(data));
    CRYPT_DATA_BLOB b = {n, data};
    HCERTSTORE store = 0;
    const void *ctx = 0;
    DWORD enc = 0, content = 0, fmt = 0;
    check(CryptQueryObject(CERT_QUERY_OBJECT_BLOB, &b,
                           CERT_QUERY_CONTENT_FLAG_CERT,
                           CERT_QUERY_FORMAT_FLAG_BASE64_ENCODED, 0, &enc,
                           &content, &fmt, &store, 0, &ctx) &&
              store && ctx && enc == X509_ASN_ENCODING &&
              content == CERT_QUERY_CONTENT_CERT &&
              fmt == CERT_QUERY_FORMAT_BASE64_ENCODED,
          "PEM/base64 certificate and store outputs");
    if (ctx) {
      PCCERT_CONTEXT c = ctx;
      BOOL equal = c->cbCertEncoded == dern;
      for (DWORD j = 0; equal && j < dern; j++)
        equal = c->pbCertEncoded[j] == der[j];
      check(equal, "PEM/base64 yields exact original DER");
      CertFreeCertificateContext(ctx);
    }
    if (store) {
      PCCERT_CONTEXT c = CertEnumCertificatesInStore(store, 0);
      check(c && c->cbCertEncoded == dern, "output store contains certificate");
      check(!CertEnumCertificatesInStore(store, c),
            "output store contains exactly one certificate");
      CertCloseStore(store, 0);
    }
    SetLastError(0);
    check(!CryptQueryObject(
              CERT_QUERY_OBJECT_BLOB, &b, CERT_QUERY_CONTENT_FLAG_CERT,
              CERT_QUERY_FORMAT_FLAG_BINARY, 0, 0, 0, 0, 0, 0, 0) &&
              GetLastError() == (DWORD)CRYPT_E_NO_MATCH,
          "base64 rejected with binary-only format");
  }
}
static void certificate(const BYTE *der, DWORD n) {
  void *f = factory(L"Windows.Storage.Streams.Buffer", &buffer_iid), *b = 0,
       *a = 0, *c = 0, *c2 = 0;
  BYTE *raw = 0;
  if (!f)
    return;
  check(FN(f, 6, HRESULT(STDMETHODCALLTYPE *)(void *, UINT32, void **))(
            f, n, &b) == S_OK,
        "buffer for DER");
  rel(f);
  if (!b)
    return;
  check(((IUnknown *)b)->lpVtbl->QueryInterface(b, &bytes_iid, &a) == S_OK && a,
        "buffer bytes interface");
  if (a) {
    FN(a, 3, GET)(a, (void **)&raw);
    if (raw)
      for (DWORD i = 0; i < n; i++)
        raw[i] = der[i];
    rel(a);
  }
  FN(b, 8, HRESULT(STDMETHODCALLTYPE *)(void *, UINT32))(b, n);
  f = factory(L"Windows.Security.Cryptography.Certificates.Certificate",
              &cert_iid);
  if (f) {
    check(FN(f, 6, HRESULT(STDMETHODCALLTYPE *)(void *, void *, void **))(
              f, b, &c) == S_OK &&
              c,
          "Certificate from DER");
    rel(f);
  }
  rel(b);
  if (!c)
    return;
  UINT32 len = 0;
  BYTE *serial = 0;
  check(FN(c, 8, ARR)(c, &len, &serial) == S_OK && len == 2 &&
            serial[0] == 0x34 && serial[1] == 0x12,
        "serial number matches DER integer");
  CoTaskMemFree(serial);
  HSTRING subj = 0;
  check(FN(c, 12, GET)(c, (void **)&subj) == S_OK &&
            !lstrcmpW(WindowsGetStringRawBuffer(subj, 0), L"gr-contract.test"),
        "subject matches fixture");
  WindowsDeleteString(subj);
  check(((IUnknown *)c)->lpVtbl->QueryInterface(c, &cert2_iid, &c2) == S_OK &&
            c2,
        "ICertificate2");
  if (c2) {
    void *k = 0;
    check(FN(c2, 7, GET)(c2, &k) == S_OK && k, "KeyUsages projection");
    if (k) {
      for (int i = 0; i < 8; i++) {
        BOOLEAN v = 2;
        BOOL expected = i == 1 || i == 2 || i == 5 || i == 7;
        check(FN(k, 6 + 2 * i, HRESULT(STDMETHODCALLTYPE *)(void *, BOOLEAN *))(
                  k, &v) == S_OK &&
                  v == expected,
              "key usage bit matches independent DER");
      }
      rel(k);
    }
    HSTRING hash = 0;
    check(FN(c2, 10, GET)(c2, (void **)&hash) == S_OK &&
              !lstrcmpW(WindowsGetStringRawBuffer(hash, 0), L"SHA256"),
          "signature hash projection");
    WindowsDeleteString(hash);
    void *san = 0;
    check(FN(c2, 11, GET)(c2, &san) == S_OK && san, "SAN projection");
    if (san) {
      const WCHAR *expected[] = {L"127.0.0.2", L"https://gr-contract.test/",
                                 L"gr-contract.test"};
      for (int k = 0; k < 3; k++) {
        void *view = 0;
        check(FN(san, 7 + k, GET)(san, &view) == S_OK && view,
              "SAN vector projection");
        if (view) {
          UINT32 count = 0;
          HSTRING value = 0;
          check(FN(view, 7, HRESULT(STDMETHODCALLTYPE *)(void *, UINT32 *))(
                    view, &count) == S_OK &&
                    count == 1,
                "SAN vector count");
          check(FN(view, 6,
                   HRESULT(STDMETHODCALLTYPE *)(void *, UINT32, HSTRING *))(
                    view, 0, &value) == S_OK &&
                    !lstrcmpW(WindowsGetStringRawBuffer(value, 0), expected[k]),
                "SAN vector exact DER field");
          WindowsDeleteString(value);
          rel(view);
        }
      }
      rel(san);
    }
    rel(c2);
  }
  void *op = 0;
  check(FN(c, 6, HRESULT(STDMETHODCALLTYPE *)(void *, void *, void **))(
            c, 0, &op) == S_OK &&
            op,
        "Certificate BuildChainAsync");
  if (op) {
    IAsyncInfo *info = 0;
    ((IUnknown *)op)
        ->lpVtbl->QueryInterface(op, &IID_IAsyncInfo, (void **)&info);
    AsyncStatus status = AsyncStatus_Started;
    for (int i = 0; info && i < 500 && status == AsyncStatus_Started; i++) {
      info->lpVtbl->get_Status(info, &status);
      Sleep(10);
    }
    void *chain = 0;
    check(FN(op, 8, GET)(op, &chain) == S_OK && chain,
          "chain operation result");
    rel(chain);
    rel(info);
    rel(op);
  }
  rel(c);
}
static void extensions(void) {
  void *e = activate(
      L"Windows.Security.Cryptography.Certificates.CertificateExtension");
  if (!e)
    return;
  HSTRING oid = hs(L"2.5.29.19"),
          text = hs(L"{critical}{text}ca=true&pathlength=1");
  check(FN(e, 7, STR)(e, oid) == S_OK && FN(e, 10, STR)(e, text) == S_OK,
        "extension encodes basic constraints text");
  BYTE *data = 0;
  UINT32 n = 0;
  const BYTE expected[] = {0x30, 6, 1, 1, 0xff, 2, 1, 1};
  BOOL equal = FN(e, 11, ARR)(e, &n, &data) == S_OK && n == sizeof(expected);
  for (UINT32 i = 0; equal && i < n; i++)
    equal = data[i] == expected[i];
  check(equal, "DER exact independent basic-constraints vector");
  BOOLEAN critical = 0;
  check(FN(e, 8, HRESULT(STDMETHODCALLTYPE *)(void *, BOOLEAN *))(
            e, &critical) == S_OK &&
            critical,
        "critical prefix");
  CoTaskMemFree(data);
  WindowsDeleteString(text);
  text = hs(L"{text}ca=nonsense");
  check(FN(e, 10, STR)(e, text) == E_INVALIDARG,
        "invalid extension input rejected");
  WindowsDeleteString(text);
  WindowsDeleteString(oid);
  rel(e);
}
static const GUID filter4_iid = {
    0x9fe36ccf,
    0x2983,
    0x4893,
    {0x94, 0x1f, 0xeb, 0x51, 0x8c, 0xa8, 0xce, 0xf9}};
static const GUID client_factory = {
    0xc30c4eca, 0xe3fa, 0x4f99, {0xaf, 0xb4, 0x63, 0xcc, 0x65, 0, 0x94, 0x62}};
static const GUID uri_factory = {
    0x44a9796f, 0x723e, 0x4fdf, {0xa2, 0x18, 3, 0x3e, 0x75, 0xb0, 0xc0, 0x84}};
typedef struct {
  const void *vt;
  LONG refs, calls;
  BOOL reject;
} VALIDATOR;
static ULONG STDMETHODCALLTYPE va(VALIDATOR *v) {
  return InterlockedIncrement(&v->refs);
}
static ULONG STDMETHODCALLTYPE vr(VALIDATOR *v) {
  return InterlockedDecrement(&v->refs);
}
static HRESULT STDMETHODCALLTYPE vq(VALIDATOR *v, REFIID i, void **o) {
  if (!o)
    return E_POINTER;
  *o = v;
  va(v);
  return S_OK;
}
static HRESULT STDMETHODCALLTYPE invoke_validation(VALIDATOR *v, void *sender,
                                                   void *args) {
  InterlockedIncrement(&v->calls);
  void *cert = 0;
  check(FN(args, 7, GET)(args, &cert) == S_OK && cert,
        "custom-validation gets server Certificate");
  rel(cert);
  if (v->reject)
    check(FN(args, 11, HRESULT(STDMETHODCALLTYPE *)(void *))(args) == S_OK,
          "explicit Reject branch");
  return S_OK;
}
static const void *vv[] = {vq, va, vr, invoke_validation};
static void custom_validation(void) {
  for (int reject = 0; reject < 2; reject++) {
    void *filter = activate(L"Windows.Web.Http.Filters.HttpBaseProtocolFilter"),
         *f4 = 0, *client = 0, *uri = 0, *op = 0;
    if (!filter)
      continue;
    check(((IUnknown *)filter)
                      ->lpVtbl->QueryInterface(filter, &filter4_iid, &f4) ==
                  S_OK &&
              f4,
          "filter4 validation interface");
    void *f = factory(L"Windows.Web.Http.HttpClient", &client_factory);
    if (f) {
      check(FN(f, 6, HRESULT(STDMETHODCALLTYPE *)(void *, void *, void **))(
                f, filter, &client) == S_OK &&
                client,
            "client with chosen filter");
      rel(f);
    }
    VALIDATOR v = {vv, 1, 0, reject};
    INT64 token = 0;
    if (f4)
      check(FN(f4, 6, HRESULT(STDMETHODCALLTYPE *)(void *, void *, INT64 *))(
                f4, &v, &token) == S_OK,
            "register validation handler");
    f = factory(L"Windows.Foundation.Uri", &uri_factory);
    HSTRING url = hs(L"https://localhost:18443/");
    if (f) {
      FN(f, 6, HRESULT(STDMETHODCALLTYPE *)(void *, HSTRING, void **))(f, url,
                                                                       &uri);
      rel(f);
    }
    WindowsDeleteString(url);
    if (client && uri) {
      check(
          FN(client, 11, HRESULT(STDMETHODCALLTYPE *)(void *, void *, void **))(
              client, uri, &op) == S_OK &&
              op,
          "validation request");
      if (op) {
        IAsyncInfo *info = 0;
        ((IUnknown *)op)
            ->lpVtbl->QueryInterface(op, &IID_IAsyncInfo, (void **)&info);
        AsyncStatus status = AsyncStatus_Started;
        for (int i = 0; info && i < 1000 && status == AsyncStatus_Started;
             i++) {
          info->lpVtbl->get_Status(info, &status);
          Sleep(10);
        }
        HSTRING text = 0;
        HRESULT hr = FN(op, 10, GET)(op, (void **)&text);
        check(v.calls == 1, "validation called exactly once");
        check(reject ? hr == (HRESULT)0x800c000e && status == AsyncStatus_Error
                     : hr == S_OK && status == AsyncStatus_Completed &&
                           !lstrcmpW(WindowsGetStringRawBuffer(text, 0),
                                     L"batch9-tls-ok"),
              "validation acceptance or rejection governs result");
        WindowsDeleteString(text);
        rel(info);
        rel(op);
      }
    }
    if (f4) {
      check(FN(f4, 7, HRESULT(STDMETHODCALLTYPE *)(void *, INT64))(f4, token) ==
                S_OK,
            "unregister validation");
      rel(f4);
    }
    rel(uri);
    rel(client);
    rel(filter);
    check(v.refs == 1, "validation handler reference released");
  }
}
static void offline_chain(const BYTE *der, DWORD n) {
  PCCERT_CONTEXT cert = CertCreateCertificateContext(X509_ASN_ENCODING, der, n);
  HCERTSTORE root = CertOpenSystemStoreW(0, L"ROOT");
  PCCERT_CONTEXT added = 0;
  check(root && CertAddCertificateContextToStore(root, cert,
                                                 CERT_STORE_ADD_ALWAYS, &added),
        "install isolated exact-match root");
  PCCERT_CHAIN_CONTEXT chain = 0;
  CERT_CHAIN_PARA para = {sizeof(para)};
  check(CertGetCertificateChain(0, cert, 0, 0, &para, 0, 0, &chain) && chain,
        "offline root chain");
  if (chain) {
    check(chain->rgpChain[0]->rgpElement[0]->TrustStatus.dwInfoStatus &
              CERT_TRUST_HAS_EXACT_MATCH_ISSUER,
          "root AKI issuer and serial yield exact issuer match");
    CertFreeCertificateChain(chain);
  }
  BYTE leafder[4096];
  DWORD leafn = fixture(L"leaf2.der", leafder, sizeof(leafder));
  PCCERT_CONTEXT leaf =
      CertCreateCertificateContext(X509_ASN_ENCODING, leafder, leafn);
  chain = 0;
  check(CertGetCertificateChain(0, leaf, 0, 0, &para,
                                CERT_CHAIN_REVOCATION_CHECK_END_CERT, 0,
                                &chain) &&
            chain,
        "chain without any revocation URL");
  if (chain) {
    check(chain->TrustStatus.dwErrorStatus & CERT_TRUST_IS_OFFLINE_REVOCATION,
          "missing revocation endpoint is offline");
    SSL_EXTRA_CERT_CHAIN_POLICY_PARA ssl = {sizeof(ssl), AUTHTYPE_SERVER,
                                            SECURITY_FLAG_IGNORE_REVOCATION,
                                            L"leaf.gr-contract.test"};
    CERT_CHAIN_POLICY_PARA policy = {sizeof(policy), 0, &ssl};
    CERT_CHAIN_POLICY_STATUS st = {sizeof(st)};
    check(CertVerifyCertificateChainPolicy(CERT_CHAIN_POLICY_SSL, chain,
                                           &policy, &st) &&
              st.dwError == (DWORD)CRYPT_E_REVOCATION_OFFLINE,
          "SSL IGNORE_REVOCATION preserves offline failure");
    CertFreeCertificateChain(chain);
  }
  if (added)
    CertDeleteCertificateFromStore(added);
  if (root)
    CertCloseStore(root, 0);
  CertFreeCertificateContext(leaf);
  CertFreeCertificateContext(cert);
}
static void wininet_chain(void) {
  BYTE der[4096];
  DWORD n = fixture(L"server.der", der, sizeof(der));
  if (!n)
    return;
  HCERTSTORE roots = CertOpenSystemStoreW(0, L"ROOT");
  PCCERT_CONTEXT added = 0;
  check(roots &&
            CertAddEncodedCertificateToStore(roots, X509_ASN_ENCODING, der, n,
                                             CERT_STORE_ADD_ALWAYS, &added),
        "install TLS fixture root");
  HINTERNET session = InternetOpenW(L"GR certificate",
                                    INTERNET_OPEN_TYPE_DIRECT, 0, 0, 0),
            conn = InternetConnectW(session, L"localhost", 18443, 0, 0,
                                    INTERNET_SERVICE_HTTP, 0, 0),
            req = HttpOpenRequestW(conn, L"GET", L"/", 0, 0, 0,
                                   INTERNET_FLAG_SECURE, 0);
  check(req && HttpSendRequestW(req, 0, 0, 0, 0), "WinINet trusted request");
  PCCERT_CHAIN_CONTEXT chain = 0;
  DWORD size = sizeof(chain);
  check(InternetQueryOptionW(req, INTERNET_OPTION_SERVER_CERT_CHAIN_CONTEXT,
                             &chain, &size) &&
            chain && size == sizeof(chain),
        "WinINet certificate chain pointer width");
  if (chain) {
    check(chain->cChain == 1 && chain->rgpChain[0]->cElement == 1,
          "server chain count");
    PCCERT_CONTEXT cert = chain->rgpChain[0]->rgpElement[0]->pCertContext;
    BOOL equal = cert->cbCertEncoded == n;
    for (DWORD i = 0; equal && i < n; i++)
      equal = cert->pbCertEncoded[i] == der[i];
    check(equal, "WinINet chain DER exact fixture match");
    CertFreeCertificateChain(chain);
  }
  InternetCloseHandle(req);
  InternetCloseHandle(conn);
  InternetCloseHandle(session);
  custom_validation();
  if (added)
    CertDeleteCertificateFromStore(added);
  if (roots)
    CertCloseStore(roots, 0);
}
void mainCRTStartup(void) {
  RoInitialize(RO_INIT_MULTITHREADED);
  BYTE der[8192];
  DWORD n = fixture(L"cert.der", der, sizeof(der));
  if (n) {
    query_cert(der, n);
    encoded_query(der, n);
    certificate(der, n);
    offline_chain(der, n);
  }
  extensions();
  wininet_chain();
  RoUninitialize();
  check(!failures, "BATCH9C CERT CONTRACT REGRESSION PASS");
  ExitProcess(failures ? 1 : 0);
}
