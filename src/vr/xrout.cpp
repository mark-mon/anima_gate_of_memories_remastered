#define XR_USE_PLATFORM_WIN32
#define XR_USE_GRAPHICS_API_D3D11
#include "xrout.h"
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi1_4.h>
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <string>
#include <vector>
#include "../common/log.h"
#include "perf.h"
#include "../common/watchdog.h"
#include "vrkit_menu.h"
#include "vrkit_menu_core.h"
#include "vrkit_options.h"
#include "vrkit_record.h"
#include "anima_theme.h"

namespace uxr::xrout {
namespace {

constexpr int kSlots = 3;

// ------------------------------------------------------------------------------------------- shared state
struct SlotMeta { FrameInfo fi; uint32_t gen; };

struct Shared {
    std::mutex m;
    // XR -> game
    bool ready = false;
    Pose pose[2]{};
    Fov fov[2]{};
    int64_t time = 0;
    unsigned recW = 0, recH = 0;
    LUID luid{};
    char state[96] = "starting";
    // game -> XR (texture set)
    uint32_t gen = 0;                        // bumped when the shared textures are (re)created
    HANDLE handles[kSlots]{};
    UINT eyeW = 0, eyeH = 0, hudW = 0, hudH = 0, atlasW = 0, atlasH = 0;
    DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN;
    int latest = -1;                         // newest submitted slot
    uint32_t submitSeq = 0;
    // control
    uint32_t recenterReq = 0, dumpReq = 0;
    float hudDistance = 1.6f, hudWidth = 1.6f, hudOffsetY = -0.05f, menuDistance = 2.0f, menuWidth = 2.4f;
    bool hudFollowHead = false;
} S;

SlotMeta g_meta[kSlots];
// Slot hand-off between the game's render thread and the XR thread (test 007: AcquireSync(0, 0) on a slot the other
// device held blocked Unity's render thread for 10+ s inside the driver). Each slot's owner is decided on the CPU with
// compare-and-swap first; the keyed mutex is only acquired on a slot nobody holds, with the key it was released with.
enum SlotState : int { SLOT_FREE = 0, SLOT_READY = 1, SLOT_GAME = 2, SLOT_XR = 3 };   // FREE: key 0, READY: key 1
std::atomic<int> g_slotState[kSlots];
// AcquireSync with timing: anything above 20 ms is logged (it should be immediate).
HRESULT TimedAcquire(IDXGIKeyedMutex* mx, UINT64 key, DWORD ms, const char* who, int slot) {
    double t0 = perf::NowMs();
    HRESULT hr = mx->AcquireSync(key, ms);
    double dt = perf::NowMs() - t0;
    if (dt > 20.0 || hr != S_OK) {
        static int n = 0;
        if (n++ < 50) LOGW("xr: %s AcquireSync(slot %d, key %llu) = 0x%08lx after %.1f ms", who, slot, (unsigned long long)key, (unsigned long)hr, dt);
    }
    return hr;
}                     // written by the game while it holds the slot's mutex
Settings g_set;
std::atomic<bool> g_quit{false};
HANDLE g_thread = nullptr;
std::atomic<bool> g_menuAllowed{false}, g_menuOpen{false};
std::atomic<uint32_t> g_beat{0};          // incremented after every xrWaitFrame
HANDLE g_beatEvt = CreateEventW(nullptr, FALSE, FALSE, nullptr);
std::mutex g_pm;
perf::Acc p_wait, p_interval, p_copy, p_end;
uint32_t p_late = 0;
double p_lastWaitDone = 0, p_periodMs = 0;
std::atomic<uint32_t> st_submitted{0}, st_noSlot{0}, st_recreated{0}, st_xrFrames{0}, st_xrNew{0}, st_xrNone{0};

void SetState(const char* fmt, ...) {
    char buf[96];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    std::lock_guard<std::mutex> l(S.m);
    if (strcmp(S.state, buf)) { strcpy_s(S.state, buf); LOGI("xr: state -> %s", buf); }
}

// ------------------------------------------------------------------------------------------- math
XrPosef PoseMul(const XrPosef& a, const XrPosef& b) {   // b expressed in a's frame
    const XrQuaternionf& q = a.orientation; const XrQuaternionf& r = b.orientation;
    XrPosef o;
    o.orientation = {q.w * r.x + q.x * r.w + q.y * r.z - q.z * r.y, q.w * r.y - q.x * r.z + q.y * r.w + q.z * r.x,
                     q.w * r.z + q.x * r.y - q.y * r.x + q.z * r.w, q.w * r.w - q.x * r.x - q.y * r.y - q.z * r.z};
    XrVector3f v = b.position, u{q.x, q.y, q.z};
    XrVector3f t{2 * (u.y * v.z - u.z * v.y), 2 * (u.z * v.x - u.x * v.z), 2 * (u.x * v.y - u.y * v.x)};
    XrVector3f rv{v.x + q.w * t.x + (u.y * t.z - u.z * t.y), v.y + q.w * t.y + (u.z * t.x - u.x * t.z),
                  v.z + q.w * t.z + (u.x * t.y - u.y * t.x)};
    o.position = {a.position.x + rv.x, a.position.y + rv.y, a.position.z + rv.z};
    return o;
}
XrVector3f QRot(const XrQuaternionf& q, XrVector3f v) {
    XrPosef a{}; a.orientation = q; a.position = {0, 0, 0};
    XrPosef b{}; b.orientation = {0, 0, 0, 1}; b.position = v;
    return PoseMul(a, b).position;
}
XrPosef PoseInv(const XrPosef& a);
// Parallel projections (canted headsets, e.g. Pimax): both eyes are rendered looking along the HEAD's forward axis with
// a frustum widened to contain the canted eye's real one; the runtime reprojects onto the canted panel. Camera-facing
// sprites (fire, smoke), screen-space effects and fog then match between the eyes. No change on parallel headsets.
std::atomic<bool> g_parallel{true};
// Headset pose log / replay. While "Record 30 sec video" runs, every located view pair (pose + fov, both eyes) is
// written to animavr_recordings\headset_poses_<n>.csv next to the video. debug_pose_replay = <that file> plays it back
// on the test PC's null headset (looped, positions relative to the first frame), so it renders exactly the user's
// eye geometry and head motion.
FILE* g_poseLog = nullptr;
std::vector<XrView> g_replay;   // pairs
size_t g_replayIdx = 0;
void PoseLog(const XrView v[2], XrTime t) {
    const bool rec = vrkit::record::IsRecording() || vrkit::record::ClipRunning();
    if (rec && !g_poseLog) {
        std::wstring dir = g_set.dumpDir + L"\\animavr_recordings";
        CreateDirectoryW(dir.c_str(), nullptr);
        for (int n = 1; n < 1000 && !g_poseLog; n++) {
            wchar_t p[MAX_PATH];
            swprintf(p, MAX_PATH, L"%s\\headset_poses_%d.csv", dir.c_str(), n);
            if (GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES) continue;
            g_poseLog = _wfopen(p, L"w");
            if (g_poseLog) {
                fprintf(g_poseLog, "t_ns,eye,px,py,pz,qx,qy,qz,qw,fov_l,fov_r,fov_u,fov_d\n");
                LOGI("xr: logging headset poses to %ls", p);
            }
        }
    }
    if (!rec && g_poseLog) { fclose(g_poseLog); g_poseLog = nullptr; LOGI("xr: headset pose log closed"); }
    if (!g_poseLog) return;
    for (int e = 0; e < 2; e++) {
        const XrPosef& p = v[e].pose; const XrFovf& f = v[e].fov;
        fprintf(g_poseLog, "%lld,%d,%.5f,%.5f,%.5f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f\n", (long long)t, e, p.position.x,
                p.position.y, p.position.z, p.orientation.x, p.orientation.y, p.orientation.z, p.orientation.w, f.angleLeft,
                f.angleRight, f.angleUp, f.angleDown);
    }
}
bool LoadReplay(const std::wstring& path) {
    FILE* f = _wfopen(path.c_str(), L"r");
    if (!f) { LOGW("xr: pose replay %ls not found", path.c_str()); return false; }
    char line[512];
    fgets(line, sizeof line, f);
    std::vector<XrView> v;
    while (fgets(line, sizeof line, f)) {
        long long t; int e; XrView x{XR_TYPE_VIEW};
        if (sscanf_s(line, "%lld,%d,%f,%f,%f,%f,%f,%f,%f,%f,%f,%f,%f", &t, &e, &x.pose.position.x, &x.pose.position.y,
                     &x.pose.position.z, &x.pose.orientation.x, &x.pose.orientation.y, &x.pose.orientation.z,
                     &x.pose.orientation.w, &x.fov.angleLeft, &x.fov.angleRight, &x.fov.angleUp, &x.fov.angleDown) == 13)
            v.push_back(x);
    }
    fclose(f);
    if (v.size() < 2) return false;
    v.resize(v.size() & ~size_t(1));
    XrVector3f c{(v[0].pose.position.x + v[1].pose.position.x) / 2, (v[0].pose.position.y + v[1].pose.position.y) / 2,
                 (v[0].pose.position.z + v[1].pose.position.z) / 2};
    for (auto& x : v) { x.pose.position.x -= c.x; x.pose.position.y -= c.y; x.pose.position.z -= c.z; }
    g_replay = v;
    LOGI("xr: replaying %zu headset frames from %ls (eye 0 fov L %.1f R %.1f U %.1f D %.1f)", v.size() / 2, path.c_str(),
         v[0].fov.angleLeft * 57.3f, v[0].fov.angleRight * 57.3f, v[0].fov.angleUp * 57.3f, v[0].fov.angleDown * 57.3f);
    return true;
}
void DebugViews(XrView v[2]) {
    if (g_replay.size() >= 2) {
        v[0] = g_replay[g_replayIdx]; v[1] = g_replay[g_replayIdx + 1];
        g_replayIdx = (g_replayIdx + 2) % g_replay.size();
        return;
    }
}
void ParallelViews(XrView v[2]) {
    XrQuaternionf a = v[0].pose.orientation, b = v[1].pose.orientation;
    float dot = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
    if (dot < 0) { b = {-b.x, -b.y, -b.z, -b.w}; dot = -dot; }
    static int s_logged = 0;
    const float cantDeg = 2.f * acosf((std::min)(1.f, dot)) * 57.29578f;
    if (s_logged++ == 0) LOGI("xr: eyes are canted %.1f deg relative to each other%s", cantDeg,
                             cantDeg > 0.5f ? " -> parallel projections matter here" : " (parallel headset)");
    if (!g_parallel.load() || cantDeg < 0.05f) return;
    XrQuaternionf h{a.x + b.x, a.y + b.y, a.z + b.z, a.w + b.w};
    float n = sqrtf(h.x * h.x + h.y * h.y + h.z * h.z + h.w * h.w);
    h = {h.x / n, h.y / n, h.z / n, h.w / n};
    const XrQuaternionf hi{-h.x, -h.y, -h.z, h.w};
    for (int e = 0; e < 2; e++) {
        const XrFovf f = v[e].fov;
        const float tl = tanf(f.angleLeft), tr = tanf(f.angleRight), tu = tanf(f.angleUp), td = tanf(f.angleDown);
        XrPosef rel{}; rel.orientation = v[e].pose.orientation; rel.position = {0, 0, 0};
        XrPosef hinv{}; hinv.orientation = hi; hinv.position = {0, 0, 0};
        const XrQuaternionf r = PoseMul(hinv, rel).orientation;   // eye orientation in head space
        float l = 1e9f, rr = -1e9f, u = -1e9f, d = 1e9f;
        const float xs[2] = {tl, tr}, ys[2] = {td, tu};
        for (float x : xs) for (float y : ys) {   // corners of the eye's frustum, seen from the head axes
            XrVector3f c = QRot(r, {x, y, -1.f});
            if (c.z > -1e-3f) continue;
            const float tx = c.x / -c.z, ty = c.y / -c.z;
            l = (std::min)(l, tx); rr = (std::max)(rr, tx); d = (std::min)(d, ty); u = (std::max)(u, ty);
        }
        if (l >= rr || d >= u) continue;
        v[e].pose.orientation = h;
        v[e].fov = {atanf(l), atanf(rr), atanf(u), atanf(d)};
    }
    if (s_logged == 1)
        LOGI("xr: parallel projections: left eye fov L %.1f R %.1f U %.1f D %.1f deg", v[0].fov.angleLeft * 57.29578f,
             v[0].fov.angleRight * 57.29578f, v[0].fov.angleUp * 57.29578f, v[0].fov.angleDown * 57.29578f);
}
XrPosef PoseInv(const XrPosef& a) {
    XrPosef c{};
    c.orientation = {-a.orientation.x, -a.orientation.y, -a.orientation.z, a.orientation.w};
    XrPosef t{}; t.orientation = c.orientation; t.position = {0, 0, 0};
    XrPosef p{}; p.orientation = {0, 0, 0, 1}; p.position = {-a.position.x, -a.position.y, -a.position.z};
    XrPosef r = PoseMul(t, p);
    c.position = r.position;
    return c;
}
XrPosef Identity() { XrPosef p{}; p.orientation.w = 1; return p; }
XrPosef ToXr(const Pose& p) { XrPosef o; o.position = {p.px, p.py, p.pz}; o.orientation = {p.qx, p.qy, p.qz, p.qw}; return o; }
Pose FromXr(const XrPosef& p) { return {p.position.x, p.position.y, p.position.z, p.orientation.x, p.orientation.y, p.orientation.z, p.orientation.w}; }

// ------------------------------------------------------------------------------------------- XR thread state
XrInstance g_inst = XR_NULL_HANDLE;
XrSystemId g_sys = XR_NULL_SYSTEM_ID;
XrSession g_sess = XR_NULL_HANDLE;
XrSpace g_local = XR_NULL_HANDLE, g_view = XR_NULL_HANDLE;
XrSessionState g_state = XR_SESSION_STATE_UNKNOWN;
bool g_running = false;
ID3D11Device* g_dev = nullptr;
ID3D11DeviceContext* g_ctx = nullptr;
std::vector<int64_t> g_formats;
XrViewConfigurationView g_vcv[2] = {{XR_TYPE_VIEW_CONFIGURATION_VIEW}, {XR_TYPE_VIEW_CONFIGURATION_VIEW}};
XrPosef g_base = Identity();
bool g_needRecenter = true;
uint32_t g_lastRecenter = 0, g_lastDump = 0;

struct Swap {
    XrSwapchain h = XR_NULL_HANDLE;
    uint32_t w = 0, hgt = 0;
    std::vector<XrSwapchainImageD3D11KHR> img;
    std::vector<ID3D11RenderTargetView*> rtv;
    bool srgbView = false;   // RTV (and the matching source SRV) use the _SRGB format: decode+encode = bit-exact copy
};
Swap g_eye[2], g_hud, g_menuSwap;
bool g_menuInit = false, g_menuFailed = false;
XrPosef g_menuPose{};   // world-locked menu: placed in front of the head when it opens
struct Opened { ID3D11Texture2D* tex = nullptr; IDXGIKeyedMutex* mx = nullptr; };
Opened g_open[kSlots];
ID3D11VertexShader* g_vs = nullptr;
ID3D11PixelShader* g_ps = nullptr;
ID3D11Buffer* g_cb = nullptr;
ID3D11RasterizerState* g_rs = nullptr;
bool g_blitOk = false;
ID3D11ShaderResourceView* g_srv[kSlots][2] = {};   // per shared slot: [0] UNORM view, [1] SRGB view
bool InitBlit();
void ReleaseBlit();
uint32_t g_openGen = 0;
UINT g_eyeW = 0, g_eyeH = 0, g_hudW = 0, g_hudH = 0;
bool g_haveFrame = false;
FrameInfo g_shown{};
uint32_t g_lastSeq = 0;

#define XRCHECK(x)                                                                         \
    do { XrResult _r = (x); if (XR_FAILED(_r)) { LOGE("xr: %s failed: %d", #x, (int)_r); return false; } } while (0)

template <class T> void Rel(T*& p) { if (p) { p->Release(); p = nullptr; } }

bool CreateDevice(LUID luid) {
    IDXGIFactory1* f = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void**)&f))) return false;
    IDXGIAdapter1* ad = nullptr;
    for (UINT i = 0; f->EnumAdapters1(i, &ad) != DXGI_ERROR_NOT_FOUND; i++) {
        DXGI_ADAPTER_DESC1 d{};
        ad->GetDesc1(&d);
        if (d.AdapterLuid.LowPart == luid.LowPart && d.AdapterLuid.HighPart == luid.HighPart) {
            LOGI("xr: headset GPU '%ls'", d.Description);
            break;
        }
        Rel(ad);
    }
    f->Release();
    if (!ad) { LOGE("xr: adapter for the headset LUID not found"); return false; }
    D3D_FEATURE_LEVEL fl[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    HRESULT hr = D3D11CreateDevice(ad, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, fl, 2, D3D11_SDK_VERSION, &g_dev, nullptr, &g_ctx);
    ad->Release();
    if (FAILED(hr)) { LOGE("xr: D3D11CreateDevice 0x%08lx", hr); return false; }
    return true;
}

bool InitInstance() {
    const char* exts[] = {XR_KHR_D3D11_ENABLE_EXTENSION_NAME};
    XrInstanceCreateInfo ci{XR_TYPE_INSTANCE_CREATE_INFO};
    strncpy_s(ci.applicationInfo.applicationName, g_set.appName.c_str(), _TRUNCATE);
    ci.applicationInfo.applicationVersion = 1;
    strcpy_s(ci.applicationInfo.engineName, "UnityXR-mod");
    ci.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
    ci.enabledExtensionCount = 1;
    ci.enabledExtensionNames = exts;
    XrResult r = xrCreateInstance(&ci, &g_inst);
    if (XR_FAILED(r)) { SetState("no OpenXR runtime (%d)", (int)r); return false; }
    XrInstanceProperties ip{XR_TYPE_INSTANCE_PROPERTIES};
    xrGetInstanceProperties(g_inst, &ip);
    LOGI("xr: runtime %s %u.%u.%u", ip.runtimeName, XR_VERSION_MAJOR(ip.runtimeVersion), XR_VERSION_MINOR(ip.runtimeVersion),
         XR_VERSION_PATCH(ip.runtimeVersion));
    return true;
}

bool InitSystemAndSession() {
    XrSystemGetInfo sg{XR_TYPE_SYSTEM_GET_INFO};
    sg.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    XrResult r = xrGetSystem(g_inst, &sg, &g_sys);
    if (XR_FAILED(r)) { SetState("waiting for headset (%d)", (int)r); return false; }
    XrSystemProperties sp{XR_TYPE_SYSTEM_PROPERTIES};
    xrGetSystemProperties(g_inst, g_sys, &sp);
    uint32_t n = 0;
    XRCHECK(xrEnumerateViewConfigurationViews(g_inst, g_sys, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 2, &n, g_vcv));
    LOGI("xr: system '%s', recommended per-eye %ux%u (max %ux%u)", sp.systemName, g_vcv[0].recommendedImageRectWidth,
         g_vcv[0].recommendedImageRectHeight, g_vcv[0].maxImageRectWidth, g_vcv[0].maxImageRectHeight);

    PFN_xrGetD3D11GraphicsRequirementsKHR getReq = nullptr;
    XRCHECK(xrGetInstanceProcAddr(g_inst, "xrGetD3D11GraphicsRequirementsKHR", (PFN_xrVoidFunction*)&getReq));
    XrGraphicsRequirementsD3D11KHR req{XR_TYPE_GRAPHICS_REQUIREMENTS_D3D11_KHR};
    XRCHECK(getReq(g_inst, g_sys, &req));
    if (!CreateDevice(req.adapterLuid)) { SetState("no D3D11 device for the headset GPU"); return false; }
    InitBlit();

    XrGraphicsBindingD3D11KHR gb{XR_TYPE_GRAPHICS_BINDING_D3D11_KHR};
    gb.device = g_dev;
    XrSessionCreateInfo sci{XR_TYPE_SESSION_CREATE_INFO};
    sci.next = &gb;
    sci.systemId = g_sys;
    XRCHECK(xrCreateSession(g_inst, &sci, &g_sess));
    XrReferenceSpaceCreateInfo rs{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    rs.poseInReferenceSpace = Identity();
    rs.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
    XRCHECK(xrCreateReferenceSpace(g_sess, &rs, &g_local));
    rs.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
    XRCHECK(xrCreateReferenceSpace(g_sess, &rs, &g_view));
    uint32_t fc = 0;
    xrEnumerateSwapchainFormats(g_sess, 0, &fc, nullptr);
    g_formats.resize(fc);
    xrEnumerateSwapchainFormats(g_sess, fc, &fc, g_formats.data());
    {
        std::lock_guard<std::mutex> l(S.m);
        S.recW = g_vcv[0].recommendedImageRectWidth;
        S.recH = g_vcv[0].recommendedImageRectHeight;
        S.luid = req.adapterLuid;
    }
    SetState("session created");
    return true;
}

void DestroySwap(Swap& s) {
    for (auto* r : s.rtv) if (r) r->Release();
    if (s.h) xrDestroySwapchain(s.h);
    s = Swap{};
}

bool CreateSwap(Swap& s, uint32_t w, uint32_t h) {
    DestroySwap(s);
    // The game's 8-bit images hold sRGB-encoded values (gamma-space rendering, or an sRGB render target), so they are
    // copied bit-for-bit into an _SRGB swapchain and the runtime decodes them correctly.
    int64_t fmt = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    bool have = false;
    for (auto f : g_formats) have |= f == fmt;
    if (!have) { LOGW("xr: runtime lacks R8G8B8A8_UNORM_SRGB, using its first format %lld", (long long)g_formats[0]); fmt = g_formats[0]; }
    XrSwapchainCreateInfo ci{XR_TYPE_SWAPCHAIN_CREATE_INFO};
    ci.usageFlags = XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT | XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT;
    ci.format = fmt;
    ci.sampleCount = 1;
    ci.width = w;
    ci.height = h;
    ci.faceCount = 1;
    ci.arraySize = 1;
    ci.mipCount = 1;
    XRCHECK(xrCreateSwapchain(g_sess, &ci, &s.h));
    uint32_t n = 0;
    xrEnumerateSwapchainImages(s.h, 0, &n, nullptr);
    s.img.assign(n, {XR_TYPE_SWAPCHAIN_IMAGE_D3D11_KHR});
    xrEnumerateSwapchainImages(s.h, n, &n, (XrSwapchainImageBaseHeader*)s.img.data());
    s.w = w;
    s.hgt = h;
    s.rtv.assign(n, nullptr);
    D3D11_TEXTURE2D_DESC d{};
    if (n) s.img[0].texture->GetDesc(&d);
    s.srgbView = d.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;   // TYPELESS or UNORM images: raw UNORM views
    return true;
}

void CloseShared() {
    for (auto& a : g_srv) for (auto*& v : a) Rel(v);
    for (auto& o : g_open) { Rel(o.mx); Rel(o.tex); }
    g_openGen = 0;
    g_haveFrame = false;
}

// Opens the game's shared textures and (re)creates the swapchains when the game published a new set.
bool SyncShared() {
    HANDLE h[kSlots];
    UINT ew, eh, hw, hh;
    uint32_t gen;
    {
        std::lock_guard<std::mutex> l(S.m);
        gen = S.gen;
        if (!gen || gen == g_openGen) return g_openGen != 0;
        memcpy(h, S.handles, sizeof(h));
        ew = S.eyeW; eh = S.eyeH; hw = S.hudW; hh = S.hudH;
    }
    CloseShared();
    for (int i = 0; i < kSlots; i++) {
        if (FAILED(g_dev->OpenSharedResource(h[i], __uuidof(ID3D11Texture2D), (void**)&g_open[i].tex)) ||
            FAILED(g_open[i].tex->QueryInterface(__uuidof(IDXGIKeyedMutex), (void**)&g_open[i].mx))) {
            LOGE("xr: cannot open shared slot %d (game and headset on different GPUs?)", i);
            CloseShared();
            return false;
        }
    }
    if (ew != g_eyeW || eh != g_eyeH || !g_eye[0].h) {
        if (!CreateSwap(g_eye[0], ew, eh) || !CreateSwap(g_eye[1], ew, eh)) return false;
        g_eyeW = ew; g_eyeH = eh;
    }
    if (hw != g_hudW || hh != g_hudH || !g_hud.h) {
        if (!CreateSwap(g_hud, hw, hh)) return false;
        g_hudW = hw; g_hudH = hh;
    }
    g_openGen = gen;
    LOGI("xr: opened shared set gen %u (eye %ux%u, hud %ux%u)", gen, ew, eh, hw, hh);
    return true;
}

// ---- copy with optional vertical flip (Unity renders into D3D render textures upside down)
const char kBlitHlsl[] =
    "Texture2D<float4> src : register(t0);\n"
    // rect = x, y, w, h in the atlas; flags.x = flip Y, .y = flip X, .z = the source view decodes sRGB; extra.x = sharpen
    "cbuffer C : register(b0) { int4 rect; int4 flags; float4 extra; };\n"
    "float4 vs(uint id : SV_VertexID) : SV_Position {\n"
    "  float2 p = float2((id << 1) & 2, id & 2);\n"
    "  return float4(p * float2(2, -2) + float2(-1, 1), 0, 1); }\n"
    "float3 toGamma(float3 c) { return c <= 0.0031308 ? c * 12.92 : 1.055 * pow(c, 1.0 / 2.4) - 0.055; }\n"
    "float3 toLinear(float3 c) { return c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4); }\n"
    "float3 G(int2 q) { q = clamp(q, int2(0, 0), rect.zw - 1); float3 c = src.Load(int3(rect.xy + q, 0)).rgb;\n"
    "  return flags.z != 0 ? toGamma(c) : c; }\n"
    // LumaSharpen (CeeJay.dk 'normal' pattern): 3x3 [1 2 1] blur, luma only,
    // clamped (no halos), on the gamma-encoded colour - same as XrBridgeHost's.
    "float3 LumaSharpen(float3 ori, int2 q) {\n"
    "  float3 blur = (ori * 4 + (G(q + int2(1, 0)) + G(q - int2(1, 0)) + G(q + int2(0, 1)) + G(q - int2(0, 1))) * 2 +\n"
    "                G(q + int2(1, 1)) + G(q - int2(1, 1)) + G(q + int2(1, -1)) + G(q - int2(1, -1))) / 16;\n"
    "  const float sharpClamp = 0.035;\n"
    "  float3 strengthLuma = float3(0.2126, 0.7152, 0.0722) * extra.x * (0.5 / sharpClamp);\n"
    "  float sharpLuma = saturate(dot(ori - blur, strengthLuma) + 0.5);\n"
    "  sharpLuma = (sharpClamp * 2.0) * sharpLuma - sharpClamp;\n"
    "  return ori + sharpLuma; }\n"
    "float4 ps(float4 pos : SV_Position) : SV_Target {\n"
    "  int2 q = int2(pos.xy);\n"
    "  if (flags.x != 0) q.y = rect.w - 1 - q.y;\n"
    "  if (flags.y != 0) q.x = rect.z - 1 - q.x;\n"
    "  float4 c = src.Load(int3(rect.x + q.x, rect.y + q.y, 0));\n"
    "  if (extra.x > 0) { float3 g = saturate(LumaSharpen(flags.z != 0 ? toGamma(c.rgb) : c.rgb, q));\n"
    "    c.rgb = flags.z != 0 ? toLinear(g) : g; }\n"
    "  return c; }\n";

bool InitBlit() {
    HMODULE dc = LoadLibraryW(L"d3dcompiler_47.dll");
    auto compile = dc ? (pD3DCompile)GetProcAddress(dc, "D3DCompile") : nullptr;
    if (!compile) { LOGE("xr: d3dcompiler_47.dll not available - images will not be flipped"); return false; }
    ID3DBlob *vsb = nullptr, *psb = nullptr, *err = nullptr;
    if (FAILED(compile(kBlitHlsl, sizeof(kBlitHlsl) - 1, "blit", nullptr, nullptr, "vs", "vs_5_0", 0, 0, &vsb, &err)) ||
        FAILED(compile(kBlitHlsl, sizeof(kBlitHlsl) - 1, "blit", nullptr, nullptr, "ps", "ps_5_0", 0, 0, &psb, &err))) {
        LOGE("xr: blit shader compile failed: %s", err ? (const char*)err->GetBufferPointer() : "?");
        if (err) err->Release();
        if (vsb) vsb->Release();
        return false;
    }
    g_dev->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &g_vs);
    g_dev->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &g_ps);
    vsb->Release(); psb->Release();
    D3D11_BUFFER_DESC bd{48, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
    g_dev->CreateBuffer(&bd, nullptr, &g_cb);
    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID; rd.CullMode = D3D11_CULL_NONE; rd.DepthClipEnable = TRUE;
    g_dev->CreateRasterizerState(&rd, &g_rs);
    g_blitOk = g_vs && g_ps && g_cb && g_rs;
    LOGI("xr: flip/copy shader %s", g_blitOk ? "ready" : "FAILED");
    return g_blitOk;
}

void ReleaseBlit() {
    for (auto& a : g_srv) for (auto*& v : a) Rel(v);
    Rel(g_vs); Rel(g_ps); Rel(g_cb); Rel(g_rs);
    g_blitOk = false;
}

ID3D11ShaderResourceView* SlotSrv(int slot, ID3D11Texture2D* tex, bool srgb) {
    ID3D11ShaderResourceView*& v = g_srv[slot][srgb ? 1 : 0];
    if (!v) {
        D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
        sd.Format = srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
        sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        sd.Texture2D.MipLevels = 1;
        if (FAILED(g_dev->CreateShaderResourceView(tex, &sd, &v))) { LOGE("xr: SRV on shared slot %d failed", slot); v = nullptr; }
    }
    return v;
}

// ------------------------------------------------------------------ headset recorder (vrkit_record)
// Same scheme as XrBridgeHost (Xuan-Yuan Sword): while recording, every fetched frame's eye / HUD / settings images are
// copied into private textures; every headset frame submits them with the layer poses (the swapchain images are
// released right after the copy, so they can't be used later).
std::atomic<float> g_sharpen{0.f};
std::atomic<uint32_t> g_outDumpReq{0};
uint32_t g_outDumpDone = 0;
bool SaveTextureBmp(ID3D11Texture2D* t, const std::wstring& path);
bool g_recInit = false;
ID3D11Texture2D* g_recTex[4] = {};   // left, right, HUD, settings menu
ID3D11Texture2D* g_recBlack = nullptr;
uint64_t g_recLastSeq = 0;
std::atomic<uint32_t> g_recordReq{0};
uint32_t g_recLastReq = 0;
void RecKeep(int i, ID3D11Texture2D* img) {
    if (!g_recInit || i < 0 || !vrkit::record::Wanted() || !img) return;
    D3D11_TEXTURE2D_DESC d; img->GetDesc(&d);
    if (g_recTex[i]) {
        D3D11_TEXTURE2D_DESC c; g_recTex[i]->GetDesc(&c);
        if (c.Width != d.Width || c.Height != d.Height || c.Format != d.Format) Rel(g_recTex[i]);
    }
    if (!g_recTex[i]) {
        D3D11_TEXTURE2D_DESC c = d;
        c.MipLevels = 1; c.ArraySize = 1; c.SampleDesc = {1, 0}; c.Usage = D3D11_USAGE_DEFAULT;
        c.BindFlags = D3D11_BIND_SHADER_RESOURCE; c.CPUAccessFlags = 0; c.MiscFlags = 0;
        if (FAILED(g_dev->CreateTexture2D(&c, nullptr, &g_recTex[i]))) { g_recTex[i] = nullptr; return; }
    }
    g_ctx->CopySubresourceRegion(g_recTex[i], 0, 0, 0, 0, img, 0, nullptr);
}
ID3D11Texture2D* RecBlack() {
    if (g_recBlack) return g_recBlack;
    UINT w = g_eyeW ? g_eyeW : 1024, h = g_eyeH ? g_eyeH : 1024;
    D3D11_TEXTURE2D_DESC c{};
    c.Width = w; c.Height = h; c.MipLevels = 1; c.ArraySize = 1; c.Format = DXGI_FORMAT_R8G8B8A8_UNORM; c.SampleDesc = {1, 0};
    c.Usage = D3D11_USAGE_DEFAULT; c.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    std::vector<uint32_t> px((size_t)w * h, 0xFF000000u);
    D3D11_SUBRESOURCE_DATA sd{px.data(), w * 4, 0};
    if (FAILED(g_dev->CreateTexture2D(&c, &sd, &g_recBlack))) g_recBlack = nullptr;
    return g_recBlack;
}
vrkit::record::Pose RecPose(const XrPosef& p) {   // NOT the XrPosef layout: field by field
    vrkit::record::Pose r;
    r.px = p.position.x; r.py = p.position.y; r.pz = p.position.z;
    r.qx = p.orientation.x; r.qy = p.orientation.y; r.qz = p.orientation.z; r.qw = p.orientation.w;
    return r;
}
void RecRelease() {
    if (g_recInit) vrkit::record::ShutdownD3D11();   // device objects go with g_dev; the recorder core stays
    for (auto& t : g_recTex) Rel(t);
    Rel(g_recBlack);
}

void CopyToSwap(Swap& s, int slot, ID3D11Texture2D* src, UINT x, UINT y, UINT w, UINT h, bool flipY, bool flipX,
                float sharpen = 0.f, int recIdx = -1) {
    uint32_t idx = 0;
    XrSwapchainImageAcquireInfo ai{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
    if (XR_FAILED(xrAcquireSwapchainImage(s.h, &ai, &idx))) return;
    XrSwapchainImageWaitInfo wi{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
    wi.timeout = 100000000;
    if (XR_SUCCEEDED(xrWaitSwapchainImage(s.h, &wi))) {
        ID3D11ShaderResourceView* srv = g_blitOk ? SlotSrv(slot, src, s.srgbView) : nullptr;
        if (srv && !s.rtv[idx]) {
            D3D11_RENDER_TARGET_VIEW_DESC rd{};
            rd.Format = s.srgbView ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
            rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
            if (FAILED(g_dev->CreateRenderTargetView(s.img[idx].texture, &rd, &s.rtv[idx]))) s.rtv[idx] = nullptr;
        }
        if (srv && s.rtv[idx]) {
            struct { int r[4]; int f[4]; float e[4]; } cb = {{(int)x, (int)y, (int)w, (int)h}, {flipY ? 1 : 0, flipX ? 1 : 0, s.srgbView ? 1 : 0, 0},
                                                         {sharpen, 0, 0, 0}};
            g_ctx->UpdateSubresource(g_cb, 0, nullptr, &cb, 0, 0);
            D3D11_VIEWPORT vp{0, 0, (float)w, (float)h, 0, 1};
            g_ctx->OMSetRenderTargets(1, &s.rtv[idx], nullptr);
            g_ctx->OMSetBlendState(nullptr, nullptr, 0xffffffff);
            g_ctx->OMSetDepthStencilState(nullptr, 0);
            g_ctx->RSSetViewports(1, &vp);
            g_ctx->RSSetState(g_rs);
            g_ctx->IASetInputLayout(nullptr);
            g_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            g_ctx->VSSetShader(g_vs, nullptr, 0);
            g_ctx->PSSetShader(g_ps, nullptr, 0);
            g_ctx->PSSetConstantBuffers(0, 1, &g_cb);
            g_ctx->PSSetShaderResources(0, 1, &srv);
            g_ctx->Draw(3, 0);
            ID3D11ShaderResourceView* none = nullptr;
            g_ctx->PSSetShaderResources(0, 1, &none);
            g_ctx->OMSetRenderTargets(0, nullptr, nullptr);
        } else {
            D3D11_BOX b{x, y, 0, x + w, y + h, 1};
            g_ctx->CopySubresourceRegion(s.img[idx].texture, 0, 0, 0, 0, src, 0, &b);
        }
        RecKeep(recIdx, s.img[idx].texture);
        // F11 also saves the left eye exactly as submitted (after LumaSharpen / flips): <prefix>_dump_<n>_left_out.bmp
        uint32_t want = g_outDumpReq.load();
        if (recIdx == 0 && want != g_outDumpDone) {
            g_outDumpDone = want;
            wchar_t p[MAX_PATH];
            swprintf(p, MAX_PATH, L"%s\\%s_dump_%u_left_out.bmp", g_set.dumpDir.c_str(), g_set.dumpPrefix.c_str(), want);
            LOGI("xr: submitted left eye %ls %s (sharpen %.2f)", p, SaveTextureBmp(s.img[idx].texture, p) ? "saved" : "FAILED", sharpen);
        }
    }
    XrSwapchainImageReleaseInfo ri{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
    xrReleaseSwapchainImage(s.h, &ri);
}

bool WriteBmp(const wchar_t* path, const uint8_t* px, unsigned w, unsigned h, unsigned pitch, bool flipY) {
    FILE* f = _wfopen(path, L"wb");
    if (!f) return false;
    BITMAPFILEHEADER fh{};
    BITMAPINFOHEADER ih{};
    ih.biSize = sizeof(ih); ih.biWidth = (LONG)w; ih.biHeight = -(LONG)h; ih.biPlanes = 1; ih.biBitCount = 32;
    ih.biCompression = BI_RGB; ih.biSizeImage = w * h * 4;
    fh.bfType = 0x4D42; fh.bfOffBits = sizeof(fh) + sizeof(ih); fh.bfSize = fh.bfOffBits + ih.biSizeImage;
    fwrite(&fh, sizeof(fh), 1, f);
    fwrite(&ih, sizeof(ih), 1, f);
    std::vector<uint8_t> row(w * 4);
    for (unsigned y = 0; y < h; y++) {
        const uint8_t* s = px + (size_t)(flipY ? h - 1 - y : y) * pitch;
        for (unsigned x = 0; x < w; x++) { row[x * 4] = s[x * 4 + 2]; row[x * 4 + 1] = s[x * 4 + 1]; row[x * 4 + 2] = s[x * 4]; row[x * 4 + 3] = s[x * 4 + 3]; }
        fwrite(row.data(), row.size(), 1, f);
    }
    fclose(f);
    return true;
}

// Saves the slot's eye and HUD regions (call while holding the slot's mutex).
void DumpSlot(ID3D11Texture2D* atlas, uint32_t id) {
    D3D11_TEXTURE2D_DESC d{};
    atlas->GetDesc(&d);
    D3D11_TEXTURE2D_DESC sd = d;
    sd.Usage = D3D11_USAGE_STAGING; sd.BindFlags = 0; sd.MiscFlags = 0; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D* st = nullptr;
    if (FAILED(g_dev->CreateTexture2D(&sd, nullptr, &st))) return;
    g_ctx->CopyResource(st, atlas);
    D3D11_MAPPED_SUBRESOURCE m{};
    if (SUCCEEDED(g_ctx->Map(st, 0, D3D11_MAP_READ, 0, &m))) {
        const uint8_t* p = (const uint8_t*)m.pData;
        struct { const wchar_t* n; UINT x, y, w, h; bool flip; } parts[] = {
            {L"left", 0, 0, g_eyeW, g_eyeH, g_set.flipEyesY}, {L"right", g_eyeW, 0, g_eyeW, g_eyeH, g_set.flipEyesY},
            {L"hud", 0, g_eyeH, g_hudW, g_hudH, g_set.flipHudY}};
        for (auto& pt : parts) {
            wchar_t path[MAX_PATH];
            swprintf(path, MAX_PATH, L"%s\\%s_dump_%u_%s.bmp", g_set.dumpDir.c_str(), g_set.dumpPrefix.c_str(), id, pt.n);
            bool ok = WriteBmp(path, p + (size_t)pt.y * m.RowPitch + pt.x * 4, pt.w, pt.h, m.RowPitch, pt.flip);
            LOGI("xr: dump %ls %ux%u %s", path, pt.w, pt.h, ok ? "saved" : "FAILED");
        }
        g_ctx->Unmap(st, 0);
    }
    st->Release();
}

// Copies the newest game frame (if there is a new one) into the swapchains.
void FetchFrame() {
    if (!SyncShared()) return;
    int slot;
    uint32_t seq, dumpReq;
    {
        std::lock_guard<std::mutex> l(S.m);
        slot = S.latest;
        seq = S.submitSeq;
        dumpReq = S.dumpReq;
    }
    if (slot < 0 || seq == g_lastSeq) return;
    int expect = SLOT_READY;
    if (!g_slotState[slot].compare_exchange_strong(expect, SLOT_XR)) return;   // the game took it back for a newer frame
    if (TimedAcquire(g_open[slot].mx, 1, 100, "XR", slot) != S_OK) { g_slotState[slot] = SLOT_READY; return; }
    if (g_meta[slot].gen == g_openGen) {
        g_shown = g_meta[slot].fi;
        ID3D11Texture2D* t = g_open[slot].tex;
        const float sh = g_sharpen.load();
        if (dumpReq != g_lastDump) g_outDumpReq = dumpReq;
        CopyToSwap(g_eye[0], slot, t, 0, 0, g_eyeW, g_eyeH, g_set.flipEyesY, g_set.flipEyesX, sh, 0);
        CopyToSwap(g_eye[1], slot, t, g_eyeW, 0, g_eyeW, g_eyeH, g_set.flipEyesY, g_set.flipEyesX, sh, 1);
        CopyToSwap(g_hud, slot, t, 0, g_eyeH, g_hudW, g_hudH, g_set.flipHudY, g_set.flipHudX, 0.f, 2);
        if (dumpReq != g_lastDump) { g_lastDump = dumpReq; DumpSlot(t, dumpReq); }
        g_haveFrame = true;
        g_lastSeq = seq;
        st_xrNew++;
    }
    g_open[slot].mx->ReleaseSync(0);
    expect = SLOT_XR;
    g_slotState[slot].compare_exchange_strong(expect, SLOT_FREE);
}

bool DoRecenter(XrTime t) {
    XrSpaceLocation loc{XR_TYPE_SPACE_LOCATION};
    if (XR_FAILED(xrLocateSpace(g_view, g_local, t, &loc)) || !(loc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT)) return false;
    const XrQuaternionf& q = loc.pose.orientation;
    // forward = q * (0,0,-1)
    float fx = -(2 * (q.x * q.z + q.w * q.y)), fz = -(1 - 2 * (q.x * q.x + q.y * q.y));
    float yaw = atan2f(-fx, -fz);
    g_base.orientation = {0, sinf(yaw * 0.5f), 0, cosf(yaw * 0.5f)};
    g_base.position = (loc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) ? loc.pose.position : XrVector3f{0, 0, 0};
    LOGI("xr: recentred (yaw %.1f deg, pos %.2f %.2f %.2f)", yaw * 57.2958f, g_base.position.x, g_base.position.y, g_base.position.z);
    return true;
}

void HandleEvents() {
    XrEventDataBuffer ev{XR_TYPE_EVENT_DATA_BUFFER};
    while (xrPollEvent(g_inst, &ev) == XR_SUCCESS) {
        if (ev.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
            auto* e = (XrEventDataSessionStateChanged*)&ev;
            g_state = e->state;
            LOGI("xr: session state %d", (int)g_state);
            if (g_state == XR_SESSION_STATE_READY) {
                XrSessionBeginInfo bi{XR_TYPE_SESSION_BEGIN_INFO};
                bi.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                if (XR_SUCCEEDED(xrBeginSession(g_sess, &bi))) { g_running = true; g_needRecenter = true; SetState("running"); }
            } else if (g_state == XR_SESSION_STATE_STOPPING) {
                xrEndSession(g_sess);
                g_running = false;
                SetState("stopped");
            } else if (g_state == XR_SESSION_STATE_EXITING || g_state == XR_SESSION_STATE_LOSS_PENDING) {
                g_running = false;
                SetState(g_state == XR_SESSION_STATE_EXITING ? "exiting" : "session lost");
            } else if (g_state == XR_SESSION_STATE_FOCUSED) {
                SetState("focused");
            } else if (g_state == XR_SESSION_STATE_VISIBLE) {
                SetState("visible");
            }
        } else if (ev.type == XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING) {
            g_needRecenter = true;
        } else if (ev.type == XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING) {
            g_running = false;
            SetState("instance lost");
        }
        ev = {XR_TYPE_EVENT_DATA_BUFFER};
    }
}

// ---- menu image dumps (settings menu pictures and "Dump all menu pages + settings")
std::atomic<uint32_t> g_menuShotReq{0}, g_menuPagesReq{0};
uint32_t g_menuShotDone = 0, g_menuPagesDone = 0;
struct PageDump { bool active = false; int page = 0, part = 0, wait = 0, savedPage = 0, savedSel = 0, n = 0; } g_pd;
bool SaveTextureBmp(ID3D11Texture2D* t, const std::wstring& path);
bool SaveMenuTexture(const std::wstring& path) { return SaveTextureBmp(vrkit::menu::Texture(), path); }
bool SaveTextureBmp(ID3D11Texture2D* t, const std::wstring& path) {
    if (!t) return false;
    D3D11_TEXTURE2D_DESC d{};
    t->GetDesc(&d);
    D3D11_TEXTURE2D_DESC sd = d;
    sd.Usage = D3D11_USAGE_STAGING; sd.BindFlags = 0; sd.MiscFlags = 0; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D* st = nullptr;
    if (FAILED(g_dev->CreateTexture2D(&sd, nullptr, &st))) return false;
    g_ctx->CopyResource(st, t);
    D3D11_MAPPED_SUBRESOURCE m{};
    bool ok = false;
    if (SUCCEEDED(g_ctx->Map(st, 0, D3D11_MAP_READ, 0, &m))) {
        // premultiplied RGBA: composite over black so the picture looks like the panel in the headset
        std::vector<uint8_t> px((size_t)d.Width * d.Height * 4);
        for (UINT y = 0; y < d.Height; y++) {
            const uint8_t* s = (const uint8_t*)m.pData + (size_t)y * m.RowPitch;
            uint8_t* o = px.data() + (size_t)y * d.Width * 4;
            for (UINT x = 0; x < d.Width * 4; x += 4) { o[x] = s[x]; o[x + 1] = s[x + 1]; o[x + 2] = s[x + 2]; o[x + 3] = 255; }
        }
        g_ctx->Unmap(st, 0);
        ok = WriteBmp(path.c_str(), px.data(), d.Width, d.Height, d.Width * 4, false);
    }
    st->Release();
    return ok;
}
std::string SafeName(const std::string& s) { std::string r; for (char c : s) r += (isalnum((unsigned char)c) ? c : '_'); return r; }
void MenuDumpStep() {
    uint32_t shot = g_menuShotReq.load();
    if (shot != g_menuShotDone) {
        g_menuShotDone = shot;
        wchar_t p[MAX_PATH];
        swprintf(p, MAX_PATH, L"%s\\%s_menu_%u.bmp", g_set.dumpDir.c_str(), g_set.dumpPrefix.c_str(), shot);
        LOGI("xr: menu image %ls %s", p, SaveMenuTexture(p) ? "saved" : "FAILED");
    }
    uint32_t pr = g_menuPagesReq.load();
    if (pr != g_menuPagesDone && !g_pd.active) {
        g_menuPagesDone = pr;
        g_pd = {};
        g_pd.active = true;
        vrkit::menu::core::GetPage(g_pd.savedPage, g_pd.savedSel);
        vrkit::menu::core::SetPage(0, 0);
        g_pd.wait = 3;
        CreateDirectoryW((g_set.dumpDir + L"\\menu_pages").c_str(), nullptr);
        return;
    }
    if (!g_pd.active) return;
    if (g_pd.wait-- > 0) return;   // the texture must be drawn with the new page first
    auto pages = vrkit::Options::Get().Pages();
    if (g_pd.page < (int)pages.size()) {
        char name[160];
        snprintf(name, sizeof(name), "%02d_%s%s.bmp", g_pd.page + 1, SafeName(pages[g_pd.page]).c_str(), g_pd.part ? "_1" : "");
        std::wstring path = g_set.dumpDir + L"\\menu_pages\\" + std::wstring(name, name + strlen(name));
        if (SaveMenuTexture(path)) g_pd.n++;
        if (!g_pd.part && vrkit::menu::core::RowCount(g_pd.page) > 9) { g_pd.part = 1; vrkit::menu::core::SetPage(g_pd.page, 1000); }
        else { g_pd.part = 0; g_pd.page++; vrkit::menu::core::SetPage(g_pd.page, 0); }
        g_pd.wait = 3;
    }
    if (g_pd.page >= (int)pages.size()) {
        vrkit::menu::core::SetPage(g_pd.savedPage, g_pd.savedSel);
        LOGI("xr: %d menu images of %zu pages written to %ls\\menu_pages", g_pd.n, pages.size(), g_set.dumpDir.c_str());
        g_pd.active = false;
    }
}

// Settings menu (vrkit) on the XR thread: draws with our device; returns true and fills the quad while open.
bool UpdateSettingsMenu(XrCompositionLayerQuad& q, XrTime t) {
    if (!g_set.settingsMenu || !g_menuAllowed || g_menuFailed) return false;
    if (!g_menuInit) {
        vrkit::menu::Settings ms;
        ms.title = g_set.menuTitle;
        ms.configPath = g_set.configPath;
        ms.statusLine = g_set.menuStatus;
        // In the game's style (anima_theme.cpp): ink-brush bands, ivory small caps, ember-orange selection.
        ms.loadFonts = [](ImGuiIO& io) { return (!g_set.menuGameStyle || *g_set.menuGameStyle) && anima_theme::LoadFonts(io); };
        ms.drawFrame = [](const vrkit::menu::FrameState& fs) {
            if (g_set.menuGameStyle && !*g_set.menuGameStyle) return false;
            if (!anima_theme::FontsLoaded()) return false;
            anima_theme::Draw(fs, g_set.menuTitle, g_set.menuStatus ? g_set.menuStatus() : std::string());
            return true;
        };
        if (!vrkit::menu::Init(g_dev, g_ctx, ms) || !CreateSwap(g_menuSwap, vrkit::menu::Width(), vrkit::menu::Height())) {
            LOGE("xr: settings menu unavailable");
            g_menuFailed = true;
            return false;
        }
        g_menuInit = true;
        LOGI("xr: settings menu ready (hold L3+R3 or press Insert)");
    }
    bool open = vrkit::menu::Update();
    if (open != g_menuOpen.load()) {
        LOGI("xr: settings menu %s", open ? "opened" : "closed");
        if (open) {
            // Anchor it in the room in front of where the head points now (yaw only, so it stays upright).
            XrSpaceLocation loc{XR_TYPE_SPACE_LOCATION};
            XrPosef head = Identity();
            if (XR_SUCCEEDED(xrLocateSpace(g_view, g_local, t, &loc)) && (loc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT)) {
                const XrQuaternionf& o = loc.pose.orientation;
                float fx = -(2 * (o.x * o.z + o.w * o.y)), fz = -(1 - 2 * (o.x * o.x + o.y * o.y));
                float yaw = atan2f(-fx, -fz);
                head.orientation = {0, sinf(yaw * 0.5f), 0, cosf(yaw * 0.5f)};
                if (loc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) head.position = loc.pose.position;
            }
            XrPosef off = Identity();
            off.position = {0, 0, -g_set.settingsMenuDistance};
            g_menuPose = PoseMul(head, off);
        }
    }
    g_menuOpen = open;
    if (!open) {
        if (g_pd.active) { LOGW("xr: menu closed during the page dump (%d images written)", g_pd.n); g_pd.active = false; }
        return false;
    }
    uint32_t idx = 0;
    XrSwapchainImageAcquireInfo ai{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
    if (XR_FAILED(xrAcquireSwapchainImage(g_menuSwap.h, &ai, &idx))) return false;
    XrSwapchainImageWaitInfo wi{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
    wi.timeout = 100000000;
    if (XR_SUCCEEDED(xrWaitSwapchainImage(g_menuSwap.h, &wi))) {
        g_ctx->CopyResource(g_menuSwap.img[idx].texture, vrkit::menu::Texture());
        RecKeep(3, g_menuSwap.img[idx].texture);
    }
    MenuDumpStep();
    XrSwapchainImageReleaseInfo ri{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
    xrReleaseSwapchainImage(g_menuSwap.h, &ri);
    float w = g_set.settingsMenuSize, h = w * vrkit::menu::Height() / (float)vrkit::menu::Width();
    q = {XR_TYPE_COMPOSITION_LAYER_QUAD};
    q.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;   // premultiplied
    if (g_set.settingsMenuFollowHead) {
        q.space = g_view;
        q.pose = Identity();
        q.pose.position = {0, 0, -g_set.settingsMenuDistance};
    } else {
        q.space = g_local;   // fixed in the room
        q.pose = g_menuPose;
    }
    q.subImage.swapchain = g_menuSwap.h;
    q.subImage.imageRect = {{0, 0}, {(int32_t)g_menuSwap.w, (int32_t)g_menuSwap.hgt}};
    q.size = {w, h};
    return true;
}

void Frame() {
    XrFrameWaitInfo wi{XR_TYPE_FRAME_WAIT_INFO};
    XrFrameState fs{XR_TYPE_FRAME_STATE};
    double tw0 = perf::NowMs();
    if (XR_FAILED(xrWaitFrame(g_sess, &wi, &fs))) { Sleep(10); return; }
    watchdog::Beat(watchdog::kXr, "XR");
    double tw1 = perf::NowMs();
    g_beat++;
    SetEvent(g_beatEvt);
    {
        std::lock_guard<std::mutex> l(g_pm);
        p_wait.add(tw1 - tw0);
        p_periodMs = fs.predictedDisplayPeriod / 1e6;
        if (p_lastWaitDone) {
            double iv = tw1 - p_lastWaitDone;
            p_interval.add(iv);
            if (p_periodMs > 0 && iv > 1.5 * p_periodMs) p_late++;
        }
        p_lastWaitDone = tw1;
    }
    XrFrameBeginInfo bi{XR_TYPE_FRAME_BEGIN_INFO};
    if (XR_FAILED(xrBeginFrame(g_sess, &bi))) return;
    st_xrFrames++;

    uint32_t rc;
    {
        std::lock_guard<std::mutex> l(S.m);
        rc = S.recenterReq;
    }
    if (rc != g_lastRecenter || g_needRecenter) { if (DoRecenter(fs.predictedDisplayTime)) { g_lastRecenter = rc; g_needRecenter = false; } }

    // Poses for the game (predicted for this display time; the game renders roughly one headset frame later).
    XrViewLocateInfo vli{XR_TYPE_VIEW_LOCATE_INFO};
    vli.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
    vli.displayTime = fs.predictedDisplayTime + fs.predictedDisplayPeriod;
    vli.space = g_local;
    XrViewState vs{XR_TYPE_VIEW_STATE};
    XrView views[2] = {{XR_TYPE_VIEW}, {XR_TYPE_VIEW}};
    uint32_t vc = 0;
    if (XR_SUCCEEDED(xrLocateViews(g_sess, &vli, &vs, 2, &vc, views)) && (vs.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT)) {
        PoseLog(views, vli.displayTime);
        DebugViews(views);
        static bool s_fovLogged = false;
        if (!s_fovLogged) {
            s_fovLogged = true;
            for (int e = 0; e < 2; e++)
                LOGI("xr: eye %d fov L %.1f R %.1f U %.1f D %.1f deg", e, views[e].fov.angleLeft * 57.29578f,
                     views[e].fov.angleRight * 57.29578f, views[e].fov.angleUp * 57.29578f, views[e].fov.angleDown * 57.29578f);
        }
        ParallelViews(views);
        XrPosef inv = PoseInv(g_base);
        std::lock_guard<std::mutex> l(S.m);
        for (int e = 0; e < 2; e++) {
            S.pose[e] = FromXr(PoseMul(inv, views[e].pose));
            S.fov[e] = {views[e].fov.angleLeft, views[e].fov.angleRight, views[e].fov.angleUp, views[e].fov.angleDown};
        }
        S.time = vli.displayTime;
        S.ready = true;
    }

    std::vector<XrCompositionLayerBaseHeader*> layers;
    XrCompositionLayerProjection proj{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
    XrCompositionLayerProjectionView pv[2] = {{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW}, {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW}};
    XrCompositionLayerQuad quad{XR_TYPE_COMPOSITION_LAYER_QUAD};
    if (fs.shouldRender) {
        uint32_t before = st_xrNew;
        double tc0 = perf::NowMs();
        FetchFrame();
        if (st_xrNew != before) { std::lock_guard<std::mutex> l(g_pm); p_copy.add(perf::NowMs() - tc0); }
        if (!g_haveFrame) st_xrNone++;
    }
    if (fs.shouldRender && g_haveFrame) {
        float hd, hwid, hy, md, mw;
        bool follow;
        {
            std::lock_guard<std::mutex> l(S.m);
            hd = S.hudDistance; hwid = S.hudWidth; hy = S.hudOffsetY; md = S.menuDistance; mw = S.menuWidth; follow = S.hudFollowHead;
        }
        bool menu = (g_shown.flags & FRAME_MENU_MODE) != 0;
        if (!menu) {
            for (int e = 0; e < 2; e++) {
                pv[e].pose = PoseMul(g_base, ToXr(g_shown.pose[e]));   // the pose this image was rendered with
                pv[e].fov = {g_shown.fov[e].left, g_shown.fov[e].right, g_shown.fov[e].up, g_shown.fov[e].down};
                pv[e].subImage.swapchain = g_eye[e].h;
                pv[e].subImage.imageRect = {{0, 0}, {(int32_t)g_eyeW, (int32_t)g_eyeH}};
            }
            proj.space = g_local;
            proj.viewCount = 2;
            proj.views = pv;
            layers.push_back((XrCompositionLayerBaseHeader*)&proj);
        }
        if (menu || (g_shown.flags & FRAME_HUD_VISIBLE)) {
            float d = menu ? md : hd, w = menu ? mw : hwid;
            quad.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;   // premultiplied
            quad.subImage.swapchain = g_hud.h;
            quad.subImage.imageRect = {{0, 0}, {(int32_t)g_hudW, (int32_t)g_hudH}};
            quad.size = {w, w * g_hudH / (float)g_hudW};
            XrPosef local = Identity();
            local.position = {0, menu ? 0.f : hy, -d};
            if (follow && !menu) { quad.space = g_view; quad.pose = local; }
            else { quad.space = g_local; quad.pose = PoseMul(g_base, local); }
            layers.push_back((XrCompositionLayerBaseHeader*)&quad);
        }
    }
    XrCompositionLayerQuad menuQuad{XR_TYPE_COMPOSITION_LAYER_QUAD};
    const bool setOn = fs.shouldRender && UpdateSettingsMenu(menuQuad, fs.predictedDisplayTime);
    if (setOn) layers.push_back((XrCompositionLayerBaseHeader*)&menuQuad);   // on top
    if (g_recInit) {
        uint32_t req = g_recordReq.load();
        if (req != g_recLastReq) {
            g_recLastReq = req;
            if (vrkit::record::IsRecording() || vrkit::record::ClipRunning()) vrkit::record::Stop();
            else vrkit::record::RecordClip(vrkit::record::Config().clipSec, nullptr);
        }
        const bool menu = (g_shown.flags & FRAME_MENU_MODE) != 0;
        ID3D11Texture2D* L = menu ? (vrkit::record::Wanted() ? RecBlack() : nullptr) : g_recTex[0];
        ID3D11Texture2D* R = menu ? L : g_recTex[1];
        if (vrkit::record::Wanted() && fs.shouldRender && g_haveFrame && L && R) {
            vrkit::record::FrameInfo fi;
            fi.displayTimeNs = fs.predictedDisplayTime;
            fi.gameFrame = g_lastSeq;
            fi.newGameFrame = g_lastSeq != g_recLastSeq;
            g_recLastSeq = g_lastSeq;
            XrPosef eyeP[2];
            for (int e = 0; e < 2; ++e) {
                eyeP[e] = PoseMul(g_base, ToXr(g_shown.pose[e]));
                fi.eye[e] = RecPose(eyeP[e]);
                fi.fov[e] = {g_shown.fov[e].left, g_shown.fov[e].right, g_shown.fov[e].up, g_shown.fov[e].down};
            }
            fi.head = fi.rendered = fi.eye[0];
            vrkit::record::OverlayD3D11 ov[2];
            int nov = 0;
            auto addQuad = [&](ID3D11Texture2D* tex, XrPosef qp, XrSpace sp, XrExtent2Df size) {
                if (!tex || nov >= 2) return;
                if (sp == g_view) {   // head-locked: head ~ midway between the eyes
                    XrPosef head = eyeP[0];
                    head.position = {(eyeP[0].position.x + eyeP[1].position.x) * 0.5f, (eyeP[0].position.y + eyeP[1].position.y) * 0.5f,
                                     (eyeP[0].position.z + eyeP[1].position.z) * 0.5f};
                    qp = PoseMul(head, qp);
                }
                vrkit::record::OverlayD3D11& o = ov[nov];
                o.tex = tex;
                o.where.premultiplied = true;
                bool any = false;
                for (int e = 0; e < 2; ++e) {
                    o.where.eye[e] = vrkit::record::QuadToEyeRect(RecPose(qp), size.width, size.height, fi.eye[e], fi.fov[e], o.where.r[e]);
                    any |= o.where.eye[e];
                }
                if (any) ++nov;
            };
            if (quad.subImage.swapchain) addQuad(g_recTex[2], quad.pose, quad.space, quad.size);
            if (setOn) addQuad(g_recTex[3], menuQuad.pose, menuQuad.space, menuQuad.size);
            vrkit::record::EyeD3D11 el{L, {}}, er{R, {}};
            vrkit::record::SubmitEyesD3D11(g_ctx, el, er, fi, nov ? ov : nullptr, nov);
        }
    }
    XrFrameEndInfo ei{XR_TYPE_FRAME_END_INFO};
    ei.displayTime = fs.predictedDisplayTime;
    ei.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    ei.layerCount = (uint32_t)layers.size();
    ei.layers = layers.data();
    double te0 = perf::NowMs();
    XrResult r = xrEndFrame(g_sess, &ei);
    { std::lock_guard<std::mutex> l(g_pm); p_end.add(perf::NowMs() - te0); }
    if (XR_FAILED(r)) LOGW("xr: xrEndFrame %d", (int)r);
}

void TearDown() {
    RecRelease();
    CloseShared();
    DestroySwap(g_eye[0]); DestroySwap(g_eye[1]); DestroySwap(g_hud); DestroySwap(g_menuSwap);
    if (g_menuInit) { vrkit::menu::Shutdown(); g_menuInit = false; }
    g_menuOpen = false;
    g_eyeW = g_eyeH = g_hudW = g_hudH = 0;
    if (g_view) xrDestroySpace(g_view);
    if (g_local) xrDestroySpace(g_local);
    if (g_sess) xrDestroySession(g_sess);
    g_view = g_local = XR_NULL_HANDLE;
    g_sess = XR_NULL_HANDLE;
    ReleaseBlit();
    Rel(g_ctx); Rel(g_dev);
    g_running = false;
    std::lock_guard<std::mutex> l(S.m);
    S.ready = false;
}

DWORD WINAPI XrThread(void*) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    while (!g_quit) {
        if (!g_inst && !InitInstance()) { Sleep(3000); continue; }
        if (!g_sess) {
            if (!InitSystemAndSession()) { TearDown(); Sleep(2000); continue; }
        }
        HandleEvents();
        if (g_state == XR_SESSION_STATE_EXITING || g_state == XR_SESSION_STATE_LOSS_PENDING) {
            TearDown();
            g_state = XR_SESSION_STATE_UNKNOWN;
            if (g_inst) { xrDestroyInstance(g_inst); g_inst = XR_NULL_HANDLE; }
            Sleep(2000);
            continue;
        }
        if (g_running) Frame();
        else Sleep(20);
    }
    if (g_running) xrRequestExitSession(g_sess);
    TearDown();
    if (g_inst) xrDestroyInstance(g_inst);
    return 0;
}

// ------------------------------------------------------------------------------------------- game side (render thread)
ID3D11Device* g_gdev = nullptr;
ID3D11DeviceContext* g_gctx = nullptr;
struct GSlot { ID3D11Texture2D* tex = nullptr; IDXGIKeyedMutex* mx = nullptr; };
GSlot g_gs[kSlots];
UINT g_gEyeW = 0, g_gEyeH = 0, g_gHudW = 0, g_gHudH = 0;
DXGI_FORMAT g_gFmt = DXGI_FORMAT_UNKNOWN;
uint32_t g_gGen = 0;
int g_gNext = 0;

DXGI_FORMAT AtlasFormat(DXGI_FORMAT f) {
    switch (f) {   // any member of the R8G8B8A8 family: the copy is bit-exact, the XR side decides how to read it
    case DXGI_FORMAT_R8G8B8A8_TYPELESS: case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        return DXGI_FORMAT_R8G8B8A8_TYPELESS;   // typeless so the XR side can view it as UNORM or SRGB
    default: return DXGI_FORMAT_UNKNOWN;
    }
}

bool EnsureGameSet(UINT ew, UINT eh, UINT hw, UINT hh, DXGI_FORMAT fmt) {
    if (g_gs[0].tex && ew == g_gEyeW && eh == g_gEyeH && hw == g_gHudW && hh == g_gHudH && fmt == g_gFmt) return true;
    for (auto& s : g_gs) { Rel(s.mx); Rel(s.tex); }
    D3D11_TEXTURE2D_DESC d{};
    d.Width = ew * 2 > hw ? ew * 2 : hw;
    d.Height = eh + hh;
    d.MipLevels = d.ArraySize = 1;
    d.Format = fmt;
    d.SampleDesc.Count = 1;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    d.MiscFlags = D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
    HANDLE hs[kSlots]{};
    for (int i = 0; i < kSlots; i++) {
        HRESULT hr = g_gdev->CreateTexture2D(&d, nullptr, &g_gs[i].tex);
        IDXGIResource* r = nullptr;
        if (SUCCEEDED(hr)) hr = g_gs[i].tex->QueryInterface(__uuidof(IDXGIKeyedMutex), (void**)&g_gs[i].mx);
        if (SUCCEEDED(hr)) hr = g_gs[i].tex->QueryInterface(__uuidof(IDXGIResource), (void**)&r);
        if (SUCCEEDED(hr)) { hr = r->GetSharedHandle(&hs[i]); r->Release(); }
        if (FAILED(hr)) { LOGE("xr: shared texture %ux%u fmt %d failed 0x%08lx", d.Width, d.Height, fmt, hr); return false; }
    }
    g_gEyeW = ew; g_gEyeH = eh; g_gHudW = hw; g_gHudH = hh; g_gFmt = fmt;
    std::lock_guard<std::mutex> l(S.m);
    g_gGen = ++S.gen;
    memcpy(S.handles, hs, sizeof(hs));
    S.eyeW = ew; S.eyeH = eh; S.hudW = hw; S.hudH = hh; S.atlasW = d.Width; S.atlasH = d.Height; S.fmt = fmt;
    S.latest = -1;
    for (auto& st : g_slotState) st = SLOT_FREE;   // new textures: key 0, nobody holds them
    st_recreated++;
    LOGI("xr: game shared set gen %u: eye %ux%u, hud %ux%u, atlas %ux%u", g_gGen, ew, eh, hw, hh, d.Width, d.Height);
    return true;
}


// ---- mouse pointer drawn into the HUD region of the atlas (the OS cursor never reaches a game texture).
// Drawn as horizontal runs copied from a small arrow texture: no shaders, no blending needed.
ID3D11Texture2D* g_curTex = nullptr;
int g_curW = 0, g_curH = 0, g_curScale = 0;
bool g_curFlip = false;
std::vector<std::pair<int, int>> g_curRuns;   // per texture row: [x0, x1) opaque
HWND g_gameWnd = nullptr;

const char* const kArrow[] = {
    "X           ", "XX          ", "X.X         ", "X..X        ", "X...X       ", "X....X      ", "X.....X     ",
    "X......X    ", "X.......X   ", "X........X  ", "X.........X ", "X..........X", "X......XXXXX", "X...X..X    ",
    "X..XX..X    ", "X.X  X..X   ", "XX   X..X   ", "X     X..X  ", "      X..X  ", "       XX   "};
constexpr int kArrowW = 12, kArrowH = 20;

BOOL CALLBACK FindGameWnd(HWND h, LPARAM) {
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid != GetCurrentProcessId() || !IsWindowVisible(h) || GetWindow(h, GW_OWNER)) return TRUE;
    char cls[64];
    GetClassNameA(h, cls, sizeof(cls));
    if (strcmp(cls, "UnityWndClass") == 0) { g_gameWnd = h; return FALSE; }
    return TRUE;
}

bool EnsureCursorTex(int scale) {
    if (g_curTex && scale == g_curScale && g_curFlip == g_set.flipHudY) return true;
    Rel(g_curTex);
    g_curScale = scale; g_curFlip = g_set.flipHudY;
    g_curW = kArrowW * scale; g_curH = kArrowH * scale;
    std::vector<uint32_t> px(g_curW * g_curH, 0);
    g_curRuns.assign(g_curH, {0, 0});
    for (int y = 0; y < g_curH; y++) {
        int ty = g_curFlip ? g_curH - 1 - y : y;   // stored the way the HUD is stored
        const char* row = kArrow[y / scale];
        int x0 = -1, x1 = -1;
        for (int x = 0; x < g_curW; x++) {
            char c = row[x / scale];
            if (c == ' ') continue;
            px[ty * g_curW + x] = c == 'X' ? 0xFF000000u : 0xFFFFFFFFu;   // RGBA8: black outline, white fill, alpha 1
            if (x0 < 0) x0 = x;
            x1 = x + 1;
        }
        g_curRuns[ty] = {x0 < 0 ? 0 : x0, x0 < 0 ? 0 : x1};
    }
    D3D11_TEXTURE2D_DESC d{};
    d.Width = g_curW; d.Height = g_curH; d.MipLevels = d.ArraySize = 1;
    d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_IMMUTABLE;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA sd{px.data(), (UINT)g_curW * 4, 0};
    if (FAILED(g_gdev->CreateTexture2D(&d, &sd, &g_curTex))) { g_curTex = nullptr; return false; }
    return true;
}

// Pointer position in HUD pixels (top-left origin), or false when the game shows no pointer.
bool CursorInHud(int* hx, int* hy) {
    if (!g_gameWnd || !IsWindow(g_gameWnd)) { g_gameWnd = nullptr; EnumWindows(FindGameWnd, 0); }
    if (!g_gameWnd || GetForegroundWindow() != g_gameWnd) return false;
    CURSORINFO ci{sizeof(ci)};
    if (!GetCursorInfo(&ci) || !(ci.flags & CURSOR_SHOWING)) return false;   // the game hid it (gamepad mode)
    POINT p = ci.ptScreenPos;
    ScreenToClient(g_gameWnd, &p);
    RECT rc;
    GetClientRect(g_gameWnd, &rc);
    if (rc.right <= 0 || rc.bottom <= 0 || p.x < 0 || p.y < 0 || p.x >= rc.right || p.y >= rc.bottom) return false;
    *hx = (int)((int64_t)p.x * g_gHudW / rc.right);
    *hy = (int)((int64_t)p.y * g_gHudH / rc.bottom);
    return true;
}

void DrawCursor(ID3D11Texture2D* dst) {
    int hx, hy;
    if (!CursorInHud(&hx, &hy)) return;
    int scale = g_set.hudCursorScale > 0 ? (int)(g_set.hudCursorScale + 0.5f) : (int)(g_gHudH / 600);
    if (scale < 1) scale = 1;
    if (!EnsureCursorTex(scale)) return;
    if (g_set.flipHudX) hx = (int)g_gHudW - 1 - hx;
    for (int ty = 0; ty < g_curH; ty++) {
        auto [x0, x1] = g_curRuns[ty];
        if (x1 <= x0) continue;
        int sy = hy + (g_curFlip ? g_curH - 1 - ty : ty);   // HUD row (top-left origin)
        if (sy < 0 || sy >= (int)g_gHudH) continue;
        int ay = g_gEyeH + (g_curFlip ? (int)g_gHudH - 1 - sy : sy);
        int ax0 = hx + x0, ax1 = hx + x1;
        if (ax1 > (int)g_gHudW) ax1 = g_gHudW;
        if (ax0 >= ax1) continue;
        D3D11_BOX b{(UINT)x0, (UINT)ty, 0, (UINT)(x0 + ax1 - ax0), (UINT)ty + 1, 1};
        g_gctx->CopySubresourceRegion(dst, 0, ax0, ay, 0, g_curTex, 0, &b);
    }
}

} // namespace

// ------------------------------------------------------------------------------------------- API
bool Init(const Settings& s) {
    g_set = s;
    SetHud(s.hudDistance, s.hudWidth, s.hudOffsetY, s.hudFollowHead);
    {
        std::lock_guard<std::mutex> l(S.m);
        S.menuDistance = s.menuDistance;
        S.menuWidth = s.menuWidth;
    }
    g_thread = CreateThread(nullptr, 0, XrThread, nullptr, 0, nullptr);
    return g_thread != nullptr;
}

void Shutdown() {
    g_quit = true;
    if (g_thread) { WaitForSingleObject(g_thread, 3000); CloseHandle(g_thread); g_thread = nullptr; }
}

bool Ready() { std::lock_guard<std::mutex> l(S.m); return S.ready; }

bool LatestPoses(Pose pose[2], Fov fov[2], int64_t* time) {
    std::lock_guard<std::mutex> l(S.m);
    if (!S.ready) return false;
    memcpy(pose, S.pose, sizeof(S.pose));
    memcpy(fov, S.fov, sizeof(S.fov));
    *time = S.time;
    return true;
}

bool RecommendedSize(unsigned* w, unsigned* h) {
    std::lock_guard<std::mutex> l(S.m);
    if (!S.recW) return false;
    *w = S.recW; *h = S.recH;
    return true;
}

void SetMenuPanel(float d, float w) { std::lock_guard<std::mutex> l(S.m); S.menuDistance = d; S.menuWidth = w; }
void EnableSettingsMenu() { g_menuAllowed = true; }
bool SettingsMenuOpen() { return g_menuOpen.load(); }
void MenuInject(uint32_t b) { vrkit::menu::core::Inject(b); }
void SetSharpen(float s) { g_sharpen = s; }
void SetParallelProjections(bool on) { g_parallel = on; }
void SetPoseReplay(const std::wstring& path) { if (!path.empty()) LoadReplay(path); }
bool RecordAvailable() { return g_recInit; }
void RequestRecord(int) { g_recordReq++; }
std::string RecordStatus() { return g_recInit ? vrkit::record::StatusText() : std::string(); }
void RequestMenuImage(uint32_t id) { g_menuShotReq = id; }
void RequestMenuPages() { g_menuPagesReq++; }
bool InitRecorder(const std::wstring& gameDir, const std::string& modName, const std::string& version) {
    if (g_recInit) return true;
    vrkit::record::Settings& rs = vrkit::record::Config();
    rs.codec = "h264";       // plays everywhere
    rs.clipSec = 30;
    rs.replaySec = 0;
    rs.hud = true;
    rs.hotkeys = true;       // Ctrl+F12 record / stop
    rs.modName = modName;
    rs.modVersion = version;
    rs.folder = gameDir + L"\\" + g_set.dumpPrefix + L"_recordings";
    rs.triggerFolder = gameDir;
    rs.configPath = gameDir + L"\\config.txt";
    rs.log = [](const char* m) { LOGI("%s", m); };
    vrkit::record::Settings copy = rs;
    g_recInit = vrkit::record::Init(copy);
    LOGI("recorder %s (folder %ls)", g_recInit ? "ready" : "FAILED", rs.folder.c_str());
    return g_recInit;
}

void Recenter() { std::lock_guard<std::mutex> l(S.m); S.recenterReq++; }
void RequestDump(uint32_t id) { std::lock_guard<std::mutex> l(S.m); S.dumpReq = id; }
void SetHud(float d, float w, float y, bool f) {
    std::lock_guard<std::mutex> l(S.m);
    S.hudDistance = d; S.hudWidth = w; S.hudOffsetY = y; S.hudFollowHead = f;
}

void SubmitRenderThread(ID3D11Texture2D* left, ID3D11Texture2D* right, ID3D11Texture2D* hud, DXGI_FORMAT viewFormat,
                        const FrameInfo& fi) {
    if (!left || !right) return;
    if (!g_gdev) {
        left->GetDevice(&g_gdev);
        g_gdev->GetImmediateContext(&g_gctx);
        IDXGIDevice* dx = nullptr;
        if (SUCCEEDED(g_gdev->QueryInterface(__uuidof(IDXGIDevice), (void**)&dx))) {
            IDXGIAdapter* ad = nullptr;
            if (SUCCEEDED(dx->GetAdapter(&ad))) {
                DXGI_ADAPTER_DESC d{};
                ad->GetDesc(&d);
                LUID hl;
                { std::lock_guard<std::mutex> l(S.m); hl = S.luid; }
                LOGI("xr: game GPU '%ls' (%s the headset GPU)", d.Description,
                     d.AdapterLuid.LowPart == hl.LowPart && d.AdapterLuid.HighPart == hl.HighPart ? "same as" : "NOT");
                ad->Release();
            }
            dx->Release();
        }
    }
    D3D11_TEXTURE2D_DESC ed{}, hd{};
    left->GetDesc(&ed);
    if (hud) hud->GetDesc(&hd);
    DXGI_FORMAT fmt = AtlasFormat(viewFormat != DXGI_FORMAT_UNKNOWN ? viewFormat : ed.Format);
    if (fmt == DXGI_FORMAT_UNKNOWN) {
        static bool once = false;
        if (!once) { once = true; LOGE("xr: unsupported eye texture format %d", ed.Format); }
        return;
    }
    if (!EnsureGameSet(ed.Width, ed.Height, hud ? hd.Width : 16, hud ? hd.Height : 16, fmt)) return;

    int latest;
    { std::lock_guard<std::mutex> l(S.m); latest = S.latest; }
    int slot = -1;
    for (int k = 0; k < kSlots && slot < 0; k++) {
        int s = (g_gNext + k) % kSlots;
        if (s == latest) continue;
        // FREE (key 0, the XR side consumed it) or READY but superseded before the XR side took it (key 1)
        int st = SLOT_FREE;
        if (g_slotState[s].compare_exchange_strong(st, SLOT_GAME)) {
            if (TimedAcquire(g_gs[s].mx, 0, 100, "game", s) == S_OK) slot = s; else g_slotState[s] = SLOT_FREE;
            continue;
        }
        st = SLOT_READY;
        if (g_slotState[s].compare_exchange_strong(st, SLOT_GAME)) {
            if (TimedAcquire(g_gs[s].mx, 1, 100, "game", s) == S_OK) slot = s; else g_slotState[s] = SLOT_READY;
        }
    }
    if (slot < 0) { st_noSlot++; return; }
    g_gNext = (slot + 1) % kSlots;
    ID3D11Texture2D* dst = g_gs[slot].tex;
    g_gctx->CopySubresourceRegion(dst, 0, 0, 0, 0, left, 0, nullptr);
    g_gctx->CopySubresourceRegion(dst, 0, g_gEyeW, 0, 0, right, 0, nullptr);
    if (hud) g_gctx->CopySubresourceRegion(dst, 0, 0, g_gEyeH, 0, hud, 0, nullptr);
    if (hud && g_set.hudCursor) DrawCursor(dst);
    g_meta[slot].fi = fi;
    g_meta[slot].gen = g_gGen;
    g_gs[slot].mx->ReleaseSync(1);
    g_slotState[slot] = SLOT_READY;
    {
        std::lock_guard<std::mutex> l(S.m);
        S.latest = slot;
        S.submitSeq++;
    }
    st_submitted++;
}

double WaitForHeadsetFrame(DWORD timeoutMs) {
    static uint32_t seen = 0;
    double t0 = perf::NowMs();
    while (g_beat.load() == seen) {
        double left = timeoutMs - (perf::NowMs() - t0);
        if (left <= 0) break;
        WaitForSingleObject(g_beatEvt, (DWORD)left + 1);
    }
    seen = g_beat.load();
    return perf::NowMs() - t0;
}

XrPerf TakeXrPerf() {
    std::lock_guard<std::mutex> l(g_pm);
    XrPerf p{p_wait.avg(), p_interval.avg(), p_interval.max, p_copy.avg(), p_copy.max, p_end.avg(), p_interval.n, p_late, p_periodMs};
    p_wait.reset(); p_interval.reset(); p_copy.reset(); p_end.reset(); p_late = 0;
    return p;
}

Stats TakeStats() {
    return {st_submitted.exchange(0), st_noSlot.exchange(0), st_recreated.exchange(0), st_xrFrames.exchange(0),
            st_xrNew.exchange(0), st_xrNone.exchange(0)};
}

// Video memory of the headset GPU (local segment): usage / budget in MB. Logged with the 10 s stats: an overcommitted
// GPU pages and stalls the game for seconds (test 005/006: 10-29 s hangs inside Unity's render thread on the 5070).
bool VideoMemory(unsigned* usedMB, unsigned* budgetMB) {
    LUID luid;
    { std::lock_guard<std::mutex> l(S.m); luid = S.luid; }
    if (!luid.LowPart && !luid.HighPart) return false;
    static IDXGIAdapter3* s_ad = nullptr;
    if (!s_ad) {
        IDXGIFactory4* f = nullptr;
        if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory4), (void**)&f))) return false;
        f->EnumAdapterByLuid(luid, __uuidof(IDXGIAdapter3), (void**)&s_ad);
        f->Release();
        if (!s_ad) return false;
    }
    DXGI_QUERY_VIDEO_MEMORY_INFO mi{};
    if (FAILED(s_ad->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &mi))) return false;
    *usedMB = (unsigned)(mi.CurrentUsage >> 20);
    *budgetMB = (unsigned)(mi.Budget >> 20);
    return true;
}

const char* StateName() {
    static char buf[96];
    std::lock_guard<std::mutex> l(S.m);
    strcpy_s(buf, S.state);
    return buf;
}

} // namespace uxr::xrout
