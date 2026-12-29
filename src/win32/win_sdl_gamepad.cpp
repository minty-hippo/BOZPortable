// SDL3-backed replacement for the three XInput calls the engine makes (win_gamepad.cpp).
//
// Retail BO1 only speaks XInput, which sees Xbox-style pads. Routing the calls through SDL3's gamepad layer adds
// DualSense / DualShock 4 (USB and Bluetooth, via HIDAPI), Switch Pro, 8BitDo and every other pad in SDL's mapping
// database, while Xbox pads keep working. The game window is Win32, not SDL, so we poll: SDL_UpdateGamepads() once
// per GPad_UpdateAll, and a hotplug rescan at most twice a second.
#include <Windows.h>
#include <xinput.h>
#include <SDL3/SDL.h>
#ifndef ERROR_SUCCESS // POSIX: another xinput.h may come first on the include path
#define ERROR_SUCCESS 0L
#endif
#ifndef ERROR_DEVICE_NOT_CONNECTED
#define ERROR_DEVICE_NOT_CONNECTED 1167L
#endif
#ifndef XINPUT_DEVTYPE_GAMEPAD
#define XINPUT_DEVTYPE_GAMEPAD 0x01
#endif
#ifndef XINPUT_DEVSUBTYPE_GAMEPAD
#define XINPUT_DEVSUBTYPE_GAMEPAD 0x01
#endif
#include <algorithm>
#include <cctype>
#include <cstring>

#include <universal/dvar.h>
#include <qcommon/cmd.h>
#include <portable/bo1_padfx.h>
#include <portable/local_clients.h>
#include <client/splitscreen.h>
#include <string>
#include <vector>

// online splitscreen (cl_main_pc_mp.cpp): a launcher lobby guest's tunnel ports, and whether player 1 is in the match
int CL_SplitscreenTunnelPort(int localClientNum);
bool CL_SplitscreenPlayerOneInMatch();
int __cdecl Com_LocalClient_GetControllerIndex(int localClientNum);
#include <cstdlib>
#include <cmath>

void Com_Printf(int channel, const char *fmt, ...);
void G_BO1_GotoMover_f(); // game_mp/g_misc_mp.cpp (test hook)

#ifdef __ANDROID__
void BO1And_Vibrate(int amplitude, int ms);
#endif
namespace
{
constexpr DWORD kNotConnected = ERROR_DEVICE_NOT_CONNECTED;
SDL_Gamepad *s_pad;         // port 0 (the engine has one local gamepad port)
bool s_sdlReady;
Uint64 s_lastScanMs;
Uint16 s_rumbleLow, s_rumbleHigh;    // what the engine's own XInputSetState asked for (only ever zero)

// ---- per-player feedback state (BOZportable splitscreen: one set per local player; s_cur picks the player the
// code below works on, so the single-player code reads the same) ----
struct Pulse { float low, high; Uint64 startMs, durMs; };
struct PadFx
{
    // rumble mixer
    Pulse pulses[16];
    float shake;                       // continuous, refreshed every cgame frame
    Uint64 shakeMs;
    Uint16 sentLow = 0xFFFF, sentHigh = 0xFFFF;
    Uint64 sentMs;
    // light bar
    float healthFrac = 1.0f;
    bool downed, inGame;
    Uint64 healthMs;
    Uint8 ledR = 1, ledG = 1, ledB = 1; // last colour sent (start invalid)
    // gyro
    bool hasGyro;
    Uint64 gyroLastNs;
    float gyroYaw, gyroPitch;          // accumulated degrees, consumed by BO1Pad_TakeGyro
    Uint64 gyroTakeMs;                 // last consume; nobody reading (menus, cutscenes) = drop the motion
    SDL_Gamepad *pad;                  // the pad this state was set up for
};
PadFx s_fx[MAX_LOCAL_CLIENTS];
int s_cur;
#define s_pulses (s_fx[s_cur].pulses)
#define s_shake (s_fx[s_cur].shake)
#define s_shakeMs (s_fx[s_cur].shakeMs)
#define s_sentLow (s_fx[s_cur].sentLow)
#define s_sentHigh (s_fx[s_cur].sentHigh)
#define s_sentMs (s_fx[s_cur].sentMs)
#define s_healthFrac (s_fx[s_cur].healthFrac)
#define s_downed (s_fx[s_cur].downed)
#define s_inGame (s_fx[s_cur].inGame)
#define s_healthMs (s_fx[s_cur].healthMs)
#define s_ledR (s_fx[s_cur].ledR)
#define s_ledG (s_fx[s_cur].ledG)
#define s_ledB (s_fx[s_cur].ledB)
#define s_hasGyro (s_fx[s_cur].hasGyro)
#define s_gyroLastNs (s_fx[s_cur].gyroLastNs)
#define s_gyroYaw (s_fx[s_cur].gyroYaw)
#define s_gyroPitch (s_fx[s_cur].gyroPitch)
#define s_gyroTakeMs (s_fx[s_cur].gyroTakeMs)

int CurPlayer(int localClientNum)
{
    return (unsigned)localClientNum < MAX_LOCAL_CLIENTS ? localClientNum : 0;
}

// ---- prompts ----
bool s_lastInputPad;

// ---- test hooks: bo1_padsim + bo1_padscript (drive the pad path without hands on a controller) ----
WORD s_simButtons;
Uint64 s_simUntil;
DWORD s_simPort;                       // which port the simulated input feeds (bo1_padsim port <n>)
SHORT s_simLY;                         // simulated left-stick Y while s_simUntil
SHORT s_simRX;                         // simulated right-stick X while s_simUntil
bool s_simRT, s_simLT;                 // simulated triggers while s_simUntil
struct ScriptStep { Uint64 atMs; std::string cmd; };
std::vector<ScriptStep> s_script;
bool s_scriptParsed;
Uint64 s_scriptStart;
cmd_function_s s_padsimVar;
cmd_function_s s_gotoMoverVar;

WORD SimButtonNamed(const char *n)
{
    struct { const char *name; WORD bit; } k[] = {
        { "a", XINPUT_GAMEPAD_A }, { "b", XINPUT_GAMEPAD_B }, { "x", XINPUT_GAMEPAD_X }, { "y", XINPUT_GAMEPAD_Y },
        { "up", XINPUT_GAMEPAD_DPAD_UP }, { "down", XINPUT_GAMEPAD_DPAD_DOWN }, { "left", XINPUT_GAMEPAD_DPAD_LEFT },
        { "right", XINPUT_GAMEPAD_DPAD_RIGHT }, { "start", XINPUT_GAMEPAD_START }, { "back", XINPUT_GAMEPAD_BACK },
        { "lb", XINPUT_GAMEPAD_LEFT_SHOULDER }, { "rb", XINPUT_GAMEPAD_RIGHT_SHOULDER },
    };
    for (auto &e : k)
        if (!_stricmp(n, e.name))
            return e.bit;
    return 0;
}

// bo1_padsim <a|b|x|y|up|down|left|right|start|back|lb|rb> [ms]  - hold a button
// bo1_padsim stick <ly -1..1> [ms]                              - hold the left stick
// bo1_padsim rumble                                             - a test pulse on both motors
void PadSim_f()
{
    if (Cmd_Argc() < 2)
        return;
    const char *what = Cmd_Argv(1);
    const Uint64 now = SDL_GetTicks();
    if (!_stricmp(what, "port") && Cmd_Argc() >= 3)
    {
        // splitscreen tests: simulated input goes to this port (0 = player 1) while that port has no real pad
        s_simPort = (DWORD)atoi(Cmd_Argv(2));
        Com_Printf(14, "[padsim] port %u\n", (unsigned)s_simPort);
        return;
    }
    if (!_stricmp(what, "rumble"))
    {
        BO1Pad_Pulse(1.0f, 1.0f, 600);
        Com_Printf(14, "[padsim] rumble pulse\n");
        return;
    }
    if (!_stricmp(what, "look") && Cmd_Argc() >= 3)
    {
        s_simRT = s_simLT = false;
        s_simButtons = 0;
        s_simLY = 0;
        s_simRX = static_cast<SHORT>(std::clamp(atof(Cmd_Argv(2)), -1.0, 1.0) * 32767.0);
        s_simUntil = now + (Cmd_Argc() >= 4 ? atoi(Cmd_Argv(3)) : 150);
        return;
    }
    if (!_stricmp(what, "stick") && Cmd_Argc() >= 3)
    {
        s_simRX = 0;
        s_simRT = s_simLT = false;
        s_simButtons = 0;
        s_simLY = static_cast<SHORT>(std::clamp(atof(Cmd_Argv(2)), -1.0, 1.0) * 32767.0);
        s_simUntil = now + (Cmd_Argc() >= 4 ? atoi(Cmd_Argv(3)) : 150);
        return;
    }
    s_simRX = 0;
    s_simRT = !_stricmp(what, "rt");
    s_simLT = !_stricmp(what, "lt");
    s_simLY = 0;
    s_simButtons = SimButtonNamed(what);
    s_simUntil = now + (Cmd_Argc() >= 3 ? atoi(Cmd_Argv(2)) : 120);
    Com_Printf(14, "[padsim] %s (0x%x)\n", what, s_simButtons);
}

// bo1_padscript "3000:bo1_padsim start;3500:bo1_padsim down" - commands at ms after the first pad poll
void RunPadScript()
{
    if (!s_scriptParsed)
    {
        // the command line's +set has to have run first (a pad poll at startup used to parse an empty script)
        {
            const dvar_s *pending = Dvar_FindVar("bo1_padscript");
            const bool empty = !pending || !pending->current.string || !*pending->current.string;
            if (empty && SDL_GetTicks() < 20000)
                return;
        }
        s_scriptParsed = true;
        static bool s_cmdAdded;
        if (!s_cmdAdded)
        {
            s_cmdAdded = true;
            Cmd_AddCommandInternal("bo1_padsim", PadSim_f, &s_padsimVar);
            Cmd_AddCommandInternal("bo1_gotomover", G_BO1_GotoMover_f, &s_gotoMoverVar);
        }
        const dvar_s *d = Dvar_FindVar("bo1_padscript");
        const char *text = d && d->current.string ? (const char *)d->current.string : "";
        std::string all(text);
        size_t pos = 0;
        while (pos < all.size())
        {
            size_t end = all.find(';', pos);
            if (end == std::string::npos)
                end = all.size();
            const std::string step = all.substr(pos, end - pos);
            const size_t colon = step.find(':');
            if (colon != std::string::npos)
                s_script.push_back({ static_cast<Uint64>(atoll(step.substr(0, colon).c_str())), step.substr(colon + 1) });
            pos = end + 1;
        }
        s_scriptStart = SDL_GetTicks();
    }
    const Uint64 t = SDL_GetTicks() - s_scriptStart;
    for (ScriptStep &st : s_script)
    {
        if (!st.cmd.empty() && t >= st.atMs)
        {
            Cbuf_AddText(0, (st.cmd + "\n").c_str());
            st.cmd.clear();
        }
    }
}

bool DvarOn(const char *name, bool fallback)
{
    const dvar_s *d = Dvar_FindVar(name);
    return d ? d->current.enabled : fallback;
}

float DvarFloat(const char *name, float fallback)
{
    const dvar_s *d = Dvar_FindVar(name);
    return d ? d->current.value : fallback;
}

int DvarInt(const char *name, int fallback)
{
    const dvar_s *d = Dvar_FindVar(name);
    return d ? d->current.integer : fallback;
}

void SetLed(SDL_Gamepad *pad, Uint8 r, Uint8 g, Uint8 b)
{
    if (r == s_ledR && g == s_ledG && b == s_ledB)
        return;
    s_ledR = r; s_ledG = g; s_ledB = b;
    SDL_SetGamepadLED(pad, r, g, b);
}

bool EnsureSdl()
{
    if (s_sdlReady)
        return true;
    // The window is not an SDL window: keep reading pads while it does not have SDL focus.
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_PS5, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_PS4, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_SWITCH, "1");
#if !defined(_WIN32) && !defined(__ANDROID__)
    // started from Steam (SteamOS's game mode, a Steam shortcut): Steam drives Valve's controllers and gives the game
    // its own virtual pad. SDL talking to them directly as well switched them back to their built-in mouse and
    // keyboard mode when it let go (on quitting), which stayed after the game: hands off them under Steam
    if (getenv("SteamGameId") || getenv("SteamAppId") || getenv("SteamClientLaunch"))
    {
        SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_STEAM, "0");
        SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_STEAMDECK, "0");
        SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_STEAM_HORI, "0");
    }
#endif
    s_sdlReady = SDL_InitSubSystem(SDL_INIT_GAMEPAD);
    return s_sdlReady;
}

#ifdef __ANDROID__
// Android handhelds: the built-in controls usually have neither motors nor a gyro of their own (the device has them):
// the device's vibrator (BozActivity.vibrate, src/android/and_sys.cpp) and its gyro sensor stand in
SDL_Sensor *s_devGyro;
bool s_devGyroTried;
SDL_Sensor *DeviceGyro()
{
    if (s_devGyroTried)
        return s_devGyro;
    s_devGyroTried = true;
    if (!SDL_InitSubSystem(SDL_INIT_SENSOR))
        return nullptr;
    int n = 0;
    SDL_SensorID *ids = SDL_GetSensors(&n);
    for (int i = 0; i < n && !s_devGyro; ++i)
        if (SDL_GetSensorTypeForID(ids[i]) == SDL_SENSOR_GYRO)
            s_devGyro = SDL_OpenSensor(ids[i]);
    SDL_free(ids);
    Com_Printf(14, "[pad] device gyro: %s\n", s_devGyro ? SDL_GetSensorName(s_devGyro) : "none");
    return s_devGyro;
}
bool PadHasRumble(SDL_Gamepad *pad)
{
    return SDL_GetBooleanProperty(SDL_GetGamepadProperties(pad), SDL_PROP_GAMEPAD_CAP_RUMBLE_BOOLEAN, false);
}
#endif

void ApplyPadLook(SDL_Gamepad *pad)
{
    s_ledR = s_ledG = s_ledB = 1; // force the next light bar update through
    s_sentLow = s_sentHigh = 0xFFFF;
    SDL_SetGamepadPlayerIndex(pad, s_cur);
    s_fx[s_cur].pad = pad;
    s_hasGyro = SDL_GamepadHasSensor(pad, SDL_SENSOR_GYRO) && SDL_SetGamepadSensorEnabled(pad, SDL_SENSOR_GYRO, true);
#ifdef __ANDROID__
    if (!s_hasGyro && DeviceGyro())
        s_hasGyro = true; // the device's own
    Com_Printf(14, "[pad] %s: rumble %s, gyro %s\n", SDL_GetGamepadName(pad), PadHasRumble(pad) ? "pad" : "device",
               SDL_GamepadHasSensor(pad, SDL_SENSOR_GYRO) ? "pad" : s_devGyro ? "device" : "none");
#endif
    s_gyroLastNs = 0;
    s_gyroYaw = s_gyroPitch = 0.0f;
}

// Called once per poll (GPad_UpdateAll, every client frame).
void UpdateFeedback(SDL_Gamepad *pad)
{
    const Uint64 now = SDL_GetTicks();

    // rumble: sum of live pulses plus the camera-shake level, sent when it changes (and re-armed periodically,
    // since SDL rumble always has a duration)
    float low = 0.0f, high = 0.0f;
    for (Pulse &p : s_pulses)
    {
        if (!p.durMs)
            continue;
        const Uint64 age = now - p.startMs;
        if (age >= p.durMs)
        {
            p.durMs = 0;
            continue;
        }
        const float k = 1.0f - static_cast<float>(age) / static_cast<float>(p.durMs);
        low += p.low * k;
        high += p.high * k;
    }
    if (s_shake > 0.0f && now - s_shakeMs < 250)
    {
        low += s_shake * 0.8f;
        high += s_shake * 0.35f;
    }
    const float strength = std::clamp(DvarFloat("gpad_rumble_strength", 1.0f), 0.0f, 2.0f);
    if (!DvarOn("gpad_rumble", true))
        low = high = 0.0f;
    const Uint16 outLow = static_cast<Uint16>(std::clamp(low * strength, 0.0f, 1.0f) * 65535.0f);
    const Uint16 outHigh = static_cast<Uint16>(std::clamp(high * strength, 0.0f, 1.0f) * 65535.0f);
    if (outLow != s_sentLow || outHigh != s_sentHigh || ((outLow || outHigh) && now - s_sentMs > 150))
    {
#ifdef __ANDROID__
        if (!PadHasRumble(pad))
        {
            // the device's vibrator: one motor, the stronger of the two; re-armed while it lasts
            BO1And_Vibrate(std::max(outLow, outHigh) / 257, (outLow || outHigh) ? 300 : 0);
        }
        const bool ok = PadHasRumble(pad) ? SDL_RumbleGamepad(pad, outLow, outHigh, (outLow || outHigh) ? 300 : 0) : true;
#else
        const bool ok = SDL_RumbleGamepad(pad, outLow, outHigh, (outLow || outHigh) ? 300 : 0);
#endif
        static Uint64 s_logMs;
        if (DvarOn("gpad_fxdebug", false) && (outLow || outHigh) && now - s_logMs > 1000)
        {
            s_logMs = now;
            Com_Printf(14, "[pad] rumble %u/%u %s, led %u,%u,%u, health %.2f%s, gyro %d\n", outLow, outHigh,
                       ok ? "ok" : SDL_GetError(), s_ledR, s_ledG, s_ledB, s_healthFrac, s_downed ? " downed" : "",
                       s_hasGyro ? 1 : 0);
        }
        s_sentLow = outLow;
        s_sentHigh = outHigh;
        s_sentMs = now;
    }

    // light bar: zombies orange; flashes red when hurt (faster the lower the health); slow red pulse when downed
    if (!DvarOn("gpad_lightbar", true))
        return;
    const bool fresh = s_inGame && now - s_healthMs < 1000;
    const float lowThreshold = 0.5f;
    if (fresh && s_downed)
    {
        const float w = 0.5f + 0.5f * std::sin(static_cast<float>(now) * 0.004f);
        SetLed(pad, static_cast<Uint8>(60 + 195 * w), 0, 0);
    }
    else if (fresh && s_healthFrac < lowThreshold)
    {
        const float danger = 1.0f - s_healthFrac / lowThreshold;        // 0 at threshold .. 1 near death
        const float hz = 1.5f + 4.5f * danger;
        const bool on = std::fmod(static_cast<float>(now) * 0.001f * hz, 1.0f) < 0.5f;
        SetLed(pad, on ? 255 : 40, 0, 0);
    }
    else
    {
        SetLed(pad, 255, 90, 0);
    }
}

void UpdateGyro(SDL_Gamepad *pad)
{
    if (!s_hasGyro)
        return;
    const Uint64 ns = SDL_GetTicksNS();
    if (!s_gyroLastNs)
    {
        s_gyroLastNs = ns;
        return;
    }
    float dt = static_cast<float>(ns - s_gyroLastNs) * 1e-9f;
    s_gyroLastNs = ns;
    if (dt > 0.1f)
        dt = 0.1f; // a hitch: don't turn a stale rate into a big snap
    float rate[3] = {};
#ifdef __ANDROID__
    if (!SDL_GamepadHasSensor(pad, SDL_SENSOR_GYRO) && s_devGyro)
    {
        // the device's gyro, in its natural orientation's frame (X right, Y up, Z out of the screen): turned into the
        // held screen's frame. A handheld held landscape whose screen is natively portrait (or the other way)
        // reads its axes swapped. gpad_gyro_axes: 0 by the screen's orientation, 1-4 a fixed quarter turn
        float d[3] = {};
        SDL_UpdateSensors();
        if (!SDL_GetSensorData(s_devGyro, d, 3))
            return;
        int quarter = DvarInt("gpad_gyro_axes", 0);
        if (quarter <= 0)
        {
            const SDL_DisplayOrientation natural = SDL_GetNaturalDisplayOrientation(SDL_GetPrimaryDisplay());
            const SDL_DisplayOrientation now = SDL_GetCurrentDisplayOrientation(SDL_GetPrimaryDisplay());
            const bool natPortrait = natural == SDL_ORIENTATION_PORTRAIT || natural == SDL_ORIENTATION_PORTRAIT_FLIPPED;
            const bool nowLandscape = now == SDL_ORIENTATION_LANDSCAPE || now == SDL_ORIENTATION_LANDSCAPE_FLIPPED;
            quarter = natPortrait && nowLandscape ? (now == SDL_ORIENTATION_LANDSCAPE ? 2 : 4) : 1;
        }
        switch (quarter)
        {
        case 2: rate[0] = -d[1]; rate[1] = d[0]; break;  // a quarter turn
        case 3: rate[0] = -d[0]; rate[1] = -d[1]; break; // upside down
        case 4: rate[0] = d[1]; rate[1] = -d[0]; break;  // the other quarter turn
        default: rate[0] = d[0]; rate[1] = d[1]; break;
        }
        rate[2] = d[2];
    }
    else
#endif
    if (!SDL_GetGamepadSensorData(pad, SDL_SENSOR_GYRO, rate, 3))
        return;
    constexpr float kRadToDeg = 57.29578f;
    // SDL gamepad sensor frame: X right, Y up, Z toward the player; rates are rad/s, counter-clockwise positive.
    // Turning the pad left (CCW seen from above) is +Y = view yaw left (+). Tilting the far edge up is +X = look up
    // (view pitch -).
    float yawRate = rate[1] * kRadToDeg;
    float pitchRate = -rate[0] * kRadToDeg;
    // small soft deadzone against sensor noise / residual drift (deg/s)
    const float dz = std::max(0.0f, DvarFloat("gpad_gyro_deadzone", 1.0f));
    auto soft = [dz](float v) {
        const float a = std::fabs(v);
        if (a >= 2.0f * dz)
            return v;
        if (dz <= 0.0f)
            return v;
        return v * (a / (2.0f * dz)); // ramps 0 -> full over [0, 2*dz]
    };
    if (SDL_GetTicks() - s_gyroTakeMs > 200)
        s_gyroYaw = s_gyroPitch = 0.0f;
    s_gyroYaw += soft(yawRate) * dt;
    static Uint64 s_gyroLogMs;
    if (DvarOn("gpad_fxdebug", false) && SDL_GetTicks() - s_gyroLogMs > 1000 && (std::fabs(yawRate) > 2.0f || std::fabs(pitchRate) > 2.0f))
    {
        s_gyroLogMs = SDL_GetTicks();
        Com_Printf(14, "[pad] gyro yaw %.1f pitch %.1f deg/s\n", yawRate, pitchRate);
    }
    s_gyroPitch += soft(pitchRate) * dt;
}

// Every connected pad stays open; the one used most recently drives port 0 (so picking up a different controller
// mid-game - or plugging one in after launch - just works, and prompts / rumble / light bar / gyro follow it).
SDL_Gamepad *s_open[8];
int s_openCount;

void MakeActive(SDL_Gamepad *pad, bool announce)
{
    if (pad == s_pad)
        return;
    if (s_pad)
        SDL_RumbleGamepad(s_pad, 0, 0, 0); // stop the old one's motors
    s_pad = pad;
    if (!pad)
        return;
    s_cur = 0;
    ApplyPadLook(pad);
    s_lastInputPad = true;
    // plug and play: turn on the engine's game pad input when one shows up (unless the player opted out)
    const dvar_s *autoEnable = Dvar_FindVar("gpad_autoenable");
    if (!autoEnable || autoEnable->current.enabled)
        Dvar_SetBoolByName("gpad_enabled", 1);
    if (announce)
    {
        const char *name = SDL_GetGamepadName(pad);
        Com_Printf(14, "Game pad connected: %s\n", name ? name : "unknown");
    }
}

bool PadActive(SDL_Gamepad *pad)
{
    for (int b = 0; b < SDL_GAMEPAD_BUTTON_COUNT; ++b)
        if (SDL_GetGamepadButton(pad, static_cast<SDL_GamepadButton>(b)))
            return true;
    for (int a = 0; a < SDL_GAMEPAD_AXIS_COUNT; ++a)
    {
        const int v = SDL_GetGamepadAxis(pad, static_cast<SDL_GamepadAxis>(a));
        if (v > 16000 || v < -16000)
            return true;
    }
    return false;
}

// BOZportable splitscreen: which physical pad (SDL joystick id) drives each local player once there is more than one.
SDL_JoystickID s_assigned[MAX_LOCAL_CLIENTS];
bool s_explicitAssign[MAX_LOCAL_CLIENTS];
bool s_startWasDown[8];
bool s_lobbyActive;                  // the native lobby is open: other pads join it instead of taking over
SDL_JoystickID s_lobbyPads[MAX_LOCAL_CLIENTS];
bool s_lobbyStartWas[8];
bool s_lobbyBWas[8];
Uint64 s_joinPendingUntil[MAX_LOCAL_CLIENTS]; // a pad stays assigned this long while its player joins
static SDL_JoystickID s_promptPadId = 0;
static Uint64 s_promptUntilMs = 0;

SDL_Gamepad *PadById(SDL_JoystickID id)
{
    if (!id)
        return nullptr;
    for (int i = 0; i < s_openCount; ++i)
        if (SDL_GetGamepadID(s_open[i]) == id)
            return s_open[i];
    return nullptr;
}

int PlayerForPad(SDL_JoystickID id)
{
    for (int lc = 0; lc < MAX_LOCAL_CLIENTS; ++lc)
        if (s_assigned[lc] == id && CL_LocalClient_IsActive(lc))
            return lc;
    return -1;
}

// BOZportable launcher: "bo1_padpaths p1|p2|p3|p4" names each local player's controller by its SDL device path
// (joystick ids differ between the launcher and the game process). Applied once the pads are open.
void ApplyLauncherPadPaths()
{
    static bool s_done;
    static Uint64 s_giveUpAt;
    if (s_done)
        return;
    const dvar_s *d = Dvar_FindVar("bo1_padpaths");
    if (!d || !d->current.string || !d->current.string[0])
    {
        s_done = true;
        return;
    }
    if (!s_giveUpAt)
        s_giveUpAt = SDL_GetTicks() + 10000;
    std::string list = (const char *)d->current.string;
    int matched = 0, wanted = 0;
    size_t start = 0;
    for (int lc = 0; lc < MAX_LOCAL_CLIENTS && start <= list.size(); ++lc)
    {
        const size_t bar = list.find('|', start);
        const std::string path = list.substr(start, bar == std::string::npos ? std::string::npos : bar - start);
        start = bar == std::string::npos ? list.size() + 1 : bar + 1;
        if (path.empty())
            continue;
        ++wanted;
        for (int i = 0; i < s_openCount; ++i)
        {
            const char *p = SDL_GetGamepadPath(s_open[i]);
            if (p && path == p)
            {
                const SDL_JoystickID id = SDL_GetGamepadID(s_open[i]);
                if (s_assigned[lc] != id)
                    Com_Printf(14, "input: launcher gave %s to player %d\n", SDL_GetGamepadName(s_open[i]), lc + 1);
                s_assigned[lc] = id;
                s_explicitAssign[lc] = true;
                if (lc == 0)
                    MakeActive(s_open[i], false);
                ++matched;
            }
        }
    }
    if (matched >= wanted || SDL_GetTicks() > s_giveUpAt)
        s_done = true;
}

void SplitscreenJoinCheck()
{
    ApplyLauncherPadPaths();
    // player 1 keeps the pad it was using when the screen first split
    // A player's pad is kept while its join is in flight (the join command runs a frame or more later; clearing
    // here then left players 2-3 without a pad - only player 1's controller worked) and dropped once that player
    // has left or the join never happened.
    const Uint64 nowMs = SDL_GetTicks();
    for (int lc = 1; lc < MAX_LOCAL_CLIENTS; ++lc)
    {
        if (CL_LocalClient_IsActive(lc))
            s_joinPendingUntil[lc] = 0;
        else if (s_assigned[lc] && !s_explicitAssign[lc] && nowMs > s_joinPendingUntil[lc])
            s_assigned[lc] = 0;
    }
    if (CL_LocalClient_GetActiveCount() <= 1 && !s_explicitAssign[0])
        s_assigned[0] = s_pad ? SDL_GetGamepadID(s_pad) : 0;
    const dvar_s *allow = Dvar_FindVar("bo1_splitscreen");
    if (allow && !allow->current.enabled)
        return;
    // launcher "local players": bring players 2..N in as soon as the local server is up; each takes the next pad
    // nobody holds yet (in connection order), or none if there are fewer pads (Start on a new pad then claims it)
    static bool s_autoJoined[MAX_LOCAL_CLIENTS];
    const dvar_s *want = Dvar_FindVar("bo1_splitplayers");
    const dvar_s *svRunning = Dvar_FindVar("sv_running");
    const int wanted = want && want->current.string ? std::atoi(want->current.string) : 0;
    // a launcher lobby guest or LAN/direct-IP client: player 1 is in the host's match
    const bool remoteReady = !(svRunning && svRunning->current.enabled) && CL_SplitscreenPlayerOneInMatch();
    if (wanted > 1 && ((svRunning && svRunning->current.enabled) || remoteReady))
    {
        for (int lc = 1; lc < wanted && lc < MAX_LOCAL_CLIENTS; ++lc)
        {
            if (s_autoJoined[lc] || CL_LocalClient_IsActive(lc))
                continue;
            s_autoJoined[lc] = true;
            // a pad picked in the lobby (BO1Pad_LobbyCommit) stays with its player
            if (!(s_explicitAssign[lc] && PadById(s_assigned[lc])))
                s_assigned[lc] = 0;
            for (int i = 0; i < s_openCount && !s_assigned[lc]; ++i)
            {
                const SDL_JoystickID id = SDL_GetGamepadID(s_open[i]);
                bool taken = id == s_assigned[0] || (!s_assigned[0] && s_pad && id == SDL_GetGamepadID(s_pad));
                for (int o = 1; o < MAX_LOCAL_CLIENTS; ++o)
                    taken |= o != lc && s_assigned[o] == id;
                if (!taken)
                    s_assigned[lc] = id;
            }
            Com_Printf(14, "splitscreen: player %d joins from the launcher (%s)\n", lc + 1,
                       s_assigned[lc] ? SDL_GetGamepadName(PadById(s_assigned[lc])) : "no pad yet - press Start on one");
            s_joinPendingUntil[lc] = SDL_GetTicks() + 60000; // map loading can take a while
            Cbuf_AddText(0, ("splitscreen_join " + std::to_string(lc + 1) + "\n").c_str());
        }
    }
    else if ((!svRunning || !svRunning->current.enabled) && !CL_SplitscreenPlayerOneInMatch())
    {
        for (int lc = 0; lc < MAX_LOCAL_CLIENTS; ++lc)
            s_autoJoined[lc] = false;
    }
    const bool matchRunning = (svRunning && svRunning->current.enabled) || CL_SplitscreenPlayerOneInMatch();
    for (int i = 0; i < s_openCount && i < 8 && !s_lobbyActive && matchRunning; ++i)
    {
        const bool down = SDL_GetGamepadButton(s_open[i], SDL_GAMEPAD_BUTTON_START);
        const bool pressed = down && !s_startWasDown[i];
        s_startWasDown[i] = down;
        if (!pressed)
            continue;
        const SDL_JoystickID id = SDL_GetGamepadID(s_open[i]);
        if (id == s_assigned[0] || PlayerForPad(id) >= 0)
            continue; // already playing: Start is that player's pause
        // an already-joined player without a pad (launcher player count above the pads present) gets it first
        for (int lc = 1; lc < MAX_LOCAL_CLIENTS; ++lc)
            if (CL_LocalClient_IsActive(lc) && !PadById(s_assigned[lc]))
            {
                s_assigned[lc] = id;
                Com_Printf(14, "splitscreen: player %d now uses %s\n", lc + 1, SDL_GetGamepadName(s_open[i]));
                goto nextPad;
            }
        {
        int slot = -1;
        for (int lc = 1; lc < MAX_LOCAL_CLIENTS && slot < 0; ++lc)
            if (!CL_LocalClient_IsActive(lc))
                slot = lc;
        if (slot < 0)
            continue; // four players already
        const Uint64 now = SDL_GetTicks();
        if (id != s_promptPadId || now > s_promptUntilMs)
        {
            s_promptPadId = id;
            s_promptUntilMs = now + 5000;
            Com_Printf(14, "splitscreen: unassigned pad pressed Start — prompting to press Start again to join\n");
            continue;
        }
        s_promptPadId = 0;
        s_assigned[slot] = id;
        s_joinPendingUntil[slot] = now + 60000;
        const char *name = SDL_GetGamepadName(s_open[i]);
        Com_Printf(14, "splitscreen: %s joins as player %d on next round\n", name ? name : "game pad", slot + 1);
        Cbuf_AddText(0, ("splitscreen_join " + std::to_string(slot + 1) + "\n").c_str());
        }
    nextPad:;
    }
}

void Rescan()
{
    const Uint64 now = SDL_GetTicks();
    if (now - s_lastScanMs >= 3000 || !s_lastScanMs)
    {
        s_lastScanMs = now;
        SDL_UpdateGamepads(); // pumps hotplug: without it a pad plugged in after launch was never seen
        // drop disconnected pads
        for (int i = 0; i < s_openCount;)
        {
            if (!SDL_GamepadConnected(s_open[i]))
            {
                if (s_open[i] == s_pad)
                    s_pad = nullptr;
                SDL_CloseGamepad(s_open[i]);
                s_open[i] = s_open[--s_openCount];
                continue;
            }
            ++i;
        }
        // open new ones
        int count = 0;
        SDL_JoystickID *ids = SDL_GetGamepads(&count);
        bool added = false;
        for (int i = 0; ids && i < count && s_openCount < 8; ++i)
        {
            bool known = false;
            for (int j = 0; j < s_openCount; ++j)
                known |= SDL_GetGamepadID(s_open[j]) == ids[i];
            if (known)
                continue;
            if (SDL_Gamepad *pad = SDL_OpenGamepad(ids[i]))
            {
                s_open[s_openCount++] = pad;
                const char *name = SDL_GetGamepadName(pad);
                const char *path = SDL_GetGamepadPath(pad);
                Com_Printf(14, "Game pad connected: %s (path %s)\n", name ? name : "unknown", path ? path : "-");
                if (!s_lobbyActive)
                    MakeActive(pad, false); // a newly connected pad takes over
                added = true;
            }
        }
        if (ids)
            SDL_free(ids);
        if (!s_pad && s_openCount)
            MakeActive(s_open[0], !added);
    }
    // splitscreen: a pad that belongs to no player joins the game with Start
    SplitscreenJoinCheck();
    // switch to whichever other pad is being used (single player only: in splitscreen every pad is someone's; in the
    // lobby the other pads are joining players, not player 1)
    if (s_openCount > 1 && CL_LocalClient_GetActiveCount() <= 1 && !s_lobbyActive)
    {
        SDL_UpdateGamepads();
        for (int i = 0; i < s_openCount; ++i)
            if (s_open[i] != s_pad && PadActive(s_open[i]))
            {
                MakeActive(s_open[i], false);
                const char *name = SDL_GetGamepadName(s_open[i]);
                Com_Printf(14, "Game pad active: %s\n", name ? name : "unknown");
                break;
            }
    }
}

SDL_Gamepad *Pad(DWORD index)
{
    if (index >= MAX_LOCAL_CLIENTS || !EnsureSdl())
        return nullptr;
    if (index == 0)
        Rescan();
    if (s_explicitAssign[index])
        return PadById(s_assigned[index]);
    if (CL_LocalClient_GetActiveCount() <= 1)
        return index == 0 ? s_pad : nullptr; // one player: whichever pad was used last drives it
    // splitscreen: each local player reads the pad assigned to it
    {
        static SDL_JoystickID s_loggedId[MAX_LOCAL_CLIENTS] = {};
        if (s_loggedId[index] != s_assigned[index] + 1)
        {
            s_loggedId[index] = s_assigned[index] + 1;
            Com_Printf(14, "splitscreen: port %u reads pad id %u (%d pads open)\n", (unsigned)index,
                       (unsigned)s_assigned[index], s_openCount);
        }
    }
    if (SDL_Gamepad *pad = PadById(s_assigned[index]))
        return pad;
    // Auto-pick an unassigned open pad for this player (never steal a pad already held by another player).
    auto heldByOther = [index](SDL_Gamepad *p) {
        const SDL_JoystickID id = SDL_GetGamepadID(p);
        for (int o = 0; o < MAX_LOCAL_CLIENTS; ++o)
            if (o != (int)index && s_assigned[o] == id)
                return true;
        return false;
    };
    SDL_Gamepad *pick = (index == 0 && s_pad && !heldByOther(s_pad)) ? s_pad : nullptr;
    for (int i = 0; !pick && i < s_openCount; ++i)
        if (!heldByOther(s_open[i]))
            pick = s_open[i];
    if (pick)
        s_assigned[index] = SDL_GetGamepadID(pick);
    return pick;
}

SHORT Axis(SDL_Gamepad *pad, SDL_GamepadAxis axis, bool invert)
{
    const int v = SDL_GetGamepadAxis(pad, axis);
    if (!invert)
        return static_cast<SHORT>(v);
    return static_cast<SHORT>(v == -32768 ? 32767 : -v); // XInput Y is up-positive, SDL Y is down-positive
}
} // namespace

// Also ticked from Com_Frame so test scripts keep running when the window is not focused.
void BO1Pad_RunScript()
{
    RunPadScript();
    // splitscreen joins (launcher player count, Start on a spare pad) must not depend on the window having focus,
    // which gates the engine's own pad polling
    if (EnsureSdl())
        Rescan();
}
bool BO1Pad_Simulating() { return SDL_WasInit(SDL_INIT_GAMEPAD) && SDL_GetTicks() < s_simUntil + 3000; }

DWORD WINAPI BO1_XInputGetState(DWORD index, XINPUT_STATE *state)
{
    RunPadScript(); // test script runs whether or not a pad is connected
    SDL_Gamepad *pad = Pad(index);
    // the simulated pad stays connected (all released) for 3 s after its input, so the release is seen too
    if (state && index == s_simPort && s_simUntil && SDL_GetTicks() < s_simUntil + 3000) // overrides a real pad too
    {
        // test hooks with no controller attached: a pad made only of the simulated input
        static DWORD s_simPacket;
        static DWORD s_loggedPort = ~0u;
        if (s_loggedPort != index)
        {
            s_loggedPort = index;
            Com_Printf(14, "[padsim] serving simulated input on port %u\n", (unsigned)index);
        }
        std::memset(state, 0, sizeof(*state));
        state->dwPacketNumber = ++s_simPacket;
        if (SDL_GetTicks() < s_simUntil)
        {
            state->Gamepad.wButtons = s_simButtons;
            state->Gamepad.bRightTrigger = s_simRT ? 255 : 0;
            state->Gamepad.bLeftTrigger = s_simLT ? 255 : 0;
            state->Gamepad.sThumbLY = s_simLY;
            state->Gamepad.sThumbRX = s_simRX;
        }
        return ERROR_SUCCESS;
    }
    if (!pad || !state)
        return kNotConnected;
    SDL_UpdateGamepads();
    // gyro, rumble and light bar for the player on this port (player 1 in single player, whatever pad it uses)
    s_cur = CL_LocalClient_GetActiveCount() <= 1 ? 0 : CurPlayer((int)index);
    if (s_fx[s_cur].pad != pad)
        ApplyPadLook(pad); // first time this pad drives this player: gyro sensor, player number, fresh state
    UpdateGyro(pad);
    UpdateFeedback(pad);
    static DWORD s_packet;
    std::memset(state, 0, sizeof(*state));
    state->dwPacketNumber = ++s_packet;

    struct Map { SDL_GamepadButton sdl; WORD xi; };
    static const Map kButtons[] = {
        { SDL_GAMEPAD_BUTTON_DPAD_UP, XINPUT_GAMEPAD_DPAD_UP },
        { SDL_GAMEPAD_BUTTON_DPAD_DOWN, XINPUT_GAMEPAD_DPAD_DOWN },
        { SDL_GAMEPAD_BUTTON_DPAD_LEFT, XINPUT_GAMEPAD_DPAD_LEFT },
        { SDL_GAMEPAD_BUTTON_DPAD_RIGHT, XINPUT_GAMEPAD_DPAD_RIGHT },
        { SDL_GAMEPAD_BUTTON_START, XINPUT_GAMEPAD_START },
        { SDL_GAMEPAD_BUTTON_BACK, XINPUT_GAMEPAD_BACK },
        { SDL_GAMEPAD_BUTTON_TOUCHPAD, XINPUT_GAMEPAD_BACK }, // DualSense: touchpad click also opens the scoreboard
        { SDL_GAMEPAD_BUTTON_LEFT_STICK, XINPUT_GAMEPAD_LEFT_THUMB },
        { SDL_GAMEPAD_BUTTON_RIGHT_STICK, XINPUT_GAMEPAD_RIGHT_THUMB },
        { SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, XINPUT_GAMEPAD_LEFT_SHOULDER },
        { SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, XINPUT_GAMEPAD_RIGHT_SHOULDER },
        // positional face buttons (SDL "south" is Cross / A / Nintendo B), so the layout matches by position
        { SDL_GAMEPAD_BUTTON_SOUTH, XINPUT_GAMEPAD_A },
        { SDL_GAMEPAD_BUTTON_EAST, XINPUT_GAMEPAD_B },
        { SDL_GAMEPAD_BUTTON_WEST, XINPUT_GAMEPAD_X },
        { SDL_GAMEPAD_BUTTON_NORTH, XINPUT_GAMEPAD_Y },
    };
    WORD buttons = 0;
    for (const Map &m : kButtons)
        if (SDL_GetGamepadButton(pad, m.sdl))
            buttons |= m.xi;
    const bool simming = SDL_GetTicks() < s_simUntil && index == s_simPort; // test input drives one port only
    if (simming)
        buttons |= s_simButtons;
    state->Gamepad.wButtons = buttons;
    // SDL triggers are 0..32767
    state->Gamepad.bLeftTrigger = static_cast<BYTE>(std::clamp(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) >> 7, 0, 255));
    state->Gamepad.bRightTrigger = static_cast<BYTE>(std::clamp(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) >> 7, 0, 255));
    if (simming && s_simRT)
        state->Gamepad.bRightTrigger = 255;
    if (simming && s_simLT)
        state->Gamepad.bLeftTrigger = 255;
    state->Gamepad.sThumbLX = Axis(pad, SDL_GAMEPAD_AXIS_LEFTX, false);
    state->Gamepad.sThumbLY = simming && s_simLY ? s_simLY : Axis(pad, SDL_GAMEPAD_AXIS_LEFTY, true);
    state->Gamepad.sThumbRX = simming && s_simRX ? s_simRX : Axis(pad, SDL_GAMEPAD_AXIS_RIGHTX, false);
    state->Gamepad.sThumbRY = Axis(pad, SDL_GAMEPAD_AXIS_RIGHTY, true);
    return ERROR_SUCCESS;
}

DWORD WINAPI BO1_XInputGetCapabilities(DWORD index, DWORD flags, XINPUT_CAPABILITIES *caps)
{
    SDL_Gamepad *pad = Pad(index);
    if (!pad && !(index == s_simPort && SDL_GetTicks() < s_simUntil + 3000)) // a simulated pad counts as connected
        return kNotConnected;
    if (caps)
    {
        std::memset(caps, 0, sizeof(*caps));
        caps->Type = XINPUT_DEVTYPE_GAMEPAD;
        caps->SubType = XINPUT_DEVSUBTYPE_GAMEPAD;
        caps->Gamepad.wButtons = 0xF3FF;
        caps->Gamepad.bLeftTrigger = caps->Gamepad.bRightTrigger = 255;
        caps->Gamepad.sThumbLX = caps->Gamepad.sThumbLY = caps->Gamepad.sThumbRX = caps->Gamepad.sThumbRY = 32767;
        caps->Vibration.wLeftMotorSpeed = caps->Vibration.wRightMotorSpeed = 65535;
    }
    (void)flags;
    return ERROR_SUCCESS;
}

DWORD WINAPI BO1_XInputSetState(DWORD index, XINPUT_VIBRATION *vib)
{
    SDL_Gamepad *pad = Pad(index);
    if (!pad || !vib)
        return kNotConnected;
    s_cur = CL_LocalClient_GetActiveCount() <= 1 ? 0 : CurPlayer((int)index);
    // XInput vibration persists until changed; SDL rumble needs a duration, so re-arm a long one on every change.
    if (vib->wLeftMotorSpeed != s_rumbleLow || vib->wRightMotorSpeed != s_rumbleHigh)
    {
        s_rumbleLow = vib->wLeftMotorSpeed;
        s_rumbleHigh = vib->wRightMotorSpeed;
        SDL_RumbleGamepad(pad, s_rumbleLow, s_rumbleHigh, (s_rumbleLow || s_rumbleHigh) ? 5000 : 0);
    }
    return ERROR_SUCCESS;
}

// ---------------------------------------------------------------------------------------------------------------
// bo1_padfx.h
void BO1Pad_Pulse(float low, float high, int durationMs, int localClientNum)
{
    s_cur = CurPlayer(localClientNum);
    if (durationMs <= 0)
        return;
    const Uint64 now = SDL_GetTicks();
    Pulse *slot = &s_pulses[0];
    for (Pulse &p : s_pulses)
    {
        if (!p.durMs || now - p.startMs >= p.durMs)
        {
            slot = &p;
            break;
        }
        if (p.startMs < slot->startMs)
            slot = &p; // all busy: replace the oldest
    }
    slot->low = low;
    slot->high = high;
    slot->startMs = now;
    slot->durMs = static_cast<Uint64>(durationMs);
}

void BO1Pad_SetShake(float amount, int localClientNum)
{
    s_cur = CurPlayer(localClientNum);
    s_shake = std::clamp(amount, 0.0f, 1.0f);
    s_shakeMs = SDL_GetTicks();
}

void BO1Pad_SetHealth(float healthFrac, bool downed, bool inGame, int localClientNum)
{
    s_cur = CurPlayer(localClientNum);
    s_healthFrac = std::clamp(healthFrac, 0.0f, 1.0f);
    s_downed = downed;
    s_inGame = inGame;
    s_healthMs = SDL_GetTicks();
}

bool BO1Pad_TakeGyro(float *yawDeg, float *pitchDeg, int localClientNum)
{
    s_cur = CurPlayer(localClientNum);
    *yawDeg = s_gyroYaw;
    *pitchDeg = s_gyroPitch;
    s_gyroYaw = s_gyroPitch = 0.0f;
    s_gyroTakeMs = SDL_GetTicks();
    return s_fx[s_cur].pad && s_hasGyro;
}

void BO1Pad_NoteInput(bool gamepad)
{
    s_lastInputPad = gamepad;
}

bool BO1Pad_PromptsUseGamepad()
{
    const int mode = DvarInt("gpad_prompts", 0); // 0 auto (last device), 1 always pad, 2 never pad
    if (mode == 1)
        return true;
    if (mode == 2)
        return false;
    return s_pad && s_lastInputPad;
}

BO1PadStyle BO1Pad_StyleForClient(int localClientNum)
{
    const int forced = DvarInt("gpad_glyphs", 0); // 0 auto, 1 xbox, 2 playstation, 3 nintendo
    if (forced >= 1 && forced <= 3)
        return static_cast<BO1PadStyle>(forced - 1);
    const int lc = CurPlayer(localClientNum);
    SDL_Gamepad *pad = (CL_LocalClient_GetActiveCount() <= 1)
        ? s_fx[0].pad
        : Pad(Com_LocalClient_GetControllerIndex(lc));
    if (!pad)
        pad = s_fx[lc].pad;
    if (!pad)
        return BO1PAD_STYLE_XBOX;
    switch (SDL_GetGamepadType(pad))
    {
    case SDL_GAMEPAD_TYPE_PS3:
    case SDL_GAMEPAD_TYPE_PS4:
    case SDL_GAMEPAD_TYPE_PS5:
        return BO1PAD_STYLE_PLAYSTATION;
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR:
        return BO1PAD_STYLE_NINTENDO;
    default:
    {
        const Uint16 vendor = SDL_GetGamepadVendor(pad);
        if (vendor == 0x054C) // Sony
            return BO1PAD_STYLE_PLAYSTATION;
        if (vendor == 0x057E) // Nintendo
            return BO1PAD_STYLE_NINTENDO;
        if (const char *name = SDL_GetGamepadName(pad))
        {
            auto has = [name](const char *sub) {
                for (const char *p = name; *p; ++p)
                {
                    size_t k = 0;
                    while (sub[k] && p[k] && (std::tolower((unsigned char)p[k]) == std::tolower((unsigned char)sub[k])))
                        ++k;
                    if (!sub[k])
                        return true;
                }
                return false;
            };
            if (has("dualsense") || has("dualshock") || has("playstation") || has("ps5") || has("ps4") || has("ps3"))
                return BO1PAD_STYLE_PLAYSTATION;
            if (has("nintendo") || has("switch") || has("joy-con"))
                return BO1PAD_STYLE_NINTENDO;
        }
        return BO1PAD_STYLE_XBOX;
    }
    }
}

BO1PadStyle BO1Pad_Style()
{
    return BO1Pad_StyleForClient(0);
}

int BO1Pad_GetCount()
{
    if (!EnsureSdl())
        return 0;
    Rescan();
    return s_openCount;
}

const char *BO1Pad_GetName(int padIndex)
{
    if (padIndex < 0 || padIndex >= s_openCount || !s_open[padIndex])
        return nullptr;
    const char *name = SDL_GetGamepadName(s_open[padIndex]);
    return name ? name : "Gamepad";
}

int BO1Pad_GetAssignedPadIndex(int playerIndex)
{
    if (playerIndex < 0 || playerIndex >= MAX_LOCAL_CLIENTS)
        return -1;
    const SDL_JoystickID id = s_assigned[playerIndex];
    if (!id)
        return -1;
    for (int i = 0; i < s_openCount; ++i)
        if (s_open[i] && SDL_GetGamepadID(s_open[i]) == id)
            return i;
    return -1;
}

void BO1Pad_AssignPad(int playerIndex, int padIndex)
{
    if (playerIndex < 0 || playerIndex >= MAX_LOCAL_CLIENTS)
        return;
    if (padIndex < 0)
    {
        s_explicitAssign[playerIndex] = true;
        s_assigned[playerIndex] = 0;
        return;
    }
    if (!EnsureSdl())
        return;
    Rescan();
    if (padIndex >= s_openCount || !s_open[padIndex])
        return;
    const SDL_JoystickID id = SDL_GetGamepadID(s_open[padIndex]);
    for (int p = 0; p < MAX_LOCAL_CLIENTS; ++p)
    {
        if (p != playerIndex && s_assigned[p] == id)
        {
            s_assigned[p] = 0;
            s_explicitAssign[p] = true;
        }
    }
    s_explicitAssign[playerIndex] = true;
    s_assigned[playerIndex] = id;
    if (playerIndex == 0)
        MakeActive(s_open[padIndex], false);
    Com_Printf(14, "input: assigned pad %d (%s) to player %d\n", padIndex + 1,
        BO1Pad_GetName(padIndex), playerIndex + 1);
}

void BO1Pad_ResetDefaults()
{
    for (int p = 0; p < MAX_LOCAL_CLIENTS; ++p)
    {
        s_explicitAssign[p] = false;
        s_assigned[p] = 0;
    }
    if (EnsureSdl())
        Rescan();
}

bool BO1Pad_HasJoinPrompt()
{
    if (!s_promptPadId)
        return false;
    if (SDL_GetTicks() > s_promptUntilMs)
    {
        s_promptPadId = 0;
        return false;
    }
    return true;
}

void CL_Splitscreen_ReleaseGamepad(int localClientNum)
{
    if (localClientNum <= 0 || localClientNum >= MAX_LOCAL_CLIENTS)
        return;
    if (!s_explicitAssign[localClientNum])
        s_assigned[localClientNum] = 0;
    s_joinPendingUntil[localClientNum] = 0;
}


// ---------------------------------------------------------------------------------------------------------------
// BOZportable native lobby: other controllers join with Start (and leave with B) before the match starts. Player 1
// is the pad that opened the lobby. BO1Pad_LobbyCommit hands the joined pads to players 2..N for the auto-join.
void BO1Pad_LobbySetActive(bool active)
{
    if (active == s_lobbyActive)
        return;
    s_lobbyActive = active;
    if (!active || !EnsureSdl())
        return;
    Rescan();
    SDL_UpdateGamepads();
    for (int lc = 0; lc < MAX_LOCAL_CLIENTS; ++lc)
        s_lobbyPads[lc] = 0;
    s_lobbyPads[0] = s_pad ? SDL_GetGamepadID(s_pad) : 0;
    for (int i = 0; i < s_openCount && i < 8; ++i)
    {
        s_lobbyStartWas[i] = SDL_GetGamepadButton(s_open[i], SDL_GAMEPAD_BUTTON_START);
        s_lobbyBWas[i] = SDL_GetGamepadButton(s_open[i], SDL_GAMEPAD_BUTTON_EAST);
    }
}

int BO1Pad_LobbyUpdate()
{
    if (!s_lobbyActive || !EnsureSdl())
        return 1;
    Rescan();
    SDL_UpdateGamepads();
    if (!PadById(s_lobbyPads[0]))
        s_lobbyPads[0] = s_pad ? SDL_GetGamepadID(s_pad) : 0;
    for (int i = 0; i < s_openCount && i < 8; ++i)
    {
        const SDL_JoystickID id = SDL_GetGamepadID(s_open[i]);
        const bool start = SDL_GetGamepadButton(s_open[i], SDL_GAMEPAD_BUTTON_START);
        const bool b = SDL_GetGamepadButton(s_open[i], SDL_GAMEPAD_BUTTON_EAST);
        const bool startPressed = start && !s_lobbyStartWas[i];
        const bool bPressed = b && !s_lobbyBWas[i];
        s_lobbyStartWas[i] = start;
        s_lobbyBWas[i] = b;
        if (id == s_lobbyPads[0])
            continue;
        int slot = -1;
        for (int lc = 1; lc < MAX_LOCAL_CLIENTS; ++lc)
            if (s_lobbyPads[lc] == id)
                slot = lc;
        if (startPressed && slot < 0)
        {
            for (int lc = 1; lc < MAX_LOCAL_CLIENTS; ++lc)
                if (!s_lobbyPads[lc])
                {
                    s_lobbyPads[lc] = id;
                    Com_Printf(14, "lobby: %s joins as player %d\n", SDL_GetGamepadName(s_open[i]), lc + 1);
                    break;
                }
        }
        else if (bPressed && slot > 0)
        {
            for (int lc = slot; lc + 1 < MAX_LOCAL_CLIENTS; ++lc)
                s_lobbyPads[lc] = s_lobbyPads[lc + 1];
            s_lobbyPads[MAX_LOCAL_CLIENTS - 1] = 0;
            Com_Printf(14, "lobby: player %d left\n", slot + 1);
        }
    }
    // drop pads that were unplugged
    for (int lc = 1; lc < MAX_LOCAL_CLIENTS; ++lc)
        if (s_lobbyPads[lc] && !PadById(s_lobbyPads[lc]))
        {
            for (int k = lc; k + 1 < MAX_LOCAL_CLIENTS; ++k)
                s_lobbyPads[k] = s_lobbyPads[k + 1];
            s_lobbyPads[MAX_LOCAL_CLIENTS - 1] = 0;
            --lc;
        }
    int count = 1;
    while (count < MAX_LOCAL_CLIENTS && s_lobbyPads[count])
        ++count;
    return count;
}

const char *BO1Pad_LobbySlotName(int slot)
{
    if (slot < 0 || slot >= MAX_LOCAL_CLIENTS)
        return nullptr;
    SDL_Gamepad *pad = PadById(s_lobbyPads[slot]);
    if (!pad)
        return nullptr;
    const char *name = SDL_GetGamepadName(pad);
    return name ? name : "Controller";
}

void BO1Pad_LobbyCommit(int players)
{
    for (int lc = 0; lc < MAX_LOCAL_CLIENTS; ++lc)
    {
        if (lc < players && s_lobbyPads[lc])
        {
            s_assigned[lc] = s_lobbyPads[lc];
            s_explicitAssign[lc] = true;
        }
        else if (lc > 0)
        {
            s_assigned[lc] = 0;
            s_explicitAssign[lc] = false;
        }
    }
    s_lobbyActive = false;
}
