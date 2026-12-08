// BOZportable launcher: online hosting without a separate server.
//
// The host learns its public address with STUN (asked from the lobby socket itself, so the NAT mapping found is the
// one friends will use) and asks its router to forward the lobby port (UPnP IGD, then NAT-PMP). The room code is
// that public address, encoded: a friend's launcher decodes it and connects straight to the host.
#pragma once

#include <portable/net_compat.h>

#include <cstdint>
#include <string>
#include <vector>

namespace bo1l::nat
{
// router port forwarding, run on a thread of its own (discovery and the SOAP calls block)
struct Mapping
{
    bool done = false;       // the attempt has finished (mapped or not)
    bool mapped = false;     // the router forwards externalPort to our lobby port
    std::string method;      // "UPnP", "NAT-PMP"
    uint32_t externalIp = 0; // network order, 0 = unknown (the router did not say)
    uint16_t externalPort = 0;
    std::string note; // why it failed, for the log / UI
};
void StartMapping(uint16_t localPort); // replaces any earlier mapping
void StopMapping();                    // removes the forward from the router
Mapping GetMapping();

// STUN (RFC 5389) from the caller's socket
std::vector<sockaddr_in> ResolveStunServers(); // blocking (DNS): call from a worker thread
size_t BuildStunRequest(uint8_t out[20], uint8_t txid[12]);
bool IsStun(const uint8_t *d, int n);
bool ParseStunResponse(const uint8_t *d, int n, const uint8_t txid[12], sockaddr_in *mapped);

// room codes that are a public IPv4 address and port: "XXXXX-XXXXX"
std::string EncodeCode(uint32_t ipNetOrder, uint16_t port);
bool DecodeCode(const std::string &code, sockaddr_in *out); // false: not an address code
std::string NormalizeCode(const std::string &code);         // upper case, no spaces / dashes
} // namespace bo1l::nat
