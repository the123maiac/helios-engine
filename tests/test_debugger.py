#!/usr/bin/env python3
"""Runtime integration test for the Helios editor Luau script debugger.

Drives the debugger through the batch command surface (AgentBridge debug_*
commands) using a deterministic two-function fixture script, then verifies
breakpoint hits, call stack/locals snapshots, line-accurate stepping
(into/over/out), continue, dynamic breakpoint updates, abort and clean stop.

Requires a built build/Release/helios_engine.exe and a Vulkan-capable GPU.
"""
from __future__ import annotations

import json
import subprocess
import sys
import tempfile
from pathlib import Path

ENGINE_DIR = Path(__file__).resolve().parent.parent
TESTS_DIR = ENGINE_DIR / "tests"
EXE = ENGINE_DIR / "build" / "Release" / "helios_engine.exe"
SCENE = TESTS_DIR / "v3_debug_scene.json"
SCRIPT = TESTS_DIR / "debug_probe.luau"

results: dict = {"checks": [], "passed": 0, "failed": 0}


def record(name: str, ok: bool, detail: str = "") -> None:
    results["checks"].append({"name": name, "ok": ok, "detail": detail})
    if ok:
        results["passed"] += 1
        print(f"[PASS] {name}: {detail}")
    else:
        results["failed"] += 1
        print(f"[FAIL] {name}: {detail}", file=sys.stderr)


def run_debugger_batch() -> tuple[list[dict], list[dict], subprocess.CompletedProcess, str]:
    tmp_dir = Path(tempfile.mkdtemp(prefix="helios_debugger_"))
    batch_path = tmp_dir / "batch.json"
    report_path = tmp_dir / "report.json"
    commands = [
        {"cmd": "load_scene", "path": "tests/v3_debug_scene.json"},
        {"cmd": "debug_set_breakpoints", "breakpoints": [
            {"script": "debug_probe.luau", "line": 17, "enabled": True},
        ]},
        {"cmd": "play"},
        {"cmd": "step_frames", "count": 6},
        {"cmd": "debug_state"},                       # state 0: breakpoint hit before bump() call in onUpdate()

        {"cmd": "debug_set_breakpoints", "breakpoints": []},
        {"cmd": "debug_step", "mode": "into"},
        {"cmd": "step_frames", "count": 2},
        {"cmd": "debug_state"},                       # state 1: step into enters bump() line 6

        {"cmd": "debug_step", "mode": "over"},
        {"cmd": "step_frames", "count": 2},
        {"cmd": "debug_state"},                       # state 2: step over advances to bump() line 7

        {"cmd": "debug_step", "mode": "out"},
        {"cmd": "step_frames", "count": 2},
        {"cmd": "debug_state"},                       # state 3: step out returns to onUpdate()

        {"cmd": "debug_continue"},
        {"cmd": "step_frames", "count": 3},
        {"cmd": "debug_state"},                       # state 4: resumed, no breakpoints -> not paused

        {"cmd": "debug_set_breakpoints", "breakpoints": [
            {"script": "debug_probe.luau", "line": 17, "enabled": True},
        ]},
        {"cmd": "step_frames", "count": 4},
        {"cmd": "debug_state"},                       # state 5: dynamic breakpoint hits while running

        {"cmd": "debug_set_breakpoints", "breakpoints": []},
        {"cmd": "debug_step", "mode": "over"},
        {"cmd": "step_frames", "count": 2},
        {"cmd": "debug_state"},                       # state 6: step over skips bump() call to onUpdate() line 18

        {"cmd": "debug_abort"},
        {"cmd": "step_frames", "count": 3},
        {"cmd": "debug_state"},                       # state 7: abort clears pause

        {"cmd": "stop"},
        {"cmd": "step_frames", "count": 1},
        {"cmd": "debug_state"},                       # state 8: clean stop
    ]
    batch_path.write_text(json.dumps(commands, indent=2), encoding="utf-8")
    proc = subprocess.run(
        [str(EXE), "--batch-commands", str(batch_path), "--res", "640x360",
         "--json-report", str(report_path)],
        cwd=str(ENGINE_DIR),
        capture_output=True,
        text=True,
        timeout=120,
    )
    report = json.loads(report_path.read_text(encoding="utf-8-sig")) if report_path.exists() else {}
    batch = report.get("batchResults", [])
    states = [item.get("data") if isinstance(item.get("data"), dict) else {} for item in batch if item.get("cmd") == "debug_state"]
    return batch, states, proc, str(batch_path)


def main() -> int:
    if not EXE.exists():
        record("debugger integration binary exists", False, f"missing {EXE}")
        return 1
    if not SCENE.exists() or not SCRIPT.exists():
        record("debugger fixtures exist", False, f"missing {SCENE} or {SCRIPT}")
        return 1

    batch, states, proc, batch_path = run_debugger_batch()

    record(
        "batch run exits cleanly",
        proc.returncode == 0 and len(batch) == 31 and len(states) == 9 and all(item.get("ok") for item in batch),
        f"rc={proc.returncode}, commands={len(batch)}, states={len(states)}, failed={[b['index'] for b in batch if not b.get('ok')]}",
    )
    if len(states) != 9:
        print(f"unexpected state count; batch={batch_path}", file=sys.stderr)
        return 1

    s0 = states[0]
    stack0 = s0.get("callStack") or []
    top0 = stack0[0] if stack0 else {}
    top_locals = {v.get("name"): v for v in top0.get("locals", [])}
    record(
        "breakpoint pauses in onUpdate() at line 17",
        s0.get("paused") is True
        and s0.get("pausedScript", "").replace("\\", "/").endswith("tests/debug_probe.luau")
        and s0.get("pausedLine") == 17
        and s0.get("pausedFunction") == "onUpdate"
        and s0.get("breakpointHits", 0) >= 1,
        f"paused={s0.get('paused')} script={s0.get('pausedScript')} line={s0.get('pausedLine')} fn={s0.get('pausedFunction')} hits={s0.get('breakpointHits')}",
    )
    record(
        "paused frame captures arguments and active locals once each",
        len(stack0) == 1
        and top_locals.get("entity", {}).get("type") == "number"
        and top_locals.get("dt", {}).get("type") == "number"
        and top_locals.get("current", {}).get("type") == "number"
        and "arg1" not in top_locals and "arg2" not in top_locals,
        f"onUpdate locals={sorted(top_locals)}",
    )
    bp0 = (s0.get("breakpoints") or [{}])[0]
    record(
        "breakpoint is marked verified after sync",
        bp0.get("verified") is True and bp0.get("script") == "debug_probe.luau" and bp0.get("line") == 17,
        str(bp0),
    )

    s1 = states[1]
    stack1 = s1.get("callStack") or []
    bump1 = stack1[0] if stack1 else {}
    caller1 = stack1[1] if len(stack1) > 1 else {}
    bump1_locals = {v.get("name"): v for v in bump1.get("locals", [])}
    caller1_locals = {v.get("name"): v for v in caller1.get("locals", [])}
    record(
        "step into enters bump() at line 6 with caller on stack",
        s1.get("paused") is True and s1.get("pausedFunction") == "bump"
        and s1.get("pausedLine") == 6 and len(stack1) == 2
        and bump1.get("function") == "bump" and caller1.get("function") == "onUpdate"
        and s1.get("breakpoints") == [],
        f"fn={s1.get('pausedFunction')} line={s1.get('pausedLine')} frames={[f.get('function') for f in stack1]}",
    )
    record(
        "paused frame locals + caller locals captured once each",
        bump1_locals.get("value", {}).get("type") == "number"
        and "nextValue" not in bump1_locals
        and caller1_locals.get("entity", {}).get("type") == "number"
        and caller1_locals.get("dt", {}).get("type") == "number"
        and "current" in caller1_locals
        and "arg1" not in caller1_locals and "arg2" not in caller1_locals,
        f"bump locals={sorted(bump1_locals)} onUpdate locals={sorted(caller1_locals)}",
    )

    s2 = states[2]
    stack2 = s2.get("callStack") or []
    bump2 = stack2[0] if stack2 else {}
    bump2_locals = {v.get("name"): v for v in bump2.get("locals", [])}
    record(
        "step over advances to next line in bump() and activates nextValue",
        s2.get("paused") is True and s2.get("pausedFunction") == "bump"
        and s2.get("pausedLine") == 7 and len(stack2) == 2
        and "value" in bump2_locals and "nextValue" in bump2_locals,
        f"fn={s2.get('pausedFunction')} line={s2.get('pausedLine')} stack={len(stack2)} locals={sorted(bump2_locals)}",
    )

    s3 = states[3]
    stack3 = s3.get("callStack") or []
    record(
        "step out returns to onUpdate() caller frame",
        s3.get("paused") is True and s3.get("pausedFunction") == "onUpdate"
        and s3.get("pausedLine") == 17 and len(stack3) == 1,
        f"fn={s3.get('pausedFunction')} line={s3.get('pausedLine')} stack={len(stack3)}",
    )

    s4 = states[4]
    record(
        "continue resumes execution when no breakpoints remain",
        s4.get("paused") is False and s4.get("active") is True and s4.get("breakpoints") == [],
        f"paused={s4.get('paused')} active={s4.get('active')} status={s4.get('statusText')}",
    )

    s5 = states[5]
    record(
        "breakpoint added while running hits again with incremented hits",
        s5.get("paused") is True and s5.get("pausedFunction") == "onUpdate"
        and s5.get("pausedLine") == 17 and s5.get("breakpointHits", 0) > s0.get("breakpointHits", 0),
        f"paused={s5.get('paused')} fn={s5.get('pausedFunction')} line={s5.get('pausedLine')} hits={s5.get('breakpointHits')}",
    )

    s6 = states[6]
    stack6 = s6.get("callStack") or []
    record(
        "step over skips the bump() call and stops at onUpdate() line 18",
        s6.get("paused") is True and s6.get("pausedFunction") == "onUpdate"
        and s6.get("pausedLine") == 18 and len(stack6) == 1,
        f"fn={s6.get('pausedFunction')} line={s6.get('pausedLine')} stack={len(stack6)}",
    )

    s7 = states[7]
    record(
        "abort clears pause and leaves breakpoints empty",
        s7.get("paused") is False and s7.get("breakpoints") == [],
        f"paused={s7.get('paused')} breakpoints={s7.get('breakpoints')} status={s7.get('statusText')}",
    )

    s8 = states[8]
    record(
        "stop leaves debugger clean",
        s8.get("paused") is False,
        f"paused={s8.get('paused')} active={s8.get('active')}",
    )

    out_path = TESTS_DIR / "debugger_results.json"
    out_path.write_text(json.dumps(results, indent=2), encoding="utf-8")
    print(f"\nSUMMARY: passed={results['passed']} failed={results['failed']} (batch: {batch_path})")
    return 0 if results["failed"] == 0 else 1


if __name__ == "__main__":
    raise SystemExit(main())
