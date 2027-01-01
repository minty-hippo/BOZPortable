// BOZportable launcher: lobby networking (see launcher_net.h).
//
// Wire format (UDP): "\xFF\xFF\xFF\xFF" "BZL" + one type byte + payload.
//   D / d      LAN discovery and its reply ("name|map|players|max|code")
//   P / p      NAT punch and its ack
//   J          join ("version|name|localPlayers")          W welcome (member id)   F refused ("reason")
//   S          lobby state from the host ("phase|map|bots|members"; member = "id,name,ready,lp,ping,talking,host")
//   R          ready flag (1 byte)                          K / k keepalive and its echo (ping)
//   L          leave                                        C lobby closed by the host
//   T          chat: client -> host "text"; host -> everyone "member id|name|text" (id -1: a notice from the lobby)
//   X          host -> client: you were removed from the lobby
//   G          game traffic tunnelled between a client's game and the host's game: [local player 0..3][packet]
//              (each local player of a client has its own tunnel, so the host's game sees them as separate clients)
//   V          voice from a client to the host ([codec][data]); v voice from the host ([talker][codec][data])
// Room codes use the rendezvous server (rendezvous.py): "\xFF\xFF\xFF\xFFBO1Z" REG / UNREG / FIND / PEER / NOROOM,
// and its relay ("...BO1ZRLY\0" + IPv4 + port + payload) when a direct path cannot be punched. REG and FIND carry
// the sender's LAN addresses, and PEER passes them on, so players behind the same router reach each other directly.
#include "launcher_net.h"
#include "launcher_nat.h"

#include <portable/net_compat.h>
#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <random>
#include <sstream>
#include <thread>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/select.h>
#include <unistd.h>
#define closesocket close
typedef int SOCKET;
#define INVALID_SOCKET (-1)
#endif

namespace bo1l::net
{
namespace
{
constexpr char kMagic[] = "\xFF\xFF\xFF\xFF" "BZL";
constexpr int kMagicLen = 7;
constexpr char kBrokerMagic[] = "\xFF\xFF\xFF\xFF" "BO1Z";
constexpr int kBrokerMagicLen = 8;
constexpr char kRelayPrefix[] = "\xFF\xFF\xFF\xFF" "BO1ZRLY\0";
constexpr int kRelayPrefixLen = 12;
constexpr int kRelayHeaderLen = 18;
constexpr int kLobbyPortFirst = 3080, kLobbyPortLast = 3083;
constexpr int kVersion = 3; // 2: per-player game tunnels; 3: join keys, chat, kicks
constexpr int kTimeoutMs = 9000;

// ---- shared with the UI thread (g_mx)
std::mutex g_mx;
std::deque<std::function<void()>> g_cmds;
View g_view;
std::deque<StartOrder> g_orders;

std::thread g_thread;
std::atomic<bool> g_quit;

// ---- net thread
SOCKET g_sock = INVALID_SOCKET;     // lobby socket
bool g_sockIsHost = false;
SOCKET g_ctl = INVALID_SOCKET;      // 127.0.0.1: push-to-talk reports from our game
SOCKET g_probe = INVALID_SOCKET;    // host: asks its own game for getinfo
SOCKET g_proxy[4] = { INVALID_SOCKET, INVALID_SOCKET, INVALID_SOCKET, INVALID_SOCKET }; // client: our game's local
                                    // players connect here (one tunnel each)
sockaddr_in g_proxyGame[4]{};       // client: where our game talks from, per local player
bool g_proxyGameKnown[4] = {};
int g_ctlPort = 0;

sockaddr_in g_broker{};
bool g_hasBroker = false;
std::string g_brokerText;

std::string g_name = "Player";
int g_localPlayers = 1;
voice::Mode g_voiceMode = voice::Mode::PushToTalk;
float g_voiceVolume = 1.0f, g_voiceThreshold = 0.3f;
bool g_uiPtt = false;
bool g_gamePtt = false;
Uint64 g_gamePttAt = 0;
bool g_voiceOn = false;
bool g_micTalking = false;

Phase g_phase = Phase::Idle;
bool g_isHost = false;
bool g_online = false;
std::string g_code;
std::string g_error;
std::string g_map = "zombie_theater";
int g_bots = 0;
int g_maxPlayers = 4; // the match size (4 retail, 8 with the 8-player option): the host's, sent in the state
int g_myId = 0;
bool g_ready = false;

// World at War's weapons (the waw mod): each launcher reports its converted copy, the host compares them with its own
WawLocal g_wawLocal;          // ours
bool g_wawWanted = false;     // host: the lobby's setting
bool g_hostWaw = false;       // client: the host's lobby has them on ...
std::string g_hostWawHash;    // ... with these weapons
int g_hostWawConv = 0;        // ... made by this converter
std::map<int, bool> g_muted;

struct Peer
{
    sockaddr_in addr{};
    bool relayed = false;
    bool punched = false;
    Uint64 lastRecv = 0;
    int id = 0;
    std::string token; // the join's token: the same player reaching us on another path (LAN / public / relay)
    std::deque<Uint64> chatTimes;  // host: when this member last chatted (flood limit)
    Uint64 voiceWindow = 0;        // host: voice packets in the current second (flood limit)
    int voicePackets = 0;
    std::string name;
    bool ready = false;
    int localPlayers = 1;
    int pingMs = -1;
    Uint64 talkingUntil = 0;
    SOCKET gameSock[4] = { INVALID_SOCKET, INVALID_SOCKET, INVALID_SOCKET, INVALID_SOCKET }; // host: tunnel sockets
                                      // towards our game, one per local player of this member
    std::vector<sockaddr_in> candidates; // client: other addresses the host may answer from (its LAN addresses)
    WawLocal waw;                        // host: the member's World at War weapons (conv 0: its launcher doesn't say)
};

void CloseGameSocks(Peer &p);
std::vector<Peer> g_peers;           // host: members; client: [0] = host
struct RemoteMember                  // client: members as the host reports them
{
    Member m;
};
std::vector<Member> g_remoteMembers;
std::string g_hostPhase = "lobby";

// host game
int g_gamePort = 0;
Uint64 g_startAt = 0;
bool g_gameUp = false;
Uint64 g_nextProbe = 0;
// client game
bool g_clientGameRunning = false;

void Queue(std::function<void()> fn); // runs fn on the network thread

// security and chat
uint32_t g_joinKey = 0;               // host: the key in our room code; client: the key from the code we were given
bool g_locked = false;                // host: no new players
std::vector<std::string> g_bannedTokens;
std::vector<sockaddr_in> g_bannedAddrs;
std::map<uint64_t, std::pair<Uint64, int>> g_joinRate; // host: join attempts per source address (window start, count)
std::vector<ChatLine> g_chat;

// online hosting without a server (launcher_nat.h): the room code is our public address
bool g_addrMode = false;              // host / client: the code is an address code (no rendezvous server)
std::vector<sockaddr_in> g_stunServers;
uint8_t g_stunTx[12] = {};
sockaddr_in g_stunMapped{};
bool g_stunHave = false;
Uint64 g_nextStun = 0, g_codeSince = 0;
std::string g_hostStatus;             // what the host should know about being reachable
bool g_hostWarn = false;
Uint64 g_nextLanProbe = 0;

// room codes
std::string g_joinToken; // client: identifies this join on every path it is sent on
Uint64 g_nextFind = 0;
int g_findTries = 0;
int g_noRoom = 0;

// timers
Uint64 g_nextKeepalive = 0, g_nextState = 0, g_nextReg = 0, g_joinDeadline = 0, g_nextJoinSend = 0;
int g_punchLeft = 0;
Uint64 g_nextPunch = 0;
Uint64 g_punchStart = 0;
std::atomic<bool> g_brokerSet{ false };
std::vector<LanHost> g_lan;
std::map<std::string, Uint64> g_lanSeen;

void Log(const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    LogLine(buf);
}

std::string AddrText(const sockaddr_in &a)
{
    char ip[INET_ADDRSTRLEN] = {};
    inet_ntop(AF_INET, &a.sin_addr, ip, sizeof(ip));
    return std::string(ip) + ":" + std::to_string(ntohs(a.sin_port));
}

bool SameAddr(const sockaddr_in &a, const sockaddr_in &b)
{
    return a.sin_addr.s_addr == b.sin_addr.s_addr && a.sin_port == b.sin_port;
}

bool ParseAddr(const std::string &text, int defPort, sockaddr_in *out)
{
    std::string host = text;
    int port = defPort;
    const size_t colon = text.rfind(':');
    if (colon != std::string::npos)
    {
        host = text.substr(0, colon);
        port = atoi(text.c_str() + colon + 1);
    }
    if (host.empty() || port <= 0 || port > 65535)
        return false;
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    addrinfo *res = nullptr;
    if (getaddrinfo(host.c_str(), nullptr, &hints, &res) != 0 || !res)
        return false;
    *out = *reinterpret_cast<sockaddr_in *>(res->ai_addr);
    out->sin_port = htons((uint16_t)port);
    freeaddrinfo(res);
    return true;
}

void SetNonBlocking(SOCKET s)
{
#if defined(_WIN32)
    u_long on = 1;
    ioctlsocket(s, FIONBIO, &on);
#else
    fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);
#endif
}

SOCKET OpenUdp(uint32_t ipHostOrder, int port, bool broadcast)
{
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET)
        return s;
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(ipHostOrder);
    a.sin_port = htons((uint16_t)port);
    if (bind(s, reinterpret_cast<sockaddr *>(&a), sizeof(a)) != 0)
    {
        closesocket(s);
        return INVALID_SOCKET;
    }
    if (broadcast)
    {
        int on = 1;
        setsockopt(s, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char *>(&on), sizeof(on));
    }
    int buf = 512 * 1024;
    setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char *>(&buf), sizeof(buf));
    setsockopt(s, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char *>(&buf), sizeof(buf));
    SetNonBlocking(s);
    return s;
}

int LocalPort(SOCKET s)
{
    sockaddr_in a{};
    socklen_t_compat len = sizeof(a);
    getsockname(s, reinterpret_cast<sockaddr *>(&a), &len);
    return ntohs(a.sin_port);
}

void CloseSock(SOCKET &s)
{
    if (s != INVALID_SOCKET)
        closesocket(s);
    s = INVALID_SOCKET;
}

void SendTo(SOCKET s, const sockaddr_in &to, const void *data, size_t len)
{
    if (s != INVALID_SOCKET)
        sendto(s, reinterpret_cast<const char *>(data), (int)len, 0, reinterpret_cast<const sockaddr *>(&to), sizeof(to));
}

// a lobby message to a peer, direct or through the relay
void SendMsg(Peer &p, char type, const void *payload, size_t len)
{
    std::string pkt(kMagic, kMagicLen);
    pkt += type;
    pkt.append(reinterpret_cast<const char *>(payload), len);
    if (p.relayed && g_hasBroker)
    {
        std::string r(kRelayPrefix, kRelayPrefixLen);
        r.append(reinterpret_cast<const char *>(&p.addr.sin_addr.s_addr), 4);
        r.append(reinterpret_cast<const char *>(&p.addr.sin_port), 2);
        r += pkt;
        SendTo(g_sock, g_broker, r.data(), r.size());
    }
    else
        SendTo(g_sock, p.addr, pkt.data(), pkt.size());
}

void SendText(Peer &p, char type, const std::string &text)
{
    SendMsg(p, type, text.data(), text.size());
}

void SendRawMsg(const sockaddr_in &to, char type, const std::string &text)
{
    std::string pkt(kMagic, kMagicLen);
    pkt += type;
    pkt += text;
    SendTo(g_sock, to, pkt.data(), pkt.size());
}

void SendBroker(const std::string &text)
{
    if (!g_hasBroker)
        return;
    std::string pkt(kBrokerMagic, kBrokerMagicLen);
    pkt += text;
    SendTo(g_sock, g_broker, pkt.data(), pkt.size());
}

std::string Clean(const std::string &s)
{
    std::string o;
    for (char c : s)
        if (c != '|' && c != ',' && c != ';' && (unsigned char)c >= 32)
            o += c;
    return o.substr(0, 24);
}

// chat text: printable, one line, at most 120 bytes
std::string CleanChat(const std::string &s)
{
    std::string o;
    for (char c : s)
        if ((unsigned char)c >= 32 && c != 127)
            o += c;
    while (!o.empty() && o.back() == ' ')
        o.pop_back();
    return o.substr(0, 120);
}

void AddChat(int from, const std::string &name, const std::string &text)
{
    ChatLine l;
    l.from = from;
    l.name = name;
    l.text = text;
    l.system = from < 0;
    l.at = SDL_GetTicks();
    g_chat.push_back(l);
    if (g_chat.size() > 60)
        g_chat.erase(g_chat.begin());
}

uint64_t AddrKey(const sockaddr_in &a)
{
    return ((uint64_t)a.sin_addr.s_addr << 16) | a.sin_port;
}

std::vector<std::string> Split(const std::string &s, char sep)
{
    std::vector<std::string> out;
    std::string cur;
    for (char c : s)
        if (c == sep)
            out.push_back(cur), cur.clear();
        else
            cur += c;
    out.push_back(cur);
    return out;
}

void CloseGameSocks(Peer &p)
{
    for (SOCKET &s : p.gameSock)
        CloseSock(s);
}

void CloseProxies()
{
    for (int i = 0; i < 4; ++i)
    {
        CloseSock(g_proxy[i]);
        g_proxyGameKnown[i] = false;
    }
}

// this machine's IPv4 LAN addresses (the route a UDP socket would take to the internet, plus the host name's)
std::vector<std::string> LocalAddresses()
{
    std::vector<std::string> out;
    auto add = [&](const in_addr &a) {
        const uint32_t h = ntohl(a.s_addr);
        if (!h || (h >> 24) == 127 || (h >> 16) == 0xA9FE) // none, loopback, link-local
            return;
        char ip[INET_ADDRSTRLEN] = {};
        inet_ntop(AF_INET, &a, ip, sizeof(ip));
        if (std::find(out.begin(), out.end(), ip) == out.end())
            out.push_back(ip);
    };
    // the interface a packet to a public address would leave from (no traffic is sent: UDP connect only picks it)
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s != INVALID_SOCKET)
    {
        sockaddr_in pub{};
        pub.sin_family = AF_INET;
        pub.sin_port = htons(53);
        inet_pton(AF_INET, "8.8.8.8", &pub.sin_addr);
        if (connect(s, reinterpret_cast<sockaddr *>(&pub), sizeof(pub)) == 0)
        {
            sockaddr_in me{};
            socklen_t_compat len = sizeof(me);
            if (getsockname(s, reinterpret_cast<sockaddr *>(&me), &len) == 0)
                add(me.sin_addr);
        }
        closesocket(s);
    }
    char host[256] = {};
    if (gethostname(host, sizeof(host)) == 0)
    {
        addrinfo hints{};
        hints.ai_family = AF_INET;
        addrinfo *res = nullptr;
        if (getaddrinfo(host, nullptr, &hints, &res) == 0)
        {
            for (addrinfo *r = res; r && out.size() < 4; r = r->ai_next)
                add(reinterpret_cast<sockaddr_in *>(r->ai_addr)->sin_addr);
            freeaddrinfo(res);
        }
    }
    return out;
}

// "ip:port,ip:port" of this machine's LAN addresses with the lobby socket's port
std::string LocalCandidates()
{
    std::string t;
    const int port = LocalPort(g_sock);
    for (const std::string &ip : LocalAddresses())
        t += (t.empty() ? "" : ",") + ip + ":" + std::to_string(port);
    return t;
}

std::vector<sockaddr_in> ParseCandidates(const std::string &text)
{
    std::vector<sockaddr_in> out;
    for (const std::string &c : Split(text, ','))
    {
        const size_t colon = c.rfind(':');
        if (colon == std::string::npos)
            continue;
        sockaddr_in a{};
        a.sin_family = AF_INET;
        if (inet_pton(AF_INET, c.substr(0, colon).c_str(), &a.sin_addr) != 1)
            continue;
        const int port = atoi(c.c_str() + colon + 1);
        if (port <= 0 || port > 65535)
            continue;
        a.sin_port = htons((uint16_t)port);
        out.push_back(a);
    }
    return out;
}

std::string GenerateCode()
{
    static constexpr char kAlphabet[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
    std::random_device rd;
    std::mt19937 gen(rd());
    std::uniform_int_distribution<size_t> dist(0, sizeof(kAlphabet) - 2);
    std::string code;
    for (int i = 0; i < 6; ++i)
        code += kAlphabet[dist(gen)];
    return code;
}

int TotalPlayers()
{
    int n = g_localPlayers;
    for (const Peer &p : g_peers)
        n += p.localPlayers;
    return n;
}

Peer *PeerByAddr(const sockaddr_in &a)
{
    for (Peer &p : g_peers)
        if (SameAddr(p.addr, a))
            return &p;
    return nullptr;
}

Peer *PeerById(int id)
{
    for (Peer &p : g_peers)
        if (p.id == id)
            return &p;
    return nullptr;
}

bool EnsureSocket(bool host)
{
    if (g_sock != INVALID_SOCKET && g_sockIsHost == host)
        return true;
    CloseSock(g_sock);
    if (host)
        for (int port = kLobbyPortFirst; port <= kLobbyPortLast && g_sock == INVALID_SOCKET; ++port)
            g_sock = OpenUdp(INADDR_ANY, port, true);
    if (g_sock == INVALID_SOCKET)
        g_sock = OpenUdp(INADDR_ANY, 0, true);
    g_sockIsHost = host;
    if (g_sock != INVALID_SOCKET)
        Log("lobby: socket on port %d%s", LocalPort(g_sock), host ? " (host)" : "");
    return g_sock != INVALID_SOCKET;
}

void ResetLobby()
{
    if (g_isHost && g_online && !g_code.empty() && !g_addrMode)
        SendBroker("UNREG|" + g_code); // the room code stops working at once (not after the server's 45 s)
    if (g_isHost && g_online)
        nat::StopMapping(); // the router forward goes with the lobby
    g_addrMode = false;
    g_locked = false;
    g_bannedTokens.clear();
    g_bannedAddrs.clear();
    g_joinRate.clear();
    g_chat.clear();
    g_stunHave = false;
    g_hostStatus.clear();
    g_hostWarn = false;
    for (Peer &p : g_peers)
    {
        CloseGameSocks(p);
        voice::DropTalker(p.id);
    }
    g_peers.clear();
    g_remoteMembers.clear();
    CloseProxies();
    CloseSock(g_probe);
    g_findTries = 0;
    g_noRoom = 0;
    g_phase = Phase::Idle;
    g_isHost = false;
    g_online = false;
    g_code.clear();
    g_myId = 0;
    g_ready = false;
    g_gameUp = false;
    g_gamePort = 0;
    g_clientGameRunning = false;
    g_hostPhase = "lobby";
    g_punchLeft = 0;
    g_punchStart = 0;
    if (g_voiceOn)
    {
        voice::Shutdown();
        g_voiceOn = false;
    }
}

void EnterLobbyVoice()
{
    if (!g_voiceOn)
    {
        g_voiceOn = voice::Init();
        voice::Configure(g_voiceMode, g_voiceVolume, g_voiceThreshold);
    }
}

// ---- host
// host: whether its own weapons can be the lobby's (converted by this converter)
bool HostWawReady()
{
    return g_wawLocal.conv > 0 && g_wawLocal.converted == g_wawLocal.conv && !g_wawLocal.hash.empty();
}
bool WawOn()
{
    return g_wawWanted && HostWawReady();
}
// a member's copy against the lobby's (see Member::waw)
char WawStatus(const WawLocal &w, int conv, const std::string &hash)
{
    if (w.conv == 0)
        return 'u';
    if (w.conv != conv)
        return 'd';
    if (!w.hash.empty() && w.hash == hash)
        return 'o';
    if (!w.hash.empty() && w.converted == w.conv)
        return 'd'; // up to date, and still not the host's: converting again would make the same
    return w.found ? 'c' : 'n';
}
bool WawCanPlay(char st)
{
    return st == 'o' || st == 'c';
}
std::string WawText(const WawLocal &w)
{
    return std::to_string(w.conv) + "|" + std::to_string(w.converted) + "|" + w.hash + "|" + (w.found ? "1" : "0");
}

std::string StateText()
{
    std::string phase = g_phase == Phase::Starting ? "starting" : g_phase == Phase::InGame ? "ingame" : "lobby";
    std::string t = phase + "|" + g_map + "|" + std::to_string(g_bots) + "|";
    const Uint64 now = SDL_GetTicks();
    const bool waw = WawOn();
    t += "0," + Clean(g_name) + ",1," + std::to_string(g_localPlayers) + ",0," + (g_micTalking ? "1" : "0") + ",1," +
         (waw ? "o" : "-") + ";";
    for (const Peer &p : g_peers)
        t += std::to_string(p.id) + "," + Clean(p.name) + "," + (p.ready ? "1" : "0") + "," +
             std::to_string(p.localPlayers) + "," + std::to_string(p.pingMs) + "," + (now < p.talkingUntil ? "1" : "0") +
             ",0," + (waw ? std::string(1, WawStatus(p.waw, g_wawLocal.conv, g_wawLocal.hash)) : "-") + ";";
    // fields older launchers ignore: the match size; World at War's weapons ("1,<fingerprint>,<converter>" or "0")
    return t + "|" + std::to_string(g_maxPlayers) + "|" +
           (waw ? "1," + g_wawLocal.hash + "," + std::to_string(g_wawLocal.conv) : std::string("0"));
}

void BroadcastState()
{
    const std::string s = StateText();
    for (Peer &p : g_peers)
        SendText(p, 'S', s);
}

// host: a line in everyone's chat (joins, leaves, removals) and ours
void Notice(const std::string &text)
{
    AddChat(-1, "", text);
    for (Peer &p : g_peers)
        SendText(p, 'T', "-1||" + text);
}

void HostChat(Peer *from, const std::string &raw)
{
    const std::string text = CleanChat(raw);
    if (text.empty())
        return;
    const int id = from ? from->id : 0;
    const std::string name = from ? from->name : Clean(g_name);
    AddChat(id, name, text);
    const std::string line = std::to_string(id) + "|" + name + "|" + text;
    for (Peer &p : g_peers)
        SendText(p, 'T', line);
}


// Lobby names are unique: two players with the same profile name became one player to the game (the second one's
// connection took the first one's place), and the match never started. A repeated name gets " 2", " 3", ...
static std::string UniqueLobbyName(const std::string &wanted, int selfId)
{
    const std::string base = wanted.empty() ? "Player" : wanted;
    for (int n = 1;; ++n)
    {
        const std::string candidate = n == 1 ? base : base + " " + std::to_string(n);
        bool taken = Clean(g_name) == candidate;
        for (const Peer &other : g_peers)
            if (other.id != selfId && other.name == candidate)
                taken = true;
        if (!taken)
            return candidate;
    }
}

bool PrivateIp(uint32_t ipNet);

void HostHandle(const sockaddr_in &from, bool viaRelay, char type, const uint8_t *d, int n)
{
    const std::string text(reinterpret_cast<const char *>(d), (size_t)n);
    Peer *p = PeerByAddr(from);
    if (p)
    {
        p->lastRecv = SDL_GetTicks();
        if (viaRelay)
            p->relayed = true;
        else
            p->punched = true, p->relayed = false;
    }
    switch (type)
    {
    case 'D':
        // LAN discovery: only someone on our network gets an answer (it carries the room code)
        if (!PrivateIp(from.sin_addr.s_addr) || viaRelay)
            break;
        SendRawMsg(from, 'd', Clean(g_name) + "|" + g_map + "|" + std::to_string(TotalPlayers()) + "|4|" +
                                  (g_online ? g_code : "LAN"));
        break;
    case 'P':
    {
        Peer tmp;
        tmp.addr = from;
        tmp.relayed = viaRelay;
        SendText(tmp, 'p', "");
        break;
    }
    case 'J':
    {
        const auto f = Split(text, '|');
        const int lp = f.size() > 2 ? std::clamp(atoi(f[2].c_str()), 1, 4) : 1;
        Peer tmp;
        tmp.addr = from;
        tmp.relayed = viaRelay;
        if (f.empty() || atoi(f[0].c_str()) != kVersion)
        {
            SendText(tmp, 'F', "The host runs a different launcher version.");
            break;
        }
        if (!p)
        {
            // flood limit: a joining launcher sends a few joins a second while it connects; more than that from one
            // address is not a launcher
            auto &rate = g_joinRate[AddrKey(from)];
            const Uint64 now = SDL_GetTicks();
            if (now - rate.first > 5000)
                rate = { now, 0 };
            if (++rate.second > 25)
                break;
            const std::string token = f.size() > 3 ? f[3] : "";
            bool banned = !token.empty() && std::find(g_bannedTokens.begin(), g_bannedTokens.end(), token) != g_bannedTokens.end();
            for (const sockaddr_in &b : g_bannedAddrs)
                banned |= b.sin_addr.s_addr == from.sin_addr.s_addr;
            if (banned)
            {
                SendText(tmp, 'F', "The host has removed you from this lobby.");
                break;
            }
            // an online lobby without a rendezvous server: only someone given the whole room code knows the key
            if (g_addrMode && (f.size() < 5 || (uint32_t)strtoul(f[4].c_str(), nullptr, 10) != g_joinKey))
            {
                SendText(tmp, 'F', "Wrong room code.");
                break;
            }
            if (g_locked && !std::any_of(g_peers.begin(), g_peers.end(), [&](const Peer &q) { return q.token == token; }))
            {
                SendText(tmp, 'F', "The host is not letting new players in.");
                break;
            }
        }
        if (!p && f.size() > 3 && !f[3].empty())
        {
            // the same join on another path (its LAN address, its public one, the relay): one member, and the path
            // that worked first stays unless it has gone quiet
            for (Peer &q : g_peers)
                if (q.token == f[3])
                {
                    if (SDL_GetTicks() - q.lastRecv > 1500)
                    {
                        Log("lobby: %s now reached at %s%s", q.name.c_str(), AddrText(from).c_str(), viaRelay ? " (relay)" : "");
                        q.addr = from;
                        q.relayed = viaRelay;
                        q.lastRecv = SDL_GetTicks();
                        p = &q;
                    }
                    else
                        return;
                }
        }
        if (!p)
        {
            if (g_phase != Phase::Lobby)
            {
                SendText(tmp, 'F', "The match has already started.");
                break;
            }
            if (TotalPlayers() + lp > g_maxPlayers)
            {
                SendText(tmp, 'F', "The lobby is full.");
                break;
            }
            int id = 1;
            while (PeerById(id))
                ++id;
            Peer np;
            np.addr = from;
            np.relayed = viaRelay;
            np.id = id;
            np.token = f.size() > 3 ? f[3] : "";
            np.lastRecv = SDL_GetTicks();
            g_peers.push_back(np);
            p = &g_peers.back();
            Log("lobby: %s joined from %s%s", f.size() > 1 ? f[1].c_str() : "?", AddrText(from).c_str(),
                viaRelay ? " (relay)" : "");
            p->name = UniqueLobbyName(f.size() > 1 ? Clean(f[1]) : "Player", p->id);
            Notice(p->name + " joined");
        }
        p->name = UniqueLobbyName(f.size() > 1 && !Clean(f[1]).empty() ? Clean(f[1]) : "Player", p->id);
        p->localPlayers = lp;
        SendText(*p, 'W', std::to_string(p->id));
        g_bots = std::min(g_bots, std::max(0, g_maxPlayers - TotalPlayers()));
        BroadcastState();
        break;
    }
    default:
        if (!p)
            break;
        switch (type)
        {
        case 'R':
            p->ready = n > 0 && d[0];
            BroadcastState();
            break;
        case 'M':
        {
            // the member's World at War weapons: converter|converted by|fingerprint|World at War installed
            const auto f = Split(text, '|');
            if (f.size() < 4)
                break;
            p->waw.conv = atoi(f[0].c_str());
            p->waw.converted = atoi(f[1].c_str());
            p->waw.hash = Clean(f[2]).substr(0, 32);
            p->waw.found = f[3] == "1";
            BroadcastState();
            break;
        }
        case 'K':
            SendMsg(*p, 'k', d, (size_t)n);
            if (n >= 8)
            {
                uint32_t ping = 0;
                memcpy(&ping, d + 4, 4);
                p->pingMs = (int)ping;
            }
            break;
        case 'T':
        {
            // flood limit: 4 lines per 5 seconds
            const Uint64 now = SDL_GetTicks();
            while (!p->chatTimes.empty() && now - p->chatTimes.front() > 5000)
                p->chatTimes.pop_front();
            if (p->chatTimes.size() >= 4)
                break;
            p->chatTimes.push_back(now);
            HostChat(p, std::string(reinterpret_cast<const char *>(d), (size_t)n));
            break;
        }
        case 'L':
        {
            Log("lobby: %s left", p->name.c_str());
            Notice(p->name + " left");
            CloseGameSocks(*p);
            voice::DropTalker(p->id);
            const int id = p->id;
            g_peers.erase(std::remove_if(g_peers.begin(), g_peers.end(), [id](const Peer &q) { return q.id == id; }),
                          g_peers.end());
            BroadcastState();
            break;
        }
        case 'G':
            // [local player][packet]: each local player of the member reaches our game from its own socket
            if (g_gamePort && n > 1 && d[0] < 4)
            {
                SOCKET &gs = p->gameSock[d[0]];
                if (gs == INVALID_SOCKET)
                {
                    gs = OpenUdp(INADDR_LOOPBACK, 0, false);
                    Log("lobby: %s's player %d is in the match (tunnel port %d)", p->name.c_str(), d[0] + 1,
                        gs != INVALID_SOCKET ? LocalPort(gs) : 0);
                }
                sockaddr_in game{};
                game.sin_family = AF_INET;
                game.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
                game.sin_port = htons((uint16_t)g_gamePort);
                SendTo(gs, game, d + 1, (size_t)(n - 1));
            }
            break;
        case 'V':
        {
            // flood limit: Opus sends 50 packets a second; more than 100 is not a launcher
            const Uint64 now = SDL_GetTicks();
            if (now - p->voiceWindow > 1000)
            {
                p->voiceWindow = now;
                p->voicePackets = 0;
            }
            if (++p->voicePackets > 100)
                break;
        }
            if (n > 1)
            {
                p->talkingUntil = SDL_GetTicks() + 300;
                if (!g_muted[p->id] && g_voiceOn)
                    voice::Play(p->id, (voice::Codec)d[0], d + 1, n - 1);
                // forward to the other members: [talker][codec][data]
                std::string fwd(1, (char)p->id);
                fwd.append(reinterpret_cast<const char *>(d), (size_t)n);
                for (Peer &o : g_peers)
                    if (o.id != p->id)
                        SendMsg(o, 'v', fwd.data(), fwd.size());
            }
            break;
        }
        break;
    }
}

// ---- client
void ClientHandle(const sockaddr_in &from, bool viaRelay, char type, const uint8_t *d, int n)
{
    const std::string text(reinterpret_cast<const char *>(d), (size_t)n);
    if (type == 'd')
    {
        const auto f = Split(text, '|');
        if (f.size() >= 5)
        {
            LanHost h;
            h.name = f[0];
            h.map = f[1];
            h.players = atoi(f[2].c_str());
            h.maxPlayers = atoi(f[3].c_str());
            h.code = f[4];
            h.address = AddrText(from);
            if (g_phase == Phase::Connecting && g_online && !g_peers.empty() &&
                nat::NormalizeCode(h.code) == nat::NormalizeCode(g_code) && !SameAddr(g_peers[0].addr, from))
            {
                Log("lobby: the host is on our network (%s)", h.address.c_str());
                g_peers[0].addr = from;
                g_peers[0].relayed = false;
                g_nextJoinSend = 0;
            }
            g_lanSeen[h.address] = SDL_GetTicks();
            bool found = false;
            for (LanHost &e : g_lan)
                if (e.address == h.address)
                    e = h, found = true;
            if (!found)
                g_lan.push_back(h);
        }
        return;
    }
    if (g_peers.empty())
        return;
    if (!SameAddr(g_peers[0].addr, from))
    {
        // while connecting, the host may answer from one of its LAN addresses: that path wins (no NAT in between)
        bool candidate = false;
        if (g_phase == Phase::Connecting && !viaRelay)
            for (const sockaddr_in &c : g_peers[0].candidates)
                candidate |= SameAddr(c, from);
        if (!candidate)
            return;
        Log("lobby: the host answers on its LAN address %s", AddrText(from).c_str());
        g_peers[0].addr = from;
        g_peers[0].relayed = false;
    }
    Peer &host = g_peers[0];
    host.lastRecv = SDL_GetTicks();
    if (!viaRelay)
        host.punched = true, host.relayed = false;
    switch (type)
    {
    case 'p':
        break;
    case 'W':
        g_myId = atoi(text.c_str());
        if (g_phase == Phase::Connecting)
        {
            host.addr = from; // the path the host answered on is the one we use from now on
            host.relayed = viaRelay;
            g_phase = Phase::Lobby;
            EnterLobbyVoice();
            Log("lobby: joined as member %d (%s)", g_myId, host.relayed ? "relay" : "direct");
            SendText(host, 'M', WawText(g_wawLocal));
        }
        break;
    case 'F':
        g_error = text.empty() ? "The host refused to let you join." : text;
        g_phase = Phase::Failed;
        break;
    case 'T':
    {
        const size_t a = text.find('|'), b = a == std::string::npos ? a : text.find('|', a + 1);
        if (b == std::string::npos)
            break;
        AddChat(atoi(text.substr(0, a).c_str()), Clean(text.substr(a + 1, b - a - 1)), CleanChat(text.substr(b + 1)));
        break;
    }
    case 'X':
        g_error = "The host removed you from the lobby.";
        {
            const std::string err = g_error;
            ResetLobby();
            g_error = err;
        }
        g_phase = Phase::Failed;
        break;
    case 'C':
        g_error = "The host closed the lobby.";
        {
            const std::string err = g_error;
            ResetLobby();
            g_error = err;
        }
        g_phase = Phase::Failed;
        break;
    case 'k':
        if (n >= 4)
        {
            uint32_t sent = 0;
            memcpy(&sent, d, 4);
            host.pingMs = (int)(SDL_GetTicks() - sent);
        }
        break;
    case 'S':
    {
        const auto f = Split(text, '|');
        if (f.size() < 4)
            break;
        const std::string prev = g_hostPhase;
        g_hostPhase = f[0];
        g_map = f[1];
        g_bots = atoi(f[2].c_str());
        g_maxPlayers = f.size() > 4 ? std::clamp(atoi(f[4].c_str()), 4, 8) : 4;
        std::vector<Member> ms;
        for (const std::string &m : Split(f[3], ';'))
        {
            const auto e = Split(m, ',');
            if (e.size() < 7)
                continue;
            Member mm;
            mm.id = atoi(e[0].c_str());
            mm.name = e[1];
            mm.ready = e[2] == "1";
            mm.localPlayers = atoi(e[3].c_str());
            mm.pingMs = atoi(e[4].c_str());
            mm.talking = e[5] == "1";
            mm.host = e[6] == "1";
            mm.waw = e.size() > 7 && !e[7].empty() && e[7][0] != '-' ? e[7][0] : 0;
            mm.you = mm.id == g_myId;
            ms.push_back(mm);
        }
        g_remoteMembers = ms;
        {
            const auto w = f.size() > 5 ? Split(f[5], ',') : std::vector<std::string>{};
            g_hostWaw = w.size() >= 3 && w[0] == "1";
            g_hostWawHash = g_hostWaw ? Clean(w[1]).substr(0, 32) : "";
            g_hostWawConv = g_hostWaw ? atoi(w[2].c_str()) : 0;
        }
        const bool up = g_hostPhase == "starting" || g_hostPhase == "ingame";
        const bool wasUp = prev == "starting" || prev == "ingame";
        if (up && !wasUp && !g_clientGameRunning)
        {
            // the host is starting its game: start ours at the same time (our game connects once it has started, and
            // keeps trying until the host's match answers), each local player through a tunnel of its own
            CloseProxies();
            StartOrder o;
            for (int i = 0; i < 4; ++i)
            {
                g_proxy[i] = OpenUdp(INADDR_LOOPBACK, 0, false);
                o.proxyPorts[i] = g_proxy[i] != INVALID_SOCKET ? LocalPort(g_proxy[i]) : 0;
            }
            o.host = false;
            o.map = g_map;
            o.proxyPort = o.proxyPorts[0];
            o.voicePort = g_ctlPort;
            o.totalPlayers = g_localPlayers;
            o.waw = g_hostWaw;
            o.wawHash = g_hostWawHash;
            g_clientGameRunning = true;
            g_phase = Phase::InGame;
            std::lock_guard<std::mutex> lk(g_mx);
            g_orders.push_back(o);
            Log("lobby: the host is starting the match; starting our game (proxy port %d)", o.proxyPort);
        }
        if (g_hostPhase == "lobby" && prev != "lobby")
            g_ready = false;
        break;
    }
    case 'G':
        if (n > 1 && d[0] < 4 && g_proxy[d[0]] != INVALID_SOCKET && g_proxyGameKnown[d[0]])
            SendTo(g_proxy[d[0]], g_proxyGame[d[0]], d + 1, (size_t)(n - 1));
        break;
    case 'v':
        if (n > 2)
        {
            const int talker = d[0];
            for (Member &m : g_remoteMembers)
                if (m.id == talker)
                    m.talking = true;
            if (!g_muted[talker] && g_voiceOn)
                voice::Play(talker, (voice::Codec)d[1], d + 2, n - 2);
        }
        break;
    }
}

void HandleBroker(const std::string &body)
{
    // PEER|H|ip|port[|lan candidates] (we host: a player wants in) or PEER|C|ip|port[|candidates] (we join: here is
    // the host); NOROOM|code (no lobby has that code)
    const auto f = Split(body, '|');
    if (f.size() >= 2 && f[0] == "NOROOM")
    {
        if (!g_isHost && g_phase == Phase::Connecting && !g_peers.empty() && g_peers[0].addr.sin_port == 0)
            ++g_noRoom; // the host may simply not have registered yet: give up after a few answers like this
        return;
    }
    if (f.size() < 4 || f[0] != "PEER")
        return;
    sockaddr_in a{};
    a.sin_family = AF_INET;
    inet_pton(AF_INET, f[2].c_str(), &a.sin_addr);
    a.sin_port = htons((uint16_t)atoi(f[3].c_str()));
    Log("lobby: rendezvous says %s is at %s", f[1] == "H" ? "a player" : "the host", AddrText(a).c_str());
    const std::vector<sockaddr_in> lan = f.size() >= 5 ? ParseCandidates(f[4]) : std::vector<sockaddr_in>{};
    if (f[1] == "C" && !g_isHost && !g_peers.empty())
    {
        if (g_peers[0].addr.sin_port != 0)
            return; // a repeated answer to a repeated FIND
        g_peers[0].addr = a;
        g_peers[0].candidates = lan;
        g_punchLeft = 10;
        g_nextPunch = 0;
        g_punchStart = SDL_GetTicks(); // no direct answer within 2 s: use the relay
        g_joinDeadline = g_punchStart + 9000;
        g_nextJoinSend = 0;
    }
    else if (f[1] == "H" && g_isHost)
    {
        // open our NAT towards the player (and reach it directly if it is on our network)
        Peer tmp;
        tmp.addr = a;
        for (int i = 0; i < 4; ++i)
            SendText(tmp, 'p', "");
        for (const sockaddr_in &c : lan)
        {
            tmp.addr = c;
            for (int i = 0; i < 2; ++i)
                SendText(tmp, 'p', "");
        }
    }
}

// ---- commands from the UI
void DoHost(bool online, const std::string &map, int bots)
{
    ResetLobby();
    g_error.clear();
    if (!EnsureSocket(true))
    {
        g_error = "Could not open a network port.";
        g_phase = Phase::Failed;
        return;
    }
    g_isHost = true;
    g_online = online;
    // with a rendezvous server: a short code it hands out; without one the code is our public address, ready once
    // the router has been asked to forward our port and STUN has told us the address
    g_addrMode = online && !g_hasBroker;
    g_joinKey = (uint32_t)std::random_device{}() & 0xFFFFFu;
    g_code = !online ? "LAN" : g_addrMode ? "" : GenerateCode();
    if (online)
    {
        nat::StartMapping((uint16_t)LocalPort(g_sock));
        g_hostStatus = "Opening a port on your router and finding your internet address...";
        g_hostWarn = false;
        g_stunHave = false;
        g_codeSince = SDL_GetTicks();
        g_nextStun = 0;
        if (g_stunServers.empty())
            std::thread([] {
                auto servers = nat::ResolveStunServers();
                Queue([servers] { g_stunServers = servers; });
            }).detach();
    }
    g_map = map;
    g_bots = bots;
    g_phase = Phase::Lobby;
    g_nextReg = 0;
    EnterLobbyVoice();
    Log("lobby: hosting %s lobby %s on %s", online ? "online" : "LAN", g_code.empty() ? "(code once our address is known)" : g_code.c_str(), map.c_str());
}

void DoJoin(const sockaddr_in &host, const std::string &code, bool addressCode = false)
{
    ResetLobby();
    g_error.clear();
    if (!EnsureSocket(false))
    {
        g_error = "Could not open a network port.";
        g_phase = Phase::Failed;
        return;
    }
    Peer p;
    p.addr = host;
    p.id = 0;
    p.lastRecv = SDL_GetTicks();
    g_peers.push_back(p);
    g_phase = Phase::Connecting;
    {
        std::random_device rd;
        g_joinToken = std::to_string(rd()) + std::to_string(rd());
    }
    g_online = !code.empty();
    g_code = code.empty() ? "LAN" : code;
    g_nextJoinSend = 0;
    g_joinDeadline = SDL_GetTicks() + (code.empty() ? 6000 : 8000);
    if (addressCode)
    {
        // the code is the host's address: knock on it (opens our NAT towards it), and ask the LAN in case the host is
        // on our network (its public address may not loop back through the router)
        g_addrMode = true;
        g_punchLeft = 40;
        g_nextPunch = 0;
        g_punchStart = SDL_GetTicks();
        g_nextLanProbe = 0;
        g_joinDeadline = SDL_GetTicks() + 10000;
    }
    else if (!code.empty())
    {
        g_peers[0].addr = sockaddr_in{}; // unknown until the rendezvous answers (FIND is sent from Tick, repeated)
        g_nextFind = 0;
        g_findTries = 0;
        g_noRoom = 0;
    }
}

std::string JoinText()
{
    return std::to_string(kVersion) + "|" + Clean(g_name) + "|" + std::to_string(g_localPlayers) + "|" + g_joinToken + "|" +
           std::to_string(g_joinKey);
}

void SendJoin()
{
    if (g_peers.empty() || g_peers[0].addr.sin_port == 0)
        return;
    SendText(g_peers[0], 'J', JoinText());
}

// a join sent directly to one of the host's LAN addresses
void SendJoin(const sockaddr_in &to)
{
    SendRawMsg(to, 'J', JoinText());
}

// host: STUN (from the lobby socket, so the mapping it reports is the one friends will use), the router forward,
// and, without a rendezvous server, the room code made from them
bool PrivateIp(uint32_t ipNet)
{
    const uint32_t h = ntohl(ipNet);
    return (h >> 24) == 10 || (h >> 20) == 0xAC1 || (h >> 16) == 0xC0A8 || (h >> 22) == (100u << 2 | 1u) ||
           (h >> 24) == 127 || h == 0;
}

void HostAddressTick(Uint64 now)
{
    if (!g_stunServers.empty() && now >= g_nextStun)
    {
        // until we know our address: twice a second; then every 20 s (keeps the NAT mapping open)
        g_nextStun = now + (g_stunHave ? 20000 : 500);
        uint8_t req[20];
        nat::BuildStunRequest(req, g_stunTx);
        for (const sockaddr_in &sv : g_stunServers)
            SendTo(g_sock, sv, req, sizeof(req));
    }
    if (!g_addrMode || !g_code.empty())
        return;
    const nat::Mapping m = nat::GetMapping();
    const bool timedOut = now - g_codeSince > 8000;
    if (!(m.done && (g_stunHave || timedOut)) && !(m.mapped && m.externalIp && !PrivateIp(m.externalIp)))
        return;
    uint32_t ip = 0;
    uint16_t port = 0;
    if (m.mapped)
    {
        ip = m.externalIp && !PrivateIp(m.externalIp) ? m.externalIp : (g_stunHave ? g_stunMapped.sin_addr.s_addr : 0);
        port = m.externalPort;
        if (m.externalIp && PrivateIp(m.externalIp))
        {
            // our router forwarded the port, but it is itself behind another router (or the provider's NAT)
            g_hostStatus = "Your router opened a port, but it sits behind another router or your provider's NAT: "
                           "friends outside your network may not reach you.";
            g_hostWarn = true;
            if (g_stunHave)
                port = ntohs(g_stunMapped.sin_port);
        }
        else
        {
            g_hostStatus = "Router port opened (" + m.method + "). Friends can join with this code.";
            g_hostWarn = false;
        }
    }
    else if (g_stunHave)
    {
        ip = g_stunMapped.sin_addr.s_addr;
        port = ntohs(g_stunMapped.sin_port);
        if (g_hasBroker)
        {
            g_hostStatus = "Using relay server (router UPnP/NAT-PMP unavailable — normal on campus or restricted networks).";
            g_hostWarn = false;
        }
        else
        {
            g_hostStatus = "Restricted/Campus NAT (" + m.note + "): players on your campus/LAN can join via Join LAN Game "
                           "or this code. For friends outside your network, set a Relay Server (Settings -> Network) or forward UDP port " +
                           std::to_string(LocalPort(g_sock)) + ".";
            g_hostWarn = true;
        }
    }
    if (!ip || !port)
    {
        if (timedOut)
        {
            // no internet address: a code for our address on this network still works for players on it
            g_hostStatus = "Could not find your internet address (offline?). Only players on your network can join.";
            g_hostWarn = true;
            const std::vector<std::string> lan = LocalAddresses();
            in_addr a{};
            if (!lan.empty() && inet_pton(AF_INET, lan[0].c_str(), &a) == 1)
                g_code = nat::EncodeCode(a.s_addr, LocalPort(g_sock), g_joinKey);
            else
                g_code = "OFFLINE";
        }
        return;
    }
    g_code = nat::EncodeCode(ip, port, g_joinKey);
    sockaddr_in pub{};
    pub.sin_family = AF_INET;
    pub.sin_addr.s_addr = ip;
    pub.sin_port = htons(port);
    Log("lobby: online at %s, room code %s", AddrText(pub).c_str(), g_code.c_str());
}

// ---- the loop
void Tick()
{
    const Uint64 now = SDL_GetTicks();
    // LAN list ageing
    g_lan.erase(std::remove_if(g_lan.begin(), g_lan.end(),
                               [&](const LanHost &h) { return now - g_lanSeen[h.address] > 6000; }),
                g_lan.end());
    if (g_isHost)
    {
        if (g_online)
            HostAddressTick(now);
        if (g_online && !g_addrMode && now >= g_nextReg)
        {
            g_nextReg = now + 10000;
            SendBroker("REG|" + g_code + "|" + Clean(g_name) + "|" + g_map + "|" + LocalCandidates());
        }
        // drop silent members
        for (auto it = g_peers.begin(); it != g_peers.end();)
            if (now - it->lastRecv > (Uint64)kTimeoutMs)
            {
                Log("lobby: %s timed out", it->name.c_str());
                const std::string gone = it->name;
                CloseGameSocks(*it);
                voice::DropTalker(it->id);
                it = g_peers.erase(it);
                Notice(gone + " lost connection");
            }
            else
                ++it;
        if (now >= g_nextState)
        {
            g_nextState = now + 400;
            BroadcastState();
        }
        // our game: find its port with getchallenge, then tell everyone the match is up
        if (g_phase == Phase::Starting && now >= g_nextProbe)
        {
            g_nextProbe = now + 700;
            if (g_probe == INVALID_SOCKET)
                g_probe = OpenUdp(INADDR_LOOPBACK, 0, false);
            for (int port = 3074; port <= 3077; ++port)
            {
                sockaddr_in a{};
                a.sin_family = AF_INET;
                a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
                a.sin_port = htons((uint16_t)port);
                static const char kProbe[] = "\xFF\xFF\xFF\xFFgetchallenge 0 \"\" 0";
                SendTo(g_probe, a, kProbe, sizeof(kProbe) - 1);
            }
            if (now - g_startAt > 40000)
            {
                Log("lobby: no answer from our game; assuming port 3074");
                g_gamePort = 3074;
                g_phase = Phase::InGame;
                BroadcastState();
            }
        }
    }
    else if (!g_peers.empty() && (g_phase == Phase::Connecting || g_phase == Phase::Lobby || g_phase == Phase::InGame))
    {
        Peer &host = g_peers[0];
        if (g_phase == Phase::Connecting)
        {
            if (g_online && host.addr.sin_port == 0 && now >= g_nextFind)
            {
                // ask the rendezvous until it answers (UDP: a single FIND can be lost)
                if (g_noRoom >= 3)
                {
                    g_error = "No lobby has the code " + g_code + ".";
                    g_phase = Phase::Failed;
                    return;
                }
                g_nextFind = now + 1000;
                ++g_findTries;
                SendBroker("FIND|" + g_code + "|" + LocalCandidates());
            }
            if (g_addrMode && now >= g_nextLanProbe)
            {
                g_nextLanProbe = now + 1000;
                for (int port = kLobbyPortFirst; port <= kLobbyPortLast; ++port)
                {
                    sockaddr_in b{};
                    b.sin_family = AF_INET;
                    b.sin_addr.s_addr = htonl(INADDR_BROADCAST);
                    b.sin_port = htons((uint16_t)port);
                    SendRawMsg(b, 'D', "");
                    b.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
                    SendRawMsg(b, 'D', "");
                }
            }
            if (host.addr.sin_port != 0)
            {
                if (g_punchLeft > 0 && now >= g_nextPunch)
                {
                    --g_punchLeft;
                    g_nextPunch = now + 150;
                    Peer direct = host;
                    direct.relayed = false;
                    SendText(direct, 'P', "");
                    for (const sockaddr_in &c : host.candidates)
                    {
                        direct.addr = c;
                        SendText(direct, 'P', "");
                        SendJoin(c);
                    }
                }
                if (now >= g_nextJoinSend)
                {
                    g_nextJoinSend = now + 500;
                    SendJoin();
                }
                if (g_online && !host.punched && !host.relayed && g_hasBroker && g_punchStart &&
                    now - g_punchStart > 2000)
                {
                    Log("lobby: no direct path to the host; using the relay");
                    host.relayed = true;
                }
            }
            if (now > g_joinDeadline)
            {
                g_error = !g_online ? "The LAN host did not answer."
                          : g_addrMode ? "No answer from the host at " + AddrText(host.addr) +
                                             ". Their launcher shows whether their router opened a port; if not, the "
                                             "host has to forward UDP port " + std::to_string(ntohs(host.addr.sin_port)) +
                                             " (or on a campus/LAN network, join using the host's Campus/LAN Code or IP)."
                                       : "No answer for that room code.";
                g_phase = Phase::Failed;
            }
        }
        else
        {
            if (now >= g_nextKeepalive)
            {
                g_nextKeepalive = now + 1000;
                uint8_t ka[8];
                const uint32_t t = (uint32_t)now, ping = (uint32_t)std::max(0, host.pingMs);
                memcpy(ka, &t, 4);
                memcpy(ka + 4, &ping, 4);
                SendMsg(host, 'K', ka, sizeof(ka));
                SendMsg(host, 'R', &g_ready, 1);
            }
            if (now - host.lastRecv > (Uint64)kTimeoutMs)
            {
                const bool wasInGame = g_phase == Phase::InGame;
                ResetLobby();
                g_error = "Lost the connection to the host.";
                g_phase = Phase::Failed;
                (void)wasInGame;
            }
        }
    }

    // voice
    if (g_voiceOn && (g_phase == Phase::Lobby || g_phase == Phase::Starting || g_phase == Phase::InGame))
    {
        if (g_gamePtt && now - g_gamePttAt > 1500)
            g_gamePtt = false;
        std::vector<std::vector<uint8_t>> frames;
        voice::Codec codec;
        bool tx = false;
        voice::Capture(g_uiPtt || g_gamePtt, frames, &codec, &tx);
        g_micTalking = tx;
        for (const auto &fr : frames)
        {
            if (g_isHost)
            {
                std::string pkt(1, (char)0);
                pkt += (char)codec;
                pkt.append(reinterpret_cast<const char *>(fr.data()), fr.size());
                for (Peer &p : g_peers)
                    SendMsg(p, 'v', pkt.data(), pkt.size());
            }
            else if (!g_peers.empty())
            {
                std::string pkt(1, (char)codec);
                pkt.append(reinterpret_cast<const char *>(fr.data()), fr.size());
                SendMsg(g_peers[0], 'V', pkt.data(), pkt.size());
            }
        }
    }
    else
        g_micTalking = false;
}

void Receive()
{
    uint8_t buf[2048];
    // lobby socket
    for (int guard = 0; guard < 256 && g_sock != INVALID_SOCKET; ++guard)
    {
        sockaddr_in from{};
        socklen_t_compat fl = sizeof(from);
        const int n = (int)recvfrom(g_sock, reinterpret_cast<char *>(buf), sizeof(buf), 0,
                                    reinterpret_cast<sockaddr *>(&from), &fl);
        if (n <= 0)
            break;
        if (nat::IsStun(buf, n))
        {
            sockaddr_in mapped{};
            if (nat::ParseStunResponse(buf, n, g_stunTx, &mapped))
            {
                if (!g_stunHave || !SameAddr(mapped, g_stunMapped))
                    Log("lobby: STUN says we are %s", AddrText(mapped).c_str());
                g_stunMapped = mapped;
                g_stunHave = true;
            }
            continue;
        }
        const uint8_t *d = buf;
        int len = n;
        bool viaRelay = false;
        const bool fromBroker = g_hasBroker && SameAddr(from, g_broker);
        if (fromBroker && len > kRelayHeaderLen && !memcmp(d, kRelayPrefix, kRelayPrefixLen))
        {
            sockaddr_in logical{};
            logical.sin_family = AF_INET;
            memcpy(&logical.sin_addr.s_addr, d + 12, 4);
            memcpy(&logical.sin_port, d + 16, 2);
            from = logical;
            d += kRelayHeaderLen;
            len -= kRelayHeaderLen;
            viaRelay = true;
        }
        else if (fromBroker && len >= kBrokerMagicLen && !memcmp(d, kBrokerMagic, kBrokerMagicLen))
        {
            HandleBroker(std::string(reinterpret_cast<const char *>(d + kBrokerMagicLen), (size_t)(len - kBrokerMagicLen)));
            continue;
        }
        if (len < kMagicLen + 1 || memcmp(d, kMagic, kMagicLen) != 0)
            continue;
        const char type = (char)d[kMagicLen];
        if (g_isHost)
            HostHandle(from, viaRelay, type, d + kMagicLen + 1, len - kMagicLen - 1);
        else
            ClientHandle(from, viaRelay, type, d + kMagicLen + 1, len - kMagicLen - 1);
    }
    // host: our game's answers to each member
    if (g_isHost)
    {
        for (Peer &p : g_peers)
            for (int lp = 0; lp < 4; ++lp)
                for (int guard = 0; guard < 256 && p.gameSock[lp] != INVALID_SOCKET; ++guard)
                {
                    sockaddr_in from{};
                    socklen_t_compat fl = sizeof(from);
                    const int n = (int)recvfrom(p.gameSock[lp], reinterpret_cast<char *>(buf + 1), sizeof(buf) - 1, 0,
                                                reinterpret_cast<sockaddr *>(&from), &fl);
                    if (n <= 0)
                        break;
                    buf[0] = (uint8_t)lp;
                    SendMsg(p, 'G', buf, (size_t)n + 1);
                }
        for (int guard = 0; guard < 16 && g_probe != INVALID_SOCKET; ++guard)
        {
            sockaddr_in from{};
            socklen_t_compat fl = sizeof(from);
            const int n = (int)recvfrom(g_probe, reinterpret_cast<char *>(buf), sizeof(buf) - 1, 0,
                                        reinterpret_cast<sockaddr *>(&from), &fl);
            if (n <= 0)
                break;
            buf[n] = 0;
            if (g_phase == Phase::Starting && n > 4 && strstr(reinterpret_cast<char *>(buf + 4), "challengeResponse"))
            {
                g_gamePort = ntohs(from.sin_port);
                g_phase = Phase::InGame;
                Log("lobby: our game answers on port %d; the match is up", g_gamePort);
                BroadcastState();
            }
        }
    }
    // client: our game's traffic to the host, per local player
    for (int lp = 0; lp < 4; ++lp)
        for (int guard = 0; guard < 256 && g_proxy[lp] != INVALID_SOCKET; ++guard)
        {
            sockaddr_in from{};
            socklen_t_compat fl = sizeof(from);
            const int n = (int)recvfrom(g_proxy[lp], reinterpret_cast<char *>(buf + 1), sizeof(buf) - 1, 0,
                                        reinterpret_cast<sockaddr *>(&from), &fl);
            if (n <= 0)
                break;
            g_proxyGame[lp] = from;
            g_proxyGameKnown[lp] = true;
            buf[0] = (uint8_t)lp;
            if (!g_peers.empty())
                SendMsg(g_peers[0], 'G', buf, (size_t)n + 1);
        }
    // push-to-talk from our game: "PTT0" / "PTT1"
    for (int guard = 0; guard < 64 && g_ctl != INVALID_SOCKET; ++guard)
    {
        sockaddr_in from{};
        socklen_t_compat fl = sizeof(from);
        const int n = (int)recvfrom(g_ctl, reinterpret_cast<char *>(buf), sizeof(buf), 0,
                                    reinterpret_cast<sockaddr *>(&from), &fl);
        if (n <= 0)
            break;
        if (n >= 4 && !memcmp(buf, "PTT", 3))
        {
            g_gamePtt = buf[3] == '1';
            g_gamePttAt = SDL_GetTicks();
        }
    }
}

void Publish()
{
    View v;
    v.phase = g_phase;
    v.isHost = g_isHost;
    v.online = g_online;
    v.hostStatus = g_hostStatus;
    v.locked = g_locked;
    v.chat = g_chat;
    for (ChatLine &l : v.chat)
        l.you = !l.system && l.from == (g_isHost ? 0 : g_myId);
    v.hostWarn = g_hostWarn;
    v.code = g_code;
    if (g_isHost && g_sock != INVALID_SOCKET)
    {
        const std::vector<std::string> lan = LocalAddresses();
        const uint16_t port = (uint16_t)LocalPort(g_sock);
        in_addr a{};
        if (!lan.empty() && port > 0 && inet_pton(AF_INET, lan[0].c_str(), &a) == 1)
        {
            v.localAddr = lan[0] + ":" + std::to_string(port);
            if (g_online)
                v.localCode = nat::EncodeCode(a.s_addr, port, g_joinKey);
        }
    }
    v.error = g_error;
    v.map = g_map;
    v.bots = g_bots;
    v.maxPlayers = g_maxPlayers;
    v.lan = g_lan;
    v.micTalking = g_micTalking;
    v.micLevel = g_voiceOn ? voice::MicLevel() : 0.0f;
    v.hasMic = g_voiceOn && voice::HasMic();
    const Uint64 now = SDL_GetTicks();
    if (g_isHost)
    {
        Member me;
        me.id = 0;
        me.name = g_name;
        me.ready = true;
        me.host = me.you = true;
        me.localPlayers = g_localPlayers;
        me.talking = g_micTalking;
        v.members.push_back(me);
        if (WawOn())
            v.members.back().waw = 'o';
        for (const Peer &p : g_peers)
        {
            Member m;
            m.id = p.id;
            m.name = p.name;
            m.waw = WawOn() ? WawStatus(p.waw, g_wawLocal.conv, g_wawLocal.hash) : 0;
            m.ready = p.ready;
            m.localPlayers = p.localPlayers;
            m.pingMs = p.pingMs;
            m.talking = now < p.talkingUntil;
            m.muted = g_muted[p.id];
            v.members.push_back(m);
        }
        bool relay = false;
        for (const Peer &p : g_peers)
            relay |= p.relayed;
        v.transport = !g_online ? "LAN" : relay ? "relay" : "direct";
    }
    else
    {
        v.members = g_remoteMembers;
        for (Member &m : v.members)
        {
            m.muted = g_muted[m.id];
            if (m.you)
                m.talking = g_micTalking, m.ready = g_ready;
        }
        if (!g_peers.empty())
            v.transport = !g_online ? "LAN" : g_peers[0].relayed ? "relay" : "direct";
    }
    v.totalPlayers = 0;
    for (const Member &m : v.members)
        v.totalPlayers += m.localPlayers;
    if (g_isHost)
    {
        v.waw = WawOn();
        v.wawHash = v.waw ? g_wawLocal.hash : "";
        if (g_wawWanted && !v.waw)
            v.wawNote = !g_wawLocal.found && g_wawLocal.hash.empty()
                            ? "World at War's weapons need World at War installed."
                            : "World at War's weapons aren't converted yet: play one solo match with them on first.";
        for (const Member &m : v.members)
            v.wawBlocking += v.waw && !m.host && !WawCanPlay(m.waw);
    }
    else
    {
        v.waw = g_hostWaw;
        v.wawHash = g_hostWawHash;
        if (g_hostWaw)
        {
            const char st = WawStatus(g_wawLocal, g_hostWawConv, g_hostWawHash);
            v.wawNote = st == 'o'   ? "The host plays with World at War's weapons; yours match."
                        : st == 'c' ? "The host plays with World at War's weapons: yours are converted when the match loads."
                        : st == 'n' ? "The host plays with World at War's weapons: you need World at War installed to play."
                                    : "The host plays with World at War's weapons: yours differ (another BOZportable version?).";
        }
    }
    std::lock_guard<std::mutex> lk(g_mx);
    g_view = std::move(v);
}

void ThreadMain()
{
    Log("lobby: network thread up");
    while (!g_quit)
    {
        // run queued UI commands
        for (;;)
        {
            std::function<void()> cmd;
            {
                std::lock_guard<std::mutex> lk(g_mx);
                if (g_cmds.empty())
                    break;
                cmd = std::move(g_cmds.front());
                g_cmds.pop_front();
            }
            cmd();
        }
        // wait for traffic (10 ms max: voice frames are 20 ms)
        fd_set rs;
        FD_ZERO(&rs);
        SOCKET maxs = 0;
        auto add = [&](SOCKET s) {
            if (s == INVALID_SOCKET)
                return;
            FD_SET(s, &rs);
            maxs = std::max(maxs, s);
        };
        add(g_sock);
        add(g_ctl);
        add(g_probe);
        for (SOCKET px : g_proxy)
            add(px);
        for (const Peer &p : g_peers)
            for (SOCKET gs : p.gameSock)
                add(gs);
        timeval tv{ 0, 5000 };
        select((int)maxs + 1, &rs, nullptr, nullptr, &tv);
        Receive();
        Tick();
        Publish();
    }
    if (g_isHost)
        for (Peer &p : g_peers)
            SendText(p, 'C', "");
    else if (!g_peers.empty() && g_phase != Phase::Idle)
        SendText(g_peers[0], 'L', "");
    ResetLobby();
    CloseSock(g_sock);
    CloseSock(g_ctl);
}

void Queue(std::function<void()> fn)
{
    std::lock_guard<std::mutex> lk(g_mx);
    g_cmds.push_back(std::move(fn));
}
} // namespace

void Init()
{
#if defined(_WIN32)
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
    g_ctl = OpenUdp(INADDR_LOOPBACK, 0, false);
    g_ctlPort = g_ctl != INVALID_SOCKET ? LocalPort(g_ctl) : 0;
    EnsureSocket(false);
    g_quit = false;
    g_thread = std::thread(ThreadMain);
}

void Shutdown()
{
    g_quit = true;
    if (g_thread.joinable())
        g_thread.join();
}

void SetIdentity(const std::string &name, int localPlayers)
{
    Queue([name, localPlayers] {
        g_name = name;
        g_localPlayers = std::clamp(localPlayers, 1, 4);
    });
}

void SetBroker(const std::string &hostPort)
{
    g_brokerSet = !hostPort.empty();
    Queue([hostPort] {
        if (hostPort == g_brokerText)
            return;
        g_brokerText = hostPort;
        g_hasBroker = !hostPort.empty() && ParseAddr(hostPort, 3079, &g_broker);
        if (!hostPort.empty())
            Log("lobby: room-code server %s %s", hostPort.c_str(), g_hasBroker ? "ok" : "(could not resolve)");
    });
}

bool HasBroker()
{
    return g_brokerSet;
}

void SetVoice(voice::Mode mode, float volume, float threshold)
{
    Queue([=] {
        g_voiceMode = mode;
        g_voiceVolume = volume;
        g_voiceThreshold = threshold;
        if (g_voiceOn)
            voice::Configure(mode, volume, threshold);
    });
}

void SetPushToTalk(bool down)
{
    Queue([down] { g_uiPtt = down; });
}

void HostLobby(bool online, const std::string &map, int bots)
{
    Queue([=] { DoHost(online, map, bots); });
}

void JoinByCode(const std::string &code)
{
    Queue([code] {
        // an address code (the host's public address: no server needed), direct IP[:port], or a rendezvous short code
        if (code.find('.') != std::string::npos)
        {
            std::string trimmed = code;
            while (!trimmed.empty() && isspace((unsigned char)trimmed.front())) trimmed.erase(trimmed.begin());
            while (!trimmed.empty() && isspace((unsigned char)trimmed.back())) trimmed.pop_back();
            std::string ip = trimmed;
            int port = 3080;
            if (const size_t col = trimmed.rfind(':'); col != std::string::npos)
            {
                ip = trimmed.substr(0, col);
                const int p = atoi(trimmed.substr(col + 1).c_str());
                if (p > 0 && p <= 65535)
                    port = p;
            }
            sockaddr_in direct{};
            direct.sin_family = AF_INET;
            direct.sin_port = htons((uint16_t)port);
            if (inet_pton(AF_INET, ip.c_str(), &direct.sin_addr) == 1)
            {
                DoJoin(direct, ip + ":" + std::to_string(port), false);
                Log("lobby: joining direct IP %s:%d", ip.c_str(), port);
                return;
            }
        }
        sockaddr_in addr{};
        uint32_t key = 0;
        if (nat::DecodeCode(code, &addr, &key))
        {
            const std::string n = nat::NormalizeCode(code);
            DoJoin(addr, n.substr(0, 5) + "-" + n.substr(5, 5) + "-" + n.substr(10), true);
            g_joinKey = key; // DoJoin reset the lobby: the key goes in after it
            Log("lobby: joining %s (%s)", n.c_str(), AddrText(addr).c_str());
            return;
        }
        const std::string c = nat::NormalizeCode(code);
        if (c.size() == 10)
        {
            ResetLobby();
            g_error = "That room code is from an older launcher: ask the host to update.";
            g_phase = Phase::Failed;
            return;
        }
        if (c.size() != 6)
        {
            ResetLobby();
            g_error = "That is not a room code (codes look like ABCDE-FGHJK-MNPQ).";
            g_phase = Phase::Failed;
            return;
        }
        if (!g_hasBroker)
        {
            ResetLobby();
            g_error = "That is a short code from a room-code server: set the host's server in Room-Code Server first.";
            g_phase = Phase::Failed;
            return;
        }
        sockaddr_in none{};
        DoJoin(none, c);
    });
}

void JoinLan(const std::string &address)
{
    Queue([address] {
        sockaddr_in a{};
        if (!ParseAddr(address, kLobbyPortFirst, &a))
        {
            g_error = "Bad address " + address;
            g_phase = Phase::Failed;
            return;
        }
        DoJoin(a, "");
    });
}

void Leave()
{
    Queue([] {
        if (g_isHost)
            for (Peer &p : g_peers)
                SendText(p, 'C', "");
        else if (!g_peers.empty() && g_peers[0].addr.sin_port)
            SendText(g_peers[0], 'L', "");
        ResetLobby();
        g_error.clear();
        EnsureSocket(false);
    });
}

void ScanLan()
{
    Queue([] {
        if (g_isHost)
            return;
        EnsureSocket(false);
        for (int port = kLobbyPortFirst; port <= kLobbyPortLast; ++port)
        {
            sockaddr_in b{};
            b.sin_family = AF_INET;
            b.sin_addr.s_addr = htonl(INADDR_BROADCAST);
            b.sin_port = htons((uint16_t)port);
            SendRawMsg(b, 'D', "");
            // also this machine (two launchers on one PC)
            b.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            SendRawMsg(b, 'D', "");
        }
    });
}

void SetReady(bool ready)
{
    Queue([ready] {
        g_ready = ready;
        if (!g_isHost && !g_peers.empty())
            SendMsg(g_peers[0], 'R', &g_ready, 1);
    });
}

void SetMap(const std::string &map)
{
    Queue([map] {
        if (g_isHost)
        {
            g_map = map;
            if (g_online)
                g_nextReg = 0;
            BroadcastState();
        }
    });
}

void SetMaxPlayers(int maxPlayers)
{
    Queue([maxPlayers] {
        if (g_isHost)
        {
            // never below the players already in the lobby
            g_maxPlayers = std::max(std::clamp(maxPlayers, 4, 8), std::min(TotalPlayers(), 8));
            g_bots = std::min(g_bots, std::max(0, g_maxPlayers - TotalPlayers()));
            BroadcastState();
        }
    });
}

void SetBots(int bots)
{
    Queue([bots] {
        if (g_isHost)
        {
            g_bots = std::clamp(bots, 0, std::max(0, g_maxPlayers - TotalPlayers()));
            BroadcastState();
        }
    });
}

void SendChat(const std::string &text)
{
    Queue([text] {
        const std::string t = CleanChat(text);
        if (t.empty())
            return;
        if (g_isHost && (g_phase == Phase::Lobby || g_phase == Phase::Starting || g_phase == Phase::InGame))
            HostChat(nullptr, t);
        else if (!g_isHost && !g_peers.empty() && g_phase != Phase::Connecting && g_phase != Phase::Failed)
            SendText(g_peers[0], 'T', t);
    });
}

void Kick(int memberId, bool block)
{
    Queue([memberId, block] {
        if (!g_isHost)
            return;
        Peer *p = PeerById(memberId);
        if (!p)
            return;
        SendText(*p, 'X', "");
        if (block)
        {
            if (!p->token.empty())
                g_bannedTokens.push_back(p->token);
            g_bannedAddrs.push_back(p->addr);
        }
        const std::string name = p->name;
        Log("lobby: removed %s%s", name.c_str(), block ? " (blocked)" : "");
        CloseGameSocks(*p);
        voice::DropTalker(p->id);
        g_peers.erase(std::remove_if(g_peers.begin(), g_peers.end(), [memberId](const Peer &q) { return q.id == memberId; }),
                      g_peers.end());
        Notice(name + (block ? " was removed and blocked" : " was removed"));
        BroadcastState();
    });
}

void SetLocked(bool locked)
{
    Queue([locked] {
        if (!g_isHost || g_locked == locked)
            return;
        g_locked = locked;
        Notice(locked ? "The host closed the lobby to new players" : "The host opened the lobby to new players");
    });
}

void SetMuted(int memberId, bool muted)
{
    Queue([=] { g_muted[memberId] = muted; });
}

void StartMatch()
{
    Queue([] {
        if (!g_isHost || g_phase != Phase::Lobby)
            return;
        const bool waw = WawOn();
        if (waw)
        {
            // everyone needs the host's very weapons (or to convert the same ones when the match loads)
            std::string who;
            for (const Peer &p : g_peers)
                if (!WawCanPlay(WawStatus(p.waw, g_wawLocal.conv, g_wawLocal.hash)))
                    who += (who.empty() ? "" : ", ") + p.name;
            if (!who.empty())
            {
                Notice("Can't start with World at War's weapons: " + who +
                       (who.find(", ") != std::string::npos ? " don't" : " doesn't") +
                       " have them. Turn them off in Game Modifiers to play without them.");
                return;
            }
        }
        g_phase = Phase::Starting;
        g_startAt = SDL_GetTicks();
        g_nextProbe = SDL_GetTicks() + 3000;
        for (Peer &p : g_peers)
            p.ready = false;
        StartOrder o;
        o.host = true;
        o.map = g_map;
        o.bots = std::min(g_bots, std::max(0, g_maxPlayers - TotalPlayers()));
        o.totalPlayers = TotalPlayers();
        o.gamePort = 3074;
        o.voicePort = g_ctlPort;
        o.waw = waw;
        o.wawHash = waw ? g_wawLocal.hash : "";
        BroadcastState();
        std::lock_guard<std::mutex> lk(g_mx);
        g_orders.push_back(o);
        Log("lobby: starting the match (%d players, %d bots)", o.totalPlayers, o.bots);
    });
}

void SetWaw(bool hostOn, const WawLocal &local)
{
    static std::mutex mx;
    static bool lastOn = false, first = true;
    static WawLocal last;
    {
        std::lock_guard<std::mutex> lk(mx);
        if (!first && lastOn == hostOn && last == local)
            return;
        first = false;
        lastOn = hostOn;
        last = local;
    }
    Queue([hostOn, local] {
        g_wawWanted = hostOn;
        g_wawLocal = local;
        if (g_isHost && g_phase != Phase::Idle)
            BroadcastState();
        else if (!g_isHost && g_phase == Phase::Lobby && !g_peers.empty())
            SendText(g_peers[0], 'M', WawText(g_wawLocal));
    });
}

void GameExited()
{
    Queue([] {
        if (g_isHost && (g_phase == Phase::Starting || g_phase == Phase::InGame))
        {
            for (Peer &p : g_peers)
                CloseGameSocks(p);
            CloseSock(g_probe);
            g_gamePort = 0;
            g_phase = Phase::Lobby;
            BroadcastState();
            Log("lobby: match over, back to the lobby");
        }
        else if (!g_isHost && g_clientGameRunning)
        {
            g_clientGameRunning = false;
            CloseProxies();
            if (g_phase == Phase::InGame)
                g_phase = Phase::Lobby;
        }
    });
}

View GetView()
{
    std::lock_guard<std::mutex> lk(g_mx);
    View v = g_view;
    v.code = g_view.code;
    return v;
}

bool TakeStartOrder(StartOrder *out)
{
    std::lock_guard<std::mutex> lk(g_mx);
    if (g_orders.empty())
        return false;
    *out = g_orders.front();
    g_orders.pop_front();
    return true;
}
} // namespace bo1l::net
