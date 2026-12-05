/* Explicit 11.0 SRVs must survive widening to DESC1, including NumCubes.
 * Run headless: the 2x1 target and its staging copy never go to a swap chain. */
#include <mime/win32/d3d11.h>
#include <mime/win32/d3dcompiler.h>

static const char vs_source[] =
    "float4 main(uint id : SV_VertexID) : SV_Position {"
    "  return float4(id == 1 ? 3.0 : -1.0, id == 2 ? -3.0 : 1.0, 0.0, 1.0); }";
static const char ps_cube[] =
    "TextureCubeArray<float4> tex : register(t0); SamplerState samp : register(s0);"
    "float4 main(float4 p : SV_Position) : SV_Target {"
    "  return tex.SampleLevel(samp, float4(1.0, 0.0, 0.0, floor(p.x)), 0.0); }";
static const char ps_2d[] =
    "Texture2D<float4> tex : register(t0); SamplerState samp : register(s0);"
    "float4 main() : SV_Target { return tex.SampleLevel(samp, float2(0.5, 0.5), 0.0); }";

static ID3D11Device *dev;
static ID3D11DeviceContext *ctx;
static ID3D11Texture2D *target, *staging;
static ID3D11RenderTargetView *rtv;
static const DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM;
static const char *phase = "setup";
int _fltused;

static void out(const char *text)
{
    DWORD written;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), text, lstrlenA(text), &written, nullptr);
}

static void require(BOOL ok, const char *what, HRESULT hr)
{
    if (!ok) {
        char line[200];
        _snprintf(line, sizeof(line), "FAIL %s: %s (hr=%08x)\r\n", phase, what, (UINT)hr);
        out(line);
        ExitProcess(1);
    }
}

#define CREATE(call, obj) do { HRESULT hr_ = (call); require(SUCCEEDED(hr_) && (obj), #obj, hr_); } while (0)

static ID3DBlob *compile(const char *source, const char *profile)
{
    ID3DBlob *blob = nullptr, *errors = nullptr;
    HRESULT hr = D3DCompile(source, lstrlenA(source), "batch7c", nullptr, nullptr, "main", profile, 0, 0, &blob,
                            &errors);
    if (errors) {
        out(errors->lpVtbl->GetBufferPointer(errors));
        errors->lpVtbl->Release(errors);
    }
    require(SUCCEEDED(hr) && blob, profile, hr);
    return blob;
}

static ID3D11Texture2D *texture(D3D11_TEXTURE2D_DESC desc, const D3D11_SUBRESOURCE_DATA *data)
{
    ID3D11Texture2D *tex = nullptr;
    CREATE(dev->lpVtbl->CreateTexture2D(dev, &desc, data, &tex), tex);
    return tex;
}

static void setup(void)
{
    D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
    CREATE(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, &level, 1, D3D11_SDK_VERSION,
                             &dev, nullptr, &ctx), dev && ctx);
    D3D11_TEXTURE2D_DESC desc = {.Width = 2, .Height = 1, .MipLevels = 1, .ArraySize = 1, .Format = format,
                                 .SampleDesc.Count = 1, .BindFlags = D3D11_BIND_RENDER_TARGET};
    target = texture(desc, nullptr);
    CREATE(dev->lpVtbl->CreateRenderTargetView(dev, (ID3D11Resource *)target, nullptr, &rtv), rtv);
    desc.BindFlags = 0;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    staging = texture(desc, nullptr);

    ID3DBlob *blob = compile(vs_source, "vs_5_0");
    ID3D11VertexShader *vs = nullptr;
    CREATE(dev->lpVtbl->CreateVertexShader(dev, blob->lpVtbl->GetBufferPointer(blob), blob->lpVtbl->GetBufferSize(blob),
                                           nullptr, &vs), vs);
    blob->lpVtbl->Release(blob);
    ctx->lpVtbl->VSSetShader(ctx, vs, nullptr, 0);
    vs->lpVtbl->Release(vs);
    ctx->lpVtbl->IASetPrimitiveTopology(ctx, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    D3D11_VIEWPORT vp = {.Width = 2, .Height = 1, .MaxDepth = 1};
    ctx->lpVtbl->RSSetViewports(ctx, 1, &vp);

    D3D11_SAMPLER_DESC sd = {.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT, .AddressU = D3D11_TEXTURE_ADDRESS_CLAMP,
                             .AddressV = D3D11_TEXTURE_ADDRESS_CLAMP, .AddressW = D3D11_TEXTURE_ADDRESS_CLAMP,
                             .MaxAnisotropy = 1, .ComparisonFunc = D3D11_COMPARISON_NEVER, .MaxLOD = D3D11_FLOAT32_MAX};
    ID3D11SamplerState *samp = nullptr;
    CREATE(dev->lpVtbl->CreateSamplerState(dev, &sd, &samp), samp);
    ctx->lpVtbl->PSSetSamplers(ctx, 0, 1, &samp);
    samp->lpVtbl->Release(samp);
}

static BOOL cube_fields(D3D11_TEXCUBE_ARRAY_SRV desc)
{
    return desc.MostDetailedMip == 0 && desc.MipLevels == 1 && desc.First2DArrayFace == 6 && desc.NumCubes == 2;
}

static void round_trip(ID3D11ShaderResourceView *view, BOOL cube)
{
    D3D11_SHADER_RESOURCE_VIEW_DESC d;
    D3D11_SHADER_RESOURCE_VIEW_DESC1 d1;
    D3D11_SRV_DIMENSION dim = cube ? D3D11_SRV_DIMENSION_TEXTURECUBEARRAY : D3D11_SRV_DIMENSION_TEXTURE2D;
    view->lpVtbl->GetDesc(view, &d);
    require(d.Format == format && d.ViewDimension == dim &&
                (cube ? cube_fields(d.TextureCubeArray) : d.Texture2D.MostDetailedMip == 1 && d.Texture2D.MipLevels == 1),
            "GetDesc", E_FAIL);
    ID3D11ShaderResourceView1 *view1 = nullptr;
    CREATE(view->lpVtbl->QueryInterface(view, &IID_ID3D11ShaderResourceView1, (void **)&view1), view1);
    view1->lpVtbl->GetDesc1(view1, &d1);
    require(d1.Format == format && d1.ViewDimension == dim &&
                (cube ? cube_fields(d1.TextureCubeArray) : d1.Texture2D.MostDetailedMip == 1 &&
                                                           d1.Texture2D.MipLevels == 1 && d1.Texture2D.PlaneSlice == 0),
            "GetDesc1", E_FAIL);
    view1->lpVtbl->Release(view1);
}

static void draw_read(ID3D11ShaderResourceView *view, const char *source, UINT left, UINT right)
{
    ID3DBlob *blob = compile(source, "ps_5_0");
    ID3D11PixelShader *ps = nullptr;
    CREATE(dev->lpVtbl->CreatePixelShader(dev, blob->lpVtbl->GetBufferPointer(blob), blob->lpVtbl->GetBufferSize(blob),
                                          nullptr, &ps), ps);
    blob->lpVtbl->Release(blob);
    ctx->lpVtbl->PSSetShader(ctx, ps, nullptr, 0);
    ps->lpVtbl->Release(ps);
    ctx->lpVtbl->PSSetShaderResources(ctx, 0, 1, &view);

    enum { rounds = 16 };
    LARGE_INTEGER start = {}, end, hz;
    require(QueryPerformanceFrequency(&hz) && hz.QuadPart > 0, "QPC frequency", E_FAIL);
    char line[192];
    for (UINT i = 0; i <= rounds; i++) {
        if (i == 1) /* exclude shader/pipeline warmup */
            QueryPerformanceCounter(&start);
        const FLOAT clear[4] = {0, 0, 0, 0}; /* impossible for either input */
        ctx->lpVtbl->OMSetRenderTargets(ctx, 1, &rtv, nullptr);
        ctx->lpVtbl->ClearRenderTargetView(ctx, rtv, clear);
        ctx->lpVtbl->Draw(ctx, 3, 0);
        ctx->lpVtbl->OMSetRenderTargets(ctx, 0, nullptr, nullptr);
        ctx->lpVtbl->CopyResource(ctx, (ID3D11Resource *)staging, (ID3D11Resource *)target);
        D3D11_MAPPED_SUBRESOURCE m = {};
        HRESULT hr = ctx->lpVtbl->Map(ctx, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &m);
        require(SUCCEEDED(hr) && m.pData && m.RowPitch >= 2 * sizeof(UINT), "Map staging pixels", hr);
        const UINT *row = m.pData;
        UINT a = row[0], b = row[1];
        ctx->lpVtbl->Unmap(ctx, (ID3D11Resource *)staging, 0);
        if (a != left || b != right) {
            _snprintf(line, sizeof(line), "FAIL %s draw %u: pixels %08x %08x, expected %08x %08x\r\n", phase, i, a, b, left, right);
            out(line);
            ExitProcess(1);
        }
    }
    QueryPerformanceCounter(&end);
    _snprintf(line, sizeof(line), "PASS %s GetDesc/GetDesc1, pixels %08x %08x; %u draw/read pairs, ticks=%u hz=%u\r\n",
              phase, left, right, (UINT)rounds, (UINT)(end.QuadPart - start.QuadPart), (UINT)hz.QuadPart);
    out(line);
}

static void test_view(BOOL cube)
{
    phase = cube ? "cube array" : "2D control";
    D3D11_TEXTURE2D_DESC td = {.Width = cube ? 1u : 2u, .Height = cube ? 1u : 2u, .MipLevels = cube ? 1u : 2u,
                               .ArraySize = cube ? 18u : 1u, .Format = format, .SampleDesc.Count = 1,
                               .Usage = D3D11_USAGE_IMMUTABLE, .BindFlags = D3D11_BIND_SHADER_RESOURCE,
                               .MiscFlags = cube ? D3D11_RESOURCE_MISC_TEXTURECUBE : 0};
    UINT faces[18];
    static const UINT mip0[4] = {0xff0000ff, 0xff0000ff, 0xff0000ff, 0xff0000ff}, mip1 = 0xff40b020;
    D3D11_SUBRESOURCE_DATA data[18];
    D3D11_SHADER_RESOURCE_VIEW_DESC desc = {.Format = format};
    if (cube) {
        for (UINT i = 0; i < 18; i++) {
            /* Unique RGBA per face. Skip the first cube; the visible +X faces are layers 6 and 12. */
            faces[i] = 0xff102030 + i * 0x030507;
            data[i] = (D3D11_SUBRESOURCE_DATA){&faces[i], 4, 4};
        }
        desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBEARRAY;
        desc.TextureCubeArray = (D3D11_TEXCUBE_ARRAY_SRV){.MipLevels = 1, .First2DArrayFace = 6, .NumCubes = 2};
    } else {
        data[0] = (D3D11_SUBRESOURCE_DATA){mip0, 8, 16};
        data[1] = (D3D11_SUBRESOURCE_DATA){&mip1, 4, 4};
        desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        desc.Texture2D = (D3D11_TEX2D_SRV){.MostDetailedMip = 1, .MipLevels = 1};
    }
    ID3D11Texture2D *tex = texture(td, data);
    ID3D11ShaderResourceView *view = nullptr;
    /* Deliberately NOT CreateShaderResourceView1 or a NULL/default descriptor. */
    HRESULT hr = dev->lpVtbl->CreateShaderResourceView(dev, (ID3D11Resource *)tex, &desc, &view);
    require(SUCCEEDED(hr) && view, "CreateShaderResourceView(legacy explicit DESC)", hr);
    round_trip(view, cube);
    draw_read(view, cube ? ps_cube : ps_2d, cube ? faces[6] : mip1, cube ? faces[12] : mip1);
    view->lpVtbl->Release(view);
    tex->lpVtbl->Release(tex);
}

void mainCRTStartup(void)
{
    setup();
    test_view(FALSE); /* must pass independently on the unfixed implementation */
    test_view(TRUE);
    ctx->lpVtbl->ClearState(ctx);
    rtv->lpVtbl->Release(rtv);
    staging->lpVtbl->Release(staging);
    target->lpVtbl->Release(target);
    ctx->lpVtbl->Release(ctx);
    dev->lpVtbl->Release(dev);
    out("REGRESSION PASS batch7c-cube\r\n");
    ExitProcess(0);
}
