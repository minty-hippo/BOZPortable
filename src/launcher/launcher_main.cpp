// BOZportable launcher: window, input, screens and the game process.
//
// Drawn with SDL3's 2D renderer and Dear ImGui; no engine code runs here. Controller first: the D-pad / left stick
// moves, A selects, B goes back, LB / RB switch tabs, and left / right change the selected setting. Dropdowns open as
// lists; names are typed with an on-screen keyboard (or a real keyboard). The mouse works everywhere too.
#include <win32/win_foreground.h>
#include "launcher.h"
#include "launcher_net.h"
#include "launcher_discord.h"
#include "bozportable_icon.h"
#include "launcher_nat.h"
#include "launcher_update.h"
#include "launcher_mapimage.h"
#include "launcher_shortcut.h"
#include "launcher_music.h"
#include "launcher_numbers.h"
#include <future>
#include <thread>
#include <atomic>
#include <unordered_map>
#include <cfloat>
#include <portable/bo1_import.h>
#include <portable/bo1_opus.h>
#include <portable/bo1_bottom.h>
#include <portable/bo1_installs.h>
#include <waw/waw_build.h>
#include <mutex>

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_sdlrenderer3.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <string>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#include <dxgi.h>
#else
#include <signal.h>
#include <spawn.h>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
#endif

namespace fs = std::filesystem;
using namespace bo1l;

namespace
{
// ---------------------------------------------------------------------------------------------------------------------
// log
FILE *g_log;
void Log(const char *fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    fprintf(stderr, "[launcher] %s\n", buf);
    if (g_log)
    {
        fprintf(g_log, "%s\n", buf);
        fflush(g_log);
    }
}

std::string Lower(std::string s)
{
    for (char &c : s)
        c = (char)tolower((unsigned char)c);
    return s;
}

// ---------------------------------------------------------------------------------------------------------------------
// maps
struct MapInfo
{
    const char *label;
    const char *ff;
    bool installed;
    const char *const *extra = nullptr; // more command-line arguments (a mod on the map), nullptr-terminated
};
// the weapon test range (mods/vrrange): an empty room on Five's assets (mapkit) with every map's zone stacked on it,
// so every wall, box and wonder weapon of every map is on its racks, free; god mode and one zombie that stays put
const char *const kRangeArgs[] = { "+set", "fs_mods", "mapkit vrrange", "+set", "bo1_mod_mapkit", "vr_range", "+set",
                                   "bo1_mod_zones",
                                   "zombie_cosmodrome zombie_coast zombie_temple zombie_moon zombie_cod5_factory",
                                   nullptr };
MapInfo g_maps[] = {
    { "Kino der Toten", "zombie_theater", false },     { "\"Five\"", "zombie_pentagon", false },
    { "Dead Ops Arcade", "zombietron", false },        { "Ascension", "zombie_cosmodrome", false },
    { "Call of the Dead", "zombie_coast", false },     { "Shangri-La", "zombie_temple", false },
    { "Moon", "zombie_moon", false },                  { "Nacht der Untoten", "zombie_cod5_prototype", false },
    { "Verruckt", "zombie_cod5_asylum", false },       { "Shi No Numa", "zombie_cod5_sumpf", false },
    { "Der Riese", "zombie_cod5_factory", false },
    { "Weapon Test Range", "zombie_pentagon", false, kRangeArgs },
};
constexpr int kMapCount = (int)(sizeof(g_maps) / sizeof(g_maps[0]));
// how a map entry is remembered (_lastmap): the zone's name, or the test range's own (it is on Five's)
const char *MapKey(const MapInfo &m)
{
    return m.extra ? "vr_range" : m.ff;
}

void ScanMaps(const std::string &gameDir)
{
    std::vector<std::string> found;
    std::error_code ec;
    const fs::path zone = fs::path(gameDir) / "zone";
    for (auto it = fs::recursive_directory_iterator(zone, ec); !ec && it != fs::recursive_directory_iterator();
         it.increment(ec))
        if (it->path().extension() == ".ff")
            found.push_back(Lower(it->path().stem().string()));
    for (MapInfo &m : g_maps)
        m.installed = found.empty() || std::find(found.begin(), found.end(), m.ff) != found.end();
}

// ---------------------------------------------------------------------------------------------------------------------
// input: one set of actions per frame from pads, keyboard and (for clicks) ImGui
struct Actions
{
    bool up, down, left, right, accept, back, tabPrev, tabNext, x, y, start;
    SDL_JoystickID startPad; // which pad pressed Start (splitscreen join)
    SDL_JoystickID backPad;
    SDL_JoystickID acceptPad;
};
Actions g_act;

struct PadState
{
    SDL_Gamepad *pad;
    SDL_JoystickID id;
    int heldDir = 0;      // stick direction held: 1 up 2 down 3 left 4 right
    Uint64 nextRepeat = 0;
};
std::vector<PadState> g_pads;
SDL_JoystickID g_lastPad; // the pad that last navigated: player 1's pad in a match

PadState *FindPad(SDL_JoystickID id)
{
    for (PadState &p : g_pads)
        if (p.id == id)
            return &p;
    return nullptr;
}

void PressDir(int dir)
{
    switch (dir)
    {
    case 1: g_act.up = true; break;
    case 2: g_act.down = true; break;
    case 3: g_act.left = true; break;
    case 4: g_act.right = true; break;
    }
}

// held D-pad / stick / arrow keys repeat
struct HeldKey
{
    int dir = 0;
    Uint64 next = 0;
};
HeldKey g_heldDpad;
Uint64 g_lastInputAt; // the last event: the main loop slows down when there is none for a while

// ---------------------------------------------------------------------------------------------------------------------
// state
enum class Screen
{
    Play,
    Lobby,
    Profiles,
    Settings,
    Files,
    Updates,
    Quit,
};
const char *const kScreenNames[] = { "PLAY", "LOBBY", "PROFILES", "SETTINGS", "GAME FILES", "UPDATES", "QUIT" };
constexpr int kScreenCount = 7;

Store g_store;
std::string g_exePath;
std::string DiscordAppId();
SDL_Window *g_window;
// the controller's pointer (PadPointer): on, where, its trigger held
bool g_padPointer = false;
float g_padPtr[2] = { -1.0f, -1.0f };
bool g_padTrig = false;
SDL_Renderer *g_renderer;
bool g_running = true;
std::vector<std::string> g_handoffArgs; // Android: the game's arguments once Play is pressed (StartGame)
// Android: the launcher keeps running beside the game (same process) once the match starts, on its own thread:
// its network (online co-op's tunnel, the lobby), Discord status, and, on a second screen, the launcher itself
bool g_companion = false;
// Android: the device has a second screen, where text is typed (its touch keyboard): no system keyboard, and the
// text popup here shows only the text
bool g_bottomScreen = false;
// a handheld's small screen (Android): a narrower menu with bigger labels, a bigger START MATCH
// Discord's desktop app (Rich Presence talks to it): not on Android
#if defined(__ANDROID__)
constexpr bool kDiscordSupported = false;
#else
constexpr bool kDiscordSupported = true;
#endif

#ifdef __ANDROID__
const bool kCompact = true;
#else
const bool kCompact = getenv("BO1_LAUNCHER_COMPACT") != nullptr; // (to preview the handheld layout elsewhere)
#endif
int g_rendererGen = 0;            // a new renderer: textures cached elsewhere are made again
Screen g_screen = Screen::Play;
bool g_inContent;      // focus is in the right pane (else the left menu)
int g_menuSel;
int g_rowSel;          // selected row in the right pane
bool g_navScrollToSel = false; // only scroll to selected row on keyboard/controller navigation
bool g_bgAnimating = false;   // the background numbers are on: ~30 fps rather than the idle rate
bool g_animating = false;     // something on screen moves by itself this frame (the scrolling help text): no idle sleep
bool g_modsOpen = false;       // the Game Modifiers popup (Play / Lobby)
bool g_modsLobby = false;      // ... opened from the Lobby (else Play)
int g_modsSel = 0;             // its selected row
int g_modsCount = 0;           // its rows (last frame)
// popups drawn this frame: the page under them is drawn blurred and darkened (RenderFrame)
std::vector<ImDrawList *> g_modalLists;
void OpenModifiers(bool lobby);
int g_rowCount;        // rows drawn last frame
int g_settingsTab;
float g_scale = 1.0f;
float g_appliedScale = -1.0f;
ImGuiStyle g_baseStyle;
ImFont *g_fontBody;
ImFont *g_fontHead;
std::string g_status;
Uint64 g_statusUntil;
bool g_selfTest;
int g_selfTestLevel;

// play screen
int g_mapIdx;
int g_bots;
SDL_JoystickID g_joined[4];   // slot 0 is player 1 (any input); 1..3 pads that pressed Start
int g_slotProfile[4] = { -1, -1, -1, -1 };

// game process
static void ShrinkLauncherForGame(); // (gamescope: see BringLauncherToFront)
#if defined(_WIN32)
HANDLE g_child;
#else
pid_t g_child;
#endif
bool g_childRunning;
std::string g_childMap;   // the map a game the launcher started is on ("+map <name>"), for the Discord status
int g_childLocal = 1;     // local players in it (bo1_splitplayers)
bool g_childVr = false;   // it was started for the headset
bool g_childRange = false; // it is the weapon test range (mods/vrrange)
// handoff with the game (launcher/handoff.txt, written by the game): the launcher stays up while the game starts and
// hides once the game's loading screen is drawn; it comes back as soon as the game hides its window at the end
enum class ChildPhase { Starting, Playing, Leaving };
ChildPhase g_childPhase = ChildPhase::Playing;
Uint64 g_selfTestQuitAt;
Uint64 g_childStarted;

// dropdown / keyboard popups
struct ListPopup
{
    bool open = false;
    std::string title;
    std::vector<std::string> items;
    int sel = 0;
    std::function<void(int)> onPick;
};
ListPopup g_list;

struct KeyboardPopup
{
    bool open = false;
    std::string title;
    std::string text;
    size_t maxLen = 24;
    int caseMode = 0; // 0 names (capital at word starts), 1 upper case, 2 lower case
    int row = 0, col = 0;
    std::function<void(const std::string &)> onDone;
};
KeyboardPopup g_kbd;

struct ConfirmPopup
{
    bool open = false;
    std::string text;
    int sel = 1; // 0 yes 1 no
    std::function<void()> onYes;
    std::function<void()> onNo; // optional
};
ConfirmPopup g_confirm;

void SetStatus(const std::string &s, int ms = 5000)
{
    g_status = s;
    g_statusUntil = SDL_GetTicks() + (Uint64)ms;
    Log("status: %s", s.c_str());
}

// ---------------------------------------------------------------------------------------------------------------------
// colours (subdued darker red Zombies theme with white text & yellow highlighting)
const ImVec4 kGold(1.0f, 0.85f, 0.28f, 1.0f);
const ImVec4 kGoldDim(0.82f, 0.64f, 0.20f, 1.0f);
const ImVec4 kText(0.95f, 0.94f, 0.94f, 1.0f);
const ImVec4 kDim(0.72f, 0.62f, 0.62f, 1.0f);
const ImU32 kPanelBg = IM_COL32(22, 8, 10, 238);
const ImU32 kSelBg = IM_COL32(132, 26, 30, 115);
const ImU32 kHoverBg = IM_COL32(110, 22, 26, 60);
const ImU32 kBorder = IM_COL32(199, 153, 46, 235);

void ApplyTheme()
{
    ImGuiStyle &s = ImGui::GetStyle();
    ImGui::StyleColorsDark(&s);
    s.WindowRounding = 0;
    s.FrameRounding = 2;
    s.PopupRounding = 2;
    s.ScrollbarRounding = 2;
    s.GrabRounding = 2;
    s.WindowBorderSize = 0;
    s.FrameBorderSize = 0;
    s.WindowPadding = ImVec2(0, 0);
    s.FramePadding = ImVec2(10, 6);
    s.ItemSpacing = ImVec2(10, 4);
    s.ScrollbarSize = 10;
    ImVec4 *c = s.Colors;
    c[ImGuiCol_WindowBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_PopupBg] = ImVec4(0.10f, 0.03f, 0.04f, 0.97f);
    c[ImGuiCol_Text] = kText;
    c[ImGuiCol_TextDisabled] = kDim;
    c[ImGuiCol_FrameBg] = ImVec4(0.45f, 0.10f, 0.12f, 0.24f);
    c[ImGuiCol_FrameBgHovered] = ImVec4(0.65f, 0.16f, 0.18f, 0.35f);
    c[ImGuiCol_FrameBgActive] = ImVec4(0.75f, 0.55f, 0.12f, 0.40f);
    c[ImGuiCol_SliderGrab] = kGoldDim;
    c[ImGuiCol_SliderGrabActive] = kGold;
    c[ImGuiCol_CheckMark] = kGold;
    c[ImGuiCol_Button] = ImVec4(0.50f, 0.11f, 0.13f, 0.38f);
    c[ImGuiCol_ButtonHovered] = ImVec4(0.75f, 0.55f, 0.12f, 0.42f);
    c[ImGuiCol_ButtonActive] = ImVec4(0.75f, 0.55f, 0.12f, 0.65f);
    c[ImGuiCol_Header] = ImVec4(0.55f, 0.12f, 0.14f, 0.42f);
    c[ImGuiCol_HeaderHovered] = ImVec4(0.75f, 0.55f, 0.12f, 0.28f);
    c[ImGuiCol_HeaderActive] = ImVec4(0.75f, 0.55f, 0.12f, 0.50f);
    c[ImGuiCol_ScrollbarBg] = ImVec4(0.08f, 0.02f, 0.03f, 0.40f);
    c[ImGuiCol_ScrollbarGrab] = ImVec4(0.55f, 0.14f, 0.16f, 0.55f);
    c[ImGuiCol_NavCursor] = ImVec4(0, 0, 0, 0);
    g_baseStyle = s;
}

void UpdateScale()
{
    int w = 1280, h = 800;
    SDL_GetWindowSize(g_window, &w, &h);
    const float user = (float)atof(g_store.GetGlobal("_uiscale", "1").c_str());
    const float autoScale = std::clamp((float)h / 800.0f, 0.75f, 3.0f);
    g_scale = std::clamp(autoScale * (user > 0.1f ? user : 1.0f), 0.6f, 4.0f);
    if (std::fabs(g_scale - g_appliedScale) < 0.001f)
        return;
    g_appliedScale = g_scale;
    ImGuiStyle &s = ImGui::GetStyle();
    s = g_baseStyle;
    s.ScaleAllSizes(g_scale);
    s.FontScaleMain = g_scale;
#if defined(__APPLE__)
    s.FontScaleDpi = 1.0f; // sizes are in points; the Retina density comes from the framebuffer scale
#else
    s.FontScaleDpi = SDL_GetWindowDisplayScale(g_window) > 0 ? SDL_GetWindowDisplayScale(g_window) : 1.0f;
#endif
}

ImFont *LoadFirstFont(const std::vector<std::string> &paths)
{
    ImGuiIO &io = ImGui::GetIO();
    for (const std::string &p : paths)
    {
        std::error_code ec;
        if (fs::exists(p, ec))
            if (ImFont *f = io.Fonts->AddFontFromFileTTF(p.c_str(), 18.0f))
            {
                Log("font: %s", p.c_str());
                return f;
            }
    }
    return nullptr;
}

void LoadFonts()
{
    ImGuiIO &io = ImGui::GetIO();
#if defined(_WIN32)
    char windir[MAX_PATH] = "C:\\Windows";
    GetWindowsDirectoryA(windir, sizeof(windir));
    const std::string f = std::string(windir) + "\\Fonts\\";
    g_fontBody = LoadFirstFont({ f + "segoeui.ttf", f + "arial.ttf" });
    g_fontHead = LoadFirstFont({ f + "bahnschrift.ttf", f + "segoeuib.ttf", f + "arialbd.ttf" });
#else
    // Linux: the fonts the package brings (launcher/fonts: DejaVu, copied in by the build), then the distribution's
    // (Debian / Ubuntu, Arch / SteamOS, Fedora), then whatever fontconfig names for "sans"
    const std::string own = (fs::path(g_store.gameDir) / "launcher" / "fonts").string() + "/";
    auto fcMatch = [](const char *pattern) -> std::string {
#if defined(__linux__) && !defined(__ANDROID__)
        std::string cmd = std::string("fc-match -f '%{file}' '") + pattern + "' 2>/dev/null";
        if (FILE *p = popen(cmd.c_str(), "r"))
        {
            char buf[512] = {};
            const size_t n = fread(buf, 1, sizeof(buf) - 1, p);
            pclose(p);
            std::string f(buf, n);
            if (f.size() > 4 && (f.compare(f.size() - 4, 4, ".ttf") == 0 || f.compare(f.size() - 4, 4, ".otf") == 0))
                return f;
        }
#endif
        (void)pattern;
        return {};
    };
    g_fontBody = LoadFirstFont({ "/System/Library/Fonts/Supplemental/Arial.ttf", "/Library/Fonts/Arial.ttf",
                                 "/System/Library/Fonts/Helvetica.ttc", own + "DejaVuSans.ttf",
                                 "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
                                 "/usr/share/fonts/TTF/DejaVuSans.ttf", "/usr/share/fonts/dejavu/DejaVuSans.ttf",
                                 "/usr/share/fonts/noto/NotoSans-Regular.ttf",
                                 "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
                                 "/usr/share/fonts/liberation/LiberationSans-Regular.ttf",
                                 "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf", fcMatch("sans"),
                                 // Android (without these ImGui's small bitmap font, scaled up, filled the screen)
                                 "/system/fonts/RobotoStatic-Regular.ttf", "/system/fonts/Roboto-Regular.ttf",
                                 "/system/fonts/DroidSans.ttf" });
    g_fontHead = LoadFirstFont({ "/System/Library/Fonts/Supplemental/DIN Condensed Bold.ttf",
                                 "/System/Library/Fonts/Supplemental/Arial Bold.ttf",
                                 own + "DejaVuSansCondensed-Bold.ttf", own + "DejaVuSans-Bold.ttf",
                                 "/usr/share/fonts/truetype/dejavu/DejaVuSansCondensed-Bold.ttf",
                                 "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
                                 "/usr/share/fonts/TTF/DejaVuSansCondensed-Bold.ttf", "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf",
                                 "/usr/share/fonts/dejavu/DejaVuSans-Bold.ttf",
                                 "/usr/share/fonts/noto/NotoSans-Bold.ttf", "/usr/share/fonts/truetype/noto/NotoSans-Bold.ttf",
                                 "/usr/share/fonts/liberation/LiberationSans-Bold.ttf",
                                 "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf", fcMatch("sans:bold"),
                                 "/system/fonts/DroidSans-Bold.ttf" });
#endif
    if (!g_fontBody)
        g_fontBody = io.Fonts->AddFontDefault();
    if (!g_fontHead)
        g_fontHead = g_fontBody;
    io.FontDefault = g_fontBody;
}

// ---------------------------------------------------------------------------------------------------------------------
// dynamic setting values (resolutions, monitors)
std::vector<std::string> g_resValues, g_resLabels, g_monValues, g_monLabels, g_hzValues, g_hzLabels;
std::vector<std::string> g_gpuValues, g_gpuLabels;
std::vector<int> g_gpuPref; // 0 = auto, 1 = iGPU, 2 = dGPU

static void ApplyWindowsGpuPreference(const std::string &exePath, const std::string &gpuDev)
{
#if defined(_WIN32)
    int pref = 0;
    for (size_t i = 0; i < g_gpuValues.size() && i < g_gpuPref.size(); ++i)
    {
        if (g_gpuValues[i] == gpuDev)
        {
            pref = g_gpuPref[i];
            break;
        }
    }
    HKEY hKey = nullptr;
    if (RegCreateKeyExA(HKEY_CURRENT_USER, "Software\\Microsoft\\DirectX\\UserGpuPreferences", 0, nullptr, 0,
                        KEY_SET_VALUE, nullptr, &hKey, nullptr) == ERROR_SUCCESS)
    {
        if (pref == 1 || pref == 2)
        {
            std::string val = "GpuPreference=" + std::to_string(pref) + ";";
            RegSetValueExA(hKey, exePath.c_str(), 0, REG_SZ, (const BYTE *)val.c_str(), (DWORD)(val.size() + 1));
        }
        else
        {
            RegDeleteValueA(hKey, exePath.c_str());
        }
        RegCloseKey(hKey);
    }
#else
    (void)exePath;
    (void)gpuDev;
#endif
}

void ScanGpus()
{
    g_gpuValues = { "auto" };
    g_gpuLabels = { "Automatic" };
    g_gpuPref = { 0 };
#if defined(_WIN32)
    HMODULE dxgi = LoadLibraryA("dxgi.dll");
    if (!dxgi)
        return;
    typedef HRESULT (WINAPI *CreateDXGIFactory1Fn)(REFIID, void **);
    auto createFactory = (CreateDXGIFactory1Fn)GetProcAddress(dxgi, "CreateDXGIFactory1");
    IDXGIFactory1 *factory = nullptr;
    if (createFactory && SUCCEEDED(createFactory(__uuidof(IDXGIFactory1), (void **)&factory)) && factory)
    {
        IDXGIAdapter1 *adapter = nullptr;
        for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i)
        {
            DXGI_ADAPTER_DESC1 desc = {};
            if (SUCCEEDED(adapter->GetDesc1(&desc)) && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE))
            {
                char utf8[256] = {};
                WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, utf8, sizeof(utf8), nullptr, nullptr);
                std::string name = utf8;
                if (!name.empty() && std::find(g_gpuValues.begin(), g_gpuValues.end(), name) == g_gpuValues.end())
                {
                    const unsigned long long vramMb = desc.DedicatedVideoMemory / (1024ull * 1024ull);
                    std::string label = name;
                    if (vramMb >= 512)
                        label += " (dGPU, " + std::to_string(vramMb) + " MB)";
                    else if (vramMb > 0)
                        label += " (iGPU, " + std::to_string(vramMb) + " MB)";
                    g_gpuValues.push_back(name);
                    g_gpuLabels.push_back(label);
                    g_gpuPref.push_back(vramMb >= 512 ? 2 : 1);
                }
            }
            adapter->Release();
        }
        factory->Release();
    }
    FreeLibrary(dxgi);
#endif
}

void ScanDisplays()
{
    g_resValues.clear();
    g_resLabels.clear();
    g_monValues.clear();
    g_monLabels.clear();
    g_hzValues = { "auto" };
    g_hzLabels = { "Match Display" };
    std::vector<int> rates;
    int count = 0;
    SDL_DisplayID *ids = SDL_GetDisplays(&count);
    for (int i = 0; i < count; ++i)
    {
        g_monValues.push_back(std::to_string(i));
        const char *name = SDL_GetDisplayName(ids[i]);
        g_monLabels.push_back(std::to_string(i + 1) + ": " + (name ? name : "Display"));
    }
    const int monIdx = std::clamp(atoi(g_store.GetGlobal("r_monitor", "0").c_str()), 0, std::max(count - 1, 0));
    if (count > 0)
    {
        int n = 0;
        SDL_DisplayMode **modes = SDL_GetFullscreenDisplayModes(ids[monIdx], &n);
        for (int i = 0; i < n; ++i)
        {
            const std::string v = std::to_string(modes[i]->w) + "x" + std::to_string(modes[i]->h);
            if (std::find(g_resValues.begin(), g_resValues.end(), v) == g_resValues.end())
            {
                g_resValues.push_back(v);
                g_resLabels.push_back(std::to_string(modes[i]->w) + " x " + std::to_string(modes[i]->h));
            }
            const int hz = (int)(modes[i]->refresh_rate + 0.5f);
            if (hz > 1 && std::find(rates.begin(), rates.end(), hz) == rates.end())
                rates.push_back(hz);
        }
        SDL_free(modes);
    }
    std::sort(rates.rbegin(), rates.rend());
    for (int hz : rates)
    {
        g_hzValues.push_back(std::to_string(hz));
        g_hzLabels.push_back(std::to_string(hz) + " Hz");
    }
    SDL_free(ids);
    if (g_resValues.empty())
    {
        for (const char *m : { "3840x2160", "2560x1440", "1920x1200", "1920x1080", "1600x900", "1280x800", "1280x720" })
        {
            g_resValues.push_back(m);
            g_resLabels.push_back(m);
        }
    }
}

const std::vector<std::string> &ComboValues(const Setting &s)
{
    if (!strcmp(s.key, "r_mode"))
        return g_resValues;
    if (!strcmp(s.key, "r_monitor"))
        return g_monValues;
    if (!strcmp(s.key, "_refresh"))
        return g_hzValues;
    if (!strcmp(s.key, "r_gpuDevice"))
        return g_gpuValues;
    return s.values;
}
const std::vector<std::string> &ComboLabels(const Setting &s)
{
    if (!strcmp(s.key, "r_mode"))
        return g_resLabels;
    if (!strcmp(s.key, "r_monitor"))
        return g_monLabels;
    if (!strcmp(s.key, "_refresh"))
        return g_hzLabels;
    if (!strcmp(s.key, "r_gpuDevice"))
        return g_gpuLabels;
    return s.labels;
}

int ComboIndex(const Setting &s, const std::string &v)
{
    const auto &vals = ComboValues(s);
    for (size_t i = 0; i < vals.size(); ++i)
        if (Lower(vals[i]) == Lower(v))
            return (int)i;
    // numbers written as "4.000000" by the game
    for (size_t i = 0; i < vals.size(); ++i)
    {
        char *e1 = nullptr, *e2 = nullptr;
        const double a = strtod(vals[i].c_str(), &e1), b = strtod(v.c_str(), &e2);
        if (e1 && !*e1 && e2 && !*e2 && std::fabs(a - b) < 1e-4)
            return (int)i;
    }
    return -1;
}

// ---------------------------------------------------------------------------------------------------------------------
// quality presets
void ApplyPreset(const std::string &p)
{
    struct V
    {
        const char *k, *low, *med, *high, *ultra;
    };
    static const V kVals[] = {
        { "r_picmip", "3", "2", "1", "0" },          { "r_texFilterAnisoMax", "2", "4", "8", "16" },
        { "sm_enable", "0", "1", "1", "1" },
        { "r_glow_allowed", "0", "1", "1", "1" },    { "r_dof_enable", "0", "0", "1", "1" },
        { "r_specular", "0", "1", "1", "1" },        { "r_distortion", "0", "1", "1", "1" },
        { "r_zfeather", "0", "0", "1", "1" },        { "r_drawWater", "1", "1", "1", "1" },
        { "r_gfxopt_dynamic_foliage", "0", "0", "1", "1" }, { "cg_brass", "0", "1", "1", "1" },
    };
    for (const V &v : kVals)
    {
        const char *val = p == "low" ? v.low : p == "medium" ? v.med : p == "high" ? v.high : p == "ultra" ? v.ultra : nullptr;
        if (val)
            g_store.Set(v.k, val);
    }
}

void ChangeSetting(const Setting &s, const std::string &v)
{
    g_store.Set(s.key, v);
    // the upscaler quality modes are render resolutions; a resolution no mode has is Custom
    if (!strcmp(s.key, "r_vk_upscale") && v.rfind("msaa", 0) == 0)
    {
        g_store.Set("r_renderScale", "1");
        g_store.Set("_upscalequality", "1");
    }
    if (!strcmp(s.key, "_upscalequality") && v != "custom")
        g_store.Set("r_renderScale", v);
    else if (!strcmp(s.key, "r_renderScale"))
    {
        std::string mode = "custom";
        for (const char *m : { "1", "0.77", "0.67", "0.59", "0.5" })
            if (std::fabs(atof(m) - atof(v.c_str())) < 0.005)
                mode = m;
        g_store.Set("_upscalequality", mode);
    }
    if (!strcmp(s.key, "_preset"))
        ApplyPreset(v);
    else if (!strcmp(s.tab, "Graphics"))
        g_store.SetGlobal("_preset", "");
    if (!strcmp(s.key, "r_monitor"))
        ScanDisplays();
    ScanGpus();
    g_store.Save();
}

std::string ValueLabel(const Setting &s)
{
    const std::string v = g_store.Get(s.key);
    switch (s.kind)
    {
    case Kind::Toggle:
        return atof(v.c_str()) != 0 ? "On" : "Off";
    case Kind::Slider:
    {
        char buf[64];
        if (s.fmt && !strcmp(s.fmt, "pct")) // a share: 0.67 -> 67%
            snprintf(buf, sizeof(buf), "%.0f%%", atof(v.c_str()) * 100.0);
        else
            snprintf(buf, sizeof(buf), s.fmt ? s.fmt : "%.2f", atof(v.c_str()));
        return buf;
    }
    case Kind::Combo:
    {
        const int i = ComboIndex(s, v);
        const auto &labels = ComboLabels(s);
        if (i >= 0 && i < (int)labels.size())
            return labels[i];
        return v.empty() ? "Default" : v;
    }
    }
    return v;
}

void StepSetting(const Setting &s, int dir)
{
    const std::string v = g_store.Get(s.key);
    switch (s.kind)
    {
    case Kind::Toggle:
        ChangeSetting(s, atof(v.c_str()) != 0 ? "0" : "1");
        break;
    case Kind::Slider:
    {
        float f = (float)atof(v.c_str()) + s.step * (float)dir;
        f = std::clamp(std::round(f / s.step) * s.step, s.minV, s.maxV);
        char buf[32];
        snprintf(buf, sizeof(buf), "%g", f);
        ChangeSetting(s, buf);
        break;
    }
    case Kind::Combo:
    {
        const auto &vals = ComboValues(s);
        if (vals.empty())
            break;
        int i = ComboIndex(s, v);
        i = i < 0 ? 0 : (i + dir + (int)vals.size()) % (int)vals.size();
        ChangeSetting(s, vals[i]);
        break;
    }
    }
}

void OpenSettingDropdown(const Setting &s)
{
    g_list.open = true;
    g_list.title = s.label;
    g_list.items = ComboLabels(s);
    g_list.sel = std::max(0, ComboIndex(s, g_store.Get(s.key)));
    const std::string key = s.key;
    g_list.onPick = [key](int i) {
        const Setting *st = FindSetting(key.c_str());
        if (st && i >= 0 && i < (int)ComboValues(*st).size())
            ChangeSetting(*st, ComboValues(*st)[i]);
    };
}

void OpenKeyboard(const std::string &title, const std::string &initial, std::function<void(const std::string &)> done,
                  int caseMode = 0, size_t maxLen = 24)
{
    g_kbd.caseMode = caseMode;
    g_kbd.maxLen = maxLen;
    g_kbd.open = true;
    g_kbd.title = title;
    g_kbd.text = initial;
    g_kbd.row = g_kbd.col = 0;
    g_kbd.onDone = std::move(done);
    if (!g_bottomScreen)
        SDL_StartTextInput(g_window);
}

void OpenConfirm(const std::string &text, std::function<void()> yes)
{
    g_confirm.open = true;
    g_confirm.text = text;
    g_confirm.sel = 1;
    g_confirm.onYes = std::move(yes);
    g_confirm.onNo = nullptr;
}

// ---------------------------------------------------------------------------------------------------------------------
// game process
std::string QuoteArg(const std::string &a)
{
    if (a.find_first_of(" \t\"") == std::string::npos && !a.empty())
        return a;
    std::string out = "\"";
    for (char c : a)
        out += c == '"' ? '\'' : c;
    return out + "\"";
}

extern bool g_haveCoreFiles;
void ReleasePads();
void ReacquirePads();

bool StartGame(const std::vector<std::string> &matchArgs)
{
    if (g_companion)
    {
        SetStatus("A match is running (the launcher comes back when it ends).", 6000);
        return false;
    }
    if (!g_haveCoreFiles)
    {
        SetStatus("Import the game files first (GAME FILES).", 8000);
        g_screen = Screen::Files;
        g_menuSel = (int)Screen::Files;
        return false;
    }
    std::string err;
    if (!g_store.WriteLaunchCfg(&err))
    {
        SetStatus(err);
        return false;
    }
    const std::string gpuDev = g_store.GetGlobal("r_gpuDevice", "auto");
    std::vector<std::string> args = { "+set", "bo1_zombies", "1", "+set", "fs_b", g_store.gameDir, "+set", "fs_h",
                                       g_store.gameDir, "+set", "logfile", "2", "+set", "bo1_launcherchild", "1",
                                       "+set", "bo1_refreshAuto", g_store.GetGlobal("_refresh", "auto") == "auto" ? "1" : "0",
                                       "+set", "r_gpuDevice", gpuDev,
                                       "+exec", "bo1_launch.cfg" };
#ifdef __APPLE__
    if (g_store.GetGlobal("_renderer", "metal") == "metal")
        args.insert(args.begin(), { "+set", "bo1_renderer", "metal" });
#endif
    args.insert(args.end(), matchArgs.begin(), matchArgs.end());
    if (const char *seq = getenv("BO1_LAUNCHER_TESTSEQ")) // self-test: a scripted match (e.g. "40000 disconnect")
        args.insert(args.end() - (matchArgs.empty() ? 0 : 2), { "+set", "bo1_testseq", seq });
    std::string line;
    for (const std::string &a : args)
        line += (line.empty() ? "" : " ") + QuoteArg(a);
    Log("starting game: %s %s", g_exePath.c_str(), line.c_str());
    {
        std::error_code ec;
        fs::remove(fs::path(g_store.launcherDir) / "handoff.txt", ec);
        fs::remove(fs::path(g_store.launcherDir) / "round.txt", ec);
    }
    g_childMap.clear();
    g_childLocal = 1;
#if defined(BO1Z_HAS_OPENXR)
    g_childVr = g_store.Get("_vr") == "1";
#else
    g_childVr = false;
#endif
    g_childRange = false;
    for (size_t i = 0; i + 1 < args.size(); ++i)
    {
        if (args[i] == "+map" || args[i] == "+devmap")
            g_childMap = args[i + 1];
        else if (args[i] == "bo1_splitplayers" && i >= 1 && args[i - 1] == "+set")
            g_childLocal = std::max(1, atoi(args[i + 1].c_str()));
        else if (args[i] == "fs_mods" && args[i + 1].find("vrrange") != std::string::npos)
            g_childRange = true;
    }
#ifdef __ANDROID__
    // Android: one process, no child. The launcher's window closes and the same process starts the game with these
    // arguments (BO1_LauncherTakeHandoff, read by lin_main after BO1_LauncherMain returns); the launcher goes on beside
    // it (companion mode)
    g_handoffArgs = args;
    g_running = false;
    Log("hand-off: the launcher closes and the game starts in this process");
    return true;
#endif
    // VR (Settings > VR > Play in VR): the game started for the headset (BO1_VR=1: vr/bo1_xr.cpp)
    {
#if defined(BO1Z_HAS_OPENXR)
        const bool vr = g_store.Get("_vr") == "1";
#else
        const bool vr = false; // (no headset support in this build: a setting copied from another device is ignored)
#endif
#if defined(_WIN32)
        SetEnvironmentVariableA("BO1_VR", vr ? "1" : nullptr);
#else
        if (vr)
            setenv("BO1_VR", "1", 1);
#endif
        if (vr)
            Log("VR: the game starts in the headset");
    }
#if defined(_WIN32)
    // "allowdupe" first: a second copy of the game (a lobby member on the same PC) skips the single-instance check
    std::string cmd = QuoteArg(g_exePath) + " allowdupe " + line;
    STARTUPINFOA si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    AllowSetForegroundWindow(ASFW_ANY); // the game may bring its window to the front
    ApplyWindowsGpuPreference(g_exePath, gpuDev);
    if (!gpuDev.empty() && gpuDev != "auto")
        SetEnvironmentVariableA("DXVK_FILTER_DEVICE_NAME", gpuDev.c_str());
    else
        SetEnvironmentVariableA("DXVK_FILTER_DEVICE_NAME", nullptr);
    if (!CreateProcessA(g_exePath.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, g_store.gameDir.c_str(), &si,
                        &pi))
    {
        SetStatus("Could not start the game (error " + std::to_string(GetLastError()) + ")");
        return false;
    }
    CloseHandle(pi.hThread);
    g_child = pi.hProcess;
#else
    std::vector<char *> argv;
    argv.push_back((char *)g_exePath.c_str());
    for (std::string &a : args)
        argv.push_back(a.data());
    argv.push_back(nullptr);
    if (chdir(g_store.gameDir.c_str()) != 0)
        Log("chdir %s failed", g_store.gameDir.c_str());
    pid_t pid = 0;
    // the game's own output (its network layer reports there) goes to launcher/game_output.log
    posix_spawn_file_actions_t io;
    posix_spawn_file_actions_init(&io);
    const std::string outPath = (fs::path(g_store.launcherDir) / "game_output.log").string();
    posix_spawn_file_actions_addopen(&io, 1, outPath.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    posix_spawn_file_actions_adddup2(&io, 1, 2);
    const int spawned = posix_spawn(&pid, g_exePath.c_str(), &io, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&io);
    if (spawned != 0)
    {
        SetStatus("Could not start the game");
        return false;
    }
    g_child = pid;
#endif
    g_childRunning = true;
    ShrinkLauncherForGame(); // (gamescope: the game's window takes the focus as it comes up)
    g_childStarted = SDL_GetTicks();
    // the launcher stays up (showing that the match is starting) until the game's loading screen is on screen:
    // no gap with the desktop in between (ChildHandoffTick)
    g_childPhase = ChildPhase::Starting;
    ReleasePads();
    return true;
}

// a second launcher (self-test of the lobby); not waited for
void SpawnHelper(const std::vector<std::string> &extra)
{
    std::vector<std::string> args = { "+set", "fs_b", g_store.gameDir, "+set", "fs_h", g_store.gameDir };
    args.insert(args.end(), extra.begin(), extra.end());
#if defined(_WIN32)
    std::string cmd = QuoteArg(g_exePath);
    for (const std::string &a : args)
        cmd += " " + QuoteArg(a);
    STARTUPINFOA si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    AllowSetForegroundWindow(ASFW_ANY);
    if (CreateProcessA(g_exePath.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, g_store.gameDir.c_str(), &si, &pi))
    {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
#else
    std::vector<char *> argv;
    argv.push_back((char *)g_exePath.c_str());
    for (std::string &a : args)
        argv.push_back(a.data());
    argv.push_back(nullptr);
    pid_t pid = 0;
    posix_spawn(&pid, g_exePath.c_str(), nullptr, nullptr, argv.data(), environ);
#endif
}

// returns true once the game has exited
bool PollGame(int *exitCode)
{
    if (!g_childRunning)
        return false;
#if defined(_WIN32)
    if (WaitForSingleObject(g_child, 0) != WAIT_OBJECT_0)
        return false;
    DWORD code = 0;
    GetExitCodeProcess(g_child, &code);
    CloseHandle(g_child);
    g_child = nullptr;
    *exitCode = (int)code;
#else
    int st = 0;
    if (waitpid(g_child, &st, WNOHANG) != g_child)
        return false;
    *exitCode = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
    g_child = 0;
#endif
    g_childRunning = false;
    return true;
}

void KillGame()
{
    if (!g_childRunning)
        return;
#if defined(_WIN32)
    TerminateProcess(g_child, 1);
    WaitForSingleObject(g_child, 5000);
    CloseHandle(g_child);
    g_child = nullptr;
#else
    kill(g_child, SIGTERM);
    for (int i = 0; i < 50; ++i)
    {
        if (waitpid(g_child, nullptr, WNOHANG) == g_child)
            break;
        SDL_Delay(100);
        if (i == 30)
            kill(g_child, SIGKILL);
    }
    g_child = 0;
#endif
    g_childRunning = false;
}

// the launcher's window to the front (Windows: SDL_RaiseWindow alone leaves a window behind unless this process may
// take the foreground)
#ifdef __APPLE__
extern "C" void BO1Mac_ActivateSelf();
#endif
// SteamOS's gamescope (the Frame, the Deck in game mode): a hidden window that had the keyboard's focus leaves gamescope
// focused on nothing, and the next key it routes (the headset's volume buttons) aborts it, taking the session down; and
// while the launcher's window is up it keeps the focus over the game's. There, the launcher's window is shrunk to a
// pixel while the game runs (gamescope passes over 1x1 windows for focus), not hidden, and given its size back after
static bool UnderGamescope()
{
#if defined(__linux__) && !defined(__ANDROID__)
    const char *g = getenv("GAMESCOPE_WAYLAND_DISPLAY");
    const char *d = getenv("XDG_CURRENT_DESKTOP");
    return (g && *g) || (d && strstr(d, "gamescope"));
#else
    return false;
#endif
}
static int s_shrunkW, s_shrunkH;
static void ShrinkLauncherForGame()
{
    if (!UnderGamescope() || s_shrunkW)
        return;
    SDL_GetWindowSize(g_window, &s_shrunkW, &s_shrunkH);
    SDL_SetWindowSize(g_window, 1, 1);
    Log("gamescope: the launcher's window shrunk while the game runs (focus to the game's)");
}
static void UnshrinkLauncher()
{
    if (!s_shrunkW)
        return;
    SDL_SetWindowSize(g_window, s_shrunkW, s_shrunkH);
    s_shrunkW = s_shrunkH = 0;
}

void BringLauncherToFront()
{
    UnshrinkLauncher();
#ifdef __APPLE__
    BO1Mac_ActivateSelf(); // macOS 14+: the game handed activation over as it left (mac_activation.mm)
#endif
    SDL_ShowWindow(g_window);
    SDL_RaiseWindow(g_window);
#ifdef _WIN32
    if (HWND hwnd = (HWND)SDL_GetPointerProperty(SDL_GetWindowProperties(g_window), SDL_PROP_WINDOW_WIN32_HWND_POINTER,
                                                 nullptr))
        Win_BringToForeground(hwnd);
#endif
}

// the game's side of the handoff (see g_childPhase)
static std::string ReadHandoff()
{
    std::error_code ec;
    const fs::path path = fs::path(g_store.launcherDir) / "handoff.txt";
    if (!fs::exists(path, ec))
        return {};
    std::ifstream f(path, std::ios::binary);
    std::string s;
    std::getline(f, s);
    return s;
}

void ChildHandoffTick()
{
    if (!g_childRunning)
        return;
    const std::string state = ReadHandoff();
    if (g_childPhase == ChildPhase::Starting)
    {
        // the game's loading screen is up (or it is taking long: do not stay over it)
        if (state == "shown" || state == "leaving" || SDL_GetTicks() - g_childStarted > 45000)
        {
            Log("handoff: the game is on screen after %.1f s (%s)", (double)(SDL_GetTicks() - g_childStarted) / 1000.0,
                state.empty() ? "timeout" : state.c_str());
            if (UnderGamescope())
                ShrinkLauncherForGame();
            else
                SDL_HideWindow(g_window);
            g_childPhase = ChildPhase::Playing;
        }
    }
    if (g_childPhase == ChildPhase::Playing && state == "leaving")
    {
        Log("handoff: the game is leaving its match");
        BringLauncherToFront();
        g_childPhase = ChildPhase::Leaving;
    }
}

void DrawChildOverlay()
{
    if (!g_childRunning || g_companion)
        return;
    ImGuiIO &io = ImGui::GetIO();
    ImDrawList *dl = ImGui::GetForegroundDrawList();
    dl->AddRectFilled(ImVec2(0, 0), io.DisplaySize, IM_COL32(0, 0, 0, 170));
    const char *text = g_childPhase == ChildPhase::Leaving ? "Returning to the launcher..." : "Starting the match...";
    ImFont *font = g_fontHead ? g_fontHead : ImGui::GetFont();
    const float size = ImGui::GetStyle().FontSizeBase * 1.6f * g_scale;
    const ImVec2 ts = font->CalcTextSizeA(size, 1e9f, 0.0f, text);
    dl->AddText(font, size, ImVec2((io.DisplaySize.x - ts.x) * 0.5f, (io.DisplaySize.y - ts.y) * 0.5f), IM_COL32(235, 235, 235, 255),
                text);
}

void OnGameExited(int code)
{
    Log("game exited (code %d) after %.0f s", code, (double)(SDL_GetTicks() - g_childStarted) / 1000.0);
    ReacquirePads();
    net::GameExited();
    g_store.ReadBackGameConfig();
    g_store.Save();
    ScanDisplays();
    ScanGpus();
    BringLauncherToFront();
    if (code != 0 && SDL_GetTicks() - g_childStarted < 15000)
        SetStatus("The game closed early (code " + std::to_string(code) + "). See main/console_mp.log.", 10000);
}

// ---------------------------------------------------------------------------------------------------------------------
// shader precompile: the first time the launcher opens (and after an update or a renderer change), every installed
// map is loaded once by the game with its shader warming draw (bo1_precompile.cpp), so the graphics driver compiles
// and caches the shaders before the first match instead of during it. A progress window shows it; it can be skipped.
struct Precompile
{
    bool open = false;
    std::vector<int> maps;   // g_maps indices still to do
    size_t index = 0;        // the map running now
    size_t total = 0;
    float mapFraction = 0.0f;
    int itemsDone = 0;
    int itemsTotal = 0;
    std::string stage;
    Uint64 startMs = 0;
    Uint64 mapStarted = 0;
    Uint64 lastProgressMs = 0;
    float lastProgressFrac = -1.0f;
    int lastProgressDone = -1;
    std::string lastProgressStage;
    Uint64 doneSeenMs = 0;
    bool running = false;
    bool skipAsked = false;
    bool markWhenDone = true; // all maps: no more asking until the next update
#if defined(_WIN32)
    HANDLE proc = nullptr;
#else
    pid_t proc = 0;
#endif
};
Precompile g_pc;

std::string PrecompileKey()
{
    // the build and the renderer: a new build or another renderer compiles different shaders
    std::error_code ec;
    const auto size = fs::file_size(g_exePath, ec);
    const auto time = fs::last_write_time(g_exePath, ec).time_since_epoch().count();
    return std::to_string(size) + "-" + std::to_string((long long)time) + "-" + g_store.GetGlobal("_renderer", "metal");
}

fs::path PrecompileMarker()
{
    return fs::path(g_store.launcherDir) / "shaders_compiled.txt";
}

fs::path PrecompileProgressFile()
{
    return fs::path(g_store.launcherDir) / "shader_progress.txt";
}

bool PrecompileNeeded()
{
    std::ifstream in(PrecompileMarker());
    std::string key;
    std::getline(in, key);
    return key != PrecompileKey();
}

void PrecompileFinish(bool markDone)
{
    if (markDone)
    {
        std::ofstream out(PrecompileMarker(), std::ios::trunc);
        out << PrecompileKey() << "\n";
    }
    g_pc.open = false;
    SDL_SetWindowAlwaysOnTop(g_window, false);
    Log("shader precompile: %s", markDone ? "finished" : "stopped");
}

bool PrecompileProcessDone()
{
#if defined(_WIN32)
    if (!g_pc.proc || WaitForSingleObject(g_pc.proc, 0) != WAIT_OBJECT_0)
        return false;
    CloseHandle(g_pc.proc);
    g_pc.proc = nullptr;
#else
    if (!g_pc.proc || waitpid(g_pc.proc, nullptr, WNOHANG) != g_pc.proc)
        return false;
    g_pc.proc = 0;
#endif
    return true;
}

void PrecompileKill()
{
#if defined(_WIN32)
    if (g_pc.proc)
    {
        TerminateProcess(g_pc.proc, 1);
        WaitForSingleObject(g_pc.proc, 5000);
        CloseHandle(g_pc.proc);
        g_pc.proc = nullptr;
    }
#else
    if (g_pc.proc)
    {
        kill(g_pc.proc, SIGKILL);
        waitpid(g_pc.proc, nullptr, 0);
        g_pc.proc = 0;
    }
#endif
    g_pc.running = false;
}

bool PrecompileStartMap(const MapInfo &m)
{
    std::string err;
    if (!g_store.WriteLaunchCfg(&err))
        return false;
    std::error_code ec;
    fs::remove(PrecompileProgressFile(), ec);
    fs::remove(PrecompileProgressFile().string() + ".tmp", ec);
    const std::string gpuDev = g_store.GetGlobal("r_gpuDevice", "auto");
    std::vector<std::string> args = { "+set", "bo1_zombies", "1", "+set", "fs_b", g_store.gameDir, "+set", "fs_h",
                                      g_store.gameDir, "+set", "logfile", "2",
                                      "+set", "r_gpuDevice", gpuDev,
                                      "+exec", "bo1_launch.cfg",
                                      "+set", "r_fullscreen", "0", "+set", "r_vsync", "0", "+set", "r_shaderWarming", "1",
                                      "+set", "bo1_precompile", PrecompileProgressFile().string(),
                                      "+set", "zombiemode", "1", "+set", "onlinegame", "0", "+set", "systemlink", "0",
                                      "+set", "sv_maxclients", "1", "+map", m.ff };
#ifdef __APPLE__
    if (g_store.GetGlobal("_renderer", "metal") == "metal")
        args.insert(args.begin(), { "+set", "bo1_renderer", "metal" });
#endif
    Log("shader precompile: %s", m.ff);
#if defined(_WIN32)
    std::string cmd = QuoteArg(g_exePath) + " allowdupe";
    for (const std::string &a : args)
        cmd += " " + QuoteArg(a);
    STARTUPINFOA si = {};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_SHOWNOACTIVATE; // rendering needs a window; it stays behind the launcher
    PROCESS_INFORMATION pi = {};
    ApplyWindowsGpuPreference(g_exePath, gpuDev);
    if (!gpuDev.empty() && gpuDev != "auto")
        SetEnvironmentVariableA("DXVK_FILTER_DEVICE_NAME", gpuDev.c_str());
    else
        SetEnvironmentVariableA("DXVK_FILTER_DEVICE_NAME", nullptr);
    if (!CreateProcessA(g_exePath.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, g_store.gameDir.c_str(), &si,
                        &pi))
        return false;
    CloseHandle(pi.hThread);
    g_pc.proc = pi.hProcess;
#else
    std::vector<char *> argv;
    argv.push_back((char *)g_exePath.c_str());
    for (std::string &a : args)
        argv.push_back(a.data());
    argv.push_back(nullptr);
    if (chdir(g_store.gameDir.c_str()) != 0)
        Log("chdir %s failed", g_store.gameDir.c_str());
    posix_spawn_file_actions_t io;
    posix_spawn_file_actions_init(&io);
    const std::string outPath = (fs::path(g_store.launcherDir) / "game_output.log").string();
    posix_spawn_file_actions_addopen(&io, 1, outPath.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    posix_spawn_file_actions_adddup2(&io, 1, 2);
    pid_t pid = 0;
    const int spawned = posix_spawn(&pid, g_exePath.c_str(), &io, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&io);
    if (spawned != 0)
        return false;
    g_pc.proc = pid;
#endif
    g_pc.running = true;
    g_pc.mapStarted = SDL_GetTicks();
    g_pc.lastProgressMs = g_pc.mapStarted;
    g_pc.lastProgressFrac = -1.0f;
    g_pc.lastProgressDone = -1;
    g_pc.lastProgressStage.clear();
    g_pc.doneSeenMs = 0;
    g_pc.mapFraction = 0.0f;
    g_pc.itemsDone = 0;
    g_pc.itemsTotal = 0;
    g_pc.stage = "Starting";
    return true;
}

// onlyMap: one g_maps index, or -1 for every installed map
void PrecompileBegin(int onlyMap = -1)
{
    g_pc = Precompile();
    for (int i = 0; i < kMapCount; ++i)
    {
        if (g_maps[i].installed && !g_maps[i].extra && (onlyMap < 0 || onlyMap == i)) // (the range is Five's)
            g_pc.maps.push_back(i);
    }
    g_pc.markWhenDone = onlyMap < 0;
    if (g_pc.maps.empty())
        return;
    g_pc.total = g_pc.maps.size();
    g_pc.startMs = SDL_GetTicks();
    g_pc.open = true;
    SDL_SetWindowAlwaysOnTop(g_window, true);
    Log("shader precompile: %d maps", (int)g_pc.total);
}

// once a frame while the progress window is open
void PrecompileTick()
{
    if (!g_pc.open)
        return;
    if (g_pc.skipAsked)
    {
        PrecompileKill();
        PrecompileFinish(g_pc.markWhenDone); // skipped: not asked again until the next update
        return;
    }
    if (!g_pc.running)
    {
        if (g_pc.index >= g_pc.maps.size())
        {
            PrecompileFinish(g_pc.markWhenDone);
            return;
        }
        if (!PrecompileStartMap(g_maps[g_pc.maps[g_pc.index]]))
        {
            SetStatus("Could not start the game to compile shaders.", 8000);
            PrecompileFinish(false);
        }
        return;
    }
    {
        std::ifstream in(PrecompileProgressFile());
        std::string stage;
        float frac = 0.0f;
        int done = 0, total = 0;
        if (in >> stage >> frac)
        {
            if (!(in >> done >> total))
                done = total = 0;
            g_pc.stage = stage == "loading" ? "Loading map" : stage == "warming" ? "Compiling shaders" : "Done";
            // map loading is 0 - 15 %, compiling shaders is 15 - 100 %
            g_pc.mapFraction = stage == "loading" ? 0.15f * std::clamp(frac, 0.0f, 1.0f)
                               : stage == "warming" ? 0.15f + 0.85f * std::clamp(frac, 0.0f, 1.0f)
                                                    : 1.0f;
            if (stage == "warming" && total > 0)
            {
                g_pc.itemsDone = std::clamp(done, 0, total);
                g_pc.itemsTotal = total;
            }
            else if (stage == "done")
            {
                g_pc.itemsDone = g_pc.itemsTotal;
            }
            if (stage != g_pc.lastProgressStage || done != g_pc.lastProgressDone ||
                std::fabs(frac - g_pc.lastProgressFrac) >= 0.001f)
            {
                g_pc.lastProgressStage = stage;
                g_pc.lastProgressDone = done;
                g_pc.lastProgressFrac = frac;
                g_pc.lastProgressMs = SDL_GetTicks();
            }
        }
    }
    if (PrecompileProcessDone())
    {
        g_pc.running = false;
        ++g_pc.index;
        return;
    }
    // the game quits by itself once its level is done; one that reported done but lingers is closed
    if (g_pc.mapFraction >= 1.0f && g_pc.stage == "Done")
    {
        if (!g_pc.doneSeenMs)
            g_pc.doneSeenMs = SDL_GetTicks();
        else if (SDL_GetTicks() - g_pc.doneSeenMs > 5000)
        {
            g_pc.doneSeenMs = 0;
            PrecompileKill();
            ++g_pc.index;
            return;
        }
    }
    else
        g_pc.doneSeenMs = 0;
    const Uint64 now = SDL_GetTicks();
    if (now - g_pc.lastProgressMs > 120000 || now - g_pc.mapStarted > 1800000)
    {
        Log("shader precompile: %s stalled or timed out, skipping it", g_maps[g_pc.maps[g_pc.index]].ff);
        PrecompileKill();
        ++g_pc.index;
    }
}


int JoinedCount()
{
    int n = 1;
    while (n < 4 && g_joined[n])
        ++n;
    return n;
}

// player 1's controller is the one that last navigated, but once a second player has joined it is kept: another
// controller (not joined) can no longer take player 1 over by pressing buttons or moving its stick
bool PlayerOneLocked()
{
    return JoinedCount() > 1 && g_lastPad && FindPad(g_lastPad);
}

const char *MapLabel(const std::string &ff);

// controllers of the local players (by SDL device path) and the names of players 2..4
void AddLocalPlayerArgs(std::vector<std::string> &args, int players)
{
    std::string padPaths;
    for (int i = 0; i < players; ++i)
    {
        const SDL_JoystickID id = i == 0 ? g_lastPad : g_joined[i];
        const PadState *p = FindPad(id);
        const char *path = p ? SDL_GetGamepadPath(p->pad) : nullptr;
        padPaths += (i ? "|" : "") + std::string(path ? path : "");
    }
    args.insert(args.end(), { "+set", "bo1_splitplayers", std::to_string(players), "+set", "bo1_lobbyplayers",
                              std::to_string(players), "+set", "bo1_padpaths", padPaths });
    for (int i = 1; i < players; ++i)
    {
        const int pi = g_slotProfile[i];
        const std::string name = pi >= 0 && pi < (int)g_store.profiles.size() ? g_store.profiles[pi].name
                                                                             : "Player " + std::to_string(i + 1);
        args.insert(args.end(), { "+set", "bo1_splitname" + std::to_string(i + 1), name });
    }
}

// the host's perk limit (match option, saved): how many perks a player can hold. "4" is retail; "0" no limit.
const char *const kPerkLimits[] = { "4", "5", "6", "8", "0" };
std::string PerkLimit()
{
    const std::string v = g_store.GetGlobal("_perklimit", "4");
    for (const char *k : kPerkLimits)
        if (v == k)
            return v;
    return "4";
}
std::string PerkLimitLabel(const std::string &v)
{
    return v == "0" ? "No Limit" : v == "4" ? "4 (Original)" : v;
}
bool Row(int index, const char *label, const char *value, bool enabled, const char *help);
// a "Perk Limit" row (left / right or click cycles it); editable: false shows it only
void PerkLimitRow(int &r, bool editable)
{
    const std::string cur = PerkLimit();
    const bool sel = g_inContent && g_rowSel == r;
    int idx = 0;
    for (int i = 0; i < 5; ++i)
        if (cur == kPerkLimits[i])
            idx = i;
    int next = idx;
    if ((Row(r, "Perk Limit", PerkLimitLabel(cur).c_str(), editable, "How many perks each player can hold. The original "
                                                                       "game allows 4.") ||
         (sel && g_act.right)) &&
        editable)
        next = (idx + 1) % 5;
    else if (sel && g_act.left && editable)
        next = (idx + 4) % 5;
    if (next != idx)
    {
        g_store.SetGlobal("_perklimit", kPerkLimits[next]);
        g_store.Save();
    }
    ++r;
}

// the host's starting points (match option, saved): "500" is retail.
const char *const kStartPoints[] = { "500", "1000", "1500", "2500", "5000", "10000", "25000", "50000" };
std::string StartPoints()
{
    const std::string v = g_store.GetGlobal("_startpoints", "500");
    for (const char *k : kStartPoints)
        if (v == k)
            return v;
    return "500";
}
std::string StartPointsLabel(const std::string &v)
{
    return v == "500" ? "500 (Original)" : v;
}
void StartPointsRow(int &r, bool editable)
{
    const std::string cur = StartPoints();
    const bool sel = g_inContent && g_rowSel == r;
    constexpr int count = sizeof(kStartPoints) / sizeof(kStartPoints[0]);
    int idx = 0;
    for (int i = 0; i < count; ++i)
        if (cur == kStartPoints[i])
            idx = i;
    int next = idx;
    if ((Row(r, "Starting Points", StartPointsLabel(cur).c_str(), editable,
             "How many points each player spawns with. The original game starts with 500.") ||
         (sel && g_act.right)) &&
        editable)
        next = (idx + 1) % count;
    else if (sel && g_act.left && editable)
        next = (idx + count - 1) % count;
    if (next != idx)
    {
        g_store.SetGlobal("_startpoints", kStartPoints[next]);
        g_store.Save();
    }
    ++r;
}

// match size (match option, saved): 4 is retail; 8 adds players 5-8 (the four characters again, drawn as ghosts)
int MaxPlayers()
{
    return g_store.GetGlobal("_maxplayers", "4") == "8" ? 8 : 4;
}
// a "Max Players" row: 4 (Original) / 8
void MaxPlayersRow(int &r, bool editable)
{
    const int cur = MaxPlayers();
    const bool sel = g_inContent && g_rowSel == r;
    if ((Row(r, "Max Players", cur == 8 ? "8" : "4 (Original)", editable,
             "How many players a match holds. With 8, players 5-8 play the four characters again as pale ghosts "
             "with glowing eyes and reversed voices.") ||
         (sel && (g_act.right || g_act.left))) &&
        editable)
    {
        g_store.SetGlobal("_maxplayers", cur == 8 ? "4" : "8");
        g_store.Save();
    }
    ++r;
}
// power-up options (host match options, saved): the perk bottle in the regular drops (a random perk, also ones without a
// machine on the map) and a Pack-a-Punch power-up (maps with Pack-a-Punch). Game: maps/_zombiemode_powerups.gsc additions.
bool GlobalOn(const char *key, const char *def = "0")
{
    return g_store.GetGlobal(key, def) == "1";
}
void ToggleRow(int &r, const char *label, const char *key, bool editable, const char *help, const char *def = "0")
{
    const bool on = GlobalOn(key, def);
    const bool sel = g_inContent && g_rowSel == r;
    if ((Row(r, label, on ? "On" : "Off", editable, help) || (sel && (g_act.right || g_act.left))) && editable)
    {
        g_store.SetGlobal(key, on ? "0" : "1");
        g_store.Save();
    }
    ++r;
}
void PowerupRows(int &r, bool editable)
{
    ToggleRow(r, "Perk Bottle Power-Up", "_pu_perkbottle", editable,
              "Adds the perk bottle to the power-up drops: everyone gets a random perk they do not have, including perks "
              "with no machine on the map.");
    ToggleRow(r, "Pack-a-Punch Power-Up", "_pu_pap", editable,
              "Adds a Pack-a-Punch power-up to the drops: it upgrades the gun of whoever grabs it (maps with "
              "Pack-a-Punch).");
}
// the maps with the random perk machine (scr_mod_append.h bo1_rp_init: Nacht der Untoten and Kino der Toten)
bool HasRandomPerkMachine(const std::string &map)
{
    return map == "zombie_cod5_prototype" || map == "zombie_theater" || map == "zombie_cod5_asylum" ||
           map == "zombie_cod5_sumpf" || map == "zombie_cod5_factory";
}
// World at War's maps Black Ops left without a Pack-a-Punch (scr_mod_append.h bo1_pap_*)
bool HasAddedPapMachine(const std::string &map)
{
    return map == "zombie_cod5_prototype" || map == "zombie_cod5_asylum" || map == "zombie_cod5_sumpf";
}
void RandomPerkRow(int &r, const std::string &map, bool editable)
{
    if (HasRandomPerkMachine(map))
        ToggleRow(r, "Random Perk Machine", "_randomperk", editable,
                  "Nacht der Untoten, Verrueckt, Shi No Numa, Der Riese and Kino der Toten: a glass machine that sells a "
                  "random perk for 3000 points (any perk from the DLC maps). On Verrueckt, Der Riese and Kino it needs "
                  "the power.",
                  "1");
    if (HasAddedPapMachine(map))
        ToggleRow(r, "Pack-a-Punch Machine", "_papmachine", editable,
                  "Nacht der Untoten, Verrueckt and Shi No Numa: a Pack-a-Punch machine (5000 points), as on the maps "
                  "that have one. On Verrueckt it needs the power.");
}
void AddPowerupArgs(std::vector<std::string> &args)
{
    args.insert(args.end(), { "+set", "bo1_pu_perkbottle", GlobalOn("_pu_perkbottle") ? "1" : "0", "+set", "bo1_pu_pap",
                              GlobalOn("_pu_pap") ? "1" : "0", "+set", "bo1_theater_youtube",
                              (strcmp(g_maps[g_mapIdx].ff, "zombie_theater") == 0 && GlobalOn("_theater_yt")) ? "1" : "0",
                              "+set", "bo1_randomperk", GlobalOn("_randomperk", "1") ? "1" : "0", "+set", "bo1_pap_machine",
                              GlobalOn("_papmachine") ? "1" : "0" });
}

// World at War's weapons (mods/waw, converted from the player's own World at War install into the game folder): in
// every map's Mystery Box and Pack-a-Punch, and optionally World at War's wall weapons back on its maps. These rows are
// solo and local play; a lobby has its own (WawLobbyRows), and every player's weapons are compared with the host's. The game converts them when the first
// match with them on loads (src/waw/waw_engine.cpp), from World at War's install in Steam's libraries.
#if defined(__ANDROID__)
const char *const kWawMissingHelp = "World at War's zombie weapons, converted on a PC from your own copy of Call of Duty: "
                                    "World at War. Copy the mods/waw folder of a PC that has converted them here.";
#else
const char *const kWawMissingHelp = "World at War's zombie weapons, converted from your own copy of Call of Duty: World "
                                    "at War. Install World at War with Steam to use them.";
#endif
bool WawInstalled()
{
    std::error_code ec;
    return fs::exists(fs::path(g_store.gameDir) / "mods" / "waw" / "zone" / "waw_weapons.ff", ec);
}
bool WawFound()
{
#if defined(__ANDROID__)
    return false; // (the game doesn't convert on Android: a PC's converted mods/waw is copied over)
#endif
    static int s_found = -1;   // looked for once a run
    if (s_found < 0)
        s_found = !BO1_FindInstalls({"Call of Duty World at War", "Call of Duty - World at War", "Call of Duty: World at War", "CoDWaW"},
                                    [](const fs::path &p) { return waw::IsWawInstall(p.string()); })
                       .empty();
    return s_found == 1;
}
bool WawAvailable()
{
    std::error_code ec;
    return fs::is_directory(fs::path(g_store.gameDir) / "mods" / "waw", ec) && (WawInstalled() || WawFound());
}
void WawRows(int &r)
{
    if (!WawAvailable())
    {
        Row(r, "World at War Weapons", "Not found", false,
            kWawMissingHelp);
        ++r;
        return;
    }
    const char *convertNote = WawInstalled() ? "" : " They are converted from your World at War install when your first "
                                                    "match with them loads (about half a minute).";
    ToggleRow(r, "World at War Weapons", "_waw_box", true,
              (std::string("Adds World at War's zombie weapons (PTRS-41, Panzerschreck, flamethrower, .30 cal, MG42, PPSh-41 "
                           "and more) to the Mystery Box on every map. Pack-a-Punch gives their World at War upgrades.") +
               convertNote).c_str(),
              "1");
    ToggleRow(r, "World at War Weapons Only", "_waw_box_only", GlobalOn("_waw_box", "1"),
              "The Mystery Box holds only World at War's weapons: Black Ops' own are taken out, except the Ray Gun, the "
              "Wunderwaffe DG-2 and the Monkey Bomb, which World at War's box had too. Wall buys keep their weapons.");
    ToggleRow(r, "World at War Wall Weapons", "_waw_walls", true,
              (std::string("Puts back the wall weapons Black Ops changed on World at War's maps: the Springfield on Verrueckt, "
                           "and World at War's MP40 on Verrueckt, Shi No Numa and Der Riese.") +
               convertNote).c_str());
}
// our World at War weapons as a lobby compares them; the fingerprint is read again when the zone file changes
net::WawLocal LocalWaw()
{
    static net::WawLocal cached;
    static Uint64 nextCheck = 0;
    static std::string zoneKey;
    const Uint64 now = SDL_GetTicks();
    if (now < nextCheck)
        return cached;
    nextCheck = now + 2000;
    const fs::path mod = fs::path(g_store.gameDir) / "mods" / "waw";
    std::error_code ec;
    net::WawLocal w;
    w.conv = waw::kBuildVersion;
    if (!fs::is_directory(mod, ec))
        return cached = net::WawLocal{};   // no mod folder (conv 0): this build can't play with them
    w.converted = waw::ConvertedVersion(mod.string());
    const fs::path zone = mod / "zone" / "waw_weapons.ff";
    const auto size = fs::file_size(zone, ec);
    const std::string key = ec ? "" : std::to_string(size) + ":" +
                                          std::to_string(fs::last_write_time(zone, ec).time_since_epoch().count());
    w.hash = key.empty() ? "" : key == zoneKey ? cached.hash : waw::ZoneHash(mod.string());
    zoneKey = key;
#ifdef __ANDROID__
    w.found = false;   // the game doesn't convert on Android (src/waw/waw_engine.cpp)
#else
    w.found = WawFound();
#endif
    return cached = w;
}

bool LobbyWawWanted()
{
    return GlobalOn("_waw_lobby_box") || GlobalOn("_waw_lobby_walls");
}

// the host's World at War weapons for a lobby match: every player needs the same (the lobby compares them)
void WawLobbyRows(int &r, bool editable)
{
    if (!WawAvailable())
    {
        Row(r, "World at War Weapons", "Not found", false,
            kWawMissingHelp);
        ++r;
        return;
    }
    const char *every = " Everyone in the lobby needs World at War installed too; whoever hasn't converted the weapons yet "
                        "converts them when the match loads.";
    ToggleRow(r, "World at War Weapons", "_waw_lobby_box", editable,
              (std::string("Adds World at War's zombie weapons to the Mystery Box, with their Pack-a-Punch upgrades.") + every)
                  .c_str());
    ToggleRow(r, "World at War Weapons Only", "_waw_lobby_box_only", editable && GlobalOn("_waw_lobby_box"),
              "The Mystery Box holds only World at War's weapons: Black Ops' own are taken out, except the Ray Gun, the "
              "Wunderwaffe DG-2 and the Monkey Bomb, which World at War's box had too. Wall buys keep their weapons.");
    ToggleRow(r, "World at War Wall Weapons", "_waw_lobby_walls", editable,
              (std::string("Puts back the wall weapons Black Ops changed on World at War's maps.") + every).c_str());
}

// a lobby match with World at War's weapons: each game checks its weapons against the host's (waw_expect)
void AddLobbyWawArgs(const net::StartOrder &o, std::vector<std::string> &args)
{
    if (!o.waw)
        return;
    args.insert(args.end(), { "+set", "fs_mods", "waw", "+set", "bo1_mod_zones", "waw_weapons", "+set", "waw_net", "1",
                              "+set", "waw_expect", o.wawHash });
    if (o.host)
        args.insert(args.end(), { "+set", "waw_box", GlobalOn("_waw_lobby_box") ? "1" : "0", "+set", "waw_walls",
                                  GlobalOn("_waw_lobby_walls") ? "1" : "0", "+set", "waw_box_only",
                                  GlobalOn("_waw_lobby_box") && GlobalOn("_waw_lobby_box_only") ? "1" : "0" });
}

void AddWawArgs(std::vector<std::string> &args)
{
    const bool box = GlobalOn("_waw_box", "1"), walls = GlobalOn("_waw_walls");
    if (!WawAvailable() || (!box && !walls))
        return;
    args.insert(args.end(), { "+set", "fs_mods", "waw", "+set", "bo1_mod_zones", "waw_weapons", "+set", "waw_box",
                              box ? "1" : "0", "+set", "waw_walls", walls ? "1" : "0", "+set", "waw_box_only",
                              box && GlobalOn("_waw_box_only") ? "1" : "0" });
}

// "Team Health Bars" (a player's own HUD option, saved): animated health bars for every player in the match
bool TeamHealthOn()
{
    return g_store.GetGlobal("_teamhealth", "0") == "1";
}
void TeamHealthRow(int &r)
{
    const bool on = TeamHealthOn();
    const bool sel = g_inContent && g_rowSel == r;
    if (Row(r, "Team Health Bars", on ? "On" : "Off", true, "Show an animated health bar for each player in the match.") ||
        (sel && (g_act.right || g_act.left)))
    {
        g_store.SetGlobal("_teamhealth", on ? "0" : "1");
        g_store.Save();
    }
    ++r;
}

void StartMatch()
{
    const MapInfo &m = g_maps[g_mapIdx];
    if (!m.installed)
    {
        SetStatus("That map is not installed.");
        return;
    }
    const int players = JoinedCount();
    const int bots = std::clamp(g_bots, 0, std::max(0, MaxPlayers() - players));
    const int maxClients = std::clamp(players + bots, 1, MaxPlayers());
    std::vector<std::string> args = { "+set", "zombiemode", "1", "+set", "onlinegame", "0", "+set", "systemlink", "0",
                                      "+set", "sv_maxclients", std::to_string(maxClients), "+set", "bo1_coop_bots",
                                      std::to_string(bots), "+set", "bo1_perklimit", PerkLimit(), "+set", "bo1_startpoints", StartPoints(),
                                      "+set", "bo1_teamhealth", TeamHealthOn() ? "1" : "0" };
    AddPowerupArgs(args);
    AddLocalPlayerArgs(args, players);
    bool extraMods = false; // a map entry that brings its own fs_mods (the weapon test range) keeps it
    for (const char *const *e = m.extra; e && *e; ++e)
        extraMods = extraMods || strcmp(*e, "fs_mods") == 0;
    if (!extraMods)
        AddWawArgs(args);
    for (const char *const *e = m.extra; e && *e; ++e)
        args.push_back(*e);
    args.insert(args.end(), { "+map", m.ff });
    if (StartGame(args))
        SetStatus(std::string("Starting ") + m.label + "...");
}

// a lobby match: the host runs a listen server on 127.0.0.1 (the launchers carry the traffic); clients connect to
// their launcher's tunnel port
void StartLobbyGame(const net::StartOrder &o)
{
    const int players = JoinedCount();
    std::vector<std::string> args = { "+set", "zombiemode", "1", "+set", "onlinegame", "0", "+set", "systemlink", "1",
                                      "+set", "net_ip", "127.0.0.1", "+set", "bo1_voiceport", std::to_string(o.voicePort),
                                      "+set", "bo1_ptt", g_store.Get("_pttbutton"),
                                      "+set", "bo1_teamhealth", TeamHealthOn() ? "1" : "0" };
    AddLocalPlayerArgs(args, players);
    AddLobbyWawArgs(o, args);
    // the name the lobby gave this player (unique in the lobby: a repeated profile name gets " 2"), not the profile's
    for (const net::Member &m : net::GetView().members)
        if (m.you && !m.name.empty())
            args.insert(args.end(), { "+set", "name", m.name });
    if (o.host)
    {
        // the level waits for every player in the lobby (the guests' splitscreen players included), not only ours;
        // keep sv_maxclients at the match size (4, or 8) so mid-game splitscreen/LAN drop-ins are never blocked
        const int maxPlayers = MaxPlayers();
        args.insert(args.end(), { "+set", "bo1_perklimit", PerkLimit(), "+set", "bo1_startpoints", StartPoints() });
        AddPowerupArgs(args);
        args.insert(args.end(), { "+set", "net_port", std::to_string(o.gamePort), "+set", "sv_maxclients",
                                  std::to_string(maxPlayers), "+set", "bo1_coop_bots", std::to_string(o.bots),
                                  "+set", "bo1_lobbyplayers", std::to_string(std::clamp(o.totalPlayers, 1, maxPlayers)),
                                  "+map", o.map });
    }
    else
    {
        // each local player has a tunnel of its own: player 1 connects to the first, the game brings the others in
        // through theirs once player 1 is in (bo1_tunnelports)
        std::string ports;
        for (int i = 0; i < 4; ++i)
            ports += (i ? "|" : "") + std::to_string(o.proxyPorts[i]);
        args.insert(args.end(), { "+set", "net_port", "3090", "+set", "bo1_launcherconnect", "1", "+set",
                                  "bo1_tunnelports", ports, "+connect", "127.0.0.1:" + std::to_string(o.proxyPort) });
    }
    if (StartGame(args))
        SetStatus(o.host ? std::string("Starting ") + MapLabel(o.map) + "..." : "Joining the match...");
    else
        net::GameExited();
}

// ---------------------------------------------------------------------------------------------------------------------
// drawing helpers
ImVec2 g_contentMin, g_contentMax;

// a settings-style row: label left, value right. Returns true if it was activated (A / Enter / click).
// an expanding section (Game Modifiers, Advanced Graphics): its rows slide down from the header row when it opens
// (and back up when it closes), indented a little. ExpandBegin returns whether to draw the rows (also while closing);
// ExpandEnd after them.
struct ExpandState
{
    bool open = false;
    Uint64 changed = 0;
    float height = 0.0f; // the rows' full height, from the last frame they were drawn
    float shown = 0.0f;  // 0..1 this frame
    float y0 = 0.0f;
};
std::map<std::string, ExpandState> g_expand;

bool ExpandBegin(const char *id, bool open)
{
    ExpandState &e = g_expand[id];
    const Uint64 now = SDL_GetTicks();
    if (open != e.open)
    {
        e.open = open;
        e.changed = now;
    }
    const float t = std::clamp((float)(now - e.changed) / 180.0f, 0.0f, 1.0f);
    const float eased = 1.0f - (1.0f - t) * (1.0f - t) * (1.0f - t);
    e.shown = e.changed == 0 ? (open ? 1.0f : 0.0f) : open ? eased : 1.0f - eased;
    if (e.shown <= 0.0f)
        return false;
    if (e.shown < 1.0f)
        g_animating = true;
    e.y0 = ImGui::GetCursorScreenPos().y;
    const ImVec2 wmin = ImGui::GetWindowPos();
    const float visible = e.height > 0.0f ? e.height * e.shown : 0.0f;
    ImGui::PushClipRect(ImVec2(wmin.x, e.y0), ImVec2(wmin.x + ImGui::GetWindowWidth(), e.y0 + (e.shown < 1.0f ? visible : 100000.0f)), true);
    ImGui::Indent(22.0f * g_scale);
    return true;
}

void ExpandEnd(const char *id)
{
    ExpandState &e = g_expand[id];
    ImGui::Unindent(22.0f * g_scale);
    ImGui::PopClipRect();
    const ImVec2 cur = ImGui::GetCursorScreenPos();
    e.height = cur.y - e.y0;
    if (e.shown < 1.0f)
    {
        // what follows moves with the edge: the cursor goes back up, then an empty item (ImGui wants one after a
        // cursor move; its spacing is taken off first so it lands exactly at the edge)
        const float spacing = ImGui::GetStyle().ItemSpacing.y;
        ImGui::SetCursorScreenPos(ImVec2(cur.x, e.y0 + e.height * e.shown - spacing));
        ImGui::Dummy(ImVec2(0.0f, 0.0f));
    }
}

bool Row(int index, const char *label, const char *value, bool enabled = true, const char *help = nullptr)
{
    ImGui::PushID(index);
    const float h = 34.0f * g_scale;
    const float w = ImGui::GetContentRegionAvail().x;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton("row", ImVec2(w, h));
    const bool hovered = ImGui::IsItemHovered();
    if (hovered && ImGui::GetIO().MouseDelta.x * ImGui::GetIO().MouseDelta.x + ImGui::GetIO().MouseDelta.y * ImGui::GetIO().MouseDelta.y > 0)
    {
        g_rowSel = index;
        g_inContent = true;
    }
    const bool selected = g_inContent && g_rowSel == index;
    ImDrawList *dl = ImGui::GetWindowDrawList();
    if (selected)
    {
        dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), kSelBg);
        dl->AddRectFilled(p, ImVec2(p.x + 3.0f * g_scale, p.y + h), kBorder);
        if (g_navScrollToSel)
            ImGui::SetScrollHereY(0.5f);
    }
    else if (hovered)
        dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), kHoverBg);
    const float fs = ImGui::GetFontSize();
    const float ty = p.y + (h - fs) * 0.5f;
    dl->AddText(ImVec2(p.x + 14.0f * g_scale, ty), ImGui::GetColorU32(enabled ? kText : kDim), label);
    if (value && *value)
    {
        // "Show  [>]" / "Hide  [v]": an expanding row, drawn with a solid triangle after the word; On / Off (two states)
        // has no left / right arrows; any other value, selected, has solid triangles either side
        std::string v = value;
        int expander = 0; // 1 closed (right), 2 open (down)
        for (const char *suffix : { "  [>]", "  [v]" })
            if (v.size() > 5 && v.compare(v.size() - 5, 5, suffix) == 0)
            {
                expander = suffix[3] == '>' ? 1 : 2;
                v.erase(v.size() - 5);
            }
        const bool twoState = expander || v == "On" || v == "Off";
        const bool arrows = selected && enabled && !twoState;
        const float tri = fs * 0.42f;          // a triangle's size
        const float gap = 10.0f * g_scale;     // between a triangle and the value
        const float extra = arrows ? 2.0f * (tri + gap) : expander ? tri + gap : 0.0f;
        // a narrow row: shorten the value rather than draw it over the label
        const float room = w - ImGui::CalcTextSize(label).x - 48.0f * g_scale - extra;
        if (ImGui::CalcTextSize(v.c_str()).x > room)
        {
            while (v.size() > 4 && ImGui::CalcTextSize((v + "...").c_str()).x > room)
                v.pop_back();
            v += "...";
        }
        const ImVec2 sz = ImGui::CalcTextSize(v.c_str());
        const ImU32 col = ImGui::GetColorU32(selected ? kGold : kText);
        const float right = p.x + w - 14.0f * g_scale;
        const float cy = p.y + h * 0.5f;
        float x = right - sz.x;
        if (arrows)
        {
            // right arrow at the far right, the value, then the left arrow
            dl->AddTriangleFilled(ImVec2(right - tri, cy - tri * 0.62f), ImVec2(right, cy), ImVec2(right - tri, cy + tri * 0.62f), col);
            x = right - tri - gap - sz.x;
            const float lx = x - gap;
            dl->AddTriangleFilled(ImVec2(lx, cy - tri * 0.62f), ImVec2(lx - tri, cy), ImVec2(lx, cy + tri * 0.62f), col);
        }
        else if (expander)
        {
            // the word, then a solid triangle: right while closed, down while open
            const float cx = right - tri * 0.5f;
            if (expander == 1)
                dl->AddTriangleFilled(ImVec2(cx - tri * 0.4f, cy - tri * 0.62f), ImVec2(cx + tri * 0.5f, cy),
                                      ImVec2(cx - tri * 0.4f, cy + tri * 0.62f), ImGui::GetColorU32(kGold));
            else
                dl->AddTriangleFilled(ImVec2(cx - tri * 0.62f, cy - tri * 0.4f), ImVec2(cx + tri * 0.62f, cy - tri * 0.4f),
                                      ImVec2(cx, cy + tri * 0.5f), ImGui::GetColorU32(kGold));
            x = right - tri - gap - sz.x;
        }
        dl->AddText(ImVec2(x, ty), col, v.c_str());
    }
    if (selected && help)
        g_status = help, g_statusUntil = SDL_GetTicks() + 50;
    ImGui::PopID();
    const bool activated = enabled && (clicked || (selected && g_act.accept));
    if (clicked)
        g_rowSel = index, g_inContent = true;
    return activated;
}

// a full-width button row
bool ButtonRow(int index, const char *label, bool enabled = true)
{
    return Row(index, label, nullptr, enabled);
}

// shared by the custom rows: the hit area, hover / mouse selection and the selected look. Returns activated.
bool RowFrame(int index, float h, bool enabled, ImVec2 &p, float &w, bool &selected)
{
    w = ImGui::GetContentRegionAvail().x;
    p = ImGui::GetCursorScreenPos();
    if (index < 0)
    {
        ImGui::Dummy(ImVec2(w, h));
        selected = false;
        return false;
    }
    ImGui::PushID(index);
    const bool clicked = ImGui::InvisibleButton("row", ImVec2(w, h));
    ImGui::PopID();
    const bool hovered = ImGui::IsItemHovered();
    const ImGuiIO &io = ImGui::GetIO();
    if (index >= 0 && hovered && io.MouseDelta.x * io.MouseDelta.x + io.MouseDelta.y * io.MouseDelta.y > 0)
    {
        g_rowSel = index;
        g_inContent = true;
    }
    selected = index >= 0 && g_inContent && g_rowSel == index;
    ImDrawList *dl = ImGui::GetWindowDrawList();
    if (selected)
    {
        dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), kSelBg);
        dl->AddRectFilled(p, ImVec2(p.x + 3.0f * g_scale, p.y + h), kBorder);
        if (g_navScrollToSel)
            ImGui::SetScrollHereY(0.5f);
    }
    else if (hovered && index >= 0)
        dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), kHoverBg);
    if (clicked && index >= 0)
        g_rowSel = index, g_inContent = true;
    return index >= 0 && enabled && (clicked || (selected && g_act.accept));
}

// the main action of a screen: larger, bold yellow
bool BigRow(int index, const char *label, const char *note, bool enabled)
{
    ImVec2 p;
    float w;
    bool selected;
    const float h = (kCompact ? 66.0f : 48.0f) * g_scale;
    const bool activated = RowFrame(index, h, enabled, p, w, selected);
    ImDrawList *dl = ImGui::GetWindowDrawList();
    const float fs = ImGui::GetStyle().FontSizeBase * (kCompact ? 2.0f : 1.45f) * g_scale;
    const ImU32 col = !enabled ? IM_COL32(150, 120, 60, 160) : selected ? IM_COL32(255, 222, 60, 255) : ImGui::GetColorU32(kGold);
    const float ty = p.y + (h - fs) * 0.5f;
    dl->AddText(g_fontHead, fs, ImVec2(p.x + 14.0f * g_scale + 1.0f, ty), col, label); // drawn twice: heavier
    dl->AddText(g_fontHead, fs, ImVec2(p.x + 14.0f * g_scale, ty), col, label);
    if (note && *note)
    {
        const ImVec2 sz = ImGui::CalcTextSize(note);
        dl->AddText(ImVec2(p.x + w - sz.x - 14.0f * g_scale, p.y + (h - sz.y) * 0.5f), ImGui::GetColorU32(kDim), note);
    }
    return activated;
}

// a speaker: lit with sound waves while talking, grey and struck through when muted
void DrawSpeaker(ImDrawList *dl, ImVec2 c, float s, bool talking, bool muted)
{
    const ImU32 col = muted ? IM_COL32(150, 140, 140, 220) : talking ? IM_COL32(110, 235, 120, 255) : IM_COL32(200, 200, 200, 120);
    dl->AddRectFilled(ImVec2(c.x - s * 0.5f, c.y - s * 0.22f), ImVec2(c.x - s * 0.18f, c.y + s * 0.22f), col);
    dl->AddTriangleFilled(ImVec2(c.x - s * 0.22f, c.y - s * 0.22f), ImVec2(c.x + s * 0.12f, c.y - s * 0.5f),
                          ImVec2(c.x + s * 0.12f, c.y + s * 0.5f), col);
    dl->AddTriangleFilled(ImVec2(c.x - s * 0.22f, c.y - s * 0.22f), ImVec2(c.x + s * 0.12f, c.y + s * 0.5f),
                          ImVec2(c.x - s * 0.22f, c.y + s * 0.22f), col);
    if (talking && !muted)
    {
        // waves pulse while the player speaks
        const float t = (float)(SDL_GetTicks() % 600) / 600.0f;
        for (int k = 0; k < 2; ++k)
        {
            const float r = s * (0.38f + 0.22f * k);
            const int alpha = (int)(255 * (k == 0 ? 1.0f : 0.55f + 0.45f * t));
            dl->PathArcTo(ImVec2(c.x + s * 0.12f, c.y), r, -0.9f, 0.9f, 10);
            dl->PathStroke(IM_COL32(110, 235, 120, alpha), 0, 2.0f * g_scale);
        }
    }
    if (muted)
        dl->AddLine(ImVec2(c.x - s * 0.55f, c.y + s * 0.55f), ImVec2(c.x + s * 0.55f, c.y - s * 0.55f),
                    IM_COL32(230, 60, 50, 255), 2.5f * g_scale);
}

// a map's loading-screen picture with its name over it, framed (the lobby / play screens, bottom left)
void DrawMapPicture(ImVec2 p0, ImVec2 p1, const std::string &map)
{
    ImDrawList *dl = ImGui::GetWindowDrawList();
    const float round = 8.0f * g_scale;
    const float picH = p1.y - p0.y;
    if (picH < 40.0f * g_scale)
        return; // no room (a short screen)
    if (SDL_Texture *tex = mapimage::Get(g_renderer, map))
    {
        // fill the frame without stretching: crop the picture's middle to the frame's shape
        float tw = 1.0f, th = 1.0f;
        SDL_GetTextureSize(tex, &tw, &th);
        ImVec2 uv0(0, 0), uv1(1, 1);
        const float frameAspect = (p1.x - p0.x) / std::max(1.0f, picH), picAspect = tw / std::max(1.0f, th);
        if (frameAspect > picAspect)
        {
            const float v = picAspect / frameAspect;
            uv0.y = (1.0f - v) * 0.5f;
            uv1.y = uv0.y + v;
        }
        else
        {
            const float u = frameAspect / picAspect;
            uv0.x = (1.0f - u) * 0.5f;
            uv1.x = uv0.x + u;
        }
        dl->AddImageRounded(ImTextureRef((ImTextureID)(intptr_t)tex), p0, p1, uv0, uv1, IM_COL32_WHITE, round);
    }
    else
        dl->AddRectFilledMultiColor(p0, p1, IM_COL32(40, 14, 16, 255), IM_COL32(40, 14, 16, 255),
                                    IM_COL32(14, 5, 6, 255), IM_COL32(14, 5, 6, 255));
    // darken the bottom for the caption
    dl->AddRectFilledMultiColor(ImVec2(p0.x, p1.y - picH * 0.4f), p1, IM_COL32(0, 0, 0, 0), IM_COL32(0, 0, 0, 0),
                                IM_COL32(0, 0, 0, 200), IM_COL32(0, 0, 0, 200));
    dl->AddRect(p0, p1, kBorder, round, 0, 2.0f * g_scale);
    std::string name = MapLabel(map);
    for (char &c : name)
        c = (char)toupper((unsigned char)c);
    const float big = ImGui::GetStyle().FontSizeBase * 1.7f * g_scale;
    const float subSize = ImGui::GetStyle().FontSizeBase * 1.05f * g_scale;
    const ImVec2 nameSz = g_fontHead->CalcTextSizeA(big, FLT_MAX, 0.0f, name.c_str());
    const ImVec2 subSz = g_fontHead->CalcTextSizeA(subSize, FLT_MAX, 0.0f, "ZOMBIES");
    const float pad = 14.0f * g_scale;
    const ImVec2 np(p1.x - pad - nameSz.x, p1.y - pad - subSz.y - nameSz.y);
    dl->AddText(g_fontHead, big, ImVec2(np.x + 2, np.y + 2), IM_COL32(0, 0, 0, 200), name.c_str());
    dl->AddText(g_fontHead, big, np, IM_COL32(255, 255, 255, 255), name.c_str());
    dl->AddText(g_fontHead, subSize, ImVec2(p1.x - pad - subSz.x, p1.y - pad - subSz.y), ImGui::GetColorU32(kGold),
                "ZOMBIES");
}

// one player in the lobby list, like the game's: a red / green ready light, the name, a speaker while they talk
// light: -1 from the member (ready / host), 0 none, 1 green, 2 red, 3 grey; right: replaces the host / ping text
bool PlayerRow(int index, const net::Member &m, int slot, int light = -1, const char *right = nullptr,
               bool selectable = true)
{
    ImVec2 p;
    float w;
    bool selected;
    const float h = 38.0f * g_scale;
    const bool activated = RowFrame(index, h, index >= 0 && !m.you && selectable, p, w, selected);
    ImDrawList *dl = ImGui::GetWindowDrawList();
    if (!selected)
        dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h),
                          m.you ? IM_COL32(199, 153, 46, 40) : slot % 2 ? IM_COL32(255, 255, 255, 14) : IM_COL32(255, 255, 255, 26));
    const float cy = p.y + h * 0.5f;
    const float rad = 9.0f * g_scale;
    const ImVec2 dot(p.x + 22.0f * g_scale, cy);
    if (light < 0)
        light = m.ready || m.host ? 1 : 2;
    if (light)
    {
        const ImU32 fill = light == 1 ? IM_COL32(60, 200, 85, 255) : light == 2 ? IM_COL32(205, 40, 36, 255) : IM_COL32(90, 80, 80, 255);
        dl->AddCircleFilled(dot, rad + 2.0f * g_scale, IM_COL32(20, 6, 6, 255));
        dl->AddCircleFilled(dot, rad, fill);
        dl->AddCircleFilled(ImVec2(dot.x - rad * 0.3f, dot.y - rad * 0.35f), rad * 0.35f, IM_COL32(255, 255, 255, 70));
    }
    const float fs = ImGui::GetStyle().FontSizeBase * 1.1f * g_scale;
    float x = p.x + 44.0f * g_scale;
    const ImU32 nameCol = index < 0 ? ImGui::GetColorU32(kDim) : ImGui::GetColorU32(kText);
    dl->AddText(g_fontBody, fs, ImVec2(x, cy - fs * 0.5f), nameCol, m.name.c_str());
    x += g_fontBody->CalcTextSizeA(fs, FLT_MAX, 0.0f, m.name.c_str()).x + 10.0f * g_scale;
    if (m.localPlayers > 1)
    {
        const std::string extra = "+" + std::to_string(m.localPlayers - 1);
        dl->AddText(ImVec2(x, cy - ImGui::GetFontSize() * 0.5f), ImGui::GetColorU32(kDim), extra.c_str());
        x += ImGui::CalcTextSize(extra.c_str()).x + 10.0f * g_scale;
    }
    if (m.talking || m.muted)
        DrawSpeaker(dl, ImVec2(x + 10.0f * g_scale, cy), 18.0f * g_scale, m.talking, m.muted);
    // right: host tag or ping
    std::string rt = m.host ? "HOST" : (m.pingMs >= 0 && !m.you) ? std::to_string(m.pingMs) + " ms" : "";
    if (m.you)
        rt = m.host ? "HOST  (you)" : "(you)";
    if (right)
        rt = right;
    else if (m.waw)
    {
        // the lobby's World at War weapons: this player's copy
        const char *tag = m.waw == 'o' ? "WaW" : m.waw == 'c' ? "WaW: converts" : m.waw == 'n' ? "no WaW"
                        : m.waw == 'd' ? "WaW differs" : "WaW: old launcher";
        rt = rt.empty() ? tag : std::string(tag) + "   " + rt;
    }
    if (!rt.empty())
    {
        const ImVec2 sz = ImGui::CalcTextSize(rt.c_str());
        dl->AddText(ImVec2(p.x + w - sz.x - 14.0f * g_scale, cy - sz.y * 0.5f),
                    ImGui::GetColorU32(m.host && !right ? kGold : kDim), rt.c_str());
    }
    ImGui::Dummy(ImVec2(0, 3.0f * g_scale)); // a gap between the bars
    return activated;
}

void SectionTitle(const char *title)
{
    ImGui::Dummy(ImVec2(0, 6.0f * g_scale));
    ImGui::PushFont(g_fontHead, 0.0f);
    ImGui::TextColored(kGoldDim, "%s", title);
    ImGui::PopFont();
}

// draws one setting row and handles left / right / A for it
void SettingRow(int index, const Setting &s)
{
    const std::string val = ValueLabel(s);
    const bool selected = g_inContent && g_rowSel == index;
    if (Row(index, s.label, val.c_str(), true, s.help))
    {
        if (s.kind == Kind::Combo)
            OpenSettingDropdown(s);
        else if (s.kind == Kind::Toggle)
            StepSetting(s, 1);
    }
    if (selected && !g_list.open && !g_kbd.open && !g_confirm.open)
    {
        if (g_act.left)
            StepSetting(s, -1);
        if (g_act.right)
            StepSetting(s, 1);
    }
    // mouse: slider drag on the value side
    if (s.kind == Kind::Slider && ImGui::IsItemHovered() && ImGui::IsMouseDown(0))
    {
        const ImVec2 mn = ImGui::GetItemRectMin(), mx = ImGui::GetItemRectMax();
        const float x0 = mn.x + (mx.x - mn.x) * 0.55f;
        if (ImGui::GetIO().MousePos.x > x0)
        {
            const float t = std::clamp((ImGui::GetIO().MousePos.x - x0) / (mx.x - x0 - 14.0f * g_scale), 0.0f, 1.0f);
            float f = s.minV + t * (s.maxV - s.minV);
            f = std::round(f / s.step) * s.step;
            char buf[32];
            snprintf(buf, sizeof(buf), "%g", f);
            if (g_store.Get(s.key) != buf)
                ChangeSetting(s, buf);
        }
    }
    if (s.kind == Kind::Slider)
    {
        // slider bar under the value
        const ImVec2 mn = ImGui::GetItemRectMin(), mx = ImGui::GetItemRectMax();
        const float t = std::clamp(((float)atof(g_store.Get(s.key).c_str()) - s.minV) / (s.maxV - s.minV), 0.0f, 1.0f);
        const float x0 = mn.x + (mx.x - mn.x) * 0.55f, x1 = mx.x - 14.0f * g_scale;
        const float y = mx.y - 6.0f * g_scale;
        ImDrawList *dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(ImVec2(x0, y), ImVec2(x1, y + 2.0f * g_scale), IM_COL32(255, 255, 255, 30));
        dl->AddRectFilled(ImVec2(x0, y), ImVec2(x0 + (x1 - x0) * t, y + 2.0f * g_scale), kBorder);
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// screens
void DrawPlay()
{
    int r = 0;
    ImGui::PushFont(g_fontHead, ImGui::GetStyle().FontSizeBase * 1.6f);
    ImGui::TextColored(kGold, "SOLO / SPLITSCREEN");
    ImGui::PopFont();
    ImGui::TextColored(kDim, "Up to 4 players on this computer: press START on another controller to join.");
    ImGui::Dummy(ImVec2(0, 4.0f * g_scale));

    // the lobby's layout: what to set on the left with the map's picture under it, the players top right
    const ImVec2 area = ImGui::GetCursorScreenPos();
    const float areaW = ImGui::GetContentRegionAvail().x;
    const float areaH = std::max(240.0f * g_scale, ImGui::GetContentRegionAvail().y - 24.0f * g_scale);
    const float gap = 28.0f * g_scale;
    const float leftW = std::floor(areaW * 0.42f);
    const float rightW = areaW - leftW - gap;
    const float startH = (kCompact ? 72.0f : 52.0f) * g_scale;
    // the map picture gives way on a short screen: the rows above it (Map, Bots, Game Modifiers) keep their room
    const float picH = std::max(0.0f, std::min({ leftW * 9.0f / 16.0f, areaH * 0.44f, areaH - startH - 18.0f * g_scale - 132.0f * g_scale }));
    const float actionsH = std::max(80.0f * g_scale, areaH - picH - startH - 18.0f * g_scale);
    const ImGuiWindowFlags childFlags = ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoScrollbar;

    ImGui::BeginChild("playActions", ImVec2(leftW, actionsH), 0, ImGuiWindowFlags_NoNav);
    {
        const MapInfo &m = g_maps[g_mapIdx];
        const std::string v = std::string(m.label) + (m.installed ? "" : "  (not installed)");
        const bool sel = g_inContent && g_rowSel == r;
        if (Row(r, "Map", v.c_str()))
        {
            g_list.open = true;
            g_list.title = "Map";
            g_list.items.clear();
            for (const MapInfo &mm : g_maps)
                g_list.items.push_back(std::string(mm.label) + (mm.installed ? "" : "  (not installed)"));
            g_list.sel = g_mapIdx;
            g_list.onPick = [](int i) {
                g_mapIdx = i;
                g_store.SetGlobal("_lastmap", MapKey(g_maps[i]));
                g_store.Save();
            };
        }
        if (sel && (g_act.left || g_act.right))
        {
            for (int t = 0; t < kMapCount; ++t)
            {
                g_mapIdx = (g_mapIdx + (g_act.right ? 1 : -1) + kMapCount) % kMapCount;
                if (g_maps[g_mapIdx].installed)
                    break;
            }
            g_store.SetGlobal("_lastmap", MapKey(g_maps[g_mapIdx]));
            g_store.Save();
        }
        ++r;
    }
    {
        const int players = JoinedCount();
        const int maxBots = std::max(0, MaxPlayers() - players);
        g_bots = std::clamp(g_bots, 0, maxBots);
        const std::string v = std::to_string(g_bots);
        const bool sel = g_inContent && g_rowSel == r;
        if (Row(r, "Co-op Bots", v.c_str(), maxBots > 0) || (sel && g_act.right))
            g_bots = g_bots >= maxBots ? 0 : g_bots + 1;
        else if (sel && g_act.left)
            g_bots = g_bots <= 0 ? maxBots : g_bots - 1;
        ++r;
    }
    {
        const bool sel = g_inContent && g_rowSel == r;
        if (Row(r, "Game Modifiers", "Open  [>]", true,
                "Match rules and power-up modifiers (Max Players, Perk Limit, Power-Ups, Team Health).") ||
            (sel && g_act.right))
            OpenModifiers(false);
        ++r;
    }
    ImGui::EndChild();

    ImGui::SetCursorScreenPos(ImVec2(area.x, area.y + actionsH + 4.0f * g_scale));
    ImGui::BeginChild("playStart", ImVec2(leftW, startH), 0, childFlags);
    if (BigRow(r++, "START MATCH", g_maps[g_mapIdx].installed ? "" : "map not installed", true))
        StartMatch();
    ImGui::EndChild();

    DrawMapPicture(ImVec2(area.x, area.y + areaH - picH), ImVec2(area.x + leftW, area.y + areaH), g_maps[g_mapIdx].ff);

    ImGui::SetCursorScreenPos(ImVec2(area.x + leftW + gap, area.y));
    ImGui::BeginChild("playPlayers", ImVec2(rightW, areaH), 0, childFlags);
    ImGui::PushFont(g_fontHead, 0.0f);
    ImGui::TextColored(kText, "PLAYERS");
    ImGui::PopFont();
    ImGui::TextColored(kDim, "Select a player to choose their profile.");
    ImGui::Dummy(ImVec2(0, 2.0f * g_scale));
    int shown = 0;
    for (int slot = 0; slot < 4; ++slot)
    {
        net::Member m;
        std::string device;
        int light = 1;
        bool selectable = true;
        if (slot == 0)
        {
            m.name = g_store.Active().name;
            m.you = true;
            const PadState *p = FindPad(g_lastPad);
            device = p ? SDL_GetGamepadName(p->pad) : "Keyboard & Mouse";
            selectable = false;
        }
        else if (g_joined[slot])
        {
            const int pi = g_slotProfile[slot];
            m.name = pi >= 0 && pi < (int)g_store.profiles.size() ? g_store.profiles[pi].name : "Player " + std::to_string(slot + 1);
            const PadState *p = FindPad(g_joined[slot]);
            device = p ? SDL_GetGamepadName(p->pad) : "Controller";
        }
        else if (slot == JoinedCount())
        {
            m.name = "Press START to join";
            light = 3;
            selectable = false;
        }
        else
            continue;
        if (PlayerRow(selectable ? r : -1, m, shown++, light, device.c_str(), selectable) && slot > 0)
        {
            // pick this player's profile (name)
            const int s = slot;
            g_list.open = true;
            g_list.title = "Profile for player " + std::to_string(slot + 1);
            g_list.items.clear();
            g_list.items.push_back("Guest");
            for (const Profile &p : g_store.profiles)
                g_list.items.push_back(p.name);
            g_list.sel = g_slotProfile[slot] + 1;
            g_list.onPick = [s](int i) { g_slotProfile[s] = i - 1; };
        }
        if (selectable)
            ++r;
    }
    for (int b = 0; b < g_bots; ++b)
    {
        net::Member bot;
        bot.name = "Bot " + std::to_string(b + 1);
        PlayerRow(-1, bot, shown++, 1, "Bot", false);
    }
    {
        char count[32];
        snprintf(count, sizeof(count), "%d/%d PLAYERS", JoinedCount() + g_bots, MaxPlayers());
        const float fs = ImGui::GetStyle().FontSizeBase * 2.3f * g_scale;
        const ImVec2 sz = g_fontHead->CalcTextSizeA(fs, FLT_MAX, 0.0f, count);
        const ImVec2 wp = ImGui::GetWindowPos(), ws = ImGui::GetWindowSize();
        ImGui::GetWindowDrawList()->AddText(g_fontHead, fs, ImVec2(wp.x + ws.x - sz.x - 6.0f * g_scale, wp.y + ws.y - sz.y),
                                            IM_COL32(255, 255, 255, 60), count);
    }
    ImGui::EndChild();
    g_rowCount = r;
}

const char *MapLabel(const std::string &ff)
{
    for (const MapInfo &m : g_maps)
        if (ff == m.ff)
            return m.label;
    return ff.c_str();
}

std::string BrokerText()
{
    std::string b = g_store.GetGlobal("_broker", "");
    if (b.empty())
        if (const char *h = getenv("BO1Z_BROKER_HOST"))
        {
            b = h;
            if (const char *p = getenv("BO1Z_BROKER_PORT"))
                b += std::string(":") + p;
        }
    return b;
}

std::string PttLabel()
{
    const Setting *s = FindSetting("_pttbutton");
    const int i = s ? ComboIndex(*s, g_store.Get("_pttbutton")) : -1;
    return s && i >= 0 ? s->labels[i] : "View / Back";
}

Uint64 g_lastLanScan;

void DrawLobby()
{
    int r = 0;
    const net::View v = net::GetView();
    const bool inLobby = v.phase == net::Phase::Lobby || v.phase == net::Phase::Starting || v.phase == net::Phase::InGame;
    if (!inLobby && v.phase != net::Phase::Connecting)
    {
        SectionTitle("ONLINE / LAN LOBBY");
        if (v.phase == net::Phase::Failed && !v.error.empty())
        {
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.35f, 1.0f), "%s", v.error.c_str());
            ImGui::PopTextWrapPos();
            ImGui::Dummy(ImVec2(0, 4.0f * g_scale));
        }
        if (ButtonRow(r++, "Host Online Lobby (Room Code)"))
            net::HostLobby(true, g_maps[g_mapIdx].ff, g_bots);
        if (ButtonRow(r++, "Host LAN Lobby"))
            net::HostLobby(false, g_maps[g_mapIdx].ff, g_bots);
        if (ButtonRow(r++, "Join with Room Code or IP"))
        {
            // a code on the clipboard (a friend pasted it into a message) is filled in
            std::string initial;
            if (char *clip = SDL_GetClipboardText())
            {
                sockaddr_in a{};
                uint32_t key = 0;
                const std::string c = clip;
                SDL_free(clip);
                if (c.size() < 40 && (bo1l::nat::DecodeCode(c, &a, &key) || bo1l::nat::NormalizeCode(c).size() == 6))
                    initial = bo1l::nat::NormalizeCode(c);
            }
            OpenKeyboard("Room code or Host IP:port", initial, [](const std::string &t) { net::JoinByCode(t); }, 2, 32);
        }
        {
            const std::string b = BrokerText();
            if (Row(r++, "Room-Code Server (optional)", b.empty() ? "None (direct)" : b.c_str(), true,
                    "Not needed: the launcher opens a port on your router and the room code is your address. "
                    "A rendezvous server (rendezvous.py, host:port) gives short codes and relays players whose "
                    "routers cannot open a port."))
                OpenKeyboard("Room-code server (host:port)", b, [](const std::string &t) {
                    g_store.SetGlobal("_broker", t);
                    g_store.Save();
                    net::SetBroker(t);
                }, 2, 64);
        }
        SectionTitle("LAN GAMES");
        if (SDL_GetTicks() - g_lastLanScan > 2000)
        {
            g_lastLanScan = SDL_GetTicks();
            net::ScanLan();
        }
        if (v.lan.empty())
            ImGui::TextColored(kDim, "Looking for lobbies on your network...");
        for (const net::LanHost &h : v.lan)
        {
            const std::string label = h.name + "   " + MapLabel(h.map);
            const std::string val = std::to_string(h.players) + " / " + std::to_string(h.maxPlayers);
            if (Row(r++, label.c_str(), val.c_str()))
                net::JoinLan(h.address);
        }
        g_rowCount = r;
        return;
    }
    if (v.phase == net::Phase::Connecting)
    {
        SectionTitle("JOINING");
        ImGui::TextColored(kText, "Connecting to %s ...", v.online ? v.code.c_str() : "the LAN host");
        ImGui::Dummy(ImVec2(0, 6.0f * g_scale));
        if (ButtonRow(r++, "Cancel"))
            net::Leave();
        g_rowCount = r;
        return;
    }

    // in a lobby: laid out like the original game's lobby -- what you can do on the left with the map's picture
    // under it, the players (ready lights, who is talking) top right
    {
        ImGui::PushFont(g_fontHead, ImGui::GetStyle().FontSizeBase * 1.6f);
        // the code holds the host's internet address: "Hide Room Code" (for streaming) masks it on screen
        const bool hide = g_store.GetGlobal("_hidecode", "0") == "1";
        std::string shown = v.code.empty() ? "..." : v.code;
        if (hide && !v.code.empty())
            for (char &c : shown)
                if (c != '-')
                    c = '*';
        if (v.online)
            ImGui::TextColored(kGold, "ROOM CODE  %s", shown.c_str());
        else
            ImGui::TextColored(kGold, "LAN LOBBY");
        ImGui::PopFont();
        if (v.isHost && !v.localCode.empty() && !hide)
            ImGui::TextColored(kDim, "Campus / LAN Code: %s   (%s)", v.localCode.c_str(), v.localAddr.c_str());
        else if (v.isHost && !v.localAddr.empty() && !hide)
            ImGui::TextColored(kDim, "Local / Campus IP: %s", v.localAddr.c_str());
        if (v.isHost && !v.hostStatus.empty())
        {
            ImGui::PushTextWrapPos(ImGui::GetContentRegionAvail().x + ImGui::GetCursorPosX());
            ImGui::TextColored(v.hostWarn ? ImVec4(1.0f, 0.65f, 0.3f, 1.0f) : kDim, "%s", v.hostStatus.c_str());
            ImGui::PopTextWrapPos();
        }
        ImGui::Dummy(ImVec2(0, 4.0f * g_scale));
    }
    const bool host = v.isHost;
    const bool lobbyPhase = v.phase == net::Phase::Lobby;
    int notReady = 0;
    for (const net::Member &m : v.members)
        if (!m.host && !m.ready)
            ++notReady;

    const ImVec2 area = ImGui::GetCursorScreenPos();
    const float areaW = ImGui::GetContentRegionAvail().x;
    const float areaH = std::max(240.0f * g_scale, ImGui::GetContentRegionAvail().y - 24.0f * g_scale);
    const float gap = 28.0f * g_scale;
    const float leftW = std::floor(areaW * 0.42f);
    const float rightW = areaW - leftW - gap;
    const float startH = (kCompact ? 72.0f : 52.0f) * g_scale;
    // the map picture gives way on a short screen: the lobby's rows keep their room
    const float picW = leftW,
                picH = std::max(0.0f, std::min({ leftW * 9.0f / 16.0f, areaH * 0.44f, areaH - startH - 18.0f * g_scale - 132.0f * g_scale }));
    const float actionsH = std::max(80.0f * g_scale, areaH - picH - startH - 18.0f * g_scale);
    const ImGuiWindowFlags childFlags = ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoScrollbar;

    // ---- left: what can be done
    ImGui::BeginChild("lobbyActions", ImVec2(leftW, actionsH), 0, ImGuiWindowFlags_NoNav);
    {
        const bool sel = g_inContent && g_rowSel == r;
        if (Row(r, "Map", MapLabel(v.map), host && lobbyPhase) && host)
        {
            g_list.open = true;
            g_list.title = "Map";
            g_list.items.clear();
            for (const MapInfo &mm : g_maps)
                g_list.items.push_back(std::string(mm.label) + (mm.installed ? "" : "  (not installed)"));
            g_list.sel = g_mapIdx;
            g_list.onPick = [](int i) {
                if (g_maps[i].extra)
                    return; // (the test range is solo only)
                g_mapIdx = i;
                net::SetMap(g_maps[i].ff);
            };
        }
        if (sel && host && lobbyPhase && (g_act.left || g_act.right))
        {
            for (int t = 0; t < kMapCount; ++t)
            {
                g_mapIdx = (g_mapIdx + (g_act.right ? 1 : -1) + kMapCount) % kMapCount;
                if (g_maps[g_mapIdx].installed && !g_maps[g_mapIdx].extra)
                    break;
            }
            net::SetMap(g_maps[g_mapIdx].ff);
        }
        ++r;
    }
    {
        const int maxBots = std::max(0, v.maxPlayers - v.totalPlayers);
        const bool sel = g_inContent && g_rowSel == r;
        const std::string val = std::to_string(v.bots);
        if ((Row(r, "Co-op Bots", val.c_str(), host && lobbyPhase && maxBots > 0) || (sel && g_act.right)) && host)
            net::SetBots(v.bots >= maxBots ? 0 : v.bots + 1);
        else if (sel && g_act.left && host)
            net::SetBots(v.bots <= 0 ? maxBots : v.bots - 1);
        ++r;
    }
    // the host's match size goes to the lobby (it turns away players past it); sent again for each lobby hosted
    static int s_sentMax = 0;
    if (!host)
        s_sentMax = 0;
    else if (MaxPlayers() != s_sentMax)
    {
        s_sentMax = MaxPlayers();
        net::SetMaxPlayers(s_sentMax);
    }
    {
        const bool sel = g_inContent && g_rowSel == r;
        if (Row(r, "Game Modifiers", "Open  [>]", true,
                "Match rules and power-up modifiers (Max Players, Perk Limit, Power-Ups, Team Health).") ||
            (sel && g_act.right))
            OpenModifiers(true);
        ++r;
    }
    {
        // voice
        const std::string mode = g_store.Get("_voicemode");
        std::string ptt = PttLabel();
        if (const size_t colon = ptt.find(": "); colon != std::string::npos)
            ptt = ptt.substr(colon + 2); // "Controller: D-Pad Down" -> "D-Pad Down"
        std::string val = mode == "off" ? "Off" : mode == "open" ? "Open Mic" : "Push to Talk (" + ptt + ")";
        if (!v.hasMic && mode != "off")
            val = "No microphone found";
        if (Row(r++, "Voice Chat", val.c_str()))
        {
            const Setting *s = FindSetting("_voicemode");
            if (s)
                OpenSettingDropdown(*s);
        }
        // the microphone level, under the label
        const ImVec2 mn = ImGui::GetItemRectMin(), mx = ImGui::GetItemRectMax();
        const float x0 = mn.x + 14.0f * g_scale, x1 = mn.x + (mx.x - mn.x) * 0.3f;
        const float lvl = std::clamp(std::sqrt(v.micLevel) * 3.0f, 0.0f, 1.0f);
        const float y = mx.y - 5.0f * g_scale;
        ImDrawList *dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(ImVec2(x0, y), ImVec2(x1, y + 3.0f * g_scale), IM_COL32(255, 255, 255, 25));
        dl->AddRectFilled(ImVec2(x0, y), ImVec2(x0 + (x1 - x0) * lvl, y + 3.0f * g_scale),
                          v.micTalking ? IM_COL32(90, 220, 90, 230) : IM_COL32(150, 150, 150, 160));
    }
    if (v.online && !v.code.empty() && v.code != "OFFLINE")
    {
        if (ButtonRow(r++, "Copy Room Code"))
            SDL_SetClipboardText(v.code.c_str());
        if (ButtonRow(r++, "Copy Discord Invite"))
        {
            // a message to paste in a Discord chat: friends copy the code into Join Lobby
            const std::string msg = std::string("Join my Black Ops Zombies lobby (") + MapLabel(v.map) + ", " +
                                    std::to_string(v.totalPlayers) + "/" + std::to_string(v.maxPlayers) +
                                    " players) in BOZportable: Play Online > Join Lobby, room code `" + v.code + "`";
            SDL_SetClipboardText(msg.c_str());
            SetStatus(discord::Connected() ? "Invite copied. You can also invite from Discord: + in a chat > Invite to join."
                                           : "Invite copied: paste it in a Discord chat.");
        }
        if (kDiscordSupported && !DiscordAppId().empty())
        {
            const bool on = g_store.GetGlobal("_discord", "1") == "1";
            if (Row(r++, "Discord Invites", !on ? "Off" : discord::Connected() ? "On" : "On (Discord not running)", true,
                    "Shows this lobby on your Discord profile, and lets friends ask to join or be invited from Discord "
                    "(+ in a chat > Invite to join). Accepting starts the game and joins the lobby."))
            {
                g_store.SetGlobal("_discord", on ? "0" : "1");
                g_store.Save();
            }
        }
        const bool hide = g_store.GetGlobal("_hidecode", "0") == "1";
        if (Row(r++, "Hide Room Code", hide ? "On" : "Off", true,
                "Masks the code on screen (it contains the host's internet address): for streaming or recording."))
        {
            g_store.SetGlobal("_hidecode", hide ? "0" : "1");
            g_store.Save();
        }
    }
    if (host && lobbyPhase)
    {
        if (Row(r++, "New Players", v.locked ? "Not allowed" : "Allowed", true,
                "Lock the lobby once everyone is in: anyone else who tries the code is turned away."))
            net::SetLocked(!v.locked);
    }
    if (ButtonRow(r++, host ? "Close Lobby" : "Leave Lobby"))
        OpenConfirm(host ? "Close the lobby for everyone?" : "Leave the lobby?", [] { net::Leave(); });
    ImGui::EndChild();

    // anchored Start Match / Ready button so it always stays visible above the map picture
    ImGui::SetCursorScreenPos(ImVec2(area.x, area.y + actionsH + 4.0f * g_scale));
    ImGui::BeginChild("lobbyStart", ImVec2(leftW, startH), 0, childFlags);
    if (host)
    {
        const std::string note = v.wawBlocking ? std::to_string(v.wawBlocking) + " without WaW weapons"
                                 : notReady  ? std::to_string(notReady) + " not ready"
                                             : "";
        if (BigRow(r++, "START MATCH", note.c_str(), lobbyPhase))
        {
            if (!g_maps[g_mapIdx].installed)
                SetStatus("That map is not installed.");
            else
                net::StartMatch();
        }
    }
    else
    {
        bool me = false;
        for (const net::Member &m : v.members)
            if (m.you)
                me = m.ready;
        if (BigRow(r++, me ? "READY" : "READY UP", me ? "select to cancel" : "", lobbyPhase))
            net::SetReady(!me);
    }
    ImGui::EndChild();

    // ---- bottom left: the map's picture with its name, as the game's lobby shows it
    DrawMapPicture(ImVec2(area.x, area.y + areaH - picH), ImVec2(area.x + picW, area.y + areaH), v.map);

    // ---- top right: the players
    ImGui::SetCursorScreenPos(ImVec2(area.x + leftW + gap, area.y));
    ImGui::BeginChild("lobbyPlayers", ImVec2(rightW, areaH), 0, childFlags);
    {
        const char *head = v.phase == net::Phase::Starting ? "The host's game is loading..."
                           : v.phase == net::Phase::InGame ? "Match in progress"
                           : notReady == 1                  ? "Need 1 player to be ready..."
                           : notReady > 1                   ? nullptr
                           : host                           ? "Everyone is ready"
                                                            : "Waiting for the host to start";
        const std::string need = "Need " + std::to_string(notReady) + " players to be ready...";
        ImGui::PushFont(g_fontHead, 0.0f);
        ImGui::TextColored(kText, "%s", head ? head : need.c_str());
        ImGui::PopFont();
        ImGui::TextColored(kDim, "%s", v.transport.c_str());
        if (!v.wawNote.empty())
        {
            ImGui::PushTextWrapPos(ImGui::GetContentRegionAvail().x + ImGui::GetCursorPosX());
            ImGui::TextColored(kGoldDim, "%s", v.wawNote.c_str());
            ImGui::PopTextWrapPos();
        }
        ImGui::Dummy(ImVec2(0, 2.0f * g_scale));
    }
    int shown = 0;
    for (const net::Member &m : v.members)
    {
        if (PlayerRow(r++, m, shown++) && !m.you)
        {
            // what can be done to this player: mute (anyone), remove / block (the host)
            const int id = m.id;
            const bool muted = m.muted;
            g_list.open = true;
            g_list.title = m.name;
            g_list.items = { muted ? "Unmute" : "Mute" };
            if (host && !m.host)
            {
                g_list.items.push_back("Remove from Lobby");
                g_list.items.push_back("Remove and Block");
            }
            g_list.items.push_back("Cancel");
            g_list.sel = 0;
            g_list.onPick = [id, muted, host](int i) {
                if (i == 0)
                    net::SetMuted(id, !muted);
                else if (host && i == 1)
                    net::Kick(id, false);
                else if (host && i == 2)
                    net::Kick(id, true);
            };
        }
    }
    for (int b = 0; b < v.bots; ++b)
    {
        net::Member bot;
        bot.name = "Bot " + std::to_string(b + 1);
        bot.ready = true;
        PlayerRow(-1, bot, shown++);
    }
    ImGui::TextColored(kDim, host ? "Select a player to mute, remove or block them."
                                   : "Select a player to mute or unmute them.");
    {
        // lobby chat (the host passes every line to everyone)
        SectionTitle("CHAT");
        const size_t first = v.chat.size() > 6 ? v.chat.size() - 6 : 0;
        if (v.chat.empty())
            ImGui::TextColored(kDim, "No messages yet.");
        ImGui::PushTextWrapPos(ImGui::GetContentRegionAvail().x + ImGui::GetCursorPosX());
        for (size_t i = first; i < v.chat.size(); ++i)
        {
            const net::ChatLine &l = v.chat[i];
            if (l.system)
                ImGui::TextColored(kDim, "%s", l.text.c_str());
            else
            {
                ImGui::TextColored(l.you ? kGoldDim : kGold, "%s:", l.name.c_str());
                ImGui::SameLine();
                ImGui::TextColored(kText, "%s", l.text.c_str());
            }
        }
        ImGui::PopTextWrapPos();
        if (ButtonRow(r++, "Send a Message..."))
            OpenKeyboard("Message", "", [](const std::string &t) { net::SendChat(t); }, 0, 120);
    }
    {
        // "3/4 PLAYERS", large and faint in the corner
        char count[32];
        snprintf(count, sizeof(count), "%d/%d PLAYERS", v.totalPlayers, v.maxPlayers);
        const float fs = ImGui::GetStyle().FontSizeBase * 2.3f * g_scale;
        const ImVec2 sz = g_fontHead->CalcTextSizeA(fs, FLT_MAX, 0.0f, count);
        const ImVec2 wp = ImGui::GetWindowPos(), ws = ImGui::GetWindowSize();
        ImGui::GetWindowDrawList()->AddText(g_fontHead, fs, ImVec2(wp.x + ws.x - sz.x - 6.0f * g_scale, wp.y + ws.y - sz.y),
                                            IM_COL32(255, 255, 255, 60), count);
    }
    ImGui::EndChild();
    g_rowCount = r;
}

void DrawProfiles()
{
    int r = 0;
    SectionTitle("PROFILE");
    {
        const bool sel = g_inContent && g_rowSel == r;
        if (Row(r, "Active Profile", g_store.Active().name.c_str()))
        {
            g_list.open = true;
            g_list.title = "Profile";
            g_list.items.clear();
            for (const Profile &p : g_store.profiles)
                g_list.items.push_back(p.name);
            g_list.sel = g_store.activeProfile;
            g_list.onPick = [](int i) {
                g_store.activeProfile = i;
                g_store.SetGlobal("_profile", g_store.Active().name);
                g_store.Save();
            };
        }
        if (sel && (g_act.left || g_act.right) && g_store.profiles.size() > 1)
        {
            const int n = (int)g_store.profiles.size();
            g_store.activeProfile = (g_store.activeProfile + (g_act.right ? 1 : -1) + n) % n;
            g_store.SetGlobal("_profile", g_store.Active().name);
            g_store.Save();
        }
        ++r;
    }
    if (ButtonRow(r++, "Rename Profile"))
        OpenKeyboard("Profile name", g_store.Active().name, [](const std::string &t) {
            if (g_store.RenameProfile(g_store.activeProfile, t))
            {
                g_store.SetGlobal("_profile", g_store.Active().name);
                g_store.Save();
            }
            else
                SetStatus("That name is empty or already used.");
        });
    if (ButtonRow(r++, "New Profile"))
        OpenKeyboard("New profile name", "", [](const std::string &t) {
            g_store.activeProfile = g_store.AddProfile(t);
            g_store.SetGlobal("_profile", g_store.Active().name);
            g_store.Save();
            SetStatus("Created profile " + g_store.Active().name);
        });
    if (ButtonRow(r++, "Delete Profile", g_store.profiles.size() > 1))
        OpenConfirm("Delete profile \"" + g_store.Active().name + "\" and its settings?", [] {
            g_store.RemoveProfile(g_store.activeProfile);
            g_store.SetGlobal("_profile", g_store.Active().name);
            g_store.Save();
        });
    SectionTitle("CONTROLS FOR THIS PROFILE");
    ImGui::TextColored(kDim, "Key bindings changed in game are saved to this profile too.");
    for (const Setting &s : Settings())
        if (s.scope == Scope::Profile)
            SettingRow(r++, s);
    g_rowCount = r;
}

// rows that only matter with another setting on: the upscaler's quality and sharpness with an upscaler chosen
bool SettingHidden(const Setting &s)
{
#if defined(__ANDROID__)
    // the app always fills the device's own screen: no window modes, monitors or refresh rates to pick
    if (!strcmp(s.key, "_displaymode") || !strcmp(s.key, "r_monitor") || !strcmp(s.key, "_refresh"))
        return true;
#endif
#if defined(_WIN32)
    // MSAA (an Upscaler choice) draws at full resolution: no upscaler quality, sharpness or render resolution
    const std::string up = g_store.Get("r_vk_upscale");
    const bool msaa = up.rfind("msaa", 0) == 0;
    if (!strcmp(s.key, "_upscalequality") || !strcmp(s.key, "r_vk_sharpness"))
        return up == "off" || up.empty() || msaa;
    if (!strcmp(s.key, "r_renderScale"))
        return msaa;
#endif
    return false;
}

const char *const kSettingsTabs[] = { "Graphics", "Display", "Audio", "Controls", "VR" };
#if defined(BO1Z_HAS_OPENXR)
constexpr int kSettingsTabCount = 5;
#else
constexpr int kSettingsTabCount = 4; // (no VR tab: this build has no headset support; OpenXR is in the Linux builds)
#endif

// Settings > Display: a desktop shortcut with BOZportable's icon or one made from one of the game's Zombies pictures
// (launcher_shortcut.cpp); the chosen picture is previewed beside the rows (read in the background)
void ShortcutRows(int &r)
{
    static int s_icon = 0;
    static int s_previewIcon = -1;
    static SDL_Texture *s_preview = nullptr;
    static int s_previewGen = 0;
    if (s_previewGen != g_rendererGen)
    {
        s_previewGen = g_rendererGen; // the old renderer took its textures with it
        s_preview = nullptr;
        s_previewIcon = -1;
    }
    struct Pic
    {
        int w = 0, h = 0;
        std::vector<uint8_t> rgba;
    };
    static std::future<Pic> s_loading;
    static int s_loadingIcon = -1;
    const bool sel = g_inContent && g_rowSel == r;
    if (sel && (g_act.left || g_act.right))
        s_icon = (s_icon + (g_act.right ? 1 : -1) + shortcut::IconCount()) % shortcut::IconCount();
    const ImVec2 rowsTop = ImGui::GetCursorScreenPos();
    if (Row(r++, "Shortcut Icon", shortcut::IconLabel(s_icon), true,
            "The desktop shortcut's icon: BOZportable's own, or a picture from the game's files. Left / Right to change."))
        s_icon = (s_icon + 1) % shortcut::IconCount();
    if (Row(r++, "Create Desktop Shortcut", "", true,
            "Puts a Black Ops Zombies Portable shortcut on the desktop with the chosen icon (made again if it is there)."))
    {
        std::string msg;
        shortcut::CreateDesktopShortcut(g_store.gameDir, g_store.launcherDir, g_exePath, s_icon, msg);
        Log("desktop shortcut: %s", msg.c_str());
        g_status = msg;
        g_statusUntil = SDL_GetTicks() + 8000;
    }
    // the preview: a finished read becomes the texture; a new choice starts the next read
    if (s_loading.valid() && s_loading.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
    {
        Pic pic = s_loading.get();
        if (s_preview)
            SDL_DestroyTexture(s_preview);
        s_preview = nullptr;
        if (!pic.rgba.empty())
        {
            s_preview = SDL_CreateTexture(g_renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, pic.w, pic.h);
            if (s_preview)
            {
                SDL_UpdateTexture(s_preview, nullptr, pic.rgba.data(), pic.w * 4);
                SDL_SetTextureScaleMode(s_preview, SDL_SCALEMODE_LINEAR);
            }
        }
        s_previewIcon = s_loadingIcon;
    }
    if (!s_loading.valid() && s_previewIcon != s_icon)
    {
        s_loadingIcon = s_icon;
        const int pick = s_icon;
        const std::string dir = g_store.gameDir;
        s_loading = std::async(std::launch::async, [dir, pick] {
            // 0: BOZportable's own icon (built in); then the game's pictures (launcher_shortcut.cpp kIcons)
            static const char *const kImages[] = { nullptr, "zom_medals_skull_face", "specialty_instakill_zombies",
                                                   "specialty_juggernaut_zombies", "zom_icon_bullets",
                                                   "zom_icon_theater_reel" };
            Pic pic;
            if (pick == 0)
            {
                pic.w = pic.h = kBozIconSize;
                pic.rgba.assign(kBozIconRgba, kBozIconRgba + sizeof(kBozIconRgba));
            }
            else if (pick > 0 && pick < (int)(sizeof(kImages) / sizeof(kImages[0])))
                mapimage::ReadGameImage(dir, kImages[pick], pic.w, pic.h, pic.rgba);
            return pic;
        });
    }
    if (s_preview && s_previewIcon == s_icon)
    {
        // to the left of the icon name on the first row, the height of both rows
        const float rowH = 34.0f * g_scale, side = rowH * 2.0f - 6.0f * g_scale;
        float tw = 0, th = 0;
        SDL_GetTextureSize(s_preview, &tw, &th);
        const float scale = side / std::max(tw, th);
        const float x = rowsTop.x + ImGui::GetContentRegionAvail().x * 0.5f - side * 0.5f;
        const ImVec2 a(x + (side - tw * scale) * 0.5f, rowsTop.y + 3.0f * g_scale + (side - th * scale) * 0.5f);
        ImGui::GetWindowDrawList()->AddImage(ImTextureRef((ImTextureID)(intptr_t)s_preview), a, ImVec2(a.x + tw * scale, a.y + th * scale));
    }
}

void DrawSettings()
{
    // tab strip
    ImDrawList *dl = ImGui::GetWindowDrawList();
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    float x = p0.x;
    const float h = 34.0f * g_scale;
    for (int t = 0; t < kSettingsTabCount; ++t)
    {
        const ImVec2 sz = ImGui::CalcTextSize(kSettingsTabs[t]);
        const float w = sz.x + 32.0f * g_scale;
        ImGui::SetCursorScreenPos(ImVec2(x, p0.y));
        ImGui::PushID(1000 + t);
        if (ImGui::InvisibleButton("tab", ImVec2(w, h)))
        {
            g_settingsTab = t;
            g_rowSel = 0;
        }
        ImGui::PopID();
        if (t == g_settingsTab)
            dl->AddRectFilled(ImVec2(x, p0.y), ImVec2(x + w, p0.y + h), IM_COL32(191, 140, 31, 140));
        dl->AddText(ImVec2(x + 16.0f * g_scale, p0.y + (h - ImGui::GetFontSize()) * 0.5f),
                    ImGui::GetColorU32(t == g_settingsTab ? kGold : kText), kSettingsTabs[t]);
        x += w + 4.0f * g_scale;
    }
    {
        const char *hint = "LB / RB";
        dl->AddText(ImVec2(x + 10.0f * g_scale, p0.y + (h - ImGui::GetFontSize()) * 0.5f), ImGui::GetColorU32(kDim), hint);
    }
    ImGui::SetCursorScreenPos(ImVec2(p0.x, p0.y + h + 6.0f * g_scale));
    dl->AddRectFilled(ImVec2(p0.x, p0.y + h), ImVec2(g_contentMax.x, p0.y + h + 2.0f * g_scale), kBorder);
    ImGui::Dummy(ImVec2(0, 4.0f * g_scale));

    ImGui::BeginChild("rows", ImVec2(0, 0), 0, ImGuiWindowFlags_NoNav);
    int r = 0;
    const char *tab = kSettingsTabs[g_settingsTab];
    if (!strcmp(tab, "Controls"))
        ImGui::TextColored(kDim, "Saved to profile \"%s\".", g_store.Active().name.c_str());
    if (!strcmp(tab, "Graphics"))
    {
        static bool s_advGraphicsOpen = false;
        auto isPresetControlled = [](const char *k) {
            for (const char *pk : { "r_picmip", "r_texFilterAnisoMax", "sm_enable", "r_glow_allowed",
                                    "r_dof_enable", "r_specular", "r_distortion", "r_zfeather", "r_drawWater",
                                    "r_gfxopt_dynamic_foliage", "cg_brass" })
                if (!strcmp(k, pk))
                    return true;
            return false;
        };
        for (const Setting &s : Settings())
        {
            if (strcmp(s.tab, tab) || SettingHidden(s) || isPresetControlled(s.key))
                continue;
            SettingRow(r++, s);
            if (!strcmp(s.key, "_preset"))
            {
                if (Row(r++, "Advanced Graphics", s_advGraphicsOpen ? "Hide  [v]" : "Show  [>]", true,
                        "Individual quality settings controlled by Quality Preset."))
                {
                    s_advGraphicsOpen = !s_advGraphicsOpen;
                }
                if (ExpandBegin("adv_graphics", s_advGraphicsOpen))
                {
                    for (const Setting &adv : Settings())
                    {
                        if (!strcmp(adv.tab, tab) && !SettingHidden(adv) && isPresetControlled(adv.key))
                            SettingRow(r++, adv);
                    }
                    ExpandEnd("adv_graphics");
                }
            }
        }
    }
    else
    {
        for (const Setting &s : Settings())
            if (!strcmp(s.tab, tab) && !SettingHidden(s))
                SettingRow(r++, s);
    }
#if !defined(__ANDROID__)
    if (!strcmp(tab, "Display"))
        ShortcutRows(r); // (a desktop shortcut: Android's launcher icon is the app's own)
#endif
    if (!strcmp(tab, "Graphics"))
    {
        // build the shaders of one map or all of them (PrecompileBegin), any time
        static int s_shaderMap = -1; // -1 all maps
        const bool sel = g_inContent && g_rowSel == r;
        if (sel && (g_act.left || g_act.right))
        {
            for (int t = 0; t <= kMapCount; ++t)
            {
                s_shaderMap += g_act.right ? 1 : -1;
                if (s_shaderMap >= kMapCount)
                    s_shaderMap = -1;
                if (s_shaderMap < -1)
                    s_shaderMap = kMapCount - 1;
                if (s_shaderMap < 0 || g_maps[s_shaderMap].installed)
                    break;
            }
        }
        if (s_shaderMap >= 0 && !g_maps[s_shaderMap].installed)
            s_shaderMap = -1;
        Row(r++, "Build Shaders For", s_shaderMap < 0 ? "All maps" : g_maps[s_shaderMap].label, true,
            "Which maps the Build Shaders Now row compiles. Left / Right to change.");
        if (Row(r++, "Build Shaders Now", "", true,
                "Loads the chosen maps once so their shaders are compiled before you play (no stutter on first sight)."))
        {
            const int m = s_shaderMap;
            OpenConfirm(m < 0 ? "Compile the shaders of every installed map now? This takes a few minutes."
                              : std::string("Compile the shaders of ") + g_maps[m].label + " now?",
                        [m] { PrecompileBegin(m); });
        }
    }
    g_rowCount = r;
    ImGui::EndChild();
}

std::string g_sourceCommit;
const char *const kDefaultRepo = "https://github.com/minty-hippo/BOZPortable.git";

// the BOZportable Discord application (its ID is public: Discord apps are identified by it, it grants nothing); a build
// can set another with -DBO1_DISCORD_APP_ID=..., a player with "_discordappid" in the launcher settings
#ifndef BO1_DISCORD_APP_ID
#define BO1_DISCORD_APP_ID "1584820484367720542"
#endif
std::string DiscordAppId()
{
    return g_store.GetGlobal("_discordappid", BO1_DISCORD_APP_ID);
}

// updates are looked for on their own: soon after the launcher opens, then every half hour (not while a game runs or
// the updater is busy, nor in a self-test); "_autocheck" 0 turns it off. The menu's UPDATES gets a dot and the bottom
// bar a line while the channel has a newer build
void UpdateCheckTick()
{
    static Uint64 s_next = 8000;
#if defined(__ANDROID__)
    return; // (the app updates as a new APK: nothing here to check)
#endif
    if (g_selfTest || g_store.GetGlobal("_autocheck", "1") != "1")
        return;
    const Uint64 now = SDL_GetTicks();
    if (now < s_next || g_childRunning || update::Busy())
        return;
    s_next = now + 30ull * 60 * 1000;
    update::Check();
}

// a newer build on the current channel (the last check's answer is for this channel)
bool UpdateAvailableNow(update::Status *out = nullptr)
{
    const update::Status st = update::Get();
    if (out)
        *out = st;
    return st.state == update::State::UpdateAvailable && st.branch == update::Channel();
}

// Discord presence follows the lobby; an invite accepted in Discord joins its lobby (leaving the one we are in)
void DiscordTick()
{
    const bool want = kDiscordSupported && !DiscordAppId().empty() && g_store.GetGlobal("_discord", "1") == "1";
    if (want != discord::Enabled())
    {
        if (want)
            discord::Init(DiscordAppId(), g_exePath);
        else
            discord::Shutdown();
    }
    if (!want)
        return;
    const net::View v = net::GetView();
    discord::Presence p;
    p.inLobby = v.phase == net::Phase::Lobby || v.phase == net::Phase::Starting || v.phase == net::Phase::InGame;
    p.inGame = v.phase == net::Phase::Starting || v.phase == net::Phase::InGame;
    // the round, from the game (launcher/round.txt; every player's game writes it from the host's script), read
    // every couple of seconds while a game runs
    {
        static int s_round;
        static Uint64 s_readAt;
        if (!g_childRunning)
            s_round = 0;
        else if (SDL_GetTicks() - s_readAt > 2000)
        {
            s_readAt = SDL_GetTicks();
            std::ifstream f(fs::path(g_store.launcherDir) / "round.txt");
            int r = 0;
            if (f >> r)
                s_round = std::clamp(r, 0, 9999);
        }
        p.round = s_round;
    }
    if (!p.inLobby && g_childRunning)
    {
        // a solo or splitscreen game
        p.inGame = true;
        p.mapLabel = MapLabel(g_childMap);
        p.offline = g_childLocal > 1 ? std::string("Splitscreen") : std::string("Solo");
        p.localPlayers = g_childLocal;
        if (g_childRange)
            p.mapLabel = "Weapon Test Range";
    }
    p.vr = g_childRunning && g_childVr;
    p.isHost = v.isHost;
    if (p.inLobby)
        p.mapLabel = MapLabel(v.map);
    p.players = v.totalPlayers;
    p.maxPlayers = v.maxPlayers;
    if (v.online && !v.code.empty() && v.code != "OFFLINE")
        p.code = v.code;
    p.canInvite = !p.code.empty() && v.phase == net::Phase::Lobby && !v.locked && v.totalPlayers < v.maxPlayers;
    discord::SetPresence(p);

    static std::string s_pending;
    std::string code;
    if (discord::TakeJoin(&code))
    {
        if (p.code == code)
            return; // already in that lobby
        s_pending = code;
        if (v.phase != net::Phase::Idle && v.phase != net::Phase::Failed)
        {
            if (g_childRunning)
            {
                SetStatus("Discord invite: leave the match first, then accept it again.");
                s_pending.clear();
                return;
            }
            net::Leave();
            return;
        }
    }
    if (!s_pending.empty() && (v.phase == net::Phase::Idle || v.phase == net::Phase::Failed))
    {
        Log("discord: joining the invited lobby");
        g_screen = Screen::Lobby;
        net::JoinByCode(s_pending);
        s_pending.clear();
    }
}

#if defined(_WIN32)
static const char *kToolsNote = "Install anything the build still needs? Git, Visual Studio Build Tools (C++ with Clang, "
                                "a few GB), vcpkg and the Vulkan SDK are installed as needed; Windows asks for permission.";
#else
static const char *kToolsNote = "Install anything the build still needs? Apple's Command Line Tools and Homebrew "
                                "are installed as needed (their installers open; Homebrew asks for your Mac password).";
#endif

std::string ToolBytes(uint64_t b)
{
    char t[32];
    if (b >= (1ull << 30))
        snprintf(t, sizeof(t), "%.1f GB", (double)b / (1ull << 30));
    else
        snprintf(t, sizeof(t), "%.0f MB", (double)b / (1ull << 20));
    return t;
}

void DrawUpdates()
{
    int r = 0;
    const update::Status st = update::Get();
    SectionTitle("UPDATES");
#if defined(__ANDROID__)
    // the app updates as a new APK: no channel, checks, source or build tools here
    {
        ImGui::TextColored(kDim, "Installed build: %s", g_sourceCommit.empty() ? "unknown" : g_sourceCommit.substr(0, 7).c_str());
        ImGui::PushTextWrapPos(0);
        ImGui::TextColored(kText, "Updates come as a new BOZportable app: install the newer APK over this one. Your game "
                                  "files, profiles and settings are kept.");
        if (!st.message.empty())
            ImGui::TextColored(st.state == update::State::Failed ? ImVec4(1.0f, 0.45f, 0.35f, 1.0f) : kGold, "%s",
                               st.message.c_str());
        ImGui::PopTextWrapPos();
        ImGui::Dummy(ImVec2(0, 6.0f * g_scale));
        const bool busy = update::Busy();
        if (ButtonRow(r++, "Package Latest Logs (.zip)", !busy))
            update::PackageLatestLogs(); // (into the BOZportable folder: Android has no desktop)
        g_rowCount = r;
        return;
    }
#endif
    // the build tools' size on disk (measured in the background when this page opens and after changes)
    static bool s_scanned;
    if (!s_scanned)
    {
        s_scanned = true;
        update::ScanBuildTools();
    }
    uint64_t toolsTotal = 0, caches = 0;
    for (const update::ToolInfo &t : update::BuildTools())
    {
        toolsTotal += t.bytes;
        if (t.cache)
            caches += t.bytes;
    }
    const std::string toolsText = update::ScanningBuildTools() && !toolsTotal ? "measuring..."
                                  : toolsTotal                                ? ToolBytes(toolsTotal)
                                                                              : "not installed";
    // the whole portable game folder (the game, its files, the launcher's data), measured once in the background
    static std::future<uint64_t> s_gameSize;
    static uint64_t s_gameBytes = 0;
    static bool s_gameSized = false;
    if (!s_gameSize.valid() && !s_gameSized)
    {
        const std::string dir = g_store.gameDir;
        s_gameSize = std::async(std::launch::async, [dir] {
            // folder by folder: a file or folder that cannot be read (in use, no permission) is skipped, not the end
            // of the count (a recursive iterator stops at its first error: 3.6 GB instead of 8.3 GB)
            uint64_t total = 0;
            std::vector<fs::path> todo = { fs::path(dir) };
            int guard = 0;
            while (!todo.empty() && guard++ < 200000)
            {
                const fs::path d = todo.back();
                todo.pop_back();
                std::error_code ec;
                for (fs::directory_iterator it(d, fs::directory_options::skip_permission_denied, ec), end;
                     !ec && it != end; it.increment(ec))
                {
                    std::error_code fe;
                    if (it->is_directory(fe))
                        todo.push_back(it->path()); // the dev layout's main / zone links are followed too
                    else if (it->is_regular_file(fe))
                    {
                        const uint64_t n = it->file_size(fe);
                        if (!fe)
                            total += n;
                    }
                }
            }
            return total;
        });
    }
    if (s_gameSize.valid() && s_gameSize.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
    {
        s_gameBytes = s_gameSize.get();
        s_gameSized = true;
    }
    const std::string gameText = s_gameSized ? ToolBytes(s_gameBytes) : "measuring...";
    if (update::Prebuilt())
        ImGui::TextColored(kDim, "Installed build: %s      Portable game: %s",
                           g_sourceCommit.empty() ? "unknown" : g_sourceCommit.substr(0, 7).c_str(), gameText.c_str());
    else
        ImGui::TextColored(kDim, "Installed build: %s      Build tools: %s      Portable game: %s",
                           g_sourceCommit.empty() ? "unknown" : g_sourceCommit.substr(0, 7).c_str(), toolsText.c_str(),
                           gameText.c_str());
    ImGui::TextColored(kDim, "Source: %s%s", st.sourceDir.c_str(), st.haveSource ? "" : "  (not downloaded)");
    if (!st.message.empty())
    {
        const bool bad = st.state == update::State::Failed;
        ImGui::PushTextWrapPos(0);
        ImGui::TextColored(bad ? ImVec4(1.0f, 0.45f, 0.35f, 1.0f) : kGold, "%s", st.message.c_str());
        ImGui::PopTextWrapPos();
    }
    if (st.state == update::State::UpdateAvailable && !st.changes.empty())
    {
        ImGui::TextColored(kDim, "What's new:");
        ImGui::TextUnformatted(st.changes.c_str());
    }
    const bool busy = update::Busy();
    if (busy || st.state == update::State::Done)
    {
        const float frac = std::clamp(st.progress, 0.0f, 1.0f);
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float w = std::max(120.0f, ImGui::GetContentRegionAvail().x - 12.0f * g_scale);
        const float h = 14.0f * g_scale;
        ImDrawList *dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), IM_COL32(45, 14, 17, 220), 2.0f);
        dl->AddRectFilled(p, ImVec2(p.x + w * frac, p.y + h), kBorder, 2.0f);
        ImGui::Dummy(ImVec2(w, h + 4.0f * g_scale));
        const int pct = static_cast<int>(frac * 100.0f + 0.5f);
        if (!st.progressLabel.empty())
            ImGui::TextColored(kGold, "%s  (%d%%)", st.progressLabel.c_str(), pct);
        else
            ImGui::TextColored(kGold, "%d%%", pct);
    }
    ImGui::Dummy(ImVec2(0, 6.0f * g_scale));
    {
        // update channel: main (tested) or experimental (newest, less tested); switching checks right away
        const bool experimental = update::Channel() == "experimental";
        if (Row(r++, "Update Channel", experimental ? "Experimental" : "Main", !busy,
                "Main: tested builds. Experimental: the newest changes first; they may break things."))
        {
            const std::string next = experimental ? "main" : "experimental";
            g_store.SetGlobal("_channel", next);
            g_store.Save();
            update::SetChannel(next);
            update::Check();
        }
    }
    {
        const bool autoCheck = g_store.GetGlobal("_autocheck", "1") == "1";
        if (Row(r++, "Check Automatically", autoCheck ? "On" : "Off", true,
                "Look for a newer build when the launcher opens and every half hour; UPDATES shows a dot when there "
                "is one."))
        {
            g_store.SetGlobal("_autocheck", autoCheck ? "0" : "1");
            g_store.Save();
        }
    }
    if (ButtonRow(r++, busy ? "Working..." : "Check for Updates", !busy))
        update::Check();
    if (update::Prebuilt())
    {
        // (this device updates from prebuilt packages: no source or build tools here)
        if (st.state == update::State::UpdateAvailable && ButtonRow(r++, "Download and Install Update", !busy))
            OpenConfirm("Download and install the newer build now? Your game files, profiles and settings are kept.",
                        [] { update::UpdateAndBuild(); });
        if (ButtonRow(r++, "Package Latest Logs to Desktop (.zip)", !busy))
            update::PackageLatestLogs();
        if (st.state == update::State::Done)
            if (ButtonRow(r++, ">>  Restart Launcher"))
            {
                update::Restart();
                g_running = false;
            }
    }
    else
    {
    if (st.state == update::State::UpdateAvailable &&
        ButtonRow(r++, "Update and Rebuild", !busy))
        OpenConfirm("Download the update and rebuild the game now? This takes a few minutes (longer the first time, "
                    "while any missing build tools are installed).",
                    [] { update::UpdateAndBuild(); });
    if (!st.haveSource && st.state == update::State::NoSource)
    {
        if (ButtonRow(r++, "Download Source from GitHub", !busy))
            OpenConfirm(kToolsNote, [] { update::DownloadSource(); });
    }
    if (ButtonRow(r++, "Install Build Tools", !busy))
        OpenConfirm(kToolsNote, [] { update::InstallBuildTools(); });
    if (ButtonRow(r++, "Uninstall Build Tools", !busy))
        OpenConfirm("Uninstall the build tools this launcher installed for updating (Visual Studio Build Tools, vcpkg, Git, "
                    "Vulkan SDK, Python on Windows; Homebrew packages on macOS)? Tools you had before are left alone. Your "
                    "game files, profiles, and settings are not touched.",
                    [] { update::UninstallBuildTools(); });
    if (caches > 0 && ButtonRow(r++, ("Free Disk Space (" + ToolBytes(caches) + ")").c_str(), !busy))
        OpenConfirm("Delete the build caches (vcpkg's downloads and work folders, the game's compiled objects)? "
                    "Nothing you play with is touched; the next update rebuilds the game from scratch and takes longer.",
                    [] { update::CleanBuildCache(); });
    if (ButtonRow(r++, "Package Latest Logs to Desktop (.zip)", !busy))
        update::PackageLatestLogs();
    if (st.state == update::State::Done)
        if (ButtonRow(r++, ">>  Restart Launcher"))
        {
            update::Restart();
            g_running = false;
        }
    }
    {
        // repository (for "Download Source")
        const std::string repo = g_store.GetGlobal("_repo", kDefaultRepo);
        if (Row(r++, "Repository", repo.c_str(), !busy))
            OpenKeyboard("GitHub repository URL", repo, [](const std::string &t) {
                g_store.SetGlobal("_repo", t);
                g_store.Save();
                SetStatus("Restart the launcher to use the new repository.");
            }, 2, 120);
    }
    if (!st.lines.empty())
    {
        SectionTitle("LOG");
        const float logH = std::max(80.0f * g_scale, ImGui::GetContentRegionAvail().y - 16.0f * g_scale);
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.06f, 0.02f, 0.02f, 0.55f));
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.78f, 0.60f, 0.18f, 0.35f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f * g_scale, 6.0f * g_scale));
        if (ImGui::BeginChild("update_log", ImVec2(0.0f, logH), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoNav))
        {
            static size_t s_lastLogLines = 0;
            if (st.lines.size() < s_lastLogLines)
                s_lastLogLines = 0;
            const bool stickBottom = s_lastLogLines == 0 || ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 8.0f * g_scale;
            ImGui::PushTextWrapPos(0.0f);
            ImGui::PushStyleColor(ImGuiCol_Text, kDim);
            for (const std::string &line : st.lines)
                ImGui::TextUnformatted(line.c_str());
            ImGui::PopStyleColor();
            ImGui::PopTextWrapPos();
            if (st.lines.size() != s_lastLogLines)
            {
                if (stickBottom)
                    ImGui::SetScrollHereY(1.0f);
                s_lastLogLines = st.lines.size();
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(2);
    }
    g_rowCount = r;
}

// ---- game files: check / import the retail Black Ops files (Steam install found automatically, or a folder picked)
bool g_haveCoreFiles = true;
uint64_t g_archiveBytes = 0; // the game folder's .iwd archives
bool g_needsCompress = false; // an archive still has the retail (MS-ADPCM) sounds
bool g_isTrimmed = false;      // Trim Game Files has been done (bo1import::IsTrimmed)
std::vector<std::string> g_installs;
std::mutex g_pickMx;
std::string g_pickedFolder;
bool g_pickPending = false, g_pickDone = false;

void SDLCALL OnFolderPicked(void *, const char *const *files, int)
{
    std::lock_guard<std::mutex> lk(g_pickMx);
    g_pickedFolder = files && files[0] ? files[0] : "";
    g_pickDone = true;
}

void RescanFiles()
{
    g_haveCoreFiles = bo1import::HasCoreFiles(g_store.gameDir);
    g_archiveBytes = bo1import::ArchiveBytes(g_store.gameDir);
    g_needsCompress = g_haveCoreFiles && bo1import::NeedsCompress(g_store.gameDir);
    g_isTrimmed = g_haveCoreFiles && bo1import::IsTrimmed(g_store.gameDir);
    mapimage::Start(g_store.gameDir); // the lobby's map pictures, from the (new) game files
    g_installs = bo1import::FindInstalls();
    ScanMaps(g_store.gameDir);
}

void StartImport(const std::string &src)
{
    if (!bo1import::IsRetailFolder(src))
    {
        SetStatus("That folder doesn't have the Black Ops \"main\" and \"zone\" folders.", 8000);
        return;
    }
    Log("import: from %s", src.c_str());
    bo1import::Start(src, g_store.gameDir);
}

void DrawFiles()
{
    int r = 0;
    // a folder chosen in the system dialog
    {
        std::lock_guard<std::mutex> lk(g_pickMx);
        if (g_pickDone)
        {
            g_pickDone = false;
            g_pickPending = false;
            if (!g_pickedFolder.empty())
                StartImport(g_pickedFolder);
        }
    }
    const bo1import::Status st = bo1import::Get();
    static bool s_wasRunning;
    if (s_wasRunning && !st.running)
    {
        RescanFiles();
        Log("import: %s %s", st.ok ? "done" : "failed", st.error.c_str());
    }
    s_wasRunning = st.running;

    SectionTitle("GAME FILES");
    ImGui::PushTextWrapPos(0);
    if (g_haveCoreFiles)
    {
        int maps = 0;
        for (const MapInfo &m : g_maps)
            maps += m.installed;
        ImGui::TextColored(kGold, "The game files are installed (%d of %d Zombies maps).", maps, kMapCount);
    }
    else
        ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.35f, 1.0f),
                           "The game needs the files from your copy of Call of Duty: Black Ops. Import them below.");
    ImGui::TextColored(kDim, "Only the Zombies files are imported, and the game archives (.iwd) are rewritten with just the "
                             "images and sounds the Zombies maps use: about 3 GB instead of 7.");
    ImGui::PopTextWrapPos();
    ImGui::Dummy(ImVec2(0, 6.0f * g_scale));

    if (st.running)
    {
        const float frac = st.totalBytes ? (float)((double)st.doneBytes / (double)st.totalBytes) : 0.0f;
        if (st.compressing)
            ImGui::Text("Compressing the game's sounds (Opus) in %s", st.source.c_str());
        else if (st.trimming)
            ImGui::Text("Trimming the game archives in %s", st.source.c_str());
        else
            ImGui::Text("Importing from %s", st.source.c_str());
        ImGui::TextColored(kDim, "%d / %d files  (%.1f / %.1f GB)   %s", st.files, st.totalFiles,
                           st.doneBytes / 1073741824.0, st.totalBytes / 1073741824.0, st.current.c_str());
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float w = ImGui::GetContentRegionAvail().x, h = 10.0f * g_scale;
        ImDrawList *dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), IM_COL32(255, 255, 255, 25));
        dl->AddRectFilled(p, ImVec2(p.x + w * frac, p.y + h), kBorder);
        ImGui::Dummy(ImVec2(w, h + 6.0f * g_scale));
        g_rowCount = 0;
        return;
    }
    if (st.finished)
    {
        if (st.ok && st.compressing)
            ImGui::TextColored(kGold, "Compressed the sounds: %.2f GB -> %.2f GB (archives now %.1f GB).",
                               st.soundBytesIn / 1073741824.0, st.soundBytesOut / 1073741824.0, g_archiveBytes / 1073741824.0);
        else if (st.ok && st.trimming)
            ImGui::TextColored(kGold, "Trimmed the game archives to %.1f GB.", g_archiveBytes / 1073741824.0);
        else if (st.ok)
            ImGui::TextColored(kGold, "Imported %d files from %s.", st.totalFiles, st.source.c_str());
        else
            ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.35f, 1.0f), "%s failed: %s",
                               st.compressing ? "Compressing" : st.trimming ? "Trimming" : "Import",
                               st.error.c_str());
    }
    for (const std::string &inst : g_installs)
    {
        const std::string label = std::string(g_haveCoreFiles ? "Re-import from " : "Import from ") + inst;
        if (ButtonRow(r++, label.c_str()))
            StartImport(inst);
    }
    // a one-time step that is done: its row greyed out with a check mark and "Done" on the right
    auto doneRow = [&](const char *label, bool done) {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float w = ImGui::GetContentRegionAvail().x, h = 34.0f * g_scale;
        const bool hit = Row(r++, label, done ? "Done" : "", !done,
                             done ? "Already done for this game folder." : nullptr);
        if (done)
        {
            const float doneW = ImGui::CalcTextSize("Done").x;
            const float cx = p.x + w - 14.0f * g_scale - doneW - 22.0f * g_scale, cy = p.y + h * 0.5f;
            const float s = 6.0f * g_scale;
            ImDrawList *dl = ImGui::GetWindowDrawList();
            const ImU32 col = ImGui::GetColorU32(kGold);
            dl->AddLine(ImVec2(cx - s, cy), ImVec2(cx - s * 0.3f, cy + s * 0.7f), col, 2.5f * g_scale);
            dl->AddLine(ImVec2(cx - s * 0.3f, cy + s * 0.7f), ImVec2(cx + s, cy - s * 0.8f), col, 2.5f * g_scale);
        }
        return hit;
    };
    if (g_haveCoreFiles && g_archiveBytes > 0)
    {
        char label[96];
        snprintf(label, sizeof(label), "Trim Game Files (archives: %.1f GB)", g_archiveBytes / 1073741824.0);
        if (doneRow(label, g_isTrimmed))
            OpenConfirm("Rewrite the game archives with only the images and sounds the Zombies maps use? Unused files "
                        "are removed from this folder (your Black Ops install is not changed; re-importing restores them).",
                        [] {
                            Log("import: trimming %s", g_store.gameDir.c_str());
                            bo1import::StartTrim(g_store.gameDir);
                        });
    }
    if (g_haveCoreFiles && doneRow(g_needsCompress ? "Compress Sounds (Opus, saves about 2.5 GB)" : "Compress Sounds (Opus)",
                                   !g_needsCompress))
        OpenConfirm("Re-encode the game's sounds as Opus? The archives shrink by about 2.5 GB with no audible difference. "
                    "This takes a few minutes and uses most of the CPU (your Black Ops install is not changed; "
                    "re-importing restores the originals).",
                    [] {
                        Log("import: compressing the sounds in %s", g_store.gameDir.c_str());
                        bo1import::StartCompress(g_store.gameDir);
                    });
    if (ButtonRow(r++, g_pickPending ? "Waiting for the folder dialog..." : "Choose Black Ops Folder...", !g_pickPending))
    {
        g_pickPending = true;
        SDL_ShowOpenFolderDialog(OnFolderPicked, nullptr, g_window, nullptr, false);
    }
    const update::Status ust = update::Get();
    const bool updateBusy = update::Busy();
    if (updateBusy)
    {
        const float frac = std::clamp(ust.progress, 0.0f, 1.0f);
        if (!ust.message.empty())
            ImGui::TextColored(kGold, "%s", ust.message.c_str());
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float w = std::max(120.0f, ImGui::GetContentRegionAvail().x - 12.0f * g_scale);
        const float h = 10.0f * g_scale;
        ImDrawList *dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), IM_COL32(45, 14, 17, 220), 2.0f);
        dl->AddRectFilled(p, ImVec2(p.x + w * frac, p.y + h), kBorder, 2.0f);
        ImGui::Dummy(ImVec2(w, h + 4.0f * g_scale));
        if (!ust.progressLabel.empty())
            ImGui::TextColored(kDim, "%s  (%d%%)", ust.progressLabel.c_str(), static_cast<int>(frac * 100.0f + 0.5f));
    }
    else if (!ust.message.empty() && (ust.message.find("Exported clean portable") != std::string::npos ||
                                      ust.message.find("Portable export failed") != std::string::npos))
    {
        ImGui::PushTextWrapPos(0);
        ImGui::TextColored(ust.state == update::State::Failed ? ImVec4(1.0f, 0.45f, 0.35f, 1.0f) : kGold, "%s",
                           ust.message.c_str());
        ImGui::PopTextWrapPos();
    }
#if !defined(__ANDROID__)
    // (Android: no desktop, and its game folder comes from a PC's)
    if (WawInstalled())
        ToggleRow(r, "Include World at War Weapons", "_export_waw", !updateBusy,
                  "Export Clean Portable takes your converted World at War weapons along (mods/waw), so a device that "
                  "can't convert them (Android, the Steam Frame) has them too. They are World at War's own content, "
                  "from your copy: turn this off for a copy you give to someone else.",
                  "1");
    if (ButtonRow(r++, "Export Clean Portable to Desktop", !updateBusy))
    {
        const bool waw = WawInstalled() && GlobalOn("_export_waw", "1");
        OpenConfirm(std::string("Export a clean, profile/config/log-free portable install to your Desktop? Its game "
                                "archives are written trimmed to what Zombies uses and with Opus sounds (a few minutes).") +
                        (waw ? " Your converted World at War weapons go along." : ""),
                    [waw] { update::ExportCleanPortable(g_sourceCommit.empty() ? "dev" : g_sourceCommit.substr(0, 7), "", waw); });
    }
#endif
    if (ButtonRow(r++, "Check Again", !updateBusy))
    {
        RescanFiles();
        SetStatus(g_haveCoreFiles ? "Game files found." : "Game files still missing.");
    }
    ImGui::TextColored(kDim, "Game folder: %s", g_store.gameDir.c_str());
    g_rowCount = r;
}

void DrawQuit()
{
    int r = 0;
    SectionTitle("QUIT");
#if defined(__ANDROID__)
    if (ButtonRow(r++, "Quit"))
#else
    if (ButtonRow(r++, "Quit to Desktop"))
#endif
        g_running = false;
    g_rowCount = r;
}

// ---------------------------------------------------------------------------------------------------------------------
// popups (drawn over everything; they take the input while open)
// ---------------------------------------------------------------------------------------------------------------------
// the Game Modifiers popup (Play / Lobby): the match rules in a window of their own over the darkened page
void OpenModifiers(bool lobby)
{
    g_modsOpen = true;
    g_modsLobby = lobby;
    g_modsSel = 0;
}

void DrawModifiersPopup()
{
    if (!g_modsOpen)
        return;
    if (g_modsLobby && net::GetView().phase == net::Phase::Idle)
    {
        g_modsOpen = false; // left the lobby
        return;
    }
    // another popup over this one (a list, the keyboard) has the input
    const bool covered = g_list.open || g_kbd.open || g_confirm.open;
    const Actions act = g_act;
    if (covered)
        g_act = Actions{};
    if (g_act.up && g_modsCount > 0)
        g_modsSel = (g_modsSel - 1 + g_modsCount) % g_modsCount;
    if (g_act.down && g_modsCount > 0)
        g_modsSel = (g_modsSel + 1) % g_modsCount;
    ImGuiIO &io = ImGui::GetIO();
    const float w = std::min(io.DisplaySize.x * 0.92f, 760.0f * g_scale);
    // as tall as its rows (last frame's count), at most nine tenths of the screen (then its rows scroll)
    const float rowsH = (float)std::max(g_modsCount, 4) * (34.0f * g_scale + ImGui::GetStyle().ItemSpacing.y);
    const float h = std::min(io.DisplaySize.y * 0.9f, 76.0f * g_scale + rowsH);
    ImGui::SetNextWindowPos(ImVec2((io.DisplaySize.x - w) * 0.5f, (io.DisplaySize.y - h) * 0.5f));
    ImGui::SetNextWindowSize(ImVec2(w, h));
    if (!covered)
        ImGui::SetNextWindowFocus();
    ImGui::Begin("##mods", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoMove);
    g_modalLists.push_back(ImGui::GetWindowDrawList());
    ImDrawList *dl = ImGui::GetWindowDrawList();
    const ImVec2 wp = ImGui::GetWindowPos();
    dl->AddRectFilled(wp, ImVec2(wp.x + w, wp.y + h), kPanelBg);
    dl->AddRectFilled(wp, ImVec2(wp.x + w, wp.y + 2.0f * g_scale), kBorder);
    dl->AddRectFilled(ImVec2(wp.x, wp.y + h - 2.0f * g_scale), ImVec2(wp.x + w, wp.y + h), kBorder);
    ImGui::SetCursorPos(ImVec2(16.0f * g_scale, 12.0f * g_scale));
    ImGui::PushFont(g_fontHead, 0.0f);
    ImGui::TextColored(kGold, "GAME MODIFIERS");
    ImGui::PopFont();
    const bool closeClicked = [&] {
        const char *t = "Close  [B]";
        const ImVec2 ts = ImGui::CalcTextSize(t);
        ImGui::SetCursorPos(ImVec2(w - ts.x - 28.0f * g_scale, 10.0f * g_scale));
        const bool hit = ImGui::InvisibleButton("##close", ImVec2(ts.x + 16.0f * g_scale, ts.y + 10.0f * g_scale));
        const ImVec2 bp = ImGui::GetItemRectMin();
        dl->AddText(ImVec2(bp.x + 8.0f * g_scale, bp.y + 5.0f * g_scale),
                    ImGui::GetColorU32(ImGui::IsItemHovered() ? kGold : kDim), t);
        return hit;
    }();
    ImGui::SetCursorPos(ImVec2(8.0f * g_scale, 52.0f * g_scale));
    ImGui::BeginChild("modrows", ImVec2(w - 16.0f * g_scale, h - 60.0f * g_scale), 0, ImGuiWindowFlags_NoNav);
    // the rows use the page's selection: this popup's own while it draws them
    const int pageSel = g_rowSel;
    const bool pageIn = g_inContent;
    g_rowSel = g_modsSel;
    g_inContent = !covered;
    int r = 0;
    if (g_modsLobby)
    {
        const net::View v = net::GetView();
        const bool lobbyPhase = v.phase == net::Phase::Lobby;
        if (v.isHost)
        {
            MaxPlayersRow(r, lobbyPhase);
            StartPointsRow(r, lobbyPhase);
            PerkLimitRow(r, lobbyPhase); // the host runs the match: its own setting applies
            PowerupRows(r, lobbyPhase);
            RandomPerkRow(r, v.map, lobbyPhase);
            WawLobbyRows(r, lobbyPhase);
            if (v.map == "zombie_theater")
                ToggleRow(r, "Theater YouTube Screen", "_theater_yt", lobbyPhase,
                          "Kino der Toten: lets a player spend 5000 points to play a YouTube video with audio on the theater screen.");
        }
        TeamHealthRow(r); // each player's own HUD
    }
    else
    {
        MaxPlayersRow(r, true);
        StartPointsRow(r, true);
        PerkLimitRow(r, true);
        PowerupRows(r, true);
        RandomPerkRow(r, g_maps[g_mapIdx].ff, true);
        TeamHealthRow(r);
        WawRows(r);
        if (strcmp(g_maps[g_mapIdx].ff, "zombie_theater") == 0)
            ToggleRow(r, "Theater YouTube Screen", "_theater_yt", true,
                      "Kino der Toten: lets a player spend 5000 points to play a YouTube video with audio on the theater screen.");
    }
    g_modsCount = r;
    g_modsSel = std::clamp(g_rowSel, 0, std::max(0, r - 1));
    g_rowSel = pageSel;
    g_inContent = pageIn;
    ImGui::EndChild();
    ImGui::End();
    if (!covered && (g_act.back || closeClicked ||
                     (ImGui::IsMouseClicked(0) && !ImGui::IsMouseHoveringRect(wp, ImVec2(wp.x + w, wp.y + h)))))
        g_modsOpen = false;
    g_act = act;
}

// the frame: with a popup open the page under it is drawn small and stretched back (blurred) and darkened, like
// the game's pause menu, and the popups on top sharp
void RenderLauncherFrame(ImDrawData *dd, ImVec2 fb)
{
    // the first popup's list and everything after it (its child windows, other popups, the foreground) are on top
    int split = -1;
    for (int i = 0; i < dd->CmdLists.Size && split < 0; ++i)
        for (ImDrawList *m : g_modalLists)
            if (dd->CmdLists[i] == m)
            {
                split = i;
                break;
            }
    SDL_SetRenderDrawColor(g_renderer, 0, 0, 0, 255);
    if (split < 0)
    {
        // Retina: ImGui works in points, the renderer in pixels (the SDL renderer backend leaves the scale to us)
        SDL_SetRenderScale(g_renderer, fb.x, fb.y);
        SDL_RenderClear(g_renderer);
        ImGui_ImplSDLRenderer3_RenderDrawData(dd, g_renderer);
        return;
    }
    ImDrawData page = *dd, top = *dd;
    page.CmdLists.clear();
    top.CmdLists.clear();
    for (int i = 0; i < dd->CmdLists.Size; ++i)
        (i < split ? page : top).CmdLists.push_back(dd->CmdLists[i]);
    page.CmdListsCount = page.CmdLists.Size;
    top.CmdListsCount = top.CmdLists.Size;
    top.Textures = nullptr; // (brought up to date by the page's pass)
    int ow = 0, oh = 0;
    SDL_GetRenderOutputSize(g_renderer, &ow, &oh);
    // the page at a quarter of the size, blurred there (a few passes averaging four offset copies, a near-gaussian),
    // then stretched back with smooth filtering. (Only shrinking and stretching it looked blocky.)
    static SDL_Texture *s_tex[2];
    static int s_w, s_h, s_gen = -1;
    const int tw = std::max(1, ow / 4), th = std::max(1, oh / 4);
    if (tw != s_w || th != s_h || s_gen != g_rendererGen || !s_tex[0] || !s_tex[1])
    {
        for (SDL_Texture *&t : s_tex)
        {
            if (t && s_gen == g_rendererGen)
                SDL_DestroyTexture(t);
            t = SDL_CreateTexture(g_renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, tw, th);
            if (t)
                SDL_SetTextureScaleMode(t, SDL_SCALEMODE_LINEAR);
        }
        s_w = tw;
        s_h = th;
        s_gen = g_rendererGen;
    }
    if (s_tex[0] && s_tex[1] && SDL_SetRenderTarget(g_renderer, s_tex[0]))
    {
        SDL_SetRenderScale(g_renderer, fb.x * 0.25f, fb.y * 0.25f);
        SDL_RenderClear(g_renderer);
        ImGui_ImplSDLRenderer3_RenderDrawData(&page, g_renderer);
        SDL_SetRenderScale(g_renderer, 1.0f, 1.0f);
        // passes: four offset copies averaged (the first replaces, the k-th blends in at 1/k), offset by a growing
        // distance
        static const float kStep[] = { 0.5f, 1.5f, 2.5f, 1.0f };
        int cur = 0;
        for (float d : kStep)
        {
            SDL_Texture *src = s_tex[cur], *dst = s_tex[cur ^ 1];
            SDL_SetRenderTarget(g_renderer, dst);
            const float off[4][2] = { { -d, -d }, { d, -d }, { -d, d }, { d, d } };
            for (int k = 0; k < 4; ++k)
            {
                SDL_SetTextureBlendMode(src, k == 0 ? SDL_BLENDMODE_NONE : SDL_BLENDMODE_BLEND);
                SDL_SetTextureAlphaModFloat(src, 1.0f / (float)(k + 1));
                const SDL_FRect r = { off[k][0], off[k][1], (float)tw, (float)th };
                SDL_RenderTexture(g_renderer, src, nullptr, &r);
            }
            SDL_SetTextureAlphaModFloat(src, 1.0f);
            SDL_SetTextureBlendMode(src, SDL_BLENDMODE_BLEND);
            cur ^= 1;
        }
        SDL_SetRenderTarget(g_renderer, nullptr);
        SDL_SetRenderDrawColor(g_renderer, 0, 0, 0, 255);
        SDL_RenderClear(g_renderer);
        SDL_SetTextureBlendMode(s_tex[cur], SDL_BLENDMODE_NONE);
        SDL_RenderTexture(g_renderer, s_tex[cur], nullptr, nullptr);
        SDL_SetTextureBlendMode(s_tex[cur], SDL_BLENDMODE_BLEND);
    }
    else
    {
        // no render targets: the page sharp, darkened only
        SDL_SetRenderTarget(g_renderer, nullptr);
        SDL_SetRenderScale(g_renderer, fb.x, fb.y);
        SDL_RenderClear(g_renderer);
        ImGui_ImplSDLRenderer3_RenderDrawData(&page, g_renderer);
    }
    SDL_SetRenderScale(g_renderer, 1.0f, 1.0f);
    SDL_SetRenderDrawBlendMode(g_renderer, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(g_renderer, 0, 0, 0, 150);
    SDL_RenderFillRect(g_renderer, nullptr);
    SDL_SetRenderDrawColor(g_renderer, 0, 0, 0, 255);
    SDL_SetRenderScale(g_renderer, fb.x, fb.y);
    ImGui_ImplSDLRenderer3_RenderDrawData(&top, g_renderer);
}

void DrawListPopup()
{
    if (!g_list.open)
        return;
    const int n = (int)g_list.items.size();
    if (g_act.up)
        g_list.sel = (g_list.sel - 1 + n) % std::max(n, 1);
    if (g_act.down)
        g_list.sel = (g_list.sel + 1) % std::max(n, 1);
    ImGuiIO &io = ImGui::GetIO();
    const float w = std::min(io.DisplaySize.x * 0.6f, 560.0f * g_scale);
    const float rowH = 32.0f * g_scale;
    const float h = std::min(io.DisplaySize.y * 0.8f, (60.0f * g_scale) + rowH * (float)n);
    ImGui::SetNextWindowPos(ImVec2((io.DisplaySize.x - w) * 0.5f, (io.DisplaySize.y - h) * 0.5f));
    ImGui::SetNextWindowSize(ImVec2(w, h));
    ImGui::SetNextWindowFocus();
    ImGui::Begin("##list", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoMove);
    g_modalLists.push_back(ImGui::GetWindowDrawList());
    ImDrawList *dl = ImGui::GetWindowDrawList();
    const ImVec2 wp = ImGui::GetWindowPos();
    dl->AddRectFilled(wp, ImVec2(wp.x + w, wp.y + h), kPanelBg);
    dl->AddRectFilled(wp, ImVec2(wp.x + w, wp.y + 2.0f * g_scale), kBorder);
    dl->AddRectFilled(ImVec2(wp.x, wp.y + h - 2.0f * g_scale), ImVec2(wp.x + w, wp.y + h), kBorder);
    ImGui::SetCursorPos(ImVec2(16.0f * g_scale, 12.0f * g_scale));
    ImGui::PushFont(g_fontHead, 0.0f);
    ImGui::TextColored(kGold, "%s", g_list.title.c_str());
    ImGui::PopFont();
    ImGui::SetCursorPos(ImVec2(8.0f * g_scale, 48.0f * g_scale));
    ImGui::BeginChild("items", ImVec2(w - 16.0f * g_scale, h - 56.0f * g_scale), 0, ImGuiWindowFlags_NoNav);
    int picked = -1;
    for (int i = 0; i < n; ++i)
    {
        ImGui::PushID(i);
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float iw = ImGui::GetContentRegionAvail().x;
        if (ImGui::InvisibleButton("it", ImVec2(iw, rowH)))
            picked = i;
        if (ImGui::IsItemHovered() && (io.MouseDelta.x != 0 || io.MouseDelta.y != 0))
            g_list.sel = i;
        if (i == g_list.sel)
        {
            ImGui::GetWindowDrawList()->AddRectFilled(p, ImVec2(p.x + iw, p.y + rowH), kSelBg);
            if (g_act.up || g_act.down)
                ImGui::SetScrollHereY(0.5f);
        }
        ImGui::GetWindowDrawList()->AddText(ImVec2(p.x + 12.0f * g_scale, p.y + (rowH - ImGui::GetFontSize()) * 0.5f),
                                            ImGui::GetColorU32(i == g_list.sel ? kGold : kText), g_list.items[i].c_str());
        ImGui::PopID();
    }
    ImGui::EndChild();
    ImGui::End();
    if (g_act.accept)
        picked = g_list.sel;
    if (picked >= 0)
    {
        g_list.open = false;
        if (g_list.onPick)
            g_list.onPick(picked);
    }
    else if (g_act.back || (ImGui::IsMouseClicked(0) && !ImGui::IsAnyItemHovered() &&
                            !ImGui::IsMouseHoveringRect(wp, ImVec2(wp.x + w, wp.y + h))))
        g_list.open = false;
}

const char *const kKeyRows[] = { "1234567890", "QWERTYUIOP", "ASDFGHJKL-", "ZXCVBNM_.:" };

void DrawKeyboardPopup()
{
    if (!g_kbd.open)
        return;
    auto finish = [](bool ok) {
        g_kbd.open = false;
        SDL_StopTextInput(g_window);
        if (ok && g_kbd.onDone)
            g_kbd.onDone(g_kbd.text);
    };
    const int rows = 4, cols = 10;
    // the grid plus a bottom row: [Space] [Delete] [Done]
    if (g_act.up)
        g_kbd.row = (g_kbd.row - 1 + rows + 1) % (rows + 1);
    if (g_act.down)
        g_kbd.row = (g_kbd.row + 1) % (rows + 1);
    const int rowCols = g_kbd.row == rows ? 3 : cols;
    if (g_act.left)
        g_kbd.col = (g_kbd.col - 1 + rowCols) % rowCols;
    if (g_act.right)
        g_kbd.col = (g_kbd.col + 1) % rowCols;
    g_kbd.col = std::min(g_kbd.col, rowCols - 1);
    auto type = [](char c) {
        if (g_kbd.text.size() < g_kbd.maxLen)
            g_kbd.text += c;
    };
    auto del = [] {
        if (!g_kbd.text.empty())
            g_kbd.text.pop_back();
    };
    if (g_act.x)
        del();
    if (g_act.y)
        type(' ');
    // a two-screen handheld: typed on the second screen's keyboard too (the case rules as for the keys here)
    BO1_BottomWantText(BO1_BOTTOM_LAUNCHER, g_kbd.title.c_str(), g_kbd.text);
    for (int k; (k = BO1_BottomTakeKey(BO1_BOTTOM_LAUNCHER)) != 0;)
    {
        if (k == BO1_BOTTOMKEY_BACKSPACE)
            del();
        else if (k == BO1_BOTTOMKEY_ENTER)
            g_act.start = true;
        else if (k == BO1_BOTTOMKEY_CANCEL)
            g_act.back = true;
        else if (k == BO1_BOTTOMKEY_PASTE)
        {
            if (char *clip = SDL_GetClipboardText())
            {
                for (const char *c = clip; *c; ++c)
                    if ((unsigned char)*c >= 32 && (unsigned char)*c < 127)
                        type(*c);
                SDL_free(clip);
            }
        }
        else if (k >= 32 && k < 127)
            type(g_kbd.caseMode == 1 ? (char)toupper(k) : g_kbd.caseMode == 2 ? (char)tolower(k) : (char)k);
    }
    if (g_act.start)
    {
        finish(true);
        return;
    }
    if (g_act.back)
    {
        finish(false);
        return;
    }

    ImGuiIO &io = ImGui::GetIO();
    const float key = 44.0f * g_scale, gap = 6.0f * g_scale;
    const float w = cols * key + (cols - 1) * gap + 32.0f * g_scale;
    const float h = g_bottomScreen ? 140.0f * g_scale : 120.0f * g_scale + (rows + 1) * (key + gap);
    ImGui::SetNextWindowPos(ImVec2((io.DisplaySize.x - w) * 0.5f, (io.DisplaySize.y - h) * 0.5f));
    ImGui::SetNextWindowSize(ImVec2(w, h));
    ImGui::SetNextWindowFocus();
    ImGui::Begin("##kbd", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoMove);
    g_modalLists.push_back(ImGui::GetWindowDrawList());
    ImDrawList *dl = ImGui::GetWindowDrawList();
    const ImVec2 wp = ImGui::GetWindowPos();
    dl->AddRectFilled(wp, ImVec2(wp.x + w, wp.y + h), kPanelBg);
    dl->AddRectFilled(wp, ImVec2(wp.x + w, wp.y + 2.0f * g_scale), kBorder);
    ImGui::SetCursorPos(ImVec2(16.0f * g_scale, 12.0f * g_scale));
    ImGui::PushFont(g_fontHead, 0.0f);
    ImGui::TextColored(kGold, "%s", g_kbd.title.c_str());
    ImGui::PopFont();
    // text field
    const ImVec2 f0(wp.x + 16.0f * g_scale, wp.y + 48.0f * g_scale);
    const ImVec2 f1(wp.x + w - 16.0f * g_scale, f0.y + 40.0f * g_scale);
    dl->AddRectFilled(f0, f1, IM_COL32(255, 255, 255, 18));
    const bool caret = (SDL_GetTicks() / 500) % 2 == 0;
    const std::string shown = g_kbd.text + (caret ? "|" : " ");
    dl->AddText(ImVec2(f0.x + 10.0f * g_scale, f0.y + (40.0f * g_scale - ImGui::GetFontSize()) * 0.5f),
                ImGui::GetColorU32(kText), shown.c_str());
    if (g_bottomScreen)
    {
        // typed on the second screen's keyboard (the controller's Y space, X delete, Start done, B cancel still work)
        dl->AddText(ImVec2(f0.x, f1.y + 12.0f * g_scale), ImGui::GetColorU32(kDim), "Type on the bottom screen");
        ImGui::End();
        return;
    }
    // keys
    const float gx = wp.x + 16.0f * g_scale, gy = f1.y + 14.0f * g_scale;
    for (int rr = 0; rr <= rows; ++rr)
    {
        const int nc = rr == rows ? 3 : cols;
        for (int c = 0; c < nc; ++c)
        {
            float kx, kw;
            std::string label;
            if (rr == rows)
            {
                const float bw = (w - 32.0f * g_scale - 2 * gap) / 3.0f;
                kx = gx + c * (bw + gap);
                kw = bw;
                label = c == 0 ? "Space (Y)" : c == 1 ? "Delete (X)" : "Done (Start)";
            }
            else
            {
                kx = gx + c * (key + gap);
                kw = key;
                label = std::string(1, kKeyRows[rr][c]);
            }
            const float ky = gy + rr * (key + gap);
            ImGui::SetCursorScreenPos(ImVec2(kx, ky));
            ImGui::PushID(rr * 100 + c);
            const bool clicked = ImGui::InvisibleButton("k", ImVec2(kw, key));
            ImGui::PopID();
            const bool sel = g_kbd.row == rr && g_kbd.col == c;
            dl->AddRectFilled(ImVec2(kx, ky), ImVec2(kx + kw, ky + key),
                              sel ? IM_COL32(191, 140, 31, 170) : IM_COL32(255, 255, 255, 20), 3.0f * g_scale);
            const ImVec2 ts = ImGui::CalcTextSize(label.c_str());
            dl->AddText(ImVec2(kx + (kw - ts.x) * 0.5f, ky + (key - ts.y) * 0.5f), ImGui::GetColorU32(sel ? kGold : kText),
                        label.c_str());
            if (clicked || (sel && g_act.accept))
            {
                if (rr == rows)
                {
                    if (c == 0)
                        type(' ');
                    else if (c == 1)
                        del();
                    else
                    {
                        ImGui::End();
                        finish(true);
                        return;
                    }
                }
                else
                {
                    const char ch = kKeyRows[rr][c];
                    const bool wordStart = g_kbd.text.empty() || g_kbd.text.back() == ' ';
                    type(g_kbd.caseMode == 1 ? ch : g_kbd.caseMode == 2 ? (char)tolower(ch) : wordStart ? ch : (char)tolower(ch));
                }
            }
        }
    }
    ImGui::End();
}

void DrawConfirmPopup()
{
    if (!g_confirm.open)
        return;
    if (g_act.left || g_act.right || g_act.up || g_act.down)
        g_confirm.sel ^= 1;
    ImGuiIO &io = ImGui::GetIO();
    const float w = 520.0f * g_scale, h = 150.0f * g_scale;
    ImGui::SetNextWindowPos(ImVec2((io.DisplaySize.x - w) * 0.5f, (io.DisplaySize.y - h) * 0.5f));
    ImGui::SetNextWindowSize(ImVec2(w, h));
    ImGui::SetNextWindowFocus();
    ImGui::Begin("##confirm", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoMove);
    g_modalLists.push_back(ImGui::GetWindowDrawList());
    ImDrawList *dl = ImGui::GetWindowDrawList();
    const ImVec2 wp = ImGui::GetWindowPos();
    dl->AddRectFilled(wp, ImVec2(wp.x + w, wp.y + h), kPanelBg);
    dl->AddRectFilled(wp, ImVec2(wp.x + w, wp.y + 2.0f * g_scale), kBorder);
    ImGui::SetCursorPos(ImVec2(20.0f * g_scale, 20.0f * g_scale));
    ImGui::PushTextWrapPos(w - 20.0f * g_scale);
    ImGui::TextUnformatted(g_confirm.text.c_str());
    ImGui::PopTextWrapPos();
    int picked = -1;
    for (int b = 0; b < 2; ++b)
    {
        const float bw = 140.0f * g_scale, bh = 36.0f * g_scale;
        const float bx = wp.x + w - (2 - b) * (bw + 12.0f * g_scale) - 8.0f * g_scale, by = wp.y + h - bh - 16.0f * g_scale;
        ImGui::SetCursorScreenPos(ImVec2(bx, by));
        ImGui::PushID(b);
        if (ImGui::InvisibleButton("b", ImVec2(bw, bh)))
            picked = b;
        ImGui::PopID();
        const bool sel = g_confirm.sel == b;
        dl->AddRectFilled(ImVec2(bx, by), ImVec2(bx + bw, by + bh), sel ? IM_COL32(191, 140, 31, 170) : IM_COL32(255, 255, 255, 20));
        const char *t = b == 0 ? "Yes" : "No";
        const ImVec2 ts = ImGui::CalcTextSize(t);
        dl->AddText(ImVec2(bx + (bw - ts.x) * 0.5f, by + (bh - ts.y) * 0.5f), ImGui::GetColorU32(sel ? kGold : kText), t);
    }
    ImGui::End();
    if (g_act.accept)
        picked = g_confirm.sel;
    if (g_act.back)
        picked = 1;
    if (picked >= 0)
    {
        g_confirm.open = false;
        if (picked == 0 && g_confirm.onYes)
            g_confirm.onYes();
        else if (picked == 1 && g_confirm.onNo)
            g_confirm.onNo();
    }
}

// the shader precompile progress window (PrecompileTick)
void DrawPrecompilePopup()
{
    if (!g_pc.open)
        return;
    ImGuiIO &io = ImGui::GetIO();
    const float w = 580.0f * g_scale, h = 250.0f * g_scale;
    ImGui::SetNextWindowPos(ImVec2((io.DisplaySize.x - w) * 0.5f, (io.DisplaySize.y - h) * 0.5f));
    ImGui::SetNextWindowSize(ImVec2(w, h));
    ImGui::SetNextWindowFocus();
    ImGui::Begin("##precompile", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoMove);
    g_modalLists.push_back(ImGui::GetWindowDrawList());
    ImDrawList *dl = ImGui::GetWindowDrawList();
    const ImVec2 wp = ImGui::GetWindowPos();
    dl->AddRectFilled(wp, ImVec2(wp.x + w, wp.y + h), kPanelBg);
    dl->AddRectFilled(wp, ImVec2(wp.x + w, wp.y + 2.0f * g_scale), kBorder);
    ImGui::SetCursorPos(ImVec2(20.0f * g_scale, 18.0f * g_scale));
    if (g_fontHead)
        ImGui::PushFont(g_fontHead);
    ImGui::TextColored(kGold, "PREPARING SHADERS");
    if (g_fontHead)
        ImGui::PopFont();
    ImGui::SetCursorPosX(20.0f * g_scale);
    ImGui::PushTextWrapPos(w - 20.0f * g_scale);
    ImGui::TextColored(kDim, "Each map is loaded once so its shaders are compiled now instead of stuttering in your first "
                             "match. This runs once per update.");
    ImGui::PopTextWrapPos();
    const size_t shown = std::min(g_pc.index, g_pc.total ? g_pc.total - 1 : 0);
    const char *mapLabel = g_pc.total ? g_maps[g_pc.maps[shown]].label : "";
    const float mapFrac = g_pc.running ? std::clamp(g_pc.mapFraction, 0.0f, 1.0f) : (g_pc.index >= g_pc.total ? 1.0f : 0.0f);
    const float overall = g_pc.total ? std::clamp((static_cast<float>(g_pc.index) + (g_pc.running ? mapFrac : 0.0f)) /
                                                      static_cast<float>(g_pc.total), 0.0f, 1.0f)
                                     : 1.0f;
    const Uint64 now = SDL_GetTicks();
    const int totalSec = g_pc.startMs ? (int)((now - g_pc.startMs) / 1000) : 0;
    const int mapSec = g_pc.mapStarted ? (int)((now - g_pc.mapStarted) / 1000) : 0;
    const float bw = w - 40.0f * g_scale;

    // Primary overall progress bar
    ImGui::Dummy(ImVec2(0, 8.0f * g_scale));
    ImGui::SetCursorPosX(20.0f * g_scale);
    ImGui::TextColored(kText, "Overall: Map %d of %d (%d%%)   -   Elapsed %d:%02d",
                       (int)shown + 1, (int)g_pc.total, (int)(overall * 100.0f + 0.5f), totalSec / 60, totalSec % 60);
    ImGui::SetCursorPosX(20.0f * g_scale);
    {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float bh = 14.0f * g_scale;
        dl->AddRectFilled(p, ImVec2(p.x + bw, p.y + bh), IM_COL32(45, 14, 17, 220), 2.0f);
        dl->AddRectFilled(p, ImVec2(p.x + bw * overall, p.y + bh), kBorder, 2.0f);
        ImGui::Dummy(ImVec2(bw, bh + 8.0f * g_scale));
    }

    // Secondary granular per-map progress bar
    ImGui::SetCursorPosX(20.0f * g_scale);
    if (g_pc.itemsTotal > 0)
        ImGui::TextColored(kGold, "%s: %s  (%d / %d, %d%%)   -   %d:%02d",
                           mapLabel, g_pc.stage.c_str(), g_pc.itemsDone, g_pc.itemsTotal,
                           (int)(mapFrac * 100.0f + 0.5f), mapSec / 60, mapSec % 60);
    else
        ImGui::TextColored(kGold, "%s: %s  (%d%%)   -   %d:%02d",
                           mapLabel, g_pc.stage.c_str(), (int)(mapFrac * 100.0f + 0.5f), mapSec / 60, mapSec % 60);
    ImGui::SetCursorPosX(20.0f * g_scale);
    {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float bh = 10.0f * g_scale;
        dl->AddRectFilled(p, ImVec2(p.x + bw, p.y + bh), IM_COL32(45, 14, 17, 220), 2.0f);
        dl->AddRectFilled(p, ImVec2(p.x + bw * mapFrac, p.y + bh), IM_COL32(232, 178, 56, 255), 2.0f);
        ImGui::Dummy(ImVec2(bw, bh + 8.0f * g_scale));
    }

    ImGui::SetCursorPosX(20.0f * g_scale);
#ifdef __APPLE__
    const bool isMetal = g_store.GetGlobal("_renderer", "metal") == "metal";
    ImGui::TextColored(kDim, "[B] Skip     |     Renderer: %s",
                       isMetal ? "Metal (native)" : "Vulkan (DXVK + MoltenVK) - tip: Metal compiles ~10x faster");
#else
    ImGui::TextColored(kDim, "[B] Skip");
#endif
    ImGui::End();
    if (g_act.back)
        g_pc.skipAsked = true;
}

// ---------------------------------------------------------------------------------------------------------------------
// frame
void DrawFrame()
{
    ImGuiIO &io = ImGui::GetIO();
    g_modalLists.clear();
    const bool popup = g_list.open || g_kbd.open || g_confirm.open || g_pc.open || g_modsOpen;
    // keep popups' input from also driving the page under them
    Actions pageAct = g_act;
    if (popup)
        pageAct = Actions{};
    const Actions saved = g_act;
    g_act = pageAct;

    // menu / content focus
    if (!popup)
    {
        if (!g_inContent)
        {
            if (g_act.up)
                g_menuSel = (g_menuSel - 1 + kScreenCount) % kScreenCount;
            if (g_act.down)
                g_menuSel = (g_menuSel + 1) % kScreenCount;
            if (g_menuSel != (int)g_screen)
            {
                g_screen = (Screen)g_menuSel;
                g_rowSel = 0;
            }
            if (g_act.accept || g_act.right)
            {
                g_inContent = true;
                g_rowSel = 0;
                g_navScrollToSel = true;
                g_act.accept = g_act.right = false;
            }
            if (g_act.back)
                OpenConfirm("Quit BOZportable?", [] { g_running = false; });
        }
        else
        {
            if (g_act.up && g_rowCount > 0)
            {
                g_rowSel = (g_rowSel - 1 + g_rowCount) % g_rowCount;
                g_navScrollToSel = true;
            }
            if (g_act.down && g_rowCount > 0)
            {
                g_rowSel = (g_rowSel + 1) % g_rowCount;
                g_navScrollToSel = true;
            }
            if (g_act.back)
            {
                g_inContent = false;
                g_act.back = false;
            }
        }
        if (g_screen == Screen::Settings && (g_act.tabPrev || g_act.tabNext))
        {
            g_settingsTab = (g_settingsTab + (g_act.tabNext ? 1 : -1) + kSettingsTabCount) % kSettingsTabCount;
            g_rowSel = 0;
            g_inContent = true;
            g_navScrollToSel = true;
        }
        // Start on a pad that has not joined: join as the next local player (Play screen or anywhere)
        if (saved.start && saved.startPad && saved.startPad != g_lastPad)
        {
            bool already = false;
            for (int s = 1; s < 4; ++s)
                already |= g_joined[s] == saved.startPad;
            if (!already && JoinedCount() < 4)
            {
                g_joined[JoinedCount()] = saved.startPad;
                g_screen = Screen::Play;
                g_menuSel = 0;
                SetStatus("Player " + std::to_string(JoinedCount()) + " joined.");
            }
        }
        // B on a joined pad (not player 1's) leaves
        if (saved.back && saved.backPad && saved.backPad != g_lastPad && g_screen == Screen::Play)
        {
            for (int s = 1; s < 4; ++s)
                if (g_joined[s] == saved.backPad)
                {
                    for (int k = s; k < 3; ++k)
                        g_joined[k] = g_joined[k + 1], g_slotProfile[k] = g_slotProfile[k + 1];
                    g_joined[3] = 0;
                    g_slotProfile[3] = -1;
                    SetStatus("Player " + std::to_string(s + 1) + " left.");
                    g_inContent = true;
                }
        }
    }

    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(io.DisplaySize);
    ImGui::Begin("##root", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoBringToFrontOnFocus |
                     ImGuiWindowFlags_NoMove);
    ImDrawList *bg = ImGui::GetWindowDrawList();
    const ImVec2 ds = io.DisplaySize;
    bg->AddRectFilledMultiColor(ImVec2(0, 0), ds, IM_COL32(34, 10, 13, 255), IM_COL32(20, 6, 8, 255),
                                IM_COL32(10, 3, 4, 255), IM_COL32(26, 8, 10, 255));
    // the original main menu's flickering numbers (Settings > Display > Background Numbers)
    if (g_store.Get("_menunumbers") != "0" && !g_store.gameDir.empty())
    {
        bo1l::numbers::Start(g_store.gameDir);
        g_bgAnimating = bo1l::numbers::Draw(g_renderer, bg, ImVec2(0, 0), ds, g_scale);
    }
    else
        g_bgAnimating = false;
    const float margin = 28.0f * g_scale;
    const float menuW = (kCompact ? 200.0f : 285.0f) * g_scale;

    // title
    ImGui::SetCursorPos(ImVec2(margin, margin * 0.7f));
    ImGui::PushFont(g_fontHead, ImGui::GetStyle().FontSizeBase * 2.1f);
    ImGui::TextColored(kGold, "BLACK OPS ZOMBIES");
    ImGui::PopFont();
    ImGui::SetCursorPosX(margin);
    ImGui::TextColored(kDim, "Profile: %s", g_store.Active().name.c_str());

    // left menu
    const float menuTop = margin * 0.7f + 96.0f * g_scale;
    for (int i = 0; i < kScreenCount; ++i)
    {
        const float rh = (kCompact ? 52.0f : 46.0f) * g_scale;
        const ImVec2 p(margin, menuTop + i * (rh + 4.0f * g_scale));
        ImGui::SetCursorScreenPos(p);
        ImGui::PushID(2000 + i);
        const bool clicked = ImGui::InvisibleButton("m", ImVec2(menuW, rh));
        const bool hovered = ImGui::IsItemHovered();
        ImGui::PopID();
        if (clicked && !popup)
        {
            g_menuSel = i;
            g_screen = (Screen)i;
            g_inContent = true;
            g_rowSel = 0;
        }
        const bool sel = g_menuSel == i;
        if (sel)
        {
            bg->AddRectFilled(p, ImVec2(p.x + menuW, p.y + rh), g_inContent ? IM_COL32(110, 22, 26, 70) : kSelBg);
            bg->AddRectFilled(p, ImVec2(p.x + 4.0f * g_scale, p.y + rh), kBorder);
        }
        else if (hovered)
            bg->AddRectFilled(p, ImVec2(p.x + menuW, p.y + rh), kHoverBg);
        const float fs = ImGui::GetStyle().FontSizeBase * (kCompact ? 1.75f : 1.35f) * g_scale;
        bg->AddText(g_fontHead, fs, ImVec2(p.x + (kCompact ? 14.0f : 18.0f) * g_scale, p.y + (rh - fs) * 0.5f),
                    ImGui::GetColorU32(sel ? kGold : kText), kScreenNames[i]);
        if ((Screen)i == Screen::Updates && UpdateAvailableNow())
        {
            // a newer build on this channel: a dot after the name
            const float tw = g_fontHead->CalcTextSizeA(fs, FLT_MAX, 0.0f, kScreenNames[i]).x;
            const float r = 5.0f * g_scale;
            bg->AddCircleFilled(ImVec2(p.x + (kCompact ? 14.0f : 18.0f) * g_scale + tw + r + 10.0f * g_scale, p.y + rh * 0.5f),
                                r, ImGui::GetColorU32(kGold), 16);
        }
    }

    // content pane
    g_contentMin = ImVec2(margin * 2 + menuW, menuTop);
    g_contentMax = ImVec2(ds.x - margin, ds.y - margin - 26.0f * g_scale);
    bg->AddRectFilled(ImVec2(g_contentMin.x - 12.0f * g_scale, g_contentMin.y - 12.0f * g_scale),
                      ImVec2(g_contentMax.x + 12.0f * g_scale, g_contentMax.y + 12.0f * g_scale), g_bgAnimating ? IM_COL32(22, 8, 10, 175) : kPanelBg); // the numbers show through
    bg->AddRectFilled(ImVec2(g_contentMin.x - 12.0f * g_scale, g_contentMin.y - 12.0f * g_scale),
                      ImVec2(g_contentMax.x + 12.0f * g_scale, g_contentMin.y - 10.0f * g_scale), kBorder);
    ImGui::SetCursorScreenPos(g_contentMin);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(4.0f * g_scale, 4.0f * g_scale));
    ImGui::BeginChild("content", ImVec2(g_contentMax.x - g_contentMin.x, g_contentMax.y - g_contentMin.y), 0,
                      ImGuiWindowFlags_NoNav);
    if (g_rowCount > 0)
        g_rowSel = std::clamp(g_rowSel, 0, g_rowCount - 1);
    ImGui::PushTextWrapPos(0.0f); // the pages' text lines wrap at the pane's edge rather than run off it
    switch (g_screen)
    {
    case Screen::Play: DrawPlay(); break;
    case Screen::Lobby: DrawLobby(); break;
    case Screen::Profiles: DrawProfiles(); break;
    case Screen::Settings: DrawSettings(); break;
    case Screen::Files: DrawFiles(); break;
    case Screen::Updates: DrawUpdates(); break;
    case Screen::Quit: DrawQuit(); break;
    }
    ImGui::PopTextWrapPos();
    ImGui::Dummy(ImVec2(0, 10.0f * g_scale));
    ImGui::EndChild();
    ImGui::PopStyleVar();
    g_navScrollToSel = false;

    // bottom hint / status bar
    {
        const float y = ds.y - margin * 0.5f - ImGui::GetFontSize();
        std::string hint = g_inContent ? "[A] Select    [B] Back    [Left / Right] Change"
                                       : "[A] Open    [B] Quit    [Up / Down] Move";
        if (g_screen == Screen::Settings)
            hint += "    [LB / RB] Tabs";
        if (g_screen == Screen::Play)
            hint += "    [START] Join (other controllers)";
        bg->AddText(ImVec2(margin, y), ImGui::GetColorU32(kDim), hint.c_str());
        update::Status ust;
        const bool showStatus = SDL_GetTicks() < g_statusUntil && !g_status.empty();
        if (!showStatus && UpdateAvailableNow(&ust))
        {
            // (no other news there: the update waiting on this channel)
            const std::string t = "Update available on the " + ust.branch + " channel" +
                                  (ust.remoteCommit.empty() ? std::string() : " (" + ust.remoteCommit + ")") +
                                  ": see UPDATES";
            const ImVec2 hintSz = ImGui::CalcTextSize(hint.c_str());
            const ImVec2 sz = ImGui::CalcTextSize(t.c_str());
            if (margin + hintSz.x + 24.0f * g_scale + sz.x <= ds.x - margin)
            {
                const float r = 4.0f * g_scale;
                bg->AddCircleFilled(ImVec2(ds.x - margin - sz.x - r - 8.0f * g_scale, y + ImGui::GetFontSize() * 0.5f), r,
                                    ImGui::GetColorU32(kGold), 12);
                bg->AddText(ImVec2(ds.x - margin - sz.x, y), ImGui::GetColorU32(kGold), t.c_str());
            }
        }
        if (showStatus)
        {
            const ImVec2 hintSz = ImGui::CalcTextSize(hint.c_str());
            const float minX = margin + hintSz.x + 24.0f * g_scale;
            const float availW = (ds.x - margin) - minX;
            if (availW > 80.0f)
            {
                const ImVec2 sz = ImGui::CalcTextSize(g_status.c_str());
                if (sz.x <= availW)
                    bg->AddText(ImVec2(ds.x - margin - sz.x, y), ImGui::GetColorU32(kGold), g_status.c_str());
                else
                {
                    // longer than the room beside the button hints (it depends on the Launcher Scale): it scrolls,
                    // starting again whenever the text changes. A pause at the start, the text moving left at an
                    // even pace until its end shows, a pause there, then from the start again.
                    static std::string s_text;
                    static Uint64 s_start;
                    const Uint64 now = SDL_GetTicks();
                    if (s_text != g_status)
                    {
                        s_text = g_status;
                        s_start = now;
                    }
                    const float over = sz.x - availW;
                    const float speed = 70.0f * g_scale; // pixels a second
                    const double hold = 1500.0, travel = over / speed * 1000.0;
                    const double cycle = hold + travel + hold;
                    const double t = std::fmod((double)(now - s_start), cycle);
                    const float shift = t < hold ? 0.0f : t < hold + travel ? (float)((t - hold) / travel) * over : over;
                    g_animating = true; // drawn at the display's rate while it scrolls, not the idle ~10-30 fps
                    bg->PushClipRect(ImVec2(minX, y - 2.0f), ImVec2(ds.x - margin, y + ImGui::GetFontSize() + 4.0f), true);
                    bg->AddText(ImVec2(minX - shift, y), ImGui::GetColorU32(kGold), g_status.c_str());
                    bg->PopClipRect();
                }
            }
        }
    }
    ImGui::End();

    // popups get the real input only if a popup was already open at the start of the frame, so a button
    // press that just opened a popup doesn't immediately confirm/cancel it on the same frame
    g_act = popup ? saved : Actions{};
    DrawModifiersPopup();
    DrawConfirmPopup();
    DrawPrecompilePopup();
    DrawListPopup();
    DrawKeyboardPopup();
    g_act = Actions{};
}

// ---------------------------------------------------------------------------------------------------------------------
// events
void OpenPad(SDL_JoystickID id)
{
    if (FindPad(id))
        return;
    if (SDL_Gamepad *pad = SDL_OpenGamepad(id))
    {
        g_pads.push_back({ pad, id });
        Log("controller: %s", SDL_GetGamepadName(pad));
        if (!g_lastPad)
            g_lastPad = id;
    }
}

// while the game runs the launcher lets go of the controllers: on macOS an open HID controller can be held
// exclusively by this process, and the game would get no stick or button input
void ReleasePads()
{
    for (auto &p : g_pads)
        SDL_CloseGamepad(p.pad);
    g_pads.clear();
    g_lastPad = 0;
    SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
    Log("controllers released to the game");
}

void ReacquirePads()
{
    if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD))
        Log("controllers: %s", SDL_GetError());
    int n = 0;
    if (SDL_JoystickID *ids = SDL_GetGamepads(&n))
    {
        for (int i = 0; i < n; ++i)
            OpenPad(ids[i]);
        SDL_free(ids);
    }
    Log("controllers back from the game: %d open%s", (int)g_pads.size(),
        UnderGamescope() ? " (gamescope: presses taken without the focus)" : "");
}

void ClosePad(SDL_JoystickID id)
{
    for (size_t i = 0; i < g_pads.size(); ++i)
        if (g_pads[i].id == id)
        {
            SDL_CloseGamepad(g_pads[i].pad);
            g_pads.erase(g_pads.begin() + (long)i);
            break;
        }
    for (int s = 1; s < 4; ++s)
        if (g_joined[s] == id)
        {
            for (int k = s; k < 3; ++k)
                g_joined[k] = g_joined[k + 1];
            g_joined[3] = 0;
        }
    if (g_lastPad == id)
        g_lastPad = g_pads.empty() ? 0 : g_pads.front().id;
}

// another app is full screen in front of us (a game): leave its controller input alone
bool OtherAppFullscreen()
{
#ifdef _WIN32
    HWND ours = (HWND)SDL_GetPointerProperty(SDL_GetWindowProperties(g_window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
    HWND fg = GetForegroundWindow();
    if (!fg || fg == ours || fg == GetShellWindow() || fg == GetDesktopWindow())
        return false;
    RECT wr;
    MONITORINFO mi = { sizeof(mi) };
    if (!GetWindowRect(fg, &wr) || !GetMonitorInfoA(MonitorFromWindow(fg, MONITOR_DEFAULTTONEAREST), &mi))
        return false;
    return wr.left <= mi.rcMonitor.left && wr.top <= mi.rcMonitor.top && wr.right >= mi.rcMonitor.right &&
           wr.bottom >= mi.rcMonitor.bottom;
#else
    return false;
#endif
}

// a controller press while the launcher is not the focused window: bring it forward (unless a full-screen app is in
// front) and use the press only for that. True = drop this event.
bool PadNeedsFocus()
{
    if (SDL_GetWindowFlags(g_window) & SDL_WINDOW_INPUT_FOCUS)
        return false;
    // gamescope (SteamOS's game mode) shows one app at a time and doesn't always tell a window that comes back after a
    // match that it has the focus: every press was dropped (the d-pad dead, only Steam's own mouse and keys working)
    if (UnderGamescope())
        return false;
    static Uint64 s_lastRaise;
    const Uint64 now = SDL_GetTicks();
    if (!(SDL_GetWindowFlags(g_window) & SDL_WINDOW_HIDDEN) && !OtherAppFullscreen() && now - s_lastRaise > 500)
    {
        s_lastRaise = now;
        Log("controller: bringing the launcher forward");
        BringLauncherToFront();
    }
    return true;
}

void HandleEvent(const SDL_Event &e)
{
    switch (e.type)
    {
    case SDL_EVENT_QUIT:
        if (!g_childRunning)
            g_running = false;
        break;
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
        if (!g_childRunning)
            g_running = false;
        break;
    case SDL_EVENT_GAMEPAD_ADDED:
        OpenPad(e.gdevice.which);
        break;
    case SDL_EVENT_GAMEPAD_REMOVED:
        ClosePad(e.gdevice.which);
        break;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    {
        const SDL_JoystickID id = e.gbutton.which;
        if (PadNeedsFocus())
            break;
        // a pad that has joined as player 2..4 only joins / leaves; the rest navigate as player 1
        bool joinedOther = false;
        for (int s = 1; s < 4; ++s)
            joinedOther |= g_joined[s] == id;
        switch (e.gbutton.button)
        {
        case SDL_GAMEPAD_BUTTON_START:
            g_act.start = true;
            g_act.startPad = id;
            break;
        case SDL_GAMEPAD_BUTTON_EAST:
            g_act.backPad = id;
            if (!joinedOther)
                g_act.back = true;
            break;
        default:
            break;
        }
        if (joinedOther)
            break;
        // Start on a controller that is not player 1's is a join request (handled with the frame's input): it must not
        // become player 1 first, or the new controller replaced player 1 instead of joining as player 2
        if (g_lastPad && id != g_lastPad && FindPad(g_lastPad) &&
            (e.gbutton.button == SDL_GAMEPAD_BUTTON_START || PlayerOneLocked()))
            break;
        g_lastPad = id;
        switch (e.gbutton.button)
        {
        case SDL_GAMEPAD_BUTTON_RIGHT_STICK:
            // the pointer and the rows, swapped
            g_padPointer = !g_padPointer;
            if (g_padPointer)
            {
                SDL_WarpMouseInWindow(g_window, g_padPtr[0], g_padPtr[1]);
                SDL_ShowCursor();
            }
            break;
        case SDL_GAMEPAD_BUTTON_DPAD_UP: g_act.up = true; g_heldDpad = { 1, SDL_GetTicks() + 400 }; break;
        case SDL_GAMEPAD_BUTTON_DPAD_DOWN: g_act.down = true; g_heldDpad = { 2, SDL_GetTicks() + 400 }; break;
        case SDL_GAMEPAD_BUTTON_DPAD_LEFT: g_act.left = true; g_heldDpad = { 3, SDL_GetTicks() + 400 }; break;
        case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: g_act.right = true; g_heldDpad = { 4, SDL_GetTicks() + 400 }; break;
        case SDL_GAMEPAD_BUTTON_SOUTH: g_act.accept = true; g_act.acceptPad = id; break;
        case SDL_GAMEPAD_BUTTON_WEST: g_act.x = true; break;
        case SDL_GAMEPAD_BUTTON_NORTH: g_act.y = true; break;
        case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: g_act.tabPrev = true; break;
        case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: g_act.tabNext = true; break;
        default: break;
        }
        break;
    }
    case SDL_EVENT_GAMEPAD_BUTTON_UP:
        if (e.gbutton.button >= SDL_GAMEPAD_BUTTON_DPAD_UP && e.gbutton.button <= SDL_GAMEPAD_BUTTON_DPAD_RIGHT)
            g_heldDpad = {};
        break;
    case SDL_EVENT_KEY_DOWN:
    {
        const SDL_Keycode k = e.key.key;
        if (g_kbd.open)
        {
            if (k == SDLK_BACKSPACE || k == SDLK_DELETE)
                g_act.x = true;
            else if (k == SDLK_RETURN || k == SDLK_KP_ENTER)
                g_act.start = true;
            else if (k == SDLK_ESCAPE)
                g_act.back = true;
            else if (k == SDLK_UP || k == SDLK_DOWN || k == SDLK_LEFT || k == SDLK_RIGHT)
                PressDir(k == SDLK_UP ? 1 : k == SDLK_DOWN ? 2 : k == SDLK_LEFT ? 3 : 4);
            break;
        }
        switch (k)
        {
        case SDLK_UP: case SDLK_W: g_act.up = true; break;
        case SDLK_DOWN: case SDLK_S: g_act.down = true; break;
        case SDLK_LEFT: case SDLK_A: g_act.left = true; break;
        case SDLK_RIGHT: case SDLK_D: g_act.right = true; break;
        case SDLK_RETURN: case SDLK_KP_ENTER: case SDLK_SPACE: g_act.accept = true; break;
        case SDLK_ESCAPE: case SDLK_BACKSPACE: g_act.back = true; break;
        case SDLK_Q: case SDLK_PAGEUP: g_act.tabPrev = true; break;
        case SDLK_E: case SDLK_PAGEDOWN: g_act.tabNext = true; break;
        case SDLK_TAB:
            if (e.key.mod & SDL_KMOD_SHIFT)
                g_act.tabPrev = true;
            else
                g_act.tabNext = true;
            break;
        default: break;
        }
        break;
    }
    case SDL_EVENT_TEXT_INPUT:
        if (g_kbd.open && e.text.text)
            for (const char *c = e.text.text; *c; ++c)
                if ((unsigned char)*c >= 32 && (unsigned char)*c < 127 && g_kbd.text.size() < g_kbd.maxLen)
                    g_kbd.text += g_kbd.caseMode == 1 ? (char)toupper((unsigned char)*c) : *c;
        break;
    default:
        break;
    }
}

// a pointer driven by a controller (a headset's controllers come to the launcher as a gamepad): the right stick moves
// it (and brings it up), its trigger clicks; the left stick or the D-pad goes back to stepping through the rows (the
// pointer hidden). Clicking the right stick swaps between the two.
void PadPointer(Uint64 now)
{
    static Uint64 s_last;
    const float dt = s_last ? std::min(0.05f, (now - s_last) / 1000.0f) : 0.016f;
    s_last = now;
    int w = 0, h = 0;
    SDL_GetWindowSize(g_window, &w, &h);
    if (g_padPtr[0] < 0.0f)
    {
        g_padPtr[0] = w * 0.5f;
        g_padPtr[1] = h * 0.5f;
    }
    bool nav = false;
    for (PadState &p : g_pads)
    {
        const float rx = SDL_GetGamepadAxis(p.pad, SDL_GAMEPAD_AXIS_RIGHTX) / 32767.0f;
        const float ry = SDL_GetGamepadAxis(p.pad, SDL_GAMEPAD_AXIS_RIGHTY) / 32767.0f;
        const float lx = SDL_GetGamepadAxis(p.pad, SDL_GAMEPAD_AXIS_LEFTX) / 32767.0f;
        const float ly = SDL_GetGamepadAxis(p.pad, SDL_GAMEPAD_AXIS_LEFTY) / 32767.0f;
        const float rm = sqrtf(rx * rx + ry * ry);
        if (rm > 0.25f)
        {
            g_padPointer = true;
            // (faster the further it's pushed: fine near the middle, across the window in about a second at full)
            const float sp = (rm - 0.25f) / 0.75f;
            const float speed = (0.15f + 1.1f * sp * sp) * (float)std::max(w, h);
            g_padPtr[0] = std::clamp(g_padPtr[0] + rx / rm * speed * dt * sp, 0.0f, (float)w - 1.0f);
            g_padPtr[1] = std::clamp(g_padPtr[1] + ry / rm * speed * dt * sp, 0.0f, (float)h - 1.0f);
            SDL_WarpMouseInWindow(g_window, g_padPtr[0], g_padPtr[1]);
            SDL_ShowCursor();
        }
        if (sqrtf(lx * lx + ly * ly) > 0.6f)
            nav = true;
        if (g_padPointer)
        {
            const bool trig = SDL_GetGamepadAxis(p.pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > 16000;
            if (trig != g_padTrig)
            {
                ImGuiIO &io = ImGui::GetIO();
                io.AddMousePosEvent(g_padPtr[0], g_padPtr[1]);
                io.AddMouseButtonEvent(0, trig);
                g_padTrig = trig;
            }
        }
    }
    if (nav && g_padPointer && !g_padTrig)
        g_padPointer = false;
}

// left stick and held D-pad repeat
void PollHeld()
{
    const Uint64 now = SDL_GetTicks();
    PadPointer(now);
    if (!(SDL_GetWindowFlags(g_window) & SDL_WINDOW_INPUT_FOCUS))
    {
        // in the background: no stick navigation (a press brings the launcher forward first)
        g_heldDpad = {};
        for (PadState &p : g_pads)
            p.heldDir = 0;
        return;
    }
    if (g_heldDpad.dir && now >= g_heldDpad.next)
    {
        PressDir(g_heldDpad.dir);
        g_heldDpad.next = now + 110;
    }
    for (PadState &p : g_pads)
    {
        bool joinedOther = false;
        for (int s = 1; s < 4; ++s)
            joinedOther |= g_joined[s] == p.id;
        if (joinedOther || (PlayerOneLocked() && p.id != g_lastPad))
            continue;
        const int x = SDL_GetGamepadAxis(p.pad, SDL_GAMEPAD_AXIS_LEFTX);
        const int y = SDL_GetGamepadAxis(p.pad, SDL_GAMEPAD_AXIS_LEFTY);
        int dir = 0;
        if (std::abs(y) > 20000 && std::abs(y) >= std::abs(x))
            dir = y < 0 ? 1 : 2;
        else if (std::abs(x) > 20000)
            dir = x < 0 ? 3 : 4;
        if (dir != p.heldDir)
        {
            p.heldDir = dir;
            if (dir)
            {
                PressDir(dir);
                g_lastPad = p.id;
                p.nextRepeat = now + 400;
            }
        }
        else if (dir && now >= p.nextRepeat)
        {
            PressDir(dir);
            p.nextRepeat = now + 110;
        }
    }
}

void SaveScreenshot(const std::string &name)
{
    SDL_Surface *s = SDL_RenderReadPixels(g_renderer, nullptr);
    if (!s)
        return;
    const std::string path = (fs::path(g_store.launcherDir) / ("selftest_" + name + ".bmp")).string();
    SDL_SaveBMP(s, path.c_str());
    SDL_DestroySurface(s);
    Log("selftest: saved %s", path.c_str());
}

std::string ReadFirstLine(const fs::path &p)
{
    std::ifstream f(p);
    std::string l;
    std::getline(f, l);
    while (!l.empty() && (l.back() == '\r' || l.back() == '\n' || l.back() == ' '))
        l.pop_back();
    return l;
}
} // namespace

namespace bo1l::net
{
void LogLine(const char *line)
{
    Log("%s", line);
}
} // namespace bo1l::net

namespace
{
// push settings that the lobby thread needs when they change; poll push-to-talk
void SyncNet()
{
    static std::string s_name, s_voice, s_broker;
    static int s_players = -1;
    const std::string name = g_store.Active().name;
    const int players = JoinedCount();
    if (name != s_name || players != s_players)
    {
        s_name = name;
        s_players = players;
        net::SetIdentity(name, players);
    }
    const std::string voice = g_store.Get("_voicemode") + "|" + g_store.Get("_voicevolume") + "|" + g_store.Get("_micthreshold");
    if (voice != s_voice)
    {
        s_voice = voice;
        const std::string m = g_store.Get("_voicemode");
        net::SetVoice(m == "off" ? voice::Mode::Off : m == "open" ? voice::Mode::OpenMic : voice::Mode::PushToTalk,
                      (float)atof(g_store.Get("_voicevolume").c_str()), (float)atof(g_store.Get("_micthreshold").c_str()));
    }
    // Five's elevator muzak; silent (and its queue dropped) while the game runs
    Music_Update(g_store.gameDir, g_store.launcherDir, g_store.Get("_menumusic") != "0",
                 (float)atof(g_store.Get("_menumusicvolume").c_str()), g_childRunning);
    const std::string broker = BrokerText();
    if (broker != s_broker)
    {
        s_broker = broker;
        net::SetBroker(broker);
    }
    // push-to-talk while the launcher has focus (the game reports it during a match)
    static bool s_ptt;
    bool ptt = false;
    if (!g_childRunning && (SDL_GetWindowFlags(g_window) & SDL_WINDOW_INPUT_FOCUS) && !g_kbd.open)
    {
        const std::string b = g_store.Get("_pttbutton");
        if (b == "v" || b == "caps")
        {
            const bool *keys = SDL_GetKeyboardState(nullptr);
            ptt = keys[b == "v" ? SDL_SCANCODE_V : SDL_SCANCODE_CAPSLOCK];
        }
        else if (b == "mouse4")
            ptt = (SDL_GetMouseState(nullptr, nullptr) & SDL_BUTTON_X1MASK) != 0;
        else if (const PadState *p = FindPad(g_lastPad))
        {
            const SDL_GamepadButton btn = b == "dpad_down" ? SDL_GAMEPAD_BUTTON_DPAD_DOWN
                                          : b == "l3"      ? SDL_GAMEPAD_BUTTON_LEFT_STICK
                                                           : SDL_GAMEPAD_BUTTON_BACK;
            ptt = SDL_GetGamepadButton(p->pad, btn);
        }
    }
    if (ptt != s_ptt)
    {
        s_ptt = ptt;
        net::SetPushToTalk(ptt);
    }
}
} // namespace

// ---------------------------------------------------------------------------------------------------------------------
// Android: the game arguments the launcher's Play left (StartGame), for lin_main to start the game with
bool BO1_LauncherTakeHandoff(std::vector<std::string> &out)
{
    if (g_handoffArgs.empty())
        return false;
    out.swap(g_handoffArgs);
    return true;
}

bool BO1_LauncherShouldRun(const char *cmd)
{
    const std::string c = Lower(cmd ? cmd : "");
    if (c.find("bo1_launcher_selftest") != std::string::npos)
        return true;
    for (const char *k : { "+map", "+devmap", "connect", "bo1_launcherchild", "bo1_headless", "bo1_nolauncher",
                           "dedicated", "+exec" })
        if (c.find(k) != std::string::npos)
            return false;
    return true;
}

#ifdef __ANDROID__
// ---------------------------------------------------------------------------------------------------------------------
// Android: the second screen (two-screen handhelds; a phone with a display attached), and companion mode.
//
// The second screen shows a small launcher view of its own, on a thread of its own with its own ImGui context: a
// touch keyboard while something wants text (the launcher's name popup, the theater's YouTube search), else the
// lobby's players and who is talking. It is drawn by SDL's software renderer into a picture that and_companion.cpp
// copies to that screen (the GPU is the game's), and used by touch. The controller stays with the game.
//
// Companion mode: once the match starts the launcher's window closes (the game has the screen) and the launcher goes
// on beside the game on that thread: its network (lobby, voice, online co-op's tunnel) and Discord status.
#include "../android/and_companion.h"
#include <ctime>
#include <strings.h>

namespace
{
SDL_Surface *g_canvas;           // the second screen's picture
SDL_Renderer *g_bottomRenderer;  // the software renderer drawing it
ImGuiContext *g_bottomCtx;       // the second screen's ImGui context (current on its thread only)
ImFont *g_bottomFontBody, *g_bottomFontHead;
std::atomic<bool> g_bottomRunning{ false };
std::map<char, SDL_Texture *> g_perkTex; // the perks' HUD icons on the second screen's renderer (null: not found)

SDL_Texture *PerkIcon(char letter)
{
    auto it = g_perkTex.find(letter);
    if (it != g_perkTex.end())
        return it->second;
    SDL_Texture *tex = nullptr;
    const char *mat = BO1_BottomPerkMaterial(letter);
    int w = 0, h = 0;
    std::vector<uint8_t> rgba;
    if (mat && g_bottomRenderer && mapimage::ReadGameImage(g_store.gameDir, mat, w, h, rgba) && w > 0 && h > 0)
    {
        tex = SDL_CreateTexture(g_bottomRenderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, w, h);
        if (tex)
        {
            SDL_UpdateTexture(tex, nullptr, rgba.data(), w * 4);
            SDL_SetTextureScaleMode(tex, SDL_SCALEMODE_LINEAR);
            SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
        }
    }
    Log("second screen: perk icon %c (%s): %s", letter, mat ? mat : "?", tex ? "loaded" : "not found");
    g_perkTex[letter] = tex;
    return tex;
}

bool BottomMakeRenderer(int w, int h)
{
    for (auto &kv : g_perkTex)
        if (kv.second)
            SDL_DestroyTexture(kv.second);
    g_perkTex.clear();
    if (g_bottomRenderer)
    {
        ImGui_ImplSDLRenderer3_Shutdown();
        SDL_DestroyRenderer(g_bottomRenderer);
        g_bottomRenderer = nullptr;
    }
    if (g_canvas)
        SDL_DestroySurface(g_canvas);
    g_canvas = SDL_CreateSurface(w, h, SDL_PIXELFORMAT_RGBA32);
    if (!g_canvas)
        return false;
    g_bottomRenderer = SDL_CreateSoftwareRenderer(g_canvas);
    if (!g_bottomRenderer)
        return false;
    ImGui_ImplSDLRenderer3_Init(g_bottomRenderer);
    Log("second screen: %dx%d", w, h);
    return true;
}

// one finger works the second screen as a mouse
void BottomTouchInput(bool *touched)
{
    ImGuiIO &io = ImGui::GetIO();
    BO1And_CompanionTouch t;
    while (BO1And_CompanionPopTouch(&t))
    {
        *touched = true;
        io.AddMouseSourceEvent(ImGuiMouseSource_TouchScreen);
        io.AddMousePosEvent(t.x, t.y);
        if (t.action == 0)
            io.AddMouseButtonEvent(0, true);
        else if (t.action == 1)
            io.AddMouseButtonEvent(0, false);
        else if (t.action == 3)
        {
            io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
            io.AddMouseButtonEvent(0, false);
        }
    }
}

// a touch button: a rounded panel with its label; true when tapped
bool BottomButton(const char *id, const char *label, ImVec2 pos, ImVec2 size, bool lit = false, ImFont *font = nullptr)
{
    ImGui::SetCursorScreenPos(pos);
    const bool hit = ImGui::InvisibleButton(id, size);
    const bool held = ImGui::IsItemActive();
    ImDrawList *dl = ImGui::GetWindowDrawList();
    const ImVec2 p1(pos.x + size.x, pos.y + size.y);
    const ImU32 bg = held ? IM_COL32(191, 140, 31, 220) : lit ? IM_COL32(120, 32, 36, 235) : IM_COL32(70, 18, 22, 235);
    dl->AddRectFilled(pos, p1, bg, 8.0f);
    dl->AddRect(pos, p1, IM_COL32(199, 153, 46, held ? 255 : 90), 8.0f, 0, 1.5f);
    ImFont *f = font ? font : g_bottomFontBody;
    const float fs = std::min(size.y * 0.46f, 34.0f);
    const ImVec2 ts = f->CalcTextSizeA(fs, FLT_MAX, 0.0f, label);
    dl->AddText(f, fs, ImVec2(pos.x + (size.x - ts.x) * 0.5f, pos.y + (size.y - ts.y) * 0.5f), IM_COL32(245, 240, 240, 255),
                label);
    return hit;
}

// the touch keyboard, for whoever wants text now
void BottomKeyboard(int asker, const std::string &title, const std::string &text, ImVec2 size)
{
    static bool s_shift, s_symbols;
    ImDrawList *dl = ImGui::GetWindowDrawList();
    const float m = size.x * 0.02f;
    // title and the text so far
    dl->AddText(g_bottomFontHead, 30.0f, ImVec2(m, m), ImGui::GetColorU32(kGold), title.c_str());
    const float fieldY = m + 42.0f, fieldH = 64.0f;
    dl->AddRectFilled(ImVec2(m, fieldY), ImVec2(size.x - m, fieldY + fieldH), IM_COL32(255, 255, 255, 22), 8.0f);
    {
        const bool caret = (SDL_GetTicks() / 500) % 2 == 0;
        std::string shown = text + (caret ? "|" : " ");
        const float fs = 34.0f, maxW = size.x - 4 * m;
        while (shown.size() > 1 && g_bottomFontBody->CalcTextSizeA(fs, FLT_MAX, 0.0f, shown.c_str()).x > maxW)
            shown.erase(0, 1); // a long line shows its end (where the typing is)
        dl->AddText(g_bottomFontBody, fs, ImVec2(2 * m, fieldY + (fieldH - fs) * 0.5f), ImGui::GetColorU32(kText),
                    shown.c_str());
    }
    static const char *kLetters[4] = { "1234567890", "qwertyuiop", "asdfghjkl'", "zxcvbnm,.?" };
    static const char *kSymbols[4] = { "1234567890", "/:-_=&%#@+", "()[]!\"*;$~", "<>{}|\\^,.?" };
    const char *const *rows = s_symbols ? kSymbols : kLetters;
    const float top = fieldY + fieldH + m, gap = size.x * 0.008f;
    const float keyW = (size.x - 2 * m - 9 * gap) / 10.0f;
    const float keyH = (size.y - top - m - 4 * gap) / 5.0f;
    int sent = 0;
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 10; ++c)
        {
            char ch = rows[r][c];
            if (!s_symbols && s_shift && ch >= 'a' && ch <= 'z')
                ch = (char)toupper(ch);
            const char label[2] = { ch, 0 };
            char id[16];
            snprintf(id, sizeof(id), "##k%d_%d", r, c);
            ImGui::PushID(id);
            if (BottomButton(id, label, ImVec2(m + c * (keyW + gap), top + r * (keyH + gap)), ImVec2(keyW, keyH)))
            {
                BO1_BottomPushKey(asker, (unsigned char)ch);
                if (s_shift)
                    s_shift = false;
                ++sent;
            }
            ImGui::PopID();
        }
    // bottom row: Shift, symbols, Space, Paste, Delete, Cancel, Enter (widths in keys)
    const float y = top + 4 * (keyH + gap);
    float x = m;
    auto key = [&](const char *id, const char *label, float keys, bool lit = false) {
        const float w = keys * keyW + (keys - 1) * gap;
        const bool hit = BottomButton(id, label, ImVec2(x, y), ImVec2(w, keyH), lit);
        x += w + gap;
        return hit;
    };
    if (key("##shift", "Shift", 1.0f, s_shift))
        s_shift = !s_shift;
    if (key("##sym", s_symbols ? "abc" : "#+=", 1.0f, s_symbols))
        s_symbols = !s_symbols;
    if (key("##space", "Space", 3.0f))
        BO1_BottomPushKey(asker, ' ');
    if (key("##paste", "Paste", 1.0f))
        BO1_BottomPushKey(asker, BO1_BOTTOMKEY_PASTE);
    if (key("##del", "Del", 1.0f))
        BO1_BottomPushKey(asker, BO1_BOTTOMKEY_BACKSPACE);
    if (key("##cancel", "Cancel", 1.0f))
        BO1_BottomPushKey(asker, BO1_BOTTOMKEY_CANCEL);
    if (key("##enter", asker == BO1_BOTTOM_GAME ? "Search" : "Done", 2.0f, true))
        BO1_BottomPushKey(asker, BO1_BOTTOMKEY_ENTER);
}

// the top strip: the time and the battery
float BottomStatusBar(ImVec2 size)
{
    ImDrawList *dl = ImGui::GetWindowDrawList();
    const float h = 44.0f, m = size.x * 0.03f;
    dl->AddRectFilled(ImVec2(0, 0), ImVec2(size.x, h), IM_COL32(0, 0, 0, 120));
    char clock[16] = "";
    {
        const time_t t = time(nullptr);
        struct tm lt;
        if (localtime_r(&t, &lt))
            strftime(clock, sizeof(clock), "%H:%M", &lt);
    }
    dl->AddText(g_bottomFontBody, 28.0f, ImVec2(m, (h - 28.0f) * 0.5f), ImGui::GetColorU32(kText), clock);
    int pct = -1;
    const SDL_PowerState ps = SDL_GetPowerInfo(nullptr, &pct);
    if (pct >= 0)
    {
        const bool charging = ps == SDL_POWERSTATE_CHARGING || ps == SDL_POWERSTATE_CHARGED;
        // a battery outline with its fill (red when low, green while charging)
        const float bw = 44.0f, bh = 22.0f;
        const ImVec2 b0(size.x - m - bw - 4.0f, (h - bh) * 0.5f), b1(b0.x + bw, b0.y + bh);
        dl->AddRect(b0, b1, IM_COL32(230, 225, 225, 255), 3.0f, 0, 2.0f);
        dl->AddRectFilled(ImVec2(b1.x, b0.y + bh * 0.3f), ImVec2(b1.x + 4.0f, b1.y - bh * 0.3f), IM_COL32(230, 225, 225, 255));
        const ImU32 fill = charging ? IM_COL32(80, 220, 110, 255) : pct <= 15 ? IM_COL32(230, 60, 50, 255) : IM_COL32(230, 225, 225, 255);
        dl->AddRectFilled(ImVec2(b0.x + 3.0f, b0.y + 3.0f), ImVec2(b0.x + 3.0f + (bw - 6.0f) * pct / 100.0f, b1.y - 3.0f), fill, 1.5f);
        char t[16];
        snprintf(t, sizeof(t), "%s%d%%", charging ? "+" : "", pct);
        const ImVec2 ts = g_bottomFontBody->CalcTextSizeA(28.0f, FLT_MAX, 0.0f, t);
        dl->AddText(g_bottomFontBody, 28.0f, ImVec2(b0.x - 12.0f - ts.x, (h - 28.0f) * 0.5f), ImGui::GetColorU32(kText), t);
    }
    return h;
}

// the theater's "now playing" as a ticker: a tag, the title (and what is queued) scrolling, the time and a progress bar
void BottomTicker(const BO1BottomTheater &t, ImVec2 p0, ImVec2 p1)
{
    ImDrawList *dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p0, p1, IM_COL32(8, 8, 10, 235));
    dl->AddRectFilled(p0, ImVec2(p1.x, p0.y + 2.0f), IM_COL32(217, 36, 28, 255));
    const float h = p1.y - p0.y, m = 14.0f;
    // tag
    const char *tag = !t.status.empty() ? "THEATER" : "NOW PLAYING";
    const ImVec2 ts = g_bottomFontHead->CalcTextSizeA(22.0f, FLT_MAX, 0.0f, tag);
    const ImVec2 t0(p0.x + m, p0.y + 10.0f), t1(t0.x + ts.x + 16.0f, t0.y + 30.0f);
    dl->AddRectFilled(t0, t1, IM_COL32(217, 36, 28, 255), 4.0f);
    dl->AddText(g_bottomFontHead, 22.0f, ImVec2(t0.x + 8.0f, t0.y + (30.0f - ts.y) * 0.5f), IM_COL32(255, 255, 255, 255), tag);
    // time and volume on the right
    std::string right;
    if (t.status.empty() && t.playing)
    {
        char b[48];
        const int total = t.elapsed + t.remaining;
        snprintf(b, sizeof(b), "%d:%02d / %d:%02d", t.elapsed / 60, t.elapsed % 60, total / 60, total % 60);
        right = b;
        if (!t.volume.empty())
            right += "   " + t.volume;
    }
    const ImVec2 rs = g_bottomFontBody->CalcTextSizeA(24.0f, FLT_MAX, 0.0f, right.c_str());
    const float rx = p1.x - m - rs.x;
    dl->AddText(g_bottomFontBody, 24.0f, ImVec2(rx, t0.y + (30.0f - rs.y) * 0.5f), ImGui::GetColorU32(kDim), right.c_str());
    // the scrolling line between them
    std::string line = !t.status.empty() ? t.status : t.title;
    if (!t.queued.empty())
        line += "      Queued: " + t.queued;
    const float lx0 = t1.x + 14.0f, lx1 = rx - 18.0f;
    const float fs = 28.0f;
    const float lw = g_bottomFontBody->CalcTextSizeA(fs, FLT_MAX, 0.0f, line.c_str()).x;
    const float ly = t0.y + (30.0f - fs) * 0.5f;
    dl->PushClipRect(ImVec2(lx0, p0.y), ImVec2(lx1, p1.y), true);
    if (lw <= lx1 - lx0)
        dl->AddText(g_bottomFontBody, fs, ImVec2(lx0, ly), ImGui::GetColorU32(kText), line.c_str());
    else
    {
        // a continuous scroll, the line followed by a gap and itself again
        const float gap = 80.0f, cycle = lw + gap;
        const float shift = std::fmod((float)SDL_GetTicks() * 0.06f, cycle);
        dl->AddText(g_bottomFontBody, fs, ImVec2(lx0 - shift, ly), ImGui::GetColorU32(kText), line.c_str());
        dl->AddText(g_bottomFontBody, fs, ImVec2(lx0 - shift + cycle, ly), ImGui::GetColorU32(kText), line.c_str());
    }
    dl->PopClipRect();
    // progress
    if (t.status.empty() && t.playing)
    {
        const int total = t.elapsed + t.remaining;
        const float frac = total > 0 ? std::min(1.0f, (float)t.elapsed / (float)total) : 0.0f;
        const ImVec2 b0(p0.x + m, p1.y - 16.0f), b1(p1.x - m, p1.y - 10.0f);
        dl->AddRectFilled(b0, b1, IM_COL32(64, 64, 70, 255), 3.0f);
        dl->AddRectFilled(b0, ImVec2(b0.x + (b1.x - b0.x) * frac, b1.y), IM_COL32(217, 36, 28, 255), 3.0f);
    }
    (void)h;
}

// the players: in a match the game's (health, downed), with the lobby's voice (who is talking, mute); else the lobby
// the second screen's health bar for one player: it eases to the health (quickly down, more slowly back up as health
// comes back), a pale chunk shows the damage just taken and drains after a moment, a hit flashes and shakes it, health
// coming back runs a sheen along it, the colour runs from the player's own to red as the hits left run out, and the
// segments are the hits the player can take (a zombie hit's share of the maximum health; lost ones darker)
struct BottomHpAnim
{
    float shown = -1.0f, trail = -1.0f;
    Uint64 hitAt = 0, trailHold = 0, healAt = 0, last = 0;
    float shake = 0.0f;
};
std::atomic<bool> g_bottomAnimating{ false };

void BottomHealthBar(ImDrawList *dl, const std::string &key, ImVec2 h0, ImVec2 h1, int hpPct, int maxHp, int hit,
                     ImU32 slotCol)
{
    static std::unordered_map<std::string, BottomHpAnim> s_anim;
    BottomHpAnim &a = s_anim[key];
    const Uint64 now = SDL_GetTicks();
    const float dt = a.last ? std::clamp((float)(now - a.last) / 1000.0f, 0.0f, 0.25f) : 0.0f;
    a.last = now;
    const float target = std::clamp(hpPct / 100.0f, 0.0f, 1.0f);
    if (a.shown < 0.0f)
        a.shown = a.trail = target;
    if (target < a.shown - 0.004f && (a.hitAt == 0 || now - a.hitAt > 120))
    {
        a.hitAt = now;
        a.trailHold = now + 450;
        a.shake = 1.0f;
    }
    if (target > a.shown + 0.004f)
        a.healAt = now;
    // down in about a sixth of a second, up over about half a second
    const float rate = target < a.shown ? 14.0f : 4.5f;
    a.shown += (target - a.shown) * std::min(1.0f, dt * rate);
    if (fabsf(target - a.shown) < 0.002f)
        a.shown = target;
    if (a.trail < a.shown)
        a.trail = a.shown;
    else if (now > a.trailHold)
        a.trail = std::max(a.shown, a.trail - dt * 0.9f);
    a.shake = std::max(0.0f, a.shake - dt * 4.0f);

    const float hp = target * (float)maxHp;
    const int hitsLeft0 = hp <= 0.0f ? 0 : std::max(1, (int)ceilf(hp / (float)std::max(1, hit) - 0.001f));
    // hits left, after the bar's right end
    char hitsText[32];
    snprintf(hitsText, sizeof(hitsText), hitsLeft0 == 1 ? "1 hit" : "%d hits", hitsLeft0);
    const float labelFs = std::clamp((h1.y - h0.y) * 0.95f, 18.0f, 26.0f);
    const ImVec2 labelSz = g_bottomFontBody->CalcTextSizeA(labelFs, FLT_MAX, 0.0f, "8 hits");
    h1.x -= labelSz.x + 14.0f;
    const float w = h1.x - h0.x;
    const float seg = std::clamp((float)hit / (float)std::max(1, maxHp), 0.0f, 1.0f);
    const int hits = std::max(1, (int)ceilf((float)maxHp / (float)std::max(1, hit) - 0.001f));
    const int hitsLeft = hp <= 0.0f ? 0 : std::max(1, (int)ceilf(hp / (float)std::max(1, hit) - 0.001f));
    // shake: a few pixels side to side, dying away
    const float sx = a.shake > 0.0f ? sinf((float)now * 0.09f) * 6.0f * a.shake : 0.0f;
    h0.x += sx;
    h1.x += sx;

    dl->AddRectFilled(h0, h1, IM_COL32(30, 30, 30, 230), 4.0f);
    // the damage just taken
    if (a.trail > a.shown + 0.001f)
        dl->AddRectFilled(ImVec2(h0.x + w * a.shown, h0.y), ImVec2(h0.x + w * a.trail, h1.y), IM_COL32(255, 215, 190, 220), 4.0f);
    // the fill: the player's colour towards orange and red as the hits left run out
    const ImVec4 sc = ImGui::ColorConvertU32ToFloat4(slotCol);
    const float danger = hits > 1 ? std::clamp(1.0f - (float)(hitsLeft - 1) / (float)(hits - 1), 0.0f, 1.0f) : (hitsLeft <= 1 ? 1.0f : 0.0f);
    const ImVec4 red(0.93f, 0.26f, 0.18f, 1.0f), orange(0.97f, 0.62f, 0.20f, 1.0f);
    auto ImLerp = [](const ImVec4 &x, const ImVec4 &y, float t) {
        return ImVec4(x.x + (y.x - x.x) * t, x.y + (y.y - x.y) * t, x.z + (y.z - x.z) * t, x.w + (y.w - x.w) * t);
    };
    ImVec4 c = danger < 0.5f ? ImLerp(sc, orange, danger * 2.0f * 0.7f) : ImLerp(ImLerp(sc, orange, 0.7f), red, (danger - 0.5f) * 2.0f);
    const float sinceHit = a.hitAt ? (float)(now - a.hitAt) / 1000.0f : 10.0f;
    if (sinceHit < 0.25f) // the hit's flash
        c = ImLerp(ImVec4(1, 1, 1, 1), c, sinceHit / 0.25f);
    const float fx = h0.x + w * a.shown;
    if (a.shown > 0.0f)
        dl->AddRectFilled(h0, ImVec2(fx, h1.y), ImGui::ColorConvertFloat4ToU32(c), 4.0f);
    // health coming back: a sheen running along the fill
    if (now - a.healAt < 600 && a.shown > 0.02f)
    {
        const float t = fmodf((float)now / 700.0f, 1.0f);
        const float cx = h0.x + (fx - h0.x) * t, half = std::max(10.0f, w * 0.05f);
        const float l = std::max(h0.x, cx - half), rr = std::min(fx, cx + half);
        if (rr > l)
        {
            dl->AddRectFilledMultiColor(ImVec2(l, h0.y), ImVec2(cx, h1.y), IM_COL32(255, 255, 255, 0), IM_COL32(255, 255, 255, 110),
                                        IM_COL32(255, 255, 255, 110), IM_COL32(255, 255, 255, 0));
            if (rr > cx)
                dl->AddRectFilledMultiColor(ImVec2(cx, h0.y), ImVec2(rr, h1.y), IM_COL32(255, 255, 255, 110), IM_COL32(255, 255, 255, 0),
                                            IM_COL32(255, 255, 255, 0), IM_COL32(255, 255, 255, 110));
        }
    }
    // segments: one per hit the player can take, measured from the right (a hit takes the bar's right end); the lost
    // ones outlined
    if (seg > 0.0f && seg < 1.0f && hits <= 16)
    {
        for (int k = 1; k < hits; ++k)
        {
            const float x = h0.x + w * std::max(0.0f, 1.0f - seg * (float)k);
            dl->AddRectFilled(ImVec2(x - 1.5f, h0.y), ImVec2(x + 1.5f, h1.y), IM_COL32(12, 6, 8, 255));
        }
        for (int k = 0; k < hits - hitsLeft; ++k)
        {
            const float x1 = h0.x + w * std::max(0.0f, 1.0f - seg * (float)k) - 1.5f;
            const float x0 = std::max(fx, h0.x + w * std::max(0.0f, 1.0f - seg * (float)(k + 1)) + 1.5f);
            if (x1 > x0 + 2.0f)
                dl->AddRect(ImVec2(x0, h0.y + 1.0f), ImVec2(x1, h1.y - 1.0f), IM_COL32(255, 255, 255, 30), 2.0f);
        }
    }
    // the last hit: a red pulse round the bar
    if (hitsLeft == 1)
    {
        const float pulse = 0.5f + 0.5f * sinf((float)now * 0.012f);
        dl->AddRect(ImVec2(h0.x - 2.0f, h0.y - 2.0f), ImVec2(h1.x + 2.0f, h1.y + 2.0f), IM_COL32(255, 60, 40, (int)(90 + 150 * pulse)), 5.0f, 0, 3.0f);
    }
    {
        const ImVec2 ts = g_bottomFontBody->CalcTextSizeA(labelFs, FLT_MAX, 0.0f, hitsText);
        const ImU32 lc = hitsLeft <= 1 ? IM_COL32(255, 110, 90, 255) : IM_COL32(235, 225, 225, 255);
        dl->AddText(g_bottomFontBody, labelFs, ImVec2(h1.x - sx + 14.0f + labelSz.x - ts.x, (h0.y + h1.y - ts.y) * 0.5f), lc, hitsText);
    }
    if (a.shown != target || a.trail > a.shown || a.shake > 0.0f || now - a.healAt < 600 || sinceHit < 0.3f || hitsLeft == 1)
        g_bottomAnimating = true;
}

void BottomPlayers(ImVec2 size)
{
    ImDrawList *dl = ImGui::GetWindowDrawList();
    const float m = size.x * 0.03f;
    float y = BottomStatusBar(size) + m * 0.6f;
    const net::View v = net::GetView();
    const bool lobby = v.phase != net::Phase::Idle && !v.members.empty();
    std::vector<BO1BottomPlayer> team;
    const bool inMatch = BO1_BottomGetTeam(&team);
    const std::string head = inMatch ? (lobby ? "Co-op match" : "Solo match") : lobby ? "Lobby" : "BOZportable";
    dl->AddText(g_bottomFontHead, 36.0f, ImVec2(m, y), ImGui::GetColorU32(kGold), head.c_str());
    {
        std::string sub;
        if (g_companion && !g_childMap.empty())
            sub = MapLabel(g_childMap);
        else if (lobby && !v.map.empty())
            sub = MapLabel(v.map);
        if (lobby && !v.code.empty())
            sub += (sub.empty() ? "" : "   ") + std::string("Room ") + v.code;
        const ImVec2 hs = g_bottomFontHead->CalcTextSizeA(36.0f, FLT_MAX, 0.0f, head.c_str());
        dl->AddText(g_bottomFontBody, 24.0f, ImVec2(m + hs.x + 18.0f, y + 8.0f), ImGui::GetColorU32(kDim), sub.c_str());
    }
    // your microphone
    {
        const bool mic = v.micTalking;
        const ImVec2 c(size.x - m - 14.0f, y + 18.0f);
        dl->AddCircleFilled(c, 12.0f, mic ? IM_COL32(80, 220, 110, 255) : IM_COL32(90, 70, 70, 255));
        const char *t = mic ? "Talking" : "Mic";
        const ImVec2 ts = g_bottomFontBody->CalcTextSizeA(24.0f, FLT_MAX, 0.0f, t);
        dl->AddText(g_bottomFontBody, 24.0f, ImVec2(c.x - 22.0f - ts.x, c.y - ts.y * 0.5f), ImGui::GetColorU32(kText), t);
    }
    y += 52.0f;

    // one row per player: colour chip, name, health bar (match), talking light and mute (lobby)
    struct Row
    {
        std::string name;
        int hp = -1;
        bool downed = false, you = false, host = false, talking = false, muted = false, hasHp = false;
        int slot = 0, memberId = -1, pingMs = -1, extra = 0;
        int maxHp = 100, hit = 50;
        std::string perks;
    };
    std::vector<Row> rows;
    auto member = [&](const std::string &name) -> const net::Member * {
        for (const net::Member &mm : v.members)
            if (!mm.name.empty() && strcasecmp(mm.name.c_str(), name.c_str()) == 0)
                return &mm;
        return nullptr;
    };
    if (inMatch)
        for (const BO1BottomPlayer &p : team)
        {
            Row r;
            r.name = p.name;
            r.hp = p.hp;
            r.maxHp = p.maxHp > 0 ? p.maxHp : 100;
            r.hit = p.hit > 0 ? p.hit : 50;
            r.hasHp = true;
            r.downed = p.downed;
            r.you = p.you;
            r.slot = p.slot;
            r.perks = p.perks;
            if (const net::Member *mm = member(p.name))
            {
                r.talking = mm->talking || (mm->you && v.micTalking);
                r.muted = mm->muted;
                r.host = mm->host;
                r.memberId = mm->you ? -1 : mm->id;
                r.pingMs = mm->you ? -1 : mm->pingMs;
            }
            rows.push_back(r);
        }
    else if (lobby)
        for (const net::Member &mm : v.members)
        {
            Row r;
            r.name = mm.name.empty() ? "Player" : mm.name;
            r.you = mm.you;
            r.host = mm.host;
            r.talking = mm.talking || (mm.you && v.micTalking);
            r.muted = mm.muted;
            r.memberId = mm.you ? -1 : mm.id;
            r.pingMs = mm.you ? -1 : mm.pingMs;
            r.extra = mm.localPlayers - 1;
            rows.push_back(r);
        }
    else
    {
        Row r;
        r.name = g_store.Active().name;
        r.you = true;
        rows.push_back(r);
    }
    static const ImU32 kSlot[4] = { IM_COL32(255, 255, 255, 255), IM_COL32(125, 207, 237, 255), IM_COL32(245, 201, 79, 255),
                                    IM_COL32(130, 237, 135, 255) };
    // the theater's ticker along the bottom
    BO1BottomTheater theater;
    const bool ticker = BO1_BottomGetTheater(&theater);
    const float tickerH = ticker ? 70.0f : 0.0f;
    const float bottomY = size.y - tickerH;
    if (ticker)
        BottomTicker(theater, ImVec2(0.0f, bottomY), ImVec2(size.x, size.y));
    const float rowH = std::min(110.0f, (bottomY - y - m) / (float)std::max<size_t>(4, rows.size()));
    const float pulse = 0.5f + 0.5f * sinf((float)SDL_GetTicks() * 0.008f);
    for (const Row &r : rows)
    {
        if (y + rowH > bottomY - m * 0.5f + 1.0f)
            break;
        const ImVec2 p0(m, y), p1(size.x - m, y + rowH - 10.0f);
        const float rh = p1.y - p0.y;
        dl->AddRectFilled(p0, p1, r.downed ? IM_COL32(110, 20, 20, (int)(150 + 80 * pulse)) : IM_COL32(70, 18, 22, 210), 10.0f);
        if (r.talking)
            dl->AddRect(p0, p1, IM_COL32(80, 220, 110, 255), 10.0f, 0, 3.0f);
        // colour chip (the player's place) and talking light
        dl->AddRectFilled(ImVec2(p0.x + 10.0f, p0.y + 10.0f), ImVec2(p0.x + 18.0f, p1.y - 10.0f), kSlot[r.slot & 3], 3.0f);
        dl->AddCircleFilled(ImVec2(p0.x + 40.0f, p0.y + rh * 0.5f), 10.0f,
                            r.talking ? IM_COL32(80, 220, 110, 255) : IM_COL32(100, 75, 75, 255));
        std::string name = r.name;
        if (r.extra > 0)
            name += " +" + std::to_string(r.extra);
        const float nameY = r.hasHp ? p0.y + rh * 0.12f : p0.y + (rh - 34.0f) * 0.5f;
        dl->AddText(g_bottomFontHead, 34.0f, ImVec2(p0.x + 62.0f, nameY), ImGui::GetColorU32(kText), name.c_str());
        // perks: a badge in each perk's colour after the name
        if (!r.perks.empty())
        {
            float px = p0.x + 62.0f + g_bottomFontHead->CalcTextSizeA(34.0f, FLT_MAX, 0.0f, name.c_str()).x + 16.0f;
            const float bs = 34.0f;
            for (char c : r.perks)
            {
                ImU32 col = IM_COL32(150, 150, 150, 255);
                switch (c)
                {
                case 'J': col = IM_COL32(200, 40, 40, 255); break;   // Juggernog
                case 'Q': col = IM_COL32(70, 150, 230, 255); break;  // Quick Revive
                case 'S': col = IM_COL32(60, 170, 70, 255); break;   // Speed Cola
                case 'D': col = IM_COL32(230, 170, 40, 255); break;  // Double Tap
                case 'M': col = IM_COL32(240, 130, 30, 255); break;  // Stamin-Up
                case 'P': col = IM_COL32(140, 60, 190, 255); break;  // PhD Flopper
                case 'X': col = IM_COL32(40, 90, 60, 255); break;    // Deadshot
                case 'K': col = IM_COL32(90, 160, 60, 255); break;   // Mule Kick
                }
                const ImVec2 b0(px, nameY + 1.0f), b1(px + bs, nameY + 1.0f + bs);
                if (SDL_Texture *icon = PerkIcon(c))
                {
                    // the perk's own HUD icon
                    dl->AddImage(ImTextureRef((ImTextureID)(intptr_t)icon), ImVec2(b0.x - 2.0f, b0.y - 2.0f),
                                 ImVec2(b1.x + 2.0f, b1.y + 2.0f));
                    px += bs + 8.0f;
                    continue;
                }
                dl->AddRectFilled(b0, b1, col, 7.0f);
                dl->AddRect(b0, b1, IM_COL32(255, 255, 255, 120), 7.0f, 0, 1.5f);
                const char t[2] = { c, 0 };
                const ImVec2 ts = g_bottomFontHead->CalcTextSizeA(24.0f, FLT_MAX, 0.0f, t);
                dl->AddText(g_bottomFontHead, 24.0f, ImVec2(px + (bs - ts.x) * 0.5f, nameY + 1.0f + (bs - ts.y) * 0.5f),
                            IM_COL32(255, 255, 255, 255), t);
                px += bs + 6.0f;
            }
        }
        // the right side: mute button, tags
        float right = p1.x - 14.0f;
        if (r.memberId >= 0)
        {
            const ImVec2 bs(118.0f, std::min(56.0f, rh - 20.0f));
            const ImVec2 bp(right - bs.x, p0.y + (rh - bs.y) * 0.5f);
            ImGui::PushID(r.memberId);
            if (BottomButton("##mute", r.muted ? "Unmute" : "Mute", bp, bs, r.muted))
                net::SetMuted(r.memberId, !r.muted);
            ImGui::PopID();
            right = bp.x - 14.0f;
        }
        std::string tags;
        if (r.host)
            tags += "Host ";
        if (r.you)
            tags += "You ";
        if (r.pingMs >= 0)
            tags += std::to_string(r.pingMs) + "ms";
        const ImVec2 ts = g_bottomFontBody->CalcTextSizeA(24.0f, FLT_MAX, 0.0f, tags.c_str());
        dl->AddText(g_bottomFontBody, 24.0f, ImVec2(right - ts.x, nameY + 6.0f), ImGui::GetColorU32(kDim), tags.c_str());
        // health
        if (r.hasHp)
        {
            const ImVec2 h0(p0.x + 62.0f, p1.y - rh * 0.40f), h1(right, p1.y - rh * 0.12f);
            dl->AddRectFilled(h0, h1, IM_COL32(30, 30, 30, 230), 4.0f);
            if (r.downed)
            {
                dl->AddRectFilled(h0, h1, IM_COL32(220, 30, 30, (int)(120 + 120 * pulse)), 4.0f);
                const char *t = "DOWN - needs a revive";
                const ImVec2 dts = g_bottomFontBody->CalcTextSizeA(22.0f, FLT_MAX, 0.0f, t);
                dl->AddText(g_bottomFontBody, 22.0f, ImVec2(h0.x + 8.0f, (h0.y + h1.y - dts.y) * 0.5f), IM_COL32(255, 255, 255, 255), t);
            }
            else if (r.hp >= 0)
                BottomHealthBar(dl, r.name, h0, h1, r.hp, r.maxHp, r.hit, kSlot[r.slot & 3]);
        }
        y += rowH;
    }
    if (!inMatch && !lobby && !ticker)
        dl->AddText(g_bottomFontBody, 24.0f, ImVec2(m, size.y - m - 28.0f), ImGui::GetColorU32(kDim),
                    "Players, health and voice show here during a match.");
}

void BottomThread()
{
    ImGui::SetCurrentContext(g_bottomCtx);
    Log("second screen: running");
    Uint64 lastFrame = 0, lastTick = SDL_GetTicks(), lastTouch = 0;
    bool wasKeyboard = false;
    for (;;)
    {
        if (g_companion)
        {
            // after the match starts the launcher's network and Discord status are ticked here
            SyncNet();
            DiscordTick();
        }
        int w = 0, h = 0;
        if (!BO1And_CompanionSize(&w, &h))
        {
            SDL_Delay(100);
            continue;
        }
        if (!g_bottomRenderer || !g_canvas || w != g_canvas->w || h != g_canvas->h)
            if (!BottomMakeRenderer(w, h))
            {
                SDL_Delay(500);
                continue;
            }
        bool touched = false;
        BottomTouchInput(&touched);
        const Uint64 now = SDL_GetTicks();
        if (touched)
            lastTouch = now;
        int asker = 0;
        std::string title, text;
        const bool keyboard = BO1_BottomTextWanted(&asker, &title, &text);
        // ~30 fps while touched or typing, ~8 fps otherwise (talking lights), on any change at once
        BO1BottomTheater th;
        // and while a health bar is moving (BottomHealthBar)
        const Uint64 interval =
            now - lastTouch < 1000 || keyboard || BO1_BottomGetTheater(&th) || g_bottomAnimating.load() ? 33 : 100;
        if (!touched && keyboard == wasKeyboard && now - lastFrame < interval)
        {
            SDL_Delay(8);
            continue;
        }
        wasKeyboard = keyboard;
        lastFrame = now;
        ImGuiIO &io = ImGui::GetIO();
        io.DisplaySize = ImVec2((float)w, (float)h);
        io.DisplayFramebufferScale = ImVec2(1.0f, 1.0f);
        io.DeltaTime = std::max(0.001f, (float)(now - lastTick) / 1000.0f);
        lastTick = now;
        ImGui_ImplSDLRenderer3_NewFrame();
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(io.DisplaySize);
        ImGui::Begin("##bottom", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoMove |
                                              ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar);
        ImDrawList *dl = ImGui::GetWindowDrawList();
        dl->AddRectFilledMultiColor(ImVec2(0, 0), io.DisplaySize, IM_COL32(34, 10, 13, 255), IM_COL32(20, 6, 8, 255),
                                    IM_COL32(10, 3, 4, 255), IM_COL32(26, 8, 10, 255));
        g_bottomAnimating = false; // set again by a health bar still moving
        if (keyboard)
            BottomKeyboard(asker, title, text, io.DisplaySize);
        else
            BottomPlayers(io.DisplaySize);
        ImGui::End();
        ImGui::Render();
        SDL_SetRenderDrawColor(g_bottomRenderer, 0, 0, 0, 255);
        SDL_RenderClear(g_bottomRenderer);
        ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), g_bottomRenderer);
        SDL_RenderPresent(g_bottomRenderer);
        BO1And_CompanionPresent(g_canvas->pixels, g_canvas->pitch, g_canvas->w, g_canvas->h);
    }
}

// at the launcher's start (main thread): the second screen, when there is one, with its own ImGui context
void BottomStart()
{
    if (g_bottomRunning)
        return;
    const bool screen = BO1And_CompanionAvailable();
    ImGuiContext *mainCtx = ImGui::GetCurrentContext();
    ImFont *body = g_fontBody, *head = g_fontHead;
    g_bottomCtx = ImGui::CreateContext();
    ImGui::SetCurrentContext(g_bottomCtx);
    ImGui::GetIO().IniFilename = nullptr;
    ApplyTheme();
    LoadFonts();
    g_bottomFontBody = g_fontBody ? g_fontBody : ImGui::GetFont();
    g_bottomFontHead = g_fontHead ? g_fontHead : g_bottomFontBody;
    g_fontBody = body;
    g_fontHead = head;
    ImGui::SetCurrentContext(mainCtx);
    if (screen)
    {
        g_bottomScreen = true;
        BO1_BottomSetActive(true);
        Log("second screen: found; showing the launcher's view there");
        BO1And_CompanionShow(true);
    }
    g_bottomRunning = true;
    std::thread(BottomThread).detach();
}

void CompanionBegin()
{
    g_store.Save();
    // the window and its renderer go (the game has the screen); the second screen's thread goes on
    bo1l::mapimage::DropTextures();
    bo1l::numbers::DropTextures();
    ++g_rendererGen;
    ReleasePads();
    ImGui_ImplSDLRenderer3_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    SDL_DestroyRenderer(g_renderer);
    SDL_DestroyWindow(g_window);
    g_renderer = nullptr;
    g_window = nullptr;
    // the launcher's own context is done with; the game's thread has none until its overlay makes one
    ImGui::DestroyContext(ImGui::GetCurrentContext());
    ImGui::SetCurrentContext(nullptr);
    g_childPhase = ChildPhase::Playing;
    g_childStarted = SDL_GetTicks();
    g_childRunning = true; // the match is on (Discord status, the lobby's view)
    g_companion = true;    // the second screen's thread ticks the network and Discord from now on
    BottomStart();         // (started at the launcher's start; the network ticking needs it on any device)
}
} // namespace
#endif

int BO1_LauncherMain(const char *exePath, const char *gameDir)
{
    g_exePath = exePath;
    std::string cmdLine;
#if defined(_WIN32)
    cmdLine = GetCommandLineA();
#endif
    if (const char *st = getenv("BO1_LAUNCHER_SELFTEST"))
        cmdLine += std::string(" bo1_launcher_selftest ") + st;
    {
        const size_t at = Lower(cmdLine).find("bo1_launcher_selftest");
        if (at != std::string::npos)
        {
            g_selfTest = true;
            g_selfTestLevel = std::max(1, atoi(cmdLine.c_str() + at + strlen("bo1_launcher_selftest")));
        }
    }
    g_store.Load(gameDir);
    // started for the headset (the Steam VR shortcut sets BO1_VR=1): VR on, the games it starts in the headset too
    if (const char *e = getenv("BO1_VR"); e && !strcmp(e, "1") && g_store.Get("_vr") != "1")
    {
        g_store.SetGlobal("_vr", "1");
        g_store.Save();
    }
    std::error_code ec;
    fs::create_directories(g_store.launcherDir, ec);
    if (g_selfTestLevel == 7)
    {
        // Opus sound compression test: copies (never the game folder's own archives) in launcher/opus_test
        const std::string rep = bo1opus::SelfTestFolder(fs::path(gameDir) / "main", fs::path(g_store.launcherDir) / "opus_test");
        if (FILE *f = fopen((fs::path(g_store.launcherDir) / "opus_selftest.txt").string().c_str(), "w"))
        {
            fputs(rep.c_str(), f);
            fclose(f);
        }
        return 0;
    }
    g_log = fopen((fs::path(g_store.launcherDir) / (g_selfTestLevel == 4 ? "launcher_selftest_join.log" : "launcher.log"))
                      .string()
                      .c_str(),
                  "w");
    Log("BOZportable launcher: game folder %s, exe %s%s", gameDir, exePath, g_selfTest ? " (self-test)" : "");
    g_sourceCommit = ReadFirstLine(fs::path(gameDir) / "SOURCE_COMMIT");

#if defined(__linux__) && !defined(__ANDROID__)
    // started from Steam: Steam drives Valve's controllers (Steam Controller, Deck, HORI) and gives us a virtual pad.
    // SDL opening them directly too put them back in their built-in mouse and keyboard mode whenever it let go (the
    // launcher before a match, the game on quitting), which stayed. The game started from here gets the same
    // (the environment)
    if (getenv("SteamGameId") || getenv("SteamAppId") || getenv("SteamClientLaunch"))
    {
        setenv("SDL_JOYSTICK_HIDAPI_STEAM", "0", 1);
        setenv("SDL_JOYSTICK_HIDAPI_STEAMDECK", "0", 1);
        setenv("SDL_JOYSTICK_HIDAPI_STEAM_HORI", "0", 1);
        Log("steam: Valve's controllers left to Steam Input");
    }
#endif
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD | SDL_INIT_EVENTS | SDL_INIT_AUDIO))
    {
        Log("SDL_Init failed: %s", SDL_GetError());
        return 1;
    }
    // controllers are read while the launcher is not the focused window too: Windows and macOS often leave it behind
    // other windows (at startup, and when a match ends), and with background events off the controller then did
    // nothing at all. A press while unfocused brings the launcher forward instead (HandleEvent: PadNeedsFocus).
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    int ww = std::max(960, atoi(g_store.GetGlobal("_winw", "1280").c_str()));
    int wh = std::max(600, atoi(g_store.GetGlobal("_winh", "760").c_str()));
    SDL_Rect usable{};
    if (SDL_GetDisplayUsableBounds(SDL_GetPrimaryDisplay(), &usable) && usable.w > 0 && usable.h > 0)
    {
        ww = std::min(ww, std::max(640, usable.w - 32));
        wh = std::min(wh, std::max(480, usable.h - 56));
    }
    SDL_WindowFlags winFlags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
#ifdef __ANDROID__
    winFlags |= SDL_WINDOW_FULLSCREEN; // the whole screen (immersive: no status or navigation bar), as the game
#endif
    g_window = SDL_CreateWindow("Black Ops Zombies Portable", ww, wh, winFlags);
    if (!g_window)
    {
        Log("SDL_CreateWindow failed: %s", SDL_GetError());
        return 1;
    }
    // BOZportable's icon (title bar, taskbar, Dock)
    extern void BO1_SetBozWindowIcon(SDL_Window *window);
    BO1_SetBozWindowIcon(g_window);
    if (usable.w > 0 && usable.h > 0)
    {
        const int wx = usable.x + std::max(16, (usable.w - ww) / 2);
        const int wy = usable.y + std::max(36, (usable.h - wh) / 2);
        SDL_SetWindowPosition(g_window, wx, wy);
    }
    g_renderer = SDL_CreateRenderer(g_window, nullptr);
    if (!g_renderer)
    {
        Log("SDL_CreateRenderer failed: %s", SDL_GetError());
        return 1;
    }
    SDL_SetRenderVSync(g_renderer, 1);
    Log("renderer: %s", SDL_GetRendererName(g_renderer));

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags &= ~(ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad);
    ApplyTheme();
    LoadFonts();
    ImGui_ImplSDL3_InitForSDLRenderer(g_window, g_renderer);
    ImGui_ImplSDLRenderer3_Init(g_renderer);
#ifdef __ANDROID__
    BottomStart(); // the second screen's view (keyboard, players), when the device has one
#endif

    ScanMaps(gameDir);
    ScanDisplays();
    ScanGpus();
    net::Init();
    Log("startup: checking the game files");
    RescanFiles();
    Log("startup: game files %s, %d install(s) found", g_haveCoreFiles ? "present" : "missing", (int)g_installs.size());
    if (!g_haveCoreFiles)
    {
        g_screen = Screen::Files;
        g_menuSel = (int)Screen::Files;
        Log("game files missing: showing GAME FILES");
    }
    // no startup question about compiling shaders: they are compiled as needed in play (in the background on
    // macOS); Settings > Graphics > Build Shaders Now still compiles them ahead of time on request
    update::Init(gameDir, exePath, g_store.GetGlobal("_repo", kDefaultRepo), [](const char *l) { Log("%s", l); });
    update::SetChannel(g_store.GetGlobal("_channel", "main"));
    Log("startup: updater ready");
    {
        const std::string last = g_store.GetGlobal("_lastmap", "zombie_theater");
        for (int i = 0; i < kMapCount; ++i)
            if (last == MapKey(g_maps[i]))
                g_mapIdx = i;
    }
    Log("startup: opening controllers");
    {
        int n = 0;
        SDL_JoystickID *ids = SDL_GetGamepads(&n);
        for (int i = 0; i < n; ++i)
            OpenPad(ids[i]);
        SDL_free(ids);
    }

    Log("startup: running");
    // self-test: show every screen and tab, save a picture of each, then optionally start a match
    struct Shot
    {
        Screen screen;
        int tab;
        const char *name;
    };
    const Shot shots[] = { { Screen::Play, 0, "play" },          { Screen::Lobby, 0, "lobby" },
                           { Screen::Profiles, 0, "profiles" },  { Screen::Settings, 0, "settings_graphics" },
                           { Screen::Settings, 1, "settings_display" }, { Screen::Settings, 2, "settings_audio" },
                           { Screen::Settings, 3, "settings_controls" }, { Screen::Files, 0, "files" }, { Screen::Updates, 0, "updates" } };
    int shotIdx = g_selfTestLevel >= 4 ? 1000 : 0, shotFrames = 0;
    bool selfTestMatchStarted = false;
    Uint64 selfTestPhaseAt = 0;
    bool selfTestJoined = false;

    while (g_running)
    {
        {
            // once the first frames are drawn: to the front (Windows started the launcher behind other windows)
            static int s_frontFrames;
            if (++s_frontFrames == 3)
                BringLauncherToFront();
        }
        SDL_Event e;
        ChildHandoffTick();
        const bool hidden = g_childRunning && g_childPhase == ChildPhase::Playing;
        // nothing to animate: sleep until input instead of drawing every refresh (~30 fps after a moment without
        // input, ~10 fps in the background or minimized); a held stick / d-pad keeps full speed for its repeat
        int waitMs = hidden ? 100 : 0;
        if (!hidden)
        {
            Uint64 &s_lastInput = g_lastInputAt;
            bool held = g_heldDpad.dir != 0;
            for (const PadState &p : g_pads)
                held |= p.heldDir != 0;
            const SDL_WindowFlags wf = SDL_GetWindowFlags(g_window);
            const bool focused = (wf & SDL_WINDOW_INPUT_FOCUS) != 0;
            const Uint64 now = SDL_GetTicks();
            if (held || ImGui::GetIO().MouseDown[0])
                s_lastInput = now;
            if (wf & SDL_WINDOW_MINIMIZED)
                waitMs = 250;
            else if (!focused)
                waitMs = 100;
            else if (now - s_lastInput > 1500)
                waitMs = 25;
            // something animating (the scrolling help text): smooth while it moves, minimised excepted
            if (g_animating && !(wf & SDL_WINDOW_MINIMIZED))
                waitMs = std::min(waitMs, 8);
            // the background numbers flicker every 50-100 ms: ~30 fps is enough, focused or not
            if (g_bgAnimating && !(wf & SDL_WINDOW_MINIMIZED))
                waitMs = std::min(waitMs, 30);
        }
        g_animating = false; // set again by this frame's drawing if still needed
        if (waitMs ? SDL_WaitEventTimeout(&e, waitMs) : SDL_PollEvent(&e))
        {
            do
            {
                g_lastInputAt = SDL_GetTicks();
                if (!g_childRunning)
                    ImGui_ImplSDL3_ProcessEvent(&e);
                if (!g_childRunning || e.type == SDL_EVENT_GAMEPAD_ADDED || e.type == SDL_EVENT_GAMEPAD_REMOVED)
                    HandleEvent(e);
            } while (SDL_PollEvent(&e));
        }
        SyncNet();
        {
            // an update was installed: offer the restart that switches to it (the Updates screen keeps its button)
            static bool s_updateDoneSeen;
            const bool done = update::Get().state == update::State::Done;
            if (done && !s_updateDoneSeen && !g_childRunning)
            {
                s_updateDoneSeen = true;
                OpenConfirm("The update is installed. Restart the launcher now to use the new version?", [] {
                    update::Restart();
                    g_running = false;
                });
            }
            else if (!done)
                s_updateDoneSeen = false;
        }
        DiscordTick();
        UpdateCheckTick();
        net::SetWaw(LobbyWawWanted(), LocalWaw());   // what the lobby compares (sent when it changes)
        {
            net::StartOrder order;
            if (!g_childRunning && !g_pc.open && net::TakeStartOrder(&order))
                StartLobbyGame(order);
        }
        PrecompileTick();
        int code = 0;
        if (PollGame(&code))
        {
            OnGameExited(code);
            if (g_selfTest)
            {
                // BO1_LAUNCHER_STAYMS: stay up a while after the game (to check the launcher came back to the front)
                const char *stay = getenv("BO1_LAUNCHER_STAYMS");
                if (stay && atoi(stay) > 0)
                    g_selfTestQuitAt = SDL_GetTicks() + (Uint64)atoi(stay);
                else
                    g_running = false;
            }
        }
        if (g_selfTestQuitAt && SDL_GetTicks() >= g_selfTestQuitAt)
            g_running = false;
        if (g_childRunning)
        {
            g_act = Actions{};
            const Uint64 limit = g_selfTestLevel >= 3 ? 75000 : 45000;
            if (g_selfTest && SDL_GetTicks() - g_childStarted > limit)
            {
                Log("selftest: stopping the game after %d s", (int)(limit / 1000));
                KillGame();
                g_running = false;
            }
            if (g_childPhase == ChildPhase::Playing)
                continue;
        }
        else
            PollHeld();

        if (g_selfTest)
        {
            g_act = Actions{};
            if (shotIdx < (int)(sizeof(shots) / sizeof(shots[0])))
            {
                g_screen = shots[shotIdx].screen;
                g_menuSel = (int)g_screen;
                g_settingsTab = shots[shotIdx].tab;
                g_inContent = true;
                g_rowSel = 1;
            }
        }

        if (g_selfTest && getenv("BO1_LAUNCHER_OPENMODS") && !g_modsOpen && g_screen == Screen::Play)
            OpenModifiers(false); // self-test: the Game Modifiers popup over the Play screen
        UpdateScale();
        ImGui_ImplSDLRenderer3_NewFrame();
        ImGui_ImplSDL3_NewFrame();
        ImGui::NewFrame();
        DrawFrame();
        DrawChildOverlay();
        ImGui::Render();
        RenderLauncherFrame(ImGui::GetDrawData(), io.DisplayFramebufferScale);

        if (g_selfTest)
        {
            if (shotIdx < (int)(sizeof(shots) / sizeof(shots[0])))
            {
                if (++shotFrames == 20)
                {
                    SaveScreenshot(shots[shotIdx].name);
                    shotFrames = 0;
                    ++shotIdx;
                }
            }
            else if (g_selfTestLevel == 5)
            {
                // updater: check GitHub and report
                g_screen = Screen::Updates;
                g_menuSel = (int)g_screen;
                if (!selfTestPhaseAt)
                {
                    selfTestPhaseAt = SDL_GetTicks();
                    update::Check();
                }
                const update::Status st = update::Get();
                if (SDL_GetTicks() - selfTestPhaseAt > 1500 && !update::Busy() && !update::ScanningBuildTools())
                {
                    Log("selftest: updater says: %s", st.message.c_str());
                    for (const update::ToolInfo &t : update::BuildTools())
                        Log("selftest: build tools: %s: %.2f GB%s%s (%s)", t.name.c_str(), (double)t.bytes / (1ull << 30),
                            t.ours ? "" : ", installed separately", t.cache ? ", cache" : "", t.path.c_str());
                    SaveScreenshot("updates_checked");
                    g_running = false;
                }
                if (SDL_GetTicks() - selfTestPhaseAt > 120000)
                    g_running = false;
            }
            else if (g_selfTestLevel == 8)
            {
                // Export Clean Portable into launcher/export_test (not the Desktop), then report what it wrote
                g_screen = Screen::Updates;
                g_menuSel = (int)g_screen;
                if (!selfTestPhaseAt)
                {
                    selfTestPhaseAt = SDL_GetTicks();
                    update::ExportCleanPortable("selftest", (fs::path(g_store.launcherDir) / "export_test").string());
                }
                else if (SDL_GetTicks() - selfTestPhaseAt > 1500 && !update::Busy())
                {
                    const update::Status st = update::Get();
                    for (const std::string &l : st.lines)
                        Log("selftest: export: %s", l.c_str());
                    Log("selftest: export finished after %u s: %s", (unsigned)((SDL_GetTicks() - selfTestPhaseAt) / 1000),
                        st.message.c_str());
                    g_running = false;
                }
            }
            else if (g_selfTestLevel == 6)
            {
                // online hosting without a server: open the router port, find our address, show the room code,
                // then leave (the port forward is removed)
                const net::View v = net::GetView();
                g_screen = Screen::Lobby;
                g_menuSel = (int)g_screen;
                if (!selfTestPhaseAt)
                {
                    selfTestPhaseAt = SDL_GetTicks();
                    net::SetBroker(""); // this run only: the serverless path
                    net::HostLobby(true, "zombie_theater", 0);
                    Log("selftest: hosting an online lobby without a room-code server");
                }
                if (!selfTestMatchStarted && (!v.code.empty() || SDL_GetTicks() - selfTestPhaseAt > 20000))
                {
                    selfTestMatchStarted = true;
                    selfTestJoined = false;
                    Log("selftest: room code %s; %s", v.code.empty() ? "(none)" : v.code.c_str(), v.hostStatus.c_str());
                    SaveScreenshot("online_host");
                    net::Leave();
                    selfTestPhaseAt = SDL_GetTicks();
                }
                else if (selfTestMatchStarted && SDL_GetTicks() - selfTestPhaseAt > 2500)
                    g_running = false;
            }
            else if (g_selfTestLevel == 7)
            {
                // host-only lobby test: host a LAN lobby, start the match alone; the lobby must find our game's port
                // ("our game answers on port ...") as it does for a match with joiners
                const net::View v = net::GetView();
                g_screen = Screen::Lobby;
                g_menuSel = (int)g_screen;
                if (!selfTestPhaseAt)
                {
                    selfTestPhaseAt = SDL_GetTicks();
                    Log("selftest: hosting a LAN lobby and starting the match alone");
                    net::HostLobby(false, "zombie_theater", 0);
                }
                g_inContent = true;
                g_rowSel = 2; // START MATCH
                if (!selfTestMatchStarted && v.phase == net::Phase::Lobby && SDL_GetTicks() - selfTestPhaseAt > 3000)
                {
                    selfTestMatchStarted = true;
                    SaveScreenshot("lobby_hosted");
                    net::StartMatch();
                }
                if (selfTestMatchStarted && !g_childRunning && SDL_GetTicks() - selfTestPhaseAt > 15000)
                    g_running = false;
            }
            else if (g_selfTestLevel == 3)
            {
                // lobby test, host side: host a LAN lobby, start a second launcher that joins it, start when it is
                // ready; both games then play through the launchers' tunnel
                const net::View v = net::GetView();
                g_screen = Screen::Lobby;
                g_menuSel = (int)g_screen;
                if (!selfTestPhaseAt)
                {
                    selfTestPhaseAt = SDL_GetTicks();
                    Log("selftest: hosting a LAN lobby and starting a joining launcher");
                    net::HostLobby(false, "zombie_theater", 0);
                    SpawnHelper({ "+set", "bo1_launcher_selftest", "4" });
                }
                bool ready = false;
                for (const net::Member &m : v.members)
                    ready |= !m.host && m.ready;
                if (ready && !selfTestMatchStarted && v.phase == net::Phase::Lobby)
                {
                    selfTestMatchStarted = true;
                    SaveScreenshot("lobby_host");
                    Log("selftest: member ready; starting the match");
                    net::StartMatch();
                }
                if (!selfTestMatchStarted && SDL_GetTicks() - selfTestPhaseAt > 60000)
                {
                    Log("selftest: nobody joined within 60 s");
                    g_running = false;
                }
                if (selfTestMatchStarted && !g_childRunning && SDL_GetTicks() - selfTestPhaseAt > 200000)
                    g_running = false;
            }
            else if (g_selfTestLevel == 4)
            {
                // lobby test, joining side
                const net::View v = net::GetView();
                g_screen = Screen::Lobby;
                g_menuSel = (int)g_screen;
                if (!selfTestPhaseAt)
                    selfTestPhaseAt = SDL_GetTicks();
                if (!selfTestJoined && !v.lan.empty())
                {
                    selfTestJoined = true;
                    Log("selftest: joining %s at %s", v.lan[0].name.c_str(), v.lan[0].address.c_str());
                    net::JoinLan(v.lan[0].address);
                }
                if (v.phase == net::Phase::Lobby && !selfTestMatchStarted)
                {
                    bool meReady = false;
                    for (const net::Member &m : v.members)
                        meReady |= m.you && m.ready;
                    if (!meReady)
                        net::SetReady(true);
                }
                if (v.phase == net::Phase::InGame)
                    selfTestMatchStarted = true;
                if (v.phase == net::Phase::Failed)
                {
                    Log("selftest: join failed: %s", v.error.c_str());
                    g_running = false;
                }
                if (SDL_GetTicks() - selfTestPhaseAt > 150000)
                    g_running = false;
            }
            else if (g_selfTestLevel >= 2 && !selfTestMatchStarted)
            {
                selfTestMatchStarted = true;
                Log("selftest: starting a solo match");
                StartMatch();
                if (!g_childRunning)
                    g_running = false;
            }
            else if (g_selfTestLevel < 2)
                g_running = false;
            if (g_selfTestLevel >= 3 && g_selfTestLevel != 6 && selfTestMatchStarted && !g_childRunning && g_childStarted &&
                SDL_GetTicks() - g_childStarted > 20000)
                g_running = false;
        }
        SDL_RenderPresent(g_renderer);
    }

#ifdef __ANDROID__
    if (!g_handoffArgs.empty())
    {
        // the game starts in this process: the launcher's window goes, the launcher itself stays (companion mode)
        CompanionBegin();
        return 0;
    }
#endif
    KillGame();
    discord::Shutdown();
    Music_Shutdown();
    bo1l::numbers::Shutdown();
    net::Shutdown();
    update::Shutdown();
    bo1import::Shutdown();
    mapimage::Shutdown();
    {
        int w = 0, h = 0;
        SDL_GetWindowSize(g_window, &w, &h);
        if (w > 0 && h > 0)
        {
            g_store.SetGlobal("_winw", std::to_string(w));
            g_store.SetGlobal("_winh", std::to_string(h));
        }
        g_store.Save();
    }
    ImGui_ImplSDLRenderer3_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
    SDL_DestroyRenderer(g_renderer);
    SDL_DestroyWindow(g_window);
    Log("launcher closed");
    if (g_log)
        fclose(g_log);
    return 0;
}
