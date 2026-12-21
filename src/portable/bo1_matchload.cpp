// BOZportable: the loading screen through the whole start of a match (see bo1_matchload.h).
#include "bo1_matchload.h"
#include "bo1_diag.h"
#include <qcommon/common.h>
#include <win32/win_shared.h>
#include <client/client.h>
#include <server/sv_game.h>
#include <universal/q_shared.h>
#include <database/db_file_load.h>
#include <database/db_registry.h>
#include <client/screen_placement.h>
#include <ui/ui_shared.h>
#include <ui/ui_atoms.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace
{
// what the client last heard from the host
struct ClientWait
{
    bool waiting = false;
    int ready = 0;
    int expected = 0;
    int heardMs = 0;  // when the last update arrived
    int activeMs = 0; // when this client went in game (the bar moves on while it waits for the host's first word)
    float peakProgress = 0.0f;
};
ClientWait s_client;

// the host's side
int s_serverLastSent = 0;
int s_serverLastReady = -1, s_serverLastExpected = -1;
bool s_serverLastWaiting = false;

int NowMs()
{
    return static_cast<int>(Sys_Milliseconds());
}

bool CoopZombies()
{
    // zombiemode, or the zombies build (bo1_zombies): a match started with +map sets zombiemode only once its level
    // scripts run, after the loading screen
    return (zombiemode && zombiemode->current.enabled) || (bo1_zombies && bo1_zombies->current.enabled);
}

// a match that waits for other players at its start: a joining client, or a host started with bo1_lobbyplayers
bool ExpectsPlayers()
{
    if ( !com_sv_running || !com_sv_running->current.enabled )
        return true;
    const dvar_s *lobby = Dvar_FindVar("bo1_lobbyplayers");
    return lobby && lobby->current.integer > 1;
}
} // namespace

void BO1_MatchLoad_ServerUpdate(int ready, int expected, bool waiting)
{
    const int now = NowMs();
    const bool changed = ready != s_serverLastReady || expected != s_serverLastExpected || waiting != s_serverLastWaiting;
    // a changed state goes out now; an unchanged wait is repeated every second so a client that connects late hears it
    if ( !changed && (!waiting || now - s_serverLastSent < 1000) )
        return;
    s_serverLastSent = now;
    s_serverLastReady = ready;
    s_serverLastExpected = expected;
    s_serverLastWaiting = waiting;
    char text[64];
    snprintf(text, sizeof(text), "bo1_lobby %d %d %d", ready, expected, waiting ? 1 : 0);
    SV_GameSendServerCommand(-1, SV_CMD_RELIABLE, text);
}

void BO1_MatchLoad_ClientCommand(const char *args)
{
    int ready = 0, expected = 0, waiting = 0;
    if ( sscanf(args, "%d %d %d", &ready, &expected, &waiting) != 3 )
        return;
    s_client.ready = ready;
    s_client.expected = expected;
    s_client.waiting = waiting != 0;
    s_client.heardMs = NowMs();
    if ( !s_client.waiting )
        s_client.heardMs = -1; // the match started: no more holding until the next connection
}

void BO1_MatchLoad_Reset()
{
    s_client = ClientWait();
    s_serverLastReady = s_serverLastExpected = -1;
    s_serverLastWaiting = false;
    s_serverLastSent = 0;
}

static bool HoldingInternal(int localClientNum);

bool BO1_MatchLoad_Holding(int localClientNum)
{
    const bool hold = HoldingInternal(localClientNum);
    if ( BO1_DvarOn("bo1_loadshot") )
    {
        static int s_dbg;
        if ( NowMs() - s_dbg > 2000 )
        {
            s_dbg = NowMs();
            Com_Printf(16, "matchload: state %d zombies %d expects %d waiting %d heard %d active %d\n",
                       (int)CL_GetLocalClientConnectionState(localClientNum), (int)CoopZombies(), (int)ExpectsPlayers(),
                       (int)s_client.waiting, s_client.heardMs, s_client.activeMs);
        }
    }
    static bool s_last = false;
    if ( hold != s_last )
    {
        s_last = hold;
        Com_Printf(16, "matchload: %s the loading screen (%d of %d ready)\n", hold ? "holding" : "leaving", s_client.ready,
                   s_client.expected);
    }
    return hold;
}

static bool HoldingInternal(int localClientNum)
{
    if ( !CoopZombies() || CL_GetLocalClientConnectionState(localClientNum) != CA_ACTIVE )
    {
        if ( CL_GetLocalClientConnectionState(localClientNum) < CA_CONNECTING )
            s_client = ClientWait();
        else
            s_client.activeMs = 0;
        return false;
    }
    const int now = NowMs();
    if ( !s_client.activeMs )
        s_client.activeMs = now;
    if ( s_client.heardMs == -1 )
        return false; // the host said the match started
    if ( s_client.waiting )
        return now - s_client.heardMs < 5000; // the host repeats the wait every second; silence means it is over
    // in game but nothing heard yet: a match that waits for players holds briefly for the host's first update (it
    // comes with the first snapshots), one that does not shows the game at once
    return ExpectsPlayers() && now - s_client.activeMs < 3000;
}

// the zone batch's progress when one is loading (all of a level's zone files, BOZportable DB_BO1_BatchFraction),
// else the caller's; a new batch (a new level) lets the bar start again
static float ZoneProgress(float zoneFraction)
{
    static int s_serial = -1;
    const int serial = DB_BO1_BatchSerial();
    if ( serial != s_serial )
    {
        s_serial = serial;
        s_client.peakProgress = 0.0f;
    }
    const float batch = DB_BO1_BatchFraction(nullptr, nullptr, nullptr);
    return batch >= 0.0f ? batch : zoneFraction;
}

float BO1_MatchLoad_Progress(int localClientNum, float zoneFraction)
{
    zoneFraction = ZoneProgress(zoneFraction);
    if ( !CoopZombies() )
        return zoneFraction;
    if ( zoneFraction < 0.0f )
        zoneFraction = 0.0f;
    if ( zoneFraction > 1.0f )
        zoneFraction = 1.0f;
    const connstate_t cs = CL_GetLocalClientConnectionState(localClientNum);
    float p = 0.0f;
    const float batchNow = DB_BO1_BatchFraction(nullptr, nullptr, nullptr);
    if ( batchNow >= 0.0f && batchNow < 1.0f && cs <= CA_LOADING )
    {
        p = 0.05f + 0.70f * batchNow; // the level's zones loading (the host's own client waits in CONNECTING)
        if ( p > s_client.peakProgress )
            s_client.peakProgress = p;
        return s_client.peakProgress;
    }
    // steps: connecting 0 - 5%, the level's zones 5 - 75%, getting the game state and snapshots 75 - 82%, waiting for
    // the players 82 - 100%
    switch ( cs )
    {
    case CA_DISCONNECTED: // a +map host: the server loads the level before its own client connects
        p = 0.05f + 0.70f * zoneFraction;
        if ( zoneFraction >= 1.0f ) // the zones are in; the server compiles the scripts and spawns the level
            p = 0.77f;
        break;
    case CA_CONNECTING:
    case CA_CHALLENGING:
        // a host whose zones are in: its server compiles the scripts and spawns the level before its client connects
        p = batchNow >= 1.0f && com_sv_running && com_sv_running->current.enabled ? 0.77f : 0.02f;
        break;
    case CA_CONNECTED:
    case CA_SENDINGSTATS:
        p = 0.05f;
        break;
    case CA_LOADING:
        p = 0.05f + 0.70f * zoneFraction;
        break;
    case CA_PRIMED:
        p = 0.80f;
        break;
    case CA_ACTIVE:
        if ( s_client.waiting && s_client.expected > 0 )
        {
            int ready = s_client.ready < s_client.expected ? s_client.ready : s_client.expected;
            if ( ready < 0 )
                ready = 0;
            p = 0.82f + 0.18f * static_cast<float>(ready) / static_cast<float>(s_client.expected);
        }
        else
        {
            p = 1.0f;
        }
        break;
    default:
        p = zoneFraction;
        break;
    }
    if ( p > s_client.peakProgress )
        s_client.peakProgress = p;
    return s_client.peakProgress;
}

// a zone file as the status line names it: "Kino der Toten", "Kino der Toten (update)", "DLC assets: Moon (perks)"...
static const char *ZoneLabel(const char *zone)
{
    static const struct { const char *zone, *label; } kMaps[] = {
        { "zombie_theater", "Kino der Toten" },        { "zombie_pentagon", "\"Five\"" },
        { "zombie_cosmodrome", "Ascension" },           { "zombie_coast", "Call of the Dead" },
        { "zombie_temple", "Shangri-La" },              { "zombie_moon", "Moon" },
        { "zombie_cod5_prototype", "Nacht der Untoten" }, { "zombie_cod5_asylum", "Verruckt" },
        { "zombie_cod5_sumpf", "Shi No Numa" },         { "zombie_cod5_factory", "Der Riese" },
        { "zombietron", "Dead Ops Arcade" },            { "common_zombie", "shared zombies assets" },
    };
    if ( !zone || !zone[0] )
        return "";
    char base[64];
    I_strncpyz(base, zone, sizeof(base));
    const char *name = base;
    bool localized = false, patch = false;
    if ( strlen(name) > 3 && name[2] == '_' && strncmp(name, "zo", 2) && strncmp(name, "co", 2) ) // "en_zombie_moon"
    {
        name += 3;
        localized = true;
    }
    const size_t len = strlen(name);
    if ( len > 6 && !strcmp(name + len - 6, "_patch") )
    {
        base[(name - base) + len - 6] = 0;
        patch = true;
    }
    const char *label = name;
    for ( const auto &m : kMaps )
        if ( !I_stricmp(name, m.zone) )
            label = m.label;
    // a DLC asset zone (db_registry.cpp): say what it brings
    const char *dlc = DB_GetDlcExtraZones();
    if ( dlc && dlc[0] && I_stristr(dlc, name) )
    {
        const char *what = !I_stricmp(name, "zombie_moon") ? "perks" : !I_stricmp(name, "zombie_pentagon") ? "teleporters" : "assets";
        return va("DLC assets: %s (%s%s)", label, what, localized ? ", text and sounds" : patch ? ", update" : "");
    }
    if ( localized )
        return va("%s (text and sounds)", label);
    if ( patch )
        return va("%s (update)", label);
    return label;
}

const char *BO1_MatchLoad_Status(int localClientNum)
{
    if ( !CoopZombies() )
        return "";
    const connstate_t cs = CL_GetLocalClientConnectionState(localClientNum);
    const int percent = static_cast<int>(BO1_MatchLoad_Progress(localClientNum, 0.0f) * 100.0f + 0.5f);
    // the zones: which file of how many, for the host (before its client connects) and a joiner (loading)
    {
        const char *zone = nullptr;
        int index = 0, files = 0;
        const float batch = DB_BO1_BatchFraction(&zone, &index, &files);
        if ( batch >= 0.0f && batch < 1.0f && zone && zone[0] && cs <= CA_LOADING )
            return va("Loading %s (%d of %d) - %d%%", ZoneLabel(zone), index, files, percent);
    }
    if ( cs == CA_DISCONNECTED || cs == CA_LOADING )
    {
        const float batch = DB_BO1_BatchFraction(nullptr, nullptr, nullptr);
        if ( cs == CA_DISCONNECTED && batch >= 1.0f )
            return va("Starting the level: compiling scripts, spawning - %d%%", percent);
        if ( cs == CA_LOADING )
            return va("Loading the level - %d%%", percent);
        return "";
    }
    switch ( cs )
    {
    case CA_CONNECTING:
    case CA_CHALLENGING:
        if ( com_sv_running && com_sv_running->current.enabled )
            return DB_BO1_BatchFraction(nullptr, nullptr, nullptr) >= 1.0f
                       ? va("Starting the level: scripts and entities - %d%%", percent)
                       : va("Joining your game - %d%%", percent);
        return "Connecting to the host...";
    case CA_CONNECTED:
    case CA_SENDINGSTATS:
        return va("Receiving the game state - %d%%", percent);
    case CA_PRIMED:
        return va("Receiving the first snapshot - %d%%", percent);
    case CA_ACTIVE:
        if ( s_client.waiting && s_client.expected > 1 )
            return va("Waiting for players: %d of %d loaded in - %d%%", s_client.ready, s_client.expected, percent);
        return "Starting the match...";
    default:
        return "";
    }
}

// BOZportable: the loading bar and the status line under it (every loading-screen path: the client's own, the
// render thread's while a +map host loads its level, and the connect menu, whose bar the map's image covers). The connect menu's bar when it was found (UI_SetLoadingScreenMaterial
// caches it), else a plain one in the same place on the screen. The status says what loads (bo1_matchload.cpp).
void BO1_MatchLoad_Draw(int localClientNum)
{
    rectDef_s r = {};
    const bool menuBar = false; // the connect menu's bar is 2 units tall: always the clearer one below
    {
        r = g_bo1ConnectLoadBar.rect;
        UI_DrawLoadBar(&scrPlaceFull, r.x, r.y, r.w, r.h, r.horzAlign, r.vertAlign, g_bo1ConnectLoadBar.color,
                       g_bo1ConnectLoadBar.material);
    }
    else
    {
        r.x = 170.0f;
        r.y = 428.0f;
        r.w = 300.0f;
        r.h = 6.0f;
        static const float kTrack[4] = { 0.0f, 0.0f, 0.0f, 0.6f };
        static const float kFill[4] = { 0.85f, 0.85f, 0.85f, 0.9f };
        UI_FillRect(&scrPlaceFull, r.x - 1.0f, r.y - 1.0f, r.w + 2.0f, r.h + 2.0f, 0, 0, kTrack);
        const float done = (float)UI_LoadBarProgress_FastFile();
        if ( done > 0.0f )
            UI_FillRect(&scrPlaceFull, r.x, r.y, r.w * (done > 1.0f ? 1.0f : done), r.h, 0, 0, kFill);
    }
    const char *status = BO1_MatchLoad_Status(localClientNum);
    if ( status && status[0] )
    {
        Font_s *font = UI_GetFontHandle(&scrPlaceFull, 0, 0.3f);
        const float width = (float)UI_TextWidth(status, 0, font, 0.3f);
        UI_DrawText(&scrPlaceFull, (char *)status, 0x7FFFFFFF, font, (640.0f - width) * 0.5f, r.y + r.h + 16.0f, 0, 0, 0.3f,
                    colorWhite, 3);
    }
    static int s_logged;
    if ( !s_logged++ )
        Com_Printf(16, "matchload: loading bar from %s (%.0f %.0f %.0f %.0f)\n", menuBar ? "the connect menu" : "the fallback",
                   r.x, r.y, r.w, r.h);
    static int s_lastLog;
    if ( NowMs() - s_lastLog > 2000 )
    {
        s_lastLog = NowMs();
        const char *zone = nullptr;
        int index = 0, files = 0;
        const float batch = DB_BO1_BatchFraction(&zone, &index, &files);
        Com_Printf(16, "matchload: state %d zombies %d batch %.3f (%s %d of %d) bar %.3f status '%s'\n",
                   (int)CL_GetLocalClientConnectionState(localClientNum), (int)CoopZombies(), batch, zone ? zone : "",
                   index, files, (float)UI_LoadBarProgress_FastFile(), status ? status : "");
    }
}
