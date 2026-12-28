#include "log.h"
#include "runtime/cpu_context.h"
#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <exception>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#include <dbghelp.h>
#include <io.h>
#pragma comment(lib, "dbghelp.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#endif

namespace fs = std::filesystem;

namespace por::log {

static nwii::runtime::CPUContext* g_ctx;

static std::string stamp(const char* format) {
    const std::time_t t = std::time(nullptr);
    char buf[32];
    std::strftime(buf, sizeof buf, format, std::localtime(&t));
    return buf;
}

void line(const char* fmt, ...) {
    char text[1024];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(text, sizeof text, fmt, args);
    va_end(args);
    std::fprintf(stderr, "%s %s\n", stamp("%H:%M:%S").c_str(), text);
}

void guest_state(const char* tag) {
    if (!g_ctx) return;
    auto& c = *g_ctx;
    line("%s game pc=%08X lr=%08X sp=%08X", tag, c.pc, (unsigned)c.lr, c.gpr[1]);
    uint32_t sp = c.gpr[1];
    for (int i = 0; i < 16; ++i) {
        if (sp < 0x80000000u || sp >= 0x81800000u) break;
        sp = c.mmu.read32(sp);
        if (sp < 0x80000000u || sp >= 0x81800000u) break;
        line("%s   from %08X", tag, c.mmu.read32(sp + 4));
    }
}

#ifdef _WIN32
static void host_stack(const char* tag) {
    void* frames[48];
    const USHORT n = CaptureStackBackTrace(0, 48, frames, nullptr);
    const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    for (USHORT i = 0; i < n; ++i)  // offsets resolve against RadiantDawn.map
        line("%s   +%llx", tag, (unsigned long long)(reinterpret_cast<uintptr_t>(frames[i]) - base));
}

static void report(const char* what, EXCEPTION_POINTERS* info) {
    static std::atomic<bool> once{false};
    if (once.exchange(true)) return;
    std::fflush(stdout);
    line("[CRASH] %s on thread %lu", what, GetCurrentThreadId());
    if (info)
        line("[CRASH] code %08lX at +%llx", info->ExceptionRecord->ExceptionCode,
             (unsigned long long)((uintptr_t)info->ExceptionRecord->ExceptionAddress - (uintptr_t)GetModuleHandleW(nullptr)));
    host_stack("[CRASH]");
    guest_state("[CRASH]");
    const std::string path = "logs/crash-" + stamp("%m%d-%H%M%S") + ".dmp";
    HANDLE f = CreateFileA(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
        MINIDUMP_EXCEPTION_INFORMATION ex{GetCurrentThreadId(), info, FALSE};
        MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), f, MiniDumpNormal, info ? &ex : nullptr, nullptr, nullptr);
        CloseHandle(f);
        line("[CRASH] dump written: %s", path.c_str());
    }
}

static LONG WINAPI on_exception(EXCEPTION_POINTERS* info) {
    report("unhandled exception", info);
    return EXCEPTION_CONTINUE_SEARCH;
}

void screenshot(const char* path) {
    HWND wnd = nullptr;
    EnumWindows([](HWND h, LPARAM out) -> BOOL {
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        if (pid != GetCurrentProcessId() || !IsWindowVisible(h)) return TRUE;
        *reinterpret_cast<HWND*>(out) = h;
        return FALSE;
    }, reinterpret_cast<LPARAM>(&wnd));
    RECT r{};
    if (!wnd || !GetClientRect(wnd, &r) || r.right <= 0 || r.bottom <= 0) return;
    HDC screen = GetDC(wnd), mem = CreateCompatibleDC(screen);
    BITMAPINFO bi{};
    bi.bmiHeader = {sizeof(BITMAPINFOHEADER), r.right, r.bottom, 1, 32, BI_RGB};
    void* pixels = nullptr;
    HBITMAP bmp = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &pixels, nullptr, 0);
    HGDIOBJ old = SelectObject(mem, bmp);
    if (PrintWindow(wnd, mem, PW_CLIENTONLY | 2 /* PW_RENDERFULLCONTENT */)) {
        const DWORD size = r.right * r.bottom * 4;
        BITMAPFILEHEADER head{0x4D42, 54 + size, 0, 0, 54};
        if (std::FILE* f = std::fopen(path, "wb")) {
            std::fwrite(&head, sizeof head, 1, f);
            std::fwrite(&bi.bmiHeader, sizeof bi.bmiHeader, 1, f);
            std::fwrite(pixels, 1, size, f);
            std::fclose(f);
        }
    }
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
    ReleaseDC(wnd, screen);
}
#else
void screenshot(const char*) {}
#endif

// Keeps the newest `keep` files whose name starts with `prefix`.
static void prune(const char* prefix, size_t keep) {
    std::error_code ec;
    std::vector<fs::path> found;
    for (const auto& e : fs::directory_iterator("logs", ec))
        if (e.path().filename().string().rfind(prefix, 0) == 0) found.push_back(e.path());
    std::sort(found.begin(), found.end(), [](const fs::path& a, const fs::path& b) {
        std::error_code e;
        return fs::last_write_time(a, e) > fs::last_write_time(b, e);
    });
    for (size_t i = keep; i < found.size(); ++i) fs::remove(found[i], ec);
}

void init() {
    std::error_code ec;
    fs::create_directories("logs", ec);
    if (fs::exists("run.log", ec))
        fs::rename("run.log", "logs/run-" + stamp("%m%d-%H%M%S") + ".log", ec);
    prune("run-", 10);
    prune("crash-", 5);
    prune("snap-", 40);
    if (std::freopen("run.log", "w", stderr)) {
#ifdef _WIN32
        std::freopen("NUL", "w", stdout);
        _dup2(_fileno(stderr), _fileno(stdout));
#endif
    }
    std::setvbuf(stderr, nullptr, _IONBF, 0);
    // The runtime narrates every disc and system request on std::cout, hundreds of
    // lines a second. NWII_VERBOSE=1 brings it back.
    if (!std::getenv("NWII_VERBOSE")) std::cout.setstate(std::ios::badbit);
    line("[por] started %s, built " __DATE__ " " __TIME__, stamp("%Y-%m-%d").c_str());
#ifdef _WIN32
    SetUnhandledExceptionFilter(on_exception);
    std::signal(SIGABRT, [](int) { report("abort", nullptr); });
    std::set_terminate([] { report("unhandled C++ exception", nullptr); std::abort(); });
#endif
}

// Where every guest thread is waiting (walks the OS active-thread list).
static void threads() {
    auto& m = g_ctx->mmu;
    uint32_t t = m.read32(0x800000DC);
                for (int n = 0; n < 32 && t >= 0x80000000; ++n, t = m.read32(t + 0x2FC)) {
                    line("[THREAD] %08X state=%u prio=%u queue=%08X srr0=%08X lr=%08X", t, m.read16(t + 0x2C8),
                         m.read32(t + 0x2D0), m.read32(t + 0x2DC), m.read32(t + 0x198), m.read32(t + 0x84));
                    uint32_t sp = m.read32(t + 4);
                    for (int i = 0; i < 16 && sp >= 0x80000000 && sp < 0x94000000; ++i, sp = m.read32(sp))
                        line("[THREAD]     from %08X", m.read32(sp + 4));
                }
}

void watch(nwii::runtime::CPUContext* ctx, const uint64_t* frames) {
    g_ctx = ctx;
    std::thread([frames] {
        uint64_t last = 0;
        int still = 0;
        for (;;) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            std::fflush(stdout);
            const uint64_t now = *frames;
            if (now != last) {
                if (still >= 10) line("[FREEZE] over after %d s", still);
                still = 0;
                last = now;
            } else if (now && ++still == 10) {
                line("[FREEZE] no new frame for 10 s (frame %llu)", (unsigned long long)now);
                guest_state("[FREEZE]");
                threads();
            }
        }
    }).detach();
}

}  // namespace por::log
