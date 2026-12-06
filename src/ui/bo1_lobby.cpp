// BOZportable native Zombies lobby.
//
// Opened from the retail front end's Zombies -> Online button (the retail online flow needs DemonWare, which this port
// does not have). It is drawn by the engine with the game's own fonts and white material, in the same style as the
// pause menu's portable options panel, and is driven by a controller or the keyboard:
//   - map, session type (local / LAN host / online host with a room code), co-op bots, host modifiers
//   - local splitscreen: other controllers press Start to join (B to leave)
//   - join an online game by room code, or a LAN game from the scan list
// Starting a match issues the same commands the F1 overlay and launcher use.
#include <portable/bo1_diag.h>
#include <portable/bo1_padfx.h>
#include <portable/local_clients.h>
#include "ui_shared.h"
#include "ui_atoms.h"
#include "ui_main.h"
#include <qcommon/common.h>
#include <win32/win_shared.h>
#include <qcommon/cmd.h>
#include <universal/dvar.h>
#include <universal/q_shared.h>
#include <database/db_registry.h>
#include <gfx_d3d/r_material.h>
#include <client/screen_placement.h>
#include <ui_mp/ui_main_mp.h>
#include "../linux/lin_lobby.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

void BO1_Lobby_Close();

namespace
{
struct LobbyMap
{
    const char *label;
    const char *fastfile;
};

const LobbyMap kMaps[] = {
    { "Kino der Toten", "zombie_theater" },
    { "\"Five\"", "zombie_pentagon" },
    { "Dead Ops Arcade", "zombietron" },
    { "Ascension", "zombie_cosmodrome" },
    { "Call of the Dead", "zombie_coast" },
    { "Shangri-La", "zombie_temple" },
    { "Moon", "zombie_moon" },
    { "Nacht der Untoten", "zombie_cod5_prototype" },
    { "Verruckt", "zombie_cod5_asylum" },
    { "Shi No Numa", "zombie_cod5_sumpf" },
    { "Der Riese", "zombie_cod5_factory" },
};
constexpr int kMapCount = (int)(sizeof(kMaps) / sizeof(kMaps[0]));

enum LobbyMode
{
    MODE_LOCAL = 0,
    MODE_LAN = 1,
    MODE_ONLINE = 2,
    MODE_COUNT
};
const char *const kModeLabels[MODE_COUNT] = { "Local", "Host LAN Game", "Host Online (Room Code)" };

enum LobbyRow
{
    ROW_MAP,
    ROW_MODE,
    ROW_BOTS,
    ROW_QUICKRESTART,
    ROW_START,
    ROW_JOINCODE,
    ROW_LAN,
    ROW_BACK,
    ROW_COUNT
};

bool s_open;
bool s_returnAfterMatch;
int s_sel;
int s_mapIdx;
int s_mode;
int s_bots;
bool s_quickRestart;
char s_joinCode[8];
int s_codeCursor;
bool s_editingCode;
int s_lanIdx;
int s_players = 1;
unsigned int s_lastLanScanMs;
char s_status[128];
unsigned int s_statusUntil;

bool MapAvailable(int idx)
{
    return idx >= 0 && idx < kMapCount && DB_FileExists(kMaps[idx].fastfile, FFD_DEFAULT);
}

void StepMap(int dir)
{
    for (int tries = 0; tries < kMapCount; ++tries)
    {
        s_mapIdx = (s_mapIdx + dir + kMapCount) % kMapCount;
        if (MapAvailable(s_mapIdx))
            return;
    }
}

void SetStatus(const char *text)
{
    I_strncpyz(s_status, text, sizeof(s_status));
    s_statusUntil = Sys_Milliseconds() + 6000;
}

// "host:port" from bo1_broker (archived), else BO1Z_BROKER_HOST / BO1Z_BROKER_PORT from the launcher
bool BrokerAddress(char *host, int hostSize, int *port)
{
    *port = 3079;
    host[0] = 0;
    const dvar_s *d = Dvar_FindVar("bo1_broker");
    const char *value = d && d->current.string ? (const char *)d->current.string : "";
    if (!*value)
        value = getenv("BO1Z_BROKER_HOST") ? getenv("BO1Z_BROKER_HOST") : "";
    if (!*value)
        return false;
    I_strncpyz(host, value, hostSize);
    if (char *colon = strchr(host, ':'))
    {
        *colon = 0;
        *port = atoi(colon + 1);
    }
    else if (const char *p = getenv("BO1Z_BROKER_PORT"))
    {
        *port = atoi(p);
    }
    if (*port <= 0 || *port > 65535)
        *port = 3079;
    return host[0] != 0;
}

bool ApplyBroker()
{
    char host[128];
    int port;
    if (!BrokerAddress(host, sizeof(host), &port))
        return false;
    Lin_LobbySetBroker(host, (uint16_t)port);
    return true;
}

const char *HostName()
{
    const dvar_s *d = Dvar_FindVar("name");
    return d && d->current.string && *d->current.string ? (const char *)d->current.string : "Zombies Host";
}

void UpdateHosting()
{
    if (s_mode == MODE_LOCAL)
    {
        Lin_LobbyStopHosting();
        return;
    }
    const bool online = s_mode == MODE_ONLINE;
    if (online && !ApplyBroker())
    {
        Lin_LobbyStopHosting();
        return;
    }
    Lin_LobbyStartHosting(HostName(), kMaps[s_mapIdx].fastfile, online);
}

void StartMatch(int localClientNum)
{
    if (!MapAvailable(s_mapIdx))
    {
        SetStatus("That map is not installed.");
        return;
    }
    const int players = BO1Pad_LobbyUpdate();
    BO1Pad_LobbyCommit(players);
    const int maxClients = s_mode == MODE_LOCAL ? std::clamp(players + s_bots, 1, 4) : 4;
    if (s_mode != MODE_LOCAL)
        UpdateHosting();
    Cbuf_AddText(localClientNum,
                 va("set zombiemode 1; set onlinegame 0; set systemlink %d; set bo1_splitplayers %d; set bo1_lobbyplayers %d; "
                    "set sv_maxclients %d; set bo1_coop_bots %d; set bo1_mod_quickrestart %d; map %s\n",
                    s_mode == MODE_LOCAL ? 0 : 1, players, players, maxClients, s_bots, s_quickRestart ? 1 : 0,
                    kMaps[s_mapIdx].fastfile));
    s_returnAfterMatch = true;
    Com_Printf(14, "lobby: starting %s (%s), %d local player(s), %d bot(s)\n", kMaps[s_mapIdx].fastfile,
               kModeLabels[s_mode], players, s_bots);
    s_open = false;
}

void JoinByCode()
{
    char code[8];
    int n = 0;
    for (int i = 0; i < 6 && s_joinCode[i]; ++i)
        if (s_joinCode[i] != ' ')
            code[n++] = s_joinCode[i];
    code[n] = 0;
    if (n < 4)
    {
        SetStatus("Enter the host's room code first.");
        return;
    }
    if (!ApplyBroker())
    {
        SetStatus("No room-code server set (bo1_broker host:port).");
        return;
    }
    BO1Pad_LobbyCommit(1);
    Lin_LobbyJoinByCode(code);
    SetStatus(va("Joining room %s...", code));
    s_open = false;
}

void JoinLan(int localClientNum)
{
    const std::vector<LobbyEntry> list = Lin_LobbyGetLANList();
    if (list.empty())
    {
        Lin_LobbyScanLAN();
        s_lastLanScanMs = Sys_Milliseconds();
        SetStatus("Searching for LAN games...");
        return;
    }
    const LobbyEntry &e = list[std::clamp(s_lanIdx, 0, (int)list.size() - 1)];
    BO1Pad_LobbyCommit(1);
    Cbuf_AddText(localClientNum, va("set zombiemode 1; connect %s:%u\n", e.ip.c_str(), (unsigned)e.port));
    s_open = false;
}

void Adjust(int localClientNum, int dir)
{
    switch (s_sel)
    {
    case ROW_MAP:
        StepMap(dir);
        if (s_mode != MODE_LOCAL)
            UpdateHosting();
        break;
    case ROW_MODE:
        s_mode = (s_mode + dir + MODE_COUNT) % MODE_COUNT;
        UpdateHosting();
        break;
    case ROW_BOTS:
        s_bots = std::clamp(s_bots + dir, 0, 3);
        break;
    case ROW_QUICKRESTART:
        s_quickRestart = !s_quickRestart;
        break;
    case ROW_LAN:
    {
        const int count = (int)Lin_LobbyGetLANList().size();
        if (count > 0)
            s_lanIdx = (s_lanIdx + dir + count) % count;
        break;
    }
    case ROW_JOINCODE:
        if (s_editingCode)
        {
            static const char kChars[] = " ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
            const int n = (int)sizeof(kChars) - 1;
            const char *at = strchr(kChars, s_joinCode[s_codeCursor] ? s_joinCode[s_codeCursor] : ' ');
            int idx = at ? (int)(at - kChars) : 0;
            idx = (idx - dir + n) % n; // left/right move the cursor (handled by the caller); this is up/down
            s_joinCode[s_codeCursor] = kChars[idx];
        }
        break;
    default:
        break;
    }
}

void Activate(int localClientNum)
{
    switch (s_sel)
    {
    case ROW_START:
        StartMatch(localClientNum);
        break;
    case ROW_JOINCODE:
        if (!s_editingCode)
        {
            s_editingCode = true;
            s_codeCursor = 0;
            for (int i = 0; i < 6; ++i)
                if (!s_joinCode[i])
                    s_joinCode[i] = ' ';
            s_joinCode[6] = 0;
        }
        else
        {
            s_editingCode = false;
            JoinByCode();
        }
        break;
    case ROW_LAN:
        JoinLan(localClientNum);
        break;
    case ROW_BACK:
        BO1_Lobby_Close();
        break;
    default:
        Adjust(localClientNum, 1);
        break;
    }
}
} // namespace

void BO1_Lobby_Close()
{
    if (!s_open)
        return;
    s_open = false;
    s_editingCode = false;
    BO1Pad_LobbySetActive(false);
    if (s_mode != MODE_LOCAL)
        Lin_LobbyStopHosting();
}

void BO1_Lobby_Open(int localClientNum)
{
    (void)localClientNum;
    if (s_open)
        return;
    s_open = true;
    s_sel = ROW_START;
    if (!MapAvailable(s_mapIdx))
        StepMap(1);
    BO1Pad_LobbySetActive(true);
    Lin_LobbyScanLAN();
    s_lastLanScanMs = Sys_Milliseconds();
    s_status[0] = 0;
    Com_Printf(14, "lobby: opened\n");
}

// true once after a lobby match, when the front end's Zombies menu comes back
bool BO1_Lobby_TakeReturn()
{
    const bool r = s_returnAfterMatch;
    s_returnAfterMatch = false;
    return r;
}

bool BO1_Lobby_IsOpen()
{
    return s_open;
}

// Keys come from the UI key path (controller keys already mapped to the engine's key numbers).
bool BO1_Lobby_HandleKey(int localClientNum, int key, int down)
{
    if (!s_open)
        return false;
    if (!down)
        return true;
    const bool up = key == 154 || key == 183;
    const bool dn = key == 155 || key == 189;
    const bool left = key == 156 || key == 185;
    const bool right = key == 157 || key == 187;
    const bool accept = key == 1 || key == 13 || key == 191;
    const bool back = key == 2 || key == 27;
    if (s_editingCode)
    {
        if (left)
            s_codeCursor = std::max(0, s_codeCursor - 1);
        else if (right)
            s_codeCursor = std::min(5, s_codeCursor + 1);
        else if (up || dn)
            Adjust(localClientNum, up ? 1 : -1);
        else if (accept)
            Activate(localClientNum);
        else if (back)
            s_editingCode = false;
        else if (key == 127 || key == 8) // backspace
        {
            s_joinCode[s_codeCursor] = ' ';
            s_codeCursor = std::max(0, s_codeCursor - 1);
        }
        else if ((key >= 'a' && key <= 'z') || (key >= 'A' && key <= 'Z') || (key >= '0' && key <= '9'))
        {
            s_joinCode[s_codeCursor] = (char)toupper(key);
            s_codeCursor = std::min(5, s_codeCursor + 1);
        }
        return true;
    }
    if (up)
        s_sel = (s_sel - 1 + ROW_COUNT) % ROW_COUNT;
    else if (dn)
        s_sel = (s_sel + 1) % ROW_COUNT;
    else if (left)
        Adjust(localClientNum, -1);
    else if (right)
        Adjust(localClientNum, 1);
    else if (accept)
        Activate(localClientNum);
    else if (key == 14) // Start on player 1's controller starts the match
        StartMatch(localClientNum);
    else if (key == 3) // X: rescan LAN
    {
        Lin_LobbyScanLAN();
        s_lastLanScanMs = Sys_Milliseconds();
        SetStatus("Searching for LAN games...");
    }
    else if (back)
        BO1_Lobby_Close();
    return true;
}

void BO1_Lobby_Draw(int localClientNum)
{
    if (!s_open || localClientNum != 0)
        return;
    // the retail Online button opens its "no network" popup right after the sign-in command that opened us
    UI_CloseMenu(0, "error_netconnect_popmenu");
    s_players = BO1Pad_LobbyUpdate();
    if (Sys_Milliseconds() - s_lastLanScanMs > 5000)
    {
        Lin_LobbyScanLAN();
        s_lastLanScanMs = Sys_Milliseconds();
    }

    const ScreenPlacement *scrPlace = &scrPlaceFull;
    Material *white = Material_RegisterHandle("white", 7);
    Font_s *font = UI_GetFontHandle(scrPlace, 0, 0.30f);
    Font_s *bigFont = UI_GetFontHandle(scrPlace, 0, 0.45f);
    const float shade[4] = { 0.0f, 0.0f, 0.0f, 0.72f };
    const float panel[4] = { 0.06f, 0.05f, 0.05f, 0.92f };
    const float red[4] = { 0.55f, 0.06f, 0.05f, 1.0f };
    const float gold[4] = { 1.0f, 0.82f, 0.30f, 1.0f };
    const float text[4] = { 0.90f, 0.90f, 0.88f, 1.0f };
    const float dim[4] = { 0.55f, 0.55f, 0.55f, 1.0f };
    const float selBar[4] = { 0.45f, 0.08f, 0.06f, 0.85f };

    // full-screen dim, then a panel in the style of the retail mission select (dark with a red title bar)
    UI_DrawHandlePic(scrPlace, 0.0f, 0.0f, 640.0f, 480.0f, 4, 4, shade, white);
    const float px = -300.0f, py = 40.0f, pw = 600.0f, ph = 400.0f;
    UI_DrawHandlePic(scrPlace, px, py, pw, ph, 2, 1, panel, white);
    UI_DrawHandlePic(scrPlace, px, py, pw, 34.0f, 2, 1, red, white);
    UI_DrawText(scrPlace, (char *)"ZOMBIES LOBBY", 0x7FFFFFFF, bigFont, px + 14.0f, py + 26.0f, 2, 1, 0.45f, text, 3);

    // left: settings
    char values[ROW_COUNT][96] = {};
    static const char *const kLabels[ROW_COUNT] = { "Map", "Game", "Co-op Bots", "Quick Restart",
                                                    "START MATCH", "Join by Room Code", "Join LAN Game", "Back" };
    Com_sprintf(values[ROW_MAP], 96, "%s", kMaps[s_mapIdx].label);
    Com_sprintf(values[ROW_MODE], 96, "%s", kModeLabels[s_mode]);
    Com_sprintf(values[ROW_BOTS], 96, "%d", s_bots);
    Com_sprintf(values[ROW_QUICKRESTART], 96, "%s", s_quickRestart ? "On" : "Off");
    Com_sprintf(values[ROW_JOINCODE], 96, "%s", s_joinCode[0] ? s_joinCode : "(press A)");
    {
        const std::vector<LobbyEntry> lan = Lin_LobbyGetLANList();
        if (lan.empty())
            Com_sprintf(values[ROW_LAN], 96, "none found (X to search)");
        else
        {
            const LobbyEntry &e = lan[std::clamp(s_lanIdx, 0, (int)lan.size() - 1)];
            Com_sprintf(values[ROW_LAN], 96, "%s - %s (%u/%u)", e.hostName.c_str(), e.mapName.c_str(), (unsigned)e.players,
                        (unsigned)e.maxPlayers);
        }
    }
    const float rowX = px + 18.0f, valX = px + 150.0f;
    float y = py + 70.0f;
    for (int r = 0; r < ROW_COUNT; ++r)
    {
        if (r == ROW_START || r == ROW_JOINCODE || r == ROW_BACK)
            y += 10.0f;
        if (r == s_sel)
            UI_DrawHandlePic(scrPlace, px + 8.0f, y - 17.0f, 340.0f, 22.0f, 2, 1, selBar, white);
        const float *labelCol = r == s_sel ? gold : text;
        UI_DrawText(scrPlace, (char *)kLabels[r], 0x7FFFFFFF, font, rowX, y, 2, 1, 0.30f, labelCol, 3);
        if (values[r][0])
        {
            const bool arrows = r == ROW_MAP || r == ROW_MODE || r == ROW_BOTS || r == ROW_QUICKRESTART || r == ROW_LAN;
            const char *v = arrows && r == s_sel ? va("< %s >", values[r]) : values[r];
            UI_DrawText(scrPlace, (char *)v, 0x7FFFFFFF, font, valX, y, 2, 1, 0.30f, r == s_sel ? gold : dim, 3);
        }
        if (r == ROW_JOINCODE && s_editingCode)
        {
            // cursor under the character being edited
            char prefix[8] = {};
            memcpy(prefix, s_joinCode, s_codeCursor);
            const float cx = valX + (float)UI_TextWidth(prefix, 0, font, 0.30f);
            const float cw = (float)UI_TextWidth("W", 0, font, 0.30f);
            UI_DrawHandlePic(scrPlace, cx, y + 2.0f, cw, 2.0f, 2, 1, gold, white);
        }
        y += 26.0f;
    }

    // right: players
    const float rx = px + 370.0f;
    float ry = py + 70.0f;
    UI_DrawText(scrPlace, (char *)"PLAYERS", 0x7FFFFFFF, font, rx, ry, 2, 1, 0.30f, gold, 3);
    ry += 28.0f;
    for (int slot = 0; slot < 4; ++slot)
    {
        if (slot < s_players)
        {
            const char *name = slot == 0 ? HostName() : va("Player %d", slot + 1);
            const char *pad = BO1Pad_LobbySlotName(slot);
            UI_DrawText(scrPlace, (char *)va("%d. %s", slot + 1, name), 0x7FFFFFFF, font, rx, ry, 2, 1, 0.28f, text, 3);
            UI_DrawText(scrPlace, (char *)(pad ? pad : (slot == 0 ? "Keyboard / Mouse" : "")), 0x7FFFFFFF, font, rx + 14.0f,
                        ry + 15.0f, 2, 1, 0.22f, dim, 3);
        }
        else if (slot < s_players + s_bots)
        {
            UI_DrawText(scrPlace, (char *)va("%d. Co-op Bot", slot + 1), 0x7FFFFFFF, font, rx, ry, 2, 1, 0.28f, dim, 3);
        }
        else
        {
            UI_DrawText(scrPlace, (char *)va("%d. Press START to join", slot + 1), 0x7FFFFFFF, font, rx, ry, 2, 1, 0.28f,
                        dim, 3);
        }
        ry += 38.0f;
    }

    if (s_mode == MODE_ONLINE)
    {
        const std::string code = Lin_LobbyGetRoomCode();
        char host[128];
        int port;
        const bool haveBroker = BrokerAddress(host, sizeof(host), &port);
        const char *line = !haveBroker ? "Set a room-code server: bo1_broker host:port"
                                       : (code.empty() ? "Getting a room code..." : va("ROOM CODE:  %s", code.c_str()));
        UI_DrawText(scrPlace, (char *)line, 0x7FFFFFFF, font, rx, ry + 8.0f, 2, 1, 0.30f, gold, 3);
    }
    else if (s_mode == MODE_LAN)
    {
        UI_DrawText(scrPlace, (char *)"LAN players can join from their lobby", 0x7FFFFFFF, font, rx, ry + 8.0f, 2, 1, 0.24f,
                    dim, 3);
    }

    if (s_status[0] && Sys_Milliseconds() < s_statusUntil)
        UI_DrawText(scrPlace, s_status, 0x7FFFFFFF, font, px + 18.0f, py + ph - 40.0f, 2, 1, 0.26f, gold, 3);
    const char *help = s_editingCode ? "Up/Down: letter   Left/Right: move   A: join   B: cancel   (or type the code)"
                                     : "A: select   Left/Right: change   START: start match   X: search LAN   B: back";
    UI_DrawText(scrPlace, (char *)help, 0x7FFFFFFF, font, px + 18.0f, py + ph - 14.0f, 2, 1, 0.22f, dim, 3);
}
