#include <filesystem>
#include "menu.h"
#include "log.h"
#include "por_pad.h"
#include "translator.h"

#include <algorithm>
#include <SDL3/SDL.h>
#include <aurora/gfx.h>
#include <aurora/imgui.h>
#include <dolphin/vi.h>
#include <imgui.h>
#include <imgui_internal.h>
#include <cstdint>
extern uint64_t g_stat_frames;  // frames the game has finished (gx_aurora.cpp)

#include <cmath>
#include <deque>
#include <mutex>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace aurora::webgpu {
extern bool g_fxaa, g_colorAssist;
extern float g_brightness, g_saturation, g_sharpen, g_glow, g_scanlines;
extern int g_barStyle;
}

namespace por::menu {

std::atomic<float> g_volume{1.0f};
bool g_open = false, g_quit = false, g_restart = false, g_fullscreen = true, g_vsync = true, g_showFps = false, g_msaa = true;
bool g_hdTextures = true;
// Internal resolution as a multiple of the game's 480 lines; 0 follows the window.
static const float kResScale[] = {0.0f, 1.0f, 1.5f, 2.25f, 3.0f, 4.5f};
static const char* const kResName[] = {"Match display", "480p (original)", "720p", "1080p", "1440p", "2160p (4K)"};
static int g_res = 0;
static constexpr int kDefaultBind[9] = {SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_EAST, SDL_GAMEPAD_BUTTON_WEST,
    SDL_GAMEPAD_BUTTON_NORTH, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, 100, 101, SDL_GAMEPAD_BUTTON_START,
    SDL_GAMEPAD_BUTTON_LEFT_SHOULDER};
int g_bind[9] = {kDefaultBind[0], kDefaultBind[1], kDefaultBind[2], kDefaultBind[3], kDefaultBind[4],
                 kDefaultBind[5], kDefaultBind[6], kDefaultBind[7], kDefaultBind[8]};
std::atomic<bool> g_fast{false};
int g_fastSpeed = 3;
static int g_binding = -1;   // which row is waiting for a button
static int g_bindStage = 0;  // 1 let go first, 2 press one, 3 let go again
int g_aa = 2;  // 0 off, 1 FXAA, 2 MSAA 4x, 3 both

// Picture enhancements, as the steps the menu shows.
static int g_bright = 0, g_color = 100, g_sharp = 0, g_bloom = 0, g_lines = 0, g_assist = 0, g_bars = 0;

static void applyEffects() {
    static const float kSharp[] = {0.0f, 0.12f, 0.25f, 0.45f}, kGlow[] = {0.0f, 0.7f, 1.4f}, kLines[] = {0.0f, 0.18f, 0.35f};
    aurora::webgpu::g_brightness = (float)g_bright;
    aurora::webgpu::g_saturation = g_color / 100.0f;
    aurora::webgpu::g_sharpen = kSharp[g_sharp];
    aurora::webgpu::g_glow = kGlow[g_bloom];
    aurora::webgpu::g_scanlines = kLines[g_lines];
    aurora::webgpu::g_colorAssist = g_assist != 0;
    aurora::webgpu::g_barStyle = g_bars;
}

namespace {
constexpr const char* kFile = "por-settings.ini";
SDL_Window* g_window = nullptr;
bool g_focus = false;

}  // namespace

void load() {
    if (FILE* f = std::fopen(kFile, "r")) {
        char key[32];
        float v;
        while (std::fscanf(f, " %31[^= \n] = %f", key, &v) == 2) {
            if (!std::strcmp(key, "fullscreen")) g_fullscreen = v != 0;
            else if (!std::strcmp(key, "widescreen")) por::g_wide = v != 0;
            else if (!std::strcmp(key, "hud_edges")) por::g_hudEdges = v != 0;
            else if (!std::strcmp(key, "vsync")) g_vsync = v != 0;
            else if (!std::strcmp(key, "show_fps")) g_showFps = v != 0;
            else if (!std::strcmp(key, "aa")) g_aa = v < 0 || v > 3 ? 2 : (int)v;
            else if (!std::strcmp(key, "hd_textures")) g_hdTextures = v != 0;
            else if (!std::strcmp(key, "brightness")) g_bright = (int)std::clamp(v, -5.0f, 5.0f);
            else if (!std::strcmp(key, "color")) g_color = (int)std::clamp(v, 50.0f, 150.0f);
            else if (!std::strcmp(key, "sharpen")) g_sharp = (int)std::clamp(v, 0.0f, 3.0f);
            else if (!std::strcmp(key, "glow")) g_bloom = (int)std::clamp(v, 0.0f, 2.0f);
            else if (!std::strcmp(key, "scanlines")) g_lines = (int)std::clamp(v, 0.0f, 2.0f);
            else if (!std::strcmp(key, "color_assist")) g_assist = v != 0;
            else if (!std::strcmp(key, "side_bars")) g_bars = (int)std::clamp(v, 0.0f, 2.0f);
            else if (!std::strcmp(key, "hd_movies")) por::g_hdMovies = v != 0;
            else if (!std::strcmp(key, "fast_speed")) g_fastSpeed = (int)std::clamp(v, 2.0f, 4.0f);
            else if (!std::strncmp(key, "bind", 4) && key[4] >= '0' && key[4] <= '8') g_bind[key[4] - '0'] = (int)v;
            else if (!std::strcmp(key, "resolution")) g_res = v < 0 || v > 5 ? 0 : (int)v;
            else if (!std::strcmp(key, "volume")) g_volume = v < 0 ? 0.0f : v > 1 ? 1.0f : v;
        }
        std::fclose(f);
    }
    por::g_hudEdges = false;  // only for Path of Radiance's screens
    g_bars = 0;
    applyEffects();
    g_msaa = (g_aa & 2) != 0;
    aurora::webgpu::g_fxaa = (g_aa & 1) != 0;
    if (std::getenv("POR_WINDOWED")) g_fullscreen = false;
    if (std::getenv("POR_43")) por::g_wide = false;
}

void applyResolution() { VISetFrameBufferScale(kResScale[g_res]); }

void save() {
    if (FILE* f = std::fopen(kFile, "w")) {
        std::fprintf(f, "fullscreen=%d\nwidescreen=%d\nvsync=%d\nshow_fps=%d\nvolume=%.2f\naa=%d\nhd_textures=%d\nresolution=%d\nhud_edges=%d\n", (int)g_fullscreen,
                     (int)por::g_wide.load(), (int)g_vsync, (int)g_showFps, g_volume.load(),
                     g_aa, (int)g_hdTextures, g_res, (int)por::g_hudEdges.load());
        std::fprintf(f, "brightness=%d\ncolor=%d\nsharpen=%d\nglow=%d\nscanlines=%d\ncolor_assist=%d\nside_bars=%d\n", g_bright,
                     g_color, g_sharp, g_bloom, g_lines, g_assist, g_bars);
        std::fprintf(f, "fast_speed=%d\nhd_movies=%d\n", g_fastSpeed, (int)por::g_hdMovies.load());
        for (int i = 0; i < 9; ++i) std::fprintf(f, "bind%d=%d\n", i, g_bind[i]);
        std::fclose(f);
    }
}

void setFullscreen(SDL_Window* window, bool on) {
    if (window && SDL_SetWindowFullscreen(window, on)) g_fullscreen = on;
    if (g_fullscreen) SDL_HideCursor();
    else SDL_ShowCursor();
}

namespace {
// The game's own menu sound effects, by its sound numbers, heard in a recording of
// the map menu: queued here and started from the game's main loop.
enum Sound { kSoundOpen = 0x62, kSoundMove = 0x61, kSoundPick = 0x70,
             kSoundChange = 0x66, kSoundBack = 0x65 };
std::mutex g_soundLock;
std::deque<int> g_sounds;
void play(int id) {
    const std::lock_guard<std::mutex> held(g_soundLock);
    if (g_sounds.size() < 8) g_sounds.push_back(id);
}

}  // namespace

void toggle(SDL_Window* window) {
    if (window) g_window = window;
    g_open = !g_open;
    play(g_open ? kSoundOpen : kSoundBack);
    g_focus = g_open;
    if (g_fullscreen) SDL_HideCursor();
    else SDL_ShowCursor();
    if (!g_open) save();
}

// The overlay is styled after the game's map menu. Its pictures are converted
// from the game's own menu art into menu/*.rgba (width, height, pixels).
namespace {

struct Art { ImTextureID id = 0; bool tried = false; const char* file; float w = 0, h = 0; };
Art g_top{0, false, "menu/top.rgba"}, g_edge{0, false, "menu/edge.rgba"}, g_paper{0, false, "menu/paper.rgba"}, g_hand{0, false, "menu/hand.rgba"};
ImFont* g_font = nullptr;

ImTextureID art(Art& a) {
    if (a.tried) return a.id;
    a.tried = true;
    if (FILE* f = std::fopen(a.file, "rb")) {
        uint32_t size[2] = {};
        if (std::fread(size, 4, 2, f) == 2 && size[0] && size[1] && size[0] <= 4096 && size[1] <= 4096) {
            std::vector<uint8_t> pixels((size_t)size[0] * size[1] * 4);
            if (std::fread(pixels.data(), 1, pixels.size(), f) == pixels.size())
                a.id = aurora_imgui_add_texture(size[0], size[1], pixels.data()), a.w = (float)size[0], a.h = (float)size[1];
        }
        std::fclose(f);
    }
    return a.id;
}

// The game's own menu lettering: menu/font.rgba is a sheet of its printable ASCII
// glyphs at four times size, menu/font.met where each one is and how it sits.
struct Glyph { int16_t x, y, w, h, left, up, advance; };
Art g_letters{0, false, "menu/font.rgba"};
const Glyph* glyphs() {
    static Glyph table[95];
    static const bool have = [] {
        FILE* f = std::fopen("menu/font.met", "rb");
        if (!f) return false;
        const bool all = std::fread(table, sizeof(Glyph), 95, f) == 95;
        std::fclose(f);
        return all;
    }();
    return have && art(g_letters) ? table : nullptr;
}
const Glyph& glyph(const Glyph* table, char c) { return table[c < 32 || c > 126 ? '?' - 32 : c - 32]; }

Art g_arrow{0, false, "menu/arrow.rgba"}, g_slider{0, false, "menu/slider.rgba"}, g_slideFill{0, false, "menu/slidefill.rgba"};
Art g_hlEnd{0, false, "menu/hl_end.rgba"}, g_hlMid{0, false, "menu/hl_mid.rgba"};

// The game moves its highlight and hand half of what is left every frame.
struct Glide {
    float at = 0, to = 0;
    double last = 0;
    float step(float target, bool jump) {
        const double now = ImGui::GetTime();
        if (jump) at = target;
        else at = target - (target - at) * (float)std::pow(0.5, (now - last) * 60.0);
        last = now, to = target;
        if (std::fabs(to - at) < 2.2f) at = to;  // one of the game's pixels
        return at;
    }
};

// Positions are those of the 1920x1012 design, fitted to the window.
struct Canvas {
    ImDrawList* list;
    float s, ox, oy;
    ImVec2 at(float x, float y) const { return ImVec2(ox + x * s, oy + y * s); }
    void image(Art& a, float x0, float y0, float x1, float y1, float u0 = 0, float u1 = 1, int alpha = 255,
               ImU32 plain = IM_COL32(150, 150, 160, 255)) const {
        if (const ImTextureID id = art(a))
            list->AddImage(id, at(x0, y0), at(x1, y1), ImVec2(u0, 0), ImVec2(u1, 1), IM_COL32(255, 255, 255, alpha));
        else
            list->AddRectFilled(at(x0, y0), at(x1, y1), plain);
    }
    float width(const char* text, float size) const {
        if (const Glyph* table = glyphs()) {
            float w = 0;
            for (const char* p = text; *p; ++p) w += glyph(table, *p).advance;
            return w * size / 80.0f;
        }
        ImFont* f = g_font ? g_font : ImGui::GetFont();
        return f->CalcTextSizeA(size * s, 1e6f, 0.0f, text).x / s;
    }
    // align: 0 left, 0.5 centre, 1 right; y is the middle of the line.
    void text(float x, float y, const char* t, float size, float align, ImU32 color = IM_COL32_WHITE, bool shadow = true) const {
        if (const Glyph* table = glyphs()) {
            const float k = size / 80.0f, baseline = y + 32.0f * k;  // capitals are 64 tall
            const auto run = [&](float dx, float dy, ImU32 tint) {
                float pen = x - width(t, size) * align + dx;
                for (const char* p = t; *p; ++p) {
                    const Glyph& g = glyph(table, *p);
                    const float x0 = pen + g.left * k, y0 = baseline - g.up * k + dy;
                    list->AddImage(g_letters.id, at(x0, y0), at(x0 + g.w * k, y0 + g.h * k),
                                   ImVec2(g.x / g_letters.w, g.y / g_letters.h),
                                   ImVec2((g.x + g.w) / g_letters.w, (g.y + g.h) / g_letters.h), tint);
                    pen += g.advance * k;
                }
            };
            if (shadow) run(2, 3, IM_COL32(20, 0, 0, 220));
            run(0, 0, color);
            return;
        }
        ImFont* f = g_font ? g_font : ImGui::GetFont();
        const ImVec2 p = at(x - width(t, size) * align, y - size * 0.55f);
        if (shadow) list->AddText(f, size * s, ImVec2(p.x + 2 * s, p.y + 3 * s), IM_COL32(20, 0, 0, 220), t);
        list->AddText(f, size * s, p, color, t);
    }
    // The map menu's silver ornament (115x32 of a 120 wide picture, at 2.2x): corners and centre
    // keep their shape, the straight runs stretch. Upside down it is the bottom.
    void bar(Art& a, float x, float y, float w, bool flip) const {
        const float end = 44.0f, middle = 165.0f, run = (w - middle) / 2 - end, h = 70.4f;
        const ImTextureID id = art(a);
        if (!id) return;
        float left = x;
        const float widths[5] = {end, run, middle, run, end};
        const float u[6] = {0.0f, 20 / 120.0f, 21 / 120.0f, 94 / 120.0f, 95 / 120.0f, 115 / 120.0f};
        for (int i = 0; i < 5; ++i) {
            list->AddImage(id, at(left, y), at(left + widths[i], y + h), ImVec2(u[i], flip ? 1.0f : 0.0f),
                           ImVec2(u[i + 1], flip ? 0.0f : 1.0f));
            left += widths[i];
        }
    }
    void box(float x0, float y0, float x1, float y1, ImU32 fill, ImU32 edge) const {
        list->AddRectFilled(at(x0, y0), at(x1, y1), fill, 12.0f * s);
        list->AddRect(at(x0, y0), at(x1, y1), edge, 12.0f * s, 0, 3.0f * s);
    }
    void triangle(float ax, float ay, float bx, float by, float cx, float cy) const {
        list->AddTriangleFilled(at(ax, ay), at(bx, by), at(cx, cy), IM_COL32(236, 200, 112, 255));
    }
    void panel(float x, float y, float w, float h) const {
        if (!art(g_top)) {  // no pictures made from the disc yet: plain shapes
            box(x, y, x + w, y + h, IM_COL32(20, 26, 48, 235), IM_COL32(214, 178, 94, 255));
            return;
        }
        // The dark backing has its corners cut to follow the slope of the ornament.
        const ImVec2 back[8] = {at(x + 3, y + 57),         at(x + 38, y + 42),        at(x + w - 38, y + 42),
                                at(x + w - 3, y + 57),     at(x + w - 3, y + h - 57), at(x + w - 38, y + h - 42),
                                at(x + 38, y + h - 42),    at(x + 3, y + h - 57)};
        list->AddConvexPolyFilled(back, 8, IM_COL32(28, 20, 18, 215));
        // The line is in the picture's left part, at the same inset as the corner tips.
        image(g_edge, x, y + 70, x + 17.6f, y + h - 70);
        image(g_edge, x + w - 17.6f, y + 70, x + w, y + h - 70, 1, 0);
        bar(g_top, x, y, w, false);
        bar(g_top, x, y + h - 70.4f, w, true);
    }
    // The map menu's highlight: its two pictures, its color, and the slow pulse of
    // its see-through level (25 to 74 of 255, every 90 frames).
    void glow(float x0, float x1, float y) const {
        const int a = (int)(49.5 + 24.5 * std::cos(ImGui::GetTime() * 2.0 * 3.14159265 / 1.5));
        const ImU32 tint = IM_COL32(255, 181, 145, a);
        // The pictures' bottom fifth is empty, so what shows is placed around the
        // word: a little above its capitals, down past the tails of p and y.
        const float cap = 88.0f, above = 21.0f, below = 41.0f;
        const ImTextureID end = art(g_hlEnd), mid = art(g_hlMid);
        if (!end || !mid) {
            box(x0, y - 27, x1, y + 29, IM_COL32(214, 178, 94, a + 30), IM_COL32(255, 232, 160, 255));
            return;
        }
        list->AddImage(end, at(x0, y - above), at(x0 + cap, y + below), ImVec2(0, 0), ImVec2(1, 1), tint);
        list->AddImage(mid, at(x0 + cap, y - above), at(x1 - cap, y + below), ImVec2(0, 0), ImVec2(1, 1), tint);
        list->AddImage(end, at(x1 - cap, y - above), at(x1, y + below), ImVec2(1, 0), ImVec2(0, 1), tint);
    }
    // The pointing hand, rocking as the game's does: its 30-frame loop, in its pixels.
    void hand(float x, float y) const {
        static const int kX[30] = {-6, -5, -5, -4, -3, -2, -1, -1, 0, 0, 0, 0, 0, 0, 0,
                                   -1, -2, -2, -3, -4, -5, -6, -6, -7, -7, -7, -7, -7, -7, -7};
        static const int kY[8] = {0, 0, 1, 1, 2, 2, 3, 3};  // down as it draws back
        const int dx = kX[(int)(ImGui::GetTime() * 60.0) % 30];
        const int dy = kY[-dx > 7 ? 7 : -dx];
        const float hx = x + dx * 2.2f, hy = y + (dy - 3) * 2.2f;
        if (art(g_hand)) image(g_hand, hx, hy, hx + 88, hy + 88);
        else triangle(hx + 46, hy + 24, hx + 46, hy + 64, hx + 80, hy + 44);
    }
    // The options screen's turning arrow: twelve pictures side by side, pointing left.
    void arrow(float x, float y, bool right) const {
        const ImTextureID id = art(g_arrow);
        if (!id) {
            if (right) triangle(x + 2, y - 13, x + 2, y + 13, x + 18, y);
            else triangle(x + 16, y - 13, x + 16, y + 13, x, y);
            return;
        }
        const int f = (int)(ImGui::GetTime() * 15.0) % 12;
        float u0 = f / 12.0f, u1 = (f + 1) / 12.0f;
        if (right) std::swap(u0, u1);
        list->AddImage(id, at(x, y - 18), at(x + 18, y + 18), ImVec2(u0, 0), ImVec2(u1, 1));
    }
    // And its slider: the frame with the colored bar filled in as far as `part`.
    void slider(float x, float y, float w, float part) const {
        if (!art(g_slider)) {
            box(x, y - 9, x + w, y + 9, IM_COL32(8, 10, 20, 255), IM_COL32(214, 178, 94, 255));
            if (part > 0.0f)
                list->AddRectFilled(at(x + 4, y - 5), at(x + 4 + (w - 8) * part, y + 5), IM_COL32(236, 200, 112, 255));
            return;
        }
        image(g_slider, x, y - 13, x + w, y + 13);
        if (const ImTextureID id = art(g_slideFill); id && part > 0.0f)
            list->AddImage(id, at(x + 4, y - 9), at(x + 4 + (w - 8) * part, y + 9), ImVec2(0, 0), ImVec2(part, 1));
    }
    bool clicked(float x0, float y0, float x1, float y1) const {
        return ImGui::IsMouseClicked(0) && ImGui::IsMouseHoveringRect(at(x0, y0), at(x1, y1), false);
    }
};

enum Item { kFull, kWide, kEdges, kFrameRate, kResolution, kVsync, kAa, kHd, kVolume,
            kBright, kColor, kSharp, kGlow, kLines, kAssist, kBars,
            kMovies, kSpeed, kBind0 };  // kBind0 + 0..8
const char* const kSection[] = {"Display", "Graphics", "Effects", "Controls", "Sound", "Restart", "Quit"};
const char* const kSectionHelp[] = {"Window and screen\nlayout.", "Resolution and\nsmoothing.",
                                    "Color, sharpness\nand screen effects.", "Fast forward and\ncontroller buttons.", "Game volume.", "Start the game again\nfrom the title screen.",
                                    "Close the game."};
std::vector<Item> kRows[] = {{kFull, kFrameRate}, {kResolution, kVsync, kAa, kHd, kMovies},
                                   {kBright, kColor, kSharp, kGlow, kLines, kAssist},
                                   {kSpeed, Item(kBind0), Item(kBind0 + 1), Item(kBind0 + 2), Item(kBind0 + 3),
                                    Item(kBind0 + 4), Item(kBind0 + 5), Item(kBind0 + 6), Item(kBind0 + 7),
                                    Item(kBind0 + 8)},
                                   {kVolume}, {}, {}};
const char* const kLabel[] = {"Fullscreen", "Widescreen", "HUD at edges", "Frame rate", "Resolution", "V-sync",
                              "Antialiasing", "HD textures", "Volume",
                              "Brightness", "Color", "Sharpening", "Glow", "Scanlines", "Color assist", "Side bars",
                              "HD movies", "Speed", "A", "B", "X", "Y", "Z", "L", "R", "Start", "Fast forward"};
const char* const kHelp[] = {
    "Fills the whole screen.\nF11 does the same.",
    "Shows more to the left\nand right to fit a\nwide screen.",
    "Moves health bars,\nnames and map panels\nout to the edges of\na wide screen.",
    "Shows frames per\nsecond in the corner.",
    "How sharply the game\nis drawn.",
    "Stops tearing by\nwaiting for the screen.",
    "Smooths jagged edges.\nMSAA changes apply\nafter a restart.",
    "Uses the pack in the\ntextures folder.\nApplies after a\nrestart.",
    "How loud the game is.",
    "Lifts or deepens the\ndarker parts.",
    "How rich the colors\nare. 100% is the\noriginal.",
    "Crisper edges on\nmodels and the map.",
    "Soft light around\nbright things, white\ntext included.",
    "Dark lines like an\nold TV.",
    "For red and green\ncolor blindness:\nturns reds pinker.",
    "What fills the sides\nof screens made for\nan old TV.",
    "Sharper upscaled\ncutscenes.",
    "How fast the game\nruns while fast\nforward is held.\nTab on a keyboard."};
const char* const kBindHelp = "Press to choose a\nnew button for\nthis.";

const char* value(Item item) {
    static char text[32];
    static const char* const kAaName[] = {"Off", "FXAA", "MSAA 4x", "MSAA + FXAA"};
    static const char* const kShortRes[] = {"Match display", "480p", "720p", "1080p", "1440p", "4K"};
    bool on = false;
    if (item >= kBind0) {
        const int at = item - kBind0;
        if (g_binding == at) return "Press...";
        const int b = g_bind[at];
        static const char* const kNames[3][11] = {
            {"A", "B", "X", "Y", "Back", "Guide", "Start", "L stick", "R stick", "LB", "RB"},
            {"Cross", "Circle", "Square", "Triangle", "Create", "PS", "Options", "L3", "R3", "L1", "R1"},
            {"A", "B", "X", "Y", "Minus", "Home", "Plus", "L stick", "R stick", "L", "R"}};
        const char* const* kPad = kNames[por::pad::g_pad];
        if (b == 100) return por::pad::g_pad == por::pad::kPlayStation ? "L2" : por::pad::g_pad == por::pad::kNintendo ? "ZL" : "LT";
        if (b == 101) return por::pad::g_pad == por::pad::kPlayStation ? "R2" : por::pad::g_pad == por::pad::kNintendo ? "ZR" : "RT";
        if (b >= 0 && b < 11) return kPad[b];
        std::snprintf(text, sizeof(text), "Button %d", b);
        return text;
    }
    static const char* const kSharpName[] = {"Off", "Low", "Medium", "High"};
    static const char* const kGlowName[] = {"Off", "Low", "High"};
    static const char* const kLineName[] = {"Off", "Light", "Strong"};
    static const char* const kBarName[] = {"Blurred", "Black", "White"};
    switch (item) {
        case kSpeed: std::snprintf(text, sizeof(text), "%dx", g_fastSpeed); return text;
        case kBright: std::snprintf(text, sizeof(text), g_bright ? "%+d" : "%d", g_bright); return text;
        case kColor: std::snprintf(text, sizeof(text), "%d%%", g_color); return text;
        case kSharp: return kSharpName[g_sharp];
        case kGlow: return kGlowName[g_bloom];
        case kLines: return kLineName[g_lines];
        case kAssist: on = g_assist != 0; break;
        case kBars: return kBarName[g_bars];
        case kFull: on = g_fullscreen; break;
        case kWide: on = por::g_wide; break;
        case kEdges: on = por::g_hudEdges; break;
        case kFrameRate: on = g_showFps; break;
        case kVsync: on = g_vsync; break;
        case kHd: on = g_hdTextures; break;
        case kMovies: on = por::g_hdMovies; break;
        case kResolution: return kShortRes[g_res];
        case kAa: return kAaName[g_aa];
        case kVolume: std::snprintf(text, sizeof(text), "%d%%", (int)(g_volume * 100 + 0.5f)); return text;
    }
    return on ? "On" : "Off";
}

// The controller button or trigger held right now, or -1.
int heldButton() {
    int n = 0, found = -1;
    if (SDL_JoystickID* ids = SDL_GetGamepads(&n)) {
        if (SDL_Gamepad* pad = n > 0 ? SDL_GetGamepadFromID(ids[0]) : nullptr) {
            for (int b = 0; b < SDL_GAMEPAD_BUTTON_DPAD_UP && found < 0; ++b)
                if (b != SDL_GAMEPAD_BUTTON_GUIDE && SDL_GetGamepadButton(pad, (SDL_GamepadButton)por::pad::physical(b))) found = b;
            if (found < 0 && SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > 26000) found = 100;
            if (found < 0 && SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > 26000) found = 101;
        }
        SDL_free(ids);
    }
    return found;
}

// Waits for a button for the chosen row; Back or Backspace leaves it as it was.
// A button already in use trades places.
void bindStep() {
    const int held = heldButton();
    if (g_bindStage == 1) {
        if (held < 0) g_bindStage = 2;
    } else if (g_bindStage == 2) {
        if (held == SDL_GAMEPAD_BUTTON_BACK || ImGui::IsKeyPressed(ImGuiKey_Backspace, false)) {
            g_binding = -1, g_bindStage = 3;
        } else if (held >= 0) {
            for (int& other : g_bind)
                if (other == held) other = g_bind[g_binding];
            g_bind[g_binding] = held;
            g_binding = -1, g_bindStage = 3;
        }
    } else if (held < 0) {
        g_bindStage = 0;
    }
}

// Left and right stop at a list's first and last choice; only A goes round.
bool atEnd(Item item, int by) {
    const auto end = [by](int v, int lo, int hi) { return by < 0 ? v <= lo : v >= hi; };
    switch (item) {
        case kResolution: return end(g_res, 0, 5);
        case kAa: return end(g_aa, 0, 3);
        case kSharp: return end(g_sharp, 0, 3);
        case kGlow: return end(g_bloom, 0, 2);
        case kLines: return end(g_lines, 0, 2);
        case kBars: return end(g_bars, 0, 2);
        case kSpeed: return end(g_fastSpeed, 2, 4);
        default: return false;
    }
}

void change(Item item, int by) {
    if (item >= kBind0) {
        g_binding = item - kBind0, g_bindStage = 1;
        return;
    }
    switch (item) {
        case kSpeed: g_fastSpeed = 2 + (g_fastSpeed - 2 + by + 3) % 3; break;
        case kFull: setFullscreen(g_window, !g_fullscreen); break;
        case kWide: por::g_wide = !por::g_wide.load(); break;
        case kEdges: por::g_hudEdges = !por::g_hudEdges.load(); break;
        case kFrameRate: g_showFps = !g_showFps; break;
        case kVsync: g_vsync = !g_vsync; aurora_enable_vsync(g_vsync); break;
        case kHd: g_hdTextures = !g_hdTextures; break;
        case kMovies: por::g_hdMovies = !por::g_hdMovies.load(); break;
        case kResolution: g_res = (g_res + by + 6) % 6; applyResolution(); break;
        case kAa: g_aa = (g_aa + by + 4) % 4; aurora::webgpu::g_fxaa = (g_aa & 1) != 0; break;
        case kVolume: {
            const int v = (int)(g_volume * 100 + 0.5f) + 10 * by;
            g_volume = (v < 0 ? 0 : v > 100 ? 100 : v) / 100.0f;
            break;
        }
        case kBright: g_bright = std::clamp(g_bright + by, -5, 5); break;
        case kColor: g_color = std::clamp(g_color + 10 * by, 50, 150); break;
        case kSharp: g_sharp = (g_sharp + by + 4) % 4; break;
        case kGlow: g_bloom = (g_bloom + by + 3) % 3; break;
        case kLines: g_lines = (g_lines + by + 3) % 3; break;
        case kAssist: g_assist = !g_assist; break;
        case kBars: g_bars = (g_bars + by + 3) % 3; break;
    }
    applyEffects();
}

bool pressed(ImGuiKey pad, ImGuiKey stick, ImGuiKey key, bool repeat) {
    return ImGui::IsKeyPressed(pad, repeat) || (stick != ImGuiKey_None && ImGui::IsKeyPressed(stick, repeat)) ||
           ImGui::IsKeyPressed(key, repeat);
}

// False once the closing animation has finished.
bool drawMenu(ImGuiIO& io, bool opened) {
    static int section = 0, row = 0;
    static bool inside = false, asking = false, yes = false;
    if (opened) section = row = 0, inside = asking = yes = false, g_binding = -1, g_bindStage = 0;
    const bool busy = g_bindStage != 0;  // choosing a button: the menu holds still
    if (busy && !opened) bindStep();
    const bool live = !opened && g_open && !busy;  // the buttons that opened the menu are not a choice
    const bool up = live && pressed(ImGuiKey_GamepadDpadUp, ImGuiKey_GamepadLStickUp, ImGuiKey_UpArrow, true);
    const bool down = live && pressed(ImGuiKey_GamepadDpadDown, ImGuiKey_GamepadLStickDown, ImGuiKey_DownArrow, true);
    const bool left = live && pressed(ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadLStickLeft, ImGuiKey_LeftArrow, true);
    const bool right = live && pressed(ImGuiKey_GamepadDpadRight, ImGuiKey_GamepadLStickRight, ImGuiKey_RightArrow, true);
    const bool mirrored = por::pad::g_pad == por::pad::kNintendo;  // A, on the right, confirms
    bool accept = live && pressed(mirrored ? ImGuiKey_GamepadFaceRight : ImGuiKey_GamepadFaceDown, ImGuiKey_None, ImGuiKey_Enter, false);
    const bool back = live && pressed(mirrored ? ImGuiKey_GamepadFaceDown : ImGuiKey_GamepadFaceRight, ImGuiKey_None, ImGuiKey_Backspace, false);

    const float w = io.DisplaySize.x, h = io.DisplaySize.y;
    const float s = w / 1920.0f < h / 1012.0f ? w / 1920.0f : h / 1012.0f;
    const Canvas c{ImGui::GetForegroundDrawList(), s, (w - 1920.0f * s) / 2, (h - 1012.0f * s) / 2};

    const float x = 1190, y = 300, step = 70.4f, first = 377;  // the map menu's rows, at 2.2x
    const int rows = (int)kRows[section].size();
    // A long list starts higher so that it fits.
    const auto topOf = [&](int count) { return std::min(y, 1012.0f - (count * step + 114) - 10); };
    float top = topOf(rows);

    const int wasSection = section, wasRow = row;
    const bool wasInside = inside, wasAsking = asking, wasYes = yes;
    const auto choice = [&]() { return inside ? std::string(value(kRows[section][row])) : std::string(); };
    const std::string before = choice();
    if (!g_open) {
        // closing: it only fades away
    } else if (asking) {
        if (left || right) yes = !yes;
        if (back) asking = false, accept = false;
        if (c.clicked(760, 560, 900, 620)) yes = true, accept = true;
        if (c.clicked(1020, 560, 1160, 620)) yes = false, accept = true;
        if (accept) {
            if (yes) save(), g_restart = section == 5, g_quit = true;
            asking = false;
        }
    } else {
        bool enter = accept && !inside;
        if (!inside) {
            if (up) section = std::max(section - 1, 0);
            if (down) section = std::min(section + 1, 6);
            for (int i = 0; i < 7; ++i)
                if (c.clicked(x, first + i * step - 30, x + 264, first + i * step + 30)) section = i, inside = false, enter = true;
            if (enter) {
                if (section >= 5) asking = true, yes = false;
                else inside = true, row = 0;
            } else if (back) {
                toggle(g_window);
            }
        } else {
            if (up) row = std::max(row - 1, 0);
            if (down) row = std::min(row + 1, rows - 1);
            const float px = x - 560 - 12;
            for (int i = 0; i < rows; ++i)
                if (c.clicked(px, top + 78 + i * step - 30, px + 560, top + 78 + i * step + 30)) row = i, accept = true;
            for (int i = 0; i < 7; ++i)
                if (c.clicked(x, first + i * step - 30, x + 264, first + i * step + 30))
                    section = i, row = 0, inside = i < 5, asking = i >= 5, yes = false;
            if (inside) {
                if (left && kRows[section][row] < kBind0 && !atEnd(kRows[section][row], -1)) change(kRows[section][row], -1);
                if (accept || (right && kRows[section][row] < kBind0 && !atEnd(kRows[section][row], 1)))
                    change(kRows[section][row], 1);
                if (back) inside = false;
            }
        }
    }
    const int firstVertex = c.list->VtxBuffer.Size;
    if (g_open && !opened) {  // what just happened, said in the game's sounds
        if (inside && wasInside && row == wasRow && choice() != before) play(kSoundChange);
        else if ((asking && !wasAsking) || (inside && !wasInside)) play(kSoundPick);
        else if ((!asking && wasAsking) || (!inside && wasInside)) play(kSoundBack);
        else if (section != wasSection || row != wasRow || yes != wasYes) play(kSoundMove);
    }
    top = topOf((int)kRows[section].size());
    static Glide listBar, rowBar;
    const float listY = listBar.step(first + section * step, opened);
    const float rowY = rowBar.step(top + 78 + row * step, opened || !wasInside);

    c.panel(x, y, 264, 600);
    for (int i = 0; i < 7; ++i) {
        if (i == 0) c.glow(x + 13, x + 251, listY);
        c.text(x + 132, first + i * step, kSection[i], 44, 0.5f);
    }
    const std::vector<Item>& items = kRows[section];
    const int count = (int)items.size();
    const float pw = 560, px = x - pw - 12;
    if (inside) {  // a section's settings show only once it has been chosen
        c.panel(px, top, pw, count * step + 114);
        for (int i = 0; i < count; ++i) {
            const float ry = top + 78 + i * step;
            const bool on = inside && i == row;
            const char* v = value(items[i]);
            if (inside && i == 0) c.glow(px + 13, px + pw - 13, rowY);
            c.text(px + 44, ry, kLabel[items[i]], 38, 0.0f);
            c.text(px + pw - 62, ry, v, 38, 1.0f, on ? IM_COL32_WHITE : IM_COL32(235, 210, 200, 255));
            const float part = items[i] == kVolume ? (float)g_volume : items[i] == kBright ? (g_bright + 5) / 10.0f
                             : items[i] == kColor ? (g_color - 50) / 100.0f : -1.0f;
            float left_ = px + pw - 62 - c.width(v, 38);
            if (part >= 0.0f) {  // amounts also show on the slider, left of the figure
                c.slider(px + 262, ry, 140, part);
                left_ = px + 262;
            }
            if (on && items[i] < kBind0) {
                c.arrow(left_ - 28, ry, false);
                c.arrow(px + pw - 48, ry, true);
            }
        }
    }
    if (inside) c.hand(px - 70, rowY);
    else c.hand(x - 70, listY);

    // What the highlighted choice does, on parchment beside the menu.
    const ImU32 ink = IM_COL32(55, 35, 15, 255);
    const auto paper = [&](float left_, float top, float pw_, float ph) {
        if (art(g_paper)) c.image(g_paper, left_, top, left_ + pw_, top + ph);
        else c.box(left_, top, left_ + pw_, top + ph, IM_COL32(222, 204, 158, 255), IM_COL32(120, 92, 48, 255));
    };
    const char* title = inside ? kLabel[items[row]] : kSection[section];
    const char* help = !inside ? kSectionHelp[section] : items[row] >= kBind0 ? kBindHelp : kHelp[items[row]];
    paper(1466, y + 6, 440, 296);
    c.text(1686, y + 64, title, 36, 0.5f, ink, false);
    float ly = y + 124;
    for (const char* p = help; *p;) {
        const char* end = std::strchr(p, '\n');
        const std::string line = end ? std::string(p, end) : std::string(p);
        c.text(1686, ly, line.c_str(), 31, 0.5f, ink, false);
        ly += 42;
        p = end ? end + 1 : p + line.size();
    }
    if (asking) {
        c.list->AddRectFilled(ImVec2(0, 0), io.DisplaySize, IM_COL32(0, 0, 0, 120));
        paper(660, 320, 600, 390);
        c.text(960, 410, section == 5 ? "Restart the game?" : "Quit the game?", 46, 0.5f, ink, false);
        c.text(960, 492, "Unsaved progress will be lost.", 34, 0.5f, ink, false);
        c.text(830, 590, "Yes", 42, 0.5f, ink, false);
        c.text(1090, 590, "No", 42, 0.5f, ink, false);
        c.hand((yes ? 830 : 1090) - 120, 590);
    }

    // Open and close the way the game's map menu does (measured from its draws):
    // five frames from about half size, quickly then gently, while fading in; closing
    // runs the same steps backwards.
    static double openedAt = 0, closedAt = -1;
    if (opened) openedAt = ImGui::GetTime(), closedAt = -1;
    if (!g_open && closedAt < 0) closedAt = ImGui::GetTime();
    const double since = ImGui::GetTime() - (g_open ? openedAt : closedAt);
    const float frames = (float)(since * 60.0) + 1.0f;
    const float t = std::max(0.0f, std::min(1.0f, (g_open ? frames : 5.0f - frames) / 5.0f));
    if (t < 1.0f) {
        const float k = 1.0f - (1.0f - t) * (1.0f - t) * (1.0f - t);
        const ImVec2 pivot = c.at(1322, 492);
        for (int i = firstVertex; i < c.list->VtxBuffer.Size; ++i) {
            ImDrawVert& v = c.list->VtxBuffer[i];
            v.pos = ImVec2(pivot.x + (v.pos.x - pivot.x) * k, pivot.y + (v.pos.y - pivot.y) * k);
            const ImU32 alpha = (ImU32)(((v.col >> IM_COL32_A_SHIFT) & 0xFF) * t);
            v.col = (v.col & ~IM_COL32_A_MASK) | (alpha << IM_COL32_A_SHIFT);
        }
    }
    return t > 0.0f;
}

}  // namespace

void init() {
    if (!ImGui::GetCurrentContext()) return;
    ImGuiIO& io = ImGui::GetIO();
    io.Fonts->AddFontDefault();  // stays the font of everything else
    for (const auto& [item, folder] : {std::pair{kHd, "textures"}, std::pair{kMovies, "movies"}})
        if (std::error_code ec; !std::filesystem::is_directory(folder, ec)) std::erase(kRows[1], item);
    // A serif close to the game's, from Windows.
    for (const char* file : {"C:/Windows/Fonts/pala.ttf", "C:/Windows/Fonts/georgia.ttf"})
        if (FILE* f = std::fopen(file, "rb")) {
            std::fclose(f);
            g_font = io.Fonts->AddFontFromFileTTF(file, 80.0f);
            break;
        }
}

void draw() {
    // No ImGui frame exists until the game shows its first picture.
    if (!ImGui::GetCurrentContext() || !ImGui::GetCurrentContext()->WithinFrameScope) return;
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    // Holding X on a controller opens ImGui's window switcher (a grey wash and a
    // black box over the game). Nothing here uses it: drop it as soon as it starts.
    ImGuiContext& gui = *ImGui::GetCurrentContext();
    gui.NavWindowingTarget = gui.NavWindowingTargetAnim = nullptr;
    gui.NavWindowingToggleLayer = false;
    // ImGui's backend shows the pointer again every frame unless told to leave it.
    static double moved = -10.0;
    if (io.MouseDelta.x != 0.0f || io.MouseDelta.y != 0.0f || ImGui::IsMouseDown(0)) moved = ImGui::GetTime();
    if (g_fullscreen && !(g_open && ImGui::GetTime() - moved < 3.0)) {
        io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
        SDL_HideCursor();
    } else {
        io.ConfigFlags &= ~ImGuiConfigFlags_NoMouseCursorChange;
    }
    const float scale = io.DisplaySize.y > 540.0f ? io.DisplaySize.y / 540.0f : 1.0f;
    if (g_showFps) {
        // The game's own frames; io.Framerate only says how often the window redraws.
        static double since = 0;
        static uint64_t from = 0;
        static float rate = 0;
        const double now = ImGui::GetTime();
        if (now - since >= 0.5) {
            rate = (float)((g_stat_frames - from) / (now - since));
            since = now;
            from = g_stat_frames;
        }
        ImGui::SetNextWindowPos(ImVec2(8, 8));
        ImGui::Begin("fps", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs);
        ImGui::SetWindowFontScale(scale);
        ImGui::Text("%.0f FPS", rate);
        ImGui::End();
    }
    static bool wasOpen = false, showing = false;
    const bool opened = g_open && !wasOpen;
    wasOpen = g_open;
    if (g_open || showing) showing = drawMenu(io, opened);
}

}  // namespace por::menu

// The next queued menu sound, or -1, with the volume the game's menus give it:
// called by the game's main loop.
extern "C" int por_sound_next(int* volume) {
    using namespace por::menu;
    const std::lock_guard<std::mutex> held(g_soundLock);
    if (g_sounds.empty()) return -1;
    const int id = g_sounds.front();
    g_sounds.pop_front();
    *volume = id == kSoundOpen ? 0x69 : id == kSoundMove ? 0x4B : id == kSoundChange ? 0x55 : 0x5F;
    return id;
}
// The game's answer: a handle, or -1 if it would not play it.
extern "C" void por_sound_done(int id, int handle) {
    por::log::line("[por] menu sound %X -> %d", id, handle);
}
