#include "lin_overlay.h"
#include "../theater_yt.h"
#ifndef _WIN64
#include "lin_local.h"
#endif
#include "lin_lobby.h"

#include <imgui.h>
#ifdef _WIN64
#include <Xinput.h>
#include <imgui_impl_win32.h>
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);
#else
#include <imgui_impl_sdl3.h>
#endif
#include <imgui_impl_dx9.h>
#include <d3d9.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

extern void Cbuf_AddText(int localClientNum, const char* text);
extern bool __cdecl Dvar_GetBool(const char* dvarName);
extern int __cdecl Dvar_GetInt(const char* dvarName);
extern double __cdecl Dvar_GetFloat(const char* dvarName);
extern const char* __cdecl Key_GetBinding(int localClientNum, unsigned int keynum, int bindNum);
extern const char* __cdecl Key_KeynumToString(int keynum, int translate);
extern char __cdecl CL_LocalClient_IsActive(int localClientNum);
extern bool cl_coopHostPaused;
extern int BO1Pad_GetCount();
extern const char* BO1Pad_GetName(int padIndex);
extern int BO1Pad_GetAssignedPadIndex(int playerIndex);
void Lin_QueueCommand(const char* text);

namespace {

bool g_initialized    = false;
bool g_open           = false;
bool g_prevGrab       = false;
bool g_pinStatusBadge = true;

// UI scale: auto from the window height (720p = 1.0, 1080p = 1.5, 1440p = 2.0, 4K = 3.0) times a user factor.
// ImGui 1.92+ rasterises fonts at the requested size, so FontScaleMain stays sharp.
ImGuiStyle g_baseStyle;
bool  g_baseStyleSet = false;
float g_uiScaleUser  = 1.0f;
float g_appliedScale = 1.0f;
inline float S(float v) { return v * g_appliedScale; }

// ImGui is only ever touched on the render thread. On Win64 the window procedure (main thread) just queues
// input messages; Lin_OverlayRender replays them. Never call ImGui from the WndProc: its Win32 handler can
// send messages that re-enter the WndProc on the same thread (that was the std::mutex re-lock crash).
#ifdef _WIN64
struct QueuedMsg { HWND hwnd; UINT msg; WPARAM wParam; LPARAM lParam; };
std::mutex g_inputLock;                 // guards g_inputQueue only; nothing inside it can re-enter
std::vector<QueuedMsg> g_inputQueue;
#endif

// Console commands from overlay/lobby code (render or network thread) are queued here and handed to the
// engine's command buffer on the main thread by Lin_OverlayFlushCommands(). Cbuf is not thread-safe.
std::mutex  g_cmdLock;
std::string g_pendingCmds;

struct BindEntry {
    const char* label;
    const char* cmd;
};
constexpr BindEntry kBindActions[] = {
    { "Move Forward",      "+forward" },
    { "Move Back",         "+back" },
    { "Strafe Left",       "+moveleft" },
    { "Strafe Right",      "+moveright" },
    { "Jump / Stand",      "+gostand" },
    { "Sprint",            "+sprint" },
    { "Crouch",            "gocrouch" },
    { "Prone",             "goprone" },
    { "Fire Weapon",       "+attack" },
    { "Aim Down Sight",    "+speed_throw" },
    { "Reload",            "+reload" },
    { "Use / Rebuild / Buy", "+activate" },
    { "Melee / Knife",     "+melee" },
    { "Next Weapon",       "weapnext" },
    { "Frag Grenade",      "+frag" },
    { "Tactical / Monkey", "+smoke" },
    { "Scoreboard",        "+scores" },
    { "Pause Menu",        "togglemenu" },
};

struct OverlaySnapshot {
    bool  valid = false;
    bool  drawCrosshair = true;
    bool  crosshairDynamic = false;
    float fov = 65.0f;
    float sensitivity = 5.0f;
    bool  invertY = false;
    bool  gpadEnabled = true;
    bool  gpadAuto = true;
    bool  gpadRumble = true;
    float gpadRumbleStrength = 1.0f;
    bool  gpadLightbar = true;
    bool  gpadInvert = false;
    float gpadDeadzone = 0.2f;
    int   gpadAimAssist = 2;
    int   gpadGyro = 2;
    float gpadGyroSens = 1.0f;
    bool  gpadGyroInvert = false;
    int   gpadPrompts = 0;
    int   gpadGlyphs = 0;
    float masterVol = 1.0f;
    float sfxVol = 0.8f;
    float musicVol = 0.6f;
    float voiceVol = 0.8f;
    bool  vsync = false;
    int   maxFps = 120;
    float gamma = 0.9f;
    bool  shadows = true;
    bool  glow = true;
    bool  dof = true;
    bool  specular = true;
    bool  fullscreen = false;
    bool  borderless = true;
    int   vkUpscale = 0;
    float vkRenderScale = 1.0f;
    float vkSharpness = 0.5f;
    int   aaSamples = 1;
    int   anisoMax = 8;
    bool  distortion = true;
    bool  normalMaps = true;
    int   picmip = 0;
    bool  splitActive[4] = { true, false, false, false };
    float splitSens[4]   = { 1.0f, 1.0f, 1.0f, 1.0f };
    bool  inGame = false;
    bool  isHost = false;
    bool  coopPaused = false;
    int   kbmPlayer = 1;
    int   padCount = 0;
    char  padNames[8][64] = {};
    int   playerPad[4] = { -1, -1, -1, -1 };
    char  bindKeys[std::size(kBindActions)][48] = {};
    int   bindKeynums[std::size(kBindActions)] = {};
};

std::mutex g_snapLock;
OverlaySnapshot g_snap;
std::string g_pendingTab;
bool g_quitPromptRequested = false;

static bool StrCaseEq(const char* a, const char* b) {
    if (!a || !b) return false;
#ifdef _WIN32
    return _stricmp(a, b) == 0;
#else
    return strcasecmp(a, b) == 0;
#endif
}

static void RefreshOverlaySnapshot() {
    OverlaySnapshot s;
    s.valid = true;
    s.drawCrosshair    = Dvar_GetBool("cg_drawCrosshair");
    s.crosshairDynamic = Dvar_GetBool("cg_crosshairDynamic");
    s.fov              = static_cast<float>(Dvar_GetFloat("cg_fov"));
    if (s.fov < 50.0f || s.fov > 140.0f) s.fov = 65.0f;
    s.sensitivity      = static_cast<float>(Dvar_GetFloat("sensitivity"));
    if (s.sensitivity <= 0.0f) s.sensitivity = 5.0f;
    s.invertY          = Dvar_GetFloat("m_pitch") < 0.0;
    s.gpadEnabled        = Dvar_GetBool("gpad_enabled");
    s.gpadAuto           = Dvar_GetBool("gpad_autoenable");
    s.gpadRumble         = Dvar_GetBool("gpad_rumble");
    s.gpadRumbleStrength = static_cast<float>(Dvar_GetFloat("gpad_rumble_strength"));
    if (s.gpadRumbleStrength < 0.0f || s.gpadRumbleStrength > 2.0f) s.gpadRumbleStrength = 1.0f;
    s.gpadLightbar       = Dvar_GetBool("gpad_lightbar");
    s.gpadInvert         = Dvar_GetBool("input_invertPitch");
    s.gpadDeadzone       = static_cast<float>(Dvar_GetFloat("gpad_stick_deadzone_min"));
    if (s.gpadDeadzone < 0.0f || s.gpadDeadzone > 0.5f) s.gpadDeadzone = 0.2f;
    s.gpadAimAssist      = std::clamp(Dvar_GetInt("gpad_aimassist"), 0, 2);
    s.gpadGyro           = std::clamp(Dvar_GetInt("gpad_gyro"), 0, 2);
    s.gpadGyroSens       = static_cast<float>(Dvar_GetFloat("gpad_gyro_sens"));
    if (s.gpadGyroSens < 0.1f || s.gpadGyroSens > 5.0f) s.gpadGyroSens = 1.0f;
    s.gpadGyroInvert     = Dvar_GetBool("gpad_gyro_invert");
    s.gpadPrompts        = std::clamp(Dvar_GetInt("gpad_prompts"), 0, 2);
    s.gpadGlyphs         = std::clamp(Dvar_GetInt("gpad_glyphs"), 0, 3);
    s.masterVol        = static_cast<float>(Dvar_GetFloat("snd_menu_master"));
    s.sfxVol           = static_cast<float>(Dvar_GetFloat("snd_menu_sfx"));
    s.musicVol         = static_cast<float>(Dvar_GetFloat("snd_menu_music"));
    s.voiceVol         = static_cast<float>(Dvar_GetFloat("snd_menu_voice"));
    s.vsync            = Dvar_GetBool("r_vsync");
    s.maxFps           = Dvar_GetInt("com_maxfps");
    s.gamma            = static_cast<float>(Dvar_GetFloat("r_gamma"));
    if (s.gamma < 0.4f || s.gamma > 2.5f) s.gamma = 0.9f;
    s.shadows          = Dvar_GetBool("sm_enable");
    s.glow             = Dvar_GetBool("r_glow_allowed");
    s.dof              = Dvar_GetBool("r_dof_enable");
    s.specular         = Dvar_GetBool("r_specular");
    s.fullscreen       = Dvar_GetBool("r_fullscreen");
    s.borderless       = Dvar_GetBool("r_borderless");
    s.vkUpscale        = std::clamp(Dvar_GetInt("r_vk_upscale"), 0, 12);
    s.vkRenderScale    = std::clamp(static_cast<float>(Dvar_GetFloat("r_vk_renderScale")), 0.5f, 1.0f);
    s.vkSharpness      = std::clamp(static_cast<float>(Dvar_GetFloat("r_vk_sharpness")), 0.0f, 1.0f);
    s.aaSamples        = std::clamp(Dvar_GetInt("r_aaSamples"), 1, 8);
    s.anisoMax         = std::clamp(Dvar_GetInt("r_texFilterAnisoMax"), 1, 16);
    s.distortion       = Dvar_GetBool("r_distortion");
    s.normalMaps       = (Dvar_GetInt("r_normalMap") == 0);
    s.picmip           = std::clamp(Dvar_GetInt("r_picmip"), 0, 3);
    for (int p = 0; p < 4; ++p) {
        s.splitActive[p] = (CL_LocalClient_IsActive(p) != 0);
        if (p > 0) {
            char dname[32];
            std::snprintf(dname, sizeof(dname), "bo1_splitsens%d", p + 1);
            float v = static_cast<float>(Dvar_GetFloat(dname));
            s.splitSens[p] = (v >= 0.1f && v <= 5.0f) ? v : 1.0f;
        }
    }
    s.inGame     = Dvar_GetBool("cl_ingame") && Dvar_GetBool("zombiemode");
    s.isHost     = Dvar_GetBool("sv_running");
    s.coopPaused = cl_coopHostPaused || Dvar_GetInt("cl_paused") || Dvar_GetInt("sv_paused");
    s.kbmPlayer  = Dvar_GetInt("bo1_kbm_player");
    if (s.kbmPlayer < 0 || s.kbmPlayer > 4) s.kbmPlayer = 1;
    s.padCount = std::min(BO1Pad_GetCount(), 8);
    for (int i = 0; i < s.padCount; ++i) {
        const char* pname = BO1Pad_GetName(i);
        std::snprintf(s.padNames[i], sizeof(s.padNames[i]), "%s", pname ? pname : "Gamepad");
    }
    for (int p = 0; p < 4; ++p) {
        s.playerPad[p] = BO1Pad_GetAssignedPadIndex(p);
    }

    for (size_t i = 0; i < std::size(kBindActions); ++i) {
        s.bindKeynums[i] = -1;
        std::snprintf(s.bindKeys[i], sizeof(s.bindKeys[i]), "Unbound");
        for (int k = 1; k < 256; ++k) {
            const char* b = Key_GetBinding(0, static_cast<unsigned int>(k), 0);
            if (b && *b && StrCaseEq(b, kBindActions[i].cmd)) {
                const char* kn = Key_KeynumToString(k, 0);
                s.bindKeynums[i] = k;
                std::snprintf(s.bindKeys[i], sizeof(s.bindKeys[i]), "%s", kn ? kn : "?");
                break;
            }
        }
    }

    std::lock_guard<std::mutex> lock(g_snapLock);
    g_snap = s;
}

static const char* PollPressedCoDKey() {
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left))   return "MOUSE1";
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Right))  return "MOUSE2";
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Middle)) return "MOUSE3";
    if (ImGui::IsMouseClicked(3)) return "MOUSE4";
    if (ImGui::IsMouseClicked(4)) return "MOUSE5";
    const float wheel = ImGui::GetIO().MouseWheel;
    if (wheel > 0.0f) return "MWHEELUP";
    if (wheel < 0.0f) return "MWHEELDOWN";

    struct KeyMap { ImGuiKey ik; const char* cod; };
    static constexpr KeyMap kMap[] = {
        { ImGuiKey_Tab, "TAB" }, { ImGuiKey_Enter, "ENTER" }, { ImGuiKey_Space, "SPACE" },
        { ImGuiKey_Backspace, "BACKSPACE" }, { ImGuiKey_UpArrow, "UPARROW" },
        { ImGuiKey_DownArrow, "DOWNARROW" }, { ImGuiKey_LeftArrow, "LEFTARROW" },
        { ImGuiKey_RightArrow, "RIGHTARROW" }, { ImGuiKey_LeftAlt, "ALT" },
        { ImGuiKey_RightAlt, "ALT" }, { ImGuiKey_LeftCtrl, "CTRL" },
        { ImGuiKey_RightCtrl, "CTRL" }, { ImGuiKey_LeftShift, "SHIFT" },
        { ImGuiKey_RightShift, "SHIFT" }, { ImGuiKey_CapsLock, "CAPSLOCK" },
        { ImGuiKey_Insert, "INS" }, { ImGuiKey_Delete, "DEL" },
        { ImGuiKey_PageDown, "PGDN" }, { ImGuiKey_PageUp, "PGUP" },
        { ImGuiKey_Home, "HOME" }, { ImGuiKey_End, "END" },
        { ImGuiKey_F1, "F1" }, { ImGuiKey_F2, "F2" }, { ImGuiKey_F3, "F3" },
        { ImGuiKey_F4, "F4" }, { ImGuiKey_F5, "F5" }, { ImGuiKey_F6, "F6" },
        { ImGuiKey_F7, "F7" }, { ImGuiKey_F8, "F8" }, { ImGuiKey_F9, "F9" },
        { ImGuiKey_F10, "F10" }, { ImGuiKey_F11, "F11" }, { ImGuiKey_F12, "F12" },
        { ImGuiKey_Comma, "," }, { ImGuiKey_Period, "." }, { ImGuiKey_Slash, "/" },
        { ImGuiKey_Semicolon, ";" }, { ImGuiKey_Apostrophe, "'" },
        { ImGuiKey_LeftBracket, "[" }, { ImGuiKey_RightBracket, "]" },
        { ImGuiKey_Backslash, "\\" }, { ImGuiKey_Minus, "-" }, { ImGuiKey_Equal, "=" },
        { ImGuiKey_GraveAccent, "`" },
    };
    for (const auto& m : kMap) {
        if (ImGui::IsKeyPressed(m.ik, false)) return m.cod;
    }
    static char s_ch[2] = { 0, 0 };
    for (int k = ImGuiKey_A; k <= ImGuiKey_Z; ++k) {
        if (ImGui::IsKeyPressed(static_cast<ImGuiKey>(k), false)) {
            s_ch[0] = static_cast<char>('a' + (k - ImGuiKey_A));
            return s_ch;
        }
    }
    for (int k = ImGuiKey_0; k <= ImGuiKey_9; ++k) {
        if (ImGui::IsKeyPressed(static_cast<ImGuiKey>(k), false)) {
            s_ch[0] = static_cast<char>('0' + (k - ImGuiKey_0));
            return s_ch;
        }
    }
    return nullptr;
}

char g_roomCodeInput[16]  = "";
char g_hostNameInput[64]  = "Zombies Squad";
char g_brokerHostInput[128] = "127.0.0.1";
int  g_brokerPortInput    = 3079;
bool g_brokerInitedFromEnv = false;
bool g_publishP2P         = true;
int  g_selectedMapIdx     = 0;

void EnsureBrokerFromEnv() {
    if (g_brokerInitedFromEnv) return;
    g_brokerInitedFromEnv = true;
    if (const char* h = getenv("BO1Z_BROKER_HOST"); h && *h) {
        snprintf(g_brokerHostInput, sizeof(g_brokerHostInput), "%s", h);
    }
    if (const char* p = getenv("BO1Z_BROKER_PORT"); p && *p) {
        int port = atoi(p);
        if (port > 0 && port <= 65535) g_brokerPortInput = port;
    }
}

void DrawBrokerControls() {
    EnsureBrokerFromEnv();
    ImGui::SetNextItemWidth(S(180.0f));
    ImGui::InputText("Broker Host", g_brokerHostInput, sizeof(g_brokerHostInput));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(S(75.0f));
    ImGui::InputInt("Port", &g_brokerPortInput, 0);
    if (g_brokerPortInput < 1) g_brokerPortInput = 1;
    if (g_brokerPortInput > 65535) g_brokerPortInput = 65535;
}

struct MapOption {
    const char* label;
    const char* fastfile;
};

constexpr MapOption kZombiesMaps[] = {
    { "Kino der Toten",   "zombie_theater"        },
    { "Five",             "zombie_pentagon"       },
    { "Dead Ops Arcade",  "zombietron"            },
    { "Ascension",        "zombie_cosmodrome"     },
    { "Call of the Dead", "zombie_coast"          },
    { "Shangri-La",       "zombie_temple"         },
    { "Moon",             "zombie_moon"           },
    { "Nacht der Untoten","zombie_cod5_prototype" },
    { "Verruckt",         "zombie_cod5_asylum"    },
    { "Shi No Numa",      "zombie_cod5_sumpf"     },
    { "Der Riese",        "zombie_cod5_factory"   },
};

const char* TransportLabel(PeerTransport t) {
    switch (t) {
        case PeerTransport::DirectP2P: return "DIRECT P2P";
        case PeerTransport::UdpRelay:  return "UDP RELAY";
        case PeerTransport::Punching:  return "PUNCHING...";
    }
    return "UNKNOWN";
}

ImVec4 TransportColor(PeerTransport t) {
    switch (t) {
        case PeerTransport::DirectP2P: return ImVec4(0.25f, 0.85f, 0.35f, 1.0f);
        case PeerTransport::UdpRelay:  return ImVec4(0.95f, 0.70f, 0.20f, 1.0f);
        case PeerTransport::Punching:  return ImVec4(0.35f, 0.75f, 0.95f, 1.0f);
    }
    return ImVec4(0.75f, 0.75f, 0.75f, 1.0f);
}

void DrawStatusBadge() {
    std::string code = Lin_LobbyGetRoomCode();
    auto peers       = Lin_LobbyGetActivePeers();

    if (code.empty() && peers.empty()) {
        return;
    }

    int directCount = 0;
    int relayCount  = 0;
    for (const auto& p : peers) {
        if (p.transport == PeerTransport::DirectP2P) directCount++;
        else if (p.transport == PeerTransport::UdpRelay) relayCount++;
    }

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const float kPad = S(12.0f);
    ImGui::SetNextWindowPos(
        ImVec2(vp->WorkPos.x + vp->WorkSize.x - kPad, vp->WorkPos.y + kPad),
        ImGuiCond_Always,
        ImVec2(1.0f, 0.0f)
    );
    ImGui::SetNextWindowBgAlpha(0.65f);

    ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoDecoration |
        ImGuiWindowFlags_AlwaysAutoResize |
        ImGuiWindowFlags_NoSavedSettings |
        ImGuiWindowFlags_NoFocusOnAppearing |
        ImGuiWindowFlags_NoNav |
        ImGuiWindowFlags_NoMove;

    if (!g_open) {
        flags |= ImGuiWindowFlags_NoInputs;
    }

    if (ImGui::Begin("##BO1ZStatusBadge", nullptr, flags)) {
        if (!code.empty()) {
            ImGui::TextDisabled("ROOM");
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(0.95f, 0.95f, 1.0f, 1.0f), "%s", code.c_str());

            if (g_open) {
                ImGui::SameLine();
                if (ImGui::SmallButton("Copy")) {
                    ImGui::SetClipboardText(code.c_str());
                }
            }
        }

        if (!peers.empty()) {
            if (!code.empty()) ImGui::Separator();

            if (relayCount > 0) {
                ImGui::TextColored(TransportColor(PeerTransport::UdpRelay),
                                   "%zu Peer%s (%d Direct, %d Relay)",
                                   peers.size(), peers.size() == 1 ? "" : "s",
                                   directCount, relayCount);
            } else if (directCount > 0) {
                ImGui::TextColored(TransportColor(PeerTransport::DirectP2P),
                                   "%zu Peer%s (Direct P2P)",
                                   peers.size(), peers.size() == 1 ? "" : "s");
            } else {
                ImGui::TextColored(TransportColor(PeerTransport::Punching),
                                   "Connecting (%zu)...", peers.size());
            }
        }
    }
    ImGui::End();
}

void DrawLobbyWindow() {
    // Re-centre and re-size whenever it opens (or the scale changes), so it never comes up tiny.
    static float s_lastScale = 0.0f;
    const ImGuiCond cond = (s_lastScale != g_appliedScale) ? ImGuiCond_Always : ImGuiCond_Appearing;
    s_lastScale = g_appliedScale;
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x * 0.5f, vp->WorkPos.y + vp->WorkSize.y * 0.5f),
                            cond, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(std::min(S(560.0f), vp->WorkSize.x * 0.95f),
                                    std::min(S(460.0f), vp->WorkSize.y * 0.95f)), cond);
    if (!ImGui::Begin("BO1 Zombies (F1 to Toggle)", &g_open)) {
        ImGui::End();
        return;
    }

    ImGui::SetNextItemWidth(S(160.0f));
    ImGui::SliderFloat("UI Scale", &g_uiScaleUser, 0.5f, 2.0f, "%.2fx");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Multiplies the automatic scale (based on window height).");
    {
        OverlaySnapshot matchSnap;
        {
            std::lock_guard<std::mutex> lock(g_snapLock);
            matchSnap = g_snap;
        }
        if (matchSnap.inGame) {
            ImGui::Spacing();
            if (matchSnap.isHost) {
                if (matchSnap.coopPaused) {
                    if (ImGui::Button("Resume Match", ImVec2(S(140.0f), 0.0f))) {
                        Lin_QueueCommand("coop_pause 0\n");
                    }
                    ImGui::SameLine();
                    ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.25f, 1.0f), "Match Paused (Host)");
                } else {
                    if (ImGui::Button("Pause Match", ImVec2(S(140.0f), 0.0f))) {
                        Lin_QueueCommand("coop_pause 1\n");
                    }
                    ImGui::SameLine();
                    ImGui::TextColored(ImVec4(0.35f, 0.9f, 0.45f, 1.0f), "Match Active (Host)");
                }
            } else if (matchSnap.coopPaused) {
                ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.25f, 1.0f), "Match Paused — adjust Settings/Controls below.");
            } else {
                ImGui::TextDisabled("Match Active (only the host can pause)");
            }
        }
    }
    ImGui::Separator();

    if (ImGui::BeginTabBar("##LobbyTabs")) {
        std::string wantTab;
        {
            std::lock_guard<std::mutex> lock(g_snapLock);
            if (!g_pendingTab.empty()) wantTab.swap(g_pendingTab);
        }
        auto tabFlags = [&](const char* name) -> ImGuiTabItemFlags {
            return (wantTab == name) ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
        };

        if (ImGui::BeginTabItem("Solo", nullptr, tabFlags("Solo"))) {
            ImGui::TextWrapped("Launch a solo Zombies match:");
            ImGui::Spacing();

            if (ImGui::BeginCombo("Map##Solo", kZombiesMaps[g_selectedMapIdx].label)) {
                for (int i = 0; i < static_cast<int>(std::size(kZombiesMaps)); ++i) {
                    bool selected = (g_selectedMapIdx == i);
                    if (ImGui::Selectable(kZombiesMaps[i].label, selected)) {
                        g_selectedMapIdx = i;
                    }
                    if (selected) ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }

            ImGui::Spacing();
            if (ImGui::Button("Play Solo", ImVec2(S(140.0f), 0.0f))) {
                const char* mapFF = kZombiesMaps[g_selectedMapIdx].fastfile;
                char cmd[192];
                snprintf(cmd, sizeof(cmd), "set zombiemode 1; set onlinegame 0; set systemlink 0; set bo1_splitplayers 1; set sv_maxclients 1; map %s\n", mapFF);
                Lin_QueueCommand(cmd);
                Lin_OverlaySetOpen(false);
            }

            ImGui::EndTabItem();
        }

        if (ImGui::BeginTabItem("LAN Browser")) {
            if (ImGui::Button("Refresh LAN")) {
                Lin_LobbyScanLAN();
            }
            ImGui::SameLine();
            ImGui::TextDisabled("Scans UDP 3074-3077 (LAN / Tailscale / ZeroTier)");

            ImGui::Separator();

            auto servers = Lin_LobbyGetLANList();
            if (servers.empty()) {
                ImGui::TextWrapped("No LAN lobbies found. Click 'Refresh LAN' or have the host start a map.");
            } else if (ImGui::BeginTable("##LanTable", 4,
                                         ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
                ImGui::TableSetupColumn("Host");
                ImGui::TableSetupColumn("Map");
                ImGui::TableSetupColumn("Players", ImGuiTableColumnFlags_WidthFixed, 65.0f);
                ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 65.0f);
                ImGui::TableHeadersRow();

                for (size_t i = 0; i < servers.size(); ++i) {
                    const auto& s = servers[i];
                    ImGui::TableNextRow();
                    ImGui::PushID(static_cast<int>(i));

                    ImGui::TableSetColumnIndex(0);
                    ImGui::TextUnformatted(s.hostName.c_str());

                    ImGui::TableSetColumnIndex(1);
                    ImGui::TextUnformatted(s.mapName.c_str());

                    ImGui::TableSetColumnIndex(2);
                    ImGui::Text("%u / %u", s.players, s.maxPlayers);

                    ImGui::TableSetColumnIndex(3);
                    if (ImGui::Button("Join")) {
                        char cmd[128];
                        snprintf(cmd, sizeof(cmd), "connect %s:%u\n", s.ip.c_str(), s.port);
                        Lin_QueueCommand(cmd);
                        Lin_OverlaySetOpen(false);
                    }

                    ImGui::PopID();
                }
                ImGui::EndTable();
            }
            ImGui::EndTabItem();
        }

        if (ImGui::BeginTabItem("Join by Code")) {
            DrawBrokerControls();
            ImGui::Separator();
            ImGui::TextWrapped("Enter the 6-character room code shared by your host:");
            ImGui::Spacing();

            ImGui::SetNextItemWidth(S(180.0f));
            bool submitted = ImGui::InputText(
                "##RoomCode",
                g_roomCodeInput,
                sizeof(g_roomCodeInput),
                ImGuiInputTextFlags_CharsUppercase | ImGuiInputTextFlags_EnterReturnsTrue
            );

            ImGui::SameLine();
            if (ImGui::Button("Paste")) {
                if (const char* clip = ImGui::GetClipboardText()) {
                    snprintf(g_roomCodeInput, sizeof(g_roomCodeInput), "%.15s", clip);
                }
            }

            ImGui::SameLine();
            if (ImGui::Button("Join") || submitted) {
                if (g_roomCodeInput[0] != '\0') {
                    Lin_LobbySetBroker(g_brokerHostInput, static_cast<uint16_t>(g_brokerPortInput));
                    Lin_LobbyJoinByCode(g_roomCodeInput);
                    Lin_OverlaySetOpen(false);
                }
            }

            ImGui::Spacing();
            ImGui::TextDisabled("NAT hole-punching runs automatically with UDP relay fallback.");
            ImGui::EndTabItem();
        }

        if (ImGui::BeginTabItem("Host Match")) {
            ImGui::InputText("Lobby Name", g_hostNameInput, sizeof(g_hostNameInput));

            if (ImGui::BeginCombo("Map", kZombiesMaps[g_selectedMapIdx].label)) {
                for (int i = 0; i < static_cast<int>(std::size(kZombiesMaps)); ++i) {
                    bool selected = (g_selectedMapIdx == i);
                    if (ImGui::Selectable(kZombiesMaps[i].label, selected)) {
                        g_selectedMapIdx = i;
                    }
                    if (selected) ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }

            ImGui::Checkbox("Publish P2P Room Code (via rendezvous.py broker)", &g_publishP2P);
            if (g_publishP2P) {
                DrawBrokerControls();
            }
            ImGui::Spacing();

            if (ImGui::Button("Start Hosting Map")) {
                const char* mapFF = kZombiesMaps[g_selectedMapIdx].fastfile;
                if (g_publishP2P) {
                    Lin_LobbySetBroker(g_brokerHostInput, static_cast<uint16_t>(g_brokerPortInput));
                }
                Lin_LobbyStartHosting(g_hostNameInput, mapFF, g_publishP2P);

                char cmd[128];
                snprintf(cmd, sizeof(cmd), "devmap %s\n", mapFF);
                Lin_QueueCommand(cmd);
            }

            std::string activeCode = Lin_LobbyGetRoomCode();
            if (!activeCode.empty()) {
                ImGui::Separator();
                ImGui::Text("Active Room Code:  %s", activeCode.c_str());
                ImGui::SameLine();
                if (ImGui::Button("Copy Code")) {
                    ImGui::SetClipboardText(activeCode.c_str());
                }
            }

            ImGui::EndTabItem();
        }

        if (ImGui::BeginTabItem("Peers")) {
            ImGui::Checkbox("Pin Room/Peer Status Badge In-Game", &g_pinStatusBadge);
            ImGui::Separator();

            auto peers = Lin_LobbyGetActivePeers();
            if (peers.empty()) {
                ImGui::TextDisabled("No active multiplayer peers detected in the last 15 seconds.");
            } else if (ImGui::BeginTable("##PeersTable", 3,
                                         ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
                ImGui::TableSetupColumn("Peer Address");
                ImGui::TableSetupColumn("Transport", ImGuiTableColumnFlags_WidthFixed, 110.0f);
                ImGui::TableSetupColumn("Last Packet", ImGuiTableColumnFlags_WidthFixed, 95.0f);
                ImGui::TableHeadersRow();

                for (const auto& p : peers) {
                    ImGui::TableNextRow();

                    ImGui::TableSetColumnIndex(0);
                    ImGui::Text("%s:%u", p.ip.c_str(), p.port);

                    ImGui::TableSetColumnIndex(1);
                    ImGui::TextColored(TransportColor(p.transport), "%s", TransportLabel(p.transport));

                    ImGui::TableSetColumnIndex(2);
                    if (p.lastPacketAgeMs < 1000) {
                        ImGui::Text("%d ms ago", p.lastPacketAgeMs);
                    } else {
                        ImGui::Text("%.1f s ago", p.lastPacketAgeMs / 1000.0f);
                    }
                }
                ImGui::EndTable();
            }
            ImGui::EndTabItem();
        }

        if (ImGui::BeginTabItem("Settings", nullptr, tabFlags("Settings"))) {
            OverlaySnapshot snap;
            {
                std::lock_guard<std::mutex> lock(g_snapLock);
                snap = g_snap;
            }
            if (snap.valid) {
                char cmd[128];
                ImGui::BeginChild("##SettingsScroll", ImVec2(0, -S(36.0f)), false);
                if (ImGui::CollapsingHeader("Gameplay & HUD", ImGuiTreeNodeFlags_DefaultOpen)) {
                    bool ch = snap.drawCrosshair;
                    if (ImGui::Checkbox("Show Crosshair (cg_drawCrosshair)", &ch)) {
                        std::snprintf(cmd, sizeof(cmd), "set cg_drawCrosshair %d\n", ch ? 1 : 0);
                        Lin_QueueCommand(cmd);
                    }
                    bool chDyn = snap.crosshairDynamic;
                    if (ImGui::Checkbox("Dynamic Crosshair", &chDyn)) {
                        std::snprintf(cmd, sizeof(cmd), "set cg_crosshairDynamic %d\n", chDyn ? 1 : 0);
                        Lin_QueueCommand(cmd);
                    }
                    float fov = snap.fov;
                    ImGui::SetNextItemWidth(S(200.0f));
                    if (ImGui::SliderFloat("Field of View (cg_fov)", &fov, 65.0f, 120.0f, "%.0f")) {
                        std::snprintf(cmd, sizeof(cmd), "set cg_fov %.1f\n", fov);
                        Lin_QueueCommand(cmd);
                    }
                }
                if (ImGui::CollapsingHeader("Mouse & Gamepad", ImGuiTreeNodeFlags_DefaultOpen)) {
                    float sens = snap.sensitivity;
                    ImGui::SetNextItemWidth(S(200.0f));
                    if (ImGui::SliderFloat("Mouse Sensitivity", &sens, 0.5f, 15.0f, "%.2f")) {
                        std::snprintf(cmd, sizeof(cmd), "set sensitivity %.3f\n", sens);
                        Lin_QueueCommand(cmd);
                    }
                    bool inv = snap.invertY;
                    if (ImGui::Checkbox("Invert Y-Axis", &inv)) {
                        std::snprintf(cmd, sizeof(cmd), "set m_pitch %s\n", inv ? "-0.022" : "0.022");
                        Lin_QueueCommand(cmd);
                    }
                    bool gp = snap.gpadEnabled;
                    if (ImGui::Checkbox("Enable Gamepad (gpad_enabled)", &gp)) {
                        std::snprintf(cmd, sizeof(cmd), "set gpad_enabled %d\n", gp ? 1 : 0);
                        Lin_QueueCommand(cmd);
                    }
                    bool gpAuto = snap.gpadAuto;
                    if (ImGui::Checkbox("Use controller automatically when connected", &gpAuto)) {
                        std::snprintf(cmd, sizeof(cmd), "set gpad_autoenable %d\n", gpAuto ? 1 : 0);
                        Lin_QueueCommand(cmd);
                    }
                    bool gpRumble = snap.gpadRumble;
                    if (ImGui::Checkbox("Controller Vibration", &gpRumble)) {
                        std::snprintf(cmd, sizeof(cmd), "set gpad_rumble %d\n", gpRumble ? 1 : 0);
                        Lin_QueueCommand(cmd);
                    }
                    float gpRumbleStr = snap.gpadRumbleStrength;
                    ImGui::SetNextItemWidth(S(200.0f));
                    if (ImGui::SliderFloat("Vibration Strength", &gpRumbleStr, 0.0f, 2.0f, "%.2f")) {
                        std::snprintf(cmd, sizeof(cmd), "set gpad_rumble_strength %.2f\n", gpRumbleStr);
                        Lin_QueueCommand(cmd);
                    }
                    bool gpLight = snap.gpadLightbar;
                    if (ImGui::Checkbox("DualSense / DS4 Light Bar", &gpLight)) {
                        std::snprintf(cmd, sizeof(cmd), "set gpad_lightbar %d\n", gpLight ? 1 : 0);
                        Lin_QueueCommand(cmd);
                    }
                    bool gpInv = snap.gpadInvert;
                    if (ImGui::Checkbox("Invert Controller Look (Y axis)", &gpInv)) {
                        std::snprintf(cmd, sizeof(cmd), "set input_invertPitch %d\n", gpInv ? 1 : 0);
                        Lin_QueueCommand(cmd);
                    }
                    float gpDz = snap.gpadDeadzone;
                    ImGui::SetNextItemWidth(S(200.0f));
                    if (ImGui::SliderFloat("Stick Deadzone", &gpDz, 0.0f, 0.5f, "%.2f")) {
                        std::snprintf(cmd, sizeof(cmd), "set gpad_stick_deadzone_min %.2f\n", gpDz);
                        Lin_QueueCommand(cmd);
                    }
                    const char* aimLabels[] = { "Off", "Slowdown only", "Console default (slowdown, lock-on, ADS snap)" };
                    int gpAim = snap.gpadAimAssist;
                    ImGui::SetNextItemWidth(S(240.0f));
                    if (ImGui::Combo("Aim Assist", &gpAim, aimLabels, 3)) {
                        std::snprintf(cmd, sizeof(cmd), "set gpad_aimassist %d\n", gpAim);
                        Lin_QueueCommand(cmd);
                    }
                    const char* gyroLabels[] = { "Off", "Always on", "While aiming down sights" };
                    int gpGyro = snap.gpadGyro;
                    ImGui::SetNextItemWidth(S(220.0f));
                    if (ImGui::Combo("Gyro Aiming", &gpGyro, gyroLabels, 3)) {
                        std::snprintf(cmd, sizeof(cmd), "set gpad_gyro %d\n", gpGyro);
                        Lin_QueueCommand(cmd);
                    }
                    float gpGyroSens = snap.gpadGyroSens;
                    ImGui::SetNextItemWidth(S(200.0f));
                    if (ImGui::SliderFloat("Gyro Sensitivity", &gpGyroSens, 0.1f, 5.0f, "%.2f")) {
                        std::snprintf(cmd, sizeof(cmd), "set gpad_gyro_sens %.2f\n", gpGyroSens);
                        Lin_QueueCommand(cmd);
                    }
                    bool gpGyroInv = snap.gpadGyroInvert;
                    if (ImGui::Checkbox("Invert Gyro Pitch", &gpGyroInv)) {
                        std::snprintf(cmd, sizeof(cmd), "set gpad_gyro_invert %d\n", gpGyroInv ? 1 : 0);
                        Lin_QueueCommand(cmd);
                    }
                    const char* promptLabels[] = { "Follow last used device", "Always controller", "Always keyboard" };
                    int gpPrompts = snap.gpadPrompts;
                    ImGui::SetNextItemWidth(S(220.0f));
                    if (ImGui::Combo("Button Prompts", &gpPrompts, promptLabels, 3)) {
                        std::snprintf(cmd, sizeof(cmd), "set gpad_prompts %d\n", gpPrompts);
                        Lin_QueueCommand(cmd);
                    }
                    const char* glyphLabels[] = { "Match controller", "Xbox", "PlayStation", "Nintendo" };
                    int gpGlyphs = snap.gpadGlyphs;
                    ImGui::SetNextItemWidth(S(200.0f));
                    if (ImGui::Combo("Prompt Icons", &gpGlyphs, glyphLabels, 4)) {
                        std::snprintf(cmd, sizeof(cmd), "set gpad_glyphs %d\n", gpGlyphs);
                        Lin_QueueCommand(cmd);
                    }
                }
                if (ImGui::CollapsingHeader("Audio")) {
                    float master = snap.masterVol;
                    ImGui::SetNextItemWidth(S(200.0f));
                    if (ImGui::SliderFloat("Master Volume", &master, 0.0f, 1.0f, "%.2f")) {
                        std::snprintf(cmd, sizeof(cmd), "set snd_menu_master %.2f\n", master);
                        Lin_QueueCommand(cmd);
                    }
                    float sfx = snap.sfxVol;
                    ImGui::SetNextItemWidth(S(200.0f));
                    if (ImGui::SliderFloat("SFX Volume", &sfx, 0.0f, 1.0f, "%.2f")) {
                        std::snprintf(cmd, sizeof(cmd), "set snd_menu_sfx %.2f\n", sfx);
                        Lin_QueueCommand(cmd);
                    }
                    float music = snap.musicVol;
                    ImGui::SetNextItemWidth(S(200.0f));
                    if (ImGui::SliderFloat("Music Volume", &music, 0.0f, 1.0f, "%.2f")) {
                        std::snprintf(cmd, sizeof(cmd), "set snd_menu_music %.2f\n", music);
                        Lin_QueueCommand(cmd);
                    }
                    float voice = snap.voiceVol;
                    ImGui::SetNextItemWidth(S(200.0f));
                    if (ImGui::SliderFloat("Voice Volume", &voice, 0.0f, 1.0f, "%.2f")) {
                        std::snprintf(cmd, sizeof(cmd), "set snd_menu_voice %.2f\n", voice);
                        Lin_QueueCommand(cmd);
                    }
                }
                if (ImGui::CollapsingHeader("Video & Lighting", ImGuiTreeNodeFlags_DefaultOpen)) {
                    static const char* kUpscaleLabels[] = {
                        "Off (Custom Scale)",
                        "Intel XeSS On (Custom Scale)",
                        "Intel XeSS Native AA (100%)",
                        "Intel XeSS Ultra Quality (77%)",
                        "Intel XeSS Quality (67%)",
                        "Intel XeSS Balanced (59%)",
                        "Intel XeSS Performance (50%)",
                        "AMD FSR On (Custom Scale)",
                        "AMD FSR Native AA (100%)",
                        "AMD FSR Ultra Quality (77%)",
                        "AMD FSR Quality (67%)",
                        "AMD FSR Balanced (59%)",
                        "AMD FSR Performance (50%)"
                    };
                    static const char* kUpscaleNames[] = {
                        "off",
                        "xess_on", "xess_aa", "xess_ultra_quality", "xess_quality", "xess_balanced", "xess_performance",
                        "fsr_on", "fsr_aa", "fsr_ultra_quality", "fsr_quality", "fsr_balanced", "fsr_performance"
                    };
                    static const float kTierScales[] = {
                        -1.0f,
                        -1.0f, 1.00f, 0.77f, 0.67f, 0.59f, 0.50f,
                        -1.0f, 1.00f, 0.77f, 0.67f, 0.59f, 0.50f
                    };
                    int upMode = snap.vkUpscale;
                    ImGui::SetNextItemWidth(S(240.0f));
                    if (ImGui::Combo("Upscaling / AA (Vulkan)", &upMode, kUpscaleLabels, 13)) {
                        std::snprintf(cmd, sizeof(cmd), "set r_vk_upscale %s\n", kUpscaleNames[upMode]);
                        Lin_QueueCommand(cmd);
                        if (kTierScales[upMode] > 0.0f) {
                            std::snprintf(cmd, sizeof(cmd), "set r_vk_renderScale %.2f\n", kTierScales[upMode]);
                            Lin_QueueCommand(cmd);
                        }
                    }
                    int scalePct = static_cast<int>(std::lround(snap.vkRenderScale * 100.0f));
                    ImGui::SetNextItemWidth(S(200.0f));
                    if (ImGui::SliderInt("3D Render Scale", &scalePct, 50, 100, "%d%%")) {
                        std::snprintf(cmd, sizeof(cmd), "set r_vk_renderScale %.2f\n", scalePct / 100.0f);
                        Lin_QueueCommand(cmd);
                        if (upMode >= 2 && upMode <= 6) {
                            Lin_QueueCommand("set r_vk_upscale xess_on\n");
                        } else if (upMode >= 8 && upMode <= 12) {
                            Lin_QueueCommand("set r_vk_upscale fsr_on\n");
                        }
                    }
                    float sharp = snap.vkSharpness;
                    ImGui::SetNextItemWidth(S(200.0f));
                    if (ImGui::SliderFloat("Upscaler Sharpness", &sharp, 0.0f, 1.0f, "%.2f")) {
                        std::snprintf(cmd, sizeof(cmd), "set r_vk_sharpness %.2f\n", sharp);
                        Lin_QueueCommand(cmd);
                    }
                    float gamma = snap.gamma;
                    ImGui::SetNextItemWidth(S(200.0f));
                    if (ImGui::SliderFloat("Brightness / Gamma", &gamma, 0.5f, 2.0f, "%.2f")) {
                        std::snprintf(cmd, sizeof(cmd), "set r_gamma %.2f\n", gamma);
                        Lin_QueueCommand(cmd);
                    }
                    int maxfps = snap.maxFps;
                    ImGui::SetNextItemWidth(S(200.0f));
                    if (ImGui::SliderInt("Max FPS (0 = unlimited)", &maxfps, 0, 240)) {
                        std::snprintf(cmd, sizeof(cmd), "set com_maxfps %d\n", maxfps);
                        Lin_QueueCommand(cmd);
                    }
                    bool vsync = snap.vsync;
                    if (ImGui::Checkbox("VSync (r_vsync)", &vsync)) {
                        std::snprintf(cmd, sizeof(cmd), "set r_vsync %d\n", vsync ? 1 : 0);
                        Lin_QueueCommand(cmd);
                    }
                    static const char* kPresetLabels[] = { "Custom", "Low", "Medium", "High", "Ultra" };
                    static int s_presetIdx = 0;
                    ImGui::SetNextItemWidth(S(160.0f));
                    if (ImGui::Combo("Quality Preset", &s_presetIdx, kPresetLabels, 5) && s_presetIdx > 0) {
                        struct PV { const char* k; const char* v[4]; };
                        static const PV kPresetVals[] = {
                            { "r_picmip",                 { "3", "2", "1", "0" } },
                            { "r_picmip_bump",            { "3", "2", "1", "0" } },
                            { "r_picmip_spec",            { "3", "2", "1", "0" } },
                            { "r_texFilterAnisoMax",      { "2", "4", "8", "16" } },
                            { "r_aaSamples",              { "1", "1", "2", "4" } },
                            { "sm_enable",                { "0", "1", "1", "1" } },
                            { "r_glow_allowed",           { "0", "1", "1", "1" } },
                            { "r_dof_enable",             { "0", "0", "1", "1" } },
                            { "r_specular",               { "0", "1", "1", "1" } },
                            { "r_distortion",             { "0", "1", "1", "1" } },
                            { "r_zfeather",               { "0", "0", "1", "1" } },
                            { "r_drawWater",              { "1", "1", "1", "1" } },
                            { "r_gfxopt_dynamic_foliage", { "0", "0", "1", "1" } },
                            { "cg_brass",                 { "0", "1", "1", "1" } },
                        };
                        std::string batch = "set r_picmip_manual 1\n";
                        for (const PV& pv : kPresetVals) {
                            batch += "set ";
                            batch += pv.k;
                            batch += " ";
                            batch += pv.v[s_presetIdx - 1];
                            batch += "\n";
                        }
                        Lin_QueueCommand(batch.c_str());
                    }
                    if (ImGui::CollapsingHeader("Advanced Graphics")) {
                        static const char* kAnisoLabels[] = { "Off (1x)", "2x", "4x", "8x", "16x" };
                        static const int kAnisoVals[] = { 1, 2, 4, 8, 16 };
                        int anisoIdx = 3;
                        for (int ai = 0; ai < 5; ++ai) { if (snap.anisoMax <= kAnisoVals[ai]) { anisoIdx = ai; break; } }
                        ImGui::SetNextItemWidth(S(160.0f));
                        if (ImGui::Combo("Anisotropic Filtering", &anisoIdx, kAnisoLabels, 5)) {
                            std::snprintf(cmd, sizeof(cmd), "set r_texFilterAnisoMax %d\n", kAnisoVals[anisoIdx]);
                            Lin_QueueCommand(cmd);
                            s_presetIdx = 0;
                        }
                        bool shadows = snap.shadows;
                        if (ImGui::Checkbox("Dynamic Shadows (sm_enable)", &shadows)) {
                            std::snprintf(cmd, sizeof(cmd), "set sm_enable %d\n", shadows ? 1 : 0);
                            Lin_QueueCommand(cmd);
                            s_presetIdx = 0;
                        }
                        bool glow = snap.glow;
                        if (ImGui::Checkbox("Bloom / Glow (r_glow_allowed)", &glow)) {
                            std::snprintf(cmd, sizeof(cmd), "set r_glow_allowed %d\n", glow ? 1 : 0);
                            Lin_QueueCommand(cmd);
                            s_presetIdx = 0;
                        }
                        bool dof = snap.dof;
                        if (ImGui::Checkbox("Depth of Field (r_dof_enable)", &dof)) {
                            std::snprintf(cmd, sizeof(cmd), "set r_dof_enable %d\n", dof ? 1 : 0);
                            Lin_QueueCommand(cmd);
                            s_presetIdx = 0;
                        }
                        bool dist = snap.distortion;
                        if (ImGui::Checkbox("Distortion (r_distortion)", &dist)) {
                            std::snprintf(cmd, sizeof(cmd), "set r_distortion %d\n", dist ? 1 : 0);
                            Lin_QueueCommand(cmd);
                            s_presetIdx = 0;
                        }
                        bool norm = snap.normalMaps;
                        if (ImGui::Checkbox("Normal Maps (r_normalMap)", &norm)) {
                            std::snprintf(cmd, sizeof(cmd), "set r_normalMap %d\n", norm ? 1 : 0);
                            Lin_QueueCommand(cmd);
                            s_presetIdx = 0;
                        }
                        bool spec = snap.specular;
                        if (ImGui::Checkbox("Specular Lighting (r_specular)", &spec)) {
                            std::snprintf(cmd, sizeof(cmd), "set r_specular %d\n", spec ? 1 : 0);
                            Lin_QueueCommand(cmd);
                            s_presetIdx = 0;
                        }
                        static const char* kAaLabels[] = { "Off (1x)", "2x MSAA", "4x MSAA", "8x MSAA" };
                        static const int kAaVals[] = { 1, 2, 4, 8 };
                        int aaIdx = 0;
                        for (int ai = 0; ai < 4; ++ai) { if (snap.aaSamples == kAaVals[ai]) { aaIdx = ai; break; } }
                        ImGui::SetNextItemWidth(S(160.0f));
                        if (ImGui::Combo("Anti-Aliasing (Apply Video)", &aaIdx, kAaLabels, 4)) {
                            std::snprintf(cmd, sizeof(cmd), "set r_aaSamples %d\n", kAaVals[aaIdx]);
                            Lin_QueueCommand(cmd);
                            s_presetIdx = 0;
                        }
                        static const char* kTexLabels[] = { "Extra", "High", "Normal", "Low" };
                        int texIdx = snap.picmip;
                        ImGui::SetNextItemWidth(S(160.0f));
                        if (ImGui::Combo("Texture Quality (Apply Video)", &texIdx, kTexLabels, 4)) {
                            std::snprintf(cmd, sizeof(cmd), "set r_picmip_manual 1\nset r_picmip %d\nset r_picmip_bump %d\nset r_picmip_spec %d\n", texIdx, texIdx, texIdx);
                            Lin_QueueCommand(cmd);
                            s_presetIdx = 0;
                        }
                    }
                    bool fs = snap.fullscreen;
                    if (ImGui::Checkbox("Fullscreen (requires Apply Video)", &fs)) {
                        std::snprintf(cmd, sizeof(cmd), "set r_fullscreen %d\n", fs ? 1 : 0);
                        Lin_QueueCommand(cmd);
                    }
                    bool bl = snap.borderless;
                    if (ImGui::Checkbox("Borderless Window (requires Apply Video)", &bl)) {
                        std::snprintf(cmd, sizeof(cmd), "set r_borderless %d\n", bl ? 1 : 0);
                        Lin_QueueCommand(cmd);
                    }
                    if (ImGui::Button("Apply Video (vid_restart)")) {
                        Lin_QueueCommand("vid_restart\n");
                    }
                }
                ImGui::EndChild();
                if (ImGui::Button("Save Config (config.cfg)")) {
                    Lin_QueueCommand("writeconfig config.cfg\n");
                }
            }
            ImGui::EndTabItem();
        }

        if (ImGui::BeginTabItem("Controls", nullptr, tabFlags("Controls"))) {
            static int s_rebindingIdx = -1;
            OverlaySnapshot snap;
            {
                std::lock_guard<std::mutex> lock(g_snapLock);
                snap = g_snap;
            }
            if (s_rebindingIdx >= 0) {
                if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
                    s_rebindingIdx = -1;
                } else if (const char* newKey = PollPressedCoDKey()) {
                    char cmd[192];
                    if (snap.bindKeynums[s_rebindingIdx] >= 0 && snap.bindKeys[s_rebindingIdx][0] != '\0') {
                        std::snprintf(cmd, sizeof(cmd), "unbind \"%s\"\nbind \"%s\" \"%s\"\nwriteconfig config.cfg\n",
                                      snap.bindKeys[s_rebindingIdx], newKey, kBindActions[s_rebindingIdx].cmd);
                    } else {
                        std::snprintf(cmd, sizeof(cmd), "bind \"%s\" \"%s\"\nwriteconfig config.cfg\n",
                                      newKey, kBindActions[s_rebindingIdx].cmd);
                    }
                    Lin_QueueCommand(cmd);
                    s_rebindingIdx = -1;
                }
            }

            ImGui::TextDisabled("Click a key button, then press any key or mouse button (Esc cancels).");
            ImGui::BeginChild("##ControlsScroll", ImVec2(0, -S(36.0f)), false);
            if (ImGui::BeginTable("##BindTable", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH)) {
                ImGui::TableSetupColumn("Action", ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableSetupColumn("Current Key", ImGuiTableColumnFlags_WidthFixed, S(130.0f));
                ImGui::TableSetupColumn("##Rebind", ImGuiTableColumnFlags_WidthFixed, S(110.0f));
                ImGui::TableHeadersRow();
                for (int i = 0; i < static_cast<int>(std::size(kBindActions)); ++i) {
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0);
                    ImGui::TextUnformatted(kBindActions[i].label);
                    ImGui::TableSetColumnIndex(1);
                    if (s_rebindingIdx == i) {
                        ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.2f, 1.0f), "Press key...");
                    } else {
                        ImGui::TextUnformatted(snap.bindKeys[i]);
                    }
                    ImGui::TableSetColumnIndex(2);
                    char btn[32];
                    std::snprintf(btn, sizeof(btn), "%s##rb%d", s_rebindingIdx == i ? "Cancel" : "Rebind", i);
                    if (ImGui::SmallButton(btn)) {
                        s_rebindingIdx = (s_rebindingIdx == i) ? -1 : i;
                    }
                }
                ImGui::EndTable();
            }
            ImGui::EndChild();
            if (ImGui::Button("Save Binds (config.cfg)")) {
                Lin_QueueCommand("writeconfig config.cfg\n");
            }
            ImGui::EndTabItem();
        }

        if (ImGui::BeginTabItem("Split-Screen", nullptr, tabFlags("Split-Screen"))) {
            OverlaySnapshot snap;
            {
                std::lock_guard<std::mutex> lock(g_snapLock);
                snap = g_snap;
            }
            ImGui::TextWrapped("Add or drop local split-screen players (2-4) while in a match:");
            ImGui::Spacing();
            for (int p = 1; p < 4; ++p) {
                ImGui::PushID(p);
                char label[32];
                std::snprintf(label, sizeof(label), "Player %d", p + 1);
                ImGui::Text("%-10s", label);
                ImGui::SameLine();
                if (snap.splitActive[p]) {
                    ImGui::TextColored(ImVec4(0.35f, 0.9f, 0.45f, 1.0f), "Active");
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Drop")) {
                        char cmd[48];
                        std::snprintf(cmd, sizeof(cmd), "splitscreen_leave %d\n", p + 1);
                        Lin_QueueCommand(cmd);
                    }
                } else {
                    ImGui::TextDisabled("Inactive");
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Join")) {
                        char cmd[48];
                        std::snprintf(cmd, sizeof(cmd), "splitscreen_join %d\n", p + 1);
                        Lin_QueueCommand(cmd);
                    }
                }
                ImGui::SameLine();
                ImGui::SetNextItemWidth(S(140.0f));
                float ss = snap.splitSens[p];
                if (ImGui::SliderFloat("Look Sens", &ss, 0.25f, 3.0f, "%.2fx")) {
                    char cmd[64];
                    std::snprintf(cmd, sizeof(cmd), "set bo1_splitsens%d %.2f\n", p + 1, ss);
                    Lin_QueueCommand(cmd);
                }
                ImGui::PopID();
            }

            ImGui::Separator();
            ImGui::Text("Input Devices (KB/M & Controllers)");
            const char* kbmLabels[] = { "None (Disabled)", "Player 1 (Default)", "Player 2", "Player 3", "Player 4" };
            int kbmIdx = (snap.kbmPlayer >= 0 && snap.kbmPlayer <= 4) ? snap.kbmPlayer : 1;
            ImGui::SetNextItemWidth(S(180.0f));
            if (ImGui::BeginCombo("Keyboard & Mouse", kbmLabels[kbmIdx])) {
                for (int i = 0; i < 5; ++i) {
                    bool sel = (kbmIdx == i);
                    if (ImGui::Selectable(kbmLabels[i], sel)) {
                        char cmd[64];
                        std::snprintf(cmd, sizeof(cmd), "set bo1_kbm_player %d\n", i);
                        Lin_QueueCommand(cmd);
                    }
                    if (sel) ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }

            for (int p = 0; p < 4; ++p) {
                ImGui::PushID(100 + p);
                char comboLabel[32];
                std::snprintf(comboLabel, sizeof(comboLabel), "Player %d Pad", p + 1);
                char preview[80];
                if (snap.playerPad[p] >= 0 && snap.playerPad[p] < snap.padCount) {
                    std::snprintf(preview, sizeof(preview), "Pad %d: %s", snap.playerPad[p] + 1, snap.padNames[snap.playerPad[p]]);
                } else {
                    std::snprintf(preview, sizeof(preview), p == 0 ? "Auto / None" : "None");
                }
                ImGui::SetNextItemWidth(S(240.0f));
                if (ImGui::BeginCombo(comboLabel, preview)) {
                    if (ImGui::Selectable("None", snap.playerPad[p] < 0)) {
                        char cmd[64];
                        std::snprintf(cmd, sizeof(cmd), "bo1_pad_assign %d -1\n", p);
                        Lin_QueueCommand(cmd);
                    }
                    for (int i = 0; i < snap.padCount; ++i) {
                        char item[80];
                        std::snprintf(item, sizeof(item), "Pad %d: %s", i + 1, snap.padNames[i]);
                        bool sel = (snap.playerPad[p] == i);
                        if (ImGui::Selectable(item, sel)) {
                            char cmd[64];
                            std::snprintf(cmd, sizeof(cmd), "bo1_pad_assign %d %d\n", p, i);
                            Lin_QueueCommand(cmd);
                        }
                        if (sel) ImGui::SetItemDefaultFocus();
                    }
                    ImGui::EndCombo();
                }
                ImGui::PopID();
            }
            if (ImGui::SmallButton("Reset to Player 1 Defaults")) {
                Lin_QueueCommand("set bo1_kbm_player 1\nbo1_pad_assign reset\n");
            }
            ImGui::EndTabItem();
        }

        ImGui::EndTabBar();
    }

    // x64 bring-up: one-click render / HUD isolation for the black-screen investigation. Each box sends the dvar
    // through the main-thread command queue; the state shown is what was last sent from here.
    if (ImGui::CollapsingHeader("Diagnostics")) {
        static bool s_hide2D, s_fullbright, s_whiteColor, s_whiteLight;
        char cmd[96];
        if (ImGui::Checkbox("Hide 2D / HUD (cg_draw2D 0)", &s_hide2D)) {
            std::snprintf(cmd, sizeof(cmd), "cg_draw2D %d\n", s_hide2D ? 0 : 1);
            Lin_QueueCommand(cmd);
        }
        if (ImGui::Checkbox("Fullbright (r_fullbright 1)", &s_fullbright)) {
            std::snprintf(cmd, sizeof(cmd), "sv_cheats 1\nr_fullbright %d\n", s_fullbright ? 1 : 0);
            Lin_QueueCommand(cmd);
        }
        if (ImGui::Checkbox("White textures (r_colorMap White)", &s_whiteColor)) {
            std::snprintf(cmd, sizeof(cmd), "sv_cheats 1\nr_colorMap %s\n", s_whiteColor ? "White" : "Unchanged");
            Lin_QueueCommand(cmd);
        }
        if (ImGui::Checkbox("White lightmaps (r_lightMap White)", &s_whiteLight)) {
            std::snprintf(cmd, sizeof(cmd), "sv_cheats 1\nr_lightMap %s\n", s_whiteLight ? "White" : "Unchanged");
            Lin_QueueCommand(cmd);
        }
        ImGui::TextWrapped("The render options are cheat dvars, so they turn sv_cheats on (solo only).");
    }

    ImGui::Separator();
    if (ImGui::Button("Resume / Close (F1)")) {
        Lin_OverlaySetOpen(false);
    }
    {
        OverlaySnapshot footSnap;
        {
            std::lock_guard<std::mutex> lock(g_snapLock);
            footSnap = g_snap;
        }
        if (footSnap.inGame) {
            ImGui::SameLine();
            if (ImGui::Button("Quit to Launcher")) {
                Lin_QueueCommand("disconnect\n");
            }
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Quit to Desktop")) {
        Lin_QueueCommand("quit\n");
    }

    bool openQuitModal = false;
    {
        std::lock_guard<std::mutex> lock(g_snapLock);
        if (g_quitPromptRequested) {
            g_quitPromptRequested = false;
            openQuitModal = true;
        }
    }
    if (openQuitModal) {
        ImGui::OpenPopup("Quit Match?##BO1Quit");
    }
    if (ImGui::BeginPopupModal("Quit Match?##BO1Quit", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("Where would you like to quit to?");
        ImGui::Spacing();
        if (ImGui::Button("Quit to In-Game Launcher", ImVec2(S(200.0f), 0.0f))) {
            ImGui::CloseCurrentPopup();
            Lin_QueueCommand("disconnect\n");
        }
        ImGui::SameLine();
        if (ImGui::Button("Quit to Desktop", ImVec2(S(150.0f), 0.0f))) {
            ImGui::CloseCurrentPopup();
            Lin_QueueCommand("quit\n");
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(S(90.0f), 0.0f))) {
            ImGui::CloseCurrentPopup();
            Lin_OverlaySetOpen(false);
        }
        ImGui::EndPopup();
    }

    ImGui::End();
}

} // namespace

void Lin_QueueCommand(const char* text) {
    if (!text || !*text) return;
    std::lock_guard<std::mutex> lock(g_cmdLock);
    g_pendingCmds += text;
    if (g_pendingCmds.back() != '\n') g_pendingCmds += '\n';
}

void Lin_OverlayFlushCommands() {
    std::string cmds;
    {
        std::lock_guard<std::mutex> lock(g_cmdLock);
        cmds.swap(g_pendingCmds);
    }
    if (!cmds.empty()) Cbuf_AddText(0, cmds.c_str());
    RefreshOverlaySnapshot();
}

void Lin_OverlayOpenTab(const char* tabName) {
    {
        std::lock_guard<std::mutex> lock(g_snapLock);
        g_pendingTab = tabName ? tabName : "";
    }
    Lin_OverlaySetOpen(true);
}

void Lin_OverlayRequestQuitPrompt() {
    {
        std::lock_guard<std::mutex> lock(g_snapLock);
        g_quitPromptRequested = true;
    }
    Lin_OverlaySetOpen(true);
}

#ifdef _WIN64
void Lin_OverlayInit(HWND hwnd, IDirect3DDevice9* device) {
    if (g_initialized || !hwnd || !device) return;

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();

    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;

    ImGui::StyleColorsDark();
    g_baseStyle = ImGui::GetStyle();
    g_baseStyleSet = true;

    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX9_Init(device);

    g_initialized = true;
}

void Lin_OverlayShutdown() {
    if (!g_initialized) return;
    ImGui_ImplDX9_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    g_initialized = false;
    g_open        = false;
}
#else
void Lin_OverlayInit(SDL_Window* window, IDirect3DDevice9* device) {
    if (g_initialized || !window || !device) return;

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();

    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;

    ImGui::StyleColorsDark();
    g_baseStyle = ImGui::GetStyle();
    g_baseStyleSet = true;

    ImGui_ImplSDL3_InitForOther(window);
    ImGui_ImplDX9_Init(device);

    g_initialized = true;
}

void Lin_OverlayShutdown() {
    if (!g_initialized) return;
    ImGui_ImplDX9_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
    g_initialized = false;
    g_open        = false;
}
#endif

void Lin_OverlayPreReset() {
    if (g_initialized) {
        ImGui_ImplDX9_InvalidateDeviceObjects();
    }
}

void Lin_OverlayPostReset() {
    if (g_initialized) {
        ImGui_ImplDX9_CreateDeviceObjects();
    }
}

bool Lin_OverlayIsOpen() {
    return g_open;
}

void Lin_OverlaySetOpen(bool open) {
    if (g_open == open) return;
    g_open = open;

#ifdef _WIN64
    if (g_open) {
        {
            std::lock_guard<std::mutex> lock(g_inputLock);
            g_inputQueue.clear();
        }
        ClipCursor(nullptr);
        while (ShowCursor(TRUE) < 0) {}
        Lin_LobbyScanLAN();
    } else {
        while (ShowCursor(FALSE) >= 0) {}
    }
#else
    if (g_open) {
        g_prevGrab = g_sdlWindow ? SDL_GetWindowRelativeMouseMode(g_sdlWindow) : false;
        Lin_SetMouseGrab(false);
        Lin_LobbyScanLAN();
    } else {
        Lin_SetMouseGrab(g_prevGrab);
    }
#endif
}

#ifdef _WIN64
LRESULT Lin_OverlayWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam, bool* outHandled) {
    if (outHandled) *outHandled = false;
    if (!g_initialized) return 0;

    if ((msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) && !(lParam & (1LL << 30))) {
        if (wParam == VK_F1 || wParam == VK_INSERT) {
            Lin_OverlaySetOpen(!g_open);
            if (outHandled) *outHandled = true;
            return 0;
        }
    }

    if (!g_open) return 0;

    if (msg == WM_KEYDOWN && wParam == VK_ESCAPE) {
        Lin_OverlaySetOpen(false);
        if (outHandled) *outHandled = true;
        return 0;
    }

    const bool isInput =
        (msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST) || (msg >= WM_KEYFIRST && msg <= WM_KEYLAST) ||
        msg == WM_INPUT || msg == WM_SETCURSOR || msg == WM_MOUSELEAVE || msg == WM_NCMOUSEMOVE ||
        msg == WM_NCMOUSELEAVE || msg == WM_CAPTURECHANGED;

    // Only eat input: focus, size, activation and close must still reach the game's own window procedure.
    if (!isInput && msg != WM_KILLFOCUS && msg != WM_SETFOCUS) return 0;

    if (msg == WM_SETCURSOR) {
        // ImGui draws its own cursor while open; hide the OS one over the client area.
        if (LOWORD(lParam) == HTCLIENT) {
            SetCursor(nullptr);
            if (outHandled) *outHandled = true;
            return TRUE;
        }
        return 0;
    }

    {
        std::lock_guard<std::mutex> lock(g_inputLock);
        if (g_inputQueue.size() < 4096)
            g_inputQueue.push_back({hWnd, msg, wParam, lParam});
    }
    if (msg == WM_KILLFOCUS || msg == WM_SETFOCUS) return 0;  // let the game see focus changes too
    if (outHandled) *outHandled = true;
    return 0;
}
#else
bool Lin_OverlayProcessEvent(const SDL_Event* ev) {
    if (!g_initialized || !ev) return false;

    if (ev->type == SDL_EVENT_KEY_DOWN && !ev->key.repeat) {
        if (ev->key.scancode == SDL_SCANCODE_F1 || ev->key.scancode == SDL_SCANCODE_INSERT) {
            Lin_OverlaySetOpen(!g_open);
            return true;
        }
    }

    if (!g_open) return false;

    if (ev->type == SDL_EVENT_KEY_DOWN && ev->key.scancode == SDL_SCANCODE_ESCAPE) {
        Lin_OverlaySetOpen(false);
        return true;
    }

    ImGui_ImplSDL3_ProcessEvent(ev);
    return true;
}
#endif

void Lin_OverlayRender(IDirect3DDevice9* device) {
    if (!g_initialized || !device) return;

    const bool hasBadgeContent =
        g_pinStatusBadge && (!Lin_LobbyGetRoomCode().empty() || !Lin_LobbyGetActivePeers().empty());

    const char* ytStatus = TheaterYT_StatusText();
    const bool hasYtStatus = (ytStatus && *ytStatus);
    const char* ytQueued = TheaterYT_QueuedText();
    const bool hasYtQueued = (ytQueued && *ytQueued);
    const bool ytTicker = hasYtStatus || hasYtQueued || TheaterYT_IsPlaying();
    if (TheaterYT_ConsumeVideoReady()) {
        extern void CL_AddReliableCommand(int localClientNum, const char* cmd);
        CL_AddReliableCommand(0, "bo1_yt_ready");
    }
    if (!g_open && !hasBadgeContent && !TheaterYT_IsPromptOpen() && !ytTicker) {
        return;
    }

#ifdef _WIN64
    {
        std::vector<QueuedMsg> pending;
        {
            std::lock_guard<std::mutex> lock(g_inputLock);
            pending.swap(g_inputQueue);
        }
        for (const QueuedMsg& m : pending)
            ImGui_ImplWin32_WndProcHandler(m.hwnd, m.msg, m.wParam, m.lParam);
    }
#endif

    ImGui_ImplDX9_NewFrame();
#ifdef _WIN64
    ImGui_ImplWin32_NewFrame();
#else
    ImGui_ImplSDL3_NewFrame();
#endif

    ImGuiIO& io = ImGui::GetIO();
    const float autoScale = io.DisplaySize.y > 0.0f ? io.DisplaySize.y / 720.0f : 1.0f;
    const float target = std::clamp(std::round(autoScale * g_uiScaleUser * 8.0f) / 8.0f, 0.5f, 4.0f);
    if (g_baseStyleSet && std::fabs(target - g_appliedScale) > 0.001f) {
        ImGuiStyle& style = ImGui::GetStyle();
        style = g_baseStyle;
        style.ScaleAllSizes(target);
        style.FontScaleMain = target;
        g_appliedScale = target;
    }
    // Draw ImGui's own cursor: the game hides/recentres the OS one while it owns the mouse.
    io.MouseDrawCursor = g_open;

#ifdef _WIN64
    if (g_open) {
        extern DWORD WINAPI BO1_XInputGetState(DWORD index, XINPUT_STATE *state);
        XINPUT_STATE xs = {};
        if (BO1_XInputGetState(0, &xs) == ERROR_SUCCESS) {
            const WORD b = xs.Gamepad.wButtons;
            io.AddKeyEvent(ImGuiKey_GamepadDpadUp,    (b & XINPUT_GAMEPAD_DPAD_UP) != 0);
            io.AddKeyEvent(ImGuiKey_GamepadDpadDown,  (b & XINPUT_GAMEPAD_DPAD_DOWN) != 0);
            io.AddKeyEvent(ImGuiKey_GamepadDpadLeft,  (b & XINPUT_GAMEPAD_DPAD_LEFT) != 0);
            io.AddKeyEvent(ImGuiKey_GamepadDpadRight, (b & XINPUT_GAMEPAD_DPAD_RIGHT) != 0);
            io.AddKeyEvent(ImGuiKey_GamepadFaceDown,  (b & XINPUT_GAMEPAD_A) != 0);
            io.AddKeyEvent(ImGuiKey_GamepadFaceRight, (b & XINPUT_GAMEPAD_B) != 0);
            io.AddKeyEvent(ImGuiKey_GamepadFaceLeft,  (b & XINPUT_GAMEPAD_X) != 0);
            io.AddKeyEvent(ImGuiKey_GamepadFaceUp,    (b & XINPUT_GAMEPAD_Y) != 0);
            io.AddKeyEvent(ImGuiKey_GamepadL1,        (b & XINPUT_GAMEPAD_LEFT_SHOULDER) != 0);
            io.AddKeyEvent(ImGuiKey_GamepadR1,        (b & XINPUT_GAMEPAD_RIGHT_SHOULDER) != 0);
            auto normStick = [](SHORT v) -> float {
                float f = static_cast<float>(v) / 32767.0f;
                return (std::fabs(f) < 0.24f) ? 0.0f : std::clamp((std::fabs(f) - 0.24f) / 0.76f, 0.0f, 1.0f);
            };
            io.AddKeyAnalogEvent(ImGuiKey_GamepadLStickLeft,  xs.Gamepad.sThumbLX < -7800, xs.Gamepad.sThumbLX < 0 ? normStick(xs.Gamepad.sThumbLX) : 0.0f);
            io.AddKeyAnalogEvent(ImGuiKey_GamepadLStickRight, xs.Gamepad.sThumbLX >  7800, xs.Gamepad.sThumbLX > 0 ? normStick(xs.Gamepad.sThumbLX) : 0.0f);
            io.AddKeyAnalogEvent(ImGuiKey_GamepadLStickUp,    xs.Gamepad.sThumbLY >  7800, xs.Gamepad.sThumbLY > 0 ? normStick(xs.Gamepad.sThumbLY) : 0.0f);
            io.AddKeyAnalogEvent(ImGuiKey_GamepadLStickDown,  xs.Gamepad.sThumbLY < -7800, xs.Gamepad.sThumbLY < 0 ? normStick(xs.Gamepad.sThumbLY) : 0.0f);
        }
    }
#endif

    ImGui::NewFrame();

    if (g_pinStatusBadge || (g_open && !TheaterYT_IsPromptOpen())) {
        DrawStatusBadge();
    }
    if (TheaterYT_IsPromptOpen()) {
        static char s_ytUrl[512] = "";
        static std::atomic<bool> s_probing{ false };
        static std::atomic<bool> s_probeReady{ false };
        static int s_probeDur = 180;
        static std::string s_probeUrl;
        static std::string s_probeTitle;
        if (s_probeReady.exchange(false)) {
            extern void CL_AddReliableCommand(int localClientNum, const char* cmd);
            char cmdBuf[1024];
            snprintf(cmdBuf, sizeof(cmdBuf), "bo1_yt_url %d \"%s\" \"%s\"", s_probeDur, s_probeTitle.c_str(), s_probeUrl.c_str());
            CL_AddReliableCommand(0, cmdBuf);
            s_probing = false;
            TheaterYT_SetPromptOpen(false);
            Lin_OverlaySetOpen(false);
        }
        ImGuiIO& yio = ImGui::GetIO();
        ImGui::SetNextWindowPos(ImVec2(yio.DisplaySize.x * 0.5f, yio.DisplaySize.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
        const float modalW = std::min(yio.DisplaySize.x * 0.88f, 680.0f);
        ImGui::SetNextWindowSize(ImVec2(modalW, 0.0f), ImGuiCond_Always);
        if (ImGui::Begin("Theater Screen - Play YouTube Video", nullptr, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::TextWrapped("You are temporarily safe from zombies while entering a YouTube link.");
            ImGui::Spacing();
            ImGui::SetNextItemWidth(-1.0f);
            const bool enterPressed = ImGui::InputText("##yt_url", s_ytUrl, sizeof(s_ytUrl), ImGuiInputTextFlags_EnterReturnsTrue);
            ImGui::Spacing();
            if (ImGui::Button("Paste")) {
                if (const char* clip = ImGui::GetClipboardText()) {
                    snprintf(s_ytUrl, sizeof(s_ytUrl), "%s", clip);
                }
            }
            ImGui::SameLine();
            if ((ImGui::Button("Play on Theater Screen") || enterPressed) && s_ytUrl[0] != '\0' && !s_probing.load()) {
                s_probing = true;
                s_probeUrl = s_ytUrl;
                std::string urlCopy = s_ytUrl;
                std::thread([urlCopy]() {
                    int dur = 180;
                    std::string title;
                    TheaterYT_ProbeInfo(urlCopy.c_str(), dur, title);
                    s_probeDur = dur;
                    s_probeTitle = title;
                    s_probeReady = true;
                }).detach();
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel (Refund 5000)") && !s_probing.load()) {
                extern void CL_AddReliableCommand(int localClientNum, const char* cmd);
                CL_AddReliableCommand(0, "bo1_yt_cancel");
                TheaterYT_SetPromptOpen(false);
                Lin_OverlaySetOpen(false);
            }
            if (s_probing.load()) {
                ImGui::Spacing();
                ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.28f, 1.0f), "Checking video length...");
            } else if (const char* st = TheaterYT_StatusText(); st && *st) {
                ImGui::Spacing();
                ImGui::TextWrapped("%s", st);
            }
        }
        ImGui::End();
    } else if (g_open) {
        DrawLobbyWindow();
    }
    if (!TheaterYT_IsPromptOpen() && ytTicker) {
        const float boxW = 340.0f;
        const float topY = 24.0f;
        ImGui::SetNextWindowPos(ImVec2(16.0f, topY), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(boxW, 0.0f), ImGuiCond_Always);
        ImGui::SetNextWindowBgAlpha(0.76f);
        if (ImGui::Begin("##yt_ticker", nullptr,
                         ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoNav |
                             ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoInputs)) {
            if (hasYtStatus) {
                ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.28f, 1.0f), "%s", ytStatus);
                const float frac = 0.5f + 0.5f * sinf(static_cast<float>(ImGui::GetTime()) * 3.0f);
                ImGui::ProgressBar(frac, ImVec2(boxW - 16.0f, 5.0f), "");
            } else if (TheaterYT_IsPlaying()) {
                const char* title = TheaterYT_Title();
                char line[600];
                snprintf(line, sizeof(line), "NOW PLAYING: %s", (title && *title) ? title : "YouTube Video");
                const float avail = ImGui::GetContentRegionAvail().x;
                const ImVec2 ts = ImGui::CalcTextSize(line);
                const ImVec2 cur = ImGui::GetCursorScreenPos();
                const float h = ImGui::GetTextLineHeight();
                ImDrawList* dl = ImGui::GetWindowDrawList();
                dl->PushClipRect(cur, ImVec2(cur.x + avail, cur.y + h + 2.0f), true);
                if (ts.x <= avail) {
                    dl->AddText(cur, IM_COL32(255, 217, 71, 255), line);
                } else {
                    const float gap = 50.0f;
                    const float period = ts.x + gap;
                    const float off = fmodf(static_cast<float>(ImGui::GetTime()) * 45.0f, period);
                    dl->AddText(ImVec2(cur.x - off, cur.y), IM_COL32(255, 217, 71, 255), line);
                    dl->AddText(ImVec2(cur.x - off + period, cur.y), IM_COL32(255, 217, 71, 255), line);
                }
                dl->PopClipRect();
                ImGui::Dummy(ImVec2(avail, h));
            }
            if (hasYtQueued) {
                ImGui::TextColored(ImVec4(0.55f, 0.95f, 0.55f, 1.0f), "QUEUED: %s", ytQueued);
            }
        }
        ImGui::End();

        if (!hasYtStatus && TheaterYT_IsPlaying()) {
            int el = 0, rem = 0;
            TheaterYT_GetTimes(el, rem);
            ImGui::SetNextWindowPos(ImVec2(16.0f + boxW + 8.0f, topY), ImGuiCond_Always);
            ImGui::SetNextWindowBgAlpha(0.76f);
            if (ImGui::Begin("##yt_time", nullptr,
                             ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoNav |
                                 ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoInputs)) {
                ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.28f, 1.0f), "%d:%02d  |  -%d:%02d", el / 60, el % 60, rem / 60, rem % 60);
            }
            ImGui::End();
        }
    }

    ImGui::Render();

    if (SUCCEEDED(device->BeginScene())) {
        ImGui_ImplDX9_RenderDrawData(ImGui::GetDrawData());
        device->EndScene();
    }
}