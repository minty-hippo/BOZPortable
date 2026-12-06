#!/usr/bin/env python3
"""UDP rendezvous + authorized relay fallback for BO1Zombies P2P lobbies."""

import socket
import struct
import time

MAGIC = b"\xff\xff\xff\xffBO1Z"
RLY_PREFIX = MAGIC + b"RLY\x00"  # 12 bytes
RLY_HEADER_LEN = 18              # 12B prefix + 4B IPv4 + 2B port

BIND_PORT = 3079
ROOM_TTL = 45.0
PAIR_TTL = 120.0

rooms: dict[str, tuple[tuple[str, int], str, str, float]] = {}
allowed_pairs: dict[tuple[tuple[str, int], tuple[str, int]], float] = {}


def pack_addr(addr: tuple[str, int]) -> bytes:
    return struct.pack("!4sH", socket.inet_aton(addr[0]), addr[1])


def unpack_addr(raw: bytes) -> tuple[str, int]:
    ip_bytes, port = struct.unpack("!4sH", raw)
    return socket.inet_ntoa(ip_bytes), port


def main() -> None:
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 512 * 1024)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, 512 * 1024)
    sock.bind(("0.0.0.0", BIND_PORT))
    print(f"[BO1Z Broker] Listening on UDP :{BIND_PORT} (signaling + relay)")

    last_prune = time.monotonic()

    while True:
        data, addr = sock.recvfrom(2048)
        now = time.monotonic()

        if len(data) > RLY_HEADER_LEN and data.startswith(RLY_PREFIX):
            dst_addr = unpack_addr(data[12:18])
            pair = (addr, dst_addr)
            if pair in allowed_pairs:
                allowed_pairs[pair] = now
                allowed_pairs[(dst_addr, addr)] = now
                forwarded = RLY_PREFIX + pack_addr(addr) + data[RLY_HEADER_LEN:]
                sock.sendto(forwarded, dst_addr)
            continue

        if now - last_prune > 10.0:
            last_prune = now
            for k in [k for k, v in rooms.items() if now - v[3] > ROOM_TTL]:
                del rooms[k]
            for p in [p for p, ts in allowed_pairs.items() if now - ts > PAIR_TTL]:
                del allowed_pairs[p]

        if not data.startswith(MAGIC):
            continue

        parts = data[len(MAGIC):].decode("utf-8", errors="ignore").split("|")
        cmd = parts[0] if parts else ""

        if cmd == "REG" and len(parts) >= 4:
            code, host_name, map_name = parts[1].upper(), parts[2], parts[3]
            rooms[code] = (addr, host_name, map_name, now)

        elif cmd == "FIND" and len(parts) >= 2:
            code = parts[1].upper()
            if code in rooms:
                host_addr, _, _, _ = rooms[code]
                allowed_pairs[(host_addr, addr)] = now
                allowed_pairs[(addr, host_addr)] = now

                to_host = MAGIC + f"PEER|H|{addr[0]}|{addr[1]}".encode()
                to_client = MAGIC + f"PEER|C|{host_addr[0]}|{host_addr[1]}".encode()
                sock.sendto(to_host, host_addr)
                sock.sendto(to_client, addr)


if __name__ == "__main__":
    main()