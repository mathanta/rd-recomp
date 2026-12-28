// por: the port's log (run.log + logs/), crash and freeze reports, F9 screenshots.
#pragma once
#include <atomic>
#include <cstdint>

namespace nwii::runtime { struct CPUContext; }

namespace por::log {

void init();                        // call first: rotates logs, installs crash handlers
void line(const char* fmt, ...);    // one time-stamped line
void watch(nwii::runtime::CPUContext* ctx, const uint64_t* frames);
void guest_state(const char* tag);  // game pc/lr and its call stack
void screenshot(const char* path);  // the game window, as BMP

}  // namespace por::log
