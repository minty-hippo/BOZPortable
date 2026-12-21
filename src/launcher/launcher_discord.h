// BOZportable launcher: Discord Rich Presence and lobby invites.
//
// Talks to the Discord desktop app over its local IPC socket (no SDK). While you are in an online lobby, your Discord
// status shows the map and the player count, and Discord offers "Invite to join" / "Ask to join" for it; the invite
// carries the room code. Accepting one in Discord starts the game (or tells the running launcher) and joins the lobby.
// Needs a Discord application ID (BO1_DISCORD_APP_ID at build time, or "_discordappid" in the launcher's settings).
#pragma once

#include <string>

namespace bo1l
{
namespace discord
{
struct Presence
{
    bool inLobby = false;    // in a lobby (online or LAN)
    bool inGame = false;     // the match is running
    bool canInvite = false;  // an online lobby with room for more: Discord may offer invites
    bool isHost = false;
    std::string mapLabel;    // "Kino der Toten"
    std::string code;        // the room code (the invite's secret)
    int players = 0;
    int maxPlayers = 4;
};

void Init(const std::string &appId, const std::string &exePath); // empty appId: off
void Shutdown();
bool Enabled();
bool Connected();          // the Discord app answered
void SetPresence(const Presence &p);
bool TakeJoin(std::string *code);  // an invite was accepted in Discord: the room code to join
} // namespace discord
} // namespace bo1l
