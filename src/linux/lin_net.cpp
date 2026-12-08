#include "compat.h"
#include <SDL3/SDL.h>
#include "lin_lobby.h"
#include <portable/ptr32.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <cerrno>
#include <unistd.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>

enum netadrtype_t {
    NA_BOT = 0,
    NA_BAD,
    NA_LOOPBACK,
    NA_BROADCAST,
    NA_IP
};

struct netadr_t {
    netadrtype_t type;
    uint8_t      ip[4];
    uint16_t     port;
    int          localNetID;
};

static int g_ipSocket = INVALID_SOCKET;

static void NetadrToSockadr(const netadr_t* a, struct sockaddr_in* s) {
    memset(s, 0, sizeof(*s));
    s->sin_family = AF_INET;
    s->sin_port   = a->port;

    if (a->type == NA_BROADCAST) {
        s->sin_addr.s_addr = htonl(INADDR_BROADCAST);
    } else if (a->type == NA_IP) {
        memcpy(&s->sin_addr.s_addr, a->ip, 4);
    }
}

static void SockadrToNetadr(const struct sockaddr_in* s, netadr_t* a) {
    memset(a, 0, sizeof(*a));
    a->type = NA_IP;
    memcpy(a->ip, &s->sin_addr.s_addr, 4);
    a->port = s->sin_port;
}

static int Lin_OpenUDPSocket(const char* bindIp, uint16_t port) {
    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock == INVALID_SOCKET) {
        fprintf(stderr, "[NET] socket() failed: %s\n", strerror(errno));
        return INVALID_SOCKET;
    }

    int flags = fcntl(sock, F_GETFL, 0);
    if (flags == -1 || fcntl(sock, F_SETFL, flags | O_NONBLOCK) == -1) {
        fprintf(stderr, "[NET] fcntl(O_NONBLOCK) failed: %s\n", strerror(errno));
        close(sock);
        return INVALID_SOCKET;
    }

    int yes = 1;
    setsockopt(sock, SOL_SOCKET, SO_BROADCAST, &yes, sizeof(yes));
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

    int bufSize = 256 * 1024;
    setsockopt(sock, SOL_SOCKET, SO_RCVBUF, &bufSize, sizeof(bufSize));
    setsockopt(sock, SOL_SOCKET, SO_SNDBUF, &bufSize, sizeof(bufSize));

    struct sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port   = htons(port);
    if (!bindIp || !*bindIp || strcasecmp(bindIp, "localhost") == 0) {
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
    } else {
        inet_pton(AF_INET, bindIp, &addr.sin_addr);
    }

    if (bind(sock, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) == -1) {
        fprintf(stderr, "[NET] bind(port %u) failed: %s\n", port, strerror(errno));
        close(sock);
        return INVALID_SOCKET;
    }

    return sock;
}

void NET_Init() {
    if (g_ipSocket != INVALID_SOCKET) return;

    constexpr uint16_t kDefaultPort = 3074;
    for (uint16_t offset = 0; offset < 10; ++offset) {
        g_ipSocket = Lin_OpenUDPSocket(nullptr, static_cast<uint16_t>(kDefaultPort + offset));
        if (g_ipSocket != INVALID_SOCKET) {
            fprintf(stdout, "[NET] Bound UDP socket on port %u\n", kDefaultPort + offset);
            fflush(stdout);

            const char* brokerHost    = getenv("BO1Z_BROKER_HOST");
            const char* brokerPortStr = getenv("BO1Z_BROKER_PORT");
            uint16_t brokerPort = brokerPortStr ? static_cast<uint16_t>(atoi(brokerPortStr)) : 3079;

            Lin_LobbyInit(g_ipSocket, brokerHost, brokerPort);

            if (const char* joinCode = getenv("BO1Z_JOIN_CODE"); joinCode && *joinCode) {
                Lin_LobbyJoinByCode(joinCode);
            } else if (const char* autoHost = getenv("BO1Z_AUTOHOST_P2P"); autoHost && strcmp(autoHost, "1") == 0) {
                Lin_LobbyStartHosting(getenv("BO1Z_HOST_NAME"), getenv("BO1Z_HOST_MAP"), true);
            }
            return;
        }
    }
    fprintf(stderr, "[NET] Failed to bind any UDP port in range 3074-3083\n");
}

void NET_Shutdown() {
    if (g_ipSocket != INVALID_SOCKET) {
        close(g_ipSocket);
        g_ipSocket = INVALID_SOCKET;
    }
}

// the engine's msg_t (src/qcommon/msg_mp.h): its buffer pointers are 32-bit arena handles in the 64-bit build. With plain
// pointers here every field after 'data' was read at the wrong offset (maxsize read 0), so Sys_GetPacket returned nothing
// and a macOS / Linux host never saw a packet from the network: no LAN or online player could join it.
struct msg_t {
    int overflowed;
    int readOnly;
    Ptr32<unsigned char> data;
    Ptr32<unsigned char> splitData;
    int maxsize;
    int cursize;
    int splitSize;
    int readcount;
    int bit;
    int lastEntityRef;
    int flush;
    int targetLocalNetID;
};

char Sys_SendPacket(unsigned int length, unsigned char* data, netadr_t to) {
    if (g_ipSocket == INVALID_SOCKET || to.type == NA_BAD || to.type == NA_BOT) {
        return 0;
    }

    struct sockaddr_in addr{};
    NetadrToSockadr(&to, &addr);

    if (to.type == NA_IP && Lin_LobbySendIfRelayed(addr, data, static_cast<int>(length))) {
        return 1;
    }

    ssize_t sent = sendto(g_ipSocket, data, static_cast<size_t>(length), 0,
                          reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr));
    if (sent == -1) {
        if (errno == EWOULDBLOCK || errno == EAGAIN) return 1;
        fprintf(stderr, "[NET] sendto() failed: %s\n", strerror(errno));
        return 0;
    }
    return 1;
}

static bool Lin_GetRawPacket(netadr_t* net_from, void* data, int maxLen, int* outLen) {
    {
        static bool s_polled;
        if (!s_polled) {
            s_polled = true;
            fprintf(stdout, "[NET] first packet poll (socket %d)\n", g_ipSocket);
            fflush(stdout);
        }
    }
    if (g_ipSocket == INVALID_SOCKET) return false;

    while (true) {
        struct sockaddr_in from{};
        socklen_t fromLen = sizeof(from);
        ssize_t ret = recvfrom(g_ipSocket, data, static_cast<size_t>(maxLen), 0,
                               reinterpret_cast<struct sockaddr*>(&from), &fromLen);
        if (ret == -1) {
            if (errno != EWOULDBLOCK && errno != EAGAIN && errno != ECONNRESET) {
                fprintf(stderr, "[NET] recvfrom() error: %s\n", strerror(errno));
            }
            return false;
        }

        auto* bytes = static_cast<uint8_t*>(data);

        // 1. Relayed BO1 gameplay packet
        struct sockaddr_in logicalFrom{};
        int payloadOffset = 0;
        if (Lin_LobbyUnwrapRelay(from, bytes, static_cast<int>(ret), &logicalFrom, &payloadOffset)) {
            int payloadLen = static_cast<int>(ret) - payloadOffset;
            memmove(bytes, bytes + payloadOffset, static_cast<size_t>(payloadLen));
            if (net_from) SockadrToNetadr(&logicalFrom, net_from);
            if (outLen)   *outLen = payloadLen;
            return true;
        }

        // 2. Signaling / LAN discovery / hole-punching OOB packet
        if (Lin_LobbyHandlePacket(from, bytes, static_cast<int>(ret))) {
            continue;
        }

        // 3. Direct BO1 packet
        {
            static int s_logged;
            if (s_logged < 16) {
                ++s_logged;
                char ip[INET_ADDRSTRLEN]{};
                inet_ntop(AF_INET, &from.sin_addr, ip, sizeof(ip));
                fprintf(stdout, "[NET] packet %d bytes from %s:%u\n", static_cast<int>(ret), ip, ntohs(from.sin_port));
                fflush(stdout);
            }
        }
        Lin_LobbyNoteDirectTraffic(from);
        if (net_from) SockadrToNetadr(&from, net_from);
        if (outLen)   *outLen = static_cast<int>(ret);
        return true;
    }
}

int Sys_GetPacket(netadr_t* net_from, msg_t* net_message) {
    if (!net_message || !net_message->data || net_message->maxsize <= 0) return 0;
    static_assert(sizeof(msg_t) == 0x30, "msg_t must match src/qcommon/msg_mp.h");
    int outLen = 0;
    if (!Lin_GetRawPacket(net_from, net_message->data.get(), net_message->maxsize, &outLen)) {
        return 0;
    }
    net_message->cursize = outLen;
    net_message->readcount = 0;
    net_message->bit = 0;
    return 1;
}

void NET_Sleep(unsigned int msec) {
    // The main thread busy-waits here while the render thread starts the renderer; macOS only lets the main thread
    // create windows, so keep serving SDL's main-thread calls (Lin_CreateWindow) and the Cocoa run loop meanwhile.
    if (SDL_IsMainThread())
        SDL_PumpEvents();
    if (msec == 0) return;
    struct timespec ts{};
    ts.tv_sec = static_cast<time_t>(msec / 1000);
    ts.tv_nsec = static_cast<long>((msec % 1000) * 1000000L);
    nanosleep(&ts, nullptr);
}

int Sys_IsLANAddress(netadr_t adr) {
    if (adr.type == NA_LOOPBACK) return 1;
    if (adr.type != NA_IP) return 0;
    if (adr.ip[0] == 10) return 1;
    if (adr.ip[0] == 127) return 1;
    if (adr.ip[0] == 192 && adr.ip[1] == 168) return 1;
    if (adr.ip[0] == 172 && (adr.ip[1] >= 16 && adr.ip[1] <= 31)) return 1;
    return 0;
}

int Sys_SocketPool_GetPacket(netadr_t* net_from, msg_t* net_message) {
    return Sys_GetPacket(net_from, net_message);
}

void Sys_CheckForNATOverflow() {
}

bool Sys_StringToAdr(const char* s, netadr_t* a) {
    if (!s || !a) return false;

    char host[256];
    strncpy(host, s, sizeof(host) - 1);
    host[sizeof(host) - 1] = '\0';

    uint16_t port = 3074;
    if (char* colon = strchr(host, ':')) {
        *colon = '\0';
        port = static_cast<uint16_t>(atoi(colon + 1));
    }

    struct addrinfo hints{};
    hints.ai_family   = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;

    struct addrinfo* res = nullptr;
    if (getaddrinfo(host, nullptr, &hints, &res) != 0 || !res) {
        return false;
    }

    auto* sin = reinterpret_cast<struct sockaddr_in*>(res->ai_addr);
    sin->sin_port = htons(port);
    SockadrToNetadr(sin, a);
    freeaddrinfo(res);
    return true;
}