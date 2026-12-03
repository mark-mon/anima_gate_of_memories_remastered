#include "particles.h"
#include "unity.h"
#include "common/log.h"
#include <atomic>

namespace uxr::unity::particles {
using namespace uxr::il2cpp;
namespace {
std::atomic<bool> s_on{true};
bool s_tried = false, s_ok = false;
Class* s_ps = nullptr;
const MethodInfo *s_getMain = nullptr, *s_getMode = nullptr, *s_setMode = nullptr;
unsigned s_changed = 0;

bool TryInit() {
    s_ps = FindClass("UnityEngine", "ParticleSystem");
    if (!s_ps) return false;
    s_getMain = FindMethod(s_ps, "get_main", 0);
    if (!s_getMain) return false;
    for (Object* p : FindObjectsOfType(s_ps)) {   // MainModule's class from a boxed instance (nested type)
        Object* boxed = Invoke(s_getMain, p);
        if (!boxed) continue;
        Class* mm = api.object_get_class(boxed);
        s_getMode = FindMethod(mm, "get_cullingMode", 0);
        s_setMode = FindMethod(mm, "set_cullingMode", 1);
        LOGI("particles: %s.%s cullingMode get %p set %p", api.class_get_namespace(mm), api.class_get_name(mm), s_getMode, s_setMode);
        return s_getMode && s_setMode;
    }
    return false;   // no particle system yet: retry later
}
}  // namespace

void SetEnabled(bool on) { s_on = on; }
unsigned Changed() { return s_changed; }

void Rescan() {
    if (!s_on.load()) return;
    if (!s_ok) {
        static int tries = 0;
        if (s_tried) return;
        if (TryInit()) s_ok = true;
        else if (++tries > 600) { s_tried = true; LOGW("particles: cullingMode setter not found"); }
        if (!s_ok) return;
    }
    unsigned n = 0, total = 0;
    for (Object* p : FindObjectsOfType(s_ps)) {
        total++;
        Object* boxed = Invoke(s_getMain, p);
        if (!boxed) continue;
        void* mm = api.object_unbox(boxed);   // MainModule value (holds the ParticleSystem reference)
        int mode = 0;
        if (!InvokeValue(s_getMode, mm, mode)) continue;
        if (mode == 3) continue;              // ParticleSystemCullingMode.AlwaysSimulate
        int v = 3;
        void* a[] = {&v};
        Invoke(s_setMode, mm, a);
        n++;
    }
    if (n) {
        s_changed += n;
        static unsigned logged = 0;
        if (logged++ < 20) LOGI("particles: %u of %u particle systems set to AlwaysSimulate (total so far %u)", n, total, s_changed);
    }
}
}  // namespace uxr::unity::particles
