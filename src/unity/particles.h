#pragma once
// Particle systems in "Automatic" / "Pause" culling mode stop simulating while no camera sees them and catch up when
// a camera's culling finds them visible again. The headset sees much more than the game's desktop camera (wider and
// turned with the head), so every frame an effect visible only in the headset flipped: left eye render = becomes
// visible (stale state, then catch-up), right eye = new state, desktop render = invisible again (paused). Result:
// fire / magic / candle flames different in each eye. Fix: force cullingMode = AlwaysSimulate on every particle system.
namespace uxr::unity::particles {
void SetEnabled(bool on);
void Rescan();        // main thread, about once per second: new systems get the mode too
unsigned Changed();   // systems switched so far
}  // namespace uxr::unity::particles
