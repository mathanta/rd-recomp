// Button pictures follow the port menu's bindings. Where an action is on another button than
// usual, its guide picture, its words and its menu icons are rebuilt in memory and laid over the
// controller's set. With the usual bindings nothing is added. Pieces come from tools/buttons/binds.py.
#pragma once
#include "movie.h"  // brings stb_image, with PNG
#include "log.h"
#include "por_pad.h"
#include "por_spots.h"
#include <aurora/texture.hpp>
#include <dolphin/gx.h>
#include <dolphin/gx/GXAurora.h>
#include <array>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace por::bind {

// A B X Y Z L R Start, as the menu's table has them.
inline constexpr int kUsual[8] = {0, 1, 2, 3, 10, 100, 101, 6};

struct Image {
    std::vector<uint8_t> px;
    int w = 0, h = 0;
    explicit operator bool() const { return !px.empty(); }
};

inline Image png(const std::string& path) {
    Image im;
    int n = 0;
    if (uint8_t* p = stbi_load(path.c_str(), &im.w, &im.h, &n, 4)) {
        im.px.assign(p, p + (size_t)im.w * im.h * 4);
        stbi_image_free(p);
    }
    return im;
}

inline Image raw(const std::string& path, int w, int h) {
    Image im;
    std::ifstream f{path, std::ios::binary};
    im.px.assign(std::istreambuf_iterator<char>{f}, std::istreambuf_iterator<char>{});
    if (im.px.size() != (size_t)w * h * 4) im.px.clear();
    im.w = w, im.h = h;
    return im;
}

// Replaces the pixels at (x, y), washed toward white as the game's flashing frames are.
inline void put(Image& to, const Image& from, int x, int y, float wash = 0) {
    if (!to || !from || x + from.w > to.w || y + from.h > to.h) return;
    for (int row = 0; row < from.h; ++row) {
        uint8_t* d = &to.px[((size_t)(y + row) * to.w + x) * 4];
        std::memcpy(d, &from.px[(size_t)row * from.w * 4], (size_t)from.w * 4);
        for (int i = 0; wash > 0 && i < from.w; ++i)
            for (int c = 0; c < 3; ++c) d[i * 4 + c] = (uint8_t)(d[i * 4 + c] + (255 - d[i * 4 + c]) * wash);
    }
}

inline void apply(const int* bound) {
    static std::vector<aurora::texture::ReplacementRegistration> shown;
    static std::vector<Image> held;  // the renderer borrows these pixels
    std::vector<aurora::texture::ReplacementRegistration> fresh;
    std::vector<Image> images;
    const auto add = [&](const std::string& name, Image&& im) {
        const auto key = aurora::texture::parse_replacement_filename(name);
        if (!key || !im) return;
        images.push_back(std::move(im));
        const Image& kept = images.back();
        fresh.push_back(aurora::texture::register_replacement(
            *key, {.bytes = kept.px, .width = (uint32_t)kept.w, .height = (uint32_t)kept.h, .gxFormat = GX_TF_RGBA8_PC, .label = "bind"},
            {.priority = 2}));
    };

    const pad::Style style = pad::g_style;
    bool changed[8], any = false;
    for (int f = 0; f < 8; ++f) changed[f] = style != pad::kKeyboard && bound[f] != kUsual[f], any |= changed[f];
    if (any) {
        images.reserve(128);  // registered spans must not move
        const std::string set = std::string("pad/") + pad::folder() + "/", parts = set + "bind/";
        const auto glyph = [&](const char* size, int f, int w, int h) { return raw(parts + size + "_" + std::to_string(bound[f]), w, h); };

        // The guide's pictures: each on its own canvas, the glyph in the middle.
        struct Slot { int action; const char* name; int w, h; const char* size; int gw, gh; };
        static const Slot kSlots[] = {
            {0, "tex1_64x64_93d9c08b498485e9_5.png", 512, 512, "d192", 192, 192},
            {1, "tex1_24x24_08c664bb54e853b2_$_9.png", 192, 192, "d192", 192, 192},
            {2, "tex1_24x32_8922668a727c3125_$_9.png", 192, 256, "d192", 192, 192},
            {3, "tex1_32x24_72e4218d3a411978_$_9.png", 256, 192, "d192", 192, 192},
            {4, "tex1_48x24_ecaaf2400e91dfd4_$_9.png", 384, 192, "w384", 384, 192},
            {7, "tex1_16x16_7fbb02a6a2e39c47_$_9.png", 128, 128, "d128", 128, 128}};
        for (const Slot& s : kSlots) {
            if (!changed[s.action]) continue;
            Image canvas{std::vector<uint8_t>((size_t)s.w * s.h * 4, 0), s.w, s.h};
            put(canvas, glyph(s.size, s.action, s.gw, s.gh), (s.w - s.gw) / 2, (s.h - s.gh) / 2);
            add(s.name, std::move(canvas));
        }

        // The menu icon sheets: 96 pixel cells along the second row.
        struct Cell { int action, column; bool wide; };
        static const Cell kCells[] = {{0, 7, false}, {1, 8, false}, {3, 10, false}, {2, 11, false},
                                      {5, 13, true}, {6, 15, true}, {7, 18, false}, {4, 19, true}};
        std::vector<std::pair<Cell, Image>> cells;
        for (const Cell& c : kCells)
            if (changed[c.action]) cells.push_back({c, glyph(c.wide ? "w192" : "c96", c.action, c.wide ? 192 : 96, 96)});
        std::ifstream washes{parts + "wash.txt"};
        std::string name;
        for (float wash = 0; !cells.empty() && washes >> name >> wash;) {
            Image sheet = png(set + name);
            for (const auto& [c, im] : cells) put(sheet, im, c.column * 96, 96, wash);
            add(name, std::move(sheet));
        }

        // The words take their button's color (Nintendo's are white already).
        struct Word { int action; const char* name; bool isLong; };
        static const Word kWords[] = {
            {0, "tex1_72x24_4bb13436993d72d9_14.png", true},  {0, "tex1_40x16_daf856f822b735cf_14.png", false},
            {0, "tex1_72x24_08b0201fa5ca8474_14.png", true},  {0, "tex1_88x24_7e2e55e322fb8684_14.png", true},
            {0, "tex1_40x16_1ccda3c159fa5f4d_14.png", false}, {0, "tex1_32x16_97c572aa96ee4de8_14.png", false},
            {1, "tex1_48x32_005fb30e298422ec_14.png", false}, {1, "tex1_40x16_553a73971a3fa5e8_14.png", false},
            {1, "tex1_48x16_93ed8339cbce434f_14.png", false}, {2, "tex1_40x32_9ed29ab780265b2c_14.png", false},
            {2, "tex1_40x32_23a8f13003ed1982_14.png", false}, {3, "tex1_48x16_d6efa675a6834e36_14.png", false}};
        static const uint8_t kColor[2][4][3] = {{{110, 205, 80}, {240, 95, 70}, {90, 160, 245}, {250, 205, 60}},
                                                {{130, 170, 255}, {255, 110, 110}, {240, 150, 210}, {80, 220, 180}}};
        const auto at = spots(bound);
        for (const Word& w : kWords) {
            if (!changed[w.action] || style == pad::kNintendo) continue;
            const bool stacked = w.isLong && at[w.action] != 0;  // only the bottom place has room for one line
            Image im = png(std::string("pad/bind_words/") + (stacked ? "stacked_" : "") + w.name);
            const int b = bound[w.action];
            for (size_t i = 0; b >= 0 && b < 4 && i + 3 < im.px.size(); i += 4)
                for (int c = 0; c < 3; ++c) im.px[i + c] = (uint8_t)(im.px[i + c] * kColor[style == pad::kPlayStation][b][c] / 245 > 255 ? 255 : im.px[i + c] * kColor[style == pad::kPlayStation][b][c] / 245);
            add(w.name, std::move(im));
        }
        log::line("[por] button pictures rebuilt for your bindings: %zu", fresh.size());
    }
    aurora::texture::unregister_replacements(shown);
    shown = std::move(fresh);
    held = std::move(images);
}

}  // namespace por::bind
