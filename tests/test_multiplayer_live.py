#!/usr/bin/env python3
"""Automated live proof test for Helios Engine dedicated multiplayer server.

Runs two real verification stages (zero external dependencies):
  (a) Spatial interest culling unit test against tools/helios_server.py using
      3 real loopback UDP sockets (clientA @ x=0, clientB @ x=50, clientC @ x=500
      with interestRadius=150m). Verifies A<->B receive each other, C is culled,
      both CSV and JSON ingress packets work, and __H_PING/__H_PONG RTT works.
  (b) Live 2-client + dedicated server proof launching TWO real
      build/Release/helios_runtime.exe processes running
      assets/scripts/mp_client_sync.luau against tools/helios_server.py,
      capturing PNG screenshots, client JSON reports, and server_metrics.json.

Usage:
  python tests/test_multiplayer_live.py [--out-dir <dir>] [--frames 900]
"""
from __future__ import annotations

import argparse
import json
import os
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import time
from pathlib import Path
from typing import Any

ENGINE_DIR = Path(__file__).resolve().parent.parent
SERVER_SCRIPT = ENGINE_DIR / "tools" / "helios_server.py"
RUNTIME_EXE = ENGINE_DIR / "build" / "Release" / "helios_runtime.exe"
BASE_SCENE = ENGINE_DIR / "assets" / "scenes" / "arena_starter.json"
SAVES_DIR = RUNTIME_EXE.parent / "saves"
PNG_SIGNATURE = b"\x89PNG\r\n\x1a\n"


def pick_free_udp_port(host: str = "127.0.0.1") -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
        s.bind((host, 0))
        return int(s.getsockname()[1])


def start_server(port: int, metrics_path: Path, interest_radius: float = 150.0, tick: int = 60) -> subprocess.Popen[str]:
    cmd = [
        sys.executable,
        str(SERVER_SCRIPT),
        "--host", "127.0.0.1",
        "--port", str(port),
        "--tick", str(tick),
        "--interest-radius", str(interest_radius),
        "--max-clients", "64",
        "--duration", "0",
        "--metrics-out", str(metrics_path),
    ]
    creationflags = subprocess.CREATE_NEW_PROCESS_GROUP if os.name == "nt" else 0
    return subprocess.Popen(
        cmd,
        cwd=str(ENGINE_DIR),
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        creationflags=creationflags,
    )


def wait_for_file(path: Path, proc: subprocess.Popen[str], timeout_sec: float = 8.0) -> None:
    deadline = time.monotonic() + timeout_sec
    while time.monotonic() < deadline:
        if path.exists() and path.stat().st_size > 2:
            return
        if proc.poll() is not None:
            out, err = proc.communicate(timeout=2)
            raise RuntimeError(f"Server exited prematurely (rc={proc.returncode}).\nstdout:\n{out}\nstderr:\n{err}")
        time.sleep(0.05)
    raise TimeoutError(f"Timed out waiting for server metrics file: {path}")


def stop_server_gracefully(proc: subprocess.Popen[str], timeout_sec: float = 6.0) -> tuple[int, str, str]:
    if proc.poll() is None:
        try:
            if os.name == "nt" and hasattr(signal, "CTRL_BREAK_EVENT"):
                proc.send_signal(signal.CTRL_BREAK_EVENT)
            else:
                proc.send_signal(signal.SIGTERM)
        except OSError:
            proc.terminate()
    try:
        out, err = proc.communicate(timeout=timeout_sec)
    except subprocess.TimeoutExpired:
        proc.kill()
        out, err = proc.communicate(timeout=3)
    return proc.returncode, out, err


def assert_true(cond: bool, msg: str) -> None:
    if not cond:
        raise AssertionError(msg)


def run_spatial_interest_unit_test(out_dir: Path) -> dict[str, Any]:
    print("=== [Stage A] Spatial Interest Culling Unit Test (3 real UDP sockets) ===", flush=True)
    port = pick_free_udp_port()
    metrics_path = out_dir / "unit_server_metrics.json"
    server_proc = start_server(port=port, metrics_path=metrics_path, interest_radius=150.0, tick=60)
    server_addr = ("127.0.0.1", port)

    socks: dict[str, socket.socket] = {}
    received_pos: dict[str, set[str]] = {"clientA": set(), "clientB": set(), "clientC": set()}
    got_pong = False
    replied_server_ping = False

    try:
        wait_for_file(metrics_path, server_proc)

        for name in ("clientA", "clientB", "clientC"):
            s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            s.bind(("127.0.0.1", 0))
            s.setblocking(False)
            socks[name] = s

        def drain_all() -> None:
            nonlocal got_pong, replied_server_ping
            for name, s in socks.items():
                while True:
                    try:
                        raw, _ = s.recvfrom(2048)
                    except BlockingIOError:
                        break
                    text = raw.decode("utf-8", errors="ignore")
                    if text == "__H_PONG:unit_123":
                        got_pong = True
                    elif text.startswith("__H_PING:"):
                        # Mirror Helios UdpNetState echo behavior.
                        s.sendto(("__H_PONG:" + text[9:]).encode("utf-8"), server_addr)
                        replied_server_ping = True
                    elif text.startswith("POS:"):
                        parts = text.split(":")
                        if len(parts) >= 7:
                            received_pos[name].add(parts[1])

        # Send initial ping from clientA and run 0.7s of 20 Hz updates (A uses JSON, B/C use CSV).
        socks["clientA"].sendto(b"__H_PING:unit_123", server_addr)
        seq = 0
        start = time.monotonic()
        next_send = start
        while (time.monotonic() - start) < 0.7:
            now = time.monotonic()
            if now >= next_send:
                seq += 1
                msg_a = json.dumps({
                    "type": "pos",
                    "id": "clientA",
                    "seq": seq,
                    "x": 0.0,
                    "y": 0.0,
                    "z": 0.0,
                    "yaw": 0.25,
                }).encode("utf-8")
                msg_b = f"POS:clientB:{seq}:50.0:0.0:0.0:1.57".encode("utf-8")
                msg_c = f"POS:clientC:{seq}:500.0:0.0:0.0:0.0".encode("utf-8")
                socks["clientA"].sendto(msg_a, server_addr)
                socks["clientB"].sendto(msg_b, server_addr)
                socks["clientC"].sendto(msg_c, server_addr)
                next_send += 0.05
            drain_all()
            time.sleep(0.005)

        # Final short drain
        end_drain = time.monotonic() + 0.1
        while time.monotonic() < end_drain:
            drain_all()
            time.sleep(0.005)
    finally:
        for s in socks.values():
            s.close()
        rc, out, err = stop_server_gracefully(server_proc)

    assert_true(rc == 0, f"Unit server exited with rc={rc}.\nstdout:\n{out}\nstderr:\n{err}")
    assert_true(metrics_path.exists(), "unit_server_metrics.json was not created")
    metrics = json.loads(metrics_path.read_text(encoding="utf-8"))

    assert_true(got_pong, "clientA did not receive __H_PONG:unit_123 echo from server")
    assert_true(replied_server_ping, "Server never sent __H_PING heartbeat probe to clients")
    assert_true("clientB" in received_pos["clientA"], f"clientA did not receive clientB: {received_pos}")
    assert_true("clientA" in received_pos["clientB"], f"clientB did not receive clientA: {received_pos}")
    assert_true("clientC" not in received_pos["clientA"], f"clientC leaked to clientA: {received_pos}")
    assert_true("clientC" not in received_pos["clientB"], f"clientC leaked to clientB: {received_pos}")
    assert_true(len(received_pos["clientC"]) == 0, f"clientC received out-of-radius peers: {received_pos}")

    assert_true(metrics.get("server") == "helios_server", f"Unexpected server field: {metrics}")
    assert_true(metrics.get("clientsPeak", 0) >= 3, f"Expected clientsPeak >= 3, got {metrics.get('clientsPeak')}")
    assert_true(metrics.get("packetsIn", 0) > 0, f"packetsIn not > 0: {metrics}")
    assert_true(metrics.get("packetsOut", 0) > 0, f"packetsOut not > 0: {metrics}")
    assert_true(metrics.get("bytesIn", 0) > 0, f"bytesIn not > 0: {metrics}")
    assert_true(metrics.get("bytesOut", 0) > 0, f"bytesOut not > 0: {metrics}")
    assert_true(metrics.get("bandwidthKBps", 0) > 0, f"bandwidthKBps not > 0: {metrics}")
    assert_true(metrics.get("interestCulled", 0) > 0, f"interestCulled not > 0: {metrics}")
    assert_true(metrics.get("avgRttMs", 0) >= 0.0, f"avgRttMs negative: {metrics}")

    print(
        f"  PASS | port={metrics['port']} peak={metrics['clientsPeak']} "
        f"in={metrics['packetsIn']} ({metrics['bytesIn']}B) "
        f"out={metrics['packetsOut']} ({metrics['bytesOut']}B) "
        f"culled={metrics['interestCulled']} avgRtt={metrics['avgRttMs']:.3f}ms "
        f"rxA={sorted(received_pos['clientA'])} rxB={sorted(received_pos['clientB'])} rxC={sorted(received_pos['clientC'])}",
        flush=True,
    )
    return metrics


def build_client_scene(out_path: Path, client_id: str, role: str, port: int, phase: float, local_tint: str, remote_tint: str, report_file: str) -> None:
    scene = json.loads(BASE_SCENE.read_text(encoding="utf-8"))
    entity_name = (
        f"MpClient|id={client_id}|role={role}|host=127.0.0.1|port={port}"
        f"|phase={phase:.5f}|radius=4.8|speed=0.90|cy=0.8|autoCam=1"
        f"|localTint={local_tint}|remoteTint={remote_tint}|report={report_file}"
    )

    found_controller = False
    for ent in scene.get("entities", []):
        if ent.get("name") == "ArenaController":
            ent["name"] = entity_name
            ent["script"] = {"scriptPath": "assets/scripts/mp_client_sync.luau", "enabled": True}
            found_controller = True
            break
    if not found_controller:
        raise RuntimeError(f"ArenaController entity not found in {BASE_SCENE}")

    out_path.write_text(json.dumps(scene, indent=2), encoding="utf-8")


def run_live_two_client_proof(out_dir: Path, frames: int, timeout_sec: float) -> dict[str, Any]:
    print(f"=== [Stage B] Live 2-Client + Dedicated Server Proof ({frames} frames each) ===", flush=True)
    assert_true(RUNTIME_EXE.exists(), f"Missing runtime executable: {RUNTIME_EXE}")
    assert_true(BASE_SCENE.exists(), f"Missing base scene: {BASE_SCENE}")

    port = pick_free_udp_port()
    metrics_path = out_dir / "server_metrics.json"
    scene1 = out_dir / "client1_scene.json"
    scene2 = out_dir / "client2_scene.json"
    shot1 = out_dir / "client1.png"
    shot2 = out_dir / "client2.png"
    rep1_path = out_dir / "client1_report.json"
    rep2_path = out_dir / "client2_report.json"
    save_name1 = f"mp_proof_{port}_c1.json"
    save_name2 = f"mp_proof_{port}_c2.json"
    save_path1 = SAVES_DIR / save_name1
    save_path2 = SAVES_DIR / save_name2
    saves_existed_before = SAVES_DIR.exists()

    build_client_scene(scene1, "client1", "ALPHA", port, 0.0, "1.0,0.72,0.22", "0.20,0.88,1.0", save_name1)
    build_client_scene(scene2, "client2", "BETA", port, 3.14159, "0.20,0.88,1.0", "1.0,0.72,0.22", save_name2)

    server_proc = start_server(port=port, metrics_path=metrics_path, interest_radius=150.0, tick=60)
    c1_proc: subprocess.Popen[str] | None = None
    c2_proc: subprocess.Popen[str] | None = None
    c1_telemetry: dict[str, Any] = {}
    c2_telemetry: dict[str, Any] = {}

    try:
        wait_for_file(metrics_path, server_proc)

        cmd1 = [
            str(RUNTIME_EXE),
            "--scene", str(scene1),
            "--play", "--headless",
            "--res", "1280x720",
            "--frames", str(frames),
            "--screenshot", str(shot1),
            "--json-report", str(rep1_path),
            "--no-ipc",
        ]
        cmd2 = [
            str(RUNTIME_EXE),
            "--scene", str(scene2),
            "--play", "--headless",
            "--res", "1280x720",
            "--frames", str(frames),
            "--screenshot", str(shot2),
            "--json-report", str(rep2_path),
            "--no-ipc",
        ]

        c1_proc = subprocess.Popen(cmd1, cwd=str(ENGINE_DIR), stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        c2_proc = subprocess.Popen(cmd2, cwd=str(ENGINE_DIR), stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)

        c1_out, c1_err = c1_proc.communicate(timeout=timeout_sec)
        c2_out, c2_err = c2_proc.communicate(timeout=timeout_sec)
    except Exception:
        for p in (c1_proc, c2_proc):
            if p is not None and p.poll() is None:
                p.kill()
                p.communicate(timeout=5)
        stop_server_gracefully(server_proc)
        raise

    srv_rc, srv_out, srv_err = stop_server_gracefully(server_proc)

    # Copy client script telemetry from <exeDir>/saves/ into out_dir and clean up saves/.
    try:
        if save_path1.exists():
            c1_telemetry = json.loads(save_path1.read_text(encoding="utf-8"))
            shutil.copy2(save_path1, out_dir / "client1_sync_telemetry.json")
        if save_path2.exists():
            c2_telemetry = json.loads(save_path2.read_text(encoding="utf-8"))
            shutil.copy2(save_path2, out_dir / "client2_sync_telemetry.json")
    finally:
        for p in (save_path1, save_path2):
            if p.exists():
                p.unlink()
        if not saves_existed_before and SAVES_DIR.exists():
            try:
                SAVES_DIR.rmdir()
            except OSError:
                pass

    assert_true(c1_proc.returncode == 0, f"client1 failed rc={c1_proc.returncode}\nstdout:\n{c1_out}\nstderr:\n{c1_err}")
    assert_true(c2_proc.returncode == 0, f"client2 failed rc={c2_proc.returncode}\nstdout:\n{c2_out}\nstderr:\n{c2_err}")
    assert_true(srv_rc == 0, f"dedicated server failed rc={srv_rc}\nstdout:\n{srv_out}\nstderr:\n{srv_err}")

    for label, spath in (("client1.png", shot1), ("client2.png", shot2)):
        assert_true(spath.exists(), f"Missing screenshot {spath}")
        raw = spath.read_bytes()
        assert_true(raw.startswith(PNG_SIGNATURE), f"{label} is not a valid PNG")
        assert_true(len(raw) > 10_000, f"{label} is unexpectedly tiny ({len(raw)} bytes)")

    rep1 = json.loads(rep1_path.read_text(encoding="utf-8-sig"))
    rep2 = json.loads(rep2_path.read_text(encoding="utf-8-sig"))
    assert_true(rep1.get("errorCount", 1) == 0, f"client1 had runtime errors: {rep1.get('errorCount')}\n{c1_out}\n{c1_err}")
    assert_true(rep2.get("errorCount", 1) == 0, f"client2 had runtime errors: {rep2.get('errorCount')}\n{c2_out}\n{c2_err}")

    metrics = json.loads(metrics_path.read_text(encoding="utf-8"))
    assert_true(metrics.get("clientsPeak", 0) >= 2, f"Expected clientsPeak >= 2, got {metrics}")
    assert_true(metrics.get("packetsIn", 0) > 0, f"Expected packetsIn > 0, got {metrics}")
    assert_true(metrics.get("packetsOut", 0) > 0, f"Expected packetsOut > 0, got {metrics}")
    assert_true(metrics.get("bytesIn", 0) > 0, f"Expected bytesIn > 0, got {metrics}")
    assert_true(metrics.get("bytesOut", 0) > 0, f"Expected bytesOut > 0, got {metrics}")
    assert_true(metrics.get("bandwidthKBps", 0) > 0, f"Expected bandwidthKBps > 0, got {metrics}")
    assert_true(metrics.get("avgRttMs", 0.0) > 0.0, f"Expected server avgRttMs > 0, got {metrics}")

    assert_true(c1_telemetry.get("peerActive") is True, f"client1 did not sync peer: {c1_telemetry}")
    assert_true(c2_telemetry.get("peerActive") is True, f"client2 did not sync peer: {c2_telemetry}")
    assert_true(c1_telemetry.get("rxPosPackets", 0) > 0, f"client1 received 0 POS packets: {c1_telemetry}")
    assert_true(c2_telemetry.get("rxPosPackets", 0) > 0, f"client2 received 0 POS packets: {c2_telemetry}")
    assert_true(c1_telemetry.get("localMovedDistM", 0.0) > 0.5, f"client1 did not move: {c1_telemetry}")
    assert_true(c2_telemetry.get("localMovedDistM", 0.0) > 0.5, f"client2 did not move: {c2_telemetry}")

    print(
        f"  PASS | server peak={metrics['clientsPeak']} in={metrics['packetsIn']} ({metrics['bytesIn']}B) "
        f"out={metrics['packetsOut']} ({metrics['bytesOut']}B) bw={metrics['bandwidthKBps']:.2f}KB/s "
        f"avgRtt={metrics['avgRttMs']:.3f}ms culled={metrics['interestCulled']} uptime={metrics['uptimeSec']:.2f}s",
        flush=True,
    )
    print(
        f"  CLIENT 1 (ALPHA) | fps={rep1.get('avgFps', 0):.1f} err={rep1.get('errorCount')} "
        f"tx={c1_telemetry.get('txPosPackets')} rxPos={c1_telemetry.get('rxPosPackets')} "
        f"ping={c1_telemetry.get('pingMs', 0):.2f}ms moved={c1_telemetry.get('localMovedDistM', 0):.2f}m "
        f"avgRepErr={c1_telemetry.get('avgReplicationErrorM', 0):.4f}m shot={shot1.stat().st_size}B",
        flush=True,
    )
    print(
        f"  CLIENT 2 (BETA)  | fps={rep2.get('avgFps', 0):.1f} err={rep2.get('errorCount')} "
        f"tx={c2_telemetry.get('txPosPackets')} rxPos={c2_telemetry.get('rxPosPackets')} "
        f"ping={c2_telemetry.get('pingMs', 0):.2f}ms moved={c2_telemetry.get('localMovedDistM', 0):.2f}m "
        f"avgRepErr={c2_telemetry.get('avgReplicationErrorM', 0):.4f}m shot={shot2.stat().st_size}B",
        flush=True,
    )
    return {
        "serverMetrics": metrics,
        "client1Report": rep1,
        "client2Report": rep2,
        "client1Telemetry": c1_telemetry,
        "client2Telemetry": c2_telemetry,
        "artifacts": {
            "outDir": str(out_dir),
            "serverMetrics": str(metrics_path),
            "client1Screenshot": str(shot1),
            "client2Screenshot": str(shot2),
            "client1Report": str(rep1_path),
            "client2Report": str(rep2_path),
        },
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Helios Engine live multiplayer proof harness")
    parser.add_argument(
        "--out-dir",
        default=None,
        help="Directory for screenshots and JSON reports (default: unique temp dir)",
    )
    parser.add_argument(
        "--frames",
        type=int,
        default=900,
        help="Frames to render per helios_runtime.exe client (default: 900)",
    )
    parser.add_argument(
        "--timeout",
        type=float,
        default=120.0,
        help="Timeout in seconds for live runtime clients (default: 120)",
    )
    args = parser.parse_args(argv)

    if args.out_dir:
        out_dir = Path(args.out_dir).resolve()
        out_dir.mkdir(parents=True, exist_ok=True)
    else:
        out_dir = Path(tempfile.mkdtemp(prefix="helios_mp_proof_"))

    print(f"Output directory: {out_dir}", flush=True)
    unit_metrics = run_spatial_interest_unit_test(out_dir)
    live_summary = run_live_two_client_proof(out_dir, frames=max(30, args.frames), timeout_sec=args.timeout)

    summary_path = out_dir / "proof_summary.json"
    summary_path.write_text(
        json.dumps({"unitMetrics": unit_metrics, "live": live_summary}, indent=2) + "\n",
        encoding="utf-8",
    )
    print(f"ALL MULTIPLAYER CHECKS PASSED. Summary: {summary_path}", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
