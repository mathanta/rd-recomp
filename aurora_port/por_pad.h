// Which family of controller is in use: its button pictures, names and layout.
#pragma once
#include <SDL3/SDL.h>
#include <atomic>
#include <fstream>
#include <string>

namespace por::pad {

enum Style { kXbox, kPlayStation, kNintendo, kKeyboard };
inline std::atomic<Style> g_style{kXbox};  // pictures shown; the game thread reads it too
inline std::atomic<Style> g_pad{kXbox};    // the connected controller, whatever is shown
inline bool g_keys = false;                // a key was pressed more recently than the controller

inline const char* folder() { return g_style == kKeyboard ? "keyboard" : g_style == kPlayStation ? "ps" : g_style == kNintendo ? "nintendo" : "xbox"; }

// Saved bindings name buttons by their Xbox places. Nintendo has A/B and X/Y the
// other way round, and the letters are what should match. Its own inverse.
inline int physical(int b) { return g_pad == kNintendo && b >= 0 && b < 4 ? b ^ 1 : b; }

// pad.txt (xbox, ps, nintendo or keyboard) overrides what the connected controller says.
inline void detect() {
    std::string forced;
    if (std::ifstream f{"pad.txt"}) f >> forced;
    if (!SDL_WasInit(SDL_INIT_GAMEPAD)) SDL_InitSubSystem(SDL_INIT_GAMEPAD);
    Style style = kXbox;
    int n = 0;
    if (SDL_JoystickID* ids = SDL_GetGamepads(&n)) {
        if (n > 0) {
            const SDL_GamepadType t = SDL_GetGamepadTypeForID(ids[0]);
            if (t == SDL_GAMEPAD_TYPE_PS3 || t == SDL_GAMEPAD_TYPE_PS4 || t == SDL_GAMEPAD_TYPE_PS5) style = kPlayStation;
            if (t == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO || t == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT ||
                t == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT || t == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR)
                style = kNintendo;
        }
        SDL_free(ids);
    }
    if (forced == "xbox") style = kXbox;
    if (forced == "ps") style = kPlayStation;
    if (forced == "nintendo") style = kNintendo;
    g_pad = style;
    g_style = forced == "keyboard" || (forced.empty() && (g_keys || n == 0)) ? kKeyboard : style;
}

}  // namespace por::pad
