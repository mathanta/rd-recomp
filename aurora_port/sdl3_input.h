#pragma once
// por: keyboard + gamepad as GameCube pad 1, on SDL3.
#include "input/input_source.h"
#include "menu.h"
#include "por_pad.h"
#include <SDL3/SDL.h>
#include <cstdio>
#include <cstdlib>

namespace por {

class Sdl3Source : public nwii::runtime::input::IInputSource {
public:
    // The game sees nothing while the port menu (or its Start + Select combo) is
    // in use, and then nothing until every button has been let go.
    void update(nwii::runtime::input::GameCubePadState pads[4],
                nwii::runtime::input::WiimoteState[4]) override {
        fast_ = SDL_GetKeyboardState(nullptr)[SDL_SCANCODE_TAB];
        read(pads);
        por::menu::g_fast = fast_;
        auto& p = pads[0];
        const bool back = pad_ && SDL_GetGamepadButton(pad_, SDL_GAMEPAD_BUTTON_BACK);
        if (por::menu::g_open || (back && (p.buttons & 0x1010))) block_ = true;
        if (!block_) return;
        if (!por::menu::g_open && !back && !p.buttons) block_ = false;
        p.buttons = 0;
        p.stick_x = p.stick_y = p.substick_x = p.substick_y = 0;
        p.trigger_l = p.trigger_r = 0;
    }

private:
    void read(nwii::runtime::input::GameCubePadState pads[4]) {
        auto& p = pads[0];
        p.err = 0;
        const bool* k = SDL_GetKeyboardState(nullptr);
        auto key = [&](SDL_Scancode c, uint16_t bit) { if (k[c]) p.buttons |= bit; };
        key(SDL_SCANCODE_LEFT, 0x0001);
        key(SDL_SCANCODE_RIGHT, 0x0002);
        key(SDL_SCANCODE_DOWN, 0x0004);
        key(SDL_SCANCODE_UP, 0x0008);
        key(SDL_SCANCODE_E, 0x0010);          // Z
        key(SDL_SCANCODE_R, 0x0020);          // R
        key(SDL_SCANCODE_Q, 0x0040);          // L
        key(SDL_SCANCODE_SPACE, 0x0100);      // A
        key(SDL_SCANCODE_BACKSPACE, 0x0200);  // B
        key(SDL_SCANCODE_X, 0x0400);
        key(SDL_SCANCODE_Y, 0x0800);
        key(SDL_SCANCODE_RETURN, 0x1000);     // Start
        if (k[SDL_SCANCODE_W]) p.stick_y = 127;
        if (k[SDL_SCANCODE_S]) p.stick_y = -127;
        if (k[SDL_SCANCODE_D]) p.stick_x = 127;
        if (k[SDL_SCANCODE_A]) p.stick_x = -127;

        if (!pad_) {
            int n = 0;
            if (SDL_JoystickID* ids = SDL_GetGamepads(&n)) {
                if (n > 0) pad_ = SDL_OpenGamepad(ids[0]);
                SDL_free(ids);
            }
        }
        if (!pad_ || !SDL_GamepadConnected(pad_)) { pad_ = nullptr; return; }
        auto btn = [&](SDL_GamepadButton b, uint16_t bit) { if (SDL_GetGamepadButton(pad_, b)) p.buttons |= bit; };
        btn(SDL_GAMEPAD_BUTTON_DPAD_LEFT, 0x0001);
        btn(SDL_GAMEPAD_BUTTON_DPAD_RIGHT, 0x0002);
        btn(SDL_GAMEPAD_BUTTON_DPAD_DOWN, 0x0004);
        btn(SDL_GAMEPAD_BUTTON_DPAD_UP, 0x0008);
        auto axis = [&](SDL_GamepadAxis a) { return (int)SDL_GetGamepadAxis(pad_, a); };
        auto stick = [&](int v, int8_t& out) { if (v > 4000 || v < -4000) out = (int8_t)(v / 258); };
        stick(axis(SDL_GAMEPAD_AXIS_LEFTX), p.stick_x);
        stick(-axis(SDL_GAMEPAD_AXIS_LEFTY), p.stick_y);
        stick(axis(SDL_GAMEPAD_AXIS_RIGHTX), p.substick_x);
        stick(-axis(SDL_GAMEPAD_AXIS_RIGHTY), p.substick_y);
        // A B X Y Z L R Start, as the port menu has them bound. L and R also
        // carry how far a trigger is pulled.
        static const uint16_t kBit[8] = {0x0100, 0x0200, 0x0400, 0x0800, 0x0010, 0x0040, 0x0020, 0x1000};
        auto pulled = [&](int bind) {
            if (bind >= 100) return axis(bind == 100 ? SDL_GAMEPAD_AXIS_LEFT_TRIGGER : SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) >> 7;
            return SDL_GetGamepadButton(pad_, (SDL_GamepadButton)por::pad::physical(bind)) ? 255 : 0;
        };
        for (int i = 0; i < 8; ++i) {
            const int v = pulled(por::menu::g_bind[i]);
            if (i == 5) p.trigger_l = (uint8_t)v;
            if (i == 6) p.trigger_r = (uint8_t)v;
            if (v > 200) p.buttons |= kBit[i];
        }
        if (pulled(por::menu::g_bind[8]) > 200) fast_ = true;
    }

private:
    SDL_Gamepad* pad_ = nullptr;
    bool block_ = false;
    bool fast_ = false;
};

}  // namespace por
