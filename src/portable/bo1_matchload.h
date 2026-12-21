// BOZportable: the loading screen through the whole start of a match.
//
// Retail showed the map's loading screen only while the client loaded its zones; after that a co-op match sat on a
// black screen while the host waited for the other players (bo1_lobbyplayers) and they loaded in. Now the loading
// screen stays up until the match starts, on the host and on every joiner, and the original loading bar follows the
// steps: connecting, loading the level, waiting for the other players to load, starting.
//
// The host's level start reports the lobby wait (BO1_MatchLoad_ServerUpdate, from getnumexpectedplayers); it goes to
// every client as the reliable command "bo1_lobby <ready> <expected> <waiting>", applied as it arrives
// (CL_ParseCommandString), not when cgame catches up with it.
#pragma once

// server: the level start's player wait. ready = players in the game, expected = players it waits for.
void BO1_MatchLoad_ServerUpdate(int ready, int expected, bool waiting);

// client: a "bo1_lobby" command arrived (args after the command name)
void BO1_MatchLoad_ClientCommand(const char *args);

// client: forget the wait (disconnect, new map)
void BO1_MatchLoad_Reset();

// client: true while an active client should keep showing the loading screen
bool BO1_MatchLoad_Holding(int localClientNum);

// client: 0..1 for the loading bar, and the status line under it ("" for the stock text)
float BO1_MatchLoad_Progress(int localClientNum, float zoneFraction);
const char *BO1_MatchLoad_Status(int localClientNum);

// client: draw the loading bar (the connect menu's, else a plain one) and the status line under it
void BO1_MatchLoad_Draw(int localClientNum);
