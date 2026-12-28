// por: the graphics side of the runtime, rendering through Aurora.
#include "log.h"
#include "runtime/cpu_context.h"
#include "runtime/hw/hw.h"
#include "translator.h"
#include <dolphin/gx.h>
#include <aurora/texture.hpp>
#include <deque>
#include "menu.h"
#include <atomic>
namespace nwii::runtime::hw { extern std::atomic<uint32_t> g_pe_token; }

#include <aurora/aurora.h>
#include "gx/fifo.hpp"
namespace aurora::webgpu { extern float g_barPicture; }

#include <chrono>
#include <ctime>
#include <aurora/gfx.h>
#include <condition_variable>
#include <deque>
#include <thread>
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <bit>
#include <map>
#include <string>
#include <iostream>
#include <mutex>
#include <vector>

using namespace nwii::runtime;

namespace nwii::runtime {
extern MMU* g_mmu;
}

static std::mutex g_fifo_mutex;
static std::vector<uint8_t> g_hw_fifo;

// por: adaptive HUD. Panels that belong to a screen edge are told apart by the
// game code drawing them: a return address on its stack names the panel. Noted
// against the FIFO position of the draw, so vertex data is never touched.
nwii::runtime::CPUContext* g_hud_ctx;
static uint64_t g_written = 0;                  // bytes ever put in g_hw_fifo
static std::map<uint64_t, int> g_anchors;       // position of a draw -> -1 left, 1 right
static std::vector<std::pair<uint32_t, int>> g_panels;
static std::deque<std::pair<uint64_t, uint64_t>> g_sprites;  // position of a draw -> its sprite, in order
// A sprite object belongs to a screen edge when it starts within the game's HUD
// margin of that edge and stays on that half. Centred menus and titles do not.
static int edge_of(uint32_t obj) {
    auto& c = *g_hud_ctx;
    const auto ram = [](uint32_t a) { return a >= 0x80000000u && a < 0x817FFF00u; };
    const auto f = [&](uint32_t a) { return std::bit_cast<float>(c.mmu.read32(a)); };
    if (!ram(obj)) return 0;
    const uint32_t rec = c.mmu.read32(obj);
    if (!ram(rec)) return 0;
    float lo = 1e9f, hi = -1e9f;
    uint32_t e = c.mmu.read32(rec + 4);
    for (int n = 0; n < 128 && ram(e); ++n, e = c.mmu.read32(e)) {
        const uint32_t type = c.mmu.read8(e + 4);
        if (type < 1 || type > 3) continue;
        for (const uint32_t at : {0x10u, 0x20u}) {
            lo = std::min(lo, f(e + at));
            hi = std::max(hi, f(e + at));
        }
    }
    if (lo > hi) return 0;
    const float x = f(rec + 0x5C);  // the object's matrix: x translation
    lo += x;
    hi += x;
    if (lo <= 48 && hi <= 320) return -1;
    if (hi >= 592 && lo >= 320) return 1;
    return 0;
}

// Call with g_fifo_mutex held, before pushing a draw command byte.
static void note_panel() {
    auto& c = *g_hud_ctx;
    uint32_t sp = c.gpr[1], prev = sp, obj = 0;
    std::vector<uint32_t> chain;
    int anchor = 0;
    for (int i = 0; i < 12; ++i) {
        sp = c.mmu.read32(sp);
        if (sp < 0x80000000u || sp >= 0x81800000u) break;
        const uint32_t from = c.mmu.read32(sp + 4);
        chain.push_back(from);
        if (from == 0x800089A8u && i > 0) obj = c.mmu.read32(prev + 60);  // sprite object (no auto anchoring: it split faces and panels)
        for (const auto& [addr, side] : g_panels)
            if (from == addr) anchor = side;
        prev = sp;
    }
    if (anchor) g_anchors[g_written] = anchor;
    if (obj >= 0x80000000u && obj < 0x817FFF00u && por::g_hudEdges && g_sprites.size() < 200000) {
        // The list slot moves when sprites come and go; the record it points to does not.
        const uint64_t window = !chain.empty() && chain[0] == 0x80009294u;
        g_sprites.push_back({g_written, window << 32 | c.mmu.read32(obj)});
    }
}

static void load_panels() {  // hud.txt: "address side", to try out panels without rebuilding
    FILE* f = std::fopen("hud.txt", "r");
    if (!f) return;
    std::lock_guard<std::mutex> lock(g_fifo_mutex);
    g_panels.clear();
    unsigned addr;
    int side;
    while (std::fscanf(f, "%x %d", &addr, &side) == 2) g_panels.push_back({addr, side});
    std::fclose(f);
}
uint64_t g_stat_frames = 0;

namespace {

const uint8_t* guest_ptr(uint32_t guest, uint32_t& avail) {
    // Wii has two banks: MEM1 at physical 0, MEM2 at physical 0x10000000.
    const uint32_t phys = guest & 0x1FFFFFFF;
    if (!g_mmu) return nullptr;
    auto& bank = phys >= 0x10000000 ? g_mmu->mem2 : g_mmu->mem1;
    const uint32_t off = phys & 0x0FFFFFFF;
    if (off >= bank.size()) return nullptr;
    avail = (uint32_t)(bank.size() - off);
    return bank.data() + off;
}

void copy_done() { nwii::runtime::hw::pe_signal_finish(); }

std::atomic<unsigned> g_tokens{0};
unsigned long long g_render_us = 0;

void sync_point(uint32_t reg, uint32_t v) {
    if (reg == 0x45) {
        if ((v & 0xF) == 2) nwii::runtime::hw::pe_signal_finish();
    } else {
        ++g_tokens;
        nwii::runtime::hw::pe_signal_token(v & 0xFFFF, reg == 0x48);
    }
}

}  // namespace

namespace {

std::mutex g_frames_mutex;
std::condition_variable g_frames_space;
struct Frame { std::vector<uint8_t> fifo; por::Arrays arrays; bool backdrop = false; std::vector<por::MoviePicture> movie; };
std::deque<Frame> g_frames;

// Reads the game's FIFO on its own thread, so the game gets its sync tokens
// while the previous frame is still being drawn (it gives up after 5 retraces).
void translator_thread() {
    std::vector<uint8_t> pending, out;
    static uint64_t base = 0;                 // FIFO position of pending[0]
    static const uint8_t* start = nullptr;
    const por::Host host{guest_ptr, copy_done, sync_point, [](const uint8_t* cmd) {
        const uint64_t at = base + (uint64_t)(cmd - start);
        std::lock_guard<std::mutex> lock(g_fifo_mutex);
        g_anchors.erase(g_anchors.begin(), g_anchors.lower_bound(at));
        const auto it = g_anchors.find(at);
        return it == g_anchors.end() ? 0 : it->second;
    }, [](const uint8_t* cmd) -> uint64_t {
        const uint64_t at = base + (uint64_t)(cmd - start);
        std::lock_guard<std::mutex> lock(g_fifo_mutex);
        while (!g_sprites.empty() && g_sprites.front().first < at) g_sprites.pop_front();
        return g_sprites.empty() || g_sprites.front().first != at ? 0 : g_sprites.front().second;
    }};
    for (;;) {
        {
            std::lock_guard<std::mutex> lock(g_fifo_mutex);
            pending.insert(pending.end(), g_hw_fifo.begin(), g_hw_fifo.end());
            g_hw_fifo.clear();
        }
        size_t used = 0;
        start = pending.data();
        while (used < pending.size()) {
            bool frameDone = false;
            const size_t n = por::translate(pending.data() + used, pending.size() - used, out, host, frameDone);
            used += n;
            if (!frameDone) break;
            {
                // Like a real GPU, stall once we are a few frames ahead.
                std::unique_lock<std::mutex> lock(g_frames_mutex);
                g_frames_space.wait(lock, [] { return g_frames.size() < 3; });
                g_frames.push_back({std::move(out), por::takeArrays(), por::takeBackdrop(), por::takeMovie()});
            }
            out.clear();
            por::newFrame();
        }
        pending.erase(pending.begin(), pending.begin() + used);
        base += used;
        if (out.size() > (16u << 20)) out.clear();
        std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
}

// Points the renderer at a movie frame's HD picture. Done on the drawing thread;
// the last few stay registered while queued frames may still use them.
void showMovie(const por::MoviePicture& picture) {
    static std::deque<std::pair<aurora::texture::ReplacementRegistration, por::MoviePicture>> shown;
    if (!shown.empty() && shown.back().second.rgba == picture.rgba) return;
    while (shown.size() >= 3) {
        aurora::texture::unregister_replacement(shown.front().first);
        shown.pop_front();
    }
    const auto registration = aurora::texture::register_replacement(
        aurora::texture::TexturePointerKey{picture.key},
        {.bytes = *picture.rgba, .width = picture.w, .height = picture.h, .gxFormat = GX_TF_RGBA8_PC, .label = "movie"},
        {.priority = 10});
    shown.emplace_back(registration, picture);
}

}  // namespace

// Main thread: draws one finished frame, if any.
void ProcessGXFifo() {
    static const bool started = (std::thread(translator_thread).detach(), true);
    (void)started;
    static int tick = 0;
    if (++tick % 500 == 0) load_panels();
    Frame frame;
    {
        std::lock_guard<std::mutex> lock(g_frames_mutex);
        if (g_frames.empty()) return;
        frame = std::move(g_frames.front());
        g_frames.pop_front();
    }
    g_frames_space.notify_one();
    const auto r0 = std::chrono::steady_clock::now();
    aurora::webgpu::g_barPicture = frame.backdrop ? 1.0f / por::g_stretch.load() : 0.0f;
    if (aurora_begin_frame()) {
        for (const auto& picture : frame.movie) showMovie(picture);
        aurora::gx::fifo::write_data(frame.fifo.data(), (uint32_t)frame.fifo.size());
        aurora::gx::fifo::drain();
        por::menu::draw();
        aurora_end_frame();
        ++g_stat_frames;
    }
    // Aurora keeps the pointers until the next frame replaces them.
    static por::Arrays previous;
    previous = std::move(frame.arrays);
    g_render_us += std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - r0).count();
}

namespace nwii::runtime {

void GX_DL_Snapshot(uint32_t, uint32_t) {}

static inline void wgp_push(uint8_t b) { g_hw_fifo.push_back(b); ++g_written; }

static bool wgp_redirect(uint8_t b) {
    uint32_t base, end, wptr;
    nwii::runtime::hw::pi_fifo_get(base, end, wptr);
    if (base == 0) return false; 
    uint32_t cp_base = nwii::runtime::hw::cp_fifo_base_reg();
    if ((base & 0x1FFFFFFF) == (cp_base & 0x1FFFFFFF))
        return false; 
    if (!nwii::runtime::g_mmu) return false;
    nwii::runtime::g_mmu->write8(0x80000000u | (wptr & 0x1FFFFFFFu), b);
    wptr += 1;
    if ((wptr & 0x1FFFFFFF) > (end & 0x1FFFFFFF))
        wptr = base;
    nwii::runtime::hw::pi_fifo_set_wptr(wptr);
    return true;
}

void GX_WGPIPE_Write8(uint8_t val) {
    if (wgp_redirect(val)) return;
    std::lock_guard<std::mutex> lock(g_fifo_mutex);
    if (val >= 0x80 && val < 0xC0 && g_hud_ctx) note_panel();
    wgp_push(val);
}

void GX_WGPIPE_Write16(uint16_t val) {
    if (wgp_redirect(val >> 8)) { wgp_redirect(val & 0xFF); return; }
    std::lock_guard<std::mutex> lock(g_fifo_mutex);
    wgp_push(val >> 8);
    wgp_push(val & 0xFF);
}

void GX_WGPIPE_Write32(uint32_t val) {
    if (wgp_redirect(val >> 24)) {
        wgp_redirect((val >> 16) & 0xFF);
        wgp_redirect((val >> 8) & 0xFF);
        wgp_redirect(val & 0xFF);
        return;
    }
    static const bool sample = std::getenv("NWII_SAMPLE") != nullptr;  // per word: never search the environment here
    if (sample) {
        static uint64_t n = 0;
        ++n;
        if (n == 1 || n == 10 || n == 100 || n == 1000 || n == 10000 ||
            (n % 100000) == 0)
            std::cout << "[GX] WGP write32 #" << std::dec << n
                      << " fifo_bytes=" << g_hw_fifo.size() << "\n";
    }
    std::lock_guard<std::mutex> lock(g_fifo_mutex);
    wgp_push(val >> 24);
    wgp_push((val >> 16) & 0xFF);
    wgp_push((val >> 8) & 0xFF);
    wgp_push(val & 0xFF);
}

void GX_WGPIPE_WriteF32(float val) {
    union { float f; uint32_t i; } u; u.f = val;
    GX_WGPIPE_Write32(u.i);
}

void GX_WGPIPE_WriteF64(double val) {
    union { double d; uint64_t i; } u; u.d = val;
    if (wgp_redirect((u.i >> 56) & 0xFF)) {
        for (int s = 48; s >= 0; s -= 8)
            wgp_redirect((u.i >> s) & 0xFF);
        return;
    }
    std::lock_guard<std::mutex> lock(g_fifo_mutex);
    for (int s = 56; s >= 0; s -= 8)
        wgp_push((u.i >> s) & 0xFF);
}

} 
uint64_t g_prof_decode_us_accum = 0;
