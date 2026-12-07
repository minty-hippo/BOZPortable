// BOZportable launcher <-> game link (engine side).
//
// A game started by the launcher's lobby reports its push-to-talk button to the launcher, which carries the voice
// chat while the match runs: "PTT1" / "PTT0" to 127.0.0.1:bo1_voiceport when it changes and every 500 ms.
// bo1_ptt names the button: back, dpad_down, l3 (controller) or v, caps, mouse4 (keyboard / mouse).
#include <portable/net_compat.h>

#include <client/cl_keys.h>
#include <ui/keycodes.h>
#include <universal/dvar.h>

#include <cstdlib>
#include <cstring>

unsigned int __cdecl Sys_Milliseconds();

void BO1_LauncherLinkFrame()
{
    static bool s_init, s_enabled, s_last;
    static unsigned int s_nextSend;
    static int s_key;
#if defined(_WIN32)
    static SOCKET s_sock = INVALID_SOCKET;
#else
    static int s_sock = -1;
#endif
    static sockaddr_in s_to;
    if (!s_init)
    {
        s_init = true;
        const dvar_s *port = Dvar_FindVar("bo1_voiceport");
        const int p = port && port->current.string ? atoi((const char *)port->current.string) : 0;
        if (p <= 0 || p > 65535)
            return;
        const dvar_s *btn = Dvar_FindVar("bo1_ptt");
        const char *b = btn && btn->current.string ? (const char *)btn->current.string : "back";
        s_key = !strcmp(b, "dpad_down") ? K_DPAD_DOWN
                : !strcmp(b, "l3")      ? K_BUTTON_LSTICK
                : !strcmp(b, "v")       ? 'v'
                : !strcmp(b, "caps")    ? K_CAPSLOCK
                : !strcmp(b, "mouse4")  ? K_MOUSE4
                                        : K_BUTTON_BACK;
        s_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        memset(&s_to, 0, sizeof(s_to));
        s_to.sin_family = AF_INET;
        s_to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        s_to.sin_port = htons((unsigned short)p);
        s_enabled = true;
    }
    if (!s_enabled)
        return;
    const bool down = playerKeys[0].keys[s_key].down != 0;
    const unsigned int now = (unsigned int)Sys_Milliseconds();
    if (down != s_last || now >= s_nextSend)
    {
        s_last = down;
        s_nextSend = now + 500;
        const char msg[4] = { 'P', 'T', 'T', down ? '1' : '0' };
        sendto(s_sock, msg, 4, 0, reinterpret_cast<const sockaddr *>(&s_to), sizeof(s_to));
    }
}
