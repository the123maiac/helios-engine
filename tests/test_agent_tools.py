#!/usr/bin/env python3
"""Offline tests for Helios Engine AI tooling (no compiled binary or GPU required)."""
from __future__ import annotations

import json
import struct
import shutil
import subprocess
import sys
import tempfile
import tomllib
from pathlib import Path

ENGINE_DIR = Path(__file__).resolve().parent.parent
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


def run_cmd(args: list[str], timeout: int = 60) -> subprocess.CompletedProcess:
    return subprocess.run(
        args,
        cwd=str(ENGINE_DIR),
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=timeout,
    )


def run_cli(*args: str) -> tuple[subprocess.CompletedProcess, dict | list | None]:
    p = run_cmd([sys.executable, str(CLI), *args])
    try:
        return p, json.loads(p.stdout)
    except Exception:
        return p, None


def test_cli_global_flags() -> None:
    p, data = run_cli("status", "--pretty", "--config", "Debug")
    pretty = p.stdout.startswith("{\n  ")
    ok = (
        isinstance(data, dict)
        and p.returncode == 0
        and data.get("ok") is True
        and data.get("binary", {}).get("config") == "Debug"
        and pretty
    )
    record("cli global flags after subcommand (--pretty/--config)", ok, f"rc={p.returncode}, pretty={pretty}")

    p2, data2 = run_cli("--config=Debug", "--pretty", "status")
    ok2 = isinstance(data2, dict) and p2.returncode == 0 and data2.get("binary", {}).get("config") == "Debug"
    record("cli global flags before subcommand", ok2, f"rc={p2.returncode}")


def test_cli_scene_workflow(tmp: Path) -> None:
    scene = tmp / "offline_scene.json"

    p, d = run_cli("scene", "create", str(scene), "--template", "blank")
    names = [e.get("name") for e in (d or {}).get("entities", [])] if isinstance(d, dict) else []
    info = None
    if isinstance(d, dict) and d.get("ok") and scene.exists():
        _, info = run_cli("scene", "info", str(scene), "--full")
    ent_names = [e.get("name") for e in (info or {}).get("entities", [])] if isinstance(info, dict) else []
    record(
        "offline scene create fallback matches blank (SunLight + Ground)",
        p.returncode == 0 and isinstance(d, dict) and d.get("ok") and d.get("entityCount") == 2 and set(ent_names) == {"SunLight", "Ground"},
        f"rc={p.returncode}, entities={ent_names or names}",
    )

    p, d = run_cli("scene", "create", str(scene), "--template", "blank")
    record("scene create refuses overwrite", p.returncode != 0 and isinstance(d, dict) and d.get("ok") is False, f"rc={p.returncode}")

    p, d = run_cli("scene", "set-settings", str(scene), "--key", "timeOfDay", "--value", "17.5")
    ok = p.returncode == 0 and isinstance(d, dict) and d.get("renderSettings", {}).get("timeOfDay") == 17.5
    record("cli scene set-settings --key/--value", ok, f"timeOfDay={(d or {}).get('renderSettings', {}).get('timeOfDay') if isinstance(d, dict) else None}")

    p, d = run_cli("scene", "set-settings", str(scene), "--json", json.dumps({"sunIntensity": 12.0, "bloomIntensity": 0.12}))
    ok = p.returncode == 0 and isinstance(d, dict) and d.get("renderSettings", {}).get("sunIntensity") == 12.0
    record("cli scene set-settings --json", ok, "ok" if ok else str(d))

    p, d = run_cli(
        "scene", "add-entity", str(scene),
        "--name", "HeroOrb",
        "--mesh", "Sphere",
        "--material", "GildedBronze",
        "--pos", "1,2,3",
        "--light-json", json.dumps({"type": "Point", "color": [1, 0.5, 0.1], "intensity": 20}),
        "--script", "assets/scripts/spin.luau",
        "--script-disabled",
    )
    ent = (d or {}).get("entity", {}) if isinstance(d, dict) else {}
    ok = (
        p.returncode == 0
        and isinstance(d, dict)
        and d.get("ok") is True
        and ent.get("light", {}).get("type") == 1
        and ent.get("script", {}).get("enabled") is False
    )
    record("cli scene add-entity enum normalization + --script-disabled", ok, f"rc={p.returncode}")

    p, d = run_cli(
        "scene", "update-entity", str(scene),
        "--name", "HeroOrb", "--pos", "4,5,6", "--visible", "false", "--new-name", "RenamedOrb",
    )
    ent = (d or {}).get("entity", {}) if isinstance(d, dict) else {}
    ok = (
        p.returncode == 0
        and ent.get("name") == "RenamedOrb"
        and ent.get("transform", {}).get("position") == [4.0, 5.0, 6.0]
        and ent.get("meshRenderer", {}).get("visible") is False
    )
    record("cli scene update-entity", ok, f"rc={p.returncode}")

    p, d = run_cli("world", "terrain", "--scene", str(scene), "--style", "valley", "--size", "100", "--max-height", "12", "--seed", "7")
    ok = p.returncode == 0 and isinstance(d, dict) and d.get("ok") and d.get("entity", {}).get("terrain", {}).get("resolution") == 128
    record("cli world terrain", ok, f"rc={p.returncode}")

    p, d = run_cli("world", "foliage", "--scene", str(scene), "--mesh", "GrassTuft", "--material", "FoliageGrass", "--density", "1.0", "--radius", "40")
    ok = p.returncode == 0 and isinstance(d, dict) and d.get("ok") and "foliage" in d.get("entity", {})
    record("cli world foliage", ok, f"rc={p.returncode}")

    p, d = run_cli("world", "architecture", "--scene", str(scene), "--style", "lantern_alley", "--count", "4")
    ok = p.returncode == 0 and isinstance(d, dict) and d.get("ok") and int(d.get("createdCount", 0)) > 0
    record("cli world architecture", ok, f"created={(d or {}).get('createdCount') if isinstance(d, dict) else None}")

    p, d = run_cli("prefab", "list")
    ok = p.returncode == 0 and isinstance(d, dict) and d.get("count", 0) >= 4
    record("cli prefab list", ok, f"count={(d or {}).get('count') if isinstance(d, dict) else None}")

    p, d = run_cli("prefab", "spawn", "assets/prefabs/brazier.prefab.json", "--scene", str(scene), "--pos", "2,0,2")
    ok = p.returncode == 0 and isinstance(d, dict) and d.get("ok") and len(d.get("spawnedIds", [])) == 3
    record("cli prefab spawn", ok, f"spawned={(d or {}).get('spawnedIds') if isinstance(d, dict) else None}")

    p, d = run_cli("scene", "delete-entity", str(scene), "--name", "RenamedOrb")
    ok = p.returncode == 0 and isinstance(d, dict) and d.get("ok") and len(d.get("deletedIds", [])) == 1
    record("cli scene delete-entity", ok, f"remaining={(d or {}).get('remaining') if isinstance(d, dict) else None}")


def test_cli_script_content_and_attach(tmp: Path) -> None:
    scene = tmp / "script_scene.json"
    run_cli("scene", "create", str(scene), "--template", "blank")
    run_cli("scene", "add-entity", str(scene), "--name", "ScriptedProp", "--mesh", "Cube", "--material", "Travertine")

    script_tpl = tmp / "template_script.luau"
    p, d = run_cli("script", "create", str(script_tpl), "--template", "spin")
    text = script_tpl.read_text(encoding="utf-8") if script_tpl.exists() else ""
    ok = p.returncode == 0 and isinstance(d, dict) and d.get("ok") and "onUpdate" in text
    record("cli script create --template", ok, f"rc={p.returncode}")

    script_inline = tmp / "inline_script.luau"
    src = "-- custom inline\nfunction onStart(entity) end\n"
    p, d = run_cli("script", "create", str(script_inline), "--content", src)
    text = script_inline.read_text(encoding="utf-8") if script_inline.exists() else ""
    ok = p.returncode == 0 and isinstance(d, dict) and d.get("ok") and text == src
    record("cli script create --content", ok, f"rc={p.returncode}")

    src_file = tmp / "source.luau"
    src_file.write_text("-- custom file\nfunction onUpdate(entity, dt) end\n", encoding="utf-8")
    script_from_file = tmp / "file_script.luau"
    p, d = run_cli("script", "create", str(script_from_file), "--content-file", str(src_file))
    text = script_from_file.read_text(encoding="utf-8") if script_from_file.exists() else ""
    ok = p.returncode == 0 and isinstance(d, dict) and d.get("ok") and text == src_file.read_text(encoding="utf-8")
    record("cli script create --content-file", ok, f"rc={p.returncode}")

    p, d = run_cli("script", "attach", str(scene), "--entity", "ScriptedProp", "--script", str(script_inline))
    ent = (d or {}).get("entity", {}) if isinstance(d, dict) else {}
    ok = p.returncode == 0 and ent.get("script", {}).get("scriptPath") == str(script_inline) and ent.get("script", {}).get("enabled") is True
    record("cli script attach", ok, f"rc={p.returncode}")

    p, d = run_cli("script", "list", "--dir", str(tmp))
    ok = p.returncode == 0 and isinstance(d, dict) and d.get("count", 0) >= 4
    record("cli script list", ok, f"count={(d or {}).get('count') if isinstance(d, dict) else None}")


def test_cli_scene_lint(tmp: Path) -> None:
    for rel in ("assets/scenes/blank_starter.json", "assets/scenes/temple_courtyard.json", "assets/scenes/valley_demo.json"):
        p, d = run_cli("scene", "lint", rel)
        ok = (
            p.returncode == 0
            and isinstance(d, dict)
            and d.get("ok") is True
            and d.get("valid") is True
            and d.get("offline") is True
            and d.get("errors") == []
        )
        record(f"cli scene lint shipped scene {rel}", ok, f"rc={p.returncode}, errors={(d or {}).get('errors') if isinstance(d, dict) else d}")

    bad = tmp / "bad_scene.json"
    bad.write_text(
        json.dumps(
            {
                "version": 1,
                "unknownTop": 1,
                "renderSettings": {
                    "timeOfDay": 25.0,
                    "renderScale": 2.0,
                    "sunIntensity": 1.5,
                    "unknownSetting": 1,
                },
                "entities": [
                    {
                        "id": 1,
                        "name": "Broken",
                        "parent": 99,
                        "transform": {"position": [0, 0, "oops"], "scale": [1, 0, 1]},
                        "meshRenderer": {"meshName": "Cube", "albedoTint": [1, 1, 1]},
                        "script": {"scriptPath": "assets/scripts/does_not_exist.luau"},
                        "rigidBody": {"type": "dynamic", "mass": 0},
                        "collider": {"type": "hexagon"},
                        "light": {"type": "beam", "intensity": -5},
                        "audioSource": {"clipName": "not_a_clip"},
                    },
                    {"id": 1, "name": "DuplicateId", "rigidBody": {"type": "bogus"}},
                    {"id": 3, "name": "CycleA", "parent": 4},
                    {"id": 4, "name": "CycleB", "parent": 3},
                ],
            },
            allow_nan=True,
        ),
        encoding="utf-8",
    )
    p, d = run_cli("scene", "lint", str(bad))
    errors = (d or {}).get("errors", []) if isinstance(d, dict) else []
    warnings = (d or {}).get("warnings", []) if isinstance(d, dict) else []
    missing_scripts = (d or {}).get("missingScripts", []) if isinstance(d, dict) else []
    def has_error(fragment: str) -> bool:
        return any(fragment in e for e in errors)
    ok_errors = all(
        has_error(fragment)
        for fragment in (
            "duplicate entity id 1",
            "missing parent id 99",
            "Hierarchy cycle",
            "must be > 0",
            "missing script",
            "dynamic rigidBody mass must be > 0",
            "invalid rigidBody.type",
            "invalid collider.type",
            "invalid light.type",
            "invalid light intensity",
        )
    )
    ok = (
        p.returncode != 0
        and isinstance(d, dict)
        and d.get("ok") is False
        and d.get("valid") is False
        and ok_errors
        and "assets/scripts/does_not_exist.luau" in missing_scripts
        and any("Unknown top-level key 'unknownTop'" in w for w in warnings)
        and any("timeOfDay outside [0, 24]" in w for w in warnings)
        and any("renderScale outside [0.5, 1.0]" in w for w in warnings)
        and any("unknown audio clip 'not_a_clip'" in w for w in warnings)
    )
    record(
        "cli scene lint reports structural errors and warnings offline",
        ok,
        f"rc={p.returncode}, errors={len(errors)}, warnings={len(warnings)}",
    )

    nan_scene = tmp / "nan_scene.json"
    nan_scene.write_text(
        json.dumps({
            "version": 1,
            "renderSettings": {"sunIntensity": float("nan")},
            "entities": [],
        }, allow_nan=True),
        encoding="utf-8",
    )
    p_nan, d_nan = run_cli("scene", "lint", str(nan_scene))
    nan_errors = (d_nan or {}).get("errors", []) if isinstance(d_nan, dict) else []
    record(
        "cli scene lint rejects non-standard NaN JSON",
        p_nan.returncode != 0
        and isinstance(d_nan, dict)
        and d_nan.get("ok") is False
        and any("Non-standard JSON constant" in e for e in nan_errors),
        f"rc={p_nan.returncode}, errors={nan_errors[:1]}",
    )

    missing = tmp / "nope.json"
    p, d = run_cli("scene", "lint", str(missing))
    ok = p.returncode != 0 and isinstance(d, dict) and d.get("ok") is False and d.get("errors")
    record("cli scene lint missing file fails cleanly", ok, f"rc={p.returncode}")


def test_installers(tmp: Path) -> None:
    if sys.platform != "win32":
        record("install scripts (Windows-only)", True, f"skipped on {sys.platform}")
        return

    ps = shutil.which("powershell.exe") or shutil.which("pwsh") or shutil.which("powershell")
    if not ps:
        record("install scripts (PowerShell unavailable)", True, "skipped: PowerShell not found")
        return

    p = run_cmd([ps, "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", str(ENGINE_DIR / "scripts" / "install.ps1"), "-DryRun"])
    ok = (
        p.returncode == 0
        and "[Helios Install]" in p.stdout
        and "Dry run complete" in p.stdout
    )
    record("scripts/install.ps1 -DryRun", ok, f"rc={p.returncode}")

    out_dir = tmp / "agent-configs"
    args = [
        ps, "-NoProfile", "-ExecutionPolicy", "Bypass",
        "-File", str(ENGINE_DIR / "scripts" / "install_agents.ps1"),
        "-OutDir", str(out_dir), "-Force", "-Json",
    ]
    p = run_cmd(args, timeout=90)
    try:
        data = json.loads(p.stdout)
    except Exception as exc:
        record("scripts/install_agents.ps1 -Json", False, f"rc={p.returncode}, non-JSON stdout: {exc}, stderr={p.stderr[:200]!r}")
        return
    files = {Path(f["path"]).name: Path(f["path"]) for f in data.get("files", [])}
    expected_files = {
        "mcp.json", "claude_mcp.json", "hermes_mcp.json", "opencode.json",
        "codex_config.toml", "muse_agent.md", "claude_mcp_add.txt", "README.md",
    }
    ok = (
        p.returncode == 0
        and data.get("ok") is True
        and data.get("checks", {}).get("cliStatus") is True
        and data.get("checks", {}).get("mcpHandshake") is True
        and expected_files <= set(files)
        and all(path.exists() for path in files.values())
    )
    record("scripts/install_agents.ps1 generates and self-tests configs", ok, f"rc={p.returncode}, files={len(files)}")

    mcp_ok = opencode_ok = toml_ok = muse_ok = False
    if "mcp.json" in files:
        try:
            mcp = json.loads(files["mcp.json"].read_text(encoding="utf-8"))
            helios = mcp["mcpServers"]["helios"]
            mcp_ok = (
                Path(helios["args"][-1]).name == "helios_mcp.py"
                and Path(helios["args"][-1]).exists()
                and Path(helios["cwd"]).resolve() == ENGINE_DIR.resolve()
                and "<path-to-helios-engine>" not in files["mcp.json"].read_text(encoding="utf-8")
            )
        except Exception:
            mcp_ok = False
    record("generated mcp.json has absolute checkout paths", mcp_ok, str(files.get("mcp.json", "")))

    if "opencode.json" in files:
        try:
            oc = json.loads(files["opencode.json"].read_text(encoding="utf-8"))
            cmd = oc["mcp"]["helios"]["command"]
            opencode_ok = isinstance(cmd, list) and cmd[-1].endswith("tools/helios_mcp.py") and "<path-to-helios-engine>" not in json.dumps(oc)
        except Exception:
            opencode_ok = False
    record("generated opencode.json is valid and absolute", opencode_ok, str(files.get("opencode.json", "")))

    if "codex_config.toml" in files:
        try:
            cfg = tomllib.loads(files["codex_config.toml"].read_text(encoding="utf-8"))
            srv = cfg["mcp_servers"]["helios"]
            toml_ok = Path(srv["args"][-1]).name == "helios_mcp.py" and Path(srv["args"][-1]).exists() and Path(srv["cwd"]).resolve() == ENGINE_DIR.resolve()
        except Exception:
            toml_ok = False
    record("generated codex_config.toml is valid TOML", toml_ok, str(files.get("codex_config.toml", "")))

    if "muse_agent.md" in files:
        text = files["muse_agent.md"].read_text(encoding="utf-8")
        muse_ok = "<path-to-helios-engine>" not in text and str(ENGINE_DIR) in text
    record("generated muse_agent.md has checkout paths filled in", muse_ok, str(files.get("muse_agent.md", "")))

    if ps and out_dir.exists():
        # Second run without -Force should detect identical content as unchanged.
        p2 = run_cmd([
            ps, "-NoProfile", "-ExecutionPolicy", "Bypass",
            "-File", str(ENGINE_DIR / "scripts" / "install_agents.ps1"),
            "-OutDir", str(out_dir), "-Json",
        ], timeout=90)
        try:
            data2 = json.loads(p2.stdout)
            statuses = {f["status"] for f in data2.get("files", [])}
            unchanged_ok = p2.returncode == 0 and data2.get("ok") is True and statuses == {"unchanged"}
        except Exception:
            unchanged_ok = False
        record("scripts/install_agents.ps1 is idempotent", unchanged_ok, f"rc={p2.returncode}")


def test_mcp_offline(tmp: Path) -> None:
    scene = tmp / "mcp_scene.json"
    script = tmp / "mcp_script.luau"
    requests = [
        {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"protocolVersion": "2025-03-26", "capabilities": {}, "clientInfo": {"name": "offline", "version": "1.0"}}},
        {"jsonrpc": "2.0", "method": "notifications/initialized"},
        {"jsonrpc": "2.0", "id": 2, "method": "ping"},
        {"jsonrpc": "2.0", "id": 3, "method": "tools/list"},
        {"jsonrpc": "2.0", "id": 4, "method": "tools/call", "params": {"name": "helios_status", "arguments": {}}},
        {"jsonrpc": "2.0", "id": 5, "method": "tools/call", "params": {"name": "helios_scene_create", "arguments": {"path": str(scene), "template": "blank"}}},
        {"jsonrpc": "2.0", "id": 6, "method": "tools/call", "params": {"name": "helios_scene_add_entity", "arguments": {"path": str(scene), "name": "McpOrb", "mesh": "Sphere", "material": "GildedBronze", "position": [1, 2, 3]}}},
        {"jsonrpc": "2.0", "id": 7, "method": "tools/call", "params": {"name": "helios_script_create", "arguments": {"path": str(script), "content": "-- mcp\nfunction onStart(e) end\n"}}},
        {"jsonrpc": "2.0", "id": 8, "method": "tools/call", "params": {"name": "helios_script_attach", "arguments": {"scene": str(scene), "entity": "McpOrb", "script": str(script)}}},
        {"jsonrpc": "2.0", "id": 9, "method": "tools/call", "params": {"name": "helios_script_list", "arguments": {"dir": str(tmp)}}},
        {"jsonrpc": "2.0", "id": 10, "method": "tools/call", "params": {"name": "helios_list_prefabs", "arguments": {}}},
        {"jsonrpc": "2.0", "id": 11, "method": "tools/call", "params": {"name": "helios_live_state", "arguments": {}}},
        {"jsonrpc": "2.0", "id": 12, "method": "tools/call", "params": {"name": "helios_scene_lint", "arguments": {"path": str(scene)}}},
    ]
    payload = "\n".join(json.dumps(r) for r in requests) + "\n"
    p = subprocess.run(
        [sys.executable, str(MCP)],
        cwd=str(ENGINE_DIR),
        input=payload,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=60,
    )
    lines = [ln for ln in p.stdout.splitlines() if ln.strip()]
    if p.returncode != 0 or len(lines) != len(requests) - 1:
        record("mcp offline stdio session", False, f"rc={p.returncode}, lines={len(lines)}, stderr={p.stderr[:300]!r}")
        return
    try:
        msgs = {m["id"]: m for m in (json.loads(ln) for ln in lines)}
    except Exception as exc:
        record("mcp offline stdio session", False, f"non-JSON stdout: {exc}")
        return

    record("mcp offline stdio session", p.returncode == 0, f"lines={len(lines)}")

    tools = msgs[3]["result"]["tools"]
    tool_names = {t["name"] for t in tools}
    required = {
        "helios_doctor", "helios_scene_lint", "helios_script_create", "helios_script_attach",
        "helios_generate_terrain", "helios_playtest_audit", "helios_export_game",
    }
    record(
        "mcp tools/list exposes 31 tools including helios_scene_lint and helios_script_attach",
        len(tool_names) == 31 and required <= tool_names,
        f"count={len(tool_names)}",
    )

    def call_data(msg_id: int) -> dict | None:
        res = msgs[msg_id].get("result", {})
        if res.get("isError"):
            return None
        try:
            return json.loads(res["content"][0]["text"])
        except Exception:
            return None

    status = call_data(4)
    ok = isinstance(status, dict) and status.get("ok") is True and "liveEditor" in status
    record("mcp helios_status", ok, f"engineDir={(status or {}).get('engineDir') if isinstance(status, dict) else None}")

    created = call_data(5)
    ok = isinstance(created, dict) and created.get("ok") is True and created.get("entityCount") == 2
    record("mcp helios_scene_create", ok, f"entities={(created or {}).get('entityCount') if isinstance(created, dict) else None}")

    added = call_data(6)
    ok = isinstance(added, dict) and added.get("ok") is True and added.get("entity", {}).get("meshRenderer", {}).get("meshName") == "Sphere"
    record("mcp helios_scene_add_entity", ok, f"id={(added or {}).get('entity', {}).get('id') if isinstance(added, dict) else None}")

    screated = call_data(7)
    ok = isinstance(screated, dict) and screated.get("ok") is True and script.exists()
    record("mcp helios_script_create content", ok, f"path={(screated or {}).get('relativePath') if isinstance(screated, dict) else None}")

    attached = call_data(8)
    ok = isinstance(attached, dict) and attached.get("ok") is True and attached.get("entity", {}).get("script", {}).get("scriptPath") == str(script)
    record("mcp helios_script_attach", ok, f"rc_ok={ok}")

    listed = call_data(9)
    ok = isinstance(listed, dict) and listed.get("ok") is True and listed.get("count", 0) >= 1
    record("mcp helios_script_list", ok, f"count={(listed or {}).get('count') if isinstance(listed, dict) else None}")

    prefabs = call_data(10)
    ok = isinstance(prefabs, dict) and prefabs.get("ok") is True and prefabs.get("count", 0) >= 4
    record("mcp helios_list_prefabs", ok, f"count={(prefabs or {}).get('count') if isinstance(prefabs, dict) else None}")

    lstate = call_data(11)
    ok = isinstance(lstate, dict) and lstate.get("running") is False
    record("mcp helios_live_state offline", ok, f"running={(lstate or {}).get('running') if isinstance(lstate, dict) else None}")

    linted = call_data(12)
    ok = isinstance(linted, dict) and linted.get("ok") is True and linted.get("offline") is True and linted.get("valid") is True
    record("mcp helios_scene_lint", ok, f"errors={(linted or {}).get('errors') if isinstance(linted, dict) else None}")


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
        except Exception as exc:
            record(f"config JSON {jf.relative_to(ENGINE_DIR)}", False, str(exc))

    toml_f = ENGINE_DIR / "tools_configs" / "codex_config.toml"
    try:
        tomllib.loads(toml_f.read_text(encoding="utf-8"))
        record("config TOML codex_config.toml", True, f"{toml_f.stat().st_size}B")
    except Exception as exc:
        record("config TOML codex_config.toml", False, str(exc))

    for rel in (
        "tools_configs/codex_config.toml",
        "tools_configs/hermes_mcp.json",
        "tools_configs/muse_agent.md",
        "tests/run_v3_checks.py",
        "scripts/install.ps1",
        "scripts/install_agents.ps1",
        "ROADMAP.md",
    ):
        text = (ENGINE_DIR / rel).read_text(encoding="utf-8")
        ok = "zecha" not in text and "breach thing" not in text and "C:\\Users\\terps" not in text and "C:/Users/terps" not in text
        record(f"no hardcoded machine path in {rel}", ok, "portable")

    roadmap = (ENGINE_DIR / "ROADMAP.md").read_text(encoding="utf-8")
    roadmap_needles = ["v3.1", "helios_scene_lint", "scene lint", "install.ps1", "install_agents.ps1", "AI Agent Tooling Track"]
    missing = [n for n in roadmap_needles if n not in roadmap]
    record("ROADMAP.md covers engine + agent tooling milestones", not missing, f"missing={missing}" if missing else "ok")
    for rel in ("README.md", "AGENTS.md", "CLAUDE.md"):
        text = (ENGINE_DIR / rel).read_text(encoding="utf-8")
        record(f"ROADMAP.md linked from {rel}", "ROADMAP.md" in text, "linked")

    for rel in ("docs/EDITOR_ASSISTANT_PLAN.md", "docs/BEGINNERS_GUIDE_PLAN.md"):
        path = ENGINE_DIR / rel
        text = path.read_text(encoding="utf-8") if path.exists() else ""
        record(f"plan doc exists {rel}", len(text) > 400, f"{len(text)} chars")
        readme = (ENGINE_DIR / "README.md").read_text(encoding="utf-8")
        record(f"README links {rel}", rel in readme, "linked")

    doc_expectations = {
        "AGENTS.md": ["31 tools", "helios_scene_lint", "scene lint", "helios_script_attach", "--content", "install.ps1", "install_agents.ps1", "ROADMAP.md"],
        "CLAUDE.md": ["31 tools", "helios_scene_lint", "scene lint", "helios_script_attach", "install.ps1", "install_agents.ps1", "ROADMAP.md"],
        "README.md": ["31 tools", "helios_scene_lint", "scene lint", "install.ps1", "install_agents.ps1", "ROADMAP.md"],
        ".agents/skills/helios-engine/SKILL.md": ["31", "helios_script_attach", "helios_scene_lint", "scene lint", "install.ps1", "install_agents.ps1"],
        "tools_configs/muse_agent.md": ["31 tools", "helios_script_attach", "helios_scene_lint", "--content", "scene lint"],
        "docs/AGENT_GUIDE.md": ["--content", "script attach", "scene lint", "helios_scene_lint", "install.ps1", "install_agents.ps1"],
        "docs/AGENT_SETUP.md": ["install.ps1", "install_agents.ps1", "helios_scene_lint", ".helios/agent-configs"],
    }
    for rel, needles in doc_expectations.items():
        text = (ENGINE_DIR / rel).read_text(encoding="utf-8")
        missing = [n for n in needles if n not in text]
        record(f"doc updated {rel}", not missing, f"missing={missing}" if missing else "ok")


def test_open_world(tmp: Path) -> None:
    p, d = run_cli("world", "voxel")
    streaming = (d or {}).get("streaming", {}) if isinstance(d, dict) else {}
    ok = (
        p.returncode == 0 and isinstance(d, dict) and d.get("ok") is True
        and d.get("blockCount", 0) >= 15 and d.get("biomeCount", 0) >= 6
        and streaming.get("desiredChunkCount") == 197  # circular r=8
        and streaming.get("simulatedChunkCount") == 13
        and (d.get("rendering") or {}).get("meshing") == "greedy"
        and (d.get("rendering") or {}).get("ambientOcclusion") is True
    )
    record("cli world voxel default config + streaming preview", ok,
           f"rc={p.returncode}, desired={streaming.get('desiredChunkCount')}")

    custom = json.loads((ENGINE_DIR / "assets" / "world" / "default_open_world.json").read_text(encoding="utf-8"))
    custom["streaming"]["renderDistanceChunks"] = 4
    custom["streaming"]["simulationDistanceChunks"] = 2
    custom["blocks"].append({"id": 100, "name": "ruby_block", "displayName": "Ruby Block",
                              "materialName": "VoxelRuby", "hardness": 5.0, "lightEmission": 4})
    custom["biomes"][0]["surfaceBlock"] = "ruby_block"
    custom["rendering"] = {"meshing": "naive", "aoStrength": 0.4, "maxCachedChunkMeshes": 64}
    custom_path = tmp / "custom_world.json"
    custom_path.write_text(json.dumps(custom), encoding="utf-8")
    p, d = run_cli("world", "voxel", "--world-config", str(custom_path), "--center-chunk", "12,-4")
    streaming = (d or {}).get("streaming", {}) if isinstance(d, dict) else {}
    ok = (
        p.returncode == 0 and isinstance(d, dict) and d.get("ok") is True
        and streaming.get("desiredChunkCount") == 49  # circular r=4
        and streaming.get("nearestChunks", [{}])[0].get("coord") == [12, -4]
        and "ruby_block" in (d or {}).get("blocks", [])
        and (d.get("rendering") or {}).get("meshing") == "naive"
        and (d.get("rendering") or {}).get("maxCachedChunkMeshes") == 64
    )
    record("cli world voxel custom config (render distance, block, biome)", ok, f"rc={p.returncode}")

    custom["biomes"][0]["surfaceBlock"] = "does_not_exist"
    custom_path.write_text(json.dumps(custom), encoding="utf-8")
    p, d = run_cli("world", "voxel", "--world-config", str(custom_path))
    ok = p.returncode != 0 and isinstance(d, dict) and d.get("ok") is False and bool(d.get("errors"))
    record("cli world voxel rejects unknown biome block", ok, f"rc={p.returncode}")

    custom["biomes"][0]["surfaceBlock"] = "grass"
    custom["rendering"] = {"meshing": "ultra", "aoStrength": 2.0}
    custom_path.write_text(json.dumps(custom), encoding="utf-8")
    p, d = run_cli("world", "voxel", "--world-config", str(custom_path))
    ok = p.returncode != 0 and isinstance(d, dict) and d.get("ok") is False and len(d.get("errors", [])) >= 2
    record("cli world voxel rejects invalid rendering config", ok, f"rc={p.returncode}")

    compiler = next((shutil.which(c) for c in ("g++", "clang++", "c++") if shutil.which(c)), None)
    if compiler is None:
        record("open_world C++ core tests", True, "skipped: no C++ compiler on PATH")
        return
    exe = tmp / "test_open_world.exe"
    build = run_cmd([compiler, "-std=c++20", "-I", str(ENGINE_DIR / "src"),
                     str(ENGINE_DIR / "tests" / "test_open_world.cpp"),
                     str(ENGINE_DIR / "src" / "systems" / "open_world.cpp"),
                     "-o", str(exe)], timeout=180)
    run = run_cmd([str(exe)]) if build.returncode == 0 else build
    record("open_world C++ core tests",
           build.returncode == 0 and run.returncode == 0 and "all passed" in run.stdout,
           (run.stdout or run.stderr).strip()[:200])


def test_offline_scene_validation(tmp: Path) -> None:
    # Shipped scenes validate with no compiled binary (structural mode).
    for rel in ("assets/scenes/blank_starter.json", "assets/scenes/valley_demo.json"):
        p, d = run_cli("scene", "validate", rel)
        val = (d or {}).get("validation", {}) if isinstance(d, dict) else {}
        record(f"offline validate shipped {Path(rel).name}",
               p.returncode == 0 and val.get("valid") is True and val.get("errors") == [],
               f"rc={p.returncode}, mode={(d or {}).get('mode') if isinstance(d, dict) else None}")

    broken = tmp / "broken.json"
    broken.write_text(json.dumps({
        "version": 1,
        "renderSettings": {"timeOfDay": 25, "renderScale": 2.0},
        "entities": [
            {"id": 1, "name": "A", "parent": 2, "transform": {"scale": [1, 0, 1]}},
            {"id": 3, "name": "B", "parent": 99},
            {"id": 2, "name": "C", "parent": 1},
            {"id": 2, "name": "D"},
        ],
    }), encoding="utf-8")
    p, d = run_cli("scene", "validate", str(broken))
    errs = " | ".join((d or {}).get("validation", {}).get("errors", [])) if isinstance(d, dict) else ""
    record("offline validate catches dup id/parent/cycle/settings",
           p.returncode != 0 and all(k in errs for k in ("duplicate entity id", "missing parent", "cycle", "timeOfDay", "scale")),
           errs[:160])

    # NaN/Infinity must never reach scene JSON (invalid for the C++ loader).
    scene = tmp / "finite.json"
    run_cli("scene", "create", str(scene), "--template", "blank")
    before = scene.read_text(encoding="utf-8")
    p, d = run_cli("scene", "add-entity", str(scene), "--name", "Bad", "--pos", "nan,0,0")
    record("cli rejects non-finite position, scene unchanged",
           p.returncode != 0 and scene.read_text(encoding="utf-8") == before, f"rc={p.returncode}")
    p, d = run_cli("scene", "set-settings", str(scene), "--key", "timeOfDay", "--value", "inf")
    record("cli rejects non-finite setting, scene unchanged",
           p.returncode != 0 and scene.read_text(encoding="utf-8") == before, f"rc={p.returncode}")
def test_cli_scene_audit(tmp: Path) -> None:
    scene = tmp / "audit_scene.json"
    scene.write_text((ENGINE_DIR / "assets/scenes/blank_starter.json").read_text(encoding="utf-8"), encoding="utf-8")
    p, d = run_cli("scene", "audit", str(scene))
    ok = p.returncode == 0 and isinstance(d, dict) and d.get("ok") is True and d.get("counts", {}).get("entities") == 2 and d.get("counts", {}).get("lights") == 1
    record("cli scene audit clean scene", ok, f"rc={p.returncode} counts={(d or {}).get('counts') if isinstance(d, dict) else None}")
    doc = json.loads(scene.read_text(encoding="utf-8"))
    bad = dict(doc["entities"][1]); bad["name"] = "Ground"; bad["transform"] = dict(bad["transform"], scale=[0, 1, 1])
    doc["entities"].append(bad)  # duplicate id + name + zero scale
    scene.write_text(json.dumps(doc), encoding="utf-8")
    p, d = run_cli("scene", "audit", str(scene), "--max-entities", "2")
    errs = " ".join((d or {}).get("errors", [])) if isinstance(d, dict) else ""
    ok = p.returncode != 0 and isinstance(d, dict) and d.get("ok") is False and "duplicate id" in errs and "zero scale" in errs and bool(d.get("budgetBreaches"))
    record("cli scene audit catches dup/zero-scale/budget", ok, f"rc={p.returncode} errors={errs[:120]}")

def test_cli_prefab_validate(tmp: Path) -> None:
    p, d = run_cli("prefab", "validate", "assets/prefabs/brazier.prefab.json")
    record("cli prefab validate shipped brazier", p.returncode == 0 and isinstance(d, dict) and d.get("ok") is True and d.get("counts", {}).get("entities") == 3, f"rc={p.returncode} d={d}")
    bad = tmp / "bad.prefab.json"
    bad.write_text(json.dumps({"type":"prefab","rootId":99,"entities":[{"id":1,"name":"A","parent":2,"transform":{"scale":[0,1,1]},"script":{"scriptPath":"assets/scripts/nope.luau"}},{"id":2,"name":"B","parent":1},{"id":1,"name":"C"}]}), encoding="utf-8")
    p, d = run_cli("prefab", "validate", str(bad))
    errs = " | ".join((d or {}).get("errors", [])) if isinstance(d, dict) else ""
    record("cli prefab validate catches root/dup/cycle/scale/script", p.returncode != 0 and all(k in errs for k in ("rootId", "duplicate entity id", "cycle", "zero scale", "script not found")), errs[:200])


def test_cli_model_validate(tmp: Path) -> None:
    doc={"asset":{"version":"2.0"},"meshes":[{"primitives":[{"attributes":{"POSITION":0,"NORMAL":1,"TEXCOORD_0":2},"indices":3}]}],
         "accessors":[{"count":3,"min":[-1,0,-1],"max":[1,2,1]},{"count":3},{"count":3},{"count":3}],"materials":[{}]}
    js=json.dumps(doc).encode(); js+=b" "*((-len(js))%4)
    glb=tmp/"tri.glb"; glb.write_bytes(b"glTF"+struct.pack("<II",2,12+8+len(js))+struct.pack("<I4s",len(js),b"JSON")+js)
    p,d=run_cli("model","validate",str(glb))
    record("cli model validate good GLB", p.returncode==0 and d.get("ok") and d.get("triangles")==1 and d.get("bounds")==[[-1,0,-1],[1,2,1]], f"rc={p.returncode} {d}")
    bad=tmp/"bad.glb"; bad.write_bytes(b"nope")
    p,d=run_cli("model","validate",str(bad))
    record("cli model validate rejects bad GLB", p.returncode!=0 and not d.get("ok"), f"rc={p.returncode}")

def main() -> int:
    test_cli_global_flags()
    with tempfile.TemporaryDirectory(prefix="helios_agent_offline_") as td:
        tmp = Path(td)
        for sub in ("scene", "scripts", "mcp"):
            (tmp / sub).mkdir(parents=True, exist_ok=True)
        test_cli_scene_workflow(tmp / "scene")
        test_cli_scene_lint(tmp / "scene")
        test_cli_scene_audit(tmp / "scene")
        test_cli_prefab_validate(tmp / "scene")
        test_cli_model_validate(tmp / "scene")
        test_cli_script_content_and_attach(tmp / "scripts")
        test_installers(tmp)
        test_mcp_offline(tmp / "mcp")
        test_open_world(tmp)
        test_offline_scene_validation(tmp / "scene")
    test_docs_and_configs()

    out_path = ENGINE_DIR / "tests" / "agent_offline_results.json"
    out_path.write_text(json.dumps(results, indent=2), encoding="utf-8")
    print(f"\nSUMMARY: passed={results['passed']} failed={results['failed']}")
    return 0 if results["failed"] == 0 else 1


if __name__ == "__main__":
    raise SystemExit(main())
