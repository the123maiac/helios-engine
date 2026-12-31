#!/usr/bin/env python3
"""Comprehensive E2E verification for Helios Engine's AI Agent Ecosystem."""
from __future__ import annotations

import json
import os
import subprocess
import sys
import time
import tomllib
from pathlib import Path

ENGINE_DIR = Path(__file__).resolve().parent.parent
TESTS_DIR = ENGINE_DIR / "tests"
EXE = ENGINE_DIR / "build" / "Release" / "helios_engine.exe"
CLI = ENGINE_DIR / "tools" / "helios_cli.py"
MCP = ENGINE_DIR / "tools" / "helios_mcp.py"

results: dict = {"checks": [], "passed": 0, "failed": 0}


def record(name: str, ok: bool, detail: str = "") -> None:
    results["checks"].append({"name": name, "ok": ok, "detail": detail})
    if ok:
        results["passed"] += 1
        print(f"[PASS] {name}: {detail}")
    else:
        results["failed"] += 1
        print(f"[FAIL] {name}: {detail}", file=sys.stderr)


def run_cmd(args: list[str], timeout: int = 90) -> subprocess.CompletedProcess:
    return subprocess.run(
        args,
        cwd=str(ENGINE_DIR),
        capture_output=True,
        text=True,
        timeout=timeout,
    )


def parse_json_stdout(proc: subprocess.CompletedProcess, label: str) -> dict | list | None:
    try:
        return json.loads(proc.stdout)
    except Exception as e:
        record(label, False, f"invalid JSON stdout (rc={proc.returncode}): {e} | stdout={proc.stdout[:240]!r} | stderr={proc.stderr[:240]!r}")
        return None


def test_headless_engine_flags() -> None:
    # 1. --list-assets
    p = run_cmd([str(EXE), "--list-assets", "-"])
    data = parse_json_stdout(p, "exe --list-assets")
    if data is not None:
        ok = (
            p.returncode == 0
            and len(data.get("meshes", [])) >= 30
            and len(data.get("materials", [])) >= 14
            and len(data.get("textures", [])) >= 25
            and len(data.get("audioClips", [])) >= 7
        )
        record(
            "exe --list-assets",
            ok,
            f"rc={p.returncode}, meshes={len(data.get('meshes', []))}, materials={len(data.get('materials', []))}, textures={len(data.get('textures', []))}, audio={len(data.get('audioClips', []))}",
        )

    # 2. --export-blank & --export-demo
    blank_path = ENGINE_DIR / "assets" / "scenes" / "blank_starter.json"
    demo_path = ENGINE_DIR / "assets" / "scenes" / "temple_courtyard.json"
    p_blank = run_cmd([str(EXE), "--export-blank", str(blank_path)])
    d_blank = parse_json_stdout(p_blank, "exe --export-blank")
    if d_blank is not None:
        record("exe --export-blank", p_blank.returncode == 0 and d_blank.get("ok") and blank_path.exists(), f"entities={d_blank.get('entityCount')}")

    p_demo = run_cmd([str(EXE), "--export-demo", str(demo_path)])
    d_demo = parse_json_stdout(p_demo, "exe --export-demo")
    if d_demo is not None:
        record("exe --export-demo", p_demo.returncode == 0 and d_demo.get("ok") and demo_path.exists(), f"entities={d_demo.get('entityCount')}")

    # 3. --validate-scene on both
    for label, path in [("blank_starter.json", blank_path), ("temple_courtyard.json", demo_path)]:
        pv = run_cmd([str(EXE), "--validate-scene", str(path)])
        dv = parse_json_stdout(pv, f"exe --validate-scene {label}")
        if dv is not None:
            record(
                f"exe --validate-scene {label}",
                pv.returncode == 0 and dv.get("valid") is True and len(dv.get("errors", [])) == 0,
                f"entities={dv.get('entityCount')}, warns={len(dv.get('warnings', []))}, errs={len(dv.get('errors', []))}",
            )


def test_vulkan_validation_blank() -> None:
    rep_path = TESTS_DIR / "agent_val_report.json"
    p = run_cmd([
        str(EXE),
        "--validation",
        "--frames", "20",
        "--res", "1280x720",
        "--screenshot", str(TESTS_DIR / "out_agent_val.png"),
        "--json-report", str(rep_path),
    ])
    if rep_path.exists():
        rep = json.loads(rep_path.read_text(encoding="utf-8-sig"))
        engine_val_errs = [
            lg for lg in rep.get("recentLogs", [])
            if lg.get("category") == "Vulkan" and lg.get("level") == "error" and "EOSOverlayVkLayer" not in lg.get("message", "")
        ]
        record(
            "exe --validation + --json-report",
            p.returncode == 0 and len(engine_val_errs) == 0 and rep.get("framesRendered", 0) == 20,
            f"rc={p.returncode}, engineValErrors={len(engine_val_errs)}, rawValErrors={rep.get('validationErrors')} (host EOS overlay), frames={rep.get('framesRendered')}, gpu={round(rep.get('gpuMs', 0), 2)}ms, warnings={rep.get('warningCount')}",
        )
    else:
        record("exe --validation + --json-report", False, f"report missing, rc={p.returncode}")


def test_cli_agent_game_loop() -> None:
    # doctor, status, assets
    for sub in (["doctor"], ["status"], ["assets"]):
        p = run_cmd([sys.executable, str(CLI)] + sub)
        d = parse_json_stdout(p, f"cli {' '.join(sub)}")
        if d is not None:
            ok = p.returncode == 0 and d.get("ok", True) is not False
            record(f"cli {' '.join(sub)}", ok, f"rc={p.returncode}, keys={list(d.keys())[:6]}")

    # Build a small playable temple pedestal scene strictly via helios_cli.py
    scene_path = TESTS_DIR / "agent_test_scene.json"
    if scene_path.exists():
        scene_path.unlink()

    script_name = "agent_spin_test.luau"
    script_path = ENGINE_DIR / "assets" / "scripts" / script_name
    try:
        p = run_cmd([sys.executable, str(CLI), "scene", "create", str(scene_path), "--template", "blank"])
        d = parse_json_stdout(p, "cli scene create")
        if d is not None:
            record("cli scene create", p.returncode == 0 and d.get("ok", False), f"path={scene_path.name}")

        # Configure golden afternoon lighting
        p = run_cmd([
            sys.executable, str(CLI), "scene", "set-settings", str(scene_path),
            "--json", json.dumps({"timeOfDay": 16.6, "sunAzimuth": 235.0, "sunIntensity": 12.0, "fogDensity": 0.004, "bloomIntensity": 0.16}),
        ])
        d = parse_json_stdout(p, "cli scene set-settings")
        if d is not None:
            record("cli scene set-settings", p.returncode == 0 and d.get("ok", False), "golden afternoon")

        # Add hero props & physics stack
        entities = [
            ["--name", "HeroAltar", "--mesh", "AltarPedestal", "--material", "CarvedMarble", "--pos", "0,0,0"],
            ["--name", "HeroRelic", "--mesh", "AstrolabeRing", "--material", "GildedBronze", "--pos", "0,1.9,0", "--scale", "1.15,1.15,1.15"],
            ["--name", "HeroLight", "--light-json", json.dumps({"type": "Point", "color": [1.0, 0.68, 0.28], "intensity": 32.0, "range": 14.0}), "--pos", "0,2.2,0.5"],
            ["--name", "ColLeft", "--mesh", "FlutedColumn", "--material", "CarvedMarble", "--pos", "-3.4,0,-1.8", "--rb-json", json.dumps({"type": "Static"}), "--collider-json", json.dumps({"type": "Box", "halfExtents": [0.45, 2.5, 0.45]})],
            ["--name", "ColRight", "--mesh", "FlutedColumn", "--material", "CarvedMarble", "--pos", "3.4,0,-1.8", "--rb-json", json.dumps({"type": "Static"}), "--collider-json", json.dumps({"type": "Box", "halfExtents": [0.45, 2.5, 0.45]})],
            ["--name", "BrazierL", "--mesh", "BronzeBrazier", "--material", "AgedBronze", "--pos", "-2.2,0,1.8"],
            ["--name", "BrazierL_Coals", "--mesh", "BrazierCoals", "--material", "GlowingCoals", "--pos", "-2.2,1.3,1.8"],
            ["--name", "BrazierL_Light", "--light-json", json.dumps({"type": "Point", "color": [1.0, 0.5, 0.12], "intensity": 38.0, "range": 16.0}), "--pos", "-2.2,1.85,1.8"],
            ["--name", "CrateA", "--mesh", "WoodenCrate", "--material", "CedarWood", "--pos", "2.1,0.45,1.7", "--rb-json", json.dumps({"type": "Dynamic", "mass": 12.0}), "--collider-json", json.dumps({"type": "Box", "halfExtents": [0.45, 0.45, 0.45]})],
            ["--name", "CrateB", "--mesh", "WoodenCrate", "--material", "CedarWood", "--pos", "2.1,1.35,1.7", "--rb-json", json.dumps({"type": "Dynamic", "mass": 10.0}), "--collider-json", json.dumps({"type": "Box", "halfExtents": [0.45, 0.45, 0.45]})],
            ["--name", "BlockC", "--mesh", "CarvedStoneBlock", "--material", "MossyStone", "--pos", "2.8,0.45,1.4", "--rb-json", json.dumps({"type": "Dynamic", "mass": 20.0}), "--collider-json", json.dumps({"type": "Box", "halfExtents": [0.45, 0.45, 0.45]})],
        ]
        add_ok = True
        for ent_args in entities:
            pe = run_cmd([sys.executable, str(CLI), "scene", "add-entity", str(scene_path)] + ent_args)
            if pe.returncode != 0:
                add_ok = False
                record(f"cli scene add-entity {ent_args[1]}", False, pe.stderr or pe.stdout)
        record("cli scene add-entity (11 entities)", add_ok, f"added {len(entities)} entities")

        # Create + attach Luau spin script
        ps = run_cmd([sys.executable, str(CLI), "script", "create", script_name, "--template", "spin"])
        ds = parse_json_stdout(ps, "cli script create")
        if ds is not None:
            record("cli script create", ps.returncode == 0 and ds.get("ok", False), script_name)

        pa = run_cmd([sys.executable, str(CLI), "script", "attach", str(scene_path), "--entity", "HeroRelic", "--script", f"assets/scripts/{script_name}"])
        da = parse_json_stdout(pa, "cli script attach")
        if da is not None:
            record("cli script attach", pa.returncode == 0 and da.get("ok", False), "HeroRelic <- agent_spin_test.luau")

        # Validate scene
        pv = run_cmd([sys.executable, str(CLI), "scene", "validate", str(scene_path)])
        dv = parse_json_stdout(pv, "cli scene validate")
        if dv is not None:
            val = dv.get("validation", dv)
            record("cli scene validate", pv.returncode == 0 and val.get("valid") is True, f"entities={val.get('entityCount')}, warns={len(val.get('warnings', []))}, errs={len(val.get('errors', []))}")

        # Capture editor view + JSON report
        cap_png = TESTS_DIR / "out_agent_scene.png"
        cap_rep = TESTS_DIR / "agent_capture_report.json"
        pc = run_cmd([
            sys.executable, str(CLI), "capture",
            "--scene", str(scene_path),
            "--camera", "0.4,2.6,7.8,2.0,-10.0",
            "--frames", "90",
            "--res", "1920x1080",
            "--screenshot", str(cap_png),
            "--json-report", str(cap_rep),
        ])
        dc = parse_json_stdout(pc, "cli capture agent_scene")
        if dc is not None and cap_png.exists():
            rep = dc.get("report", dc)
            record(
                "cli capture agent_scene",
                pc.returncode == 0 and cap_png.stat().st_size > 10000,
                f"fps={round(rep.get('avgFps', 0), 1)}, gpu={round(rep.get('gpuMs', 0), 2)}ms, draws={rep.get('drawCalls')}, entities={rep.get('entityCount')}, png={cap_png.stat().st_size//1024}KB",
            )
        else:
            record("cli capture agent_scene", False, f"rc={pc.returncode}, exists={cap_png.exists()}")

        # Batch commands: Play mode -> wait -> launch sphere toward crates -> step -> screenshot
        batch_path = TESTS_DIR / "agent_batch.json"
        play_png = TESTS_DIR / "out_agent_play.png"
        play_rep = TESTS_DIR / "agent_play_report.json"
        batch_cmds = [
            {"cmd": "play"},
            {"cmd": "step_frames", "count": 20},
            {"cmd": "set_camera", "pos": [0.4, 2.2, 7.6], "yawDeg": -15.0, "pitchDeg": -6.0},
            {"cmd": "launch_sphere", "origin": [0.0, 1.5, 6.2], "direction": [0.32, -0.05, -0.94], "speed": 18.0, "radius": 0.35},
            {"cmd": "step_frames", "count": 35},
            {"cmd": "screenshot", "path": str(play_png)},
        ]
        batch_path.write_text(json.dumps(batch_cmds, indent=2), encoding="utf-8")

        pb = run_cmd([
            sys.executable, str(CLI), "capture",
            "--scene", str(scene_path),
            "--batch-commands", str(batch_path),
            "--res", "1280x720",
            "--json-report", str(play_rep),
        ])
        db = parse_json_stdout(pb, "cli capture --batch-commands play")
        if db is not None and play_png.exists():
            rep_b = db.get("report", db)
            br = rep_b.get("batchResults", [])
            all_ok = len(br) == len(batch_cmds) and all(item.get("ok") for item in br)
            record(
                "cli capture --batch-commands play",
                pb.returncode == 0 and all_ok and play_png.stat().st_size > 10000,
                f"batch={len(br)}/{len(batch_cmds)} ok={all_ok}, entities={rep_b.get('entityCount')}, png={play_png.stat().st_size//1024}KB",
            )
        else:
            record("cli capture --batch-commands play", False, f"rc={pb.returncode}, exists={play_png.exists()}")
    finally:
        # Leave assets/scripts clean of test-only script
        if script_path.exists():
            script_path.unlink()


def test_mcp_stdio() -> None:
    requests = [
        {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"protocolVersion": "2025-03-26", "capabilities": {}, "clientInfo": {"name": "verifier", "version": "1.0"}}},
        {"jsonrpc": "2.0", "method": "notifications/initialized"},
        {"jsonrpc": "2.0", "id": 2, "method": "ping"},
        {"jsonrpc": "2.0", "id": 3, "method": "tools/list"},
        {"jsonrpc": "2.0", "id": 4, "method": "tools/call", "params": {"name": "helios_status", "arguments": {}}},
        {"jsonrpc": "2.0", "id": 5, "method": "tools/call", "params": {"name": "helios_assets_list", "arguments": {"category": "materials"}}},
        {"jsonrpc": "2.0", "id": 6, "method": "tools/call", "params": {"name": "helios_scene_info", "arguments": {"path": "assets/scenes/temple_courtyard.json"}}},
    ]
    payload = "\n".join(json.dumps(r) for r in requests) + "\n"
    p = subprocess.run(
        [sys.executable, str(MCP)],
        cwd=str(ENGINE_DIR),
        input=payload,
        capture_output=True,
        text=True,
        timeout=60,
    )
    lines = [ln for ln in p.stdout.splitlines() if ln.strip()]
    if p.returncode != 0 or len(lines) != 6:
        record("mcp stdio JSON-RPC", False, f"rc={p.returncode}, stdoutLines={len(lines)} (expected 6), stderr={p.stderr[:300]!r}")
        return
    try:
        msgs = {m["id"]: m for m in (json.loads(ln) for ln in lines)}
    except Exception as e:
        record("mcp stdio JSON-RPC", False, f"stray non-JSON stdout: {e}")
        return

    tool_names = {t["name"] for t in msgs[3]["result"]["tools"]}
    tool_count = len(tool_names)
    required_tools = {
        "helios_script_attach",
        "helios_scene_create",
        "helios_generate_terrain",
        "helios_playtest_audit",
        "helios_export_game",
    }
    call_ok = all(
        not msgs[i]["result"].get("isError", False)
        for i in (4, 5, 6)
    )
    record(
        "mcp stdio JSON-RPC",
        p.returncode == 0 and tool_count == 31 and required_tools <= tool_names and call_ok,
        f"lines={len(lines)}, tools={tool_count}, proto={msgs[1]['result']['protocolVersion']}, calls_ok={call_ok}, stderr_len={len(p.stderr)}",
    )


def test_live_ipc() -> None:
    ipc_dir = TESTS_DIR / "live_ipc_test"
    if ipc_dir.exists():
        for f in ipc_dir.glob("*"):
            f.unlink()
    else:
        ipc_dir.mkdir(parents=True, exist_ok=True)

    # Launch detached live editor with isolated IPC dir
    p_launch = run_cmd([
        sys.executable, str(CLI), "launch",
        "--demo",
        "--res", "1280x720",
        "--ipc-dir", str(ipc_dir),
    ], timeout=30)
    d_launch = parse_json_stdout(p_launch, "cli launch (IPC)")
    if d_launch is None or not d_launch.get("ok"):
        record("live ipc launch", False, str(d_launch))
        return
    pid = d_launch.get("pid")
    record("live ipc launch", True, f"pid={pid}, state_running={d_launch.get('state', {}).get('running')}")

    live_png = TESTS_DIR / "out_live_ipc.png"
    try:
        # state
        ps = run_cmd([sys.executable, str(CLI), "live", "--ipc-dir", str(ipc_dir), "state"])
        ds = parse_json_stdout(ps, "live state")
        record("live state", ps.returncode == 0 and ds is not None and ds.get("ok", True) is not False, f"entities={(ds or {}).get('state', ds or {}).get('entityCount')}")

        # spawn
        psp = run_cmd([
            sys.executable, str(CLI), "live", "--ipc-dir", str(ipc_dir), "spawn",
            "--name", "LiveTestOrb",
            "--mesh", "Sphere",
            "--material", "GildedBronze",
            "--pos", "0,2.5,2.0",
            "--scale", "0.8,0.8,0.8",
        ])
        dsp = parse_json_stdout(psp, "live spawn")
        record("live spawn", psp.returncode == 0 and bool((dsp or {}).get("ok")), str((dsp or {}).get("message", "")))

        # setting
        pse = run_cmd([
            sys.executable, str(CLI), "live", "--ipc-dir", str(ipc_dir), "setting",
            "--key", "timeOfDay",
            "--value", "17.4",
        ])
        dse = parse_json_stdout(pse, "live setting")
        record("live setting", pse.returncode == 0 and bool((dse or {}).get("ok")), str((dse or {}).get("message", "")))

        # screenshot
        psh = run_cmd([
            sys.executable, str(CLI), "live", "--ipc-dir", str(ipc_dir), "screenshot",
            str(live_png),
        ])
        dsh = parse_json_stdout(psh, "live screenshot")
        record("live screenshot", psh.returncode == 0 and bool((dsh or {}).get("ok")) and live_png.exists(), f"png_exists={live_png.exists()}")

        # quit
        pq = run_cmd([sys.executable, str(CLI), "live", "--ipc-dir", str(ipc_dir), "quit"])
        dq = parse_json_stdout(pq, "live quit")
        time.sleep(1.2)
        still_running = False
        if pid:
            chk = run_cmd(["powershell", "-NoProfile", "-Command", f"if (Get-Process -Id {pid} -ErrorAction SilentlyContinue) {{ 'ALIVE' }} else {{ 'EXITED' }}"])
            still_running = "ALIVE" in chk.stdout
        record("live quit & clean exit", pq.returncode == 0 and bool((dq or {}).get("ok")) and not still_running, f"pid={pid}, exited={not still_running}")
    finally:
        # Failsafe cleanup only if quit failed
        if pid:
            run_cmd(["powershell", "-NoProfile", "-Command", f"Stop-Process -Id {pid} -Force -ErrorAction SilentlyContinue"])


def test_docs_and_configs() -> None:
    json_files = [
        ENGINE_DIR / "docs" / "scene.schema.json",
        ENGINE_DIR / ".mcp.json",
        ENGINE_DIR / "opencode.json",
        ENGINE_DIR / "tools_configs" / "hermes_mcp.json",
    ]
    for jf in json_files:
        try:
            json.loads(jf.read_text(encoding="utf-8"))
            record(f"config JSON {jf.relative_to(ENGINE_DIR)}", True, f"{jf.stat().st_size}B")
        except Exception as e:
            record(f"config JSON {jf.relative_to(ENGINE_DIR)}", False, str(e))

    toml_f = ENGINE_DIR / "tools_configs" / "codex_config.toml"
    try:
        tomllib.loads(toml_f.read_text(encoding="utf-8"))
        record("config TOML codex_config.toml", True, f"{toml_f.stat().st_size}B")
    except Exception as e:
        record("config TOML codex_config.toml", False, str(e))

    md_files = [
        ENGINE_DIR / "AGENTS.md",
        ENGINE_DIR / "CLAUDE.md",
        ENGINE_DIR / ".agents" / "skills" / "helios-engine" / "SKILL.md",
        ENGINE_DIR / "docs" / "AGENT_GUIDE.md",
        ENGINE_DIR / "docs" / "AGENT_SETUP.md",
        ENGINE_DIR / "tools_configs" / "muse_agent.md",
    ]
    for mf in md_files:
        ok = mf.exists() and mf.stat().st_size > 200
        record(f"doc MD {mf.relative_to(ENGINE_DIR)}", ok, f"{mf.stat().st_size if mf.exists() else 0}B")

    # Disk budget check
    pd = run_cmd(["powershell", "-ExecutionPolicy", "Bypass", "-File", str(ENGINE_DIR / "scripts" / "check_disk.ps1")])
    budget_line = next((ln.strip() for ln in pd.stdout.splitlines() if "Budget:" in ln), "")
    record("disk budget (< 50 GB)", pd.returncode == 0, budget_line)


def main() -> int:
    test_headless_engine_flags()
    test_vulkan_validation_blank()
    test_cli_agent_game_loop()
    test_mcp_stdio()
    test_live_ipc()
    test_docs_and_configs()

    out_path = TESTS_DIR / "agent_e2e_results.json"
    out_path.write_text(json.dumps(results, indent=2), encoding="utf-8")
    print(f"\nSUMMARY: passed={results['passed']} failed={results['failed']}")
    return 0 if results["failed"] == 0 else 1


if __name__ == "__main__":
    raise SystemExit(main())
