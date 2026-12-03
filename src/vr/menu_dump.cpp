// "Dump all menu pages + settings" (REQUIRED Debug row, getting_started_readme.txt section 2):
// writes <gameDir>\menu_settings.txt at once (every page, every row: label, value, config key, [restart], (hidden now),
// help text) and asks the XR thread to write one image per page into <gameDir>\menu_pages\NN_<Page>.bmp.
#include "menu_dump.h"
#include <cstdio>
#include <string>
#include "vrkit_options.h"
#include "xrout.h"
#include "game.h"
#include "common/log.h"

namespace uxr::menudump {

void Run(const std::wstring& gameDir) {
    std::wstring path = gameDir + L"\\menu_settings.txt";
    FILE* f = _wfopen(path.c_str(), L"wb");
    if (f) {
        auto& o = vrkit::Options::Get();
        fprintf(f, "%s %s - VR settings menu\r\n", game::Current().title, UNITYVR_VERSION);
        for (const std::string& page : o.Pages()) {
            fprintf(f, "\r\n==== %s ====\r\n", page.c_str());
            for (const vrkit::Option& op : o.All()) {
                if (op.page != page) continue;
                bool hidden = op.visible && !op.visible();
                if (op.type == vrkit::OptType::Action) fprintf(f, "%-34s [RUN]", op.label.c_str());
                else fprintf(f, "%-34s %-14s %s", op.label.c_str(), o.DisplayText(op).c_str(), op.key.c_str());
                if (op.needsRestart) fprintf(f, " [restart]");
                if (hidden) fprintf(f, " (hidden now)");
                fprintf(f, "\r\n");
                if (!op.help.empty()) {
                    std::string h = op.help;
                    for (size_t p; (p = h.find('\n')) != std::string::npos;) h.replace(p, 1, " ");
                    fprintf(f, "        %s\r\n", h.c_str());
                }
            }
        }
        fclose(f);
        LOGI("menu dump: %ls written", path.c_str());
    } else LOGE("menu dump: cannot write %ls", path.c_str());
    xrout::RequestMenuPages();
}

}  // namespace uxr::menudump
