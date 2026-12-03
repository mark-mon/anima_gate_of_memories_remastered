#pragma once
// Named GrabPass ("GrabPass { "_SomeName" }", used by the game's fire / heat-haze / magic effects) grabs the screen
// only once and then reuses it until Unity's per-camera cleanup (Camera::CleanupAfterRendering ->
// ShaderLab ClearGrabPasses) runs. Camera.Render() (our per-eye renders) does not run that cleanup, so the second
// eye drew the FIRST eye's grabbed image inside every distortion sprite: fires and spells looked doubled.
// Fix: call Unity's own ClearGrabPasses (found by signature in UnityPlayer.dll) before every eye-camera render.
namespace uxr::unity::grabfix {
bool Init();             // scans UnityPlayer.dll; logs the result
void BeforeRender();     // main thread, before each Camera.Render of an eye camera
void SetEnabled(bool on);
unsigned TakeCleared();  // number of renders that had stale named grabs (for the stats line)
}  // namespace uxr::unity::grabfix
