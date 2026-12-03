#pragma once
// Post-Processing Stack v1 overrides for the per-eye renders (ppv1.cpp).
#include <string>
#include <vector>
#include "il2cpp.h"
namespace uxr::unity::ppv1 {
struct Settings {
    std::string aa = "fxaa";   // fxaa | taa | off  (in the headset)
    bool motionBlur = false;
    bool depthOfField = true;
};
bool Init(const Settings& s);                       // false: the game has no PPv1 stack (nothing happens)
void SetSettings(const Settings& s);
bool HasV1Objects();                               // motion blur / DoF switches only exist for PPv1                // live from the menu
void Rescan();                                      // camera -> PostProcessingBehaviour cache (call ~1/s)
void BeginEyes(const std::vector<il2cpp::Object*>& cams);   // before the eye renders
void EndEyes();
// Called right after the stacks' OnPreCull while non-null (stereo sets it during its eye renders) - puts the eye's
// projection back. TakeReapplied: how often that happened (stats).
void SetReapply(void (*fn)());
uint32_t TakeReapplied();                                     // after them (restores the game's settings)
}
