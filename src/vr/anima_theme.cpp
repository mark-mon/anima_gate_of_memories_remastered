// VR settings menu in the style of Anima: Gate of Memories I & II Remastered's own menus.
// Game UI (title / new game / save slots, 1600x900 captures, tests 002-003): every entry sits on a black ink-brush band
// with ragged, dry-brushed ends over the dim amber-lit hall; ivory condensed small-caps serif lettering; the selected
// entry is the same lettering in ember orange (232,96,58) - no box, no marker; key hints are small grey rounded key
// caps ("SPACE", "ESC") followed by the word in the same serif ("Select", "Back") at the bottom right. The logo is a
// violet-blue winged "ANIMA" over spaced capitals "GATE OF MEMORIES".
// Fonts (embedded, SIL OFL, licence texts shipped next to the DLL): "AVR Condensed SC" = Alegreya SC Bold / Medium
// condensed to 80-82 % width (renamed modified version; the game's own font is not copied) and EB Garamond for the
// help text (the game's intro captions are set in a Garamond).
#include "anima_theme.h"

#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "common/log.h"
#include "imgui.h"
#include "vrkit_options.h"

namespace anima_font {
extern const unsigned char g_fontTitle[]; extern const int g_fontTitleSize;
extern const unsigned char g_fontBody[]; extern const int g_fontBodySize;
extern const unsigned char g_fontHelp[]; extern const int g_fontHelpSize;
}

namespace anima_theme {
namespace {

struct Fonts { ImFont *title = nullptr, *heading = nullptr, *body = nullptr, *small = nullptr, *help = nullptr; } g_f;
bool g_loaded = false;

// colours sampled from the game's menus
const ImU32 kPanelTop = IM_COL32(40, 29, 15, 246), kPanelBottom = IM_COL32(9, 7, 5, 248);
const ImU32 kAmber = IM_COL32(214, 150, 62, 255);        // lamp-lit gold of the hall / dividers
const ImU32 kAmberDim = IM_COL32(120, 84, 38, 255);
const ImU32 kInk = IM_COL32(3, 3, 3, 236);
const ImU32 kText = IM_COL32(238, 232, 220, 255), kTextDim = IM_COL32(152, 142, 126, 255);
const ImU32 kEmber = IM_COL32(234, 98, 58, 255);         // the selected entry
const ImU32 kViolet = IM_COL32(128, 112, 255, 255);      // logo glow
const ImU32 kKeyCap = IM_COL32(92, 92, 92, 255), kKeyCapEdge = IM_COL32(150, 150, 150, 255), kKeyText = IM_COL32(220, 220, 220, 255);
const ImU32 kWarn = IM_COL32(234, 98, 58, 255);

ImFont* F(ImFont* f) { return f ? f : ImGui::GetFont(); }
float Sz(ImFont* f) { return F(f)->FontSize; }
ImVec2 TextSize(ImFont* f, const char* s) { return F(f)->CalcTextSizeA(Sz(f), 1e9f, 0.f, s); }
void Text(ImDrawList* dl, ImFont* f, ImVec2 p, ImU32 c, const char* s) { dl->AddText(F(f), Sz(f), ImVec2(floorf(p.x), floorf(p.y)), c, s); }
void GlowText(ImDrawList* dl, ImFont* f, ImVec2 p, ImU32 c, ImU32 glow, const char* s, float r = 3.f, int alpha = 40) {
    const ImU32 g = (glow & 0x00FFFFFF) | ((ImU32)alpha << 24);
    for (int ring = 2; ring >= 1; --ring)
        for (int i = 0; i < 10; ++i) {
            float a = i * 0.6283f;
            Text(dl, f, ImVec2(p.x + cosf(a) * r * ring, p.y + sinf(a) * r * ring), g, s);
        }
    Text(dl, f, p, c, s);
}
// spaced capitals like "GATE OF MEMORIES"
float SpacedWidth(ImFont* f, const char* s, float sp) {
    float w = 0; int n = 0;
    for (const char* c = s; *c; ++c, ++n) { char b[2] = {*c, 0}; w += TextSize(f, b).x; }
    return w + sp * (n > 0 ? n - 1 : 0);
}
void SpacedText(ImDrawList* dl, ImFont* f, float x, float y, ImU32 c, const char* s, float sp) {
    for (const char* ch = s; *ch; ++ch) { char b[2] = {*ch, 0}; Text(dl, f, ImVec2(x, y), c, b); x += TextSize(f, b).x + sp; }
}

uint32_t Hash(uint32_t x) { x ^= x >> 16; x *= 0x7feb352d; x ^= x >> 15; x *= 0x846ca68b; x ^= x >> 16; return x; }
// The game's black ink-brush band: solid middle, ragged dry-brushed ends, a few streaks off the top and bottom edges.
void InkBand(ImDrawList* dl, float x0, float x1, float y0, float y1, uint32_t seed, ImU32 c = kInk) {
    const float h = y1 - y0, ca = (float)((c >> 24) & 0xFF);
    const ImU32 ce = c & 0x00FFFFFF;
    auto A = [&](float k) { return ce | ((ImU32)(ca * k) << 24); };
    dl->AddRectFilled(ImVec2(x0 + h * 0.6f, y0), ImVec2(x1 - h * 0.6f, y1), c);
    // ragged ends: horizontal bristle strokes of varying length
    const int strokes = 14;
    for (int i = 0; i < strokes; ++i) {
        uint32_t r = Hash(seed * 131u + i);
        float sy0 = y0 + h * i / strokes, sy1 = y0 + h * (i + 1) / strokes + 0.6f;
        float l = h * (0.25f + (r % 100) / 100.f * 0.6f), rr = h * (0.25f + ((r >> 8) % 100) / 100.f * 0.6f);
        dl->AddRectFilledMultiColor(ImVec2(x0 + h * 0.6f - l, sy0), ImVec2(x0 + h * 0.6f, sy1), A(0.f), c, c, A(0.f));
        dl->AddRectFilledMultiColor(ImVec2(x1 - h * 0.6f, sy0), ImVec2(x1 - h * 0.6f + rr, sy1), c, A(0.f), A(0.f), c);
    }
    // dry-brush streaks along the top / bottom edge
    for (int i = 0; i < 10; ++i) {
        uint32_t r = Hash(seed * 977u + i * 7u);
        float sx = x0 + (x1 - x0) * ((r % 1000) / 1000.f), len = (x1 - x0) * (0.04f + ((r >> 10) % 100) / 1000.f);
        float th = 1.f + (r >> 20) % 3;
        if (r & 1) dl->AddRectFilled(ImVec2(sx, y0 - th), ImVec2((std::min)(x1, sx + len), y0), A(0.55f));
        else dl->AddRectFilled(ImVec2(sx, y1), ImVec2((std::min)(x1, sx + len), y1 + th), A(0.5f));
    }
}
// horizontal rule fading out at both ends
void Rule(ImDrawList* dl, float x0, float x1, float y, ImU32 c, float thick = 1.5f) {
    const ImU32 clear = c & 0x00FFFFFF;
    const float xm = (x0 + x1) * 0.5f;
    dl->AddRectFilledMultiColor(ImVec2(x0, y), ImVec2(xm, y + thick), clear, c, c, clear);
    dl->AddRectFilledMultiColor(ImVec2(xm, y), ImVec2(x1, y + thick), c, clear, clear, c);
}
void Arrow(ImDrawList* dl, ImVec2 c, float r, bool right, ImU32 col) {
    const float d = right ? 1.f : -1.f;
    dl->AddTriangleFilled(ImVec2(c.x + d * r, c.y), ImVec2(c.x - d * r * 0.7f, c.y - r), ImVec2(c.x - d * r * 0.7f, c.y + r), col);
}
// small wing ornament either side of the title (simple strokes, evoking the logo; not the logo itself)
void Wing(ImDrawList* dl, ImVec2 o, float dir, ImU32 col) {
    for (int i = 0; i < 4; ++i) {
        float len = 64.f - i * 12.f, rise = 16.f + i * 7.f;
        ImVec2 a(o.x, o.y), b(o.x + dir * len * 0.55f, o.y - rise * 0.8f), c(o.x + dir * len, o.y - rise);
        dl->AddBezierQuadratic(a, b, c, (col & 0x00FFFFFF) | ((ImU32)(200 - i * 35) << 24), 2.2f - i * 0.3f, 16);
    }
}
// "SPACE  Select": grey key cap with small text, then the word in the menu serif; returns the width used
float Prompt(ImDrawList* dl, float x, float y, const char* key, const char* what) {
    ImFont* sm = g_f.small;
    const float capH = Sz(sm) * 1.05f, padX = 9.f;
    ImFont* kf = g_f.help;   // key caps use the plain face, like the game's key icons
    const float kfs = Sz(kf) * 0.62f;
    const ImVec2 ks = kf ? kf->CalcTextSizeA(kfs, 1e9f, 0.f, key) : TextSize(sm, key);
    const float capW = (std::max)(capH, ks.x + 2 * padX);
    const float cy = y + Sz(g_f.heading) * 0.55f;
    dl->AddRectFilled(ImVec2(x, cy - capH * 0.5f), ImVec2(x + capW, cy + capH * 0.5f), kKeyCap, 5.f);
    dl->AddRect(ImVec2(x, cy - capH * 0.5f), ImVec2(x + capW, cy + capH * 0.5f), kKeyCapEdge, 5.f, 0, 1.5f);
    dl->AddText(F(kf), kfs, ImVec2(floorf(x + (capW - ks.x) * 0.5f), floorf(cy - kfs * 0.55f)), kKeyText, key);
    const float wx = x + capW + 12.f;
    Text(dl, g_f.heading, ImVec2(wx, y), kText, what);
    return capW + 12.f + TextSize(g_f.heading, what).x;
}
}  // namespace

bool FontsLoaded() { return g_loaded; }

bool LoadFonts(ImGuiIO& io) {
    g_f = {};
    ImFontConfig fc;
    fc.FontDataOwnedByAtlas = false;   // static arrays
    fc.OversampleH = 2;
    static const ImWchar ranges[] = {0x0020, 0x00FF, 0x2013, 0x2014, 0x2018, 0x201D, 0x2026, 0x2026, 0};
    using namespace anima_font;
    g_f.body = io.Fonts->AddFontFromMemoryTTF((void*)g_fontBody, g_fontBodySize, 40.f, &fc, ranges);
    g_f.title = io.Fonts->AddFontFromMemoryTTF((void*)g_fontTitle, g_fontTitleSize, 70.f, &fc, ranges);
    g_f.heading = io.Fonts->AddFontFromMemoryTTF((void*)g_fontTitle, g_fontTitleSize, 42.f, &fc, ranges);
    g_f.small = io.Fonts->AddFontFromMemoryTTF((void*)g_fontBody, g_fontBodySize, 30.f, &fc, ranges);
    g_f.help = io.Fonts->AddFontFromMemoryTTF((void*)g_fontHelp, g_fontHelpSize, 31.f, &fc, ranges);
    if (!g_f.body || !g_f.title || !g_f.help) { g_f = {}; LOGW("menu theme: embedded fonts failed, default font"); return false; }
    io.FontDefault = g_f.body;
    g_loaded = true;
    LOGI("menu theme: Anima style, embedded fonts (AVR Condensed SC = Alegreya SC condensed, EB Garamond; SIL OFL)");
    return true;
}

void Draw(const vrkit::menu::FrameState& fs, const std::string& titleLine, const std::string& status) {
    using namespace vrkit;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float W = fs.W, H = fs.H;
    const float pad = 56.f;

    // panel: the dim amber-lit hall of the title screen, as a warm gradient with a lamp glow at the top
    dl->AddRectFilledMultiColor(ImVec2(0, 0), ImVec2(W, H), kPanelTop, kPanelTop, kPanelBottom, kPanelBottom);
    for (int i = 0; i < 12; ++i)   // soft lamp glow: many faint discs, no visible edge
        dl->AddCircleFilled(ImVec2(W * 0.5f, 30.f), 330.f - i * 24.f, IM_COL32(236, 168, 80, 5), 64);
    for (int i = 0; i < 26; ++i) {   // drifting embers, like the title hall's
        uint32_t h = Hash(1000u + i);
        float x = (h % 10007) / 10007.f * W, y = ((h >> 8) % 9973) / 9973.f * H;
        dl->AddCircleFilled(ImVec2(x, y), 1.2f + (h >> 20) % 3 * 0.6f, IM_COL32(255, 170, 80, 30 + (h >> 24) % 60), 8);
    }
    dl->AddRect(ImVec2(6, 6), ImVec2(W - 6, H - 6), IM_COL32(120, 84, 38, 150), 3.f, 0, 2.f);

    // title: "ANIMA" in violet-glow capitals with wing strokes, "VR SETTINGS" spaced under it; version at the right
    float y = 22.f;
    {
        const char* t = "ANIMA";
        const float sp = 10.f, tw = SpacedWidth(g_f.title, t, sp);
        const float tx = W * 0.5f - tw * 0.5f;
        for (int i = 0; i < 2; ++i) {   // glow pass then letters
            float x = tx;
            for (const char* c = t; *c; ++c) {
                char b[2] = {*c, 0};
                if (i == 0) GlowText(dl, g_f.title, ImVec2(x, y), IM_COL32(0, 0, 0, 0), kViolet, b, 3.f, 34);
                else Text(dl, g_f.title, ImVec2(x, y), IM_COL32(222, 220, 255, 255), b);
                x += TextSize(g_f.title, b).x + sp;
            }
        }
        const float wy = y + Sz(g_f.title) * 0.62f;
        Wing(dl, ImVec2(tx - 18.f, wy), -1.f, kViolet);
        Wing(dl, ImVec2(tx + tw + 18.f, wy), 1.f, kViolet);
    }
    y += Sz(g_f.title) * 0.96f;
    {
        const char* sub = "VR SETTINGS";
        const float sp = 9.f, sw = SpacedWidth(g_f.small, sub, sp);
        SpacedText(dl, g_f.small, W * 0.5f - sw * 0.5f, y, IM_COL32(200, 196, 236, 255), sub, sp);
    }
    {
        // the title line passed in ends with the version ("... VR  0.2.0"): show only the version, small, top right
        std::string ver = titleLine;
        size_t p = ver.find_last_of(' ');
        if (p != std::string::npos) ver = "v" + ver.substr(p + 1);
        const ImVec2 vs = TextSize(g_f.small, ver.c_str());
        Text(dl, g_f.small, ImVec2(W - pad - vs.x, 26.f), kTextDim, ver.c_str());
    }
    y += Sz(g_f.small) * 1.45f;
    Rule(dl, pad, W - pad, y, kAmberDim, 2.f);
    y += 14.f;

    // page names: like the game's centred menu words; current page in ember with an underline stroke
    {
        const float gap = 54.f;
        float total = 0;
        for (auto& p : fs.pages) total += TextSize(g_f.heading, p.c_str()).x;
        total += gap * (fs.pages.size() > 1 ? fs.pages.size() - 1 : 0);
        const float th = Sz(g_f.heading) * 1.25f;
        InkBand(dl, W * 0.5f - total * 0.5f - 70.f, W * 0.5f + total * 0.5f + 70.f, y, y + th, 7u, IM_COL32(3, 3, 3, 200));
        float x = W * 0.5f - total * 0.5f;
        // LB / RB caps at the ends of the band
        for (int s = 0; s < 2; ++s) {
            const char* k = s ? "RB" : "LB";
            ImFont* kf = g_f.help;
            const float kfs = Sz(kf) * 0.62f, capW = 46.f, capH = 30.f;
            const float cx = s ? W * 0.5f + total * 0.5f + 92.f : W * 0.5f - total * 0.5f - 92.f - capW, cy = y + th * 0.5f;
            dl->AddRectFilled(ImVec2(cx, cy - capH * 0.5f), ImVec2(cx + capW, cy + capH * 0.5f), kKeyCap, 5.f);
            const ImVec2 ks = F(kf)->CalcTextSizeA(kfs, 1e9f, 0.f, k);
            dl->AddText(F(kf), kfs, ImVec2(floorf(cx + (capW - ks.x) * 0.5f), floorf(cy - kfs * 0.55f)), kKeyText, k);
        }
        for (int p = 0; p < (int)fs.pages.size(); ++p) {
            const bool cur = p == fs.page;
            const ImVec2 ts = TextSize(g_f.heading, fs.pages[p].c_str());
            const ImVec2 tp(x, y + (th - Sz(g_f.heading)) * 0.5f);
            Text(dl, g_f.heading, tp, cur ? kEmber : kTextDim, fs.pages[p].c_str());
            if (cur) Rule(dl, x - 8.f, x + ts.x + 8.f, y + th - 5.f, kEmber, 2.f);
            x += ts.x + gap;
        }
        y += th + 18.f;
    }

    // option rows: each on its own ink band, like the difficulty / save-slot lists
    auto& opts = Options::Get().All();
    const float rowH = Sz(g_f.body) * 1.42f;
    const float helpTop = H - 206.f;
    const float listTop = y, listBottom = helpTop - 14.f;
    const int visible = (std::max)(1, (int)((listBottom - listTop) / rowH));
    const int n = (int)fs.items.size();
    const int first = (std::max)(0, (std::min)(fs.sel - visible / 2, n - visible));
    for (int r = first; r < n && r < first + visible; ++r) {
        const Option& o = opts[fs.items[r]];
        const float ry = listTop + (r - first) * rowH;
        const bool sel = r == fs.sel;
        const float cy = ry + rowH * 0.5f;
        const float bandIn = sel ? 0.f : 18.f;
        InkBand(dl, pad - 10.f + bandIn, W - pad + 10.f - bandIn, ry + 4.f, ry + rowH - 4.f, 100u + (uint32_t)fs.items[r],
                sel ? IM_COL32(0, 0, 0, 250) : kInk);
        const float ty = ry + (rowH - Sz(g_f.body)) * 0.5f - 1.f;
        Text(dl, g_f.body, ImVec2(pad + 34.f, ty), sel ? kEmber : kText, o.label.c_str());
        std::string v = o.type == OptType::Action ? "Run" : Options::Get().DisplayText(o);
        const ImVec2 vsz = TextSize(g_f.body, v.c_str());
        float vx = W - pad - 30.f - vsz.x;
        const bool adjustable = o.type != OptType::Action;
        if (sel && adjustable) {
            Arrow(dl, ImVec2(W - pad - 16.f, cy), 9.f, true, kEmber);
            Arrow(dl, ImVec2(vx - 22.f, cy), 9.f, false, kEmber);
        }
        if (o.type == OptType::Action) {   // "Run" in a frame, like a game button
            dl->AddRect(ImVec2(vx - 14.f, ty - 2.f), ImVec2(vx + vsz.x + 14.f, ty + Sz(g_f.body) + 2.f), sel ? kEmber : kAmberDim, 4.f, 0, 1.5f);
        }
        Text(dl, g_f.body, ImVec2(vx, ty), sel ? kEmber : kText, v.c_str());
        if (o.needsRestart) {
            const char* rs = "restart";
            const ImVec2 rsz = TextSize(g_f.small, rs);
            Text(dl, g_f.small, ImVec2(vx - rsz.x - (sel && adjustable ? 54.f : 30.f), ry + (rowH - Sz(g_f.small)) * 0.5f), kWarn, rs);
        }
    }
    if (n == 0) Text(dl, g_f.body, ImVec2(pad + 34.f, listTop), kTextDim, "Nothing on this page");
    if (first > 0) dl->AddTriangleFilled(ImVec2(W * 0.5f, listTop - 12.f), ImVec2(W * 0.5f + 9.f, listTop - 2.f), ImVec2(W * 0.5f - 9.f, listTop - 2.f), kAmber);
    if (first + visible < n) dl->AddTriangleFilled(ImVec2(W * 0.5f - 9.f, listBottom), ImVec2(W * 0.5f + 9.f, listBottom), ImVec2(W * 0.5f, listBottom + 11.f), kAmber);

    // help: the selected option's text in Garamond on a wide ink band; live status above it, right-aligned
    const float bx0 = pad, bx1 = W - pad, by0 = helpTop, by1 = H - 78.f;
    InkBand(dl, bx0 - 20.f, bx1 + 20.f, by0, by1, 999u, IM_COL32(4, 3, 2, 225));
    Rule(dl, bx0 + 40.f, bx1 - 40.f, by0 + 1.f, kAmberDim, 1.5f);
    if (n > 0) {
        const Option& o = opts[fs.items[(std::min)(fs.sel, n - 1)]];
        ImGui::PushFont(F(g_f.help));
        ImGui::SetCursorScreenPos(ImVec2(bx0 + 30.f, by0 + 12.f));
        ImGui::PushTextWrapPos(bx1 - 30.f);
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(IM_COL32(222, 214, 196, 255)));
        ImGui::TextWrapped("%s", o.help.empty() ? " " : o.help.c_str());
        ImGui::PopStyleColor();
        ImGui::PopTextWrapPos();
        ImGui::PopFont();
        if (!o.key.empty()) {
            const ImVec2 ks = TextSize(g_f.small, o.key.c_str());
            Text(dl, g_f.small, ImVec2(bx1 - 24.f - ks.x, by1 - Sz(g_f.small) - 6.f), IM_COL32(120, 106, 86, 255), o.key.c_str());
        }
    }
    if (!status.empty()) {
        Text(dl, g_f.small, ImVec2(pad, H - 62.f), kTextDim, status.c_str());
    }

    // key hints, bottom right like the game's "SPACE Select  ESC Back"
    struct P { const char* k; const char* w; } prompts[] = {{"A", "Change"}, {"Y", "Default"}, {"B", "Close"}};
    float total = 0;
    for (auto& p : prompts) total += 46.f + 12.f + TextSize(g_f.heading, p.w).x + 34.f;
    float x = W - pad - (total - 34.f);
    const float statusEnd = pad + TextSize(g_f.small, status.c_str()).x + 30.f;
    if (x < statusEnd) x = statusEnd;
    for (auto& p : prompts) x += Prompt(dl, x, H - 70.f, p.k, p.w) + 34.f;
}

}  // namespace anima_theme
