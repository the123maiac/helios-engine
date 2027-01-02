#!/usr/bin/env python3
"""Zero-dependency UDP room relay server for Helios Engine multiplayer.

Usage:
  python tools/helios_relay.py --host 0.0.0.0 --port 7777

Protocol (UTF-8 UDP datagrams <= 1400 bytes):
  - JOIN:<ROOM>     Join/create a room. Server replies JOINED:<ROOM>:<peerId>
  - LEAVE           Leave the current room
  - __H_PING:<t>    Server echoes __H_PONG:<t> for RTT ping measurement
  - <any payload>   Relayed raw to every other active peer in the same room
"""
from __future__ import annotations

import argparse
import socket
import time
from dataclasses import dataclass


@dataclass
class Peer:
    peer_id: int
    addr: tuple[str, int]
    room: str
    last_seen: float


def run_relay(host: str, port: int, timeout_sec: float, max_rooms: int) -> None:
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.bind((host, port))
    sock.settimeout(0.5)

    actual_host, actual_port = sock.getsockname()
    print(f"[Helios Relay] Listening on {actual_host}:{actual_port} (timeout={timeout_sec}s, maxRooms={max_rooms})", flush=True)

    peers: dict[tuple[str, int], Peer] = {}
    rooms: dict[str, set[tuple[str, int]]] = {}
    next_id = 1
    last_prune = time.monotonic()

    def leave_room(addr: tuple[str, int]) -> None:
        peer = peers.pop(addr, None)
        if not peer:
            return
        members = rooms.get(peer.room)
        if members:
            members.discard(addr)
            if not members:
                rooms.pop(peer.room, None)

    try:
        while True:
            now = time.monotonic()
            if now - last_prune >= 2.0:
                last_prune = now
                stale = [addr for addr, p in peers.items() if (now - p.last_seen) > timeout_sec]
                for addr in stale:
                    leave_room(addr)

            try:
                data, addr = sock.recvfrom(1500)
            except socket.timeout:
                continue
            except OSError:
                continue

            if not data or len(data) > 1400:
                continue

            text = data.decode("utf-8", errors="ignore")

            if text.startswith("__H_PING:"):
                pong = ("__H_PONG:" + text[9:]).encode("utf-8")
                sock.sendto(pong, addr)
                if addr in peers:
                    peers[addr].last_seen = now
                continue

            if text.startswith("JOIN:"):
                room = text[5:].strip()[:32]
                if not room:
                    sock.sendto(b"ERR:EMPTY_ROOM", addr)
                    continue
                if room not in rooms and len(rooms) >= max_rooms:
                    sock.sendto(b"ERR:MAX_ROOMS", addr)
                    continue
                leave_room(addr)
                peer = Peer(peer_id=next_id, addr=addr, room=room, last_seen=now)
                next_id += 1
                peers[addr] = peer
                rooms.setdefault(room, set()).add(addr)
                sock.sendto(f"JOINED:{room}:{peer.peer_id}".encode("utf-8"), addr)
                continue

            if text == "LEAVE":
                leave_room(addr)
                continue

            peer = peers.get(addr)
            if not peer:
                continue
            peer.last_seen = now
            for dst in list(rooms.get(peer.room, ())):
                if dst != addr:
                    try:
                        sock.sendto(data, dst)
                    except OSError:
                        pass
    except KeyboardInterrupt:
        print("[Helios Relay] Shutting down.", flush=True)
    finally:
        sock.close()


def main() -> int:
    parser = argparse.ArgumentParser(description="Helios Engine zero-dependency UDP room relay server")
    parser.add_argument("--host", default="0.0.0.0", help="Bind IP address (default: 0.0.0.0)")
    parser.add_argument("--port", type=int, default=7777, help="Bind UDP port (default: 7777)")
    parser.add_argument("--timeout", type=float, default=15.0, help="Peer idle timeout in seconds (default: 15)")
    parser.add_argument("--max-rooms", type=int, default=64, help="Maximum simultaneous rooms (default: 64)")
    args = parser.parse_args()
    run_relay(args.host, args.port, args.timeout, args.max_rooms)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
