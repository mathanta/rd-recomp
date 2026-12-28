#pragma once
// Which screen edge each 2D piece of the game's sprite list belongs to when the
// window is wider than 4:3. Works on whole sprites, never on single pieces, so a
// panel cannot tear, and does not let panels that merely come close affect each
// other, so nothing flips while cursors and effects move about.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace por::hud {

struct Box {
    float x0, y0, x1, y1;
    float area() const { return std::max(0.0f, x1 - x0) * std::max(0.0f, y1 - y0); }
    void add(const Box& b) { x0 = std::min(x0, b.x0), y0 = std::min(y0, b.y0), x1 = std::max(x1, b.x1), y1 = std::max(y1, b.y1); }
};
struct Piece {
    Box box;
    uint32_t sprite;    // identity of the sprite record, 0 = not from the sprite list
    bool fixed;         // must stay (unit window, art running past the edge)
    bool light;         // additive glow
    bool spark = false; // drawn as lines: a burst of particles
};

inline float shared(const Box& a, const Box& b) {
    return Box{std::max(a.x0, b.x0), std::max(a.y0, b.y0), std::min(a.x1, b.x1), std::min(a.y1, b.y1)}.area();
}
inline float distance(const Box& a, const Box& b) {
    return std::max({a.x0 - b.x1, b.x0 - a.x1, a.y0 - b.y1, b.y0 - a.y1, 0.0f});
}

// Art running past the 4:3 edge: a conversation portrait stays where it is, a
// panel is only sliding in or out and keeps to its own edge.
inline bool portrait(const Box& b) { return b.y1 - b.y0 >= 280.0f; }

class Layout {
public:
    // -1 left edge, 0 stay, 1 right edge, for every piece.
    std::vector<int> place(const std::vector<Piece>& pieces) {
        struct Part { Box box; uint32_t sprite; bool fixed, light; int order; int parent = -1; int group = -1; int side = 0; };
        std::vector<Part> parts;
        std::vector<int> partOf(pieces.size(), -1);
        // One part = the connected pieces of one sprite (a sprite may draw both fight bars).
        for (size_t i = 0; i < pieces.size(); ++i) {
            const Piece& p = pieces[i];
            if (!p.sprite || p.spark) continue;
            int to = -1;
            for (int k = (int)parts.size() - 1; k >= 0; --k) {
                if (parts[k].sprite != p.sprite) { if (to >= 0 || (int)parts.size() - k > 40) break; continue; }
                if (distance(parts[k].box, p.box) > 16.0f) continue;
                if (to < 0) { to = k; continue; }
                // This piece links two parts: fold the earlier one's pieces in.
                parts[to].box.add(parts[k].box), parts[to].fixed |= parts[k].fixed;
                parts[to].order = std::min(parts[to].order, parts[k].order);
                for (int& q : partOf) if (q == k) q = to;
                parts[k].sprite = 0;
            }
            if (to < 0) to = (int)parts.size(), parts.push_back({p.box, p.sprite, p.fixed, p.light, (int)i});
            else parts[to].box.add(p.box), parts[to].fixed |= p.fixed, parts[to].light &= p.light;
            partOf[i] = to;
        }
        const int n = (int)parts.size();
        std::unordered_map<uint32_t, int> nth;
        std::unordered_map<uint64_t, Seen> now;
        std::vector<int> big, small;
        std::vector<uint64_t> key(n);
        std::vector<char> still(n);
        for (int i = 0; i < n; ++i) {
            Part& a = parts[i];
            if (!a.sprite) continue;
            key[i] = (uint64_t)a.sprite << 8 | (uint64_t)(nth[a.sprite]++ & 0xFF);
            const auto it = seen.find(key[i]);
            still[i] = it != seen.end() && std::fabs(it->second.box.x0 - a.box.x0) < 0.6f && std::fabs(it->second.box.y0 - a.box.y0) < 0.6f &&
                       std::fabs(it->second.box.x1 - a.box.x1) < 0.6f && std::fabs(it->second.box.y1 - a.box.y1) < 0.6f;
            if (a.light) continue;  // glows and lens flares wander over everything
            (a.box.area() >= 8000.0f ? big : small).push_back(i);
        }
        // Big parts are panels. Panels of equal width stacked on each other are one,
        // and so is a speaker standing on a full-width dialogue box.
        std::vector<int> up(n);
        for (int i = 0; i < n; ++i) up[i] = i;
        const auto root = [&](int i) { while (up[i] != i) i = up[i] = up[up[i]]; return i; };
        std::sort(big.begin(), big.end(), [&](int a, int b) { return parts[a].box.area() > parts[b].box.area(); });
        for (size_t i = 0; i < big.size(); ++i)
            for (size_t j = 0; j < i; ++j) {
                const Box &a = parts[big[i]].box, &b = parts[big[j]].box;  // b is the larger
                const bool in = shared(a, b) >= 0.5f * a.area();
                const bool stack = distance(a, b) <= 12.0f && std::fabs(a.x0 - b.x0) <= 8.0f && std::fabs(a.x1 - b.x1) <= 8.0f;
                const auto on = [](const Box& up, const Box& wide) { return wide.x1 - wide.x0 >= 440.0f && std::fabs(up.y1 - wide.y0) <= 12.0f && distance(up, wide) <= 12.0f; };
                if (in || stack || on(a, b) || on(b, a)) up[root(big[i])] = root(big[j]);
            }
        std::vector<char> held(n, 0);
        for (const int b : big) held[root(b)] |= parts[b].fixed;
        // A small part lies on one panel, or stands with its neighbours.
        std::vector<int> loose;
        for (const int i : small) {
            float best = 0.5f * parts[i].box.area();
            int on = -1;
            // A window passing over a corner panel does not take the panel's parts along.
            const bool settled = before(key[i]) != 0;
            // Painter's order: a part lies on a panel drawn before it, not on a window
            // opened over it later (an item prompt over the item list).
            for (const bool earlier : {true, false}) {
                for (const int b : big)
                    if ((settled && held[root(b)]) || (earlier && parts[b].order > parts[i].order)) continue;
                    else if (const float s = shared(parts[i].box, parts[b].box); s >= best && (on < 0 || parts[b].box.area() < parts[on].box.area())) on = b;
                if (on >= 0) break;
                // A frame piece sticking out of its own panel stays with it.
                bool edge = false;
                for (const int b : big) edge |= parts[b].order < parts[i].order && shared(parts[i].box, parts[b].box) > 0.0f;
                if (edge) break;
            }
            // With no panel of its own under it, a part lying on a pinned window is
            // the window's (a unit's portrait), whatever side it had while the
            // window was still opening.
            if (on < 0 && settled)
                for (const int b : big)
                    if (held[root(b)] && parts[b].order < parts[i].order && shared(parts[i].box, parts[b].box) >= best) on = b;
            if (on >= 0) up[i] = root(on);
            else loose.push_back(i);
        }
        for (size_t i = 0; i < loose.size(); ++i)
            for (size_t j = 0; j < i; ++j)
                if (distance(parts[loose[i]].box, parts[loose[j]].box) <= 12.0f) up[root(loose[i])] = root(loose[j]);
        std::vector<int> count(n, 0);
        for (const int i : loose) ++count[root(i)];
        for (const int i : loose) {
            if (count[root(i)] != 1) continue;  // a pointing hand, say: goes with the panel it touches
            int on = -1;
            float best = 12.0f;
            for (const bool earlier : {true, false}) {
                for (const int b : big)
                    if ((before(key[i]) != 0 && held[root(b)]) || (earlier && parts[b].order > parts[i].order)) continue;
                    else if (const float d = distance(parts[i].box, parts[b].box) - 0.001f * shared(parts[i].box, parts[b].box); d <= best) best = d, on = b;
                if (on >= 0) break;
            }
            if (on >= 0) up[i] = root(on);
        }
        // Where each group sits. Small parts on a panel do not count.
        std::vector<Box> where(n, {1e9f, 1e9f, -1e9f, -1e9f});
        std::vector<char> fixed(n, 0), panel(n, 0);
        for (const int i : big) panel[root(i)] = 1, fixed[root(i)] |= parts[i].fixed, where[root(i)].add(parts[i].box);
        for (const int i : small) if (!panel[root(i)]) fixed[root(i)] |= parts[i].fixed, where[root(i)].add(parts[i].box);
        std::vector<int> side(n, 0);
        for (int i = 0; i < n; ++i) {
            if (up[i] != i || fixed[i]) continue;
            const Box& w = where[i];
            if (!(w.y0 <= 80.0f || w.y1 >= 400.0f)) continue;
            if (w.x0 <= 60.0f && w.x1 <= 330.0f) side[i] = -1;
            else if (w.x1 >= 572.0f && w.x0 >= 282.0f) side[i] = 1;
        }
        // A panel on its way out keeps its edge, even when only some of it is left.
        for (int i = 0; i < n; ++i) {
            const int r = root(i), was = parts[i].sprite && !parts[i].light ? before(key[i]) : 0;
            if (!was || side[r] || fixed[r]) continue;
            const Box &a = parts[i].box, &b = seen[key[i]].box, &w = where[r];
            if (std::fabs(a.x0 - b.x0) > 80.0f || std::fabs(a.y0 - b.y0) > 80.0f) continue;  // the slot shows something else now
            if (was < 0 ? w.x1 <= 330.0f : w.x0 >= 282.0f) side[r] = was;
        }
        for (int i = 0; i < n; ++i) {
            Part& a = parts[i];
            if (!a.sprite) continue;
            a.side = a.light ? 0 : side[root(i)];
            // A glow goes with its panel when it sits still on it (a selected row) or is
            // a flat strip inside it (the flash on a health bar, shrinking as it drains).
            const bool strip = a.box.x1 - a.box.x0 >= 3.0f * (a.box.y1 - a.box.y0) && a.box.y1 - a.box.y0 <= 24.0f;
            if (a.light && (still[i] || strip))
                for (const int b : big) if (shared(a.box, parts[b].box) >= 0.9f * a.box.area()) a.side = side[root(b)];
            // What has not moved keeps its place, whatever passes over it.
            if (still[i] && !a.light && !panel[root(i)] && !fixed[root(i)]) a.side = seen[key[i]].side;
            now[key[i]] = {a.box, a.side};
        }
        seen.swap(now);
        std::vector<int> result(pieces.size(), 0);
        for (size_t i = 0; i < pieces.size(); ++i) if (partOf[i] >= 0) result[i] = parts[partOf[i]].side;
        // A burst belongs to the panel it starts on, and keeps that side as it spreads.
        std::unordered_map<uint32_t, Box> burst;
        for (const Piece& p : pieces)
            if (p.spark && p.sprite)
                if (const auto [it, fresh] = burst.emplace(p.sprite, p.box); !fresh) it->second.add(p.box);
        std::unordered_map<uint32_t, int> born;
        for (const auto& [sprite, box] : burst) {
            if (const auto it = sparks.find(sprite); it != sparks.end()) { born[sprite] = it->second; continue; }
            const float x = 0.5f * (box.x0 + box.x1), y = 0.5f * (box.y0 + box.y1);
            int to = 0;
            for (const int b : big)
                if (const Box& p = parts[b].box; x >= p.x0 && x <= p.x1 && y >= p.y0 && y <= p.y1) { to = side[root(b)]; break; }
            born[sprite] = to;
        }
        sparks.swap(born);
        for (size_t i = 0; i < pieces.size(); ++i)
            if (pieces[i].spark && pieces[i].sprite && !pieces[i].fixed) result[i] = sparks[pieces[i].sprite];
        return result;
    }

private:
    struct Seen { Box box; int side; };
    std::unordered_map<uint64_t, Seen> seen;
    std::unordered_map<uint32_t, int> sparks;  // side chosen for each live burst
    int before(uint64_t k) const { const auto it = seen.find(k); return it == seen.end() ? 0 : it->second.side; }
};

}  // namespace por::hud
