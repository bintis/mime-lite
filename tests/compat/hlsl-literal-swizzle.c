#include <mime/win32/d3dcompiler.h>

static BOOL compile(const char *source)
{
    ID3DBlob *code = nullptr;
    ID3DBlob *errors = nullptr;
    HRESULT hr = D3DCompile2(source, lstrlenA(source), "literal-swizzle", nullptr, nullptr, "main", "ps_5_0",
                             D3DCOMPILE_PACK_MATRIX_ROW_MAJOR | D3DCOMPILE_ALL_RESOURCES_BOUND, 0, 0, nullptr, 0,
                             &code, &errors);
    BOOL ok = SUCCEEDED(hr) && code && code->lpVtbl->GetBufferSize(code) > 4;
    if (ok) {
        const char *bytes = code->lpVtbl->GetBufferPointer(code);
        ok = bytes[0] == 'D' && bytes[1] == 'X' && bytes[2] == 'B' && bytes[3] == 'C';
    }
    DWORD written;
    if (!ok && errors)
        WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), errors->lpVtbl->GetBufferPointer(errors),
                  (DWORD)errors->lpVtbl->GetBufferSize(errors), &written, nullptr);
    if (errors)
        errors->lpVtbl->Release(errors);
    if (code)
        code->lpVtbl->Release(code);
    return ok;
}

void mainCRTStartup(void)
{
    static const char shader[] =
        "float4 main(float4 color : COLOR) : SV_TARGET {\n"
        "    float3 a = 1.0f.xxx;\n"
        "    float2 b = .25.rr;\n"
        "    float2 c = 1e-2.xx;\n"
        "    uint2 d = 0x10u.rr;\n"
        "    return color * float4(a + float3(b + c, d.x), a.z);\n"
        "}\n";
    BOOL ok = compile(shader);
    const char *result = ok ? "REGRESSION PASS hlsl-literal-swizzle\r\n" : "REGRESSION FAIL hlsl-literal-swizzle\r\n";
    DWORD written;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), result, lstrlenA(result), &written, nullptr);
    ExitProcess(ok ? 0 : 1);
}
