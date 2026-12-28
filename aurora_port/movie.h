#pragma once
// por: HD movies. The game decodes each movie frame itself; its brightness plane is
// recognised by a small signature and drawn with a 2x picture from movies/*.pak
// (made by tools/movies/upscale.py). Color stays the game's.
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG  // por_bind.h
#include "stb_image.h"
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <vector>

namespace por {

// One picture to show in place of the plane the draw stream names by `key`.
struct MoviePicture {
    const void* key = nullptr;
    std::shared_ptr<std::vector<uint8_t>> rgba;
    uint32_t w = 0, h = 0;
};

namespace movie {

using Signature = std::array<uint8_t, 192>;  // mean brightness of 16x12 blocks
struct Entry { Signature sig; uint32_t file; uint64_t at; uint32_t size, w, h; };

inline std::vector<Entry>& table() {
    static std::vector<Entry> entries;
    return entries;
}
inline std::vector<FILE*>& files() {
    static std::vector<FILE*> open;
    return open;
}

inline void load() {
    static bool done = false;
    if (done) return;
    done = true;
    std::error_code ec;
    for (const auto& item : std::filesystem::directory_iterator("movies", ec)) {
        if (item.path().extension() != ".pak") continue;
        FILE* f = std::fopen(item.path().string().c_str(), "rb");
        if (!f) continue;
        char magic[4];
        uint32_t head[3];
        if (std::fread(magic, 1, 4, f) != 4 || std::memcmp(magic, "PORM", 4) || std::fread(head, 4, 3, f) != 3) {
            std::fclose(f);
            continue;
        }
        const uint32_t which = (uint32_t)files().size();
        files().push_back(f);
        for (uint32_t i = 0; i < head[0]; ++i) {
            Entry e{};
            if (std::fread(e.sig.data(), 1, 192, f) != 192 || std::fread(&e.at, 8, 1, f) != 1 ||
                std::fread(&e.size, 4, 1, f) != 1)
                break;
            e.file = which, e.w = head[1], e.h = head[2];
            table().push_back(e);
        }
    }
}

// Signature of a w x h I8 texture as the console lays it out: 8x4 tiles.
inline Signature signature(const uint8_t* p, uint32_t w, uint32_t h) {
    Signature sig{};
    const uint32_t across = (w + 7) / 8;
    for (uint32_t j = 0; j < 12; ++j)
        for (uint32_t i = 0; i < 16; ++i) {
            const uint32_t x0 = i * w / 16, x1 = (i + 1) * w / 16, y0 = j * h / 12, y1 = (j + 1) * h / 12;
            uint32_t sum = 0;
            for (uint32_t y = y0; y < y1; ++y)
                for (uint32_t x = x0; x < x1; ++x) sum += p[((y / 4) * across + x / 8) * 32 + (y % 4) * 8 + x % 8];
            const uint32_t n = (x1 - x0) * (y1 - y0);
            sig[j * 16 + i] = (uint8_t)((sum + n / 2) / n);
        }
    return sig;
}

inline uint32_t distance(const Signature& a, const Signature& b, uint32_t stop) {
    uint32_t sum = 0;
    for (int i = 0; i < 192 && sum < stop; ++i) sum += (uint32_t)std::abs((int)a[i] - (int)b[i]);
    return sum;
}

// The movie frame this plane is, or -1. Looks just ahead of the last one first.
inline int find(const Signature& sig, uint32_t w, uint32_t h) {
    static int last = -1;
    const auto& t = table();
    const auto fits = [&](int i) { return t[i].w == w * 2 && t[i].h == h * 2; };
    int best = -1;
    uint32_t score = 192 * 4;  // a different picture differs by more than this
    for (int i = std::max(0, last); i < (int)t.size() && i < last + 8; ++i)
        if (fits(i)) {
            const uint32_t d = distance(sig, t[i].sig, score);
            if (d < score) score = d, best = i;
        }
    if (best < 0 || score > 192) {
        for (int i = 0; i < (int)t.size(); ++i)
            if (fits(i)) {
                const uint32_t d = distance(sig, t[i].sig, score);
                if (d < score) score = d, best = i;
            }
    }
    if (best >= 0) last = best;
    return best;
}

inline std::shared_ptr<std::vector<uint8_t>> picture(int index) {
    const Entry& e = table()[index];
    std::vector<uint8_t> jpeg(e.size);
    FILE* f = files()[e.file];
#ifdef _WIN32
    if (_fseeki64(f, (long long)e.at, SEEK_SET)) return nullptr;
#else
    if (fseeko(f, (off_t)e.at, SEEK_SET)) return nullptr;
#endif
    if (std::fread(jpeg.data(), 1, e.size, f) != e.size) return nullptr;
    int w = 0, h = 0, n = 0;
    uint8_t* gray = stbi_load_from_memory(jpeg.data(), (int)jpeg.size(), &w, &h, &n, 1);
    if (!gray) return nullptr;
    std::shared_ptr<std::vector<uint8_t>> rgba;
    if ((uint32_t)w == e.w && (uint32_t)h == e.h) {
        rgba = std::make_shared<std::vector<uint8_t>>((size_t)w * h * 4);
        for (size_t i = 0; i < (size_t)w * h; ++i) std::memset(rgba->data() + i * 4, gray[i], 4);
    }
    stbi_image_free(gray);
    return rgba;
}

}  // namespace movie
}  // namespace por
