// por: the PC port menu (F1) and its saved settings.
#pragma once
#include <atomic>

struct SDL_Window;

namespace por::menu {

extern std::atomic<float> g_volume;  // 0..1, read by the audio callback
// What each game button is bound to on the controller: an SDL button, or 100 / 101
// for the left / right trigger. Order: A B X Y Z L R Start, fast forward.
extern int g_bind[9];
extern std::atomic<bool> g_fast;  // fast forward held
extern int g_fastSpeed;
extern bool g_open, g_quit, g_restart, g_fullscreen, g_vsync, g_showFps, g_hdTextures, g_msaa;

void load();                        // por-settings.ini, then the POR_* overrides
void save();
void applyResolution();            // once graphics are up, and when changed
void toggle(SDL_Window* window);
void setFullscreen(SDL_Window* window, bool on);
void init();                        // once, before the first frame
void draw();                        // between aurora_begin_frame and aurora_end_frame

}  // namespace por::menu
