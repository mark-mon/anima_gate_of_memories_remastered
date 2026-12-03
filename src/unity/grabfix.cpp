#include "grabfix.h"
#include <windows.h>
#include <atomic>
#include <cstdint>
#include <cstring>
#include "common/log.h"

namespace uxr::unity::grabfix {
namespace {
typedef void (*Clear_t)();
Clear_t s_clear = nullptr;
const int* s_count = nullptr;   // number of named grabs done since the last clear
std::atomic<bool> s_on{true};
std::atomic<unsigned> s_cleared{0};

// ShaderLab ClearGrabPasses() of Unity 6000.0 (UnityPlayer+0x610380 in 6000.0.28f1). The movsxd at +0x32 reads the
// named-grab count.
const char* kSig = "40 56 41 54 41 56 48 81 EC D0 00 00 00 48 8B 15 ?? ?? ?? ?? 45 33 E4 48 8B 35 ?? ?? ?? ?? 48 85 D2 "
                   "74 0F 48 8B CE E8 ?? ?? ?? ?? 4C 89 25 ?? ?? ?? ?? 4C 63 35 ?? ?? ?? ?? 4D 85 F6 0F 8E";

uint8_t* Scan(uint8_t* p, size_t n, const char* sig) {
    uint8_t b[128]; bool w[128]; size_t k = 0;
    for (const char* s = sig; *s && k < 128;) {
        while (*s == ' ') s++;
        if (!*s) break;
        if (s[0] == '?') { w[k] = true; b[k++] = 0; s += 2; continue; }
        char h[3] = {s[0], s[1], 0}; b[k] = (uint8_t)strtoul(h, nullptr, 16); w[k++] = false; s += 2;
    }
    for (size_t i = 0; i + k <= n; i++) {
        size_t j = 0;
        while (j < k && (w[j] || p[i + j] == b[j])) j++;
        if (j == k) return p + i;
    }
    return nullptr;
}
}  // namespace

bool Init() {
    HMODULE m = GetModuleHandleW(L"UnityPlayer.dll");
    if (!m) { LOGW("grabfix: UnityPlayer.dll not loaded"); return false; }
    auto* dos = (IMAGE_DOS_HEADER*)m;
    auto* nt = (IMAGE_NT_HEADERS*)((uint8_t*)m + dos->e_lfanew);
    auto* sec = IMAGE_FIRST_SECTION(nt);
    for (int i = 0; i < nt->FileHeader.NumberOfSections; i++, sec++) {
        if (!(sec->Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        uint8_t* p = Scan((uint8_t*)m + sec->VirtualAddress, sec->Misc.VirtualSize, kSig);
        if (!p) continue;
        int32_t d; memcpy(&d, p + 0x35, 4);
        s_clear = (Clear_t)p;
        s_count = (const int*)(p + 0x39 + d);
        LOGI("grabfix: ClearGrabPasses at UnityPlayer+0x%llx, named grab count at +0x%llx (per-eye GrabPass fix active)",
             (unsigned long long)(p - (uint8_t*)m), (unsigned long long)((uint8_t*)s_count - (uint8_t*)m));
        return true;
    }
    LOGW("grabfix: ClearGrabPasses not found (other Unity version?) - fire / distortion effects may differ per eye");
    return false;
}

void BeforeRender() {
    if (!s_clear || !s_on.load()) return;
    if (*s_count > 0) { s_cleared++; s_clear(); }
}

void SetEnabled(bool on) { s_on = on; }
unsigned TakeCleared() { return s_cleared.exchange(0); }
}  // namespace uxr::unity::grabfix
