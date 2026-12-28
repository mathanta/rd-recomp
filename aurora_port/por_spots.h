#pragma once
#include <array>

namespace por::bind {

// Where each of the four face actions shows in the guide: its bound face button, or for one
// bound elsewhere (a shoulder, say) a face place nothing else has taken.
inline std::array<int, 4> spots(const int* bound) {
    std::array<int, 4> at{-1, -1, -1, -1};
    bool taken[4] = {};
    for (int f = 0; f < 4; ++f)
        if (const int b = bound[f]; b >= 0 && b < 4 && !taken[b]) at[f] = b, taken[b] = true;
    for (int f = 0; f < 4; ++f)
        if (at[f] < 0 && !taken[f]) at[f] = f, taken[f] = true;
    for (int f = 0; f < 4; ++f)
        for (int k = 0; at[f] < 0 && k < 4; ++k)
            if (!taken[k]) at[f] = k, taken[k] = true;
    return at;
}

}  // namespace por::bind
