// vrkit recorder - "Record" rows for the vrkit settings menu. Compile this only in mods that use vrkit's menu
// (vrkit_options). Call once after record::Init and before menu::Init (any page; the convention is "Debug"):
//     vrkit::record::RegisterMenuPage("Debug");
// and add record::StatusText() to the menu's status line if you like.
//
// Main use (all games): "Record 30 seconds video" [run] -> the menu closes, the headset view is recorded for
// RecordClipSec seconds into <recordings>\rec_<time>.mp4 (+ .csv / .json), then the menu opens again.
#include "vrkit_record.h"
#include "vrkit_options.h"
#include "vrkit_menu.h"
#include <string>

namespace vrkit { namespace record {

static std::string g_clipLabel;

void RegisterMenuPage(const char* page) {
    // One row only: users need no recorder settings. Fixed debug defaults: 30 s, H.264 (plays everywhere),
    // 1600 px per eye, 25 Mbit/s, HUD / menu drawn in.
    auto& o = Options::Get();
    g_clipLabel = "Record 30 sec video";
    o.AddAction(page, g_clipLabel.c_str(), [] {
            if (IsRecording()) return;
            Settings& s = Config();
            const bool changed = !s.enable || s.codec != "h264" || s.eyeHeight != 1600 || s.bitrateMbps != 25;
            s.enable = true; s.codec = "h264"; s.eyeHeight = 1600; s.bitrateMbps = 25; s.hud = true; s.clipSec = 30;
            if (changed) SettingsChanged();
            menu::SetOpen(false);                                  // record the game, not the menu
            RecordClip(30, [] { menu::SetOpen(true); });
        },
        "Closes this menu, records what the headset shows (both eyes) for 30 seconds as an MP4 (H.264) into the\n"
        "recordings folder, then opens the menu again. Use it to show a problem that happens in motion.");
}

} } // namespace vrkit::record
