// POSIX (macOS / Linux) controller input: the Windows build's pad path, shared. win32/win_gamepad.cpp (GPad_*) reads
// pads through BO1_XInputGetState (win32/win_sdl_gamepad.cpp, SDL3), which also does rumble, gyro, the light bar,
// splitscreen pad assignment and the lobby joins. This file is the POSIX IN_GamepadsMove (win32/win_input.cpp).
#include <portable/local_clients.h>
#include <portable/bo1_padfx.h>
#include <win32/win_gamepad.h>
#include <client/cl_gamepad.h>
#include <universal/dvar.h>
#include <win32/win_shared.h>
#include <cstdlib>
#include <xinput.h>
#include <client/splitscreen.h>
#include <qcommon/common.h>

extern const dvar_t *gpad_present;

namespace
{
// controller button -> engine key number (as win_input.cpp's buttonList)
const struct
{
    GamePadButton button;
    int key;
} kButtons[] = {
    { GPAD_X, 3 },       { GPAD_A, 1 },       { GPAD_B, 2 },       { GPAD_Y, 4 },
    { GPAD_L_TRIG, 18 }, { GPAD_R_TRIG, 19 }, { GPAD_L_SHLDR, 5 }, { GPAD_R_SHLDR, 6 },
    { GPAD_START, 14 },  { GPAD_BACK, 15 },   { GPAD_L3, 16 },     { GPAD_R3, 17 },
    { GPAD_UP, 20 },     { GPAD_DOWN, 21 },   { GPAD_LEFT, 22 },   { GPAD_RIGHT, 23 },
};
bool s_inited;
} // namespace

void Lin_GamepadsFrame()
{
    if (!s_inited)
    {
        s_inited = true;
        GPad_InitAll();
    }
    bool present = false;
    GPad_UpdateAll();
    static const bool s_diag = getenv("BO1_PADDIAG") != nullptr;
    static unsigned s_lastDiag;
    static unsigned s_lastPortDiag;
    extern int BO1Pad_GetCount();
    if (s_diag && Sys_Milliseconds() - s_lastPortDiag > 2000)
    {
        s_lastPortDiag = Sys_Milliseconds();
        extern DWORD WINAPI BO1_XInputGetCapabilities(DWORD index, DWORD flags, XINPUT_CAPABILITIES *caps);
        XINPUT_CAPABILITIES caps;
        const bool before = GPad_IsActive(0);
        GPad_Check(0);
        Com_Printf(14, "[paddiag] port0 active before check %d after %d, gpad_debug %d\n", (int)before, (int)GPad_IsActive(0),
                   Dvar_FindVar("gpad_debug") ? Dvar_FindVar("gpad_debug")->current.integer : -999);
        Com_Printf(14, "[paddiag] pads open %d, port0 caps %d active %d, port1 caps %d active %d, local clients %d\n",
                   BO1Pad_GetCount(), (int)BO1_XInputGetCapabilities(0, 1, &caps), (int)GPad_IsActive(0),
                   (int)BO1_XInputGetCapabilities(1, 1, &caps), (int)GPad_IsActive(1), CL_LocalClient_GetActiveCount());
    }
    const unsigned int time = Sys_Milliseconds();
    for (int port = 0; port < MAX_LOCAL_CLIENTS; ++port)
    {
        if (!GPad_IsActive(port))
            continue;
        present = true;
        extern void CL_GamepadEnsureBindings();
        CL_GamepadEnsureBindings();
        const int lx = (int)(GPad_GetStick(port, GPAD_LX) * 65535.0);
        const int ly = (int)(GPad_GetStick(port, GPAD_LY) * 65535.0);
        const int rx = (int)(GPad_GetStick(port, GPAD_RX) * 65535.0);
        const int ry = (int)(GPad_GetStick(port, GPAD_RY) * 65535.0);
        const int lt = (int)(GPad_GetButton(port, GPAD_L_TRIG) * 65535.0);
        const int rt = (int)(GPad_GetButton(port, GPAD_R_TRIG) * 65535.0);
        CL_GamepadEvent(port, 0, rx);
        CL_GamepadEvent(port, 1u, ry);
        CL_GamepadEvent(port, 2u, lx);
        CL_GamepadEvent(port, 3u, ly);
        CL_GamepadEvent(port, 5u, lt);
        CL_GamepadEvent(port, 4u, rt);
        const int big = 65535 / 2;
        if (abs(lx) > big || abs(ly) > big || abs(rx) > big || abs(ry) > big || lt > big || rt > big)
            BO1Pad_NoteInput(true);
        if (s_diag && Sys_Milliseconds() - s_lastDiag > 1000)
        {
            s_lastDiag = Sys_Milliseconds();
            Com_Printf(14, "[paddiag] port %d active, lx %d ly %d rt %d A %.0f\n", port, lx, ly, rt, GPad_GetButton(port, GPAD_A));
        }
        for (const auto &b : kButtons)
        {
            if (GPad_IsButtonPressed(port, b.button))
            {
                if (s_diag)
                    Com_Printf(14, "[paddiag] port %d button %d -> key %d\n", port, (int)b.button, b.key);
                BO1Pad_NoteInput(true);
                CL_GamepadButtonEventForPort(port, b.key, 1, time, b.button);
            }
            else if (GPad_ButtonRequiresUpdates(port, b.button))
                CL_GamepadButtonEventForPort(port, b.key, 2, time, b.button);
            else if (GPad_IsButtonReleased(port, b.button))
                CL_GamepadButtonEventForPort(port, b.key, 0, time, b.button);
        }
    }
    if (gpad_present && (bool)gpad_present->current.enabled != present)
        Dvar_SetBool((dvar_s *)gpad_present, present);
}
