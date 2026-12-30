// SPDX-License-Identifier: GPL-2.0
//
// layertest: a draw into the slices of a volume or array target, the slice
// picked by a geometry shader that does nothing else (SV_RenderTargetArrayIndex).
// Unreal Engine 4 writes its colour grading table this way, so a driver that
// drops such draws shows a black scene.
//
//   layertest.exe hw | warp | <software DLL>
//
// hw: the adapter whose description names the Mali. warp: WARP. Anything
// else is loaded as a D3D_DRIVER_TYPE_SOFTWARE DLL (libgallium_d3d10.dll).
//
// Steps (one PASS / FAIL line each):
//   1  the shaders and the pass-through geometry shader are created
//   2  DrawInstanced into a volume: each instance lands in its own slice,
//      the other slices keep their colour
//   3  DrawIndexedInstanced into a 2D array, the same
//   4  GSSetShader(NULL), a plain draw: slice 0 again, the others untouched
// Exit code: the number of FAIL lines. "done" is the last line printed.
//
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <d3dcompiler.h>
#include <stdio.h>
#include <stdlib.h>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "d3dcompiler.lib")
#pragma comment(lib, "dxgi.lib")

#define SIZE 16
#define SLICES 8
#define FIRST 2
#define INSTANCES 4
#define GREY 0x404040u

static const char kHlsl[] =
    "cbuffer C : register(b0) { uint first; uint3 pad; };\n"
    "struct V { float4 p : SV_Position; float4 c : COLOR; uint layer : LAYER; };\n"
    "struct G { float4 p : SV_Position; float4 c : COLOR; uint layer : SV_RenderTargetArrayIndex; };\n"
    "V vs(float2 p : POSITION, uint id : SV_InstanceID) {\n"
    "  V o; o.p = float4(p, 0, 1); o.layer = id + first;\n"
    "  o.c = float4((o.layer + 1) * 30 / 255.0, 0, 1, 1); return o; }\n"
    "[maxvertexcount(3)] void gs(triangle V i[3], inout TriangleStream<G> s) {\n"
    "  G o;\n"
    "  o.p = i[0].p; o.c = i[0].c; o.layer = i[0].layer; s.Append(o);\n"
    "  o.p = i[1].p; o.c = i[1].c; o.layer = i[1].layer; s.Append(o);\n"
    "  o.p = i[2].p; o.c = i[2].c; o.layer = i[2].layer; s.Append(o); }\n"
    "float4 ps(float4 p : SV_Position, float4 c : COLOR) : SV_Target { return c; }\n";

static int g_fail;
static ID3D11Device *dev;
static ID3D11DeviceContext *ctx;

static void line(bool ok, const char *step, const char *detail)
{
    printf("%-5s %-40s %s\n", ok ? "PASS" : "FAIL", step, detail);
    if (!ok)
        g_fail++;
}

static ID3DBlob *compile(const char *entry, const char *target)
{
    ID3DBlob *code = nullptr, *err = nullptr;
    HRESULT hr = D3DCompile(kHlsl, sizeof(kHlsl) - 1, "layertest", nullptr, nullptr, entry, target, 0, 0,
                            &code, &err);
    if (FAILED(hr)) {
        printf("FAIL compile %s: 0x%08lx %s\n", entry, (unsigned long)hr,
               err ? (const char *)err->GetBufferPointer() : "");
        exit(100);
    }
    return code;
}

/* The colour the instance for slice s draws, as 0xBBGGRR. */
static unsigned colour(int s)
{
    return 0xff0000u | (unsigned)((s + 1) * 30);
}

static bool near_(unsigned got, unsigned want)
{
    for (int c = 0; c < 3; c++) {
        int g = (got >> (8 * c)) & 0xff, w = (want >> (8 * c)) & 0xff;
        if (abs(g - w) > 2)
            return false;
    }
    return true;
}

/* The pixel in the middle of every slice: volume = slices of a 3D texture,
 * else the elements of a 2D array.  want[s] per slice. */
static void check(const char *step, ID3D11Resource *tex, ID3D11Resource *stage, bool volume,
                  const unsigned *want)
{
    char detail[200] = "all slices as expected";
    bool ok = true;

    ctx->CopyResource(stage, tex);
    for (int s = 0; s < SLICES && ok; s++) {
        D3D11_MAPPED_SUBRESOURCE m;
        if (FAILED(ctx->Map(stage, volume ? 0 : s, D3D11_MAP_READ, 0, &m))) {
            line(false, step, "Map failed");
            return;
        }
        const char *base = (const char *)m.pData + (volume ? (size_t)s * m.DepthPitch : 0);
        unsigned got = *(const unsigned *)(base + (SIZE / 2) * m.RowPitch + (SIZE / 2) * 4) & 0xffffff;
        ctx->Unmap(stage, volume ? 0 : s);
        if (!near_(got, want[s])) {
            ok = false;
            snprintf(detail, sizeof detail, "slice %d is 0x%06x, want 0x%06x", s, got, want[s]);
        }
    }
    line(ok, step, detail);
}

int main(int argc, char **argv)
{
    const char *mode = argc > 1 ? argv[1] : "hw";
    bool hw = _stricmp(mode, "hw") == 0, warp = _stricmp(mode, "warp") == 0;
    D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_10_0, got;
    HRESULT hr;

    setvbuf(stdout, nullptr, _IONBF, 0);
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);

    if (hw) {
        IDXGIFactory1 *fac = nullptr;
        IDXGIAdapter1 *pick = nullptr, *a = nullptr;
        if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void **)&fac))) {
            printf("FAIL CreateDXGIFactory1\n");
            return 100;
        }
        for (UINT i = 0; fac->EnumAdapters1(i, &a) == S_OK; i++) {
            DXGI_ADAPTER_DESC1 d;
            a->GetDesc1(&d);
            if (!pick && wcsstr(d.Description, L"Mali"))
                pick = a;
            else
                a->Release();
        }
        if (!pick) {
            printf("FAIL no adapter named Mali\n");
            return 100;
        }
        hr = D3D11CreateDevice(pick, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, &fl, 1, D3D11_SDK_VERSION, &dev,
                               &got, &ctx);
    } else if (warp) {
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, &fl, 1, D3D11_SDK_VERSION, &dev,
                               &got, &ctx);
    } else {
        HMODULE sw = LoadLibraryA(mode);
        if (!sw) {
            printf("FAIL LoadLibrary(%s): %lu\n", mode, GetLastError());
            return 100;
        }
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_SOFTWARE, sw, 0, &fl, 1, D3D11_SDK_VERSION, &dev,
                               &got, &ctx);
    }
    if (FAILED(hr)) {
        printf("FAIL D3D11CreateDevice (%s): hr=0x%08lx\n", mode, (unsigned long)hr);
        return 100;
    }
    printf("device created (%s), feature level 0x%x\n", mode, got);

    ID3DBlob *vsb = compile("vs", "vs_4_0"), *gsb = compile("gs", "gs_4_0"), *psb = compile("ps", "ps_4_0");
    ID3D11VertexShader *vs = nullptr;
    ID3D11GeometryShader *gs = nullptr;
    ID3D11PixelShader *ps = nullptr;
    HRESULT hv = dev->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &vs);
    HRESULT hg = dev->CreateGeometryShader(gsb->GetBufferPointer(), gsb->GetBufferSize(), nullptr, &gs);
    HRESULT hp = dev->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &ps);
    bool made = SUCCEEDED(hv) && SUCCEEDED(hg) && SUCCEEDED(hp);
    line(made, "1 create shaders", made ? "ok" : "a create failed");
    if (!made) {
        printf("done, %d FAIL\n", g_fail);
        return g_fail;
    }

    const D3D11_INPUT_ELEMENT_DESC el = {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0,
                                         D3D11_INPUT_PER_VERTEX_DATA, 0};
    ID3D11InputLayout *il = nullptr;
    const float quad[8] = {-1, -1, -1, 1, 1, -1, 1, 1};
    const unsigned short index[4] = {0, 1, 2, 3};
    const unsigned first[4] = {FIRST, 0, 0, 0};
    D3D11_BUFFER_DESC bd = {};
    D3D11_SUBRESOURCE_DATA init = {};
    ID3D11Buffer *vb = nullptr, *ib = nullptr, *cb = nullptr;
    bd.Usage = D3D11_USAGE_DEFAULT;
    bd.ByteWidth = sizeof quad;
    bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    init.pSysMem = quad;
    HRESULT h1 = dev->CreateBuffer(&bd, &init, &vb);
    bd.ByteWidth = sizeof index;
    bd.BindFlags = D3D11_BIND_INDEX_BUFFER;
    init.pSysMem = index;
    HRESULT h2 = dev->CreateBuffer(&bd, &init, &ib);
    bd.ByteWidth = sizeof first;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    init.pSysMem = first;
    HRESULT h3 = dev->CreateBuffer(&bd, &init, &cb);
    HRESULT h4 = dev->CreateInputLayout(&el, 1, vsb->GetBufferPointer(), vsb->GetBufferSize(), &il);
    if (FAILED(h1) || FAILED(h2) || FAILED(h3) || FAILED(h4)) {
        printf("FAIL buffers or input layout\n");
        return 100;
    }

    /* The volume and the array, each with one view of all its slices. */
    D3D11_TEXTURE3D_DESC vd = {};
    vd.Width = vd.Height = SIZE;
    vd.Depth = SLICES;
    vd.MipLevels = 1;
    vd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    vd.BindFlags = D3D11_BIND_RENDER_TARGET;
    ID3D11Texture3D *vol = nullptr, *volStage = nullptr;
    ID3D11RenderTargetView *volView = nullptr;
    h1 = dev->CreateTexture3D(&vd, nullptr, &vol);
    vd.Usage = D3D11_USAGE_STAGING;
    vd.BindFlags = 0;
    vd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    h2 = dev->CreateTexture3D(&vd, nullptr, &volStage);
    h3 = FAILED(h1) ? h1 : dev->CreateRenderTargetView(vol, nullptr, &volView);

    D3D11_TEXTURE2D_DESC ad = {};
    ad.Width = ad.Height = SIZE;
    ad.MipLevels = 1;
    ad.ArraySize = SLICES;
    ad.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    ad.SampleDesc.Count = 1;
    ad.BindFlags = D3D11_BIND_RENDER_TARGET;
    ID3D11Texture2D *arr = nullptr, *arrStage = nullptr;
    ID3D11RenderTargetView *arrView = nullptr;
    h4 = dev->CreateTexture2D(&ad, nullptr, &arr);
    ad.Usage = D3D11_USAGE_STAGING;
    ad.BindFlags = 0;
    ad.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    HRESULT h5 = dev->CreateTexture2D(&ad, nullptr, &arrStage);
    HRESULT h6 = FAILED(h4) ? h4 : dev->CreateRenderTargetView(arr, nullptr, &arrView);
    if (FAILED(h2) || FAILED(h3) || FAILED(h5) || FAILED(h6)) {
        printf("FAIL textures or views\n");
        return 100;
    }

    const float grey[4] = {0.25f, 0.25f, 0.25f, 1};
    D3D11_VIEWPORT vp = {0, 0, (float)SIZE, (float)SIZE, 0, 1};
    UINT stride = 8, offset = 0;
    ctx->RSSetViewports(1, &vp);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    ctx->IASetInputLayout(il);
    ctx->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
    ctx->IASetIndexBuffer(ib, DXGI_FORMAT_R16_UINT, 0);
    ctx->VSSetShader(vs, nullptr, 0);
    ctx->VSSetConstantBuffers(0, 1, &cb);
    ctx->PSSetShader(ps, nullptr, 0);
    ctx->GSSetShader(gs, nullptr, 0);

    /* Both windings of the strip have to show. */
    D3D11_RASTERIZER_DESC rd = {};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = TRUE;
    ID3D11RasterizerState *rs = nullptr;
    if (SUCCEEDED(dev->CreateRasterizerState(&rd, &rs)))
        ctx->RSSetState(rs);

    unsigned want[SLICES];
    for (int s = 0; s < SLICES; s++)
        want[s] = s >= FIRST && s < FIRST + INSTANCES ? colour(s) : GREY;

    ctx->ClearRenderTargetView(volView, grey);
    ctx->OMSetRenderTargets(1, &volView, nullptr);
    ctx->DrawInstanced(4, INSTANCES, 0, 0);
    check("2 DrawInstanced into a volume", vol, volStage, true, want);

    ctx->ClearRenderTargetView(arrView, grey);
    ctx->OMSetRenderTargets(1, &arrView, nullptr);
    ctx->DrawIndexedInstanced(4, INSTANCES, 0, 0, 0);
    check("3 DrawIndexedInstanced into an array", arr, arrStage, false, want);

    /* Without the geometry shader everything goes to slice 0. */
    ctx->GSSetShader(nullptr, nullptr, 0);
    ctx->DrawInstanced(4, 1, 0, 0);
    want[0] = colour(FIRST);
    check("4 plain draw after GSSetShader(NULL)", arr, arrStage, false, want);

    hr = dev->GetDeviceRemovedReason();
    if (hr != S_OK)
        line(false, "device removed", "GetDeviceRemovedReason");
    printf("done, %d FAIL\n", g_fail);
    return g_fail;
}
