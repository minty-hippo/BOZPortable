#!/usr/bin/env python3
"""UDP rendezvous + authorized relay fallback for BO1Zombies P2P lobbies (room codes).

Messages ("\\xFF\\xFF\\xFF\\xFFBO1Z" + text, fields separated by "|"):
  REG|code|host name|map[|lan candidates]   a host keeps its room alive (every 10 s; rooms expire after 45 s)
  UNREG|code                                the host closed its room
  FIND|code[|lan candidates]                a player looks for a room
    -> to the player: PEER|C|host ip|host port|host's lan candidates
    -> to the host:   PEER|H|player ip|player port|player's lan candidates
    -> or, when no room has the code: NOROOM|code
LAN candidates ("ip:port,ip:port") let two players behind the same router reach each other directly.

Relay ("...BO1ZRLY\\0" + 4-byte IPv4 + 2-byte port + payload): forwarded between a host and a player that found
each other through FIND, with the sender's address in the header, for when no direct path can be punched.
"""

import socket
import struct
import sys
import time

MAGIC = b"\xff\xff\xff\xffBO1Z"
RLY_PREFIX = MAGIC + b"RLY\x00"  # 12 bytes
RLY_HEADER_LEN = 18              # 12B prefix + 4B IPv4 + 2B port

BIND_PORT = 3079
ROOM_TTL = 45.0
PAIR_TTL = 120.0

# code -> (host addr, host name, map, lan candidates, last REG time)
rooms: dict[str, tuple[tuple[str, int], str, str, str, float]] = {}
allowed_pairs: dict[tuple[tuple[str, int], tuple[str, int]], float] = {}


def pack_addr(addr: tuple[str, int]) -> bytes:
    return struct.pack("!4sH", socket.inet_aton(addr[0]), addr[1])


def unpack_addr(raw: bytes) -> tuple[str, int]:
    ip_bytes, port = struct.unpack("!4sH", raw)
    return socket.inet_ntoa(ip_bytes), port


def clean_candidates(text: str) -> str:
    """Only well-formed "ip:port" entries, at most 4 (they are passed on to the other side)."""
    out = []
    for entry in text.split(","):
        ip, _, port = entry.strip().rpartition(":")
        try:
            socket.inet_aton(ip)
            if 0 < int(port) < 65536 and ip.count(".") == 3:
                out.append(f"{ip}:{int(port)}")
        except (OSError, ValueError):
            continue
    return ",".join(out[:4])


def main() -> None:
    port = int(sys.argv[1]) if len(sys.argv) > 1 else BIND_PORT
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 512 * 1024)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, 512 * 1024)
    sock.bind(("0.0.0.0", port))
    print(f"[BO1Z Broker] Listening on UDP :{port} (signaling + relay)", flush=True)

    last_prune = time.monotonic()

    while True:
        try:
            data, addr = sock.recvfrom(2048)
        except ConnectionResetError:
            # Windows reports an ICMP "port unreachable" from an earlier send as an error on the next receive
            continue
        now = time.monotonic()

        if len(data) > RLY_HEADER_LEN and data.startswith(RLY_PREFIX):
            dst_addr = unpack_addr(data[12:18])
            pair = (addr, dst_addr)
            if pair in allowed_pairs:
                allowed_pairs[pair] = now
                allowed_pairs[(dst_addr, addr)] = now
                forwarded = RLY_PREFIX + pack_addr(addr) + data[RLY_HEADER_LEN:]
                try:
                    sock.sendto(forwarded, dst_addr)
                except OSError:
                    pass
            continue

        if now - last_prune > 10.0:
            last_prune = now
            for k in [k for k, v in rooms.items() if now - v[4] > ROOM_TTL]:
                del rooms[k]
            for p in [p for p, ts in allowed_pairs.items() if now - ts > PAIR_TTL]:
                del allowed_pairs[p]

        if not data.startswith(MAGIC):
            continue

        parts = data[len(MAGIC):].decode("utf-8", errors="ignore").split("|")
        cmd = parts[0] if parts else ""

        try:
            if cmd == "REG" and len(parts) >= 4:
                code, host_name, map_name = parts[1].upper(), parts[2], parts[3]
                lan = clean_candidates(parts[4]) if len(parts) >= 5 else ""
                if code not in rooms or rooms[code][0] != addr:
                    print(f"room {code}: {host_name} at {addr[0]}:{addr[1]} ({map_name})", flush=True)
                rooms[code] = (addr, host_name, map_name, lan, now)

            elif cmd == "UNREG" and len(parts) >= 2:
                code = parts[1].upper()
                if code in rooms and rooms[code][0] == addr:
                    del rooms[code]
                    print(f"room {code}: closed", flush=True)

            elif cmd == "FIND" and len(parts) >= 2:
                code = parts[1].upper()
                player_lan = clean_candidates(parts[2]) if len(parts) >= 3 else ""
                if code in rooms:
                    host_addr, _, _, host_lan, _ = rooms[code]
                    allowed_pairs[(host_addr, addr)] = now
                    allowed_pairs[(addr, host_addr)] = now
                    to_host = MAGIC + f"PEER|H|{addr[0]}|{addr[1]}|{player_lan}".encode()
                    to_client = MAGIC + f"PEER|C|{host_addr[0]}|{host_addr[1]}|{host_lan}".encode()
                    sock.sendto(to_host, host_addr)
                    sock.sendto(to_client, addr)
                else:
                    sock.sendto(MAGIC + f"NOROOM|{code}".encode(), addr)
        except OSError:
            continue


if __name__ == "__main__":
    main()
