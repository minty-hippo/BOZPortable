#include "lin_lobby.h"
#include "lin_local.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <algorithm>
#include <unordered_map>
#include <portable/net_compat.h>

void Lin_QueueCommand(const char* text); // lin_overlay.cpp: flushed to Cbuf on the main thread

namespace {

constexpr char     kMagic[]         = "\xFF\xFF\xFF\xFF" "BO1Z";
constexpr size_t   kMagicLen        = 8;
constexpr char     kRelayPrefix[]   = "\xFF\xFF\xFF\xFF" "BO1ZRLY\0";
constexpr size_t   kRelayPrefixLen  = 12;
constexpr size_t   kRelayHeaderLen  = 18;

constexpr int      kLanTTLMs        = 6000;
constexpr int      kHeartbeatMs     = 15000;
constexpr int      kPunchTries      = 8;
constexpr int      kPunchStepMs     = 150;
constexpr int      kRelayPeerTTLMs  = 120000;
constexpr int      kActivePeerTTLMs = 15000;

int                g_sock        = -1;
bool               g_hasBroker   = false;
struct sockaddr_in g_brokerAddr{};

bool               g_isHosting   = false;
bool               g_publishP2P  = false;
std::string        g_hostName    = "Zombies Host";
std::string        g_mapName     = "zombie_theater";
std::string        g_roomCode;
int                g_lastRegMs   = 0;

std::vector<LobbyEntry> g_lanServers;

struct PunchTarget {
    struct sockaddr_in addr{};
    bool               isClientJoin = false;
    int                remaining    = 0;
    int                nextSendMs   = 0;
};
std::vector<PunchTarget> g_punchQueue;

struct PeerRecord {
    std::string   ip;
    uint16_t      port       = 0;
    PeerTransport transport  = PeerTransport::DirectP2P;
    int           lastSeenMs = 0;
};

std::unordered_map<uint64_t, int>        g_relayedPeers;
std::unordered_map<uint64_t, PeerRecord> g_activePeers;

uint64_t MakePeerKey(uint32_t ipNbo, uint16_t portNbo) {
    return (static_cast<uint64_t>(ipNbo) << 16) | static_cast<uint64_t>(portNbo);
}

bool IsBrokerAddr(const struct sockaddr_in& addr) {
    return g_hasBroker &&
           addr.sin_addr.s_addr == g_brokerAddr.sin_addr.s_addr &&
           addr.sin_port == g_brokerAddr.sin_port;
}

void RecordPeer(const struct sockaddr_in& peer, PeerTransport transport) {
    uint64_t key = MakePeerKey(peer.sin_addr.s_addr, peer.sin_port);
    auto& rec = g_activePeers[key];
    if (rec.ip.empty()) {
        char ipBuf[INET_ADDRSTRLEN]{};
        inet_ntop(AF_INET, &peer.sin_addr, ipBuf, sizeof(ipBuf));
        rec.ip   = ipBuf;
        rec.port = ntohs(peer.sin_port);
    }
    rec.transport  = transport;
    rec.lastSeenMs = Sys_Milliseconds();
}

void MarkPeerRelayed(const struct sockaddr_in& peer) {
    uint64_t key = MakePeerKey(peer.sin_addr.s_addr, peer.sin_port);
    g_relayedPeers[key] = Sys_Milliseconds();
    RecordPeer(peer, PeerTransport::UdpRelay);
}

void SendRaw(const struct sockaddr_in& to, const std::string& payload) {
    if (g_sock < 0) return;
    sendto(g_sock, payload.data(), payload.size(), 0,
           reinterpret_cast<const struct sockaddr*>(&to), sizeof(to));
}

std::string MakePacket(const std::string& body) {
    std::string out(kMagic, kMagicLen);
    out += body;
    return out;
}

std::string GenerateRoomCode() {
    static constexpr char kAlphabet[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
    std::random_device rd;
    std::mt19937 gen(rd());
    std::uniform_int_distribution<size_t> dist(0, sizeof(kAlphabet) - 2);
    std::string code;
    code.reserve(6);
    for (int i = 0; i < 6; ++i) code.push_back(kAlphabet[dist(gen)]);
    return code;
}

void UpsertLanEntry(const LobbyEntry& entry) {
    for (auto& e : g_lanServers) {
        if (e.ip == entry.ip && e.port == entry.port) {
            e = entry;
            return;
        }
    }
    g_lanServers.push_back(entry);
}

void QueueHolePunch(const char* ipStr, uint16_t port, bool triggerConnectOnAck) {
    PunchTarget t{};
    t.addr.sin_family = AF_INET;
    t.addr.sin_port   = htons(port);
    inet_pton(AF_INET, ipStr, &t.addr.sin_addr);
    t.isClientJoin    = triggerConnectOnAck;
    t.remaining       = kPunchTries;
    t.nextSendMs      = Sys_Milliseconds();
    g_punchQueue.push_back(t);
    RecordPeer(t.addr, PeerTransport::Punching);
}

} // namespace

void Lin_LobbyInit(int udpSocket, const char* rendezvousHost, uint16_t rendezvousPort) {
    g_sock = udpSocket;
    Lin_LobbySetBroker(rendezvousHost, rendezvousPort);
}

void Lin_LobbySetBroker(const char* rendezvousHost, uint16_t rendezvousPort) {
    g_hasBroker = false;

    if (rendezvousHost && *rendezvousHost && rendezvousPort > 0) {
        struct addrinfo hints{};
        hints.ai_family   = AF_INET;
        hints.ai_socktype = SOCK_DGRAM;
        struct addrinfo* res = nullptr;
        if (getaddrinfo(rendezvousHost, nullptr, &hints, &res) == 0 && res) {
            g_brokerAddr = *reinterpret_cast<struct sockaddr_in*>(res->ai_addr);
            g_brokerAddr.sin_port = htons(rendezvousPort);
            g_hasBroker = true;
            freeaddrinfo(res);
        }
    }
}

bool Lin_LobbyHasBroker() {
    return g_hasBroker;
}

void Lin_LobbyStartHosting(const char* hostName, const char* mapName, bool publishP2P) {
    g_isHosting  = true;
    g_publishP2P = publishP2P && g_hasBroker;
    g_hostName   = (hostName && *hostName) ? hostName : "Zombies Host";
    g_mapName    = (mapName && *mapName)   ? mapName  : "zombie_theater";
    g_roomCode   = g_publishP2P ? GenerateRoomCode() : "";
    g_lastRegMs  = 0;

    if (g_publishP2P) {
        fprintf(stdout, "[LOBBY] Hosting P2P Zombies lobby — Room Code: %s\n", g_roomCode.c_str());
    }
}

void Lin_LobbyStopHosting() {
    g_isHosting  = false;
    g_publishP2P = false;
    g_roomCode.clear();
}

std::string Lin_LobbyGetRoomCode() {
    return g_roomCode;
}

void Lin_LobbyScanLAN() {
    g_lanServers.clear();
    std::string ping = MakePacket("PING");

    for (uint16_t port = 3074; port <= 3077; ++port) {
        struct sockaddr_in bcast{};
        bcast.sin_family      = AF_INET;
        bcast.sin_port        = htons(port);
        bcast.sin_addr.s_addr = htonl(INADDR_BROADCAST);
        SendRaw(bcast, ping);
    }
}

std::vector<LobbyEntry> Lin_LobbyGetLANList() {
    return g_lanServers;
}

void Lin_LobbyJoinByCode(const char* roomCode) {
    if (!g_hasBroker || !roomCode || !*roomCode) {
        fprintf(stderr, "[LOBBY] Cannot join by code: rendezvous server not configured.\n");
        return;
    }
    std::string code(roomCode);
    std::transform(code.begin(), code.end(), code.begin(), ::toupper);
    SendRaw(g_brokerAddr, MakePacket("FIND|" + code));
}

void Lin_LobbyNoteDirectTraffic(const struct sockaddr_in& peer) {
    if (IsBrokerAddr(peer)) return;
    uint64_t key = MakePeerKey(peer.sin_addr.s_addr, peer.sin_port);
    if (g_relayedPeers.find(key) != g_relayedPeers.end()) {
        RecordPeer(peer, PeerTransport::UdpRelay);
        return;
    }
    RecordPeer(peer, PeerTransport::DirectP2P);
}

std::vector<ActivePeerStatus> Lin_LobbyGetActivePeers() {
    const int now = Sys_Milliseconds();
    std::vector<ActivePeerStatus> out;
    out.reserve(g_activePeers.size());
    for (const auto& [_, rec] : g_activePeers) {
        out.push_back(ActivePeerStatus{
            rec.ip,
            rec.port,
            rec.transport,
            std::max(0, now - rec.lastSeenMs)
        });
    }
    std::sort(out.begin(), out.end(), [](const ActivePeerStatus& a, const ActivePeerStatus& b) {
        return (a.ip < b.ip) || (a.ip == b.ip && a.port < b.port);
    });
    return out;
}

void Lin_LobbyFrame() {
    const int now = Sys_Milliseconds();

    g_lanServers.erase(
        std::remove_if(g_lanServers.begin(), g_lanServers.end(),
                       [now](const LobbyEntry& e) { return (now - e.lastSeenMs) > kLanTTLMs; }),
        g_lanServers.end());

    if (g_isHosting && g_publishP2P && g_hasBroker && (now - g_lastRegMs >= kHeartbeatMs)) {
        g_lastRegMs = now;
        SendRaw(g_brokerAddr, MakePacket("REG|" + g_roomCode + "|" + g_hostName + "|" + g_mapName));
    }

    for (auto it = g_punchQueue.begin(); it != g_punchQueue.end(); ) {
        if (now >= it->nextSendMs) {
            SendRaw(it->addr, MakePacket("PUNCH"));
            it->remaining--;
            it->nextSendMs = now + kPunchStepMs;
        }
        if (it->remaining <= 0) {
            if (g_hasBroker) {
                MarkPeerRelayed(it->addr);
                char ipBuf[INET_ADDRSTRLEN]{};
                inet_ntop(AF_INET, &it->addr.sin_addr, ipBuf, sizeof(ipBuf));
                uint16_t port = ntohs(it->addr.sin_port);

                fprintf(stdout, "[LOBBY] Hole-punch timed out; falling back to UDP relay for %s:%u\n",
                        ipBuf, port);

                if (it->isClientJoin) {
                    char cmd[128];
                    snprintf(cmd, sizeof(cmd), "connect %s:%u\n", ipBuf, port);
                    Lin_QueueCommand(cmd);
                }
            }
            it = g_punchQueue.erase(it);
        } else {
            ++it;
        }
    }

    for (auto it = g_relayedPeers.begin(); it != g_relayedPeers.end(); ) {
        if (now - it->second > kRelayPeerTTLMs) it = g_relayedPeers.erase(it);
        else ++it;
    }

    for (auto it = g_activePeers.begin(); it != g_activePeers.end(); ) {
        if (now - it->second.lastSeenMs > kActivePeerTTLMs) it = g_activePeers.erase(it);
        else ++it;
    }
}

bool Lin_LobbySendIfRelayed(const struct sockaddr_in& to, const void* data, int len) {
    if (!g_hasBroker || g_sock < 0 || !data || len <= 0) return false;

    uint64_t key = MakePeerKey(to.sin_addr.s_addr, to.sin_port);
    auto it = g_relayedPeers.find(key);
    if (it == g_relayedPeers.end()) {
        return false;
    }

    it->second = Sys_Milliseconds();

    uint8_t buf[2048];
    if (static_cast<size_t>(len) + kRelayHeaderLen > sizeof(buf)) {
        return false;
    }

    memcpy(buf, kRelayPrefix, kRelayPrefixLen);
    memcpy(buf + 12, &to.sin_addr.s_addr, 4);
    memcpy(buf + 16, &to.sin_port, 2);
    memcpy(buf + kRelayHeaderLen, data, static_cast<size_t>(len));

    sendto(g_sock, reinterpret_cast<const char*>(buf), static_cast<size_t>(len) + kRelayHeaderLen, 0,
           reinterpret_cast<const struct sockaddr*>(&g_brokerAddr), sizeof(g_brokerAddr));
    return true;
}

bool Lin_LobbyUnwrapRelay(const struct sockaddr_in& physicalFrom,
                          const uint8_t* data,
                          int len,
                          struct sockaddr_in* outLogicalFrom,
                          int* outPayloadOffset) {
    if (len <= static_cast<int>(kRelayHeaderLen) ||
        memcmp(data, kRelayPrefix, kRelayPrefixLen) != 0) {
        return false;
    }

    if (!IsBrokerAddr(physicalFrom)) {
        return false;
    }

    struct sockaddr_in logical{};
    logical.sin_family = AF_INET;
    memcpy(&logical.sin_addr.s_addr, data + 12, 4);
    memcpy(&logical.sin_port, data + 16, 2);

    MarkPeerRelayed(logical);

    if (outLogicalFrom)   *outLogicalFrom   = logical;
    if (outPayloadOffset) *outPayloadOffset = static_cast<int>(kRelayHeaderLen);
    return true;
}

bool Lin_LobbyHandlePacket(const struct sockaddr_in& from, const uint8_t* data, int len) {
    if (len < static_cast<int>(kMagicLen) || memcmp(data, kMagic, kMagicLen) != 0) {
        return false;
    }

    std::string body(reinterpret_cast<const char*>(data + kMagicLen),
                     static_cast<size_t>(len) - kMagicLen);

    char ipBuf[INET_ADDRSTRLEN]{};
    inet_ntop(AF_INET, &from.sin_addr, ipBuf, sizeof(ipBuf));
    uint16_t port = ntohs(from.sin_port);

    if (body == "PING" && g_isHosting) {
        char reply[256];
        snprintf(reply, sizeof(reply), "INFO|%s|%s|1|4", g_hostName.c_str(), g_mapName.c_str());
        SendRaw(from, MakePacket(reply));
        return true;
    }

    if (body.rfind("INFO|", 0) == 0) {
        char host[64]{}, map[64]{};
        int cur = 1, maxP = 4;
        if (sscanf(body.c_str() + 5, "%63[^|]|%63[^|]|%d|%d", host, map, &cur, &maxP) >= 2) {
            LobbyEntry e{};
            e.hostName   = host;
            e.mapName    = map;
            e.ip         = ipBuf;
            e.port       = port;
            e.players    = static_cast<uint8_t>(cur);
            e.maxPlayers = static_cast<uint8_t>(maxP);
            e.lastSeenMs = Sys_Milliseconds();
            UpsertLanEntry(e);
        }
        return true;
    }

    if (body.rfind("PEER|", 0) == 0) {
        char role = 'C';
        char peerIp[64]{};
        int  peerPort = 0;
        if (sscanf(body.c_str() + 5, "%c|%63[^|]|%d", &role, peerIp, &peerPort) == 3) {
            bool isClient = (role == 'C');
            fprintf(stdout, "[LOBBY] Punching NAT to peer %s:%d...\n", peerIp, peerPort);
            QueueHolePunch(peerIp, static_cast<uint16_t>(peerPort), isClient);
        }
        return true;
    }

    if (body == "PUNCH") {
        SendRaw(from, MakePacket("PUNCH_ACK"));
        return true;
    }

    if (body == "PUNCH_ACK") {
        for (auto it = g_punchQueue.begin(); it != g_punchQueue.end(); ++it) {
            if (it->addr.sin_addr.s_addr == from.sin_addr.s_addr &&
                it->addr.sin_port == from.sin_port) {
                bool shouldConnect = it->isClientJoin;
                g_punchQueue.erase(it);
                RecordPeer(from, PeerTransport::DirectP2P);
                if (shouldConnect) {
                    char cmd[128];
                    snprintf(cmd, sizeof(cmd), "connect %s:%u\n", ipBuf, port);
                    fprintf(stdout, "[LOBBY] NAT punched! Executing: %s", cmd);
                    Lin_QueueCommand(cmd);
                }
                break;
            }
        }
        return true;
    }

    return true;
}