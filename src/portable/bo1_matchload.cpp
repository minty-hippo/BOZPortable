// BOZportable: the loading screen through the whole start of a match (see bo1_matchload.h).
#include "bo1_matchload.h"
#include "bo1_diag.h"
#include <qcommon/common.h>
#include <win32/win_shared.h>
#include <client/client.h>
#include <server/sv_game.h>
#include <universal/q_shared.h>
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

float BO1_MatchLoad_Progress(int localClientNum, float zoneFraction)
{
    if ( !CoopZombies() )
        return zoneFraction;
    if ( zoneFraction < 0.0f )
        zoneFraction = 0.0f;
    if ( zoneFraction > 1.0f )
        zoneFraction = 1.0f;
    const connstate_t cs = CL_GetLocalClientConnectionState(localClientNum);
    float p = 0.0f;
    // steps: connecting 0 - 5%, the level's zones 5 - 75%, getting the game state and snapshots 75 - 82%, waiting for
    // the players 82 - 100%
    switch ( cs )
    {
    case CA_DISCONNECTED: // a +map host: the server loads the level before its own client connects
        p = 0.05f + 0.70f * zoneFraction;
        break;
    case CA_CONNECTING:
    case CA_CHALLENGING:
        p = 0.02f;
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

const char *BO1_MatchLoad_Status(int localClientNum)
{
    if ( !CoopZombies() )
        return "";
    switch ( CL_GetLocalClientConnectionState(localClientNum) )
    {
    case CA_CONNECTING:
    case CA_CHALLENGING:
        return "Connecting to the host...";
    case CA_CONNECTED:
    case CA_SENDINGSTATS:
        return "Joining the match...";
    case CA_LOADING:
        return "Loading the level...";
    case CA_PRIMED:
        return "Entering the match...";
    case CA_ACTIVE:
        if ( s_client.waiting && s_client.expected > 1 )
            return va("Waiting for players: %d of %d ready", s_client.ready, s_client.expected);
        return "Starting the match...";
    default:
        return "";
    }
}
