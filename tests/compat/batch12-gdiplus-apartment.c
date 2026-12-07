#include <mime/win32/gdiplus.h>
#include <mime/win32/objbase.h>
#include <mime/win32/objidl.h>
#include <mime/win32/winbase.h>

static const CLSID CLSID_GdiplusPngEncoder =
    {0x557cf406, 0x1a04, 0x11d3, {0x9a, 0x73, 0x00, 0x00, 0xf8, 0x1e, 0xf3, 0x2e}};

static unsigned failures;
static void check(BOOL ok, const char *label)
{
    DWORD n = 0, written;
    while (label[n])
        n++;
    WriteFile(GetStdHandle((DWORD)-11), ok ? "PASS " : "FAIL ", 5, &written, 0);
    WriteFile(GetStdHandle((DWORD)-11), label, n, &written, 0);
    WriteFile(GetStdHandle((DWORD)-11), "\r\n", 2, &written, 0);
    failures += !ok;
}

static PCWSTR dump_path_argument(void)
{
    PCWSTR p = GetCommandLineW();
    while (*p && *p != L' ' && *p != L'\t') {
        if (*p++ == L'"')
            while (*p && *p++ != L'"')
                ;
    }
    while (*p == L' ' || *p == L'\t')
        p++;
    if (!*p)
        return 0;
    if (p[0] == L'"')
        return 0;
    return p;
}

static BOOL encode_and_verify_png(const char *tag, PCWSTR dump_path)
{
    /* 4x4 distinct ARGB pattern to verify pixel accuracy, alpha, and stride. */
    ARGB pixels[16] = {
        0xFFFF0000, 0xFF00FF00, 0xFF0000FF, 0xFFFFFFFF,
        0xFF336699, 0xFFCC9933, 0xFF112233, 0xFF445566,
        0x80FF0000, 0x8000FF00, 0x800000FF, 0x00000000,
        0xFF000000, 0xFF7F7F7F, 0xFFFF00FF, 0xFF00FFFF,
    };
    GpBitmap *bitmap = 0;
    if (GdipCreateBitmapFromScan0(4, 4, 16, PixelFormat32bppARGB, (BYTE *)pixels, &bitmap) != Ok || !bitmap) {
        check(FALSE, tag);
        return FALSE;
    }

    IStream *stream = 0;
    BOOL ok = SUCCEEDED(CreateStreamOnHGlobal(0, TRUE, &stream)) && stream != 0;
    if (ok)
        ok = GdipSaveImageToStream((GpImage *)bitmap, stream, &CLSID_GdiplusPngEncoder, 0) == Ok;

    if (ok) {
        HGLOBAL hg = 0;
        ok = SUCCEEDED(GetHGlobalFromStream(stream, &hg)) && hg != 0;
        if (ok) {
            SIZE_T sz = GlobalSize(hg);
            const BYTE *bytes = (const BYTE *)GlobalLock(hg);
            static const BYTE png_sig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
            if (!bytes || sz < 64) {
                ok = FALSE;
            } else {
                for (int i = 0; i < 8; i++)
                    if (bytes[i] != png_sig[i])
                        ok = FALSE;
                if (ok && dump_path && *dump_path) {
                    HANDLE f = CreateFileW(dump_path, GENERIC_WRITE, 0, 0, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, 0);
                    if (f != INVALID_HANDLE_VALUE) {
                        DWORD written = 0;
                        WriteFile(f, bytes, (DWORD)sz, &written, 0);
                        CloseHandle(f);
                    }
                }
            }
            if (bytes)
                GlobalUnlock(hg);
        }
    }

    /* Decode back from the encoded PNG stream and verify exact 4x4 pixels. */
    if (ok) {
        LARGE_INTEGER zero = {};
        ok = SUCCEEDED(stream->lpVtbl->Seek(stream, zero, STREAM_SEEK_SET, 0));
    }
    GpBitmap *decoded = 0;
    if (ok)
        ok = GdipCreateBitmapFromStream(stream, &decoded) == Ok && decoded != 0;
    if (ok) {
        UINT w = 0, h = 0;
        ok = GdipGetImageWidth((GpImage *)decoded, &w) == Ok &&
             GdipGetImageHeight((GpImage *)decoded, &h) == Ok &&
             w == 4 && h == 4;
        for (INT y = 0; ok && y < 4; y++) {
            for (INT x = 0; ok && x < 4; x++) {
                ARGB got = 0;
                if (GdipBitmapGetPixel(decoded, x, y, &got) != Ok || got != pixels[y * 4 + x])
                    ok = FALSE;
            }
        }
    }

    if (decoded)
        GdipDisposeImage((GpImage *)decoded);
    if (stream)
        stream->lpVtbl->Release(stream);
    GdipDisposeImage((GpImage *)bitmap);
    check(ok, tag);
    return ok;
}

typedef struct THREAD_PARAM {
    DWORD coinit;
    BOOL ok;
} THREAD_PARAM;

static DWORD WINAPI apartment_worker(void *arg)
{
    THREAD_PARAM *p = (THREAD_PARAM *)arg;
    HRESULT hr = CoInitializeEx(0, p->coinit);
    if (hr != S_OK) {
        p->ok = FALSE;
        return 1;
    }
    p->ok = encode_and_verify_png(
        p->coinit == COINIT_APARTMENTTHREADED
            ? "pre-initialized STA thread PNG encode and pixel readback"
            : "pre-initialized MTA thread PNG encode and pixel readback",
        0);
    /* Verify apartment mode was not changed: opposite mode must return RPC_E_CHANGED_MODE. */
    DWORD opposite = p->coinit == COINIT_APARTMENTTHREADED ? COINIT_MULTITHREADED : COINIT_APARTMENTTHREADED;
    HRESULT opp = CoInitializeEx(0, opposite);
    if (opp != (HRESULT)0x80010106)
        p->ok = FALSE;
    CoUninitialize();
    return 0;
}

void mainCRTStartup(void)
{
    PCWSTR dump_path = dump_path_argument();
    GdiplusStartupInput input = {1};
    ULONG_PTR token = 0;
    check(GdiplusStartup(&token, &input, 0) == Ok && token, "GDI+ startup");

    /* 1. Uninitialized thread: encode + decode round-trip, then select STA cleanly. */
    encode_and_verify_png("uninitialized thread GDI+ WIC PNG encode and 4x4 pixel readback", dump_path);

    HRESULT apartment = CoInitializeEx(0, COINIT_APARTMENTTHREADED);
    check(apartment == S_OK || apartment == S_FALSE,
          "GDI+ WIC use leaves an uninitialized caller free to select STA");
    if (SUCCEEDED(apartment))
        CoUninitialize();

    /* 2. Pre-initialized STA worker thread. */
    THREAD_PARAM sta = {COINIT_APARTMENTTHREADED, FALSE};
    HANDLE t1 = CreateThread(0, 0, apartment_worker, &sta, 0, 0);
    check(t1 != 0 && WaitForSingleObject(t1, 15000) == WAIT_OBJECT_0 && sta.ok,
          "STA worker thread preserves apartment across GDI+ PNG encode/decode");
    if (t1)
        CloseHandle(t1);

    /* 3. Pre-initialized MTA worker thread. */
    THREAD_PARAM mta = {COINIT_MULTITHREADED, FALSE};
    HANDLE t2 = CreateThread(0, 0, apartment_worker, &mta, 0, 0);
    check(t2 != 0 && WaitForSingleObject(t2, 15000) == WAIT_OBJECT_0 && mta.ok,
          "MTA worker thread preserves apartment across GDI+ PNG encode/decode");
    if (t2)
        CloseHandle(t2);

    GdiplusShutdown(token);
    check(!failures, "BATCH12 GDI+ APARTMENT REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
