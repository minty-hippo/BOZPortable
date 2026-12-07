// BOZportable launcher: lobby networking (see launcher_net.h).
//
// Wire format (UDP): "\xFF\xFF\xFF\xFF" "BZL" + one type byte + payload.
//   D / d      LAN discovery and its reply ("name|map|players|max|code")
//   P / p      NAT punch and its ack
//   J          join ("version|name|localPlayers")          W welcome (member id)   F refused ("reason")
//   S          lobby state from the host ("phase|map|bots|members"; member = "id,name,ready,lp,ping,talking,host")
//   R          ready flag (1 byte)                          K / k keepalive and its echo (ping)
//   L          leave                                        C lobby closed by the host
//   G          game traffic tunnelled between a client's game and the host's game
//   V          voice from a client to the host ([codec][data]); v voice from the host ([talker][codec][data])
// Room codes use the rendezvous server (rendezvous.py): "\xFF\xFF\xFF\xFFBO1Z" REG / FIND / PEER, and its relay
// ("...BO1ZRLY\0" + IPv4 + port + payload) when a direct path cannot be punched.
#include "launcher_net.h"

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
constexpr int kVersion = 1;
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
SOCKET g_proxy = INVALID_SOCKET;    // client: our game connects here
sockaddr_in g_proxyGame{};          // client: where our game talks from
bool g_proxyGameKnown = false;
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
int g_myId = 0;
bool g_ready = false;
std::map<int, bool> g_muted;

struct Peer
{
    sockaddr_in addr{};
    bool relayed = false;
    bool punched = false;
    Uint64 lastRecv = 0;
    int id = 0;
    std::string name;
    bool ready = false;
    int localPlayers = 1;
    int pingMs = -1;
    Uint64 talkingUntil = 0;
    SOCKET gameSock = INVALID_SOCKET; // host: tunnel socket towards our game for this member
};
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
    for (Peer &p : g_peers)
    {
        CloseSock(p.gameSock);
        voice::DropTalker(p.id);
    }
    g_peers.clear();
    g_remoteMembers.clear();
    CloseSock(g_proxy);
    CloseSock(g_probe);
    g_proxyGameKnown = false;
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
std::string StateText()
{
    std::string phase = g_phase == Phase::Starting ? "starting" : g_phase == Phase::InGame ? "ingame" : "lobby";
    std::string t = phase + "|" + g_map + "|" + std::to_string(g_bots) + "|";
    const Uint64 now = SDL_GetTicks();
    t += "0," + Clean(g_name) + ",1," + std::to_string(g_localPlayers) + ",0," + (g_micTalking ? "1" : "0") + ",1;";
    for (const Peer &p : g_peers)
        t += std::to_string(p.id) + "," + Clean(p.name) + "," + (p.ready ? "1" : "0") + "," +
             std::to_string(p.localPlayers) + "," + std::to_string(p.pingMs) + "," + (now < p.talkingUntil ? "1" : "0") +
             ",0;";
    return t;
}

void BroadcastState()
{
    const std::string s = StateText();
    for (Peer &p : g_peers)
        SendText(p, 'S', s);
}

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
            if (g_phase != Phase::Lobby)
            {
                SendText(tmp, 'F', "The match has already started.");
                break;
            }
            if (TotalPlayers() + lp > 4)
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
            np.lastRecv = SDL_GetTicks();
            g_peers.push_back(np);
            p = &g_peers.back();
            Log("lobby: %s joined from %s%s", f.size() > 1 ? f[1].c_str() : "?", AddrText(from).c_str(),
                viaRelay ? " (relay)" : "");
        }
        p->name = f.size() > 1 ? Clean(f[1]) : "Player";
        p->localPlayers = lp;
        SendText(*p, 'W', std::to_string(p->id));
        g_bots = std::min(g_bots, std::max(0, 4 - TotalPlayers()));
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
        case 'K':
            SendMsg(*p, 'k', d, (size_t)n);
            if (n >= 8)
            {
                uint32_t ping = 0;
                memcpy(&ping, d + 4, 4);
                p->pingMs = (int)ping;
            }
            break;
        case 'L':
        {
            Log("lobby: %s left", p->name.c_str());
            CloseSock(p->gameSock);
            voice::DropTalker(p->id);
            const int id = p->id;
            g_peers.erase(std::remove_if(g_peers.begin(), g_peers.end(), [id](const Peer &q) { return q.id == id; }),
                          g_peers.end());
            BroadcastState();
            break;
        }
        case 'G':
            if (g_gamePort && n > 0)
            {
                if (p->gameSock == INVALID_SOCKET)
                    p->gameSock = OpenUdp(INADDR_LOOPBACK, 0, false);
                sockaddr_in game{};
                game.sin_family = AF_INET;
                game.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
                game.sin_port = htons((uint16_t)g_gamePort);
                SendTo(p->gameSock, game, d, (size_t)n);
            }
            break;
        case 'V':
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
    if (g_peers.empty() || !SameAddr(g_peers[0].addr, from))
        return;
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
            g_phase = Phase::Lobby;
            EnterLobbyVoice();
            Log("lobby: joined as member %d (%s)", g_myId, host.relayed ? "relay" : "direct");
        }
        break;
    case 'F':
        g_error = text.empty() ? "The host refused to let you join." : text;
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
            mm.you = mm.id == g_myId;
            ms.push_back(mm);
        }
        g_remoteMembers = ms;
        if (g_hostPhase == "ingame" && prev != "ingame" && !g_clientGameRunning)
        {
            // the host's game is up: start ours, connected through the tunnel
            CloseSock(g_proxy);
            g_proxy = OpenUdp(INADDR_LOOPBACK, 0, false);
            g_proxyGameKnown = false;
            StartOrder o;
            o.host = false;
            o.map = g_map;
            o.proxyPort = LocalPort(g_proxy);
            o.voicePort = g_ctlPort;
            o.totalPlayers = g_localPlayers;
            g_clientGameRunning = true;
            g_phase = Phase::InGame;
            std::lock_guard<std::mutex> lk(g_mx);
            g_orders.push_back(o);
            Log("lobby: host's match is up; starting our game (proxy port %d)", o.proxyPort);
        }
        if (g_hostPhase == "lobby" && prev != "lobby")
            g_ready = false;
        break;
    }
    case 'G':
        if (g_proxy != INVALID_SOCKET && g_proxyGameKnown && n > 0)
            SendTo(g_proxy, g_proxyGame, d, (size_t)n);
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
    // PEER|H|ip|port (we host: a player wants in) or PEER|C|ip|port (we join: here is the host)
    const auto f = Split(body, '|');
    if (f.size() < 4 || f[0] != "PEER")
        return;
    sockaddr_in a{};
    a.sin_family = AF_INET;
    inet_pton(AF_INET, f[2].c_str(), &a.sin_addr);
    a.sin_port = htons((uint16_t)atoi(f[3].c_str()));
    Log("lobby: rendezvous says %s is at %s", f[1] == "H" ? "a player" : "the host", AddrText(a).c_str());
    if (f[1] == "C" && !g_isHost && !g_peers.empty())
    {
        g_peers[0].addr = a;
        g_punchLeft = 10;
        g_nextPunch = 0;
        g_punchStart = SDL_GetTicks(); // no direct answer within 2 s: use the relay
        g_joinDeadline = g_punchStart + 9000;
        g_nextJoinSend = 0;
    }
    else if (f[1] == "H" && g_isHost)
    {
        Peer tmp;
        tmp.addr = a;
        for (int i = 0; i < 6; ++i)
            SendText(tmp, 'p', "");
    }
}

// ---- commands from the UI
void DoHost(bool online, const std::string &map, int bots)
{
    ResetLobby();
    g_error.clear();
    if (online && !g_hasBroker)
    {
        g_error = "Set a room-code server first (Settings > Network).";
        g_phase = Phase::Failed;
        return;
    }
    if (!EnsureSocket(true))
    {
        g_error = "Could not open a network port.";
        g_phase = Phase::Failed;
        return;
    }
    g_isHost = true;
    g_online = online;
    g_code = online ? GenerateCode() : "LAN";
    g_map = map;
    g_bots = bots;
    g_phase = Phase::Lobby;
    g_nextReg = 0;
    EnterLobbyVoice();
    Log("lobby: hosting %s lobby %s on %s", online ? "online" : "LAN", g_code.c_str(), map.c_str());
}

void DoJoin(const sockaddr_in &host, const std::string &code)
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
    g_online = !code.empty();
    g_code = code.empty() ? "LAN" : code;
    g_nextJoinSend = 0;
    g_joinDeadline = SDL_GetTicks() + (code.empty() ? 6000 : 8000);
    if (!code.empty())
    {
        SendBroker("FIND|" + code);
        g_peers[0].addr = sockaddr_in{}; // unknown until the rendezvous answers
    }
}

void SendJoin()
{
    if (g_peers.empty() || g_peers[0].addr.sin_port == 0)
        return;
    SendText(g_peers[0], 'J', std::to_string(kVersion) + "|" + Clean(g_name) + "|" + std::to_string(g_localPlayers));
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
        if (g_online && now >= g_nextReg)
        {
            g_nextReg = now + 10000;
            SendBroker("REG|" + g_code + "|" + Clean(g_name) + "|" + g_map);
        }
        // drop silent members
        for (auto it = g_peers.begin(); it != g_peers.end();)
            if (now - it->lastRecv > (Uint64)kTimeoutMs)
            {
                Log("lobby: %s timed out", it->name.c_str());
                CloseSock(it->gameSock);
                voice::DropTalker(it->id);
                it = g_peers.erase(it);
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
            if (host.addr.sin_port != 0)
            {
                if (g_punchLeft > 0 && now >= g_nextPunch)
                {
                    --g_punchLeft;
                    g_nextPunch = now + 150;
                    Peer direct = host;
                    direct.relayed = false;
                    SendText(direct, 'P', "");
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
                g_error = g_online ? "No answer for that room code." : "The LAN host did not answer.";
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
            for (int guard = 0; guard < 256 && p.gameSock != INVALID_SOCKET; ++guard)
            {
                sockaddr_in from{};
                socklen_t_compat fl = sizeof(from);
                const int n = (int)recvfrom(p.gameSock, reinterpret_cast<char *>(buf), sizeof(buf), 0,
                                            reinterpret_cast<sockaddr *>(&from), &fl);
                if (n <= 0)
                    break;
                SendMsg(p, 'G', buf, (size_t)n);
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
    // client: our game's traffic to the host
    for (int guard = 0; guard < 256 && g_proxy != INVALID_SOCKET; ++guard)
    {
        sockaddr_in from{};
        socklen_t_compat fl = sizeof(from);
        const int n = (int)recvfrom(g_proxy, reinterpret_cast<char *>(buf), sizeof(buf), 0,
                                    reinterpret_cast<sockaddr *>(&from), &fl);
        if (n <= 0)
            break;
        g_proxyGame = from;
        g_proxyGameKnown = true;
        if (!g_peers.empty())
            SendMsg(g_peers[0], 'G', buf, (size_t)n);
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
    v.code = g_code;
    v.error = g_error;
    v.map = g_map;
    v.bots = g_bots;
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
        for (const Peer &p : g_peers)
        {
            Member m;
            m.id = p.id;
            m.name = p.name;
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
        add(g_proxy);
        for (const Peer &p : g_peers)
            add(p.gameSock);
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
        std::string c;
        for (char ch : code)
            if (ch != ' ')
                c += (char)toupper((unsigned char)ch);
        if (!g_hasBroker)
        {
            ResetLobby();
            g_error = "Set a room-code server first (Settings > Network).";
            g_phase = Phase::Failed;
            return;
        }
        DoJoin(sockaddr_in{}, c);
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

void SetBots(int bots)
{
    Queue([bots] {
        if (g_isHost)
        {
            g_bots = std::clamp(bots, 0, std::max(0, 4 - TotalPlayers()));
            BroadcastState();
        }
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
        g_phase = Phase::Starting;
        g_startAt = SDL_GetTicks();
        g_nextProbe = SDL_GetTicks() + 3000;
        for (Peer &p : g_peers)
            p.ready = false;
        StartOrder o;
        o.host = true;
        o.map = g_map;
        o.bots = std::min(g_bots, std::max(0, 4 - TotalPlayers()));
        o.totalPlayers = TotalPlayers();
        o.gamePort = 3074;
        o.voicePort = g_ctlPort;
        BroadcastState();
        std::lock_guard<std::mutex> lk(g_mx);
        g_orders.push_back(o);
        Log("lobby: starting the match (%d players, %d bots)", o.totalPlayers, o.bots);
    });
}

void GameExited()
{
    Queue([] {
        if (g_isHost && (g_phase == Phase::Starting || g_phase == Phase::InGame))
        {
            for (Peer &p : g_peers)
                CloseSock(p.gameSock);
            CloseSock(g_probe);
            g_gamePort = 0;
            g_phase = Phase::Lobby;
            BroadcastState();
            Log("lobby: match over, back to the lobby");
        }
        else if (!g_isHost && g_clientGameRunning)
        {
            g_clientGameRunning = false;
            CloseSock(g_proxy);
            g_proxyGameKnown = false;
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
