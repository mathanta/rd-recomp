#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "movie.h"

namespace por {

extern std::atomic<bool> g_wide;
// How much wider than 4:3 the picture is, from the window's shape (1 = original).
extern std::atomic<float> g_stretch;
// Move corner panels out to the edges of a wide window. Off: they stay at 4:3 places.
extern std::atomic<bool> g_hudEdges;

struct Host {
    // Host pointer for a guest physical/virtual address; `avail` = bytes left.
    const uint8_t* (*ptr)(uint32_t guest, uint32_t& avail);
    // The game ran a screen/texture copy (it may be waiting for "draw done").
    void (*copyDone)();
    // BP 0x45 (draw done) / 0x47, 0x48 (sync tokens).
    void (*sync)(uint32_t reg, uint32_t value);
    int (*anchor)(const uint8_t* cmd);  // screen edge for the draw at cmd: -1, 0, 1
    uint64_t (*sprite)(const uint8_t* cmd) = nullptr;  // sprite record behind a draw (0 = none); bit 32 = drawn as a window
};

// Translates as much of [data, size) as is complete, stopping after a display
// copy (frameDone). Returns the number of input bytes used.
size_t translate(const uint8_t* data, size_t size, std::vector<uint8_t>& out, const Host& host, bool& frameDone);
void newFrame();
// Vertex and matrix data the translated frame points at; keep until drawn.
using Arrays = std::vector<std::vector<uint8_t>>;
Arrays takeArrays();
std::vector<MoviePicture> takeMovie();  // HD movie pictures the frame uses
extern std::atomic<bool> g_hdMovies;
bool takeBackdrop();  // the frame has a 4:3 picture with bars beside it
extern unsigned long long g_draws, g_verts;

}  // namespace por
