// por: turns the game's raw GX FIFO stream into Aurora's. Register writes and
// draws pass through; anything that refers to guest memory (vertex arrays,
// textures, palettes, EFB copies, display lists) is rewritten with host
// pointers, using Aurora's GX_AURORA commands.
#include <utility>
#include <cstdlib>
#include "translator.h"
#include "hud_layout.h"
#include "log.h"
#include "menu.h"
#include "por_pad.h"
#include "por_spots.h"

#include <algorithm>
#include <cstdio>
#include <cmath>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <tuple>

namespace por {

std::atomic<bool> g_wide{true};  // widescreen, switched from the F1 menu
std::atomic<float> g_stretch{1.0f};
std::atomic<bool> g_hudEdges{false};
unsigned long long g_draws = 0, g_verts = 0;
namespace {

constexpr uint8_t AURORA_CMD = 0x50;

struct Out {
    std::vector<uint8_t>& v;
    void u8(uint8_t x) { v.push_back(x); }
    void u16(uint16_t x) { u8(x >> 8); u8(x & 0xFF); }
    void u32(uint32_t x) { u16(x >> 16); u16(x & 0xFFFF); }
    void u64(uint64_t x) { u32(x >> 32); u32(x & 0xFFFFFFFFu); }
    void raw(const uint8_t* p, size_t n) { v.insert(v.end(), p, p + n); }
    void cmd(uint16_t sub) { u8(AURORA_CMD); u16(sub); }
};

uint32_t be16(const uint8_t* p) { return (uint32_t)p[0] << 8 | p[1]; }
uint32_t be32(const uint8_t* p) { return be16(p) << 16 | be16(p + 2); }

struct State {
    uint32_t vcdLo = 0, vcdHi = 0;
    uint32_t vatA[8] = {}, vatB[8] = {}, vatC[8] = {};
    uint32_t base[16] = {}, stride[16] = {};
    uint32_t emittedBase[16] = {}, emittedSize[16] = {};
    const uint8_t* copy[16] = {};  // snapshot Aurora was last pointed at
    Arrays arrays;                 // snapshots belonging to the current frame
    uint32_t bp[256] = {};
    uint32_t bpMask = 0xFFFFFF;
    std::map<uint32_t, uint32_t> tlutAtTmem;  // tmem offset -> guest address
    bool texDirty[8] = {};
    float vp[6] = {};  // last viewport the game set, after the fixes below
    bool haveVp = false, ortho = false;
    int anchor = 0;             // edge the current 2D panel sits against
    float xf[0x100] = {};        // position matrices
    float projX = 0, projTx = 0; // x terms of the projection
    uint32_t proj[7] = {};       // the whole projection, as loaded
    uint32_t posMtx = 0;
    std::set<uint32_t> efbDst;   // textures that are copies of the screen
} s;

std::map<std::tuple<uint32_t, uint32_t, uint32_t, uint32_t>, uint32_t> g_texIds;

// Widescreen: the frame is stretched to the window, so 2D (orthographic) drawing
// gets a narrower, centred viewport. That keeps its shape and still clips what the
// game parks just off screen. POR_43=1 turns all of this off.

bool squeeze2d() { return g_stretch > 1.001f && s.ortho && s.haveVp && s.vp[0] >= 300.0f; }

void emitViewport(Out& o, bool narrow) {
    o.u8(0x10);  // XF load
    o.u32((5u << 16) | 0x101A);
    for (int i = 0; i < 6; ++i) {
        float f = s.vp[i];
        // vp[0] is half the width: move a panel by the space the narrower picture left.
        if (narrow && i == 3) f += s.anchor * s.vp[0] * (1.0f - 1.0f / g_stretch);
        if (narrow && i == 0) f /= g_stretch;
        uint32_t u;
        std::memcpy(&u, &f, 4);
        o.u32(u);
    }
}

uint32_t compSize(uint32_t f) { return f < 2 ? 1 : (f < 4 ? 2 : 4); }
uint32_t colorSize(uint32_t f) {
    static const uint32_t n[8] = {2, 3, 4, 2, 3, 4, 4, 4};
    return n[f & 7];
}

// Layout of one vertex for the given format: total bytes, plus where each
// indexed attribute sits.
struct Layout {
    uint32_t size = 0;
    struct Ref { uint32_t offset, bytes, array, elem; } ref[16];
    uint32_t refs = 0;
};

Layout layout(uint32_t fmt) {
    Layout l;
    const uint32_t lo = s.vcdLo, hi = s.vcdHi;
    const uint32_t a = s.vatA[fmt], b = s.vatB[fmt], c = s.vatC[fmt];
    for (int i = 0; i < 9; ++i)
        if (lo & (1u << i)) l.size += 1;  // matrix indices

    auto attr = [&](uint32_t type, uint32_t direct, uint32_t array, uint32_t elem, uint32_t indices) {
        if (!type) return;
        if (type == 1) { l.size += direct; return; }
        const uint32_t ib = type == 2 ? 1 : 2;
        for (uint32_t k = 0; k < indices; ++k) {
            l.ref[l.refs++] = {l.size, ib, array, elem};
            l.size += ib;
        }
    };

    const uint32_t posElem = ((a & 1) ? 3 : 2) * compSize((a >> 1) & 7);
    attr((lo >> 9) & 3, posElem, 0, posElem, 1);
    const bool nbt = (a >> 9) & 1, nbt3 = (a >> 31) & 1;
    const uint32_t nrmElem = (nbt ? 9 : 3) * compSize((a >> 10) & 7);
    attr((lo >> 11) & 3, nrmElem, 1, nrmElem, (nbt && nbt3) ? 3 : 1);
    attr((lo >> 13) & 3, colorSize((a >> 14) & 7), 2, colorSize((a >> 14) & 7), 1);
    attr((lo >> 15) & 3, colorSize((a >> 18) & 7), 3, colorSize((a >> 18) & 7), 1);

    const uint32_t cnt[8] = {a >> 21, b, b >> 9, b >> 18, b >> 27, c >> 5, c >> 14, c >> 23};
    const uint32_t fm[8] = {a >> 22, b >> 1, b >> 10, b >> 19, b >> 28, c >> 6, c >> 15, c >> 24};
    for (int i = 0; i < 8; ++i) {
        const uint32_t elem = ((cnt[i] & 1) ? 2 : 1) * compSize(fm[i] & 7);
        attr((hi >> (2 * i)) & 3, elem, 4 + i, elem, 1);
    }
    return l;
}

void emitArray(Out& o, const Host& host, uint32_t idx, uint32_t size) {
    const uint32_t addr = s.base[idx];
    uint32_t avail = 0;
    const uint8_t* p = host.ptr(addr, avail);
    if (!p) return;
    size = std::min(size, avail);
    // por: Aurora reads this when it draws, frames later, and the game has
    // animated the next pose by then. Hand it a copy taken now.
    if (s.emittedBase[idx] == addr) {
        size = std::max(size, s.emittedSize[idx]);
        if (size == s.emittedSize[idx] && !std::memcmp(s.copy[idx], p, size)) return;
    }
    s.arrays.emplace_back(p, p + size);
    s.copy[idx] = s.arrays.back().data();
    s.emittedBase[idx] = addr;
    s.emittedSize[idx] = size;
    o.cmd(0x0010 + idx);
    o.u64((uint64_t)(uintptr_t)s.copy[idx]);
    o.u32(size);
    o.u8(0);  // big-endian data
}

uint32_t hashBytes(const uint8_t* p, uint32_t n) {
    uint64_t h = 1469598103934665603ull;
    uint32_t i = 0;
    for (; i + 8 <= n; i += 8) {
        uint64_t w;
        std::memcpy(&w, p + i, 8);
        h = (h ^ w) * 1099511628211ull;
    }
    for (; i < n; ++i) h = (h ^ p[i]) * 1099511628211ull;
    return (uint32_t)(h ^ (h >> 32));
}

uint32_t texBytes(uint32_t w, uint32_t h, uint32_t fmt) {
    uint32_t tw = 4, th = 4, bpp = 16;
    switch (fmt) {
    case 0: case 8: case 14: tw = 8; th = 8; bpp = 4; break;
    case 1: case 2: case 9: tw = 8; th = 4; bpp = 8; break;
    case 6: bpp = 32; break;
    default: break;
    }
    return ((w + tw - 1) / tw) * ((h + th - 1) / th) * tw * th * bpp / 8;
}

// A movie's brightness plane: hand the renderer a fresh address for it, with the HD
// picture to draw there. The same plane asked for again keeps the same address.
std::vector<MoviePicture> g_movie;
const uint8_t* movieKey(const uint8_t* p, uint32_t w, uint32_t h) {
    static uint32_t lastHash = 0;
    static std::vector<uint8_t> plane[4];
    static MoviePicture last;
    static int slot = 0;
    movie::load();
    if (movie::table().empty()) return p;
    const uint32_t bytes = texBytes(w, h, 1), hash = hashBytes(p, bytes);
    if (hash != lastHash || !last.key) {
        const int index = movie::find(movie::signature(p, w, h), w, h);
        static unsigned asked = 0, found = 0;
        ++asked, found += index >= 0;
        if (asked % 150 == 1) por::log::line("[movie] %ux%u: %u of %u frames matched", w, h, found, asked);
        if (index < 0) return p;
        auto rgba = movie::picture(index);
        if (!rgba) return p;
        slot = (slot + 1) % 4;
        plane[slot].assign(p, p + bytes);
        last = {plane[slot].data(), std::move(rgba), w * 2, h * 2};
        lastHash = hash;
    }
    if (g_movie.empty() || g_movie.back().key != last.key) g_movie.push_back(last);
    return (const uint8_t*)last.key;
}

void emitTextures(Out& o, const Host& host) {
    for (uint32_t m = 0; m < 8; ++m) {
        if (!s.texDirty[m]) continue;
        const uint32_t r = m < 4 ? 0x80 + m : 0xA0 + m - 4;
        const uint32_t image0 = s.bp[r + 0x08], image3 = s.bp[r + 0x14];
        if (!image3) continue;
        const uint32_t w = (image0 & 0x3FF) + 1, h = ((image0 >> 10) & 0x3FF) + 1;
        const uint32_t fmt = (image0 >> 20) & 0xF;
        const uint32_t addr = (image3 & 0xFFFFFF) << 5;
        uint32_t avail = 0;
        const uint8_t* p = host.ptr(addr, avail);
        if (!p || texBytes(w, h, fmt) > avail) continue;

        if (fmt == 8 || fmt == 9 || fmt == 10) {
            const uint32_t set = s.bp[r + 0x18];
            auto it = s.tlutAtTmem.find(set & 0x3FF);
            if (it == s.tlutAtTmem.end()) continue;
            uint32_t tavail = 0;
            const uint8_t* t = host.ptr(it->second, tavail);
            const uint32_t entries = fmt == 8 ? 16 : (fmt == 9 ? 256 : 16384);
            if (!t || tavail < entries * 2) continue;
            o.cmd(0x0031);
            o.u8((uint8_t)m);
            o.u64((uint64_t)(uintptr_t)t);
            o.u32((set >> 10) & 3);
            o.u16((uint16_t)entries);
            o.u32(0x10000u + it->second / 32);
            o.u32(hashBytes(t, entries * 2));
        }

        const uint8_t* shown = p;
        if (g_hdMovies && fmt == 1 && ((w == 640 && h == 480) || (w == 608 && h == 448))) shown = movieKey(p, w, h);

        auto [it, added] = g_texIds.try_emplace({addr, w, h, fmt}, (uint32_t)g_texIds.size() + 1);
        o.cmd(0x0030);
        o.u8((uint8_t)m);
        o.u64((uint64_t)(uintptr_t)shown);
        o.u32(w);
        o.u32(h);
        o.u32(fmt);
        o.u32(m);  // palette slot
        o.u8(0);   // no mipmaps
        o.u32(it->second);
        o.u32(hashBytes(p, texBytes(w, h, fmt)));
        s.texDirty[m] = false;
    }
}

void efbCopy(Out& o, const Host& host, uint32_t v) {
    const uint32_t tl = s.bp[0x49], wh = s.bp[0x4A];
    const uint32_t left = tl & 0x3FF, top = (tl >> 10) & 0x3FF;
    const uint32_t w = (wh & 0x3FF) + 1, h = ((wh >> 10) & 0x3FF) + 1;
    uint32_t avail = 0;
    const uint8_t* dst = host.ptr((s.bp[0x4B] & 0xFFFFFF) << 5, avail);
    if (!dst) return;
    const bool half = (v >> 9) & 1, intensity = (v >> 15) & 1;
    const uint32_t tp = (v >> 3) & 0xF;
    const uint32_t real = (tp / 2) | ((tp & 1) << 3);
    uint32_t fmt = 6;  // RGBA8
    if (intensity) fmt = real == 0 ? 0 : 1;
    else if (real == 4 || real == 5) fmt = real;

    o.cmd(0x0035);
    o.u32(left); o.u32(top); o.u32(w); o.u32(h);
    o.cmd(0x0036);
    o.u32(half ? w / 2 : w); o.u32(half ? h / 2 : h); o.u32(fmt); o.u8(0);
    o.cmd(0x0037);
    o.u64((uint64_t)(uintptr_t)dst);
    s.efbDst.insert((s.bp[0x4B] & 0xFFFFFF) << 5);
    for (bool& d : s.texDirty) d = true;
}

// Where a 2D quad lands across the screen, -1 to 1. Quads whose positions sit in
// a guest array are only looked up when the caller passes the host.
bool screenSpan(uint8_t cmd, const uint8_t* v, uint32_t count, uint32_t stride, float& low, float& high,
                const Host* host = nullptr) {
    const uint32_t kind = cmd & 0xF8, lo = s.vcdLo, a = s.vatA[cmd & 7];
    if (count != 4 || (kind != 0x80 && kind != 0x98 && kind != 0xA0) || !((lo >> 9) & 3)) return false;
    const uint32_t how = (lo >> 9) & 3;  // 1 in place, 2 and 3 an 8 or 16 bit index
    if (how != 1 && !host) return false;
    const uint32_t fmt = (a >> 1) & 7, shift = (a >> 4) & 31, size = compSize(fmt);
    const bool three = a & 1;
    uint32_t offset = 0;
    for (int i = 0; i < 9; ++i) offset += (lo >> i) & 1;
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t* p = v + i * stride;
        const uint32_t m = (lo & 1) ? p[0] & 0x3F : s.posMtx;
        if (m * 4 + 4 > 0x100) return false;
        const uint8_t* at = p + offset;
        if (how != 1) {
            const uint32_t index = how == 2 ? at[0] : be16(at);
            uint32_t avail = 0;
            at = host->ptr(s.base[0] + index * s.stride[0], avail);
            if (!at || avail < 3 * size) return false;
        }
        float c[3] = {};
        for (int k = 0; k < (three ? 3 : 2); ++k) {
            const uint8_t* q = at + k * size;
            if (fmt == 4) {
                const uint32_t u = be32(q);
                std::memcpy(&c[k], &u, 4);
            } else {
                const int raw = fmt == 0 ? q[0] : fmt == 1 ? (int8_t)q[0] : fmt == 2 ? (int)be16(q) : (int16_t)be16(q);
                c[k] = (float)raw / (float)(1u << shift);
            }
        }
        const float* row = s.xf + m * 4;
        const float x = (row[0] * c[0] + row[1] * c[1] + row[2] * c[2] + row[3]) * s.projX + s.projTx;
        low = i ? std::min(low, x) : x;
        high = i ? std::max(high, x) : x;
    }
    return true;
}

// Anything smaller than a picture is a shade or a pattern, and so is one square
// 256x256 stretched over the screen (the dim layer behind the level-up stats).
bool isPicture() {
    const uint32_t w = s.bp[0x88] & 0x3FF, h = (s.bp[0x88] >> 10) & 0x3FF;  // size - 1
    return w >= 255 && h >= 255 && !(w == 255 && h == 255);
}

// 2D draws that must keep the whole window: anything textured with a copy of the
// screen (character outlines, blurs) and plain fills as wide as the screen (fades,
// dimming behind windows).
bool needsFullWidth(uint8_t cmd, const uint8_t* v, uint32_t count, uint32_t stride, const Host& host) {
    const bool textured = s.vcdHi & 0xFFFF;
    float low = 0, high = 0;
    const bool placed = screenSpan(cmd, v, count, stride, low, high, &host);
    // Something icon-sized is a button or a glyph even while the last screen copy is
    // still the first texture loaded (the A beside "Commanders & Victory Terms").
    if (textured && s.efbDst.count((s.bp[0x94] & 0xFFFFFF) << 5)) return !placed || high - low > 0.12f;
    if (!placed || low > -0.98f || high < 0.88f) return false;  // the game calls 608 of 640 full width
    return !textured || !isPicture();
}

size_t run(const uint8_t* d, size_t n, std::vector<uint8_t>& out, const Host& host, int depth, bool& frameDone);
bool g_bad = false;  // the parser lost its place (an unknown command)

static bool g_backdrop = false;  // this frame shows a 4:3 picture with bars

// The same picture as the narrowed viewport, made by narrowing the projection
// instead, so that art running past the 4:3 edge is not clipped there.
void emitUnclipped(Out& o, bool on) {
    emitViewport(o, !on);
    o.u8(0x10);
    o.u32((6u << 16) | 0x1020);
    for (int k = 0; k < 7; ++k) {
        uint32_t u = s.proj[k];
        if (on && k < 2) {
            float f;
            std::memcpy(&f, &u, 4);
            f /= g_stretch;
            std::memcpy(&u, &f, 4);
        }
        o.u32(u);
    }
}

struct Flat { size_t at, len; float x0, y0, x1, y1, vp[6]; uint32_t proj[7], tl, br, sprite; bool fixed, light, over, spark; };

// The game clips portraits and lists to windows inside their panels. A narrowed
// (and perhaps moved) 2D draw needs its window narrowed and moved with it.
bool windowed(uint32_t tl, uint32_t br) { return (int)((br >> 12) & 0x7FF) - (int)((tl >> 12) & 0x7FF) < 600; }

void emitScissor(Out& o, uint32_t tl, uint32_t br, int side, bool map) {
    const auto move = [&](uint32_t v, int bias) {
        float x = (float)((v >> 12) & 0x7FF) - bias;
        if (map) x = 320.0f + (x - 320.0f) / g_stretch + side * 320.0f * (1.0f - 1.0f / g_stretch);
        const int n = std::clamp((int)(x + 0.5f) + bias, 0, 0x7FF);
        return (v & 0x7FF) | ((uint32_t)n << 12);
    };
    o.u8(0x61);
    o.u32(0x20000000u | move(tl, 342));
    o.u8(0x61);
    o.u32(0x21000000u | move(br, 341));
}
std::vector<Flat> g_flat;

bool boxOf(uint8_t cmd, const uint8_t* v, uint32_t count, uint32_t stride, Flat& f, const Host* host = nullptr) {
    const uint32_t lo = s.vcdLo, a = s.vatA[cmd & 7];
    const uint32_t how = (lo >> 9) & 3;  // 1 in place, 2 and 3 an 8 or 16 bit index
    if (!count || cmd >= 0xB8 || !how || (how != 1 && !host)) return false;
    const uint32_t fmt = (a >> 1) & 7, shift = (a >> 4) & 31, size = compSize(fmt);
    uint32_t offset = 0;
    for (int i = 0; i < 9; ++i) offset += (lo >> i) & 1;
    float py, ty;
    std::memcpy(&py, &s.proj[2], 4);
    std::memcpy(&ty, &s.proj[3], 4);
    f.x0 = f.y0 = 1e9f;
    f.x1 = f.y1 = -1e9f;
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t* p = v + i * stride;
        const uint32_t m = (lo & 1) ? p[0] & 0x3F : s.posMtx;
        if (m * 4 + 12 > 0x100) return false;
        const uint8_t* at = p + offset;
        if (how != 1) {
            uint32_t avail = 0;
            at = host->ptr(s.base[0] + (how == 2 ? at[0] : be16(at)) * s.stride[0], avail);
            if (!at || avail < 3 * size) return false;
        }
        float c[3] = {};
        for (int k = 0; k < ((a & 1) ? 3 : 2); ++k) {
            const uint8_t* q = at + k * size;
            if (fmt == 4) {
                const uint32_t u = be32(q);
                std::memcpy(&c[k], &u, 4);
            } else {
                const int raw = fmt == 0 ? q[0] : fmt == 1 ? (int8_t)q[0] : fmt == 2 ? (int)be16(q) : (int16_t)be16(q);
                c[k] = (float)raw / (float)(1u << shift);
            }
        }
        const float* r = s.xf + m * 4;
        const float x = ((r[0] * c[0] + r[1] * c[1] + r[2] * c[2] + r[3]) * s.projX + s.projTx + 1.0f) * 320.0f;
        const float y = (1.0f - (r[4] * c[0] + r[5] * c[1] + r[6] * c[2] + r[7]) * py - ty) * 240.0f;
        f.x0 = std::min(f.x0, x), f.x1 = std::max(f.x1, x);
        f.y0 = std::min(f.y0, y), f.y1 = std::max(f.y1, y);
    }
    return true;
}

// Move the pieces that belong to a screen edge there (see hud_layout.h).
void anchorPieces(std::vector<uint8_t>& out) {
    static hud::Layout layout;
    std::vector<hud::Piece> pieces;
    pieces.reserve(g_flat.size());
    for (const Flat& f : g_flat) pieces.push_back({{f.x0, f.y0, f.x1, f.y1}, f.sprite, f.fixed, f.light, f.spark});
    const std::vector<int> side = layout.place(pieces);
    std::vector<uint8_t> result;
    size_t done = 0;
    float end[6];
    std::memcpy(end, s.vp, sizeof(end));
    for (size_t i = 0; i < g_flat.size(); ++i) {
        const Flat& f = g_flat[i];
        if (!side[i] || f.fixed || f.at < done || f.at + f.len > out.size()) continue;
        result.insert(result.end(), out.begin() + done, out.begin() + f.at);
        std::memcpy(s.vp, f.vp, sizeof(f.vp));
        Out o{result};
        s.anchor = side[i];
        if (f.over) {  // was set up to be drawn past the 4:3 edge; the window's edge clips it now
            uint32_t proj[7];
            std::memcpy(proj, s.proj, sizeof(proj));
            std::memcpy(s.proj, f.proj, sizeof(proj));
            emitUnclipped(o, false);
            std::memcpy(s.proj, proj, sizeof(proj));
        } else {
            emitViewport(o, true);
        }
        if (windowed(f.tl, f.br)) emitScissor(o, f.tl, f.br, side[i], true);
        result.insert(result.end(), out.begin() + f.at, out.begin() + f.at + f.len);
        s.anchor = 0;
        if (f.over && windowed(f.tl, f.br)) emitScissor(o, f.tl, f.br, 0, false);
        emitViewport(o, true);  // what was in effect before this piece
        done = f.at + f.len;
    }
    std::memcpy(s.vp, end, sizeof(end));
    if (!done) return;
    result.insert(result.end(), out.begin() + done, out.end());
    out.swap(result);
}

// A textured picture covering the game's whole screen (movies, chapter cards).
bool isBackdrop(uint8_t cmd, const uint8_t* v, uint32_t count, uint32_t stride) {
    float low = 0, high = 0;
    if (!(s.vcdHi & 0xFFFF) || !screenSpan(cmd, v, count, stride, low, high) || low > -0.98f || high < 0.88f) return false;
    return isPicture();
}

// Returns bytes used by the command at d, 0 if it is not all there yet.
// The control guide, laid out like an Xbox pad. Its pieces follow their panel
// (176x112) in the draw list; each is known by where the game puts it on the panel
// and moved to its new place there. tools/buttons/make.py draws the matching art.
bool guideMove(const uint8_t* d, size_t len, uint32_t count, uint32_t stride, std::vector<uint8_t>& moved) {
    static float left = 0, top = 0;
    static int pieces = 0;
    if (!s.ortho || count != 4 || stride < 12 || ((s.vcdLo >> 9) & 3) != 1 || ((s.vatA[d[0] & 7] >> 1) & 7) != 4) return false;
    uint32_t skip = 3;
    for (int i = 0; i < 9; ++i) skip += (s.vcdLo >> i) & 1;
    const auto read = [&](const uint8_t* q) {
        const uint32_t u = be32(q);
        float f;
        std::memcpy(&f, &u, 4);
        return f;
    };
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    for (uint32_t i = 0; i < 4; ++i) {
        const float x = read(d + skip + i * stride), y = read(d + skip + i * stride + 4);
        x0 = std::min(x0, x), x1 = std::max(x1, x), y0 = std::min(y0, y), y1 = std::max(y1, y);
    }
    const uint32_t tw = (s.bp[0x88] & 0x3FF) + 1, th = ((s.bp[0x88] >> 10) & 0x3FF) + 1, fmt = (s.bp[0x88] >> 20) & 0xF;
    if (tw == 176 && th == 112 && fmt == 0) {
        left = x0, top = y0, pieces = 20;
        return false;
    }
    if (!pieces) return false;
    --pieces;
    // where the game has it, what it is drawn with, where it goes
    struct Move { float fromX, fromY; uint32_t fmt; float toX, toY; };
    static const Move kMoves[] = {
        {83, 69, 5, 96, 88},    {85, 71, 14, 96, 88},   // A and its ring
        {58, 84, 9, 120, 66},   {114, 63, 9, 72, 66},   {79, 43, 9, 96, 44},  // B, X, Y
        {112, 99, 14, 134, 96}, {27, 84, 14, 154, 66},  {150, 63, 14, 42, 64},  // what A, B, X do
        {116, 36, 14, 138, 40}, {116, 40, 14, 138, 40},                         // and Y
        {28, 66, 9, 13, 96},    {27, 50, 14, 46, 96}};                        // Start and what it does
    // Nintendo: A on the right and X on top, the cluster 8 units left to make room.
    static const Move kNintendo[] = {
        {83, 69, 5, 108, 66},   {85, 71, 14, 108, 66},  // A and its ring
        {58, 84, 9, 84, 88},    {114, 63, 9, 84, 44},   {79, 43, 9, 60, 66},   // B, X, Y
        {112, 99, 14, 146, 66}, {27, 84, 14, 122, 100}, {150, 63, 14, 126, 38},  // what A, B, X do
        {116, 36, 14, 30, 64},  {116, 40, 14, 30, 64},                           // and Y
        {28, 66, 9, 13, 96},    {27, 50, 14, 46, 96}};
    const bool nintendo = pad::g_style == pad::kNintendo;
    const float cx = (x0 + x1) / 2 - left, cy = (y0 + y1) / 2 - top;
    for (const Move& m : nintendo ? kNintendo : kMoves) {
        // Labels come in several sizes, placed a few units higher or lower.
        const bool label = m.fmt == 14 && m.fromY != 71;
        if (m.fmt != fmt || std::fabs(cx - m.fromX) > 2.5f || std::fabs(cy - m.fromY) > (label ? 10.0f : 2.5f)) continue;
        // A wide label starts (or, left of X, ends) clear of its button.
        // A rebound face action shows where its button is: art, ring and words together.
        const Move* table = nintendo ? kNintendo : kMoves;
        const bool words = label;
        const auto actionOf = [](const Move& e) {
            if (e.fmt == 5 || (e.fmt == 14 && e.fromY == 71) || (e.fmt == 14 && e.fromX == 112)) return 0;
            if ((e.fmt == 9 && e.fromX == 58) || (e.fmt == 14 && e.fromX == 27 && e.fromY == 84)) return 1;
            if ((e.fmt == 9 && e.fromX == 114) || (e.fmt == 14 && e.fromX == 150)) return 2;
            if ((e.fmt == 9 && e.fromX == 79) || (e.fmt == 14 && e.fromX == 116)) return 3;
            return -1;
        };
        const int action = actionOf(m);
        int spot = action;
        if (action >= 0 && pad::g_style != pad::kKeyboard) spot = bind::spots(por::menu::g_bind)[action];
        const Move* there = &m;
        if (spot != action) {
            // The same kind of piece (button, ring or words) of the action that lives there.
            const bool ring = m.fmt == 14 && m.fromY == 71;
            for (int k = 0; k < 12; ++k) {
                const Move& e = table[k];
                const bool eRing = e.fmt == 14 && e.fromY == 71, eWords = e.fmt == 14 && !eRing;
                if (actionOf(e) == spot && eRing == ring && eWords == words) { there = &e; break; }
            }
            if (ring && there == &m)  // only A has a ring of its own: put it on the spot's button
                for (int k = 0; k < 12; ++k)
                    if (actionOf(table[k]) == spot && table[k].fmt != 14) { there = &table[k]; break; }
        }
        const float toY = there->toY;
        float toX = there->toX;
        // Long A words are pictured on two lines, 48 x 32, where the place for them is narrow:
        // Nintendo always, the others when A is bound away from the bottom button.
        const bool stacked = label && action == 0 && tw > 48 && (nintendo || spot != 0) && por::menu::g_hdTextures;
        const float half = stacked ? 24.0f : tw / 2.0f;
        if (label && action >= 0) {
            if (nintendo) {  // right of A, B, X and left of Y
                if (spot == 0) toX = std::max(toX, 122 + half);
                else if (spot == 1) toX = std::max(toX, 96 + half);
                else if (spot == 2) toX = std::max(toX, 98 + half);
                else toX = std::min(toX, 48 - half);
            } else {
                if (spot == 0) toX = std::max(toX, 108 + half);
                else if (spot == 1) toX = std::max(toX, 132 + half);
                else if (spot == 2) toX = std::min(toX, 60 - half);
                else toX = std::max(toX, 110 + half);
            }
        }
        moved.assign(d, d + len);
        for (uint32_t i = 0; i < 4; ++i)
            for (int axis = 0; axis < 2; ++axis) {
                uint8_t* q = moved.data() + skip + i * stride + axis * 4;
                float f = read(q) + (axis ? toY - m.fromY : toX - m.fromX);
                if (stacked) {  // same corner, new size
                    const float was = read(d + skip + i * stride + axis * 4);
                    const float mid = axis ? (y0 + y1) / 2 : (x0 + x1) / 2;
                    const float centre = axis ? top + cy + toY - m.fromY : left + toX;
                    f = centre + (was < mid ? -1.0f : 1.0f) * (axis ? 16.0f : 24.0f);
                }
                uint32_t u;
                std::memcpy(&u, &f, 4);
                q[0] = u >> 24, q[1] = u >> 16, q[2] = u >> 8, q[3] = u;
            }
        return true;
    }
    return false;
}

size_t one(const uint8_t* d, size_t n, std::vector<uint8_t>& out, const Host& host, int depth, bool& frameDone) {
    Out o{out};
    const uint8_t cmd = d[0];
    if (cmd == 0x00) return 1;
    if (cmd == 0x48 || cmd == 0x44) { o.u8(cmd); std::memset(s.emittedBase, 0, sizeof(s.emittedBase)); return 1; }

    if (cmd == 0x08) {
        if (n < 6) return 0;
        const uint8_t reg = d[1];
        const uint32_t v = be32(d + 2);
        if (reg == 0x30) s.posMtx = v & 0x3F;
        if (reg == 0x50) s.vcdLo = v;
        else if (reg == 0x60) s.vcdHi = v;
        else if (reg >= 0x70 && reg <= 0x77) s.vatA[reg - 0x70] = v;
        else if (reg >= 0x80 && reg <= 0x87) s.vatB[reg - 0x80] = v;
        else if (reg >= 0x90 && reg <= 0x97) s.vatC[reg - 0x90] = v;
        else if (reg >= 0xA0 && reg <= 0xAF) { s.base[reg - 0xA0] = v & 0x1FFFFFFF; return 6; }
        else if (reg >= 0xB0 && reg <= 0xBF) s.stride[reg - 0xB0] = v & 0xFF;
        o.raw(d, 6);
        return 6;
    }

    if (cmd == 0x10) {
        if (n < 5) return 0;
        const size_t len = 5 + 4 * (((be32(d + 1) >> 16) & 0xFFFF) + 1);
        if (n < len) return 0;
        o.raw(d, len);
        const uint32_t xfAddr = be32(d + 1) & 0xFFFF;
        for (uint32_t i = 0; i < (len - 5) / 4 && xfAddr + i < 0x100; ++i) {
            const uint32_t u = be32(d + 5 + 4 * i);
            std::memcpy(&s.xf[xfAddr + i], &u, 4);
        }
        if (xfAddr == 0x1018) s.posMtx = be32(d + 5) & 0x3F;
        // Viewport: real hardware offsets the EFB by 342 (Aurora assumes 340), and the game uses
        // depth ranges slightly outside 0..1, which WebGPU rejects.
        if ((be32(d + 1) & 0xFFFF) == 0x101A && len >= 5 + 6 * 4) {
            uint8_t* v = o.v.data() + o.v.size() - len + 5;
            auto get = [v](int i) { const uint32_t u = be32(v + 4 * i); float f; std::memcpy(&f, &u, 4); return f; };
            auto put = [v](int i, float f) {
                uint32_t u; std::memcpy(&u, &f, 4);
                for (int b = 0; b < 4; ++b) v[4 * i + b] = u >> (24 - 8 * b);
            };
            const float farZ = std::clamp(get(5), 0.0f, 16777215.0f);
            put(2, std::clamp(get(2), 0.0f, farZ));
            put(3, get(3) - 2.0f);
            put(4, get(4) - 2.0f);
            put(5, farZ);
            for (int k = 0; k < 6; ++k) s.vp[k] = get(k);
            s.haveVp = true;
            if (squeeze2d()) {
                o.v.resize(o.v.size() - len);
                emitViewport(o, true);
            }
        }
        if ((be32(d + 1) & 0xFFFF) == 0x1020 && len == 5 + 7 * 4) {
            const bool was = squeeze2d();
            for (int k = 0; k < 7; ++k) s.proj[k] = be32(d + 5 + 4 * k);
            s.ortho = be32(d + 5 + 6 * 4) == 1;
            const uint32_t px = be32(d + 5), tx = be32(d + 9);
            std::memcpy(&s.projX, &px, 4);
            std::memcpy(&s.projTx, &tx, 4);
            if (s.haveVp && squeeze2d() != was) emitViewport(o, squeeze2d());
        }
        return len;
    }

    if (cmd == 0x20 || cmd == 0x28 || cmd == 0x30 || cmd == 0x38) {
        if (n < 5) return 0;
        const uint32_t idx = 12 + (cmd - 0x20) / 8;
        // index, then (words - 1) in the top four bits of the destination
        emitArray(o, host, idx, be16(d + 1) * s.stride[idx] + ((be16(d + 3) >> 12) + 1) * 4);
        o.raw(d, 5);
        return 5;
    }

    if (cmd == 0x40) {
        if (n < 9) return 0;
        const uint32_t addr = be32(d + 1), size = be32(d + 5);
        uint32_t avail = 0;
        const uint8_t* p = host.ptr(addr, avail);
        if (p && size <= avail && depth < 2) {
            const size_t mark = out.size();
            g_bad = false;
            run(p, size, out, host, depth + 1, frameDone);
            if (g_bad) {  // drop the whole list: half-read vertex data crashes the renderer
                static int told = 0;
                if (told++ < 20) por::log::line("[XLAT] dropped display list %08X size %u", addr, size);
                out.resize(mark);
                g_bad = false;
            }
        }
        return 9;
    }

    if (cmd == 0x61) {
        if (n < 5) return 0;
        const uint32_t word = be32(d + 1);
        const uint8_t reg = word >> 24;
        const uint32_t v = (s.bp[reg] & ~s.bpMask) | (word & s.bpMask);
        s.bp[reg] = v;
        s.bpMask = reg == 0xFE ? (word & 0xFFFFFF) : 0xFFFFFF;

        if ((reg >= 0x80 && reg <= 0x9B) || (reg >= 0xA0 && reg <= 0xBB))
            s.texDirty[(reg & 3) + (reg >= 0xA0 ? 4 : 0)] = true;
        if (reg == 0x65) {
            s.tlutAtTmem[word & 0x3FF] = (s.bp[0x64] & 0xFFFFFF) << 5;
            for (bool& dirty : s.texDirty) dirty = true;
        }
        if (reg == 0x45 || reg == 0x47 || reg == 0x48) host.sync(reg, v);
        if (reg == 0x52) {
            if (!(v & 0x4000)) {
                efbCopy(o, host, v);
            } else {
                const uint32_t tl = s.bp[0x49], wh = s.bp[0x4A];
                o.cmd(0x003B);
                o.u32(tl & 0x3FF);
                o.u32((tl >> 10) & 0x3FF);
                o.u32((wh & 0x3FF) + 1);
                o.u32(((wh >> 10) & 0x3FF) + 1);
            }
            o.raw(d, 5);
            host.copyDone();
            if (v & 0x4000) frameDone = true;
            return 5;
        }
        if (reg == 0x59) {
            // Scissor box offset: hardware holds (x + 342) / 2, Aurora decodes it as (x - 342) / 2.
            const uint32_t x = ((v & 0x3FF) - 342) & 0x3FF, y = (((v >> 10) & 0x3FF) - 342) & 0x3FF;
            o.u8(0x61);
            o.u32(0x59000000u | (y << 10) | x);
            return 5;
        }
        o.raw(d, 5);
        return 5;
    }

    if (cmd >= 0x80 && cmd <= 0xBF) {
        if (n < 3) return 0;
        const uint32_t count = be16(d + 1);
        const Layout l = layout(cmd & 7);
        const size_t len = 3 + (size_t)count * l.size;
        if (n < len) return 0;
        uint32_t need[16] = {};
        for (uint32_t r = 0; r < l.refs; ++r) {
            const auto& ref = l.ref[r];
            const uint32_t skip = ref.bytes == 1 ? 0xFF : 0xFFFF;  // marks a dropped vertex
            const uint8_t* p = d + 3 + ref.offset;
            uint32_t top = 0;
            bool any = false;
            for (uint32_t i = 0; i < count; ++i, p += l.size) {
                const uint32_t x = ref.bytes == 1 ? *p : be16(p);
                if (x == skip) continue;
                any = true;
                top = std::max(top, x);
            }
            if (any) need[ref.array] = std::max(need[ref.array], top * s.stride[ref.array] + ref.elem);
        }
        for (uint32_t i = 0; i < 12; ++i)
            if (need[i]) emitArray(o, host, i, need[i]);
        emitTextures(o, host);
        const int side = depth == 0 && host.anchor ? host.anchor(d) : 0;
        if (side != s.anchor) {
            s.anchor = side;
            if (squeeze2d()) emitViewport(o, true);
        }
        // The button guide parks past the right edge when hidden; the wider window would show it.
        Flat parked;
        if (squeeze2d() && boxOf(cmd, d + 3, count, l.size, parked) && parked.x0 >= 628 && parked.y0 >= 320 && parked.y1 <= 470)
            return len;
        std::vector<uint8_t> moved;
        const uint8_t* draw = guideMove(d, len, count, l.size, moved) ? moved.data() : d;
        const bool fill = squeeze2d() && needsFullWidth(cmd, draw + 3, count, l.size, host);
        if (!fill && squeeze2d() && isBackdrop(cmd, draw + 3, count, l.size)) g_backdrop = true;
        // Characters in front of a 4:3 picture are shown whole, out into the bars.
        // The same for art reaching past the 4:3 edge over a 3D scene.
        // What the game parks entirely off the picture stays hidden.
        float low = 0, high = 0;
        const bool whole = !fill && squeeze2d() && (s.vcdHi & 0xFFFF) && !isBackdrop(cmd, draw + 3, count, l.size) &&
                           screenSpan(cmd, draw + 3, count, l.size, low, high) && low < 0.97f && high > -0.97f &&
                           (g_backdrop || low < -1.001f || high > 1.001f);
        if (whole) emitUnclipped(o, true);
        if (fill) emitViewport(o, false);
        const uint32_t tl = s.bp[0x20], br = s.bp[0x21];
        const bool clip = !fill && !whole && squeeze2d() && windowed(tl, br);
        if (clip) emitScissor(o, tl, br, s.anchor, true);
        Flat flat;
        if (g_hudEdges && !fill && !g_backdrop && squeeze2d() && g_flat.size() < 3000 && depth == 0 && host.sprite) {
            const uint64_t from = host.sprite(d);
            if (from && boxOf(cmd, draw + 3, count, l.size, flat, &host)) {
                flat.at = o.v.size(), flat.len = len;
                std::memcpy(flat.vp, s.vp, sizeof(flat.vp));
                flat.tl = tl, flat.br = br, flat.sprite = (uint32_t)from;
                // The window beside a unit belongs to the unit, not to the screen.
                const bool unit = (from >> 32) && std::fabs(flat.x1 - flat.x0 - 240) < 3 && std::fabs(flat.y1 - flat.y0 - 88) < 3;
                flat.over = whole;
                std::memcpy(flat.proj, s.proj, sizeof(flat.proj));
                flat.fixed = unit || (whole && hud::portrait({flat.x0, flat.y0, flat.x1, flat.y1}));
                // A plain colored shape (4x4 white texture) is part of a panel, never a glow.
                flat.light = (s.bp[0x41] & 1) && ((s.bp[0x41] >> 5) & 7) == 1 && (s.bp[0x88] & 0x3FF) > 3;
                flat.spark = cmd >= 0xA8;
                g_flat.push_back(flat);
            }
        }
        o.raw(draw, len);
        if (clip) emitScissor(o, tl, br, 0, false);
        if (fill) emitViewport(o, true);
        if (whole) emitUnclipped(o, false);
        ++g_draws;
        g_verts += count;
        return len;
    }

    static int warned = 0;
    if (warned++ < 20) std::fprintf(stderr, "[XLAT] unknown GX command 0x%02X\n", cmd);
    g_bad = true;
    return 1;
}

size_t run(const uint8_t* d, size_t n, std::vector<uint8_t>& out, const Host& host, int depth, bool& frameDone) {
    size_t used = 0, last = 0;
    static int dumps = 0;
    while (used < n) {
        const bool was = g_bad;
        const size_t k = one(d + used, n - used, out, host, depth, frameDone);
        if (g_bad && !was && dumps < 4) {  // where it first went wrong
            ++dumps;
            char hex[3 * 48 + 1] = {};
            for (size_t i = 0; i < 48 && last + i < n; ++i) std::snprintf(hex + 3 * i, 4, "%02X ", d[last + i]);
            por::log::line("[XLAT] lost place: depth=%d at=%zu of %zu, previous command at %zu; vcd=%08X %08X vat0=%08X %08X %08X", depth, used, n,
                           last, s.vcdLo, s.vcdHi, s.vatA[d[last] & 7], s.vatB[d[last] & 7], s.vatC[d[last] & 7]);
            por::log::line("[XLAT] from previous: %s", hex);
        }
        if (!k || (g_bad && depth > 0)) break;
        last = used;
        used += k;
        if (depth == 0 && frameDone) break;  // hand over one frame at a time
    }
    return used;
}

}  // namespace

size_t translate(const uint8_t* data, size_t size, std::vector<uint8_t>& out, const Host& host, bool& frameDone) {
    frameDone = false;
    const size_t used = run(data, size, out, host, 0, frameDone);
    if (frameDone) {
        if (!g_backdrop && g_hudEdges) anchorPieces(out);
        g_flat.clear();
    }
    return used;
}

std::vector<MoviePicture> takeMovie() { return std::exchange(g_movie, {}); }
std::atomic<bool> g_hdMovies{true};

// Guest arrays and textures can change between frames.
Arrays takeArrays() { return std::exchange(s.arrays, {}); }

bool takeBackdrop() { return std::exchange(g_backdrop, false); }

void newFrame() {
    std::memset(s.emittedBase, 0, sizeof(s.emittedBase));
    std::memset(s.emittedSize, 0, sizeof(s.emittedSize));
    for (bool& d : s.texDirty) d = true;
}

}  // namespace por

// Asked by the recompiled camera code.
float por_aspect_scale() { return por::g_stretch; }
