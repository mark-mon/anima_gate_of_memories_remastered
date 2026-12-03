// Foveated rendering with NVIDIA Variable Rate Shading on Unity's D3D11 device (NVAPI, no SDK lib needed).
// Port of the Star Ocean: The Divine Force VR mod's vrs.cpp (fixed foveated rendering via NVAPI VRS):
// a shading-rate image per eye (R8_UINT, one texel per 16x16 tile: 0 = full rate centre, 1 = mid ring, 2 = outer)
// is bound while Unity renders an EYE's scene passes - render target at the eye size WITH a depth buffer (G-buffer,
// lighting, forward, sky) - and unbound for everything else (post-processing, shadow maps, UI, our copies).
// Which eye is being rendered comes from render-thread plugin events that stereo.cpp queues around each eye render.
// Hooks ID3D11DeviceContext::OMSetRenderTargets / ...AndUnorderedAccessViews (vtable 33 / 34); the detours act only on
// Unity's immediate context (the XR thread's own device shares the driver's vtable).
#include "vrs.h"
#include <windows.h>
#include <d3d11.h>
#include <atomic>
#include <cmath>
#include <cstring>
#include <vector>
#include "MinHook.h"
#include "../common/log.h"

namespace uxr::vrs {
namespace {

using NvAPI_Status = int;
constexpr NvAPI_Status NVAPI_OK = 0;
using PFN_QueryInterface = void*(__cdecl*)(unsigned);
using PFN_Initialize = NvAPI_Status(__cdecl*)();
enum NvPixelShadingRate : int {
    NV_PSR_NULL = 0, NV_PSR_16X, NV_PSR_8X, NV_PSR_4X, NV_PSR_2X, NV_PSR_1X_PER_PIXEL,
    NV_PSR_1X_PER_2X1, NV_PSR_1X_PER_1X2, NV_PSR_1X_PER_2X2, NV_PSR_1X_PER_4X2, NV_PSR_1X_PER_2X4, NV_PSR_1X_PER_4X4,
};
struct NvViewportShadingRateDesc { bool enableVariablePixelShadingRate; NvPixelShadingRate shadingRateTable[16]; };
struct NvViewportsShadingRateDesc { unsigned version; unsigned numViewports; NvViewportShadingRateDesc* pViewports; };
struct NvShadingRateResourceViewDesc { unsigned version; DXGI_FORMAT Format; unsigned ViewDimension; unsigned MipSlice, pad0, pad1; };
struct ID3D11NvShadingRateResourceView;
using PFN_CreateSRRV = NvAPI_Status(__cdecl*)(ID3D11Device*, ID3D11Resource*, NvShadingRateResourceViewDesc*, ID3D11NvShadingRateResourceView**);
using PFN_SetSRRV = NvAPI_Status(__cdecl*)(IUnknown*, ID3D11NvShadingRateResourceView*);
using PFN_SetRates = NvAPI_Status(__cdecl*)(IUnknown*, NvViewportsShadingRateDesc*);
PFN_CreateSRRV p_CreateSRRV = nullptr;
PFN_SetSRRV p_SetSRRV = nullptr;
PFN_SetRates p_SetRates = nullptr;
bool g_nvTried = false, g_nvOk = false;

bool InitNvapi() {
    if (g_nvTried) return g_nvOk;
    g_nvTried = true;
    HMODULE m = LoadLibraryW(L"nvapi64.dll");
    if (!m) { LOGI("foveated rendering: nvapi64.dll not found (not an NVIDIA GPU?) - off"); return false; }
    auto qi = (PFN_QueryInterface)GetProcAddress(m, "nvapi_QueryInterface");
    if (!qi) { LOGW("foveated rendering: nvapi_QueryInterface missing - off"); return false; }
    auto init = (PFN_Initialize)qi(0x0150e828);
    p_CreateSRRV = (PFN_CreateSRRV)qi(0x99ca2dff);
    p_SetSRRV = (PFN_SetSRRV)qi(0x1b0c2f83);
    p_SetRates = (PFN_SetRates)qi(0x34f7938f);
    if (!init || !p_CreateSRRV || !p_SetSRRV || !p_SetRates) { LOGW("foveated rendering: NVAPI VRS entry points missing - off"); return false; }
    NvAPI_Status s = init();
    if (s != NVAPI_OK) { LOGW("foveated rendering: NvAPI_Initialize failed (%d) - off", s); return false; }
    g_nvOk = true;
    LOGI("foveated rendering: NVAPI VRS available");
    return true;
}

UINT g_eyeW = 0, g_eyeH = 0;           // eye render target size (scene passes are bound at this size)
std::atomic<int> g_mode{0}, g_strength{1};
std::atomic<float> g_inner{0.45f}, g_outer{0.80f};
ID3D11DeviceContext* g_ctx = nullptr;   // Unity's immediate context
int g_curEye = -1;                      // render thread: eye being rendered (-1: none)
float g_eyeTan[2][4] = {};              // per eye: tan left (neg), right, up, down (neg), from the frame being rendered
std::atomic<bool> g_failed{false};
unsigned long long g_sceneBinds = 0, g_otherBinds = 0, g_eyeBinds[2] = {};

struct EyePattern { ID3D11Texture2D* tex = nullptr; ID3D11NvShadingRateResourceView* srrv = nullptr; UINT tw = 0, th = 0; float key[8] = {}; };
EyePattern g_eye[2];
bool g_bound = false;
int g_boundEye = -1;

template <class T> void Rel(T*& p) { if (p) { reinterpret_cast<IUnknown*>(p)->Release(); p = nullptr; } }

void RatesFor(int strength, NvPixelShadingRate& mid, NvPixelShadingRate& outer) {
    switch (strength) {
    case 0: mid = NV_PSR_1X_PER_2X1; outer = NV_PSR_1X_PER_2X2; break;   // Low
    case 2: mid = NV_PSR_1X_PER_2X2; outer = NV_PSR_1X_PER_4X4; break;   // High
    default: mid = NV_PSR_1X_PER_2X2; outer = NV_PSR_1X_PER_4X2; break;  // Medium
    }
}
void SetRates(ID3D11DeviceContext* ctx, bool on) {
    NvViewportShadingRateDesc vp[16];
    NvPixelShadingRate mid, outer;
    RatesFor(g_strength.load(), mid, outer);
    for (auto& v : vp) {
        v.enableVariablePixelShadingRate = on;
        for (auto& r : v.shadingRateTable) r = NV_PSR_1X_PER_PIXEL;
        v.shadingRateTable[1] = mid;
        v.shadingRateTable[2] = outer;
    }
    NvViewportsShadingRateDesc d{};
    d.version = sizeof(NvViewportsShadingRateDesc) | (1u << 16);
    d.numViewports = 16;
    d.pViewports = vp;
    NvAPI_Status s = p_SetRates(ctx, &d);
    static int errs = 0;
    if (s != NVAPI_OK && errs++ < 3) LOGW("foveated rendering: RSSetViewportsPixelShadingRates failed (%d)", s);
}

bool EnsurePattern(ID3D11DeviceContext* ctx, int e, UINT w, UINT h) {
    EyePattern& p = g_eye[e];
    const float* t = g_eyeTan[e];   // l, r, u, d
    float cx = 0.5f, cy = 0.5f, aspect = float(w) / float(h ? h : 1);
    const float tw0 = float((w + 15) / 16), th0 = float((h + 15) / 16);
    if (t[1] > t[0] && t[2] > t[3]) {
        cx = (0.f - t[0]) / (t[1] - t[0]);            // optical axis
        cy = (t[2] - 0.f) / (t[2] - t[3]);
        cx = std::floor(cx * tw0 + 0.5f) / tw0;
        cy = std::floor(cy * th0 + 0.5f) / th0;
        aspect = (t[1] - t[0]) / (t[2] - t[3]);      // tangent-space aspect: rings round in angle
    }
    float key[8] = {float(w), float(h), cx, cy, g_inner.load(), g_outer.load(), aspect, 0};
    UINT tw = (w + 15) / 16, th = (h + 15) / 16;
    if (p.tex && p.tw == tw && p.th == th && memcmp(key, p.key, sizeof(key)) == 0) return true;
    ID3D11Device* dev = nullptr;
    ctx->GetDevice(&dev);
    if (!dev) return false;
    if (!p.tex || p.tw != tw || p.th != th) {
        Rel(p.srrv); Rel(p.tex);
        D3D11_TEXTURE2D_DESC d{};
        d.Width = tw; d.Height = th; d.MipLevels = 1; d.ArraySize = 1; d.Format = DXGI_FORMAT_R8_UINT;
        d.SampleDesc = {1, 0}; d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        bool ok = SUCCEEDED(dev->CreateTexture2D(&d, nullptr, &p.tex));
        if (ok) {
            NvShadingRateResourceViewDesc v{};
            v.version = sizeof(NvShadingRateResourceViewDesc) | (1u << 16);
            v.Format = DXGI_FORMAT_R8_UINT; v.ViewDimension = 4; v.MipSlice = 0;
            NvAPI_Status s = p_CreateSRRV(dev, p.tex, &v, &p.srrv);
            if (s != NVAPI_OK || !p.srrv) { LOGW("foveated rendering: CreateShadingRateResourceView failed (%d) - off", s); ok = false; }
        }
        if (!ok) { Rel(p.srrv); Rel(p.tex); dev->Release(); g_failed = true; return false; }
        p.tw = tw; p.th = th;
    }
    dev->Release();
    std::vector<uint8_t> px(size_t(tw) * th);
    float inner = g_inner.load(), outer = g_outer.load();
    if (outer < inner) outer = inner;
    for (UINT y = 0; y < th; ++y)
        for (UINT x = 0; x < tw; ++x) {
            float u = (x + 0.5f) * 16.0f / w, v = (y + 0.5f) * 16.0f / h;
            // Unity renders into D3D textures upside down: the image's top is the texture's bottom row
            float vv = 1.f - v;
            float dx = (u - cx) * 2.0f, dy = (vv - cy) * 2.0f / aspect;
            float r = std::sqrt(dx * dx + dy * dy);
            px[size_t(y) * tw + x] = r < inner ? 0 : (r < outer ? 1 : 2);
        }
    ctx->UpdateSubresource(p.tex, 0, nullptr, px.data(), tw, 0);
    memcpy(p.key, key, sizeof(key));
    static unsigned perEye[2] = {};
    if (++perEye[e] <= 2) LOGI("foveated rendering: eye %d pattern %ux%u tiles, centre (%.3f, %.3f), rings %.2f / %.2f, strength %d",
                               e, tw, th, cx, cy, inner, outer, g_strength.load());
    return true;
}

void Unbind(ID3D11DeviceContext* ctx) {
    if (!g_bound) return;
    SetRates(ctx, false);
    p_SetSRRV(ctx, nullptr);
    g_bound = false;
    g_boundEye = -1;
}

void OnSetRT(ID3D11DeviceContext* ctx, ID3D11RenderTargetView* rtv, ID3D11DepthStencilView* dsv) {
    if (ctx != g_ctx) return;
    if (g_mode.load() == 0 || g_failed || g_curEye < 0) { if (g_bound) Unbind(ctx); return; }
    if (!InitNvapi()) { g_failed = true; return; }
    bool scene = false;
    UINT w = 0, h = 0;
    if (rtv && dsv) {
        ID3D11Resource* res = nullptr;
        rtv->GetResource(&res);
        if (res) {
            D3D11_RESOURCE_DIMENSION dim;
            res->GetType(&dim);
            if (dim == D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
                D3D11_TEXTURE2D_DESC d;
                static_cast<ID3D11Texture2D*>(res)->GetDesc(&d);
                scene = d.Width == g_eyeW && d.Height == g_eyeH && d.SampleDesc.Count == 1;
                w = d.Width; h = d.Height;
            }
            res->Release();
        }
    }
    if (!scene) { g_otherBinds++; Unbind(ctx); return; }
    g_sceneBinds++;
    int e = g_curEye;
    if (!EnsurePattern(ctx, e, w, h)) { Unbind(ctx); return; }
    if (g_bound && g_boundEye == e) return;
    g_eyeBinds[e]++;
    p_SetSRRV(ctx, g_eye[e].srrv);
    SetRates(ctx, true);
    g_bound = true;
    g_boundEye = e;
}

typedef void(STDMETHODCALLTYPE* OMSetRT_t)(ID3D11DeviceContext*, UINT, ID3D11RenderTargetView* const*, ID3D11DepthStencilView*);
typedef void(STDMETHODCALLTYPE* OMSetRTUAV_t)(ID3D11DeviceContext*, UINT, ID3D11RenderTargetView* const*, ID3D11DepthStencilView*, UINT, UINT,
                                              ID3D11UnorderedAccessView* const*, const UINT*);
OMSetRT_t o_OMSetRT = nullptr;
OMSetRTUAV_t o_OMSetRTUAV = nullptr;
void STDMETHODCALLTYPE h_OMSetRT(ID3D11DeviceContext* c, UINT n, ID3D11RenderTargetView* const* r, ID3D11DepthStencilView* d) {
    o_OMSetRT(c, n, r, d);
    OnSetRT(c, (n && r) ? r[0] : nullptr, d);
}
void STDMETHODCALLTYPE h_OMSetRTUAV(ID3D11DeviceContext* c, UINT n, ID3D11RenderTargetView* const* r, ID3D11DepthStencilView* d, UINT s,
                                    UINT nu, ID3D11UnorderedAccessView* const* u, const UINT* ic) {
    o_OMSetRTUAV(c, n, r, d, s, nu, u, ic);
    if (n != D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL) OnSetRT(c, (n && r) ? r[0] : nullptr, d);
}
}  // namespace

void Configure(int mode, int strength, float inner, float outer) {
    g_mode = mode; g_strength = strength; g_inner = inner; g_outer = outer;
}

bool Install(ID3D11DeviceContext* unityCtx) {
    if (g_ctx || !unityCtx) return g_ctx != nullptr;
    g_ctx = unityCtx;
    void** vt = *(void***)unityCtx;
    MH_STATUS st = MH_Initialize();
    (void)st;
    bool ok = MH_CreateHook(vt[33], (void*)&h_OMSetRT, (void**)&o_OMSetRT) == MH_OK && MH_EnableHook(vt[33]) == MH_OK;
    ok &= MH_CreateHook(vt[34], (void*)&h_OMSetRTUAV, (void**)&o_OMSetRTUAV) == MH_OK && MH_EnableHook(vt[34]) == MH_OK;
    LOGI("foveated rendering: render-target hooks %s (mode %d)", ok ? "installed" : "FAILED", g_mode.load());
    if (!ok) g_failed = true;
    return ok;
}

// Render thread, from the plugin events stereo.cpp queues: eye 0 / 1 starts (with its tangents), -1 = eyes done.
void BeginEyeRT(int eye, const float tan[4], UINT eyeW, UINT eyeH) {
    g_curEye = eye;
    g_eyeW = eyeW; g_eyeH = eyeH;
    if (eye >= 0) memcpy(g_eyeTan[eye], tan, sizeof(g_eyeTan[eye]));
}
void EndEyesRT() {
    g_curEye = -1;
    if (g_ctx && g_bound) Unbind(g_ctx);
    static unsigned n = 0;
    if (g_mode.load() && ++n % 3600 == 600)
        LOGI("foveated rendering: %s, scene binds %llu (left %llu, right %llu), other binds %llu", g_failed ? "FAILED" : "on",
             g_sceneBinds, g_eyeBinds[0], g_eyeBinds[1], g_otherBinds);
}
bool Failed() { return g_failed; }

}  // namespace uxr::vrs
