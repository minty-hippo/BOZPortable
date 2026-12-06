#pragma once

#include <cstdint>
#include <string>
#include <vector>
#include <portable/net_compat.h>

struct LobbyEntry {
    std::string hostName;
    std::string mapName;
    std::string ip;
    uint16_t    port       = 3074;
    uint8_t     players    = 1;
    uint8_t     maxPlayers = 4;
    int         lastSeenMs = 0;
};

enum class PeerTransport {
    Punching,
    DirectP2P,
    UdpRelay
};

struct ActivePeerStatus {
    std::string   ip;
    uint16_t      port            = 0;
    PeerTransport transport       = PeerTransport::DirectP2P;
    int           lastPacketAgeMs = 0;
};

void Lin_LobbyInit(int udpSocket, const char* rendezvousHost, uint16_t rendezvousPort);
void Lin_LobbySetBroker(const char* rendezvousHost, uint16_t rendezvousPort);
bool Lin_LobbyHasBroker();
void Lin_LobbyFrame();

bool Lin_LobbyHandlePacket(const struct sockaddr_in& from, const uint8_t* data, int len);
bool Lin_LobbySendIfRelayed(const struct sockaddr_in& to, const void* data, int len);
bool Lin_LobbyUnwrapRelay(const struct sockaddr_in& physicalFrom,
                          const uint8_t* data,
                          int len,
                          struct sockaddr_in* outLogicalFrom,
                          int* outPayloadOffset);

void                    Lin_LobbyNoteDirectTraffic(const struct sockaddr_in& peer);
std::vector<ActivePeerStatus> Lin_LobbyGetActivePeers();

void                    Lin_LobbyStartHosting(const char* hostName, const char* mapName, bool publishP2P);
void                    Lin_LobbyStopHosting();
void                    Lin_LobbyScanLAN();
std::vector<LobbyEntry> Lin_LobbyGetLANList();

std::string             Lin_LobbyGetRoomCode();
void                    Lin_LobbyJoinByCode(const char* roomCode);