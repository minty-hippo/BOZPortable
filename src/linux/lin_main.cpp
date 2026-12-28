extern "C" {
#include <sys/resource.h>
#ifdef BO1Z_METAL
#include "../metal/mtl_d3d9.h"
#endif
#include <libavutil/log.h>
}
#include "lin_local.h"
#include "lin_lobby.h"
#ifdef __ANDROID__
#include <SDL3/SDL_main.h> // the game's main() is SDL_main, called by SDL3's Java activity (android/)
std::string BO1And_GameDir();
bool BO1And_HasGameFiles(const std::string &dir);
#endif
#include <universal/dvar.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <strings.h>
#include <string>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>

extern void Com_Init(char* commandLine);
#if defined(BO1Z_HAS_OPENXR)
#include "vr/bo1_xr.h"
#include "vr/bo1_xr_vk.h"
#endif
extern void Com_Frame();
extern void Com_Quit_f();
extern void __cdecl Cbuf_AddText(int localClientNum, const char *text);

// testing from outside: a "cmd.txt" in the game folder (BO1_GAME_DIR) is run as console commands and removed (looked
// for twice a second), so a session reached over ssh can drive the game (screenshots, dvars, gestures)
static void Lin_CommandFile()
{
    static unsigned s_frames;
    static std::string s_path;
    if (++s_frames % 30)
        return;
    if (s_path.empty())
    {
        const char *gd = getenv("BO1_GAME_DIR");
        if (!gd || !*gd)
            return;
        s_path = std::string(gd) + "/cmd.txt";
    }
    FILE *f = fopen(s_path.c_str(), "rb");
    if (!f)
        return;
    char buf[2048];
    const size_t n = fread(buf, 1, sizeof(buf) - 2, f);
    fclose(f);
    remove(s_path.c_str());
    buf[n] = '\n';
    buf[n + 1] = 0;
    Cbuf_AddText(0, buf);
}

SDL_Window* g_sdlWindow     = nullptr;

// the launcher child closing after its match: no frames of the front end in between
#ifdef __APPLE__
extern "C" void BO1Mac_YieldActivationToParent();
#endif
// a launcher child leaving its match (BO1_LauncherChildHideNow): the window goes and, on macOS, activation is
// handed to the launcher (macOS 14+ lets only the active app pass it on), so its window comes back in front
void BO1_HideGameWindow()
{
#ifdef __ANDROID__
    return; // the activity would go to the background, and Android lets a background app start nothing (the restart)
#endif
    if (!g_sdlWindow)
        return;
    // on the main thread; the caller ends the process soon after, so wait (briefly: never block on a busy main thread)
    static SDL_AtomicInt s_done;
    SDL_SetAtomicInt(&s_done, 0);
    SDL_RunOnMainThread([](void *) {
        if (g_sdlWindow)
            SDL_HideWindow(g_sdlWindow);
#ifdef __APPLE__
        BO1Mac_YieldActivationToParent();
#endif
        SDL_SetAtomicInt(&s_done, 1);
    }, nullptr, SDL_IsMainThread()); // on the main thread already: runs now
    for (int i = 0; i < 60 && !SDL_GetAtomicInt(&s_done); ++i)
        SDL_Delay(5);
}
bool        g_windowFocused = true;
bool        g_quitRequested = false;

static uint64_t g_startTicks = 0;

static void Lin_SignalHandler(int sig) {
    fprintf(stderr, "\n[BO1Zombies] Caught signal %d, requesting clean shutdown...\n", sig);
    g_quitRequested = true;
}

// milliseconds since the first call. ARM64 reads the CPU's virtual counter: the system clock (SDL_GetTicks ->
// clock_gettime) is called often enough by the render thread that it was ~10% of it on the Android handheld
static uint64_t Lin_NowMs() {
#if defined(__aarch64__)
    static const uint64_t ticksPerMs = [] {
        uint64_t f;
        __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(f));
        return f >= 1000 ? f / 1000 : 1;
    }();
    uint64_t t;
    __asm__ volatile("mrs %0, cntvct_el0" : "=r"(t));
    return t / ticksPerMs; // a plain 64-bit divide (one instruction)
#else
    return SDL_GetTicks();
#endif
}

int Sys_Milliseconds() {
    if (g_startTicks == 0) {
        g_startTicks = Lin_NowMs();
    }
    return static_cast<int>(Lin_NowMs() - g_startTicks);
}

static bool Lin_CreateWindowMain(const char* title, int width, int height, bool fullscreen);
bool Lin_CreateWindow(const char* title, int width, int height, bool fullscreen) {
    if (SDL_IsMainThread())
        return Lin_CreateWindowMain(title, width, height, fullscreen);
    // the renderer starts on the render thread; windows must be made on the main thread (required on macOS)
    struct Args { const char *title; int w, h; bool fs, ok; } a{ title, width, height, fullscreen, false };
    if (!SDL_RunOnMainThread([](void *p) { auto *x = (Args *)p; x->ok = Lin_CreateWindowMain(x->title, x->w, x->h, x->fs); },
                             &a, true))
        fprintf(stderr, "[SDL3] SDL_RunOnMainThread failed: %s\n", SDL_GetError());
    return a.ok;
}

static bool Lin_CreateWindowMain(const char* title, int width, int height, bool fullscreen) {
    if (g_sdlWindow) {
        Lin_DestroyWindow();
    }

    SDL_WindowFlags flags = SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
#ifdef BO1Z_METAL
    if (BO1Metal_Wanted())
        flags = (flags & ~SDL_WINDOW_VULKAN) | SDL_WINDOW_METAL; // the Metal renderer attaches its own layer
#endif
    if (fullscreen) {
        flags |= SDL_WINDOW_FULLSCREEN;
    }
#ifdef __ANDROID__
    flags |= SDL_WINDOW_FULLSCREEN; // Android: always the whole screen (immersive: no status or navigation bar)
#endif

    if (width <= 0) width = 1280;
    if (height <= 0) height = 720;
#ifdef __APPLE__
    // Retina: the game's resolution is in pixels; the window is sized in points, so the drawable is exactly that size
    {
        const float scale = SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay());
        if (scale > 1.0f && !fullscreen) {
            width = (int)(width / scale + 0.5f);
            height = (int)(height / scale + 0.5f);
        }
    }
#endif
    g_sdlWindow = SDL_CreateWindow(title ? title : "Call of Duty: Black Ops Zombies", width, height, flags);
    if (g_sdlWindow) {
        extern void BO1_SetBozWindowIcon(SDL_Window* window);
        BO1_SetBozWindowIcon(g_sdlWindow); // BOZportable's icon (title bar, Dock)
    }
    if (!g_sdlWindow) {
        fprintf(stderr, "[SDL3] SDL_CreateWindow failed: %s\n", SDL_GetError());
        return false;
    }

#ifdef __ANDROID__
    // text input stays on for a physical keyboard (console, chat), without Android's on-screen keyboard covering the game
    SDL_SetHint(SDL_HINT_ENABLE_SCREEN_KEYBOARD, "0");
#endif
    SDL_StartTextInput(g_sdlWindow);
    return true;
}

static void Lin_DestroyWindowMain();
void Lin_DestroyWindow() {
    if (SDL_IsMainThread() || !g_sdlWindow)
        return Lin_DestroyWindowMain();
    SDL_RunOnMainThread([](void *) { Lin_DestroyWindowMain(); }, nullptr, true);
}

static void Lin_DestroyWindowMain() {
    if (g_sdlWindow) {
        SDL_StopTextInput(g_sdlWindow);
        SDL_DestroyWindow(g_sdlWindow);
        g_sdlWindow = nullptr;
    }
}

void* Lin_GetDXVKWindowHandle() {
    return reinterpret_cast<void*>(g_sdlWindow);
}

void Lin_GetDrawableSize(int* outWidth, int* outHeight) {
    int w = 1280, h = 720;
    if (g_sdlWindow) {
        SDL_GetWindowSizeInPixels(g_sdlWindow, &w, &h);
    }
    if (outWidth)  *outWidth  = w;
    if (outHeight) *outHeight = h;
}

void Lin_GetDesktopResolution(int* outWidth, int* outHeight, float* outRefreshHz) {
    int   w  = 1920;
    int   h  = 1080;
    float hz = 60.0f;

    SDL_DisplayID display = g_sdlWindow
        ? SDL_GetDisplayForWindow(g_sdlWindow)
        : SDL_GetPrimaryDisplay();

    if (display != 0) {
        const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(display);
        if (mode) {
            w  = mode->w;
            h  = mode->h;
            hz = mode->refresh_rate;
        }
    }

    if (outWidth)     *outWidth     = w;
    if (outHeight)    *outHeight    = h;
    if (outRefreshHz) *outRefreshHz = hz;
}

extern "C" void Lin_GetDesktopSize(int* outW, int* outH) {
    int w = 1920, h = 1080;
    float hz = 60.0f;
    Lin_GetDesktopResolution(&w, &h, &hz);
    if (outW) *outW = (w > 0) ? w : 1920;
    if (outH) *outH = (h > 0) ? h : 1080;
}

extern "C" void Lin_GetWindowClientSize(int* outW, int* outH) {
    int w = 1280, h = 720;
    if (g_sdlWindow) {
        SDL_GetWindowSize(g_sdlWindow, &w, &h);
    }
    if (outW) *outW = (w > 0) ? w : 1280;
    if (outH) *outH = (h > 0) ? h : 720;
}

const char *g_linCommandLine = "";

int main(int argc, char** argv) {
    signal(SIGINT,  Lin_SignalHandler);
    signal(SIGTERM, Lin_SignalHandler);
    extern void Lin_InstallCrashHandler();
    Lin_InstallCrashHandler();
    extern void Lin_InstallHangWatchdog();
    Lin_InstallHangWatchdog();

    // macOS starts a process with 256 open files; the game keeps every .iwd open and the texture streamer and sound
    // index open more. Raise the limit as far as the system allows, so a full install never runs short.
    {
        struct rlimit rl;
        if (getrlimit(RLIMIT_NOFILE, &rl) == 0)
        {
            rlim_t want = 10240; // OPEN_MAX on macOS
            if (rl.rlim_max != RLIM_INFINITY && rl.rlim_max < want)
                want = rl.rlim_max;
            if (rl.rlim_cur < want)
            {
                rl.rlim_cur = want;
                setrlimit(RLIMIT_NOFILE, &rl);
            }
        }
    }

    setenv("DXVK_WSI_DRIVER", "SDL3", 0);
    extern void Lin_MacDisablePressAndHold();
    Lin_MacDisablePressAndHold();
#ifdef __APPLE__
    // The portable folder ships MoltenVK in lib/; point SDL's Vulkan loader at it (Homebrew is not needed).
    {
        std::string exeDir;
        if (const char *gdir = getenv("BO1_GAME_DIR"); gdir && gdir[0])
            exeDir = gdir;
        else
        {
            exeDir = argv[0];
            const size_t slash = exeDir.find_last_of('/');
            exeDir = slash == std::string::npos ? std::string(".") : exeDir.substr(0, slash);
        }
        const std::string mvk = exeDir + "/lib/libMoltenVK.dylib";
        if (access(mvk.c_str(), R_OK) == 0)
            setenv("SDL_VULKAN_LIBRARY", mvk.c_str(), 0);
    }
    setenv("MVK_CONFIG_LOG_LEVEL", "1", 0); // MoltenVK: errors only (warnings slow down shader warming)
    setenv("MVK_CONFIG_FAST_MATH_ENABLED", "1", 0);
    // pipeline caches next to the game: the second run of a map does not compile its shaders again
    {
        std::string dir;
        if (const char *gdir = getenv("BO1_GAME_DIR"); gdir && gdir[0])
            dir = gdir;
        else
        {
            dir = argv[0];
            const size_t sl = dir.find_last_of('/');
            dir = sl == std::string::npos ? std::string(".") : dir.substr(0, sl);
        }
        const std::string cache = dir + "/cache";
        mkdir(cache.c_str(), 0755);
        setenv("DXVK_STATE_CACHE_PATH", cache.c_str(), 0);
        setenv("DXVK_CONFIG", "dxvk.numCompilerThreads = 4", 0);
        setenv("MVK_CONFIG_SHOULD_MAXIMIZE_CONCURRENT_COMPILATION", "1", 0);
        setenv("MVK_CONFIG_PERFORMANCE_TRACKING", "0", 0);
    }
    {
        // bo1_env.txt next to the game: KEY=VALUE lines set before anything starts (MoltenVK / DXVK tuning, tests)
        std::string exeDir;
        if (const char *gdir = getenv("BO1_GAME_DIR"); gdir && gdir[0])
            exeDir = gdir;
        else
        {
            exeDir = argv[0];
            const size_t slash = exeDir.find_last_of('/');
            exeDir = slash == std::string::npos ? std::string(".") : exeDir.substr(0, slash);
        }
        if (FILE *ef = fopen((exeDir + "/bo1_env.txt").c_str(), "r"))
        {
            char line[512];
            while (fgets(line, sizeof(line), ef))
            {
                line[strcspn(line, "\r\n")] = 0;
                char *eq = strchr(line, '=');
                if (line[0] == '#' || !eq)
                    continue;
                *eq = 0;
                setenv(line, eq + 1, 1);
                fprintf(stderr, "[env] %s=%s\n", line, eq + 1);
            }
            fclose(ef);
        }
    }
#endif

    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMEPAD | SDL_INIT_EVENTS)) {
        fprintf(stderr, "[SDL3] SDL_Init failed: %s\n", SDL_GetError());
        return EXIT_FAILURE;
    }

#ifdef __ANDROID__
    {
        // the game folder (src/android/and_sys.cpp): the game runs from there, and starts in its own menus (the
        // launcher, which runs the game as a separate program elsewhere, is not on Android yet)
        const std::string dir = BO1And_GameDir();
        setenv("BO1_GAME_DIR", dir.c_str(), 1);
        // temporary files (the theater's downloads, thumbnails) in the app's cache: Android has no /tmp
        if (const char *cache = SDL_GetAndroidCachePath())
            setenv("TMPDIR", cache, 1);
        chdir(dir.c_str());
        if (!BO1And_HasGameFiles(dir))
        {
            const std::string msg = "Copy the game's main and zone folders (from your PC's Black Ops folder, or "
                                    "BOZportable's game folder) into:\n\n" + dir +
                                    "\n\nThen start BOZportable again.";
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_INFORMATION, "BOZportable: game files needed", msg.c_str(), nullptr);
            return EXIT_SUCCESS;
        }
        static std::string s_fsb = dir;
        // the launcher opens first (it hands the game its arguments when Play is pressed: see below)
        static const char *s_argv[] = { "BOZportable", "+set", "fs_b", s_fsb.c_str(), "+set", "fs_h", s_fsb.c_str(),
                                        "+set", "bo1_zombies", "1", nullptr };
        argc = 10;
        argv = const_cast<char **>(s_argv);
    }
#endif

    {
        // BOZportable: first run without the launcher - import the retail game files if the game folder lacks them
        std::string gameDir;
        for (int i = 1; i + 1 < argc; ++i)
            if (!strcmp(argv[i], "fs_b"))
                gameDir = argv[i + 1];
        if (gameDir.empty())
            if (const char *gdir = getenv("BO1_GAME_DIR"); gdir && gdir[0])
                gameDir = gdir;
        if (gameDir.empty())
            if (const char *base = SDL_GetBasePath())
                gameDir = base;
        // BOZportable launcher (it imports the game files itself; the first-run dialogs are for direct game starts): a plain start (no map / connect) opens the launcher; it runs the game as a child
        std::string all;
        for (int i = 1; i < argc; ++i)
            all += std::string(i > 1 ? " " : "") + argv[i];
        // "+set bo1_renderer metal" (or the launcher's Renderer setting) picks the renderer before the window exists
        for (int i = 1; i + 1 < argc; ++i)
            if (!strcasecmp(argv[i], "bo1_renderer"))
                setenv("BO1_RENDERER", argv[i + 1], 1);
        extern bool BO1_LauncherShouldRun(const char *commandLine);
        extern int BO1_LauncherMain(const char *exePath, const char *gameDir);
        if (BO1_LauncherShouldRun(all.c_str()))
        {
            // the launcher reads its self-test level from the environment here (Windows: the command line)
            for (int i = 1; i + 1 < argc; ++i)
                if (!strcmp(argv[i], "bo1_launcher_selftest"))
                    setenv("BO1_LAUNCHER_SELFTEST", argv[i + 1], 1);
            char exePath[4096] = {};
            const char *envExe = getenv("BO1_EXE_PATH");
            const char *rawExe = (envExe && envExe[0]) ? envExe : argv[0];
            if (!realpath(rawExe, exePath))
                snprintf(exePath, sizeof(exePath), "%s", rawExe);
            std::string dir = gameDir;
            while (dir.size() > 1 && dir.back() == '/')
                dir.pop_back();
            const int code = BO1_LauncherMain(exePath, dir.c_str());
#ifdef __ANDROID__
            // Android: no second process. Play left the game's arguments: this process starts the game with them
            extern bool BO1_LauncherTakeHandoff(std::vector<std::string> &out);
            static std::vector<std::string> s_handoff;
            static std::vector<char *> s_handoffArgv;
            if (BO1_LauncherTakeHandoff(s_handoff))
            {
                s_handoff.insert(s_handoff.end(), { "+set", "logfile", "2" }); // read with adb while the port is young
                s_handoffArgv.push_back(argv[0]);
                for (std::string &a : s_handoff)
                    s_handoffArgv.push_back(a.data());
                s_handoffArgv.push_back(nullptr);
                argc = (int)s_handoffArgv.size() - 1;
                argv = s_handoffArgv.data();
                goto bo1_start_game;
            }
#endif
            // skip the engine's static destructors (never meant to run: the game always ends with Com_Quit / _exit);
            // running them from a launcher exit aborted in a global's destructor
            fflush(nullptr);
            _exit(code);
        }
#ifndef __ANDROID__ // (Android: the game files were checked above; there is no PC install to import from)
        extern bool BO1_FirstRunSetup(const char *gameDir);
        if (!BO1_FirstRunSetup(gameDir.c_str()))
            return EXIT_SUCCESS;
#endif
    }

#ifdef __ANDROID__
bo1_start_game:
#endif
    {
        // a sampling profiler started by a "profile_now" file in the game folder (lin_sampleprof.cpp)
        extern void Lin_InstallSampleProfiler(const char *gameDir);
        if (const char *gd = getenv("BO1_GAME_DIR"); gd && *gd)
            Lin_InstallSampleProfiler(gd);
    }
    g_startTicks = Lin_NowMs();
    av_log_set_level(getenv("BO1_FFMPEG_LOG") ? AV_LOG_WARNING : AV_LOG_FATAL); // xWMA sound decoding is noisy
    Lin_InitInput();

    extern void __cdecl Sys_InitMainThread();
    extern void __cdecl PMem_Init();
    extern void __cdecl track_init();
    extern void __cdecl Com_InitParse();
    extern void __cdecl Dvar_Init();
    extern void __cdecl InitTiming();

    Sys_InitMainThread();
    {
        // as WinMain: physics (TL) errors and memory go through the engine. Without this a TL assert (e.g. a ragdoll
        // slot check) stopped the game with SIGTRAP; Windows logs it and carries on.
        extern void __cdecl Sys_SetupTLCallbacks(int hunkMemSize);
        Sys_SetupTLCallbacks(0x900000);
    }
    {
        // GetCommandLineA (compat.h): the arguments as one line, for what reads them before the dvars exist
        static std::string s_commandLine;
        s_commandLine = argc > 0 && argv[0] ? argv[0] : "BOZportable";
        for (int i = 1; i < argc; ++i)
        {
            const bool quote = strchr(argv[i], ' ') != nullptr;
            s_commandLine += quote ? " \"" : " ";
            s_commandLine += argv[i];
            if (quote)
                s_commandLine += '"';
        }
        g_linCommandLine = s_commandLine.c_str();
    }
    PMem_Init();
    track_init();
    Com_InitParse();
    Dvar_Init();
    {
        // as WinMain registers it: the texture-detail auto setting reads physical memory from this (0 = lowest detail)
        extern int Lin_SystemMemoryMB();
        _Dvar_RegisterInt("sys_sysMB", Lin_SystemMemoryMB(), 0x80000000, 0x7FFFFFFF, 0x11u, "Physical memory in the system");
    }
    InitTiming();
    Sys_Milliseconds();

    std::string cmdline;
    bool hasZombiesFlag = false;
    for (int i = 1; i < argc; ++i) {
        if (strstr(argv[i], "bo1_zombies") != nullptr) {
            hasZombiesFlag = true;
        }
        if (i > 1) cmdline += ' ';
        bool hasSpace = (strchr(argv[i], ' ') != nullptr);
        if (hasSpace) cmdline += '"';
        cmdline += argv[i];
        if (hasSpace) cmdline += '"';
    }
    if (!hasZombiesFlag) {
        cmdline = cmdline.empty() ? "+set bo1_zombies 1" : ("+set bo1_zombies 1 " + cmdline);
    }

#if defined(BO1Z_HAS_OPENXR)
    {
        // VR groundwork: what the headset's OpenXR runtime offers (a "vr_probe" file in the game folder, BO1_VR_PROBE=1),
        // asked before the game starts (a start that fails still leaves the report)
        const char *gd = getenv("BO1_GAME_DIR");
        const std::string dir = gd && *gd ? gd : ".";
        if (bo1xr::ProbeWanted(dir.c_str()))
            bo1xr::Probe(dir.c_str());
        // VR (BO1_VR=1, or a "vr" file in the game folder): the headset's runtime, before the renderer starts
        bo1xr::Init(dir.c_str());
    }
#endif
    Com_Init(cmdline.data());

    while (!g_quitRequested) {
        extern void Lin_HangHeartbeat();
        Lin_HangHeartbeat();
        Lin_PumpEvents();
        Lin_LobbyFrame();
        Lin_CommandFile();
        Com_Frame();
    }

    Com_Quit_f();
    Lin_ShutdownInput();
    Lin_DestroyWindow();
    SDL_Quit();
    return EXIT_SUCCESS;
}