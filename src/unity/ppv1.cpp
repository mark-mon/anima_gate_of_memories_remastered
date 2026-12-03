// Unity Post-Processing Stack v1 (UnityEngine.PostProcessing.PostProcessingBehaviour, compiled into the game's
// Assembly-CSharp - Anima: Gate of Memories) during the per-eye renders.
// Why: the stack's TAA (a) replaces the camera's projection with a jittered SYMMETRIC one built from fieldOfView/aspect
// (TaaComponent.SetProjectionMatrix), which overrides the asymmetric eye projection, and (b) keeps ONE history per
// camera, so left eye, right eye and the desktop render feed each other's history (ghost halos, smearing). Its motion
// blur works from the same per-camera previous matrices (head motion -> blur). So for the eyes only:
//   vr_antialiasing = fxaa (default): the stack's own FXAA instead of TAA | taa: unchanged | off: no AA
//   vr_motion_blur  = 0 (default): motion blur off in the headset
//   vr_depth_of_field = 1 (default): the game's depth of field kept (cutscenes)
// Post-Processing Stack v2 (UnityEngine.Rendering.PostProcessing.PostProcessLayer, Unity.Postprocessing.Runtime.dll -
// what Anima's cameras actually carry; v1 is compiled in but unused, test 007) has the same TAA problems
// (ConfigureJitteredProjectionMatrix resets the projection and jitters a symmetric one): its layer field
// antialiasingMode (0 none, 1 FXAA, 2 SMAA, 3 TAA) is switched for the eyes the same way.
// Everything is restored right after the eyes, so the desktop render keeps the game's own settings and its own TAA
// history.
#include "ppv1.h"
#include "unity.h"
#include "common/log.h"
#include <vector>
#include "MinHook.h"
#include <atomic>

namespace uxr::il2cpp { int MonoFieldOffset(Class* k, const char* field); }

namespace uxr::unity::ppv1 {
using namespace uxr::il2cpp;
namespace {

Class *g_Behaviour = nullptr, *g_Profile = nullptr, *g_Model = nullptr, *g_AA = nullptr;
const MethodInfo *m_get_enabled = nullptr, *m_set_enabled = nullptr, *m_aa_get_settings = nullptr, *m_aa_set_settings = nullptr;
int o_profile = -1, o_aa = -1, o_mb = -1, o_dof = -1;
Class* g_Layer = nullptr;     // PPv2
int o_aaMode = -1;
struct SavedMode { Object* layer; int mode; };
std::vector<SavedMode> g_savedMode;
bool g_ok = false;
Settings g_s;

struct Saved { Object* model; bool enabled; };
std::vector<Saved> g_saved;
struct SavedAA { Object* model; std::vector<uint8_t> data; };
std::vector<SavedAA> g_savedAA;

// cache: camera -> its PostProcessingBehaviour (refreshed every second by the stereo scan)
struct Entry { Handle cam, beh; bool v2 = false; };
std::vector<Entry> g_cache;

Object* Field(Object* o, int off) { return (o && off > 0) ? *(Object**)((char*)o + off) : nullptr; }
bool GetEnabled(Object* model) { bool v = false; InvokeValue(m_get_enabled, model, v); return v; }
void SetEnabled(Object* model, bool v) { void* a[] = {&v}; Invoke(m_set_enabled, model, a); }

const char* MethodName(int m) { return m == 0 ? "FXAA" : m == 1 ? "TAA" : "?"; }
// PPv2's OnPreCull calls Camera.ResetProjectionMatrix() on every render (to undo last frame's TAA jitter), which
// would replace the eye's asymmetric projection with a symmetric one from fieldOfView. 0.3.0 put the eye projection
// back with a native detour on the managed OnPreCull - but a managed exception thrown inside it (Anima:
// KeyNotFoundException 'UTS_SobelColorEdgeDetection', user log 2026-12-02) cannot unwind through a native frame, so
// Unity crashed instead of logging it. Now the NATIVE icall behind ResetProjectionMatrix is hooked (a leaf: no managed
// code runs through it) and the reset is skipped while an eye camera renders.
typedef void (*Reset_t)(void* self);
Reset_t o_Reset = nullptr;
std::atomic<bool> s_eyeRendering{false};
std::atomic<uint32_t> s_reapplied{0};
void h_Reset(void* self) {
    if (s_eyeRendering.load()) { s_reapplied++; return; }
    o_Reset(self);
}
void HookResetIcall() {
    static bool done = false;
    if (done) return;
    done = true;
    Class* cam = FindClass("UnityEngine", "Camera");
    const MethodInfo* m = cam ? FindMethod(cam, "ResetProjectionMatrix_Injected", 1) : nullptr;
    const char* name = "UnityEngine.Camera::ResetProjectionMatrix_Injected(intptr)";
    if (!m && cam) { m = FindMethod(cam, "ResetProjectionMatrix", 0); name = "UnityEngine.Camera::ResetProjectionMatrix()"; }
    void* t = m ? IcallAddress(m, name) : nullptr;
    MH_STATUS st = MH_Initialize();
    (void)st;
    if (t && MH_CreateHook(t, (void*)&h_Reset, (void**)&o_Reset) == MH_OK && MH_EnableHook(t) == MH_OK)
        LOGI("postfx: hooked icall Camera.ResetProjectionMatrix at %p (eye projection kept during eye renders)", t);
    else LOGW("postfx: ResetProjectionMatrix icall hook failed (%p) - post-processing may reset the eye projection", t);
}
}  // namespace

void SetReapply(void (*fn)()) { s_eyeRendering = fn != nullptr; }
uint32_t TakeReapplied() { return s_reapplied.exchange(0); }

bool g_tried = false;
int g_tries = 0;
bool TryInitV2() {
    if (g_Layer) return o_aaMode > 0;
    g_Layer = FindClass("UnityEngine.Rendering.PostProcessing", "PostProcessLayer");
    if (!g_Layer || !IsMono()) return false;
    o_aaMode = MonoFieldOffset(g_Layer, "antialiasingMode");
    LOGI("ppv2: Post-Processing Stack v2 PostProcessLayer %s (antialiasingMode +%d)", o_aaMode > 0 ? "found" : "INCOMPLETE", o_aaMode);
    HookResetIcall();
    return o_aaMode > 0;
}
bool TryInit() {
    TryInitV2();
    g_Behaviour = FindClass("UnityEngine.PostProcessing", "PostProcessingBehaviour");
    if (!g_Behaviour) return o_aaMode > 0;
    g_Profile = FindClass("UnityEngine.PostProcessing", "PostProcessingProfile");
    g_Model = FindClass("UnityEngine.PostProcessing", "PostProcessingModel");
    g_AA = FindClass("UnityEngine.PostProcessing", "AntialiasingModel");
    if (!g_Profile || !g_Model || !g_AA || !IsMono()) { LOGW("ppv1: classes incomplete (or not Mono); left alone"); return false; }
    m_get_enabled = FindMethod(g_Model, "get_enabled", 0);
    m_set_enabled = FindMethod(g_Model, "set_enabled", 1);
    m_aa_get_settings = FindMethod(g_AA, "get_settings", 0);
    m_aa_set_settings = FindMethod(g_AA, "set_settings", 1);
    o_profile = MonoFieldOffset(g_Behaviour, "profile");
    o_aa = MonoFieldOffset(g_Profile, "antialiasing");
    o_mb = MonoFieldOffset(g_Profile, "motionBlur");
    o_dof = MonoFieldOffset(g_Profile, "depthOfField");
    g_ok = (m_get_enabled && m_set_enabled && m_aa_get_settings && m_aa_set_settings && o_profile > 0 && o_aa > 0) || o_aaMode > 0;
    LOGI("ppv1: Post-Processing Stack v1 %s (profile +%d, antialiasing +%d, motionBlur +%d, depthOfField +%d); eyes: AA %s, "
         "motion blur %s, depth of field %s", g_ok ? "found" : "INCOMPLETE", o_profile, o_aa, o_mb, o_dof, g_s.aa.c_str(),
         g_s.motionBlur ? "on" : "off", g_s.depthOfField ? "on" : "off");
    return g_ok;
}

bool Init(const Settings& s) {
    g_s = s;
    if (TryInit()) { g_tried = true; return g_ok; }
    return false;   // Assembly-CSharp may load later: Rescan() retries for a minute
}

void SetSettings(const Settings& s) { g_s = s; }
std::atomic<bool> g_hasV1{false};   // read by the menu on the XR thread
bool HasV1Objects() { return g_hasV1.load(); }

void Rescan() {
    if (!g_tried) {
        if (TryInit()) g_tried = true;
        else if (++g_tries >= 60) { g_tried = true; LOGI("ppv1: no Post-Processing Stack v1 in this game"); }
    }
    if (!g_ok) return;
    for (auto& e : g_cache) { e.cam.reset(); e.beh.reset(); }
    g_cache.clear();
    std::string names;
    if (g_Behaviour && o_profile > 0) for (Object* b : FindObjectsOfType(g_Behaviour)) {
        Object* go = Invoke(M.Component_get_gameObject, b);
        Entry e;
        e.beh.set(b);
        e.cam.set(go);   // keyed by GameObject: the camera component is on the same object
        g_cache.push_back(e);
        Object* prof = Field(b, o_profile);
        names += "'" + Name(go) + "'" + (prof ? "" : "(no profile)") + " ";
    }
    if (g_Layer && o_aaMode > 0)
        for (Object* l : FindObjectsOfType(g_Layer)) {
            Object* go = Invoke(M.Component_get_gameObject, l);
            Entry e;
            e.beh.set(l);
            e.cam.set(go);
            e.v2 = true;
            g_cache.push_back(e);
            static const char* kModes[] = {"none", "FXAA", "SMAA", "TAA"};
            int mode = *(int*)((char*)l + o_aaMode);
            names += "'" + Name(go) + "'(v2 " + (mode >= 0 && mode < 4 ? kModes[mode] : "?") + ") ";
        }
    { bool v1 = false; for (auto& e : g_cache) v1 |= !e.v2; g_hasV1 = v1; }
    static std::string s_last = "?";
    if (names != s_last) { s_last = names; LOGI("postfx: post-processing on %zu objects: %s", g_cache.size(), names.c_str()); }
}

static Object* BehaviourOf(Object* cam, bool v2) {
    Object* go = Invoke(M.Component_get_gameObject, cam);
    if (!go) return nullptr;
    for (auto& e : g_cache)
        if (e.v2 == v2 && e.cam.get() == go) return e.beh.get();
    return nullptr;
}

void BeginEyes(const std::vector<Object*>& cams) {
    g_saved.clear();
    g_savedAA.clear();
    g_savedMode.clear();
    if (!g_ok) return;
    static bool s_logged = false;
    for (Object* cam : cams) {
        if (Object* layer = o_aaMode > 0 ? BehaviourOf(cam, true) : nullptr) {   // PPv2
            int& mode = *(int*)((char*)layer + o_aaMode);
            static bool s_l2 = false;
            if (!s_l2) { s_l2 = true; LOGI("ppv2: camera '%s' antialiasingMode %d (3 = TAA); eyes use %s", Name(cam).c_str(), mode, g_s.aa.c_str()); }
            if (mode == 3 && g_s.aa != "taa") { g_savedMode.push_back({layer, mode}); mode = g_s.aa == "off" ? 0 : 1; }
        }
        Object* beh = g_Behaviour ? BehaviourOf(cam, false) : nullptr;
        Object* prof = Field(beh, o_profile);
        if (!prof) continue;
        Object* aa = Field(prof, o_aa);
        Object* mb = Field(prof, o_mb);
        Object* dof = Field(prof, o_dof);
        if (!s_logged && aa) {
            s_logged = true;
            Object* box = Invoke(m_aa_get_settings, aa);
            int method = box ? *(int*)api.object_unbox(box) : -1;
            LOGI("ppv1: camera '%s': antialiasing %s (%s), motion blur %s, depth of field %s", Name(cam).c_str(),
                 GetEnabled(aa) ? "on" : "off", MethodName(method), mb && GetEnabled(mb) ? "on" : "off",
                 dof && GetEnabled(dof) ? "on" : "off");
        }
        if (aa && g_s.aa != "taa" && GetEnabled(aa)) {
            if (g_s.aa == "off") { g_saved.push_back({aa, true}); SetEnabled(aa, false); }
            else if (Object* box = Invoke(m_aa_get_settings, aa)) {   // fxaa: Settings.method (first field) = Fxaa (0)
                uint8_t* d = (uint8_t*)api.object_unbox(box);
                if (*(int*)d != 0) {
                    SavedAA sv{aa, std::vector<uint8_t>(d, d + 24)};   // Settings = method, FxaaSettings, TaaSettings (4 floats) = 24 bytes
                    g_savedAA.push_back(sv);
                    *(int*)d = 0;
                    void* a[] = {d};
                    Invoke(m_aa_set_settings, aa, a);
                }
            }
        }
        if (mb && !g_s.motionBlur && GetEnabled(mb)) { g_saved.push_back({mb, true}); SetEnabled(mb, false); }
        if (dof && !g_s.depthOfField && GetEnabled(dof)) { g_saved.push_back({dof, true}); SetEnabled(dof, false); }
    }
}

void EndEyes() {
    for (auto& s : g_savedMode) *(int*)((char*)s.layer + o_aaMode) = s.mode;
    g_savedMode.clear();
    for (auto& s : g_saved) SetEnabled(s.model, s.enabled);
    for (auto& s : g_savedAA) { void* a[] = {s.data.data()}; Invoke(m_aa_set_settings, s.model, a); }
    g_saved.clear();
    g_savedAA.clear();
}

}  // namespace uxr::unity::ppv1
