#!/usr/bin/env python3
"""Zero-dependency headless UDP dedicated server for Helios Engine multiplayer.

Implements the Helios `UdpNetState` wire conventions (`__H_PING:<t>` /
`__H_PONG:<t>`, non-blocking UDP datagrams <= 1400 bytes), accepts client state
packets in either CSV or JSON format, runs a fixed-tick loop with 3D spatial
interest management, prunes stale clients after 10.0s, and writes exact server
metrics JSON atomically every second and on graceful exit.

Client state packet formats:
  CSV : POS:<clientId>:<seq>:<x>:<y>:<z>:<yaw>
  JSON: {"type":"pos","id":...,"seq":...,"x":...,"y":...,"z":...,"yaw":...}

Usage:
  python tools/helios_server.py --host 127.0.0.1 --port 7777 --tick 60 \
      --interest-radius 150.0 --max-clients 64 --duration 0 \
      --metrics-out server_metrics.json
"""
from __future__ import annotations

import argparse
import json
import math
import os
import re
import select
import signal
import socket
import sys
import time
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any

MAX_DATAGRAM_BYTES = 1400
RECV_BUFFER_BYTES = 2048
CLIENT_TIMEOUT_SEC = 10.0
PING_INTERVAL_SEC = 1.0
METRICS_FLUSH_INTERVAL_SEC = 1.0
PING_TOKEN_MAX_AGE_SEC = 10.0

_SAFE_ID_RE = re.compile(r"[^A-Za-z0-9_.-]+")


def sanitize_client_id(raw: Any, fallback: str) -> str:
    text = str(raw).strip() if raw is not None else ""
    cleaned = _SAFE_ID_RE.sub("_", text).strip("_")
    if not cleaned:
        return fallback
    return cleaned[:32]


def parse_pos_packet(text: str) -> tuple[str, int, float, float, float, float] | None:
    """Parse CSV or JSON client position packet. Returns (id, seq, x, y, z, yaw)."""
    stripped = text.strip()
    if not stripped:
        return None

    if stripped.startswith("POS:"):
        parts = stripped.split(":")
        if len(parts) < 7:
            return None
        try:
            cid = sanitize_client_id(parts[1], "")
            if not cid:
                return None
            seq = int(parts[2])
            x = float(parts[3])
            y = float(parts[4])
            z = float(parts[5])
            yaw = float(parts[6])
        except ValueError:
            return None
        if not (math.isfinite(x) and math.isfinite(y) and math.isfinite(z) and math.isfinite(yaw)):
            return None
        return cid, seq, x, y, z, yaw

    if stripped.startswith("{"):
        try:
            obj = json.loads(stripped)
        except json.JSONDecodeError:
            return None
        if not isinstance(obj, dict):
            return None
        msg_type = str(obj.get("type", "")).lower()
        if msg_type != "pos":
            return None
        cid = sanitize_client_id(obj.get("id"), "")
        if not cid:
            return None
        try:
            seq = int(obj.get("seq", 0))
            x = float(obj["x"])
            y = float(obj["y"])
            z = float(obj["z"])
            yaw = float(obj.get("yaw", 0.0))
        except (KeyError, TypeError, ValueError):
            return None
        if not (math.isfinite(x) and math.isfinite(y) and math.isfinite(z) and math.isfinite(yaw)):
            return None
        return cid, seq, x, y, z, yaw

    return None


@dataclass
class ClientState:
    client_id: str
    addr: tuple[str, int]
    seq: int = 0
    x: float = 0.0
    y: float = 0.0
    z: float = 0.0
    yaw: float = 0.0
    has_pos: bool = False
    last_seen: float = 0.0
    last_ping_sent: float = 0.0
    packets_in: int = 0
    packets_out: int = 0
    bytes_in: int = 0
    bytes_out: int = 0
    interest_culled: int = 0
    rtt_ms: float = 0.0
    has_rtt: bool = False
    pending_pings: dict[str, float] = field(default_factory=dict)


class HeliosDedicatedServer:
    def __init__(
        self,
        host: str,
        port: int,
        tick_hz: int,
        interest_radius: float,
        max_clients: int,
        duration: float,
        metrics_out: str | None,
    ) -> None:
        self.host = host
        self.port = port
        self.tick_hz = max(1, int(tick_hz))
        self.tick_dt = 1.0 / float(self.tick_hz)
        self.interest_radius = max(0.0, float(interest_radius))
        self.interest_radius_sq = self.interest_radius * self.interest_radius
        self.max_clients = max(1, int(max_clients))
        self.duration = max(0.0, float(duration))
        self.metrics_out = Path(metrics_out) if metrics_out else None

        self.sock: socket.socket | None = None
        self.actual_host = host
        self.actual_port = port

        self.clients: dict[tuple[str, int], ClientState] = {}
        self.clients_peak = 0
        self.packets_in = 0
        self.packets_out = 0
        self.bytes_in = 0
        self.bytes_out = 0
        self.interest_culled = 0
        self.ping_seq = 0
        self.start_time = 0.0
        self.running = False
        self._last_metrics_flush = 0.0

    def _send_bytes(
        self,
        payload: bytes,
        addr: tuple[str, int],
        client: ClientState | None = None,
    ) -> bool:
        if self.sock is None or not payload or len(payload) > MAX_DATAGRAM_BYTES:
            return False
        try:
            sent = self.sock.sendto(payload, addr)
        except OSError:
            return False
        if sent <= 0:
            return False
        self.packets_out += 1
        self.bytes_out += sent
        if client is not None:
            client.packets_out += 1
            client.bytes_out += sent
        return True

    def _build_metrics(self, now: float) -> dict[str, Any]:
        uptime = max(0.0, now - self.start_time) if self.start_time > 0.0 else 0.0
        bw_kbps = 0.0
        if uptime > 1e-6:
            bw_kbps = ((self.bytes_in + self.bytes_out) / 1024.0) / uptime

        rtt_samples = [c.rtt_ms for c in self.clients.values() if c.has_rtt]
        avg_rtt_ms = (sum(rtt_samples) / len(rtt_samples)) if rtt_samples else 0.0

        clients_obj: dict[str, dict[str, Any]] = {}
        for c in self.clients.values():
            key = c.client_id
            if key in clients_obj:
                key = f"{c.client_id}@{c.addr[0]}:{c.addr[1]}"
            clients_obj[key] = {
                "addr": f"{c.addr[0]}:{c.addr[1]}",
                "seq": c.seq,
                "pos": [round(c.x, 4), round(c.y, 4), round(c.z, 4)],
                "yaw": round(c.yaw, 4),
                "packetsIn": c.packets_in,
                "packetsOut": c.packets_out,
                "bytesIn": c.bytes_in,
                "bytesOut": c.bytes_out,
                "interestCulled": c.interest_culled,
                "rttMs": round(c.rtt_ms, 3),
                "lastSeenAgoSec": round(max(0.0, now - c.last_seen), 3),
            }

        return {
            "server": "helios_server",
            "port": self.actual_port,
            "tickHz": self.tick_hz,
            "interestRadiusM": self.interest_radius,
            "clientsPeak": self.clients_peak,
            "clientsActive": len(self.clients),
            "packetsIn": self.packets_in,
            "packetsOut": self.packets_out,
            "bytesIn": self.bytes_in,
            "bytesOut": self.bytes_out,
            "bandwidthKBps": round(bw_kbps, 3),
            "interestCulled": self.interest_culled,
            "avgRttMs": round(avg_rtt_ms, 3),
            "uptimeSec": round(uptime, 3),
            "clients": clients_obj,
        }

    def flush_metrics(self, now: float) -> None:
        if self.metrics_out is None:
            return
        data = self._build_metrics(now)
        self.metrics_out.parent.mkdir(parents=True, exist_ok=True)
        tmp_path = self.metrics_out.with_name(self.metrics_out.name + ".tmp")
        encoded = json.dumps(data, indent=2) + "\n"
        with tmp_path.open("w", encoding="utf-8", newline="\n") as fh:
            fh.write(encoded)
            fh.flush()
            try:
                os.fsync(fh.fileno())
            except OSError:
                pass
        os.replace(tmp_path, self.metrics_out)

    def _drain_incoming(self, now: float) -> None:
        if self.sock is None:
            return
        for _ in range(512):
            try:
                data, addr = self.sock.recvfrom(RECV_BUFFER_BYTES)
            except BlockingIOError:
                break
            except OSError:
                break

            if not data:
                continue
            size = len(data)
            if size > MAX_DATAGRAM_BYTES:
                continue

            self.packets_in += 1
            self.bytes_in += size

            text = data.decode("utf-8", errors="ignore")
            client = self.clients.get(addr)

            if text.startswith("__H_PING:"):
                token = text[9:]
                if client is not None:
                    client.last_seen = now
                    client.packets_in += 1
                    client.bytes_in += size
                pong = ("__H_PONG:" + token).encode("utf-8")
                self._send_bytes(pong, addr, client)
                continue

            if text.startswith("__H_PONG:"):
                token = text[9:]
                if client is not None:
                    client.last_seen = now
                    client.packets_in += 1
                    client.bytes_in += size
                    sent_t = client.pending_pings.pop(token, None)
                    if sent_t is not None:
                        rtt_ms = (now - sent_t) * 1000.0
                        if 0.0 <= rtt_ms < 10000.0:
                            if not client.has_rtt:
                                client.rtt_ms = rtt_ms
                                client.has_rtt = True
                            else:
                                client.rtt_ms = client.rtt_ms * 0.7 + rtt_ms * 0.3
                continue

            if text == "LEAVE":
                if client is not None:
                    self.clients.pop(addr, None)
                continue

            parsed = parse_pos_packet(text)
            if parsed is None:
                if client is not None:
                    client.last_seen = now
                    client.packets_in += 1
                    client.bytes_in += size
                continue

            cid, seq, x, y, z, yaw = parsed
            if client is None:
                if len(self.clients) >= self.max_clients:
                    continue
                client = ClientState(client_id=cid, addr=addr, last_seen=now)
                self.clients[addr] = client
                if len(self.clients) > self.clients_peak:
                    self.clients_peak = len(self.clients)

            client.client_id = cid
            client.seq = seq
            client.x = x
            client.y = y
            client.z = z
            client.yaw = yaw
            client.has_pos = True
            client.last_seen = now
            client.packets_in += 1
            client.bytes_in += size

    def _prune_stale(self, now: float) -> None:
        stale = [addr for addr, c in self.clients.items() if (now - c.last_seen) > CLIENT_TIMEOUT_SEC]
        for addr in stale:
            self.clients.pop(addr, None)

        # Drop expired unanswered ping tokens so memory stays bounded.
        for c in self.clients.values():
            if c.pending_pings:
                expired = [tok for tok, ts in c.pending_pings.items() if (now - ts) > PING_TOKEN_MAX_AGE_SEC]
                for tok in expired:
                    c.pending_pings.pop(tok, None)

    def _send_heartbeats(self, now: float) -> None:
        for c in self.clients.values():
            if (now - c.last_ping_sent) >= PING_INTERVAL_SEC:
                c.last_ping_sent = now
                self.ping_seq += 1
                token = f"S{self.ping_seq}"
                c.pending_pings[token] = now
                ping = f"__H_PING:{token}".encode("utf-8")
                self._send_bytes(ping, c.addr, c)

    def _broadcast_snapshots(self) -> None:
        active = [c for c in self.clients.values() if c.has_pos]
        if len(active) < 2:
            return

        # Pre-encode snapshot payload for each sender once per tick.
        encoded: list[tuple[ClientState, bytes]] = [
            (
                c,
                f"POS:{c.client_id}:{c.seq}:{c.x:.4f}:{c.y:.4f}:{c.z:.4f}:{c.yaw:.4f}".encode("utf-8"),
            )
            for c in active
        ]

        r_sq = self.interest_radius_sq
        for dst in active:
            dx0, dy0, dz0 = dst.x, dst.y, dst.z
            dst_addr = dst.addr
            for src, payload in encoded:
                if src.addr == dst_addr:
                    continue
                dx = src.x - dx0
                dy = src.y - dy0
                dz = src.z - dz0
                if (dx * dx + dy * dy + dz * dz) <= r_sq:
                    self._send_bytes(payload, dst_addr, dst)
                else:
                    self.interest_culled += 1
                    dst.interest_culled += 1

    def run(self) -> int:
        sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        sock.bind((self.host, self.port))
        sock.setblocking(False)
        self.sock = sock
        self.actual_host, self.actual_port = sock.getsockname()
        self.start_time = time.monotonic()
        self._last_metrics_flush = self.start_time
        self.running = True

        def _handle_stop(_signum: int, _frame: Any) -> None:
            self.running = False

        signal.signal(signal.SIGINT, _handle_stop)
        if hasattr(signal, "SIGTERM"):
            signal.signal(signal.SIGTERM, _handle_stop)
        if hasattr(signal, "SIGBREAK"):
            signal.signal(signal.SIGBREAK, _handle_stop)

        print(
            f"[Helios Server] Listening on {self.actual_host}:{self.actual_port} "
            f"(tick={self.tick_hz}Hz, interestRadius={self.interest_radius}m, "
            f"maxClients={self.max_clients}, duration={self.duration}s)",
            flush=True,
        )

        # Flush initial metrics immediately so external harnesses can detect readiness.
        self.flush_metrics(self.start_time)

        next_tick = self.start_time + self.tick_dt
        deadline = (self.start_time + self.duration) if self.duration > 0.0 else None

        try:
            while self.running:
                now = time.monotonic()
                if deadline is not None and now >= deadline:
                    break

                wait = next_tick - now
                if deadline is not None:
                    wait = min(wait, max(0.0, deadline - now))
                if wait > 0.0:
                    try:
                        readable, _, _ = select.select([sock], [], [], min(wait, 0.02))
                    except (OSError, ValueError):
                        break
                    except InterruptedError:
                        continue
                    if readable:
                        self._drain_incoming(time.monotonic())
                        continue
                else:
                    self._drain_incoming(now)

                now = time.monotonic()
                if deadline is not None and now >= deadline:
                    break

                if now >= next_tick:
                    self._drain_incoming(now)
                    self._prune_stale(now)
                    self._send_heartbeats(now)
                    self._broadcast_snapshots()

                    next_tick += self.tick_dt
                    # Avoid spiral-of-death catch-up bursts after OS stalls.
                    if next_tick < (now - self.tick_dt):
                        next_tick = now + self.tick_dt

                if (now - self._last_metrics_flush) >= METRICS_FLUSH_INTERVAL_SEC:
                    self._last_metrics_flush = now
                    self.flush_metrics(now)
        finally:
            end_now = time.monotonic()
            self.flush_metrics(end_now)
            metrics = self._build_metrics(end_now)
            try:
                sock.close()
            except OSError:
                pass
            self.sock = None
            print(
                f"[Helios Server] Stopped cleanly "
                f"(uptime={metrics['uptimeSec']:.2f}s, peak={metrics['clientsPeak']}, "
                f"in={metrics['packetsIn']}, out={metrics['packetsOut']}, "
                f"culled={metrics['interestCulled']}, avgRtt={metrics['avgRttMs']:.2f}ms)",
                flush=True,
            )
        return 0


def parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Helios Engine zero-dependency headless UDP dedicated server"
    )
    parser.add_argument("--host", default="127.0.0.1", help="Bind IP address (default: 127.0.0.1)")
    parser.add_argument("--port", type=int, default=7777, help="Bind UDP port (default: 7777)")
    parser.add_argument("--tick", type=int, default=60, help="Server tick rate in Hz (default: 60)")
    parser.add_argument(
        "--interest-radius",
        type=float,
        default=150.0,
        help="3D spatial interest management radius in meters (default: 150.0)",
    )
    parser.add_argument(
        "--max-clients",
        type=int,
        default=64,
        help="Maximum concurrent clients (default: 64)",
    )
    parser.add_argument(
        "--duration",
        type=float,
        default=0.0,
        help="Auto-exit after N seconds (0 = run until Ctrl+C / SIGTERM)",
    )
    parser.add_argument(
        "--metrics-out",
        default=None,
        help="Path to write JSON server metrics (flushed 1 Hz and on exit)",
    )
    return parser.parse_args(argv)


def main(argv: list[str] | None = None) -> int:
    args = parse_args(argv)
    server = HeliosDedicatedServer(
        host=args.host,
        port=args.port,
        tick_hz=args.tick,
        interest_radius=args.interest_radius,
        max_clients=args.max_clients,
        duration=args.duration,
        metrics_out=args.metrics_out,
    )
    return server.run()


if __name__ == "__main__":
    raise SystemExit(main())
