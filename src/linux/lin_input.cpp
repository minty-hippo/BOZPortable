#include <atomic>
#include <portable/bo1_padfx.h>
#include <universal/dvar.h>
#include "lin_local.h"
#include "lin_overlay.h"

#include <cmath>
#include <cstring>
#include <algorithm>

enum sysEventType_t {
    SE_NONE = 0,
    SE_KEY,
    SE_CHAR,
    SE_CONSOLE,
    SE_PACKET
};

extern void Sys_QueEvent(unsigned int time, sysEventType_t type, int value, int value2, int ptrLength, void* ptr);

enum BO1KeyNum {
    K_TAB = 9, K_ENTER = 13, K_ESCAPE = 27, K_SPACE = 32,
    K_BACKSPACE = 127,
    K_UPARROW = 154, K_DOWNARROW = 155, K_LEFTARROW = 156, K_RIGHTARROW = 157,
    K_ALT = 158, K_CTRL = 159, K_SHIFT = 160,
    K_CAPSLOCK = 151, K_INS = 161, K_DEL = 162, K_PGDN = 163, K_PGUP = 164,
    K_HOME = 165, K_END = 166,
    K_F1 = 167, K_F2, K_F3, K_F4, K_F5, K_F6, K_F7, K_F8, K_F9, K_F10, K_F11, K_F12,
    K_MOUSE1 = 200, K_MOUSE2 = 201, K_MOUSE3 = 202, K_MOUSE4 = 203, K_MOUSE5 = 204,
    K_MWHEELDOWN = 205, K_MWHEELUP = 206
};

static float        g_mouseAccumX  = 0.0f;
static float        g_mouseAccumY  = 0.0f;
static bool         g_mouseGrabbed = false;
static SDL_Gamepad* g_gamepads[4]  = { nullptr, nullptr, nullptr, nullptr };

static int TranslateScancode(SDL_Scancode sc) {
    if (sc >= SDL_SCANCODE_A && sc <= SDL_SCANCODE_Z) {
        return 'a' + (sc - SDL_SCANCODE_A);
    }
    if (sc >= SDL_SCANCODE_1 && sc <= SDL_SCANCODE_9) {
        return '1' + (sc - SDL_SCANCODE_1);
    }
    if (sc >= SDL_SCANCODE_F1 && sc <= SDL_SCANCODE_F12) {
        return K_F1 + (sc - SDL_SCANCODE_F1);
    }

    switch (sc) {
        case SDL_SCANCODE_0:            return '0';
        case SDL_SCANCODE_RETURN:       return K_ENTER;
        case SDL_SCANCODE_ESCAPE:       return K_ESCAPE;
        case SDL_SCANCODE_BACKSPACE:    return K_BACKSPACE;
        case SDL_SCANCODE_TAB:          return K_TAB;
        case SDL_SCANCODE_SPACE:        return K_SPACE;
        case SDL_SCANCODE_MINUS:        return '-';
        case SDL_SCANCODE_EQUALS:       return '=';
        case SDL_SCANCODE_LEFTBRACKET:  return '[';
        case SDL_SCANCODE_RIGHTBRACKET: return ']';
        case SDL_SCANCODE_BACKSLASH:    return '\\';
        case SDL_SCANCODE_SEMICOLON:    return ';';
        case SDL_SCANCODE_APOSTROPHE:   return '\'';
        case SDL_SCANCODE_GRAVE:        return '`';
        case SDL_SCANCODE_COMMA:        return ',';
        case SDL_SCANCODE_PERIOD:       return '.';
        case SDL_SCANCODE_SLASH:        return '/';
        case SDL_SCANCODE_CAPSLOCK:     return K_CAPSLOCK;
        case SDL_SCANCODE_INSERT:       return K_INS;
        case SDL_SCANCODE_HOME:         return K_HOME;
        case SDL_SCANCODE_PAGEUP:       return K_PGUP;
        case SDL_SCANCODE_DELETE:       return K_DEL;
        case SDL_SCANCODE_END:          return K_END;
        case SDL_SCANCODE_PAGEDOWN:     return K_PGDN;
        case SDL_SCANCODE_RIGHT:        return K_RIGHTARROW;
        case SDL_SCANCODE_LEFT:         return K_LEFTARROW;
        case SDL_SCANCODE_DOWN:         return K_DOWNARROW;
        case SDL_SCANCODE_UP:           return K_UPARROW;
        case SDL_SCANCODE_LCTRL:
        case SDL_SCANCODE_RCTRL:        return K_CTRL;
        case SDL_SCANCODE_LSHIFT:
        case SDL_SCANCODE_RSHIFT:       return K_SHIFT;
        case SDL_SCANCODE_LALT:
        case SDL_SCANCODE_RALT:         return K_ALT;
        default:                        return 0;
    }
}

static int TranslateMouseButton(uint8_t button) {
    switch (button) {
        case SDL_BUTTON_LEFT:   return K_MOUSE1;
        case SDL_BUTTON_RIGHT:  return K_MOUSE2;
        case SDL_BUTTON_MIDDLE: return K_MOUSE3;
        case SDL_BUTTON_X1:     return K_MOUSE4;
        case SDL_BUTTON_X2:     return K_MOUSE5;
        default:                return 0;
    }
}

static void AttachGamepad(SDL_JoystickID id) {
    for (int i = 0; i < 4; ++i) {
        if (g_gamepads[i] && SDL_GetGamepadID(g_gamepads[i]) == id) {
            return;
        }
    }
    for (int i = 0; i < 4; ++i) {
        if (!g_gamepads[i]) {
            g_gamepads[i] = SDL_OpenGamepad(id);
            break;
        }
    }
}

static void DetachGamepad(SDL_JoystickID id) {
    for (int i = 0; i < 4; ++i) {
        if (g_gamepads[i] && SDL_GetGamepadID(g_gamepads[i]) == id) {
            SDL_CloseGamepad(g_gamepads[i]);
            g_gamepads[i] = nullptr;
            break;
        }
    }
}

void Lin_InitInput() {
    int count = 0;
    SDL_JoystickID* pads = SDL_GetGamepads(&count);
    if (pads) {
        for (int i = 0; i < count && i < 4; ++i) {
            AttachGamepad(pads[i]);
        }
        SDL_free(pads);
    }
}

void Lin_ShutdownInput() {
    for (int i = 0; i < 4; ++i) {
        if (g_gamepads[i]) {
            SDL_CloseGamepad(g_gamepads[i]);
            g_gamepads[i] = nullptr;
        }
    }
}

void Lin_SetMouseGrab(bool grabbed) {
    if (!g_sdlWindow || g_mouseGrabbed == grabbed) return;
    g_mouseGrabbed = grabbed;
    SDL_SetWindowRelativeMouseMode(g_sdlWindow, grabbed);
}

void Lin_GetMouseDelta(int* outDx, int* outDy) {
    int dx = static_cast<int>(g_mouseAccumX);
    int dy = static_cast<int>(g_mouseAccumY);
    g_mouseAccumX -= static_cast<float>(dx);
    g_mouseAccumY -= static_cast<float>(dy);
    if (outDx) *outDx = dx;
    if (outDy) *outDy = dy;
}

#if defined(__ANDROID__)
// the device slept or another app opened: a match stops at the pause menu. Seen by an event watch (the event itself
// doesn't always reach this queue: another thread polls SDL events too) and handled here, on the game's thread
static std::atomic<bool> s_wentToBackground{ false };
static bool SDLCALL BackgroundWatch(void *, SDL_Event *e) {
    if (e->type == SDL_EVENT_WILL_ENTER_BACKGROUND || e->type == SDL_EVENT_DID_ENTER_BACKGROUND)
        s_wentToBackground = true;
    return true;
}
#endif

void Lin_PumpEvents() {
#if defined(__ANDROID__)
    static bool s_watching;
    if (!s_watching) {
        s_watching = true;
        SDL_AddEventWatch(BackgroundWatch, nullptr);
    }
    if (s_wentToBackground.exchange(false)) {
        extern void CL_PauseForBackground();
        CL_PauseForBackground();
    }
#endif
    Lin_OverlayFlushCommands(); // overlay/lobby commands queued from other threads
    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
        if (ev.type == SDL_EVENT_QUIT) {
            g_quitRequested = true;
            continue;
        }

        if (Lin_OverlayProcessEvent(&ev)) {
            continue;
        }

        const int now = Sys_Milliseconds();

        switch (ev.type) {
            case SDL_EVENT_WINDOW_FOCUS_GAINED:
                g_windowFocused = true;
                SDL_HideCursor(); // the game draws its own cursor in menus
                if (g_mouseGrabbed && !Lin_OverlayIsOpen()) {
                    SDL_SetWindowRelativeMouseMode(g_sdlWindow, true);
                }
                break;

            case SDL_EVENT_WINDOW_ENTER_FULLSCREEN:
            case SDL_EVENT_WINDOW_LEAVE_FULLSCREEN: {
                extern void Lin_FullscreenChangedByWindow(bool fullscreen);
                Lin_FullscreenChangedByWindow(ev.type == SDL_EVENT_WINDOW_ENTER_FULLSCREEN);
                break;
            }

            case SDL_EVENT_WINDOW_FOCUS_LOST:
                g_windowFocused = false;
                SDL_ShowCursor();
                if (g_mouseGrabbed) {
                    SDL_SetWindowRelativeMouseMode(g_sdlWindow, false);
                }
                break;

            case SDL_EVENT_KEY_DOWN:
            case SDL_EVENT_KEY_UP: {
                int key = TranslateScancode(ev.key.scancode);
                if (key != 0) {
                    const int isDown = (ev.type == SDL_EVENT_KEY_DOWN) ? 1 : 0;
                    Sys_QueEvent(now, SE_KEY, key, isDown, 0, nullptr);
                    if (isDown && key == 127) {
                        Sys_QueEvent(now, SE_CHAR, 8, 0, 0, nullptr);
                    }
                }
                break;
            }

            case SDL_EVENT_TEXT_INPUT: {
                const char* text = ev.text.text;
                for (size_t i = 0; text[i] != '\0'; ++i) {
                    unsigned char ch = static_cast<unsigned char>(text[i]);
                    if (ch >= 32 && ch < 127) {
                        Sys_QueEvent(now, SE_CHAR, ch, 0, 0, nullptr);
                    }
                }
                break;
            }

            case SDL_EVENT_MOUSE_MOTION:
                if (g_windowFocused) {
                    g_mouseAccumX += ev.motion.xrel;
                    g_mouseAccumY += ev.motion.yrel;
                }
                break;

            case SDL_EVENT_MOUSE_BUTTON_DOWN:
            case SDL_EVENT_MOUSE_BUTTON_UP: {
                int key = TranslateMouseButton(ev.button.button);
                if (key != 0) {
                    const int isDown = (ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN) ? 1 : 0;
                    Sys_QueEvent(now, SE_KEY, key, isDown, 0, nullptr);
                }
                break;
            }

            case SDL_EVENT_MOUSE_WHEEL: {
                if (ev.wheel.y > 0.0f) {
                    Sys_QueEvent(now, SE_KEY, K_MWHEELUP, 1, 0, nullptr);
                    Sys_QueEvent(now, SE_KEY, K_MWHEELUP, 0, 0, nullptr);
                } else if (ev.wheel.y < 0.0f) {
                    Sys_QueEvent(now, SE_KEY, K_MWHEELDOWN, 1, 0, nullptr);
                    Sys_QueEvent(now, SE_KEY, K_MWHEELDOWN, 0, 0, nullptr);
                }
                break;
            }

            case SDL_EVENT_GAMEPAD_ADDED:
                AttachGamepad(ev.gdevice.which);
                break;

            case SDL_EVENT_GAMEPAD_REMOVED:
                DetachGamepad(ev.gdevice.which);
                break;

            default:
                break;
        }
    }
}

// Drop-in XInputGetState Shim (backed by SDL3 SDL_Gamepad)
struct XINPUT_GAMEPAD_SHIM {
    uint16_t wButtons;
    uint8_t  bLeftTrigger;
    uint8_t  bRightTrigger;
    int16_t  sThumbLX;
    int16_t  sThumbLY;
    int16_t  sThumbRX;
    int16_t  sThumbRY;
};

struct XINPUT_STATE_SHIM {
    uint32_t            dwPacketNumber;
    XINPUT_GAMEPAD_SHIM Gamepad;
};

static uint32_t g_xinputPacket = 0;

extern "C" uint32_t Lin_XInputGetState(uint32_t dwUserIndex, XINPUT_STATE_SHIM* pState) {
    if (dwUserIndex >= 4 || !g_gamepads[dwUserIndex] || !pState) {
        return 1167; // ERROR_DEVICE_NOT_CONNECTED
    }

    SDL_Gamepad* pad = g_gamepads[dwUserIndex];
    memset(pState, 0, sizeof(*pState));
    pState->dwPacketNumber = ++g_xinputPacket;

    uint16_t buttons = 0;
    if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_UP))        buttons |= 0x0001;
    if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_DOWN))      buttons |= 0x0002;
    if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_LEFT))      buttons |= 0x0004;
    if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_RIGHT))     buttons |= 0x0008;
    if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_START))          buttons |= 0x0010;
    if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_BACK))           buttons |= 0x0020;
    if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_LEFT_STICK))     buttons |= 0x0040;
    if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_RIGHT_STICK))    buttons |= 0x0080;
    if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER))  buttons |= 0x0100;
    if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER)) buttons |= 0x0200;
    if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_SOUTH))          buttons |= 0x1000;
    if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_EAST))           buttons |= 0x2000;
    if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_WEST))           buttons |= 0x4000;
    if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_NORTH))          buttons |= 0x8000;

    pState->Gamepad.wButtons = buttons;

    int lt = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER);
    int rt = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER);
    pState->Gamepad.bLeftTrigger  = static_cast<uint8_t>(std::clamp(lt >> 7, 0, 255));
    pState->Gamepad.bRightTrigger = static_cast<uint8_t>(std::clamp(rt >> 7, 0, 255));

    auto invertAxis = [](int16_t v) -> int16_t {
        return (v == -32768) ? 32767 : static_cast<int16_t>(-v);
    };
    pState->Gamepad.sThumbLX = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTX);
    pState->Gamepad.sThumbLY = invertAxis(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTY));
    pState->Gamepad.sThumbRX = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTX);
    pState->Gamepad.sThumbRY = invertAxis(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTY));

    return 0;
}
// Per-frame mouse (POSIX IN_MouseMove): hand the motion to the game. CL_MouseEvent answers whether the game wants the
// cursor captured (in play) or free (menus, which use the absolute position).
int __cdecl CL_MouseEvent(int x, int y, int dx, int dy);
void Lin_MouseFrame() {
    if (!g_sdlWindow)
        return;
    if (!g_windowFocused || Lin_OverlayIsOpen()) {
        if (g_mouseGrabbed) {
            g_mouseGrabbed = false;
            SDL_SetWindowRelativeMouseMode(g_sdlWindow, false);
        }
        g_mouseAccumX = g_mouseAccumY = 0.0f;
        return;
    }
    int dx = 0, dy = 0;
    Lin_GetMouseDelta(&dx, &dy);
    float fx = 0.0f, fy = 0.0f;
    SDL_GetMouseState(&fx, &fy);
    const float density = SDL_GetWindowPixelDensity(g_sdlWindow); // the game renders in pixels, SDL reports points
    if (density > 0.0f) {
        fx *= density;
        fy *= density;
    }
    // A real mouse move makes the mouse the active device again (menu cursor, key prompts). The frames
    // around a grab change are skipped: SDL moves the cursor itself when relative mode toggles.
    static float s_lastFx = -1.0f, s_lastFy = -1.0f;
    static int s_grabSettle = 0;
    if (s_grabSettle > 0) {
        --s_grabSettle;
    } else {
        const float mx = s_lastFx < 0.0f ? 0.0f : fx - s_lastFx, my = s_lastFy < 0.0f ? 0.0f : fy - s_lastFy;
        if (dx * dx + dy * dy > 64 || mx * mx + my * my > 64.0f)
            BO1Pad_NoteInput(false);
    }
    s_lastFx = fx;
    s_lastFy = fy;
    const bool capture = CL_MouseEvent((int)fx, (int)fy, dx, dy) != 0;
    if (capture != g_mouseGrabbed) {
        s_grabSettle = 3;
        g_mouseGrabbed = capture;
        SDL_SetWindowRelativeMouseMode(g_sdlWindow, capture);
    }
}

// Full screen on macOS / Linux: applied to the window right away (Retina window <-> desktop full screen) instead of a
// renderer restart, and the window's own full-screen button updates the setting.
void Lin_FullscreenFrame() {
    if (!g_sdlWindow)
        return;
    dvar_s *fs = (dvar_s *)Dvar_FindVar("r_fullscreen");
    if (!fs)
        return;
    if (fs->latched.enabled != fs->current.enabled)
        Dvar_MakeLatchedValueCurrent(fs);
    const bool want = fs->current.enabled;
    const bool is = (SDL_GetWindowFlags(g_sdlWindow) & SDL_WINDOW_FULLSCREEN) != 0;
    if (want != is)
        SDL_SetWindowFullscreen(g_sdlWindow, want);
}

void Lin_FullscreenChangedByWindow(bool fullscreen) {
    dvar_s *fs = (dvar_s *)Dvar_FindVar("r_fullscreen");
    if (fs && fs->current.enabled != fullscreen) {
        Dvar_SetBool(fs, fullscreen);
        Dvar_MakeLatchedValueCurrent(fs);
    }
}
