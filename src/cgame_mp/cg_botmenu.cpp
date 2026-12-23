#include <portable/bo1_bottom.h>
// BOZportable: orders for the Zombies co-op bots.
//
// Hold D-pad down (or B on the keyboard) for a radial menu; point the right stick at an order (keyboard: 1-7) and
// let go to give it to every bot. The orders depend on the moment: revive me while downed, revive teammates while
// someone is down, hold this window while looking at a barricade. Holding Y while looking at a window (or a door,
// debris or the power switch) orders the bots straight away; that prompt shows under the hint when bots are in the
// match. The server side is SV_BotCommand / SV_BotBuyOrder (sv_bot_mp.cpp).
#include <portable/local_clients.h>
#include "cg_local_mp.h"
#include "cg_main_mp.h"
#include <cgame/cg_local.h>
#include <client/cl_keys.h>
#include <client_mp/cl_main_mp.h>
#include <client_mp/cl_cgame_mp.h>
#include <client/cl_main.h>
#include <client/screen_placement.h>
#include <qcommon/common.h>
#include <ui/ui_main.h>
#include <ui/ui_atoms.h>
#include <ui/keycodes.h>
#include <win32/win_gamepad.h>
#include <win32/win_shared.h>
#include <client/cl_gamepad.h>
#include <gfx_d3d/r_material.h>
#include <portable/bo1_padfx.h>
#include <ui/ui_shared.h>
#include "../theater_yt.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>

bool __cdecl SV_BotCommand(int issuer, int type, int target, int ent);

namespace
{
struct Option
{
    const char *label;
    int type, target, ent;
};

struct MenuState
{
    bool open = false;
    unsigned int heldSince = 0;
    bool padTap = false; // the current hold began on the d-pad
    bool kbHeld = false;
    int sel = -1;
    Option opts[16];
    int count = 0;
};
MenuState s_menu[MAX_LOCAL_CLIENTS];

// co-op bots in the match: the server's "bo1_botsactive" serverinfo key (configstring 0)
int BotCount()
{
    const char *info = CL_GetConfigString(0);
    return info && *info ? atoi(Info_ValueForKey((char *)info, "bo1_botsactive")) : 0;
}

bool BotsActive()
{
    return BotCount() > 0 && zombiemode && zombiemode->current.enabled;
}

bool IsDowned(const playerState_s *ps)
{
    return ps->pm_type >= 6 && ps->pm_type <= 8;
}

const char *HintText(const cg_s *cg)
{
    if ( cg->cursorHintString < 0 )
        return nullptr;
    return CL_GetConfigString(cg->cursorHintString + 419);
}

bool IsBarricadeHint(const char *h)
{
    return h && (I_stristr(h, "REBUILD") || I_stristr(h, "BARRIER") || I_stristr(h, "REPAIR"));
}

bool IsBuyForBotHint(const char *h)
{
    return h && !IsBarricadeHint(h)
        && (I_stristr(h, "DOOR") || I_stristr(h, "DEBRIS") || I_stristr(h, "CLEAR") || I_stristr(h, "OPEN")
            || I_stristr(h, "POWER"));
}

void BuildOptions(int lc, MenuState &m)
{
    const cg_s *cg = CG_GetLocalClientGlobals(lc);
    const playerState_s *ps = &cg->predictedPlayerState;
    const int me = ps->clientNum;
    int others = 0, downedOthers = 0;
    for ( int ci = 0; ci < 18; ++ci )
    {
        const clientInfo_t *info = &cg->bgs.clientinfo[ci];
        if ( ci == me || !info->infoValid )
            continue;
        ++others;
        if ( info->needsRevive )
            ++downedOthers;
    }
    const int humanOthers = others - BotCount();
    m.count = 0;
    int theaterCount = 0;
    if ( TheaterYT_IsInBooth() )
        ++theaterCount;
    if ( TheaterYT_IsPlaying() )
        theaterCount += 6;
    const int maxBotOpts = 16 - theaterCount;
    auto add = [&](const char *label, int type, int target, int ent) {
        if ( m.count < 16 )
            m.opts[m.count++] = { label, type, target, ent };
    };
    if ( BotsActive() )
    {
        auto addBot = [&](const char *label, int type, int target, int ent) {
            if ( m.count < maxBotOpts )
                m.opts[m.count++] = { label, type, target, ent };
        };
        addBot("Follow Me", 0, -1, -1);
        addBot("Defend Me", 1, -1, -1);
        if ( IsDowned(ps) )
            addBot("Revive Me", 2, -1, -1);
        if ( downedOthers > 0 )
            addBot("Revive Teammates", 2, -2, -1);
        if ( humanOthers > 0 )
            addBot("Defend Teammate", 1, -2, -1);
        addBot("Repair Barricades Here", 3, -1, -1);
        const char *hint = (cg->predictedPlayerState.cursorHint && cg->cursorHintTime >= cg->time - 250) ? HintText(cg) : nullptr;
        if ( IsBarricadeHint(hint) && ps->cursorHintEntIndex > 0 && ps->cursorHintEntIndex < 1022 )
            addBot("Hold This Window", 4, -1, ps->cursorHintEntIndex);
        addBot("Cancel Orders", 5, -1, -1); // back to following, and a door a bot was sent to buy
    }
    if ( TheaterYT_IsInBooth() )
        add("Leave Projection Booth", 98, -1, -1);
    if ( TheaterYT_IsPlaying() )
    {
        static char s_skipLabel[64];
        static char s_volUpLabel[48];
        static char s_volDnLabel[48];
        const int v = TheaterYT_SkipVotes();
        const int n = TheaterYT_SkipNeeded();
        if ( n > 0 )
            Com_sprintf(s_skipLabel, sizeof(s_skipLabel), "Vote to Skip Video (%d/%d)", v, n);
        else
            Com_sprintf(s_skipLabel, sizeof(s_skipLabel), "Vote to Skip Video");
        const int pct = (int)(TheaterYT_GetVolume() * 100.0f + 0.5f);
        Com_sprintf(s_volUpLabel, sizeof(s_volUpLabel), "Video Vol + (%d%%)", pct);
        Com_sprintf(s_volDnLabel, sizeof(s_volDnLabel), "Video Vol - (%d%%)", pct);
        add(s_skipLabel, 99, -1, -1);
        add(TheaterYT_IsMuted() ? "Unmute Video" : "Mute Video", 97, -1, -1);
        add(s_volUpLabel, 96, -1, -1);
        add(s_volDnLabel, 95, -1, -1);
        add(TheaterYT_IsAudioEverywhere() ? "Video Audio: Everywhere" : "Video Audio: Theater", 94, -1, -1);
        add(TheaterYT_IsDuckGameAudio() ? "Game Audio 50%: On" : "Game Audio 50%: Off", 93, -1, -1);
    }
}

void Send(int lc, const Option &o)
{
    if ( o.type == 99 )
    {
        CL_AddReliableCommand(lc, "bo1_yt_skip");
        return;
    }
    if ( o.type == 98 )
    {
        CL_AddReliableCommand(lc, "bo1_yt_leave");
        return;
    }
    if ( o.type == 97 )
    {
        TheaterYT_ToggleMute();
        return;
    }
    if ( o.type == 96 )
    {
        TheaterYT_AdjustVolume(0.10f);
        return;
    }
    if ( o.type == 95 )
    {
        TheaterYT_AdjustVolume(-0.10f);
        return;
    }
    if ( o.type == 94 )
    {
        TheaterYT_ToggleAudioEverywhere();
        return;
    }
    if ( o.type == 93 )
    {
        TheaterYT_ToggleDuckGameAudio();
        return;
    }
    const cg_s *cg = CG_GetLocalClientGlobals(lc);
    if ( com_sv_running && com_sv_running->current.enabled )
        SV_BotCommand(cg->predictedPlayerState.clientNum, o.type, o.target, o.ent);
    else
        CL_AddReliableCommand(lc, va("bot_cmd %d %d %d", o.type, o.target, o.ent));
}
} // namespace

bool CG_BotMenu_IsOpen(int lc)
{
    return lc >= 0 && lc < MAX_LOCAL_CLIENTS && s_menu[lc].open;
}

// called every input frame for each local player
void CG_BotMenu_Input(int lc, int padIdx, bool padActive)
{
    if ( lc < 0 || lc >= MAX_LOCAL_CLIENTS )
        return;
    MenuState &m = s_menu[lc];
    const unsigned int now = Sys_Milliseconds();
    extern bool CG_YTBrowser_IsOpen();
    if ( lc == 0 && CG_YTBrowser_IsOpen() )
    {
        m.open = false;
        m.heldSince = 0;
        m.sel = -1;
        return;
    }
    {
        // the keyboard key for "hold Y" bot orders: H, unless the player has bound H to something else
        static bool s_bound;
        if ( !s_bound && lc == 0 )
        {
            s_bound = true;
            const char *cur = Key_GetBinding(0, 'h', 0);
            if ( !cur || !*cur )
                Key_SetBinding(0, 'h', "+botorder", 0);
            // T opens the chat box (the default binding; older config files can be missing it)
            const char *chat = Key_GetBinding(0, 't', 0);
            if ( !chat || !*chat )
                Key_SetBinding(0, 't', "chatmodepublic", 0);
        }
    }
    const bool padHeld = padActive && GPad_GetButton(padIdx, GPAD_DOWN) > 0.5f;
    // while a video plays: d-pad up turns its volume up 10%, a tap of d-pad down turns it down 10% (holding d-pad down
    // still opens this menu)
    {
        static bool s_upWas[MAX_LOCAL_CLIENTS];
        const bool up = padActive && GPad_GetButton(padIdx, GPAD_UP) > 0.5f;
        if ( up && !s_upWas[lc] && TheaterYT_IsPlaying() && !m.open )
            TheaterYT_AdjustVolume(0.10f);
        s_upWas[lc] = up;
    }
    const bool kbHeld = lc == 0 && playerKeys[0].keys['b'].down && !(clientUIActives[0].keyCatchers & 0x11);
    const bool held = (BotsActive() || TheaterYT_IsPlaying() || TheaterYT_IsInBooth()) && (padHeld || kbHeld);
    if ( !held )
    {
        // a d-pad down tap (released before the menu opened) while a video plays: its volume down 10%
        if ( !m.open && m.heldSince && m.padTap && now - m.heldSince < 250 && TheaterYT_IsPlaying() )
            TheaterYT_AdjustVolume(-0.10f);
        m.padTap = false;
        if ( m.open && m.sel >= 0 && m.sel < m.count )
            Send(lc, m.opts[m.sel]);
        m.open = false;
        m.heldSince = 0;
        m.sel = -1;
        return;
    }
    if ( !m.heldSince )
    {
        m.heldSince = now ? now : 1;
        m.padTap = padHeld; // the hold started on the d-pad (not the keyboard's B)
    }
    if ( !m.open )
    {
        if ( now - m.heldSince < 250 )
            return; // a tap stays a tap (the button's own binding)
        m.open = true;
        m.sel = -1;
    }
    BuildOptions(lc, m);
    if ( padHeld )
    {
        const float rx = (float)GPad_GetStick(padIdx, GPAD_RX);
        const float ry = (float)GPad_GetStick(padIdx, GPAD_RY);
        if ( rx * rx + ry * ry > 0.35f && m.count > 0 )
        {
            // slice 0 at the top, clockwise
            float a = atan2f(rx, ry);
            if ( a < 0 )
                a += 6.2831853f;
            const float slice = 6.2831853f / (float)m.count;
            m.sel = (int)((a + slice * 0.5f) / slice) % m.count;
        }
    }
    if ( kbHeld )
        for ( int k = 0; k < m.count && k < 9; ++k )
            if ( playerKeys[0].keys['1' + k].down )
                m.sel = k;
    if ( m.sel >= m.count )
        m.sel = -1;
}

void CG_BotMenu_Draw(int lc)
{
    if ( !CG_BotMenu_IsOpen(lc) )
        return;
    const MenuState &m = s_menu[lc];
    const ScreenPlacement *scrPlace = &scrPlaceView[lc];
    Material *white = Material_RegisterHandle("white", 7);
    Font_s *font = UI_GetFontHandle(scrPlace, 0, 0.30f);
    const float bg[4] = { 0.03f, 0.04f, 0.06f, 0.75f };
    const float selBg[4] = { 0.75f, 0.55f, 0.12f, 0.85f };
    const float gold[4] = { 1.0f, 0.85f, 0.28f, 1.0f };
    const float white4[4] = { 0.92f, 0.92f, 0.92f, 1.0f };
    const float dim[4] = { 0.7f, 0.7f, 0.7f, 0.9f };
    // centre
    {
        const char *t = BotsActive() ? "BOT ORDERS" : "THEATER";
        const float w = (float)UI_TextWidth(t, 0, font, 0.30f);
        UI_DrawHandlePic(scrPlace, -60.0f, -16.0f, 120.0f, 32.0f, 2, 2, bg, white);
        UI_DrawText(scrPlace, (char *)t, 0x7FFFFFFF, font, -w * 0.5f, 5.0f, 2, 2, 0.30f, gold, 3);
    }
    const float radius = 118.0f;
    for ( int i = 0; i < m.count; ++i )
    {
        const float a = 6.2831853f * (float)i / (float)m.count;
        const float cx = sinf(a) * radius, cy = -cosf(a) * radius * 0.78f;
        char label[64];
        Com_sprintf(label, sizeof(label), "%s", m.opts[i].label);
        const float w = (float)UI_TextWidth(label, 0, font, 0.27f) + 20.0f;
        const bool sel = i == m.sel;
        UI_DrawHandlePic(scrPlace, cx - w * 0.5f, cy - 13.0f, w, 26.0f, 2, 2, sel ? selBg : bg, white);
        UI_DrawText(scrPlace, label, 0x7FFFFFFF, font, cx - w * 0.5f + 10.0f, cy + 5.0f, 2, 2, 0.27f, sel ? white4 : dim, 3);
    }
    {
        const char *t = "Right stick to choose, release to order  (keyboard: hold B, press 1-8)";
        const float w = (float)UI_TextWidth(t, 0, font, 0.22f);
        UI_DrawText(scrPlace, (char *)t, 0x7FFFFFFF, font, -w * 0.5f, radius * 0.78f + 44.0f, 2, 2, 0.22f, dim, 3);
    }
}

// under a use hint: what holding Y does with the bots (windows, doors, debris, power), written like the game's own
// hints ("Hold &&1 to ..."), with the controller button glyph or the keyboard key, in the hint's font and colour
void CG_BotMenu_DrawHintLine(int lc, Font_s *font, float fontscale, float y, int horzAlign, int vertAlign,
                             const float *color, int textStyle)
{
    if ( !BotsActive() )
        return;
    const cg_s *cg = CG_GetLocalClientGlobals(lc);
    const char *hint = HintText(cg);
    const char *text = IsBarricadeHint(hint) ? "Hold &&1 to have the bots hold and repair this window"
                       : IsBuyForBotHint(hint) ? "Hold &&1 to send a bot to buy this"
                                               : nullptr;
    if ( !text )
        return;
    char binding[256];
    if ( gpad_enabled && gpad_enabled->current.enabled && BO1Pad_PromptsUseGamepad() )
        I_strncpyz(binding, Key_KeynumToString(K_BUTTON_Y, 1), sizeof(binding)); // the font's Y glyph (or PS / Switch)
    else
        UI_GetKeyBindingLocalizedString(lc, "+botorder", binding, 0);
    char buf[512];
    I_strncpyz(buf, text, sizeof(buf));
    const char *line = UI_ReplaceConversionString(buf, binding);
    const float w = (float)UI_TextWidth(line, 0, font, fontscale);
    const float h = (float)UI_TextHeight(font, fontscale);
    UI_DrawText(&scrPlaceView[lc], (char *)line, 0x7FFFFFFF, font, -w * 0.5f, y + h * 1.25f, horzAlign, vertAlign,
                fontscale, color, textStyle);
}

// The theater's "now playing" box (title, time, volume, a progress bar; or the download status; and what's queued),
// drawn with the game's own HUD text, the same on every platform (the macOS build has no ImGui overlay).
void CG_TheaterYT_DrawHud(int lc)
{
    extern bool CG_YTBrowser_IsOpen();
    if ( lc != 0 || CG_YTBrowser_IsOpen() )
        return;
    const char *status = TheaterYT_StatusText();
    const char *queued = TheaterYT_QueuedText();
    const bool hasStatus = status && *status;
    const bool hasQueued = queued && *queued;
    const bool playing = TheaterYT_IsPlaying();
    if ( !hasStatus && !hasQueued && !playing )
        return;
    {
        // a two-screen handheld: the second screen's ticker shows this (portable/bo1_bottom.h), not the HUD
        BO1BottomTheater t;
        t.status = hasStatus ? status : "";
        t.queued = hasQueued ? queued : "";
        t.playing = playing;
        const char *title = TheaterYT_Title();
        t.title = (title && *title) ? title : "YouTube Video";
        TheaterYT_GetTimes(t.elapsed, t.remaining);
        char vol[16];
        if ( TheaterYT_IsMuted() )
            Com_sprintf(vol, sizeof(vol), "MUTED");
        else
            Com_sprintf(vol, sizeof(vol), "VOL %d%%", (int)(TheaterYT_GetVolume() * 100.0f + 0.5f));
        t.volume = vol;
        BO1_BottomSetTheater(t);
        if ( BO1_BottomActive() )
            return;
    }
    const ScreenPlacement *scrPlace = &scrPlaceView[lc];
    Material *white = Material_RegisterHandle("white", 7);
    const float bg[4] = { 0.04f, 0.04f, 0.05f, 0.80f };
    const float gold[4] = { 1.0f, 0.85f, 0.28f, 1.0f };
    const float whiteC[4] = { 0.94f, 0.94f, 0.94f, 1.0f };
    const float dim[4] = { 0.68f, 0.68f, 0.70f, 1.0f };
    const float green[4] = { 0.55f, 0.95f, 0.55f, 1.0f };
    const float track[4] = { 0.25f, 0.25f, 0.27f, 1.0f };
    const float red[4] = { 0.85f, 0.14f, 0.11f, 1.0f };
    const float boxW = 210.0f, x = 8.0f, inner = boxW - 12.0f;
    const float y0 = 8.0f;

    auto font = [&](float sc) { return UI_GetFontHandle(scrPlace, 0, sc); };
    auto width = [&](const char *t, float sc) { return (float)UI_TextWidth(t, 0, font(sc), sc); };
    auto text = [&](const char *t, float tx, float ty, float sc, const float *c) {
        UI_DrawText(scrPlace, (char *)t, 0x7FFFFFFF, font(sc), tx, ty, 1, 1, sc, c, 3);
    };
    // a line cut to fit, with "..."
    auto fit = [&](const char *src, float sc, float maxW) {
        static char out[600];
        Com_sprintf(out, sizeof(out), "%s", src);
        if ( width(out, sc) <= maxW )
            return (const char *)out;
        size_t len = strlen(out);
        while ( len > 0 )
        {
            out[--len] = 0;
            char t[600];
            Com_sprintf(t, sizeof(t), "%s...", out);
            if ( width(t, sc) <= maxW )
            {
                Com_sprintf(out, sizeof(out), "%s", t);
                break;
            }
        }
        return (const char *)out;
    };

    float h = 6.0f;
    if ( hasStatus )
        h += 16.0f;
    else if ( playing )
        h += 40.0f;
    if ( hasQueued )
        h += 13.0f;
    UI_DrawHandlePic(scrPlace, x, y0, boxW, h, 1, 1, bg, white);
    UI_DrawHandlePic(scrPlace, x, y0, 2.0f, h, 1, 1, red, white);
    float y = y0 + 4.0f;
    const float tx = x + 7.0f;
    if ( hasStatus )
    {
        text(fit(status, 0.21f, inner), tx, y + 11.0f, 0.21f, gold);
        y += 16.0f;
    }
    else if ( playing )
    {
        text("NOW PLAYING", tx, y + 9.0f, 0.17f, gold);
        const char *title = TheaterYT_Title();
        {
            // a long title scrolls
            extern std::string CG_YT_Marquee(const std::string &text, Font_s *font, float scale, float maxW, const void *key);
            static int s_hudKey;
            const std::string shown = CG_YT_Marquee((title && *title) ? title : "YouTube Video", font(0.22f), 0.22f, inner, &s_hudKey);
            text(shown.c_str(), tx, y + 22.0f, 0.22f, whiteC);
        }
        int el = 0, rem = 0;
        TheaterYT_GetTimes(el, rem);
        char times[64], vol[16];
        Com_sprintf(times, sizeof(times), "%d:%02d / %d:%02d", el / 60, el % 60, (el + rem) / 60, (el + rem) % 60);
        if ( TheaterYT_IsMuted() )
            Com_sprintf(vol, sizeof(vol), "MUTED");
        else
            Com_sprintf(vol, sizeof(vol), "VOL %d%%", (int)(TheaterYT_GetVolume() * 100.0f + 0.5f));
        text(times, tx, y + 35.0f, 0.18f, dim);
        text(vol, x + boxW - 6.0f - width(vol, 0.18f), y + 35.0f, 0.18f, dim);
        const float total = (float)(el + rem);
        const float frac = total > 0.0f ? std::min(1.0f, (float)el / total) : 0.0f;
        UI_DrawHandlePic(scrPlace, tx, y + 38.5f, inner - 1.0f, 2.0f, 1, 1, track, white);
        UI_DrawHandlePic(scrPlace, tx, y + 38.5f, (inner - 1.0f) * frac, 2.0f, 1, 1, red, white);
        y += 40.0f;
    }
    if ( hasQueued )
    {
        char t[600];
        Com_sprintf(t, sizeof(t), "QUEUED: %s", queued);
        text(fit(t, 0.18f, inner), tx, y + 10.0f, 0.18f, green);
    }
}
