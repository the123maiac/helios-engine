import json, pathlib, subprocess, sys, time

td = pathlib.Path(r"c:\Users\zecha\Downloads\breach thing\engine\tests")
eng = td.parent
exe = eng / "build" / "Release" / "helios_engine.exe"
cli = eng / "tools" / "helios_cli.py"
mcp = eng / "tools" / "helios_mcp.py"

print("=== V3 BENCHMARK METRICS ===")
for n in ["v3_valley", "v3_valley_rt_off", "v3_demo_rt", "v3_closeup_rt", "v3_blank", "v3_runtime"]:
    p = td / f"{n}.json"
    if p.exists():
        d = json.loads(p.read_text(encoding="utf-8-sig"))
        print(
            f"{n:18s} fps={d.get('avgFps',0):6.1f} p99={d.get('p99FrameMs',0):6.2f}ms "
            f"gpu={d.get('gpuMs',0):5.2f}ms cpu={d.get('cpuMs',0):4.2f}ms "
            f"draws={d.get('drawCalls')} culled={d.get('culledDrawCalls')} tris={d.get('triangleCount')} "
            f"ents={d.get('entityCount')} vram={d.get('vramUsedMB',0):.1f}MB "
            f"rt={d.get('rtEnabled')} blas={d.get('blasCount')} tlas={d.get('tlasInstances')} "
            f"clust={d.get('clusterCount')}/{d.get('culledClusters')} fol={d.get('foliageInstances')} "
            f"skin={d.get('skinnedEntities')} err={d.get('errorCount')} warn={d.get('warningCount')}"
        )

ex = td / "v3_export_game.json"
if ex.exists():
    print("\n=== EXPORTED STANDALONE GAME ===")
    print(ex.read_text(encoding="utf-8-sig").strip())

print("\n=== V3 FEATURE CHECKS ===")
def jrun(args, timeout=60):
    p = subprocess.run(args, cwd=str(eng), capture_output=True, text=True, timeout=timeout)
    return p.returncode, p.stdout, p.stderr

# 1. Undo/Redo + Prefab + Animation + Playtest Audit batch test on Valley
batch = [
    {"cmd": "spawn_entity", "name": "UndoTestCube", "meshName": "Cube", "materialName": "GildedBronze", "position": [0, 3, 2]},
    {"cmd": "undo"},
    {"cmd": "redo"},
    {"cmd": "save_prefab", "entity": "UndoTestCube", "path": "tests/v3_tmp.prefab.json"},
    {"cmd": "spawn_prefab", "path": "tests/v3_tmp.prefab.json", "position": [1.5, 3, 2]},
    {"cmd": "get_hud_items"},
    {"cmd": "play"},
    {"cmd": "step_frames", "count": 30},
    {"cmd": "playtest_audit"},
]
bf = td / "v3_features_batch.json"
rf = td / "v3_features_report.json"
bf.write_text(json.dumps(batch, indent=2), encoding="utf-8")
rc, out, err = jrun([str(exe), "--valley", "--batch-commands", str(bf), "--res", "1280x720", "--json-report", str(rf)], timeout=90)
rep = json.loads(rf.read_text(encoding="utf-8-sig")) if rf.exists() else {}
for item in rep.get("batchResults", []):
    print(f"  BATCH [{item['index']}] {item['cmd']:16s} ok={item['ok']} msg={item['message']}")
    if item["cmd"] in ("get_hud_items", "playtest_audit"):
        print("     DATA:", json.dumps(item.get("data"))[:280])

# 2. MCP v3 tools list + world-builder CLI checks
reqs = [
    {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"protocolVersion": "2025-03-26", "capabilities": {}, "clientInfo": {"name": "v", "version": "3"}}},
    {"jsonrpc": "2.0", "method": "notifications/initialized"},
    {"jsonrpc": "2.0", "id": 2, "method": "tools/list"},
    {"jsonrpc": "2.0", "id": 3, "method": "tools/call", "params": {"name": "helios_list_prefabs", "arguments": {}}},
]
p_mcp = subprocess.run([sys.executable, str(mcp)], cwd=str(eng), input="\n".join(json.dumps(r) for r in reqs) + "\n", capture_output=True, text=True, timeout=30)
lines = [ln for ln in p_mcp.stdout.splitlines() if ln.strip()]
tools = json.loads(lines[1])["result"]["tools"] if len(lines) >= 2 else []
prefabs_resp = json.loads(lines[2])["result"] if len(lines) >= 3 else {}
print(f"  MCP: rc={p_mcp.returncode} lines={len(lines)} tools={len(tools)} prefabs_isErr={prefabs_resp.get('isError')}")

# 3. AI World-Builder CLI on temp scene
wb_scene = td / "v3_wb_scene.json"
if wb_scene.exists(): wb_scene.unlink()
for label, args in [
    ("create", [sys.executable, str(cli), "scene", "create", str(wb_scene), "--template", "blank"]),
    ("terrain", [sys.executable, str(cli), "world", "terrain", "--scene", str(wb_scene), "--style", "valley", "--size", "160", "--max-height", "12"]),
    ("foliage", [sys.executable, str(cli), "world", "foliage", "--scene", str(wb_scene), "--mesh", "GrassTuft", "--material", "FoliageGrass", "--density", "2.0", "--radius", "40"]),
    ("arch", [sys.executable, str(cli), "world", "architecture", "--scene", str(wb_scene), "--style", "lantern_alley", "--count", "6"]),
    ("validate", [sys.executable, str(cli), "scene", "validate", str(wb_scene)]),
]:
    rc, out, err = jrun(args)
    print(f"  WB {label:10s}: rc={rc} ok={('\"ok\": true' in out or '\"ok\":true' in out)}")

# 4. Disk check
rc, out, err = jrun(["powershell", "-ExecutionPolicy", "Bypass", "-File", str(eng / "scripts" / "check_disk.ps1")])
for ln in out.splitlines():
    if "Budget:" in ln:
        print("\n=== DISK ===\n" + ln.strip())
