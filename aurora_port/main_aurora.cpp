namespace aurora::webgpu { extern float g_presentAspect; }
#include "log.h"
#include "menu.h"
#include "translator.h"
#include "input/input_manager.h"
#include "loader/loader.h"
#include "runtime/config.h"
#include "runtime/cpu_context.h"
#include "runtime/virtual_disc.h"
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <SDL3/SDL.h>
#include <aurora/aurora.h>
#include <aurora/event.h>
#include <dolphin/gx/GXAurora.h>
#include <aurora/gfx.h>
#include <aurora/texture.hpp>
#include "sdl3_input.h"
#include "por_pad.h"
#include "por_bind.h"
#include <thread>
#include <vector>

#include "runtime/gx_state.h"
#include "runtime/hw/hw.h"
#ifdef _WIN32
#include <windows.h>
#endif

namespace nwii::runtime {
    namespace hw { extern uint32_t g_vi_top_field_base; }
}

namespace nwii::runtime {
uint32_t g_debug_pc = 0;
MMU *g_mmu = nullptr;
CPUContext *g_ctx_ptr = nullptr;

bool init(const char *config_path = "config.toml") {
  Config::get().load(config_path);
  hw::register_all_hw(MMIODispatcher::get());
  return true;
}
void shutdown() {}
} 

extern "C" void run_game(nwii::runtime::CPUContext &ctx);

void cpu_thread_func(nwii::runtime::CPUContext *ctx) {
  nwii::runtime::g_ctx_ptr = ctx;
  std::cout << "[Thread] CPU Core started. pc=" << std::hex << ctx->pc << " is_running=" << ctx->is_running << std::endl;
  std::flush(std::cout);
  run_game(*ctx);

  
  
  if (!ctx->is_running) {
    std::cout << "[Thread] CPU Core exited: shutdown requested (window closed "
                 "or quit). NOT a crash." << std::endl;
  } else {
    std::cout << "[Thread] CPU Core CRASHED (jumped to 0). Final PC: 0x"
              << std::hex << ctx->pc << ", LR: 0x" << ctx->lr << std::dec
              << std::endl;
  }
}

static std::atomic<unsigned> g_audio_gaps{0};
extern std::atomic<int> g_por_speed;

// The device asks for sound when it needs it. Start (and restart after running
// out) with 50 ms in hand, so uneven production does not leave holes, and drop
// the backlog if it grows past 200 ms.
static void SDLCALL audio_feed(void *, SDL_AudioStream *stream, int bytes, int) {
  constexpr size_t cushion = 1600, limit = 6400;
  static int16_t buf[1024 * 2];
  static bool filling = true;
  size_t need = bytes > 0 ? (size_t)(bytes + 3) / 4 : 0;
  size_t have = nwii::runtime::hw::dsp_audio_queued();
  while (have > limit) {
    nwii::runtime::hw::dsp_audio_pull(buf, std::min<size_t>(have - cushion, 1024));
    have = nwii::runtime::hw::dsp_audio_queued();
  }
  if (filling && have >= cushion) filling = false;
  while (need) {
    const size_t want = std::min<size_t>(need, 1024);
    size_t got = 0;
    if (!filling) {
      got = nwii::runtime::hw::dsp_audio_pull(buf, want);
      if (got < want) { filling = true; ++g_audio_gaps; }
    }
    std::memset(buf + got * 2, 0, (want - got) * 4);
    const float volume = por::menu::g_volume;
    if (volume < 1.0f)
      for (size_t i = 0; i < want * 2; ++i) buf[i] = (int16_t)(buf[i] * volume);
    SDL_PutAudioStreamData(stream, buf, (int)(want * 4));
    need -= want;
  }
}

// This controller's buttons, over the pack's. The new set goes in before the old
// one comes out, so there is no moment without pictures.
static void showPadPictures() {
  static aurora::texture::ReplacementGroup shown;
  const std::filesystem::path dir = std::filesystem::path("pad") / por::pad::folder();
  if (!std::filesystem::is_directory(dir)) return;
  auto fresh = aurora::texture::load_replacement_directory(dir, {.priority = 1});
  por::log::line("[por] button pictures: %zu textures", fresh.registrations.size());
  aurora::texture::unregister_replacements(shown);
  shown = std::move(fresh);
}

// Called at the game's end of frame (tools/postgen.py adds the calls) with its
// retrace count: before it waits (done = 0) and after (done = 1). A count that
// moved in between frames means this frame ran over a retrace; waiting out the
// next one would halve the frame rate. POR_STEADY=1 turns this off.
static std::atomic<bool> g_frame_late{false};
extern "C" void por_frame_wait(uint32_t count, int done) {
  static const bool steady = std::getenv("POR_STEADY") != nullptr;
  static uint32_t last = 0;
  if (done) last = count;
  else if (!steady && count != last) g_frame_late = true;
}

int main(int argc, char **argv) {
  if (argc < 2) {
    std::cerr << "Usage: " << argv[0]
              << " <path_to_unpacked_game_dir> [config_path]\n";
    return 1;
  }

#ifdef _WIN32
  // Started by Restart: let the old copy finish first (its log, audio and saves).
  wchar_t waitFor[16];
  if (GetEnvironmentVariableW(L"POR_WAIT_PID", waitFor, 16)) {
    if (HANDLE old = OpenProcess(SYNCHRONIZE, FALSE, wcstoul(waitFor, nullptr, 10))) {
      WaitForSingleObject(old, 10000);
      CloseHandle(old);
    }
    SetEnvironmentVariableW(L"POR_WAIT_PID", nullptr);
  }
#endif
  por::log::init();

  const char *config_path = (argc >= 3) ? argv[2] : "config.toml";
  if (!nwii::runtime::init(config_path))
    return 1;
  nwii::runtime::Config::get().game_dir = argv[1];
  // The game's clock must follow real time (the runtime's default counts
  // executed instructions, which made waits and audio run far too slowly).
  SDL_setenv_unsafe("NWII_WALLTB", "1", 0);
#ifdef _WIN32
  if (!std::getenv("NWII_WALLTB")) _putenv_s("NWII_WALLTB", "1");  // the runtime reads it through the CRT
#endif

  nwii::runtime::input::InputManager::get().add_source(std::make_unique<por::Sdl3Source>());

  const char *headless_env = std::getenv("NWII_HEADLESS");
  bool headless = headless_env && headless_env[0] == '1';

  AuroraConfig acfg{};
  acfg.appName = "Radiant Dawn";
  acfg.windowWidth = 1280;
  acfg.windowHeight = 960;
  if (const char *size = std::getenv("POR_WINDOW")) {  // e.g. 1920x1440
    int w = 0, h = 0;
    if (std::sscanf(size, "%dx%d", &w, &h) == 2 && w > 0 && h > 0) {
      acfg.windowWidth = w;
      acfg.windowHeight = h;
    }
  }
  por::menu::load();
  acfg.vsync = por::menu::g_vsync;
  acfg.startFullscreen = por::menu::g_fullscreen;  // F11 switches
  acfg.emulateXfb = true;
  acfg.msaa = por::menu::g_msaa ? 4 : 1;  // smooth 3D edges
  acfg.maxTextureAnisotropy = 16;
  acfg.allowCpuAdapter = true;
  acfg.logLevel = LOG_INFO;
  acfg.logCallback = [](AuroraLogLevel level, const char* module, const char* msg, unsigned int) {
    static int lines = 0;
    if (level == LOG_FATAL || (level >= LOG_WARNING ? lines++ < 400 : level == LOG_INFO && lines < 100))
      std::fprintf(stderr, "[aurora %d %s] %s\n", (int)level, module, msg);
    if (level == LOG_FATAL) std::abort();
  };
  (void)headless;
  const AuroraInfo info = aurora_initialize(argc, argv, &acfg);
  por::menu::applyResolution();
  por::menu::init();
  por::pad::detect();
  por::log::line("[por] controller pictures: %s", por::pad::folder());
  if (por::menu::g_hdTextures && std::filesystem::is_directory("textures")) {  // Dolphin-format texture pack
    const auto pack = aurora::texture::load_replacement_directory("textures");
    por::log::line("[por] texture pack: %zu textures", pack.registrations.size());
    showPadPictures();
  }
  por::log::line("[por] graphics backend %d, window %dx%d, fullscreen=%d vsync=%d widescreen=%d", (int)info.backend,
                 acfg.windowWidth, acfg.windowHeight, (int)acfg.startFullscreen, (int)acfg.vsync, (int)por::g_wide);
  if (acfg.startFullscreen) SDL_HideCursor();

  SDL_InitSubSystem(SDL_INIT_AUDIO | SDL_INIT_GAMEPAD);
  const SDL_AudioSpec spec{SDL_AUDIO_S16, 2, 32000};
  SDL_AudioStream* audio = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, audio_feed, nullptr);
  if (audio) SDL_ResumeAudioStreamDevice(audio);

  auto ctx = std::make_unique<nwii::runtime::CPUContext>();
  nwii::runtime::g_mmu = &ctx->mmu;
  extern nwii::runtime::CPUContext* g_hud_ctx;
  g_hud_ctx = ctx.get();

  nwii::loader::Executable exe;
  if (!exe.load_unpacked_game(argv[1]))
    return 1;

  uint32_t arena_lo = 0x80000000;
  
  for (const auto &sec : exe.sections) {
    uint32_t end_addr = sec.address + sec.size;
    if (end_addr > arena_lo)
      arena_lo = end_addr;

    if (sec.is_bss) {
      for (size_t i = 0; i < sec.size; ++i)
        ctx->mmu.write8(sec.address + i, 0);
    }
  }

  for (const auto &sec : exe.sections) {
    if (!sec.is_bss) {
      std::cout << "[Loader] Loading section at 0x" << std::hex << sec.address << " size 0x" << sec.size << std::dec << std::endl;
      for (size_t i = 0; i < sec.size; ++i) {
        if ((sec.address + i) == 0x80003448) {
            std::cout << "[Loader] Found 0x80003448 inside section! val=" << std::hex << (uint32_t)sec.data[i] << std::dec << std::endl;
        }
        ctx->mmu.write8(sec.address + i, sec.data[i]);
      }
    }

    

    
    
    if (sec.is_text) {
      uint32_t start = sec.address;
      if (std::getenv("NWII_INTERP_LOW"))
        start = std::max<uint32_t>(sec.address, 0x80004000);
      uint32_t end = sec.address + sec.size;
      if (end > start)
        nwii::runtime::add_recompiled_range(start, end);
    }
  }

  arena_lo = (arena_lo + 31) & ~31;

  

  {
    uint32_t stack_top = 0;
    uint32_t hi = 0;
    bool have_hi = false;
    for (uint32_t off = 0; off < 0x200; off += 4) {
      uint32_t insn = ctx->mmu.read32(exe.entry_point + off);
      if ((insn & 0xFFFF0000) == 0x3C200000) { 
        hi = (insn & 0xFFFF) << 16;
        have_hi = true;
      } else if (have_hi && (insn & 0xFFFF0000) == 0x60210000) { 
        stack_top = hi | (insn & 0xFFFF);
        break;
      } else if (have_hi && (insn & 0xFFFF0000) == 0x38210000) { 
        stack_top = hi + (int16_t)(insn & 0xFFFF);
        break;
      }
    }
    if (stack_top >= arena_lo && stack_top < 0x81800000) {
      std::cout << "[Loader] crt stack top 0x" << std::hex << stack_top
                << " above section end 0x" << arena_lo
                << ", raising ArenaLo" << std::dec << std::endl;

      arena_lo = (stack_top + 0x100 + 31) & ~31u;
    }
  }

  bool is_gc = nwii::runtime::Config::get().platform ==
               nwii::runtime::Platform::GameCube;

  
  uint32_t arena_hi = 0x81700000;
  auto &vdisc = nwii::runtime::VirtualDisc::get();
  if (vdisc.init(argv[1])) {
    const auto &boot = vdisc.boot_data();
    
    for (size_t i = 0; i < 0x20 && i < boot.size(); ++i)
      ctx->mmu.write8(0x80000000 + (uint32_t)i, boot[i]);

    const auto &fst = vdisc.fst_data();
    uint32_t fst_size = (uint32_t)fst.size();
    uint32_t fst_addr = (0x81800000 - fst_size) & ~63u;
    for (uint32_t i = 0; i < fst_size; ++i)
      ctx->mmu.write8(fst_addr + i, fst[i]);

    ctx->mmu.write32(0x80000038, fst_addr); 
    ctx->mmu.write32(0x8000003C, fst_size); 
    if (fst_addr < 0x81700000)
      arena_hi = fst_addr & ~31u;
    std::cout << "[Loader] FST loaded at 0x" << std::hex << fst_addr
              << " size 0x" << fst_size << std::dec << std::endl;
  }

  // Console type (Dolphin BootManager): Wii retail Hollywood = 0x10000006,
  
  uint32_t console_type = is_gc ? 0x00000003 : 0x10000006;
  uint32_t mem1_size = 24 * 1024 * 1024; 
  uint32_t mem2_size = 64 * 1024 * 1024; 

  ctx->mmu.write32(0x80000020, is_gc ? 0x0D15EA5E : console_type); 
  
  ctx->mmu.write32(0x80000024, mem1_size);
  
  ctx->mmu.write32(0x80000028, mem1_size);
  ctx->mmu.write32(0x8000002C, console_type);
  // Arena bounds, apploader-style (matches Dolphin BS2 emulation):

  

  if (!is_gc) {
    ctx->mmu.write32(0x80000030, arena_lo);
    ctx->mmu.write32(0x80000034, arena_hi);
  }
  if (!vdisc.valid()) {
    
    ctx->mmu.write32(0x80000038, arena_hi);
  }
  if (is_gc) {

    

    uint32_t gc_arena_hi = arena_hi;
    uint32_t fst_base = ctx->mmu.read32(0x80000038);
    if (fst_base >= 0x80000000 && fst_base < 0x81800000)
      gc_arena_hi = fst_base & ~31u;
    std::filesystem::path bi2_path =
        std::filesystem::path(argv[1]) / "sys" / "bi2.bin";
    if (std::filesystem::exists(bi2_path)) {
      std::ifstream bi2(bi2_path, std::ios::binary);
      std::vector<char> bi2_data((std::istreambuf_iterator<char>(bi2)),
                                 std::istreambuf_iterator<char>());
      uint32_t bi2_addr = 0x81200000; 
      for (size_t i = 0; i < bi2_data.size(); ++i)
        ctx->mmu.write8(bi2_addr + (uint32_t)i, (uint8_t)bi2_data[i]);
      ctx->mmu.write32(0x800000F4, bi2_addr);
      std::cout << "[Loader] BI2 loaded at 0x" << std::hex << bi2_addr
                << std::dec << std::endl;
    }

    
    
    ctx->mmu.write32(0x80000030, arena_lo);
    ctx->mmu.write32(0x80000034, gc_arena_hi);
    std::cout << "[Loader] GC Arena = 0x" << std::hex << arena_lo << " - 0x"
              << gc_arena_hi << " (" << std::dec
              << (gc_arena_hi - arena_lo) / 1024 << " KiB)" << std::endl;
  }
  
  ctx->mmu.write32(0x800000F0, mem1_size);

  

  
  
  auto poke_global = [&](uint32_t addr, uint32_t val) {
    for (const auto &sec : exe.sections)
      if (!sec.is_bss && addr >= sec.address && addr < sec.address + sec.size)
        return; 
    ctx->mmu.write32(addr, val);
  };

  if (!is_gc) {

    poke_global(0x80003118, mem2_size);
    poke_global(0x8000311C, mem2_size);
    
    poke_global(0x80003124, 0x90000800);
    poke_global(0x80003128, 0x93e00000);
    poke_global(0x80003130, 0x93e00000);
    poke_global(0x80003134, 0x94000000);
    
    poke_global(0x80003158, 0x00000023);
  }

  

  

  {
    const std::string &gid = nwii::runtime::Config::get().game_id;
    char region = gid.size() >= 4 ? gid[3] : 'E';
    
    bool pal = (region == 'P' || region == 'D' || region == 'F' ||
                region == 'I' || region == 'S' || region == 'H' ||
                region == 'U' || region == 'X' || region == 'Y' ||
                region == 'Z');
    poke_global(0x800000CC, pal ? 1u : 0u);
  }

  ctx->gpr[1] = 0x816FFFF0;

  // Low memory 0xF8/0xFC hold the BUS and CPU clocks (Dolphin writes

  
  
  if (is_gc) {
    ctx->mmu.write32(0x800000F8, 162000000); 
    ctx->mmu.write32(0x800000FC, 486000000); 
    ctx->tb_freq = 40500000;                 
  } else {
    ctx->mmu.write32(0x800000F8, 243000000); 
    ctx->mmu.write32(0x800000FC, 729000000); 
    ctx->tb_freq = 60750000;                 
  }

  ctx->tb_start = std::chrono::steady_clock::now();

  nwii::runtime::init_ipc_client(*ctx);
  extern uint64_t g_stat_frames;
  por::log::watch(ctx.get(), &g_stat_frames);

  // Skip the three Wii Remote warning screens. The game's opening script
  // (E_OpeningLogo) loads their pictures, shows them, then cleans up; go from the
  // loading straight to its clean-up. The check leaves other versions alone.
  // POR_WARNINGS=1 keeps them.
  if (!std::getenv("POR_WARNINGS")) {
    if (ctx->mmu.read32(0x80387950) == 0x2005 && ctx->mmu.read32(0x80387954) == 0x80175444 &&
        ctx->mmu.read32(0x803879C0) == 0x200F && ctx->mmu.read32(0x803879C4) == 0x80175414) {
      static const uint32_t tail[] = {0x200F, 0x80175414, 0x22102, 0xC8, 0};
      for (int i = 0; i < 5; ++i) ctx->mmu.write32(0x80387950 + 4 * i, tail[i]);
    } else {
      por::log::line("[por] opening script not found; warning screens left in");
    }
  }
  std::thread cpu_thread(cpu_thread_func, ctx.get());

  bool quit = false;
  auto next = std::chrono::steady_clock::now();
  while (!quit && ctx->is_running) {
    for (const AuroraEvent* e = aurora_update(); e != nullptr && e->type != AURORA_NONE; ++e) {
      if (e->type == AURORA_EXIT) quit = true;
      // Keyboard or controller, whichever was touched last, picks the button pictures.
      if (e->type == AURORA_SDL_EVENT) {
        const auto& ev = e->sdl;
        if (ev.type == SDL_EVENT_KEY_DOWN && !ev.key.repeat && ev.key.scancode != SDL_SCANCODE_F1 &&
            ev.key.scancode != SDL_SCANCODE_F9 && ev.key.scancode != SDL_SCANCODE_F11)
          por::pad::g_keys = true;
        if (ev.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN ||
            (ev.type == SDL_EVENT_GAMEPAD_AXIS_MOTION && (ev.gaxis.value > 16000 || ev.gaxis.value < -16000)))
          por::pad::g_keys = false;
      }
      // F9, or Select + right bumper: save a picture and who drew it.
      SDL_Gamepad* snapPad = e->type == AURORA_SDL_EVENT && e->sdl.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN &&
                                     e->sdl.gbutton.button == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER
                                 ? SDL_GetGamepadFromID(e->sdl.gbutton.which)
                                 : nullptr;
      const bool snapCombo = snapPad && SDL_GetGamepadButton(snapPad, SDL_GAMEPAD_BUTTON_BACK);
      if ((snapCombo || (e->type == AURORA_SDL_EVENT && e->sdl.type == SDL_EVENT_KEY_DOWN && !e->sdl.key.repeat &&
                         e->sdl.key.scancode == SDL_SCANCODE_F9))) {
        static int n = 0;
        char path[64];
        std::snprintf(path, sizeof path, "logs/snap-%lld-%d.bmp", (long long)std::time(nullptr), ++n);
        por::log::screenshot(path);
      }
      if (e->type == AURORA_SDL_EVENT && e->sdl.type == SDL_EVENT_KEY_DOWN && !e->sdl.key.repeat &&
          e->sdl.key.scancode == SDL_SCANCODE_F11) {
        SDL_Window* window = SDL_GetWindowFromID(e->sdl.key.windowID);
        if (window) por::menu::setFullscreen(window, !(SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN));
      }
      if (e->type == AURORA_SDL_EVENT && e->sdl.type == SDL_EVENT_KEY_DOWN && !e->sdl.key.repeat &&
          (e->sdl.key.scancode == SDL_SCANCODE_F1 ||
           (por::menu::g_open && e->sdl.key.scancode == SDL_SCANCODE_ESCAPE)))
        por::menu::toggle(SDL_GetWindowFromID(e->sdl.key.windowID));
      // Controller: Start + Select (Menu + View, Options + Create) opens and closes it.
      if (e->type == AURORA_SDL_EVENT && e->sdl.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN &&
          (e->sdl.gbutton.button == SDL_GAMEPAD_BUTTON_START || e->sdl.gbutton.button == SDL_GAMEPAD_BUTTON_BACK)) {
        SDL_Gamepad* pad = SDL_GetGamepadFromID(e->sdl.gbutton.which);
        if (pad && SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_START) &&
            SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_BACK))
          por::menu::toggle(SDL_GetKeyboardFocus());
      }
    }
    if (por::menu::g_quit) quit = true;
#ifdef _WIN32
    // A copy started by the menu's Restart has to take the focus itself, or the
    // controller and keyboard go nowhere. Windows may refuse the first request;
    // minimizing and restoring the window gets it through.
    {
      static int tries = std::getenv("POR_WAIT_PID") ? 12 : 0, wait = 0;
      if (tries > 0 && ++wait >= 20) {
        wait = 0;
        int count = 0;
        SDL_Window** windows = SDL_GetWindows(&count);
        const HWND own = windows && count ? (HWND)SDL_GetPointerProperty(SDL_GetWindowProperties(windows[0]),
                                                                        SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr)
                                          : nullptr;
        if (own) {
          if (GetForegroundWindow() == own) {
            tries = 0;
          } else {
            if (--tries < 10) {
              ShowWindow(own, SW_MINIMIZE);
              ShowWindow(own, SW_RESTORE);
            }
            SetForegroundWindow(own);
            SDL_RaiseWindow(windows[0]);
            por::log::line("[por] asking for focus after restart, %d tries left", tries);
          }
        }
        SDL_free(windows);
      }
    }
#endif
    {
      // Widescreen follows the window. Narrower than 4:3, or switched off, keeps
      // the original picture with black bars.
      int count = 0, w = 0, h = 0;
      SDL_Window** windows = SDL_GetWindows(&count);
      if (windows && count && SDL_GetWindowSizeInPixels(windows[0], &w, &h) && h > 0) {
        const float stretch = 1.0f;  // the Wii game has its own widescreen
        static float applied = 0;
        if (stretch != applied) {
          applied = por::g_stretch = stretch;
          // The game draws 16:9 squeezed into its 608-wide frame: render at window
          // size and show it in a 16:9 box.
          AuroraSetViewportPolicy(AURORA_VIEWPORT_STRETCH);
          aurora::webgpu::g_presentAspect = 16.0f / 9.0f;
        }
      }
      SDL_free(windows);
    }
    {
      // A rebound button, or another controller: rebuild the pictures that differ.
      static std::array<int, 9> applied{-1};
      std::array<int, 9> now{(int)por::pad::g_style.load()};
      for (int i = 0; i < 8; ++i) now[i + 1] = por::menu::g_bind[i];
      if (por::menu::g_hdTextures && now != applied) {
        applied = now;
        por::bind::apply(por::menu::g_bind);
      }
    }
    {
      // Another controller, or pad.txt edited: change the buttons while running.
      static auto checked = std::chrono::steady_clock::now();
      static bool keys = false;
      if (keys != por::pad::g_keys || std::chrono::steady_clock::now() - checked > std::chrono::milliseconds(500)) {
        keys = por::pad::g_keys;
        checked = std::chrono::steady_clock::now();
        const auto before = por::pad::g_style.load();
        por::pad::detect();
        if (por::pad::g_style != before) {
          por::log::line("[por] controller pictures: %s", por::pad::folder());
          if (por::menu::g_hdTextures) showPadPictures();
        }
      }
    }
    // Sdl3Source hands the game an idle pad while the menu is open.
    nwii::runtime::input::InputManager::get().update();
    extern void ProcessGXFifo();
    ProcessGXFifo();
    {
      static auto report = std::chrono::steady_clock::now();
      if (std::chrono::steady_clock::now() - report > std::chrono::seconds(5)) {
        report = std::chrono::steady_clock::now();
        const unsigned gaps = g_audio_gaps.exchange(0);
        if (gaps)
          std::fprintf(stderr, "[AUDIO] %u gaps in 5 s, %zu frames waiting\n", gaps,
                       nwii::runtime::hw::dsp_audio_queued());
      }
    }
    // Biggest per-frame graphics buffer use, to see how close the limits are.
    {
      static uint32_t peakStorage = 0, peakVert = 0, shownStorage = 0, shownVert = 0;
      const AuroraStats* st = aurora_get_stats();
      peakStorage = std::max(peakStorage, st->lastStorageSize);
      peakVert = std::max(peakVert, st->lastVertSize);
      if (peakStorage > shownStorage + (1u << 20) || peakVert > shownVert + (1u << 19)) {
        shownStorage = peakStorage;
        shownVert = peakVert;
        std::fprintf(stderr, "[BUF] peak storage %u KiB, vertex %u KiB\n", peakStorage >> 10, peakVert >> 10);
      }
    }
    // 60 Hz retrace; more often while fast forward is held, without waiting for
    // the screen. Sound then skips ahead at its normal pitch.
    {
      const int speed = por::menu::g_fast && !por::menu::g_open ? por::menu::g_fastSpeed : 1;
      if (speed != g_por_speed.load()) {
        g_por_speed = speed;
        aurora_enable_vsync(speed == 1 && por::menu::g_vsync);
      }
    }
    next += std::chrono::microseconds(16667 / g_por_speed.load());
    const auto now = std::chrono::steady_clock::now();
    if (next < now) next = now;
    // Keep answering the game's GPU sync points while waiting for the retrace.
    while (std::chrono::steady_clock::now() < next) {
      // A late frame gets its retrace now; the 60 Hz count restarts from here.
      if (g_frame_late.exchange(false)) {
        next = std::chrono::steady_clock::now();
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
      ProcessGXFifo();
    }
    ctx->vblank_pending = true;
    g_frame_late = false;
  }

  por::log::line("[por] quit");
  // The game thread has no clean stop point; saves are already on disk.
#ifdef _WIN32
  // No shutdown of the renderer: tearing it down with the game thread still
  // running crashed (ucrtbase) on the way out, which also lost the Restart.
  if (por::menu::g_restart) {  // the port menu's Restart: start a fresh copy of ourselves
    wchar_t exe[MAX_PATH], pid[16];
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    swprintf(pid, 16, L"%lu", GetCurrentProcessId());
    SetEnvironmentVariableW(L"POR_WAIT_PID", pid);  // it waits for us to be gone
    if (GetModuleFileNameW(nullptr, exe, MAX_PATH) &&
        CreateProcessW(exe, GetCommandLineW(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi))
      AllowSetForegroundWindow(pi.dwProcessId);
  }
  std::fflush(nullptr);
  TerminateProcess(GetCurrentProcess(), 0);
#endif
  std::fflush(nullptr);
  std::_Exit(0);

  nwii::runtime::shutdown();
  return 0;
}