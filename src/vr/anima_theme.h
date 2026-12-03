#pragma once
// Anima: Gate of Memories (Remastered) look for the vrkit settings menu (anima_theme.cpp).
#include <string>
#include "vrkit_menu_core.h"
struct ImGuiIO;
namespace anima_theme {
bool LoadFonts(ImGuiIO& io);        // embedded OFL fonts (condensed Alegreya SC + EB Garamond); false -> vrkit's default
bool FontsLoaded();
void Draw(const vrkit::menu::FrameState& fs, const std::string& title, const std::string& status);
}
