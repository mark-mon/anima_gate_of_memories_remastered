#pragma once
// Foveated rendering (NVIDIA VRS through NVAPI) for the per-eye renders on Unity's D3D11 device (vrs.cpp).
#include <windows.h>
struct ID3D11DeviceContext;
namespace uxr::vrs {
// mode 0 off, 1 fixed; strength 0 low, 1 medium, 2 high; inner/outer ring radii (1.0 = half the image width). Live.
void Configure(int mode, int strength, float inner, float outer);
bool Install(ID3D11DeviceContext* unityCtx);   // render thread, once Unity's device is known
// Render thread (plugin events): an eye's render starts / all eye renders are done.
void BeginEyeRT(int eye, const float tan[4], UINT eyeW, UINT eyeH);
void EndEyesRT();
bool Failed();
}
