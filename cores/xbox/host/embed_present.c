// SPDX-License-Identifier: MIT (cores/xbox/LICENSE)
/* The original Xbox game's picture inside RecompArch's window (Display > Render to the main
 * window), through the shared textures of cores/bridge/recomparch_embed.h.
 *
 * xboxrecomp draws the game with a software rasteriser into guest memory; its framebuffer
 * window (src/video/fb_present.c) copies each flipped frame out and shows it. Patch 0006 lets
 * a host take those frames instead (xbox_FramebufferSetPresentHook). Here they are uploaded
 * into a texture of a small Direct3D 11 device on the hub's graphics card and drawn,
 * letterboxed to the frame's shape (4:3 for 640x480), into the shared texture the hub isn't
 * reading, at the size of the hub's game area; then the hub is told (ra_embed_publish). The
 * framebuffer window stays hidden: the hub's window is where the game is seen.
 *
 * Used only when the bridge started this program for the hub's window (RECOMP_EMBED set).
 * If anything here fails, the window shows as before and the bridge, which sees no textures
 * from this program, tells the hub the game plays in its own window. */
#if defined(_WIN32)
#define COBJMACROS
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d11.h>
#include <d3d11_1.h>
#include <dxgi1_2.h>
#include <d3dcompiler.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "recomparch_embed.h"
#include "embed_present.h"

/* xboxrecomp (patches/0006, src/video/video_player.h) */
typedef int (*xbox_FramePresentHook)(const uint32_t *pixels, uint32_t width, uint32_t height);
void xbox_FramebufferSetPresentHook(xbox_FramePresentHook hook, int hide_window);

static RaEmbed s_embed;
static ID3D11Device *s_dev;
static ID3D11DeviceContext *s_ctx;
static ID3D11VertexShader *s_vs;
static ID3D11PixelShader *s_ps;
static ID3D11SamplerState *s_samp;
static ID3D11Texture2D *s_frame;            /* the guest frame as it came, fw x fh */
static ID3D11ShaderResourceView *s_frame_srv;
static uint32_t s_fw, s_fh;
/* the shared textures of the current generation */
static ID3D11Texture2D *s_tex[RA_EMBED_BUFFERS];
static IDXGIKeyedMutex *s_mutex[RA_EMBED_BUFFERS];
static ID3D11RenderTargetView *s_rtv[RA_EMBED_BUFFERS];
static HANDLE s_handle[RA_EMBED_BUFFERS];
static uint32_t s_tw, s_th, s_gen;

/* A triangle covering the viewport, from the vertex id (as xboxrecomp's gpu_present.c) */
static const char s_hlsl[] =
    "Texture2D t : register(t0); SamplerState s : register(s0);\n"
    "struct V { float4 p : SV_Position; float2 uv : TEXCOORD0; };\n"
    "V vs(uint i : SV_VertexID) { V o; float2 q = float2((i << 1) & 2, i & 2);\n"
    "  o.uv = q; o.p = float4(q * float2(2, -2) + float2(-1, 1), 0, 1); return o; }\n"
    "float4 ps(V i) : SV_Target { return float4(t.Sample(s, i.uv).rgb, 1); }\n";

/* The hub's graphics card (the LUID in the block), or NULL (any card: the hub's textures
 * then may not open, which the hub logs) */
static IDXGIAdapter *hub_adapter(void)
{
    IDXGIFactory1 *f = NULL;
    IDXGIAdapter1 *a = NULL;
    IDXGIAdapter *found = NULL;
    UINT i;
    if (!s_embed.block->adapterLow && !s_embed.block->adapterHigh) return NULL;
    if (FAILED(CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&f))) return NULL;
    for (i = 0; IDXGIFactory1_EnumAdapters1(f, i, &a) != DXGI_ERROR_NOT_FOUND; i++) {
        DXGI_ADAPTER_DESC1 d;
        if (SUCCEEDED(IDXGIAdapter1_GetDesc1(a, &d)) && d.AdapterLuid.LowPart == s_embed.block->adapterLow &&
            d.AdapterLuid.HighPart == s_embed.block->adapterHigh) {
            found = (IDXGIAdapter *)a;
            break;
        }
        IDXGIAdapter1_Release(a);
    }
    IDXGIFactory1_Release(f);
    if (!found) fprintf(stderr, "[EMBED] the hub's graphics card isn't among this program's; using the default one\n");
    return found;
}

static ID3DBlob *compile(const char *entry, const char *target)
{
    ID3DBlob *code = NULL, *err = NULL;
    HRESULT hr = D3DCompile(s_hlsl, sizeof s_hlsl - 1, "embed", NULL, NULL, entry, target, 0, 0, &code, &err);
    if (FAILED(hr)) {
        fprintf(stderr, "[EMBED] shader %s: %s\n", entry, err ? (const char *)ID3D10Blob_GetBufferPointer(err) : "failed");
        if (err) ID3D10Blob_Release(err);
        return NULL;
    }
    if (err) ID3D10Blob_Release(err);
    return code;
}

static void release_textures(void)
{
    int i;
    for (i = 0; i < RA_EMBED_BUFFERS; i++) {
        if (s_rtv[i]) ID3D11RenderTargetView_Release(s_rtv[i]);
        if (s_mutex[i]) IDXGIKeyedMutex_Release(s_mutex[i]);
        if (s_tex[i]) ID3D11Texture2D_Release(s_tex[i]);
        if (s_handle[i]) CloseHandle(s_handle[i]);
        s_rtv[i] = NULL; s_mutex[i] = NULL; s_tex[i] = NULL; s_handle[i] = NULL;
    }
    s_tw = s_th = 0;
}

/* The two shared textures at w x h under the next generation's names, then the hub is told */
static int make_textures(uint32_t w, uint32_t h)
{
    D3D11_TEXTURE2D_DESC desc;
    uint32_t gen = s_embed.block->generation + 1;
    int i;
    release_textures();
    ZeroMemory(&desc, sizeof desc);
    desc.Width = w; desc.Height = h; desc.MipLevels = 1; desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM; desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
    for (i = 0; i < RA_EMBED_BUFFERS; i++) {
        wchar_t name[200];
        IDXGIResource1 *res = NULL;
        HRESULT hr = ID3D11Device_CreateTexture2D(s_dev, &desc, NULL, &s_tex[i]);
        ra_embed_texture_name(&s_embed, gen, i, name, 200);
        if (SUCCEEDED(hr)) hr = ID3D11Texture2D_QueryInterface(s_tex[i], &IID_IDXGIResource1, (void **)&res);
        if (SUCCEEDED(hr)) {
            hr = IDXGIResource1_CreateSharedHandle(res, NULL, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, name, &s_handle[i]);
            IDXGIResource1_Release(res);
        }
        if (SUCCEEDED(hr)) hr = ID3D11Texture2D_QueryInterface(s_tex[i], &IID_IDXGIKeyedMutex, (void **)&s_mutex[i]);
        if (SUCCEEDED(hr)) hr = ID3D11Device_CreateRenderTargetView(s_dev, (ID3D11Resource *)s_tex[i], NULL, &s_rtv[i]);
        if (FAILED(hr)) {
            fprintf(stderr, "[EMBED] could not make shared texture %d (%ux%u): 0x%08lX\n", i, w, h, (unsigned long)hr);
            release_textures();
            return 0;
        }
    }
    s_tw = w; s_th = h; s_gen = gen;
    ra_embed_textures_made(&s_embed, gen, w, h);
    fprintf(stderr, "[EMBED] shared textures %ux%u made (generation %u)\n", w, h, gen);
    return 1;
}

/* The guest frame's texture, made (again) at the frame's size */
static int frame_texture(uint32_t w, uint32_t h)
{
    D3D11_TEXTURE2D_DESC td;
    if (s_frame && s_fw == w && s_fh == h) return 1;
    if (s_frame_srv) { ID3D11ShaderResourceView_Release(s_frame_srv); s_frame_srv = NULL; }
    if (s_frame) { ID3D11Texture2D_Release(s_frame); s_frame = NULL; }
    ZeroMemory(&td, sizeof td);
    td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1;
    /* X8R8G8B8 is B,G,R,X in memory: B8G8R8A8, alpha ignored by the shader */
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(ID3D11Device_CreateTexture2D(s_dev, &td, NULL, &s_frame)) ||
        FAILED(ID3D11Device_CreateShaderResourceView(s_dev, (ID3D11Resource *)s_frame, NULL, &s_frame_srv))) {
        fprintf(stderr, "[EMBED] could not make the frame texture (%ux%u)\n", w, h);
        return 0;
    }
    s_fw = w; s_fh = h;
    return 1;
}

/* The hook (patches/0006): one finished frame, on the framebuffer window's thread */
static int present(const uint32_t *pixels, uint32_t w, uint32_t h)
{
    static const float black[4] = {0, 0, 0, 1};
    static int skipped;
    uint32_t aw = s_embed.block->areaW, ah = s_embed.block->areaH;
    D3D11_VIEWPORT vp;
    float sx, sy, s;
    int index;
    HRESULT ar;

    if (!pixels || !w || !h) return 0;
    /* textures at the hub's game area size; a 0 area (the hub minimized) keeps the old ones,
     * or the frame's own size before any */
    if (!aw || !ah) { aw = s_tw ? s_tw : w; ah = s_th ? s_th : h; }
    if (aw > 16384 || ah > 16384) return 0;
    if ((aw != s_tw || ah != s_th) && !make_textures(aw, ah)) return 0;
    if (!frame_texture(w, h)) return 0;

    index = ra_embed_next(&s_embed);
    ar = IDXGIKeyedMutex_AcquireSync(s_mutex[index], 0, 100);
    if (ar != S_OK) {
        /* the hub is stuck (timeout) or ended holding it (abandoned): this frame is skipped */
        if (skipped++ < 5) fprintf(stderr, "[EMBED] shared texture %d not free (%08lX); frame skipped\n", index, (unsigned long)ar);
        if (ar == (HRESULT)WAIT_ABANDONED) IDXGIKeyedMutex_ReleaseSync(s_mutex[index], 0);
        return 0;
    }
    ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)s_frame, 0, NULL, pixels, w * 4, 0);
    ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 1, &s_rtv[index], NULL);
    ID3D11DeviceContext_ClearRenderTargetView(s_ctx, s_rtv[index], black);
    /* the largest rectangle of the frame's shape that fits, centred (black bars around it) */
    sx = (float)s_tw / (float)w;
    sy = (float)s_th / (float)h;
    s = sx < sy ? sx : sy;
    vp.Width = (float)w * s; vp.Height = (float)h * s;
    vp.TopLeftX = ((float)s_tw - vp.Width) * 0.5f;
    vp.TopLeftY = ((float)s_th - vp.Height) * 0.5f;
    vp.MinDepth = 0; vp.MaxDepth = 1;
    ID3D11DeviceContext_RSSetViewports(s_ctx, 1, &vp);
    ID3D11DeviceContext_IASetPrimitiveTopology(s_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_IASetInputLayout(s_ctx, NULL);
    ID3D11DeviceContext_VSSetShader(s_ctx, s_vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(s_ctx, s_ps, NULL, 0);
    ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 1, &s_frame_srv);
    ID3D11DeviceContext_PSSetSamplers(s_ctx, 0, 1, &s_samp);
    ID3D11DeviceContext_Draw(s_ctx, 3, 0);
    ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 0, NULL, NULL);
    IDXGIKeyedMutex_ReleaseSync(s_mutex[index], 0);
    ID3D11DeviceContext_Flush(s_ctx);   /* (to the GPU now: the hub's copy waits for it there) */
    ra_embed_publish(&s_embed, index, 1);
    return 0;   /* (not paced by a display: the window's loop keeps its 16 ms sleep) */
}

int ra_xbox_embed_start(void)
{
    static const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
    IDXGIAdapter *adapter;
    ID3DBlob *vsb, *psb;
    D3D11_SAMPLER_DESC smp;
    HRESULT hr;

    if (!ra_embed_open(&s_embed)) {
        if (getenv(RA_EMBED_ENV)) fprintf(stderr, "[EMBED] the hub's block %s isn't there; own window\n", getenv(RA_EMBED_ENV));
        return 0;
    }
    adapter = hub_adapter();
    hr = D3D11CreateDevice(adapter, adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, NULL, 0, &level, 1,
                           D3D11_SDK_VERSION, &s_dev, NULL, &s_ctx);
    if (adapter) IDXGIAdapter_Release(adapter);
    if (FAILED(hr)) {
        fprintf(stderr, "[EMBED] no Direct3D 11 device (0x%08lX); own window\n", (unsigned long)hr);
        return 0;
    }
    ZeroMemory(&smp, sizeof smp);
    smp.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    smp.AddressU = smp.AddressV = smp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    smp.MaxLOD = D3D11_FLOAT32_MAX;
    vsb = compile("vs", "vs_4_0");
    psb = compile("ps", "ps_4_0");
    if (!vsb || !psb ||
        FAILED(ID3D11Device_CreateVertexShader(s_dev, ID3D10Blob_GetBufferPointer(vsb), ID3D10Blob_GetBufferSize(vsb), NULL, &s_vs)) ||
        FAILED(ID3D11Device_CreatePixelShader(s_dev, ID3D10Blob_GetBufferPointer(psb), ID3D10Blob_GetBufferSize(psb), NULL, &s_ps)) ||
        FAILED(ID3D11Device_CreateSamplerState(s_dev, &smp, &s_samp))) {
        fprintf(stderr, "[EMBED] could not make the drawing resources; own window\n");
        if (vsb) ID3D10Blob_Release(vsb);
        if (psb) ID3D10Blob_Release(psb);
        return 0;
    }
    ID3D10Blob_Release(vsb);
    ID3D10Blob_Release(psb);
    /* textures at once (before the first frame), so the bridge knows this program draws for the
     * hub; the game area's size, or the Xbox's 640x480 while the hub hasn't said */
    if (!make_textures(s_embed.block->areaW ? s_embed.block->areaW : 640, s_embed.block->areaH ? s_embed.block->areaH : 480))
        return 0;
    xbox_FramebufferSetPresentHook(present, 1);
    /* the frames come from the framebuffer window's thread, which runs only with this set */
    _putenv_s("RECOMP_FB_WINDOW", "1");
    fprintf(stderr, "[EMBED] drawing into the hub's window (%s)\n", s_embed.base);
    return 1;
}
#endif /* _WIN32 */
