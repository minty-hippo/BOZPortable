// BOZportable launcher: STUN, router port forwarding (UPnP IGD / NAT-PMP) and address room codes (launcher_nat.h).
#include "launcher_nat.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <random>
#include <thread>

#if !defined(_WIN32)
#include <unistd.h>
#define closesocket close
typedef int SOCKET;
#define INVALID_SOCKET (-1)
#endif

namespace bo1l::net
{
void LogLine(const char *line);
}

namespace bo1l::nat
{
namespace
{
void Log(const std::string &s)
{
    net::LogLine(s.c_str());
}

void SetTimeout(SOCKET s, int ms)
{
#if defined(_WIN32)
    DWORD t = (DWORD)ms;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char *>(&t), sizeof(t));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char *>(&t), sizeof(t));
#else
    timeval tv{ ms / 1000, (ms % 1000) * 1000 };
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
#endif
}

std::string Lower(std::string s)
{
    for (char &c : s)
        c = (char)tolower((unsigned char)c);
    return s;
}

std::string IpText(uint32_t ipNet)
{
    in_addr a;
    a.s_addr = ipNet;
    char b[INET_ADDRSTRLEN] = {};
    inet_ntop(AF_INET, &a, b, sizeof(b));
    return b;
}

// ---- HTTP (just enough for UPnP: one request, read until the peer closes)
bool HttpRequest(const std::string &host, int port, const std::string &request, std::string *response,
                 uint32_t *localIp = nullptr)
{
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, host.c_str(), &a.sin_addr) != 1)
        return false;
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET)
        return false;
    SetTimeout(s, 3000);
    if (connect(s, reinterpret_cast<sockaddr *>(&a), sizeof(a)) != 0)
    {
        closesocket(s);
        return false;
    }
    if (localIp)
    {
        sockaddr_in me{};
        socklen_t_compat len = sizeof(me);
        if (getsockname(s, reinterpret_cast<sockaddr *>(&me), &len) == 0)
            *localIp = me.sin_addr.s_addr;
    }
    size_t sent = 0;
    while (sent < request.size())
    {
        const int n = (int)send(s, request.data() + sent, (int)(request.size() - sent), 0);
        if (n <= 0)
        {
            closesocket(s);
            return false;
        }
        sent += (size_t)n;
    }
    response->clear();
    char buf[4096];
    for (;;)
    {
        const int n = (int)recv(s, buf, sizeof(buf), 0);
        if (n <= 0)
            break;
        response->append(buf, (size_t)n);
        if (response->size() > 256 * 1024)
            break;
    }
    closesocket(s);
    return !response->empty();
}

// "http://192.168.1.1:5000/desc.xml" -> host, port, path
bool SplitUrl(const std::string &url, std::string *host, int *port, std::string *path)
{
    const std::string pre = "http://";
    if (Lower(url.substr(0, pre.size())) != pre)
        return false;
    const size_t hostStart = pre.size();
    const size_t slash = url.find('/', hostStart);
    const std::string hp = url.substr(hostStart, slash == std::string::npos ? std::string::npos : slash - hostStart);
    *path = slash == std::string::npos ? "/" : url.substr(slash);
    const size_t colon = hp.find(':');
    *host = hp.substr(0, colon);
    *port = colon == std::string::npos ? 80 : atoi(hp.c_str() + colon + 1);
    return !host->empty() && *port > 0;
}

std::string XmlValue(const std::string &xml, const std::string &tag, size_t from = 0, size_t *at = nullptr)
{
    // case-insensitive, any namespace prefix: <...tag>value</...tag>
    const std::string lx = Lower(xml), lt = Lower(tag);
    size_t p = from;
    while ((p = lx.find(lt, p)) != std::string::npos)
    {
        const size_t lt0 = lx.rfind('<', p);
        if (lt0 != std::string::npos && lx[p + lt.size()] == '>' && lx.find('>', lt0) == p + lt.size() &&
            lx[lt0 + 1] != '/')
        {
            const size_t start = p + lt.size() + 1;
            const size_t end = lx.find("</", start);
            if (end == std::string::npos)
                return "";
            if (at)
                *at = end;
            std::string v = xml.substr(start, end - start);
            while (!v.empty() && isspace((unsigned char)v.back()))
                v.pop_back();
            while (!v.empty() && isspace((unsigned char)v.front()))
                v.erase(v.begin());
            return v;
        }
        p += lt.size();
    }
    return "";
}

// ---- UPnP IGD
struct Igd
{
    std::string host;
    int port = 0;
    std::string controlPath;
    std::string serviceType;
    uint32_t localIp = 0;
};

bool SoapCall(const Igd &g, const std::string &action, const std::string &args, std::string *response)
{
    const std::string body = "<?xml version=\"1.0\"?>\r\n"
                             "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
                             "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\"><s:Body>"
                             "<u:" + action + " xmlns:u=\"" + g.serviceType + "\">" + args + "</u:" + action +
                             "></s:Body></s:Envelope>\r\n";
    const std::string req = "POST " + g.controlPath + " HTTP/1.1\r\n"
                            "Host: " + g.host + ":" + std::to_string(g.port) + "\r\n"
                            "Content-Type: text/xml; charset=\"utf-8\"\r\n"
                            "SOAPAction: \"" + g.serviceType + "#" + action + "\"\r\n"
                            "Connection: close\r\n"
                            "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
    if (!HttpRequest(g.host, g.port, req, response))
        return false;
    return response->find(" 200 ") != std::string::npos && response->find(" 200 ") < 16;
}

bool FindIgd(Igd *out, std::string *note)
{
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET)
    {
        *note = "no socket";
        return false;
    }
    SetTimeout(s, 700);
    sockaddr_in mc{};
    mc.sin_family = AF_INET;
    mc.sin_port = htons(1900);
    inet_pton(AF_INET, "239.255.255.250", &mc.sin_addr);
    const char *targets[] = { "urn:schemas-upnp-org:device:InternetGatewayDevice:1",
                              "urn:schemas-upnp-org:service:WANIPConnection:1",
                              "urn:schemas-upnp-org:device:InternetGatewayDevice:2" };
    std::vector<std::string> locations;
    for (int round = 0; round < 2 && locations.empty(); ++round)
    {
        for (const char *t : targets)
        {
            const std::string msg = std::string("M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\n"
                                                "MAN: \"ssdp:discover\"\r\nMX: 1\r\nST: ") + t + "\r\n\r\n";
            sendto(s, msg.data(), (int)msg.size(), 0, reinterpret_cast<sockaddr *>(&mc), sizeof(mc));
        }
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
        while (std::chrono::steady_clock::now() < until)
        {
            char buf[2048];
            const int n = (int)recv(s, buf, sizeof(buf) - 1, 0);
            if (n <= 0)
                continue;
            buf[n] = 0;
            const std::string r = buf, lr = Lower(r);
            const size_t p = lr.find("\nlocation:");
            if (p == std::string::npos)
                continue;
            size_t v = p + 10;
            while (v < r.size() && r[v] == ' ')
                ++v;
            const size_t e = r.find_first_of("\r\n", v);
            const std::string loc = r.substr(v, e - v);
            if (std::find(locations.begin(), locations.end(), loc) == locations.end())
                locations.push_back(loc);
        }
    }
    closesocket(s);
    if (locations.empty())
    {
        *note = "no UPnP router answered";
        return false;
    }
    for (const std::string &loc : locations)
    {
        std::string host, path;
        int port = 0;
        if (!SplitUrl(loc, &host, &port, &path))
            continue;
        std::string resp;
        uint32_t localIp = 0;
        const std::string req = "GET " + path + " HTTP/1.1\r\nHost: " + host + ":" + std::to_string(port) +
                                "\r\nConnection: close\r\n\r\n";
        if (!HttpRequest(host, port, req, &resp, &localIp))
            continue;
        // the WAN connection service (IP, else PPP) and its control URL
        const char *services[] = { "urn:schemas-upnp-org:service:WANIPConnection:2",
                                   "urn:schemas-upnp-org:service:WANIPConnection:1",
                                   "urn:schemas-upnp-org:service:WANPPPConnection:1" };
        for (const char *svc : services)
        {
            const size_t at = resp.find(svc);
            if (at == std::string::npos)
                continue;
            const std::string control = XmlValue(resp, "controlURL", at);
            if (control.empty())
                continue;
            out->host = host;
            out->port = port;
            out->serviceType = svc;
            out->localIp = localIp;
            if (Lower(control.substr(0, 7)) == "http://")
            {
                std::string h2;
                int p2;
                SplitUrl(control, &h2, &p2, &out->controlPath);
            }
            else
                out->controlPath = control[0] == '/' ? control : "/" + control;
            return true;
        }
    }
    *note = "the UPnP router offers no WAN connection service";
    return false;
}

// ---- NAT-PMP (RFC 6886): the gateway is guessed as .1 / .254 of our LAN address
bool NatPmp(uint32_t localIp, uint16_t localPort, uint32_t *extIp, uint16_t *extPort, std::string *note,
            bool remove = false)
{
    const uint32_t h = ntohl(localIp);
    const uint32_t gateways[] = { htonl((h & 0xFFFFFF00u) | 1u), htonl((h & 0xFFFFFF00u) | 254u) };
    for (uint32_t gw : gateways)
    {
        SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (s == INVALID_SOCKET)
            continue;
        SetTimeout(s, 600);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons(5351);
        a.sin_addr.s_addr = gw;
        // map UDP: version 0, opcode 1, reserved, internal port, suggested external port, lifetime
        uint8_t req[12] = { 0, 1, 0, 0 };
        const uint16_t ip = htons(localPort);
        memcpy(req + 4, &ip, 2);
        memcpy(req + 6, remove ? "\0\0" : reinterpret_cast<const char *>(&ip), 2);
        const uint32_t life = htonl(remove ? 0u : 7200u);
        memcpy(req + 8, &life, 4);
        bool ok = false;
        for (int attempt = 0; attempt < 2 && !ok; ++attempt)
        {
            sendto(s, reinterpret_cast<const char *>(req), sizeof(req), 0, reinterpret_cast<sockaddr *>(&a), sizeof(a));
            uint8_t resp[16];
            const int n = (int)recv(s, reinterpret_cast<char *>(resp), sizeof(resp), 0);
            if (n >= 16 && resp[1] == 129 && resp[2] == 0 && resp[3] == 0)
            {
                uint16_t ep;
                memcpy(&ep, resp + 10, 2);
                *extPort = ntohs(ep);
                ok = true;
            }
        }
        if (ok && !remove)
        {
            // the public address: opcode 0
            const uint8_t q[2] = { 0, 0 };
            sendto(s, reinterpret_cast<const char *>(q), 2, 0, reinterpret_cast<sockaddr *>(&a), sizeof(a));
            uint8_t resp[12];
            const int n = (int)recv(s, reinterpret_cast<char *>(resp), sizeof(resp), 0);
            if (n >= 12 && resp[1] == 128 && resp[3] == 0)
                memcpy(extIp, resp + 8, 4);
        }
        closesocket(s);
        if (ok)
            return true;
    }
    *note = "no NAT-PMP gateway answered";
    return false;
}

// ---- the mapping thread
std::mutex g_mx;
Mapping g_state;
std::thread g_thread;
std::atomic<bool> g_cancel{ false };
Igd g_igd;
bool g_igdMapped = false, g_pmpMapped = false;
uint32_t g_pmpLocalIp = 0;
uint16_t g_mappedLocal = 0, g_mappedExternal = 0;

void Unmap()
{
    if (g_igdMapped)
    {
        std::string r;
        SoapCall(g_igd, "DeletePortMapping",
                 "<NewRemoteHost></NewRemoteHost><NewExternalPort>" + std::to_string(g_mappedExternal) +
                     "</NewExternalPort><NewProtocol>UDP</NewProtocol>",
                 &r);
        Log("router: UDP port " + std::to_string(g_mappedExternal) + " forward removed (UPnP)");
        g_igdMapped = false;
    }
    if (g_pmpMapped)
    {
        uint32_t ip = 0;
        uint16_t port = 0;
        std::string note;
        NatPmp(g_pmpLocalIp, g_mappedLocal, &ip, &port, &note, true);
        Log("router: UDP port forward removed (NAT-PMP)");
        g_pmpMapped = false;
    }
}

void MappingThread(uint16_t localPort)
{
    Mapping m;
    std::string why;
    Igd igd;
    if (FindIgd(&igd, &why))
    {
        // forward the same external port when it is free, else the next ones
        for (int i = 0; i < 8 && !m.mapped && !g_cancel; ++i)
        {
            const uint16_t ext = (uint16_t)(localPort + i);
            std::string r;
            for (int lease : { 7200, 0 }) // some routers only accept permanent leases
            {
                const std::string args = "<NewRemoteHost></NewRemoteHost><NewExternalPort>" + std::to_string(ext) +
                                         "</NewExternalPort><NewProtocol>UDP</NewProtocol><NewInternalPort>" +
                                         std::to_string(localPort) + "</NewInternalPort><NewInternalClient>" +
                                         IpText(igd.localIp) + "</NewInternalClient><NewEnabled>1</NewEnabled>"
                                         "<NewPortMappingDescription>BOZportable lobby</NewPortMappingDescription>"
                                         "<NewLeaseDuration>" + std::to_string(lease) + "</NewLeaseDuration>";
                if (SoapCall(igd, "AddPortMapping", args, &r))
                {
                    m.mapped = true;
                    m.method = "UPnP";
                    m.externalPort = ext;
                    break;
                }
                if (r.find("718") != std::string::npos) // ConflictInMappingEntry: try the next port
                    break;
            }
        }
        if (m.mapped)
        {
            std::string r;
            if (SoapCall(igd, "GetExternalIPAddress", "", &r))
            {
                const std::string ip = XmlValue(r, "NewExternalIPAddress");
                in_addr a{};
                if (inet_pton(AF_INET, ip.c_str(), &a) == 1)
                    m.externalIp = a.s_addr;
            }
            std::lock_guard<std::mutex> lk(g_mx);
            g_igd = igd;
            g_igdMapped = true;
            g_mappedLocal = localPort;
            g_mappedExternal = m.externalPort;
        }
        else
            why = "the UPnP router refused the port forward";
    }
    if (!m.mapped && !g_cancel)
    {
        // NAT-PMP / Apple routers: our LAN address from the route to the internet
        uint32_t lan = igd.localIp;
        if (!lan)
        {
            SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
            sockaddr_in pub{};
            pub.sin_family = AF_INET;
            pub.sin_port = htons(53);
            inet_pton(AF_INET, "8.8.8.8", &pub.sin_addr);
            if (s != INVALID_SOCKET && connect(s, reinterpret_cast<sockaddr *>(&pub), sizeof(pub)) == 0)
            {
                sockaddr_in me{};
                socklen_t_compat len = sizeof(me);
                if (getsockname(s, reinterpret_cast<sockaddr *>(&me), &len) == 0)
                    lan = me.sin_addr.s_addr;
            }
            if (s != INVALID_SOCKET)
                closesocket(s);
        }
        std::string pmpWhy;
        uint32_t ip = 0;
        uint16_t port = 0;
        if (lan && NatPmp(lan, localPort, &ip, &port, &pmpWhy))
        {
            m.mapped = true;
            m.method = "NAT-PMP";
            m.externalIp = ip;
            m.externalPort = port;
            std::lock_guard<std::mutex> lk(g_mx);
            g_pmpMapped = true;
            g_pmpLocalIp = lan;
            g_mappedLocal = localPort;
            g_mappedExternal = port;
        }
        else
            why += why.empty() ? pmpWhy : "; " + pmpWhy;
    }
    m.done = true;
    m.note = m.mapped ? "" : why;
    Log(m.mapped ? "router: UDP port " + std::to_string(m.externalPort) + " forwarded to our lobby port " +
                       std::to_string(localPort) + " (" + m.method + ")"
                 : "router: no port forward (" + why + ")");
    std::lock_guard<std::mutex> lk(g_mx);
    g_state = m;
}
} // namespace

void StartMapping(uint16_t localPort)
{
    StopMapping();
    {
        std::lock_guard<std::mutex> lk(g_mx);
        g_state = Mapping();
    }
    g_cancel = false;
    g_thread = std::thread(MappingThread, localPort);
}

void StopMapping()
{
    g_cancel = true;
    if (g_thread.joinable())
        g_thread.join();
    std::lock_guard<std::mutex> lk(g_mx);
    Unmap();
    g_state = Mapping();
}

Mapping GetMapping()
{
    std::lock_guard<std::mutex> lk(g_mx);
    return g_state;
}

// ---- STUN
std::vector<sockaddr_in> ResolveStunServers()
{
    const char *servers[][2] = { { "stun.l.google.com", "19302" },
                                 { "stun1.l.google.com", "19302" },
                                 { "stun.cloudflare.com", "3478" } };
    std::vector<sockaddr_in> out;
    for (auto &sv : servers)
    {
        addrinfo hints{};
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_DGRAM;
        addrinfo *res = nullptr;
        if (getaddrinfo(sv[0], sv[1], &hints, &res) == 0 && res)
        {
            out.push_back(*reinterpret_cast<sockaddr_in *>(res->ai_addr));
            freeaddrinfo(res);
        }
    }
    return out;
}

size_t BuildStunRequest(uint8_t out[20], uint8_t txid[12])
{
    static std::mt19937 rng{ std::random_device{}() };
    for (int i = 0; i < 12; ++i)
        txid[i] = (uint8_t)rng();
    out[0] = 0x00;
    out[1] = 0x01; // Binding Request
    out[2] = out[3] = 0;
    out[4] = 0x21;
    out[5] = 0x12;
    out[6] = 0xA4;
    out[7] = 0x42; // magic cookie
    memcpy(out + 8, txid, 12);
    return 20;
}

bool IsStun(const uint8_t *d, int n)
{
    return n >= 20 && (d[0] & 0xC0) == 0 && d[4] == 0x21 && d[5] == 0x12 && d[6] == 0xA4 && d[7] == 0x42;
}

bool ParseStunResponse(const uint8_t *d, int n, const uint8_t txid[12], sockaddr_in *mapped)
{
    if (!IsStun(d, n) || d[0] != 0x01 || d[1] != 0x01 || memcmp(d + 8, txid, 12) != 0)
        return false;
    const int len = (d[2] << 8) | d[3];
    int p = 20;
    bool found = false;
    while (p + 4 <= 20 + len && p + 4 <= n)
    {
        const int type = (d[p] << 8) | d[p + 1];
        const int alen = (d[p + 2] << 8) | d[p + 3];
        const uint8_t *v = d + p + 4;
        if (p + 4 + alen > n)
            break;
        if ((type == 0x0020 || type == 0x0001) && alen >= 8 && v[1] == 0x01)
        {
            uint16_t port = (uint16_t)((v[2] << 8) | v[3]);
            uint8_t ip[4] = { v[4], v[5], v[6], v[7] };
            if (type == 0x0020) // XOR-MAPPED-ADDRESS
            {
                port ^= 0x2112;
                const uint8_t cookie[4] = { 0x21, 0x12, 0xA4, 0x42 };
                for (int i = 0; i < 4; ++i)
                    ip[i] ^= cookie[i];
            }
            mapped->sin_family = AF_INET;
            mapped->sin_port = htons(port);
            memcpy(&mapped->sin_addr.s_addr, ip, 4);
            found = true;
            if (type == 0x0020)
                break;
        }
        p += 4 + ((alen + 3) & ~3);
    }
    return found;
}

// ---- address codes: 48 bits (IPv4 + port), lightly scrambled, as 10 Crockford base-32 characters
namespace
{
const char *kAlphabet = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";
const uint64_t kScramble = 0x5A3C96E1B7D2ull;

uint64_t Mix48(uint64_t v, bool undo)
{
    // a reversible shuffle so neighbouring addresses do not give look-alike codes (not security)
    const uint64_t mask = (1ull << 48) - 1;
    if (!undo)
    {
        v ^= kScramble;
        v = ((v << 19) | (v >> 29)) & mask;
        v ^= (v >> 24) & 0xFFFFFFull;
        return v & mask;
    }
    v ^= (v >> 24) & 0xFFFFFFull;
    v = ((v >> 19) | (v << 29)) & mask;
    return (v ^ kScramble) & mask;
}
} // namespace

std::string NormalizeCode(const std::string &code)
{
    std::string out;
    for (char c : code)
    {
        if (c == '-' || c == ' ' || c == '\t')
            continue;
        c = (char)toupper((unsigned char)c);
        // Crockford: O -> 0, I / L -> 1
        if (c == 'O')
            c = '0';
        else if (c == 'I' || c == 'L')
            c = '1';
        out += c;
    }
    return out;
}

std::string EncodeCode(uint32_t ipNetOrder, uint16_t port, uint32_t key)
{
    // the scrambled address (48 bits) in 10 characters, then the join key (20 bits) in 4
    const uint64_t addr = Mix48(((uint64_t)ntohl(ipNetOrder) << 16) | port, false);
    // the key is folded with the address so it does not read as a separate, constant-looking group
    const uint32_t k = (key ^ (uint32_t)(addr * 0x9E3779B1u >> 12)) & 0xFFFFFu;
    std::string s(14, '0');
    for (int i = 9; i >= 0; --i)
        s[(size_t)i] = kAlphabet[(addr >> ((9 - i) * 5)) & 31];
    for (int i = 3; i >= 0; --i)
        s[(size_t)(10 + i)] = kAlphabet[(k >> ((3 - i) * 5)) & 31];
    return s.substr(0, 5) + "-" + s.substr(5, 5) + "-" + s.substr(10);
}

bool DecodeCode(const std::string &code, sockaddr_in *out, uint32_t *key)
{
    const std::string s = NormalizeCode(code);
    if (s.size() != 14)
        return false;
    uint64_t addr = 0;
    uint32_t k = 0;
    for (size_t i = 0; i < 14; ++i)
    {
        const char *p = strchr(kAlphabet, s[i]);
        if (!p || !*p)
            return false;
        if (i < 10)
            addr = (addr << 5) | (uint64_t)(p - kAlphabet);
        else
            k = (k << 5) | (uint32_t)(p - kAlphabet);
    }
    if (addr >> 48)
        return false;
    *key = (k ^ (uint32_t)(addr * 0x9E3779B1u >> 12)) & 0xFFFFFu;
    addr = Mix48(addr, true);
    out->sin_family = AF_INET;
    out->sin_addr.s_addr = htonl((uint32_t)(addr >> 16));
    out->sin_port = htons((uint16_t)(addr & 0xFFFF));
    return out->sin_port != 0 && out->sin_addr.s_addr != 0;
}
} // namespace bo1l::nat
