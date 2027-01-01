// BOZportable launcher: lobby networking and voice chat.
//
// The launchers talk to each other (LAN discovery, or a room code through the rendezvous server with NAT punching and
// relay fallback) and form a lobby: members, ready flags, voice. When the host starts, every launcher runs its game;
// the games talk through the launchers (a local UDP tunnel), so the same path that carries the lobby and voice
// carries the match, on LAN or online, and no game process needs to know about NAT.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace bo1l
{
namespace voice
{
enum class Mode
{
    Off,
    PushToTalk,
    OpenMic,
};
enum class Codec : uint8_t
{
    Opus = 1,
    MuLaw = 2,
};
bool Init();
void Shutdown();
void Configure(Mode mode, float volume, float threshold);
float MicLevel();
bool HasMic();
// reads the microphone; fills encoded 20 ms frames to send (when transmitting)
bool Capture(bool pttDown, std::vector<std::vector<uint8_t>> &out, Codec *codec, bool *transmitting);
void Play(int talker, Codec codec, const uint8_t *data, int len);
void DropTalker(int talker);
} // namespace voice

namespace net
{
enum class Phase
{
    Idle,       // not in a lobby
    Connecting, // looking up a room code / punching / waiting for the host's welcome
    Lobby,      // in the lobby
    Starting,   // host: its game is loading
    InGame,     // the match is running
    Failed,     // could not join (see error)
};

struct Member
{
    int id = 0;
    std::string name;
    bool ready = false;
    bool talking = false;
    bool muted = false; // muted by me
    bool host = false;
    bool you = false;
    int localPlayers = 1;
    int pingMs = -1;
    // the host's lobby has World at War's weapons on: this player's copy. 'o' the host's very weapons, 'c' converts
    // them when the match loads, 'n' no World at War, 'd' different weapons (another converter, or they differ), 'u' a
    // launcher without WaW sync; 0: the weapons are off
    char waw = 0;
};

// this launcher's World at War weapons, as the lobby compares them (mods/waw)
struct WawLocal
{
    int conv = 0;        // the converter version this build has (waw::kBuildVersion)
    int converted = 0;   // the version that converted the weapons here (0: not converted)
    std::string hash;    // their fingerprint (waw::ZoneHash), "" when not converted
    bool found = false;  // World at War is installed (the game can convert them)
    bool operator==(const WawLocal &o) const
    {
        return conv == o.conv && converted == o.converted && hash == o.hash && found == o.found;
    }
};

struct ChatLine
{
    int from = 0;       // member id (0 = host), -1 = a notice from the lobby (joins, leaves, removals)
    std::string name;
    std::string text;
    bool system = false;
    bool you = false;   // sent by us
    uint64_t at = 0;    // SDL_GetTicks when it arrived
};

struct LanHost
{
    std::string name, map, code, address; // address "ip:port"
    int players = 0, maxPlayers = 4;
};

struct View
{
    Phase phase = Phase::Idle;
    bool isHost = false;
    bool online = false;
    std::string code;      // room code (online) or "LAN"
    std::string localCode; // host: room code encoding local/campus IP:port
    std::string localAddr; // host: local/campus IP:port (e.g. 10.x.x.x:3080)
    std::string error;
    std::string map;       // map fastfile
    int bots = 0;
    int maxPlayers = 4;
    std::vector<Member> members;
    std::vector<LanHost> lan;
    std::string transport; // "direct", "relay", "LAN"
    std::string hostStatus; // host of an online lobby: whether friends can reach us (router port, address)
    bool hostWarn = false;  // ... and whether that is a problem
    bool locked = false;    // host: new players are turned away
    std::vector<ChatLine> chat;
    bool micTalking = false;
    float micLevel = 0;
    bool hasMic = false;
    int totalPlayers = 0;
    bool waw = false;      // the match has World at War's weapons (the host turned them on and has them converted)
    std::string wawHash;   // ... the host's fingerprint
    std::string wawNote;   // host: why its WaW setting isn't in effect; client: what it means for us
    int wawBlocking = 0;   // host: members who can't play with them (Start waits)
};

// the game to run, handed to the UI when the match starts (host: as soon as Start is pressed; clients: once the
// host's game is up)
struct StartOrder
{
    bool host = false;
    std::string map;
    int bots = 0;
    int totalPlayers = 1;
    int gamePort = 0;  // host: the port its game listens on (127.0.0.1)
    int proxyPort = 0; // client: connect the game to 127.0.0.1:proxyPort (local player 1)
    int proxyPorts[4] = {}; // client: one tunnel port per local player (splitscreen players 2..4 connect to theirs)
    int voicePort = 0; // the game reports push-to-talk here
    bool waw = false;      // World at War's weapons in this match (every game checks its own against wawHash)
    std::string wawHash;
};

void Init();
void Shutdown();
void LogLine(const char *line);

void SetIdentity(const std::string &name, int localPlayers);
void SetBroker(const std::string &hostPort); // "host:port" or empty
bool HasBroker();
void SetVoice(voice::Mode mode, float volume, float threshold);
void SetPushToTalk(bool down); // from the launcher's own input (lobby)

void HostLobby(bool online, const std::string &map, int bots);
void JoinByCode(const std::string &code);
void JoinLan(const std::string &address);
void Leave();
void ScanLan();

void SetReady(bool ready);
void SetMap(const std::string &map); // host
void SetBots(int bots);              // host
void SetMaxPlayers(int maxPlayers);  // host: 4 or 8
void SetMuted(int memberId, bool muted);
void SendChat(const std::string &text);
void Kick(int memberId, bool block); // host: remove a member (block: for the rest of this lobby)
void SetLocked(bool locked);         // host: turn new players away
void StartMatch();                   // host
// our World at War weapons (every frame is fine: sent on a change) and, host, whether the lobby has them on
void SetWaw(bool hostOn, const WawLocal &local);
void GameExited();                   // our game process has ended

View GetView();
bool TakeStartOrder(StartOrder *out);
} // namespace net
} // namespace bo1l
