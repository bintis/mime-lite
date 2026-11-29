/* Ephemeral Microsoft RSA/AES CSP keys only; no key containers, files or key dumps. */
#include <mime/win32/wincrypt.h>

/* Legacy CSP declarations not yet provided by the local wincrypt header. */
typedef ULONG_PTR HCRYPTPROV;
__declspec(dllimport) BOOL WINAPI CryptAcquireContextW(HCRYPTPROV *, LPCWSTR, LPCWSTR, DWORD, DWORD);
__declspec(dllimport) BOOL WINAPI CryptReleaseContext(HCRYPTPROV, DWORD);
__declspec(dllimport) BOOL WINAPI CryptGenKey(HCRYPTPROV, ALG_ID, DWORD, HCRYPTKEY *);
__declspec(dllimport) BOOL WINAPI CryptExportKey(HCRYPTKEY, HCRYPTKEY, DWORD, DWORD, BYTE *, DWORD *);
__declspec(dllimport) BOOL WINAPI CryptImportKey(HCRYPTPROV, const BYTE *, DWORD, HCRYPTKEY, DWORD, HCRYPTKEY *);
__declspec(dllimport) BOOL WINAPI CryptEncrypt(HCRYPTKEY, HCRYPTHASH, BOOL, DWORD, BYTE *, DWORD *, DWORD);
__declspec(dllimport) BOOL WINAPI CryptDestroyKey(HCRYPTKEY);

#define PROV_RSA_AES 24
#define CRYPT_VERIFYCONTEXT 0xf0000000u
#define CALG_AES_128 0x660e
#define SIMPLEBLOB 1
#define PLAINTEXTKEYBLOB 8
#define RSA_BITS 2048u

/* SIMPLEBLOB, version 2: session algorithm, exchange algorithm, RSA ciphertext. */
struct simple_blob {
    BLOBHEADER header;
    ALG_ID exchange_algorithm;
    BYTE ciphertext[RSA_BITS / 8];
};
static_assert(sizeof(struct simple_blob) == 12 + RSA_BITS / 8);
static unsigned failures;

static void out(const char *s)
{
    DWORD len = 0, written;
    while (s[len]) ++len;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, len, &written, 0);
}

static BOOL check(BOOL pass, const char *label, DWORD error)
{
    out(pass ? "PASS " : "FAIL ");
    out(label);
    if (!pass) {
        char hex[] = " (error=0x00000000)";
        for (unsigned i = 0; i < 8; ++i)
            hex[17 - i] = "0123456789abcdef"[(error >> (4 * i)) & 15];
        out(hex);
        ++failures;
    }
    out("\r\n");
    return pass;
}

/* Fetch LastError before reporting; its value is meaningful only on API failure. */
static BOOL call_ok(BOOL ok, const char *label)
{
    return check(ok, label, ok ? 0 : GetLastError());
}

static void positive(HCRYPTPROV prov, HCRYPTKEY session, HCRYPTKEY pub, HCRYPTKEY pair)
{
    static struct simple_blob blob;
    DWORD needed = 0, size = sizeof(blob);
    BOOL ok = CryptExportKey(session, pub, SIMPLEBLOB, 0, NULL, &needed);
    if (call_ok(ok, "wrapped size query"))
        check(needed == sizeof(blob), "wrapped size matches RSA modulus and header", 0);
    /* Independent of the query: an unsupported size-only path must not mask the write result. */
    if (!call_ok(CryptExportKey(session, pub, SIMPLEBLOB, 0, (BYTE *)&blob, &size), "wrapped export"))
        return;
    if (!check(size == sizeof(blob) && blob.header.bType == SIMPLEBLOB &&
               blob.header.bVersion == CUR_BLOB_VERSION && blob.header.reserved == 0 &&
               blob.header.aiKeyAlg == CALG_AES_128 && blob.exchange_algorithm == CALG_RSA_KEYX,
               "SIMPLEBLOB header and length", 0))
        return;

    /* A success code and plausible header do not prove the session key was wrapped. */
    HCRYPTKEY recovered = 0;
    if (!call_ok(CryptImportKey(prov, (BYTE *)&blob, size, pair, 0, &recovered), "unwrap generated session key"))
        return;
    BYTE a[32] = {1, 2, 3}, b[32] = {1, 2, 3};
    DWORD na = 3, nb = 3;
    if (call_ok(CryptEncrypt(session, 0, TRUE, 0, a, &na, sizeof(a)), "encrypt with original key") &&
        call_ok(CryptEncrypt(recovered, 0, TRUE, 0, b, &nb, sizeof(b)), "encrypt with recovered key")) {
        BOOL equal = na == 16 && nb == na;
        for (DWORD i = 0; equal && i < na; ++i) equal = a[i] == b[i];
        check(equal, "original and recovered keys encrypt the same message identically", 0);
    }
    CryptDestroyKey(recovered);
}

static void denied(HCRYPTKEY key, HCRYPTKEY wrap, DWORD type, const char *label)
{
    BYTE buffer[sizeof(struct simple_blob)];
    DWORD size = sizeof(buffer);
    SetLastError(0);
    BOOL ok = CryptExportKey(key, wrap, type, 0, buffer, &size);
    DWORD error = ok ? 0 : GetLastError();
    check(!ok && error == (DWORD)NTE_BAD_KEY_STATE, label, error);
}

void mainCRTStartup(void)
{
    HCRYPTPROV prov = 0;
    HCRYPTKEY pair = 0, pub = 0, session = 0, locked = 0;
    BYTE public_blob[sizeof(BLOBHEADER) + sizeof(RSAPUBKEY) + RSA_BITS / 8];
    DWORD size = sizeof(public_blob);
    if (!call_ok(CryptAcquireContextW(&prov, NULL, L"Microsoft Enhanced RSA and AES Cryptographic Provider",
                                      PROV_RSA_AES, CRYPT_VERIFYCONTEXT), "ephemeral provider") ||
        !call_ok(CryptGenKey(prov, AT_KEYEXCHANGE, RSA_BITS << 16, &pair), "generate RSA exchange key") ||
        !call_ok(CryptExportKey(pair, 0, PUBLICKEYBLOB, 0, public_blob, &size), "export public portion only") ||
        !check(size == sizeof(public_blob), "RSA public blob length", 0) ||
        !call_ok(CryptImportKey(prov, public_blob, size, 0, 0, &pub), "import public wrapping key") ||
        !call_ok(CryptGenKey(prov, CALG_AES_128, CRYPT_EXPORTABLE, &session), "generate exportable AES key") ||
        !call_ok(CryptGenKey(prov, CALG_AES_128, 0, &locked), "generate non-exportable AES key"))
        goto done;
    positive(prov, session, pub, pair);
    denied(locked, 0, PLAINTEXTKEYBLOB, "non-exportable plaintext: deny with NTE_BAD_KEY_STATE");
    denied(locked, pub, SIMPLEBLOB, "non-exportable wrapped: deny with NTE_BAD_KEY_STATE");
done:
    if (locked) CryptDestroyKey(locked);
    if (session) CryptDestroyKey(session);
    if (pub) CryptDestroyKey(pub);
    if (pair) CryptDestroyKey(pair);
    if (prov) CryptReleaseContext(prov, 0);
    out(failures ? "REGRESSION FAIL\r\n" : "REGRESSION PASS\r\n");
    ExitProcess(failures != 0);
}
