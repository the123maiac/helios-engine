#!/usr/bin/env python3
"""
Helios Engine — Zero-dependency JSON-first CLI for AI agents and automation.

Uses only the Python 3 standard library. Every subcommand emits JSON to stdout
(pass --pretty for indented output).
"""

from __future__ import annotations

import argparse
import ctypes
import json
import math
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import uuid
from pathlib import Path
from typing import Any

# ---------------------------------------------------------------------------
# Paths & Constants
# ---------------------------------------------------------------------------
ENGINE_DIR = Path(__file__).resolve().parent.parent
SRC_DIR = ENGINE_DIR / "src"
ASSETS_DIR = ENGINE_DIR / "assets"
SCENES_DIR = ASSETS_DIR / "scenes"
SCRIPTS_DIR = ASSETS_DIR / "scripts"
PREFABS_DIR = ASSETS_DIR / "prefabs"
SHADERS_SRC_DIR = SRC_DIR / "shaders"
SCRIPTS_PS_DIR = ENGINE_DIR / "scripts"
DEFAULT_IPC_DIR = ENGINE_DIR / ".helios" / "ipc"
DISK_BUDGET_GB = 50.0

AUDIO_CLIPS = [
    "wind_ambience",
    "fire_brazier",
    "footstep_stone",
    "impact_stone",
    "impact_wood",
    "launch_whoosh",
    "relic_hum",
]

AUDIO_CLIP_ALIASES = {
    "wind", "ambience",
    "fire", "brazier",
    "footstep", "step",
    "stone_impact", "impact",
    "wood_impact",
    "whoosh", "launch",
    "relic",
}

RENDER_SETTINGS_KEYS = {
    "timeOfDay": float,
    "sunAzimuth": float,
    "sunIntensity": float,
    "fogDensity": float,
    "fogHeightFalloff": float,
    "volumetricIntensity": float,
    "gtaoStrength": float,
    "ssgiStrength": float,
    "ssrStrength": float,
    "bloomIntensity": float,
    "exposureBias": float,
    "autoExposure": bool,
    "taaEnabled": bool,
    "shadowsEnabled": bool,
    "fogEnabled": bool,
    "iblEnabled": bool,
    "dustEnabled": bool,
    "tonemapMode": int,
    "renderScale": float,
    "dynamicRes": bool,
    "targetFps": float,
    "vsync": bool,
    "wireframe": bool,
    "showDebugBounds": bool,
    "waterLevel": float,
    "skyTint": list,
    "rayTracingEnabled": bool,
    "rtShadows": bool,
    "rtReflections": bool,
    "rtGi": bool,
    "upscalerMode": int,
    "qualityPreset": int,
    "clusteredLighting": bool,
    "meshletCulling": bool,
    "foliageEnabled": bool,
    "windSpeed": float,
    "windDirectionDeg": float,
}

DEFAULT_BLANK_SETTINGS: dict[str, Any] = {
    "timeOfDay": 10.6,
    "sunAzimuth": 215.0,
    "sunIntensity": 9.5,
    "fogDensity": 0.0012,
    "fogHeightFalloff": 0.18,
    "volumetricIntensity": 0.08,
    "gtaoStrength": 0.90,
    "ssgiStrength": 0.42,
    "ssrStrength": 0.45,
    "bloomIntensity": 0.10,
    "exposureBias": 0.0,
    "autoExposure": True,
    "taaEnabled": True,
    "shadowsEnabled": True,
    "fogEnabled": True,
    "iblEnabled": True,
    "dustEnabled": False,
    "tonemapMode": 0,
    "renderScale": 1.0,
    "dynamicRes": False,
    "targetFps": 60.0,
    "vsync": False,
    "wireframe": False,
    "showDebugBounds": False,
    "waterLevel": -100.0,
    "skyTint": [1.0, 1.0, 1.0],
    "rayTracingEnabled": True,
    "rtShadows": True,
    "rtReflections": True,
    "rtGi": True,
    "upscalerMode": 1,
    "qualityPreset": 2,
    "clusteredLighting": True,
    "meshletCulling": True,
    "foliageEnabled": True,
    "windSpeed": 1.0,
    "windDirectionDeg": 35.0,
}

SCRIPT_TEMPLATES: dict[str, str] = {
    "bob": """-- Vertical bobbing + gentle yaw rotation for an entity.
-- Verified against Helios Engine Luau API (engine.*).
local baseY = nil
local speed = 1.8
local amplitude = 0.25
local spinSpeed = 0.6

function onStart(entityId)
    local _, y, _ = engine.getEntityPos(entityId)
    baseY = y
    engine.log("bob started on " .. engine.getEntityName(entityId))
end

function onUpdate(entityId, dt)
    if baseY == nil then
        local _, y, _ = engine.getEntityPos(entityId)
        baseY = y
    end
    local t = engine.getTime()
    local x, _, z = engine.getEntityPos(entityId)
    engine.setEntityPos(entityId, x, baseY + math.sin(t * speed) * amplitude, z)

    local rx, ry, rz = engine.getEntityRot(entityId)
    engine.setEntityRot(entityId, rx, ry + spinSpeed * dt, rz)
end
""",
    "spin": """-- Continuous Y-axis rotation (angles in radians).
local speedRad = 1.0

function onStart(entityId)
    engine.log("spin started on " .. engine.getEntityName(entityId))
end

function onUpdate(entityId, dt)
    local rx, ry, rz = engine.getEntityRot(entityId)
    engine.setEntityRot(entityId, rx, ry + speedRad * dt, rz)
end
""",
    "flicker": """-- Organic warm light flicker for braziers, torches, and lanterns.
local baseIntensity = nil

function onStart(entityId)
    baseIntensity = engine.getLightIntensity(entityId)
    if baseIntensity <= 0.0 then
        baseIntensity = 24.0
    end
end

function onUpdate(entityId, dt)
    if baseIntensity == nil then
        baseIntensity = math.max(1.0, engine.getLightIntensity(entityId))
    end
    local t = engine.getTime()
    local wave = 0.88
        + 0.09 * math.sin(t * 7.3 + entityId * 1.7)
        + 0.05 * math.sin(t * 17.9 + entityId * 3.1)
        + 0.03 * math.sin(t * 31.1 + entityId * 0.9)
    engine.setLightIntensity(entityId, baseIntensity * math.max(0.5, wave))
end
""",
    "daycycle": """-- Smooth day/night cycle advancing RenderSettings.timeOfDay.
local hoursPerSecond = 0.5

function onStart(entityId)
    engine.log("daycycle active on " .. engine.getEntityName(entityId))
end

function onUpdate(entityId, dt)
    local tod = engine.getTimeOfDay()
    engine.setTimeOfDay((tod + hoursPerSecond * dt) % 24.0)
end
""",
    "blank": """-- Helios Engine Luau Script
-- Available callbacks: onStart(entityId), onUpdate(entityId, dt)
-- Available API: engine.getEntityPos/setEntityPos, getEntityRot/setEntityRot (radians),
--   getEntityScale/setEntityScale, getLightIntensity/setLightIntensity, setLightColor,
--   getTime, getDeltaTime, getTimeOfDay/setTimeOfDay, isKeyDown, log, playSound,
--   findEntity, getEntityName.

function onStart(entityId)
    engine.log("Started script on " .. engine.getEntityName(entityId))
end

function onUpdate(entityId, dt)
end
""",
}


# ---------------------------------------------------------------------------
# Low-level Utilities
# ---------------------------------------------------------------------------
def build_dir(config: str = "Release") -> Path:
    return ENGINE_DIR / "build" / config


def exe_path(config: str = "Release") -> Path:
    built = build_dir(config) / "helios_engine.exe"
    if built.exists():
        return built
    if config == "Release" and sys.platform == "win32":
        prebuilt = ENGINE_DIR / "assets" / "windows" / "helios_engine.exe"
        if prebuilt.exists():
            return prebuilt
    return built


def atomic_write_text(path: Path, text: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp_name = tempfile.mkstemp(prefix=".tmp_", suffix=path.suffix, dir=str(path.parent))
    try:
        with os.fdopen(fd, "w", encoding="utf-8", newline="\n") as f:
            f.write(text)
            f.flush()
            os.fsync(f.fileno())
        os.replace(tmp_name, path)
    except Exception:
        try:
            os.unlink(tmp_name)
        except OSError:
            pass
        raise


def atomic_write_json(path: Path, data: Any) -> None:
    atomic_write_text(path, json.dumps(data, indent=2) + "\n")


def _reject_json_constant(token: str) -> Any:
    raise ValueError(f"Non-standard JSON constant '{token}' is not allowed")


def _strict_json_loads(text: str) -> Any:
    return json.loads(text, parse_constant=_reject_json_constant)


def read_json_file(path: Path) -> Any:
    with path.open("r", encoding="utf-8-sig") as f:
        return json.load(f, parse_constant=_reject_json_constant)


def resolve_engine_path(raw: str | Path, default_dir: Path | None = None) -> Path:
    p = Path(raw)
    if p.is_absolute():
        return p
    if p.exists():
        return p.resolve()
    rel_engine = ENGINE_DIR / p
    if rel_engine.exists():
        return rel_engine.resolve()
    if default_dir is not None:
        rel_def = default_dir / p
        if rel_def.exists():
            return rel_def.resolve()
        return (default_dir / p).resolve()
    return rel_engine.resolve()


def folder_size_bytes(path: Path | None) -> int:
    if path is None or not path.exists():
        return 0
    total = 0
    try:
        for root, _, files in os.walk(path):
            for name in files:
                try:
                    total += os.path.getsize(os.path.join(root, name))
                except OSError:
                    pass
    except OSError:
        pass
    return total


def _finite_float(value: Any, label: str) -> float:
    """float() that rejects NaN/Infinity (invalid JSON for the C++ loader)."""
    out = float(value)
    if not math.isfinite(out):
        raise ValueError(f"{label} must be a finite number, got '{value}'")
    return out


def parse_vec(raw: str, expected_len: int) -> list[float]:
    parts = [s.strip() for s in raw.replace(";", ",").split(",") if s.strip() != ""]
    if len(parts) != expected_len:
        raise ValueError(f"Expected {expected_len} comma-separated numbers, got '{raw}'")
    return [_finite_float(x, "Vector component") for x in parts]


def euler_deg_to_quat_wxyz(deg: list[float]) -> list[float]:
    """Matches glm::quat(glm::radians(vec3(pitch, yaw, roll))) -> [w, x, y, z]."""
    rx, ry, rz = (math.radians(a) * 0.5 for a in deg)
    cx, sx = math.cos(rx), math.sin(rx)
    cy, sy = math.cos(ry), math.sin(ry)
    cz, sz = math.cos(rz), math.sin(rz)
    w = cx * cy * cz + sx * sy * sz
    x = sx * cy * cz - cx * sy * sz
    y = cx * sy * cz + sx * cy * sz
    z = cx * cy * sz - sx * sy * cz
    n = math.sqrt(w * w + x * x + y * y + z * z) or 1.0
    return [w / n, x / n, y / n, z / n]


def parse_typed_value(raw: str, key: str | None = None) -> Any:
    if key and key in RENDER_SETTINGS_KEYS:
        typ = RENDER_SETTINGS_KEYS[key]
        if typ is bool:
            low = raw.strip().lower()
            if low in ("true", "1", "yes", "on"):
                return True
            if low in ("false", "0", "no", "off"):
                return False
            raise ValueError(f"Expected boolean for '{key}', got '{raw}'")
        if typ is int:
            return int(_finite_float(raw, key))
        if typ is float:
            return _finite_float(raw, key)
        if typ is list:
            stripped = raw.strip()
            if stripped.startswith("["):
                return [_finite_float(v, key) for v in _strict_json_loads(stripped)]
            return parse_vec(stripped, 3)
    low = raw.strip().lower()
    if low == "true":
        return True
    if low == "false":
        return False
    if low == "null":
        return None
    if raw.strip().startswith(("[", "{")):
        return _strict_json_loads(raw)
    try:
        return int(raw) if "." not in raw and "e" not in low else _finite_float(raw, key or "value")
    except ValueError as exc:
        if low in ("nan", "+nan", "-nan", "inf", "+inf", "-inf", "infinity", "+infinity", "-infinity"):
            raise ValueError(f"{key or 'value'} must be a finite number, got '{raw}'") from exc
        return raw


def parse_bool_str(raw: str) -> bool:
    low = raw.strip().lower()
    if low in ("true", "1", "yes", "on"):
        return True
    if low in ("false", "0", "no", "off"):
        return False
    raise ValueError(f"Invalid boolean: '{raw}'")


def is_pid_alive(pid: int) -> bool:
    if pid <= 0:
        return False
    if os.name == "nt":
        PROCESS_QUERY_LIMITED_INFORMATION = 0x1000
        STILL_ACTIVE = 259
        handle = ctypes.windll.kernel32.OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, False, int(pid))
        if not handle:
            return False
        try:
            code = ctypes.c_ulong(0)
            ok = ctypes.windll.kernel32.GetExitCodeProcess(handle, ctypes.byref(code))
            return bool(ok) and code.value == STILL_ACTIVE
        finally:
            ctypes.windll.kernel32.CloseHandle(handle)
    try:
        os.kill(pid, 0)
        return True
    except OSError:
        return False


def run_proc(cmd: list[str], cwd: Path | None = None, timeout: int = 300) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        cmd,
        cwd=str(cwd) if cwd else None,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=timeout,
    )


# ---------------------------------------------------------------------------
# Toolchain Discovery
# ---------------------------------------------------------------------------
def find_vs_install() -> Path | None:
    pf86 = os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")
    vswhere = Path(pf86) / "Microsoft Visual Studio" / "Installer" / "vswhere.exe"
    if vswhere.exists():
        res = run_proc([
            str(vswhere), "-latest", "-products", "*",
            "-requires", "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
            "-property", "installationPath",
        ], timeout=15)
        line = res.stdout.strip().splitlines()
        if res.returncode == 0 and line and Path(line[0]).exists():
            return Path(line[0])
    return None


def find_vulkan_sdk() -> Path | None:
    env_sdk = os.environ.get("VULKAN_SDK")
    if env_sdk and (Path(env_sdk) / "Include" / "vulkan" / "vulkan.h").exists():
        return Path(env_sdk)
    for root in (Path(r"C:\VulkanSDK"), Path(os.environ.get("ProgramFiles", r"C:\Program Files")) / "VulkanSDK"):
        if root.exists():
            dirs = sorted((d for d in root.iterdir() if d.is_dir()), key=lambda d: d.name, reverse=True)
            for d in dirs:
                if (d / "Include" / "vulkan" / "vulkan.h").exists():
                    return d
    return None


def find_cmake() -> Path | None:
    which = shutil.which("cmake")
    if which:
        return Path(which)
    for cand in (
        Path(os.environ.get("ProgramFiles", r"C:\Program Files")) / "CMake" / "bin" / "cmake.exe",
        Path(os.environ.get("LOCALAPPDATA", "")) / "Programs" / "CMake" / "bin" / "cmake.exe",
    ):
        if cand.exists():
            return cand
    vs = find_vs_install()
    if vs:
        bundled = vs / "Common7" / "IDE" / "CommonExtensions" / "Microsoft" / "CMake" / "CMake" / "bin" / "cmake.exe"
        if bundled.exists():
            return bundled
    return None


def find_ninja() -> Path | None:
    which = shutil.which("ninja")
    if which:
        return Path(which)
    winget = Path(os.environ.get("LOCALAPPDATA", "")) / "Microsoft" / "WinGet" / "Packages"
    if winget.exists():
        for exe in winget.glob("Ninja-build.Ninja*/ninja.exe"):
            return exe
    vs = find_vs_install()
    if vs:
        bundled = vs / "Common7" / "IDE" / "CommonExtensions" / "Microsoft" / "CMake" / "Ninja" / "ninja.exe"
        if bundled.exists():
            return bundled
    return None


def find_cl(vs_path: Path | None) -> Path | None:
    which = shutil.which("cl.exe")
    if which:
        return Path(which)
    if vs_path:
        hits = sorted(vs_path.glob("VC/Tools/MSVC/*/bin/Hostx64/x64/cl.exe"), reverse=True)
        if hits:
            return hits[0]
    return None


def get_disk_summary(include_toolchain: bool = True) -> dict[str, Any]:
    engine_bytes = folder_size_bytes(ENGINE_DIR)
    build_bytes = folder_size_bytes(ENGINE_DIR / "build")
    src_bytes = folder_size_bytes(SRC_DIR)
    assets_bytes = folder_size_bytes(ASSETS_DIR)
    if include_toolchain:
        vs_path = find_vs_install()
        win_kits = Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")) / "Windows Kits" / "10"
        vk_sdk = find_vulkan_sdk()
        cmake_root = Path(os.environ.get("ProgramFiles", r"C:\Program Files")) / "CMake"
        if not (cmake_root / "bin" / "cmake.exe").exists():
            cmake_root = None

        ninja_root = None
        winget = Path(os.environ.get("LOCALAPPDATA", "")) / "Microsoft" / "WinGet" / "Packages"
        if winget.exists():
            hits = list(winget.glob("Ninja-build.Ninja*"))
            if hits:
                ninja_root = hits[0]

        vs_bytes = folder_size_bytes(vs_path)
        kits_bytes = folder_size_bytes(win_kits if win_kits.exists() else None)
        vk_bytes = folder_size_bytes(vk_sdk)
        cmake_bytes = folder_size_bytes(cmake_root)
        ninja_bytes = folder_size_bytes(ninja_root)
    else:
        vs_bytes = 0
        kits_bytes = 0
        vk_bytes = 0
        cmake_bytes = 0
        ninja_bytes = 0

    toolchain_bytes = vs_bytes + kits_bytes + vk_bytes + cmake_bytes + ninja_bytes
    total_bytes = engine_bytes + toolchain_bytes
    total_gb = total_bytes / (1024 ** 3)
    free_c_gb = shutil.disk_usage(ENGINE_DIR.anchor).free / (1024 ** 3)
    return {
        "engineMB": round(engine_bytes / (1024 ** 2), 2),
        "engineBuildMB": round(build_bytes / (1024 ** 2), 2),
        "engineSrcMB": round(src_bytes / (1024 ** 2), 2),
        "engineAssetsMB": round(assets_bytes / (1024 ** 2), 2),
        "vsBuildToolsGB": round(vs_bytes / (1024 ** 3), 3),
        "windowsSdkGB": round(kits_bytes / (1024 ** 3), 3),
        "vulkanSdkGB": round(vk_bytes / (1024 ** 3), 3),
        "cmakeMB": round(cmake_bytes / (1024 ** 2), 1),
        "ninjaMB": round(ninja_bytes / (1024 ** 2), 2),
        "toolchainGB": round(toolchain_bytes / (1024 ** 3), 3),
        "grandTotalGB": round(total_gb, 3),
        "budgetGB": DISK_BUDGET_GB,
        "percentUsed": round((total_gb / DISK_BUDGET_GB) * 100.0, 2),
        "headroomGB": round(DISK_BUDGET_GB - total_gb, 3),
        "driveFreeGB": round(free_c_gb, 2),
        "withinBudget": total_gb <= DISK_BUDGET_GB,
    }


def query_gpu_info() -> dict[str, Any]:
    vk_info = shutil.which("vulkaninfo")
    if not vk_info:
        return {"available": False, "error": "vulkaninfo not found"}
    res = run_proc([vk_info, "--summary"], timeout=15)
    out = res.stdout
    info: dict[str, Any] = {"available": res.returncode == 0}
    for key, pattern in (
        ("instanceVersion", r"Vulkan Instance Version:\s*([\d.]+)"),
        ("deviceName", r"deviceName\s*=\s*(.+)"),
        ("apiVersion", r"apiVersion\s*=\s*([\d.]+)"),
        ("driverInfo", r"driverInfo\s*=\s*(.+)"),
    ):
        m = re.search(pattern, out)
        if m:
            info[key] = m.group(1).strip()
    layers = re.findall(r"(VK_LAYER_\S+)", out)
    info["validationLayerInstalled"] = "VK_LAYER_KHRONOS_validation" in layers
    info["layerCount"] = len(layers)
    return info


# ---------------------------------------------------------------------------
# Live IPC Mailbox
# ---------------------------------------------------------------------------
def read_live_state(ipc_dir: Path | None = None, stale_sec: float = 5.0) -> dict[str, Any]:
    d = ipc_dir or DEFAULT_IPC_DIR
    state_file = d / "state.json"
    if not state_file.exists():
        return {"running": False, "ipcDir": str(d), "reason": "state.json not found"}
    try:
        state = read_json_file(state_file)
    except Exception as exc:
        return {"running": False, "ipcDir": str(d), "reason": f"Failed reading state.json: {exc}"}
    if not isinstance(state, dict):
        return {"running": False, "ipcDir": str(d), "reason": "state.json root must be a JSON object"}
    age = time.time() - state_file.stat().st_mtime
    raw_pid = state.get("pid", 0)
    pid = int(raw_pid) if isinstance(raw_pid, int) and not isinstance(raw_pid, bool) else 0
    explicit_running = state.get("running")
    if explicit_running is False:
        return {
            "running": False,
            "alive": False,
            "pid": pid if pid > 0 else None,
            "ageSec": round(age, 3),
            "ipcDir": str(d),
            "state": state,
        }
    alive = is_pid_alive(pid) if pid > 0 else (age <= stale_sec)
    running = alive and age <= max(stale_sec, 10.0)
    return {
        "running": running,
        "alive": alive,
        "pid": pid if pid > 0 else None,
        "ageSec": round(age, 3),
        "ipcDir": str(d),
        "state": state,
    }


_COMPONENT_ENUMS: dict[str, dict[str, int]] = {
    "light": {"directional": 0, "point": 1, "spot": 2},
    "rigidBody": {"static": 0, "dynamic": 1, "kinematic": 2},
    "collider": {"box": 0, "sphere": 1, "capsule": 2, "mesh": 3},
}


def normalize_component_enums(component_key: str, obj: dict[str, Any] | None) -> dict[str, Any] | None:
    if obj is None or not isinstance(obj, dict):
        return obj
    mapping = _COMPONENT_ENUMS.get(component_key)
    if not mapping or "type" not in obj:
        return obj
    raw = obj["type"]
    if isinstance(raw, str):
        key = raw.strip().lower()
        if key not in mapping:
            raise ValueError(
                f"Invalid {component_key}.type '{raw}'. Expected one of {sorted(mapping.keys())} or int {sorted(mapping.values())}."
            )
        out = dict(obj)
        out["type"] = mapping[key]
        return out
    return obj


def _normalize_command_enums(cmd_obj: dict[str, Any]) -> dict[str, Any]:
    cmd = cmd_obj.get("cmd")
    if cmd not in ("spawn_entity", "modify_entity"):
        return cmd_obj
    out = dict(cmd_obj)
    for key in _COMPONENT_ENUMS:
        if key in out and isinstance(out[key], dict):
            out[key] = normalize_component_enums(key, out[key])
    return out


def send_live_command(
    ipc_dir: Path | None,
    payload: dict[str, Any],
    timeout: float = 15.0,
) -> dict[str, Any]:
    d = ipc_dir or DEFAULT_IPC_DIR
    d.mkdir(parents=True, exist_ok=True)
    cmd_file = d / "cmd.json"
    res_file = d / "result.json"

    req_id = payload.get("id") or payload.get("reqId") or f"cli-{uuid.uuid4().hex[:12]}"
    cmd_obj = _normalize_command_enums(dict(payload))
    cmd_obj["id"] = req_id

    prev_mtime = res_file.stat().st_mtime_ns if res_file.exists() else 0
    atomic_write_json(cmd_file, cmd_obj)

    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if res_file.exists():
            try:
                cur_mtime = res_file.stat().st_mtime_ns
                data = read_json_file(res_file)
                if isinstance(data, dict):
                    res_id = data.get("reqId") or data.get("id")
                    if res_id == req_id or (res_id is None and cur_mtime > prev_mtime):
                        resp: dict[str, Any] = {
                            "ok": bool(data.get("ok", True)),
                            "ipcDir": str(d),
                            "id": req_id,
                            "message": data.get("message", ""),
                            "result": data,
                        }
                        # Ensure live screenshot PNG is flushed to disk before returning
                        if cmd_obj.get("cmd") == "screenshot" and resp["ok"] and cmd_obj.get("path"):
                            shot = Path(str(cmd_obj["path"]))
                            last_size = -1
                            stable_hits = 0
                            while time.monotonic() < deadline:
                                if shot.exists():
                                    try:
                                        sz = shot.stat().st_size
                                        if sz > 0 and sz == last_size:
                                            stable_hits += 1
                                            if stable_hits >= 2:
                                                break
                                        else:
                                            last_size = sz
                                            stable_hits = 0
                                    except OSError:
                                        pass
                                time.sleep(0.05)
                            resp["screenshotPath"] = str(shot)
                            resp["screenshotExists"] = shot.exists() and shot.stat().st_size > 0
                            resp["screenshotBytes"] = shot.stat().st_size if shot.exists() else 0
                        return resp
            except (json.JSONDecodeError, OSError, UnicodeDecodeError, ValueError):
                pass
        time.sleep(0.05)

    return {
        "ok": False,
        "ipcDir": str(d),
        "id": req_id,
        "error": f"Timed out after {timeout:.1f}s waiting for result.json in {d}",
    }


# ---------------------------------------------------------------------------
# Shader & Build Validation
# ---------------------------------------------------------------------------
def parse_build_output(text: str) -> tuple[list[str], list[str]]:
    errors: list[str] = []
    warnings: list[str] = []
    for raw_line in text.splitlines():
        line = raw_line.strip()
        if not line:
            continue
        if re.search(r"(\berror\b\s+(C|LNK)\d+|:\s*error\s*:|CMake Error|FAILED:)", line, re.IGNORECASE):
            errors.append(line)
        elif re.search(r"(\bwarning\b\s+(C|LNK)\d+|:\s*warning\s*:|CMake Warning)", line, re.IGNORECASE):
            warnings.append(line)
    return errors, warnings


def validate_shaders() -> dict[str, Any]:
    vk = find_vulkan_sdk()
    if not vk:
        return {"ok": False, "error": "Vulkan SDK not found"}
    glslc = vk / "Bin" / "glslc.exe"
    spirv_val = vk / "Bin" / "spirv-val.exe"
    if not glslc.exists():
        return {"ok": False, "error": f"glslc not found at {glslc}"}

    shaders = sorted(
        p for p in SHADERS_SRC_DIR.rglob("*")
        if p.is_file() and p.suffix in (".vert", ".frag", ".comp")
    )
    results: list[dict[str, Any]] = []
    failed: list[dict[str, Any]] = []
    with tempfile.TemporaryDirectory(prefix="helios_spv_") as tmp:
        tmp_path = Path(tmp)
        for src in shaders:
            rel = src.relative_to(SHADERS_SRC_DIR)
            out_spv = tmp_path / (rel.as_posix().replace("/", "__") + ".spv")
            comp = run_proc([
                str(glslc), "--target-env=vulkan1.3", "-O",
                f"-I{SHADERS_SRC_DIR}", "-o", str(out_spv), str(src),
            ], timeout=30)
            entry: dict[str, Any] = {"shader": rel.as_posix(), "ok": comp.returncode == 0}
            if comp.returncode != 0:
                entry["stage"] = "glslc"
                entry["error"] = (comp.stderr or comp.stdout).strip()
                failed.append(entry)
            elif spirv_val.exists():
                val = run_proc([str(spirv_val), "--target-env", "vulkan1.3", str(out_spv)], timeout=30)
                if val.returncode != 0:
                    entry["ok"] = False
                    entry["stage"] = "spirv-val"
                    entry["error"] = (val.stderr or val.stdout).strip()
                    failed.append(entry)
            results.append(entry)
    return {
        "ok": len(failed) == 0,
        "count": len(results),
        "failedCount": len(failed),
        "failed": failed,
    }


# ---------------------------------------------------------------------------
# Core Operations (reused directly by helios_mcp.py)
# ---------------------------------------------------------------------------
def op_doctor(config: str = "Release", ipc_dir: str | None = None) -> dict[str, Any]:
    vs = find_vs_install()
    cl = find_cl(vs)
    cmake = find_cmake()
    ninja = find_ninja()
    vk = find_vulkan_sdk()
    exe = exe_path(config)
    gpu = query_gpu_info()
    disk = get_disk_summary(include_toolchain=True)
    ipc = read_live_state(Path(ipc_dir) if ipc_dir else DEFAULT_IPC_DIR)

    glslc = vk / "Bin" / "glslc.exe" if vk else None
    spirv_val = vk / "Bin" / "spirv-val.exe" if vk else None
    val_json = vk / "Bin" / "VkLayer_khronos_validation.json" if vk else None

    checks = {
        "python": {"ok": sys.version_info >= (3, 10), "version": sys.version.split()[0], "path": sys.executable},
        "msvc": {"ok": cl is not None, "vsInstall": str(vs) if vs else None, "clPath": str(cl) if cl else None},
        "cmake": {"ok": cmake is not None, "path": str(cmake) if cmake else None},
        "ninja": {"ok": ninja is not None, "path": str(ninja) if ninja else None},
        "vulkanSdk": {
            "ok": vk is not None and bool(glslc and glslc.exists()),
            "path": str(vk) if vk else None,
            "glslc": str(glslc) if glslc and glslc.exists() else None,
            "spirvVal": str(spirv_val) if spirv_val and spirv_val.exists() else None,
            "validationManifest": bool(val_json and val_json.exists()),
        },
        "engineBinary": {
            "ok": exe.exists(),
            "config": config,
            "path": str(exe),
            "sizeMB": round(exe.stat().st_size / (1024 ** 2), 2) if exe.exists() else 0.0,
        },
        "gpu": gpu,
        "disk": disk,
        "liveEditor": ipc,
    }
    if cmake:
        r = run_proc([str(cmake), "--version"], timeout=10)
        if r.returncode == 0 and r.stdout.strip():
            checks["cmake"]["version"] = r.stdout.splitlines()[0].strip()
    if ninja:
        r = run_proc([str(ninja), "--version"], timeout=10)
        if r.returncode == 0 and r.stdout.strip():
            checks["ninja"]["version"] = r.stdout.strip()

    all_ok = all([
        checks["python"]["ok"],
        checks["msvc"]["ok"],
        checks["cmake"]["ok"],
        checks["ninja"]["ok"],
        checks["vulkanSdk"]["ok"],
        checks["gpu"].get("available", False),
        checks["disk"]["withinBudget"],
    ])
    return {"ok": all_ok, "engineDir": str(ENGINE_DIR), "checks": checks}


def op_status(config: str = "Release", ipc_dir: str | None = None) -> dict[str, Any]:
    exe = exe_path(config)
    dbg = exe_path("Debug")
    shader_src = list(p for p in SHADERS_SRC_DIR.rglob("*") if p.is_file() and p.suffix in (".vert", ".frag", ".comp"))
    spv_dir = build_dir(config) / "shaders"
    shader_spv = list(spv_dir.rglob("*.spv")) if spv_dir.exists() else []
    scenes = sorted(p.name for p in SCENES_DIR.glob("*.json")) if SCENES_DIR.exists() else []
    scripts = sorted(p.name for p in SCRIPTS_DIR.glob("*.luau")) if SCRIPTS_DIR.exists() else []
    disk = get_disk_summary(include_toolchain=False)
    ipc = read_live_state(Path(ipc_dir) if ipc_dir else DEFAULT_IPC_DIR)

    return {
        "ok": True,
        "engineDir": str(ENGINE_DIR),
        "binary": {
            "config": config,
            "exists": exe.exists(),
            "path": str(exe),
            "sizeMB": round(exe.stat().st_size / (1024 ** 2), 2) if exe.exists() else 0.0,
            "mtime": time.strftime("%Y-%m-%dT%H:%M:%S", time.localtime(exe.stat().st_mtime)) if exe.exists() else None,
            "debugExists": dbg.exists(),
        },
        "shaders": {"sourceCount": len(shader_src), "compiledSpvCount": len(shader_spv), "spvDir": str(spv_dir)},
        "assets": {"sceneCount": len(scenes), "scenes": scenes, "scriptCount": len(scripts), "scripts": scripts},
        "disk": disk,
        "liveEditor": ipc,
    }


def op_build(
    config: str = "Release",
    shaders_only: bool = False,
    clean: bool = False,
    reconfigure: bool = False,
    jobs: int = 0,
) -> dict[str, Any]:
    ps1 = SCRIPTS_PS_DIR / "build.ps1"
    if not ps1.exists():
        return {"ok": False, "error": f"build.ps1 not found at {ps1}"}
    cmd = [
        "powershell", "-NoProfile", "-ExecutionPolicy", "Bypass",
        "-File", str(ps1), "-Config", config,
    ]
    if shaders_only:
        cmd.append("-ShadersOnly")
    if clean:
        cmd.append("-Clean")
    if reconfigure:
        cmd.append("-Reconfigure")
    if jobs > 0:
        cmd.extend(["-Jobs", str(jobs)])

    t0 = time.monotonic()
    res = run_proc(cmd, cwd=ENGINE_DIR, timeout=900)
    elapsed = round(time.monotonic() - t0, 2)
    combined = (res.stdout or "") + "\n" + (res.stderr or "")
    errors, warnings = parse_build_output(combined)
    exe = exe_path(config)
    tail = "\n".join(line for line in combined.splitlines()[-25:])
    return {
        "ok": res.returncode == 0,
        "exitCode": res.returncode,
        "config": config,
        "shadersOnly": shaders_only,
        "durationSec": elapsed,
        "errorCount": len(errors),
        "warningCount": len(warnings),
        "errors": errors,
        "warnings": warnings,
        "exePath": str(exe) if exe.exists() else None,
        "exeSizeMB": round(exe.stat().st_size / (1024 ** 2), 2) if exe.exists() else 0.0,
        "outputTail": tail,
    }


def op_assets(config: str = "Release", category: str | None = None, name_filter: str | None = None) -> dict[str, Any]:
    exe = exe_path(config)
    if not exe.exists():
        return {"ok": False, "error": f"Executable not found: {exe}. Run build first."}
    with tempfile.NamedTemporaryFile(prefix="helios_assets_", suffix=".json", delete=False) as tf:
        tmp_path = Path(tf.name)
    try:
        res = run_proc([str(exe), "--list-assets", str(tmp_path)], cwd=ENGINE_DIR, timeout=60)
        if res.returncode != 0 or not tmp_path.exists() or tmp_path.stat().st_size == 0:
            return {
                "ok": False,
                "exitCode": res.returncode,
                "error": "Engine --list-assets failed",
                "stdout": res.stdout[-2000:],
                "stderr": res.stderr[-2000:],
            }
        data = read_json_file(tmp_path)
    finally:
        try:
            tmp_path.unlink(missing_ok=True)
        except OSError:
            pass

    if "audioClips" not in data:
        data["audioClips"] = list(AUDIO_CLIPS)

    if name_filter:
        needle = name_filter.lower()
        for key in ("meshes", "materials", "textures"):
            if key in data and isinstance(data[key], list):
                data[key] = [x for x in data[key] if needle in str(x.get("name", "")).lower()]
        if "audioClips" in data:
            data["audioClips"] = [x for x in data["audioClips"] if needle in str(x).lower()]

    if category:
        if category not in data:
            return {"ok": False, "error": f"Unknown category '{category}'. Use meshes, materials, textures, or audioClips."}
        return {"ok": True, "category": category, "count": len(data[category]), "items": data[category]}

    return {
        "ok": True,
        "counts": {k: len(data.get(k, [])) for k in ("meshes", "materials", "textures", "audioClips")},
        **data,
    }


def op_validate(
    config: str = "Release",
    scene: str | None = None,
    demo: bool = False,
    valley: bool = False,
    voxel: bool = False,
    world_config: str | None = None,
    frames: int = 20,
    skip_shaders: bool = False,
    skip_vulkan: bool = False,
) -> dict[str, Any]:
    report: dict[str, Any] = {"ok": True}
    if not skip_shaders:
        sh = validate_shaders()
        report["shaders"] = sh
        if not sh.get("ok"):
            report["ok"] = False
    if not skip_vulkan:
        exe = exe_path(config)
        if not exe.exists():
            report["vulkan"] = {"ok": False, "error": f"Executable not found: {exe}"}
            report["ok"] = False
        else:
            cap = op_capture(
                config=config,
                scene=scene,
                demo=demo,
                valley=valley,
                voxel=voxel,
                world_config=world_config,
                frames=frames,
                res="1280x720",
                validation=True,
                screenshot=None,
            )
            val_errs = int(cap.get("report", {}).get("validationErrors", 0) if isinstance(cap.get("report"), dict) else 0)
            vk_ok = bool(cap.get("ok")) and val_errs == 0
            report["vulkan"] = {
                "ok": vk_ok,
                "exitCode": cap.get("exitCode"),
                "validationErrors": val_errs,
                "errorCount": cap.get("report", {}).get("errorCount", 0) if isinstance(cap.get("report"), dict) else None,
                "warningCount": cap.get("report", {}).get("warningCount", 0) if isinstance(cap.get("report"), dict) else None,
                "gpuMs": cap.get("report", {}).get("gpuMs") if isinstance(cap.get("report"), dict) else None,
                "avgFps": cap.get("report", {}).get("avgFps") if isinstance(cap.get("report"), dict) else None,
            }
            if not vk_ok:
                report["ok"] = False
    if scene:
        sc = op_scene_validate(scene, config=config)
        report["scene"] = sc
        if not sc.get("ok"):
            report["ok"] = False
    return report


# ---------------------------------------------------------------------------
# Scene Operations (strictly matching src/core/scene.cpp)
# ---------------------------------------------------------------------------
def _find_entity_index(entities: list[dict[str, Any]], entity_id: int | None, name: str | None) -> int:
    for idx, ent in enumerate(entities):
        if entity_id is not None and int(ent.get("id", -1)) == int(entity_id):
            return idx
        if entity_id is None and name is not None and ent.get("name") == name:
            return idx
    return -1


def _next_entity_id(entities: list[dict[str, Any]]) -> int:
    max_id = 0
    for ent in entities:
        max_id = max(max_id, int(ent.get("id", 0) or 0))
    return max_id + 1


def _load_scene_doc(path_str: str) -> tuple[Path, dict[str, Any]]:
    p = resolve_engine_path(path_str, SCENES_DIR)
    doc = read_json_file(p)
    if not isinstance(doc, dict):
        raise ValueError(f"Scene root must be a JSON object: {p}")
    doc.setdefault("version", 1)
    doc.setdefault("engine", "Helios Engine")
    doc.setdefault("renderSettings", dict(DEFAULT_BLANK_SETTINGS))
    doc.setdefault("entities", [])
    return p, doc


def op_scene_list(directory: str | None = None) -> dict[str, Any]:
    target = Path(directory) if directory else SCENES_DIR
    if not target.is_absolute():
        target = ENGINE_DIR / target
    if not target.exists():
        return {"ok": True, "dir": str(target), "count": 0, "scenes": []}
    items: list[dict[str, Any]] = []
    for p in sorted(target.glob("*.json")):
        entry: dict[str, Any] = {"name": p.name, "path": str(p), "sizeKB": round(p.stat().st_size / 1024, 1)}
        try:
            doc = read_json_file(p)
            entry["entityCount"] = len(doc.get("entities", []))
            entry["timeOfDay"] = doc.get("renderSettings", {}).get("timeOfDay")
            entry["version"] = doc.get("version")
        except Exception as exc:
            entry["parseError"] = str(exc)
        items.append(entry)
    return {"ok": True, "dir": str(target), "count": len(items), "scenes": items}


def op_scene_info(path_str: str, full: bool = False) -> dict[str, Any]:
    p, doc = _load_scene_doc(path_str)
    entities = doc.get("entities", [])
    out: dict[str, Any] = {
        "ok": True,
        "path": str(p),
        "version": doc.get("version"),
        "engine": doc.get("engine"),
        "entityCount": len(entities),
        "renderSettings": doc.get("renderSettings", {}),
    }
    if full:
        out["entities"] = entities
    else:
        out["entities"] = [
            {
                "id": e.get("id"),
                "name": e.get("name"),
                "parent": e.get("parent"),
                "pos": e.get("transform", {}).get("position"),
                "components": [k for k in e.keys() if k not in ("id", "name", "parent", "tag")],
            }
            for e in entities
        ]
    return out


def op_scene_export(kind: str, path_str: str, config: str = "Release") -> dict[str, Any]:
    exe = exe_path(config)
    if not exe.exists():
        return {"ok": False, "error": f"Executable not found: {exe}"}
    flag = "--export-demo" if kind == "demo" else "--export-blank"
    out_path = resolve_engine_path(path_str, SCENES_DIR)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    res = run_proc([str(exe), flag, str(out_path)], cwd=ENGINE_DIR, timeout=60)
    ok = res.returncode == 0 and out_path.exists()
    result: dict[str, Any] = {"ok": ok, "kind": kind, "path": str(out_path), "exitCode": res.returncode}
    if ok:
        try:
            doc = read_json_file(out_path)
            result["entityCount"] = len(doc.get("entities", []))
        except Exception:
            pass
    else:
        result["stdout"] = res.stdout[-1500:]
        result["stderr"] = res.stderr[-1500:]
    return result


def op_scene_create(
    path_str: str,
    template: str = "blank",
    time_of_day: float | None = None,
    overwrite: bool = False,
    config: str = "Release",
) -> dict[str, Any]:
    out_path = resolve_engine_path(path_str, SCENES_DIR)
    if out_path.exists() and not overwrite:
        return {"ok": False, "error": f"Scene already exists (use --overwrite): {out_path}"}
    out_path.parent.mkdir(parents=True, exist_ok=True)

    exe = exe_path(config)
    if exe.exists():
        exp = op_scene_export(template, str(out_path), config=config)
        if not exp.get("ok"):
            return exp
        _, doc = _load_scene_doc(str(out_path))
    else:
        if template == "demo":
            return {"ok": False, "error": f"Cannot create demo scene without compiled binary: {exe}"}
        doc = {
            "version": 1,
            "engine": "Helios Engine",
            "renderSettings": dict(DEFAULT_BLANK_SETTINGS),
            "entities": [
                {
                    "id": 1,
                    "name": "SunLight",
                    "transform": {
                        "position": [0.0, 20.0, 0.0],
                        "rotationDeg": [116.51652526855469, -48.61797332763672, -180.0],
                        "rotationQuat": [-0.35008496046066284, 0.21656927466392517, 0.7750281095504761, 0.4794473052024413],
                        "scale": [1.0, 1.0, 1.0],
                    },
                    "light": {
                        "type": 0,
                        "color": [1.0, 0.96, 0.90],
                        "intensity": 9.5,
                        "range": 14.0,
                        "innerConeDeg": 20.0,
                        "outerConeDeg": 35.0,
                        "castShadows": True,
                    },
                },
                {
                    "id": 2,
                    "name": "Ground",
                    "transform": {
                        "position": [0.0, -0.1, 0.0],
                        "rotationDeg": [0.0, 0.0, 0.0],
                        "rotationQuat": [1.0, 0.0, 0.0, 0.0],
                        "scale": [120.0, 0.2, 120.0],
                    },
                    "meshRenderer": {
                        "meshName": "Cube",
                        "materialName": "EditorGrid",
                        "castShadows": False,
                        "visible": True,
                        "albedoTint": [1.0, 1.0, 1.0, 1.0],
                        "roughnessMul": 1.0,
                        "metallicMul": 1.0,
                        "emissiveMul": 1.0,
                    },
                    "rigidBody": {
                        "type": 0, "mass": 1.0, "friction": 0.65, "restitution": 0.1,
                        "linearVelocity": [0.0, 0.0, 0.0], "angularVelocity": [0.0, 0.0, 0.0], "enabled": True,
                    },
                    "collider": {
                        "type": 0, "halfExtents": [0.5, 0.5, 0.5], "radius": 0.5,
                        "height": 1.8, "offset": [0.0, 0.0, 0.0],
                    },
                },
            ],
        }
        atomic_write_json(out_path, doc)

    if time_of_day is not None:
        doc.setdefault("renderSettings", {})["timeOfDay"] = float(time_of_day)
        atomic_write_json(out_path, doc)

    return {"ok": True, "path": str(out_path), "template": template, "entityCount": len(doc.get("entities", []))}


# ---------------------------------------------------------------------------

# Offline GLB/glTF model validation (no binary/GPU): catch broken TRELLIS etc.
def op_model_validate(path_str: str, max_triangles: int = 1000000) -> dict[str, Any]:
    p = resolve_engine_path(path_str)
    errors=[]; warnings=[]
    if not p.exists(): return {"ok":False,"path":str(p),"errors":[f"file not found: {p}"],"warnings":[]}
    data=p.read_bytes(); doc=None; binary_len=0
    if p.suffix.lower()==".glb":
        if len(data)<20 or data[:4]!=b"glTF": errors.append("not a GLB (bad magic)")
        else:
            ver,length=struct.unpack_from("<II",data,4)
            if ver!=2: errors.append(f"GLB version {ver}, expected 2")
            if length!=len(data): errors.append(f"GLB length {length} != file size {len(data)}")
            off=12; first=True
            while off+8<=len(data):
                clen,ctype=struct.unpack_from("<I4s",data,off); off+=8
                if off+clen>len(data): errors.append("chunk overruns file"); break
                chunk=data[off:off+clen]
                if first and ctype!=b"JSON": errors.append("first GLB chunk is not JSON")
                if ctype==b"JSON":
                    try: doc=_strict_json_loads(chunk.decode("utf-8").rstrip("\x00 "))
                    except Exception as e: errors.append(f"invalid GLB JSON: {e}")
                elif ctype==b"BIN\x00": binary_len=clen
                first=False; off+=clen
    elif p.suffix.lower()==".gltf":
        try: doc=_strict_json_loads(data.decode("utf-8"))
        except Exception as e: errors.append(f"invalid glTF JSON: {e}")
    else: errors.append("expected .glb or .gltf")
    counts={}; tris=0; bounds=None
    if isinstance(doc,dict):
        if str(doc.get("asset",{}).get("version","")) not in ("2.0","2"): errors.append("asset.version must be 2.0")
        for k in ("meshes","materials","textures","images","nodes","accessors","bufferViews","animations","skins"):
            counts[k]=len(doc.get(k,[])) if isinstance(doc.get(k),list) else 0
        if not counts["meshes"]: errors.append("no meshes")
        acc=doc.get("accessors",[])
        for mi,mesh in enumerate(doc.get("meshes",[])):
            for prim in mesh.get("primitives",[]):
                attrs=prim.get("attributes",{})
                if "POSITION" not in attrs: errors.append(f"mesh {mi} primitive missing POSITION"); continue
                if "NORMAL" not in attrs: warnings.append(f"mesh {mi} has no NORMAL (flat shading)")
                if "TEXCOORD_0" not in attrs: warnings.append(f"mesh {mi} has no TEXCOORD_0 (untextured)")
                pa=acc[attrs["POSITION"]] if attrs["POSITION"]<len(acc) else {}
                idx=prim.get("indices"); n=acc[idx].get("count",0) if isinstance(idx,int) and idx<len(acc) else pa.get("count",0)
                mode=prim.get("mode",4); tris += n//3 if mode==4 else max(0,n-2) if mode in (5,6) else 0
                if pa.get("min") and pa.get("max"):
                    lo,hi=pa["min"],pa["max"]
                    bounds=[lo[:],hi[:]] if bounds is None else [[min(bounds[0][i],lo[i]) for i in range(3)],[max(bounds[1][i],hi[i]) for i in range(3)]]
        for b in doc.get("buffers",[]):
            uri=b.get("uri","")
            if uri and not uri.startswith("data:"): warnings.append(f"external buffer {uri} must ship with model")
        if tris>max_triangles: warnings.append(f"{tris} triangles over budget {max_triangles}; decimate before import")
        ext=doc.get("extensionsRequired",[])
        if ext: warnings.append(f"extensionsRequired {ext} may not load in tinygltf")
    return {"ok":not errors,"path":str(p),"bytes":len(data),"binaryChunkBytes":binary_len,"counts":counts,"triangles":tris,"bounds":bounds,"errors":errors,"warnings":sorted(set(warnings))}

# Offline structural scene validation (no compiled binary / GPU required).
# Mirrors docs/scene.schema.json + the invariants scene.cpp relies on, so
# agents and CI on any OS can catch broken scenes before launching Windows.
# Unknown keys are warnings (forward compatibility), never errors.
# ---------------------------------------------------------------------------
_NONNEG_SETTINGS = {
    "sunIntensity", "fogDensity", "fogHeightFalloff", "volumetricIntensity",
    "gtaoStrength", "ssgiStrength", "ssrStrength", "bloomIntensity", "windSpeed",
}
_ENUM_COMPONENTS = {"light": (0, 2), "rigidBody": (0, 2), "collider": (0, 3)}


def _is_number(v: Any) -> bool:
    return isinstance(v, (int, float)) and not isinstance(v, bool) and math.isfinite(v)


def _check_vec(errors: list[str], label: str, v: Any, length: int, positive: bool = False) -> None:
    if not isinstance(v, list) or len(v) != length or not all(_is_number(x) for x in v):
        errors.append(f"{label} must be {length} finite numbers")
    elif positive and any(x <= 0 for x in v):
        errors.append(f"{label} components must be > 0")


def validate_scene_doc(doc: Any) -> dict[str, Any]:
    errors: list[str] = []
    warnings: list[str] = []
    if not isinstance(doc, dict):
        return {"valid": False, "errors": ["Scene root must be a JSON object"], "warnings": [], "entityCount": 0}
    if doc.get("version", 1) != 1:
        errors.append(f"version must be 1, got {doc.get('version')!r}")
    settings = doc.get("renderSettings", {})
    if not isinstance(settings, dict):
        errors.append("renderSettings must be an object")
        settings = {}
    for key, value in settings.items():
        typ = RENDER_SETTINGS_KEYS.get(key)
        if typ is None:
            warnings.append(f"renderSettings.{key} is not a known setting (ignored by older builds)")
        elif typ is bool:
            if not isinstance(value, bool):
                errors.append(f"renderSettings.{key} must be a boolean")
        elif typ is list:
            _check_vec(errors, f"renderSettings.{key}", value, 3)
        elif not _is_number(value):
            errors.append(f"renderSettings.{key} must be a finite number")
        elif key == "timeOfDay" and not 0 <= value <= 24:
            errors.append("renderSettings.timeOfDay must be within [0, 24]")
        elif key == "renderScale" and not 0.5 <= value <= 1.0:
            errors.append("renderSettings.renderScale must be within [0.5, 1.0]")
        elif key == "targetFps" and value <= 0:
            errors.append("renderSettings.targetFps must be > 0")
        elif key in _NONNEG_SETTINGS and value < 0:
            errors.append(f"renderSettings.{key} must be >= 0")
        elif key == "tonemapMode" and value not in (0, 1):
            errors.append("renderSettings.tonemapMode must be 0 (AgX) or 1 (ACES)")
        elif key == "upscalerMode" and value not in (0, 1, 2):
            errors.append("renderSettings.upscalerMode must be 0, 1, or 2")
        elif key == "qualityPreset" and value not in (0, 1, 2, 3):
            errors.append("renderSettings.qualityPreset must be 0..3")

    entities = doc.get("entities")
    if not isinstance(entities, list):
        errors.append("entities must be an array")
        entities = []
    ids: dict[int, int] = {}
    names: dict[str, int] = {}
    parents: dict[int, int] = {}
    for i, ent in enumerate(entities):
        where = f"entities[{i}]"
        if not isinstance(ent, dict):
            errors.append(f"{where} must be an object")
            continue
        eid = ent.get("id")
        if not isinstance(eid, int) or isinstance(eid, bool) or eid < 1:
            errors.append(f"{where}.id must be a positive integer")
            eid = None
        elif eid in ids:
            errors.append(f"duplicate entity id {eid} (entities[{ids[eid]}] and {where})")
        else:
            ids[eid] = i
        name = ent.get("name")
        if not isinstance(name, str) or not name.strip():
            errors.append(f"{where}.name must be a non-empty string")
        elif name in names:
            warnings.append(f"duplicate entity name '{name}' (name lookup finds entities[{names[name]}] first)")
        else:
            names[name] = i
        parent = ent.get("parent")
        if parent is not None:
            if not isinstance(parent, int) or isinstance(parent, bool) or parent < 1:
                errors.append(f"{where}.parent must be a positive integer entity id")
            elif eid is not None:
                if parent == eid:
                    errors.append(f"{where} ('{name}') is its own parent")
                parents[eid] = parent
        transform = ent.get("transform", {})
        if not isinstance(transform, dict):
            errors.append(f"{where}.transform must be an object")
        else:
            if "position" in transform:
                _check_vec(errors, f"{where}.transform.position", transform["position"], 3)
            if "rotationDeg" in transform:
                _check_vec(errors, f"{where}.transform.rotationDeg", transform["rotationDeg"], 3)
            if "scale" in transform:
                _check_vec(errors, f"{where}.transform.scale", transform["scale"], 3, positive=True)
            if "rotationQuat" in transform:
                q = transform["rotationQuat"]
                _check_vec(errors, f"{where}.transform.rotationQuat", q, 4)
                if isinstance(q, list) and len(q) == 4 and all(_is_number(x) for x in q):
                    norm = math.sqrt(sum(x * x for x in q))
                    if norm == 0:
                        errors.append(f"{where}.transform.rotationQuat must not be zero")
                    elif abs(norm - 1.0) > 0.01:
                        warnings.append(f"{where}.transform.rotationQuat is not unit length (|q|={norm:.3f})")
        for comp, (lo, hi) in _ENUM_COMPONENTS.items():
            body = ent.get(comp)
            if isinstance(body, dict) and "type" in body and body["type"] not in range(lo, hi + 1):
                errors.append(f"{where}.{comp}.type must be within [{lo}, {hi}]")
        script = ent.get("script")
        if isinstance(script, dict) and "scriptPath" in script and not isinstance(script["scriptPath"], str):
            errors.append(f"{where}.script.scriptPath must be a string")
    for eid, parent in parents.items():
        if parent not in ids:
            errors.append(f"entity {eid} references missing parent id {parent}")
    for start in parents:  # cycle detection over parent chains
        seen, cur = set(), start
        while cur in parents and cur not in seen:
            seen.add(cur)
            cur = parents[cur]
        if cur in seen:
            errors.append(f"parent cycle detected involving entity {cur}")
            break
    return {"valid": not errors, "errors": errors, "warnings": warnings, "entityCount": len(entities)}

def op_scene_audit(path_str: str, max_entities: int = 10000, max_lights: int = 512,
                   max_shadow_lights: int = 64, max_draw_calls: int = 2000) -> dict[str, Any]:
    """Offline scene health + performance-budget audit (no binary/GPU needed).

    Catches problems that otherwise only show up as a slow or broken frame:
    duplicate ids/names, non-finite or degenerate transforms, missing
    mesh/material names, and counts that exceed clustered-lighting /
    draw-call budgets. ``ok`` is False when any error or budget breach is
    found, so CI/agents can gate on the exit code.
    """
    p, doc = _load_scene_doc(path_str)
    entities = doc.get("entities", [])
    errors: list[str] = []; warnings: list[str] = []
    if not isinstance(entities, list):
        return {"ok": False, "path": str(p), "errors": ["entities is not a list"], "warnings": []}
    seen_ids: dict[Any, str] = {}; seen_names: dict[str, int] = {}
    lights = shadow_lights = visible = shadow_casters = foliage = scripts = 0
    meshes: set[str] = set(); materials: set[str] = set()
    for e in entities:
        if not isinstance(e, dict):
            errors.append(f"entity is not an object: {e!r:.80}"); continue
        name = str(e.get("name") or "<unnamed>"); eid = e.get("id")
        if eid in seen_ids: errors.append(f"duplicate id {eid}: {seen_ids[eid]} / {name}")
        seen_ids[eid] = name
        seen_names[name] = seen_names.get(name, 0) + 1
        tr = e.get("transform") or {}
        for key in ("position", "rotationDeg", "scale"):
            v = tr.get(key)
            if v is not None and (not isinstance(v, list) or len(v) != 3 or
                                  any(not isinstance(x, (int, float)) or not math.isfinite(x) for x in v)):
                errors.append(f"{name}: transform.{key} is not 3 finite numbers: {v!r:.60}")
        scale = tr.get("scale") or [1, 1, 1]
        if isinstance(scale, list) and len(scale) == 3 and all(isinstance(x,(int,float)) for x in scale):
            if any(x == 0 for x in scale): errors.append(f"{name}: zero scale axis {scale}")
            elif any(x < 0 for x in scale): warnings.append(f"{name}: negative scale {scale} flips winding")
        mr = e.get("meshRenderer")
        if isinstance(mr, dict):
            if not mr.get("meshName"): errors.append(f"{name}: meshRenderer missing meshName")
            else: meshes.add(str(mr["meshName"]))
            if not mr.get("materialName"): warnings.append(f"{name}: meshRenderer missing materialName")
            else: materials.add(str(mr["materialName"]))
            if mr.get("visible", True): visible += 1
            if mr.get("castShadows", True): shadow_casters += 1
        li = e.get("light")
        if isinstance(li, dict):
            lights += 1
            if li.get("castShadows"): shadow_lights += 1
        fo = e.get("foliage")
        if isinstance(fo, dict):
            foliage += int(fo.get("count") or fo.get("instanceCount") or 0)
        if isinstance(e.get("script"), dict): scripts += 1
    dup_names = sorted(n for n, c in seen_names.items() if c > 1)
    if dup_names: warnings.append(f"duplicate entity names (name lookups are ambiguous): {dup_names[:10]}")
    counts = {"entities": len(entities), "visibleRenderers": visible,
              "estimatedDrawCalls": visible, "shadowCasters": shadow_casters,
              "lights": lights, "shadowLights": shadow_lights,
              "foliageInstances": foliage, "scripts": scripts,
              "uniqueMeshes": len(meshes), "uniqueMaterials": len(materials)}
    budgets = {"maxEntities": max_entities, "maxLights": max_lights,
               "maxShadowLights": max_shadow_lights, "maxDrawCalls": max_draw_calls}
    breaches = []
    for key, limit, label in (("entities", max_entities, "entities"), ("lights", max_lights, "lights"),
                              ("shadowLights", max_shadow_lights, "shadow lights"),
                              ("estimatedDrawCalls", max_draw_calls, "estimated draw calls")):
        if counts[key] > limit: breaches.append(f"{label} {counts[key]} exceeds budget {limit}")
    return {"ok": not errors and not breaches, "path": str(p), "counts": counts,
            "budgets": budgets, "errors": errors, "warnings": warnings, "budgetBreaches": breaches}


def op_scene_validate(path_str: str, config: str = "Release") -> dict[str, Any]:
    exe = exe_path(config)
    p = resolve_engine_path(path_str, SCENES_DIR)
    if not p.exists():
        return {"ok": False, "error": f"Scene file not found: {p}"}
    try:
        structural = validate_scene_doc(read_json_file(p))
    except Exception as exc:
        return {"ok": False, "path": str(p), "mode": "offline",
                "validation": {"valid": False, "errors": [f"unparseable JSON: {exc}"], "warnings": [], "entityCount": 0}}
    if not exe.exists():
        # No Windows binary (e.g. Linux/macOS agent or CI): the structural
        # check still catches broken ids/parents/transforms/settings.
        return {"ok": structural["valid"], "path": str(p), "mode": "offline",
                "note": f"Executable not found ({exe}); structural validation only, asset names not verified",
                "validation": structural}
    with tempfile.NamedTemporaryFile(prefix="helios_val_", suffix=".json", delete=False) as tf:
        rep_path = Path(tf.name)
    try:
        res = run_proc([str(exe), "--validate-scene", str(p), "--json-report", str(rep_path)], cwd=ENGINE_DIR, timeout=60)
        parsed: dict[str, Any] | None = None
        if rep_path.exists() and rep_path.stat().st_size > 0:
            try:
                parsed = read_json_file(rep_path)
            except Exception:
                parsed = None
        if parsed is None and res.stdout.strip().startswith("{"):
            try:
                parsed = json.loads(res.stdout.strip())
            except Exception:
                parsed = None
        if parsed is not None and isinstance(parsed, dict):
            def _merge_unique(a: list[Any], b: list[Any]) -> list[Any]:
                out: list[Any] = []
                for item in list(a) + list(b):
                    if item not in out:
                        out.append(item)
                return out

            merged = dict(parsed)
            merged["errors"] = _merge_unique(structural.get("errors", []), parsed.get("errors", []))
            merged["warnings"] = _merge_unique(structural.get("warnings", []), parsed.get("warnings", []))
            merged_valid = bool(parsed.get("valid", res.returncode == 0)) and bool(structural["valid"]) and len(merged["errors"]) == 0
            merged["valid"] = merged_valid
            merged["ok"] = merged_valid
            validation_out: Any = merged
            ok_out = (res.returncode == 0) and merged_valid
        else:
            validation_out = {
                "valid": False,
                "errors": list(structural.get("errors", [])) + ([res.stderr.strip()] if res.stderr.strip() else []),
                "warnings": list(structural.get("warnings", [])),
                "stdout": res.stdout[-2000:],
                "stderr": res.stderr[-2000:],
            }
            ok_out = False
        return {
            "ok": ok_out,
            "exitCode": res.returncode,
            "path": str(p),
            "mode": "engine",
            "structural": structural,
            "validation": validation_out,
        }
    finally:
        try:
            rep_path.unlink(missing_ok=True)
        except OSError:
            pass


def _is_finite_number(value: Any) -> bool:
    return isinstance(value, (int, float)) and not isinstance(value, bool) and math.isfinite(float(value))


def _lint_vec3(value: Any) -> str | None:
    if not isinstance(value, list) or len(value) != 3:
        return "must be [x, y, z]"
    if not all(_is_finite_number(v) for v in value):
        return "contains non-finite or non-numeric values"
    return None


def _lint_enum(value: Any, string_values: list[str], int_min: int, int_max: int) -> bool:
    if isinstance(value, bool):
        return False
    if isinstance(value, int):
        return int_min <= value <= int_max
    if isinstance(value, str):
        return value.strip().lower() in string_values
    return False


def op_scene_lint(path_str: str) -> dict[str, Any]:
    """Offline structural scene lint mirroring --validate-scene without a compiled binary."""
    p = resolve_engine_path(path_str, SCENES_DIR)
    errors: list[str] = []
    warnings: list[str] = []
    missing_scripts: list[str] = []
    entity_count = 0

    if not p.exists():
        return {
            "ok": False, "valid": False, "offline": True, "path": str(p),
            "entityCount": 0, "errors": [f"Scene file not found: {p}"],
            "warnings": [], "missingScripts": [],
        }
    try:
        root = read_json_file(p)
    except Exception as exc:
        return {
            "ok": False, "valid": False, "offline": True, "path": str(p),
            "entityCount": 0, "errors": [f"JSON parse error: {exc}"],
            "warnings": [], "missingScripts": [],
        }
    if not isinstance(root, dict):
        return {
            "ok": False, "valid": False, "offline": True, "path": str(p),
            "entityCount": 0, "errors": ["Scene root must be a JSON object"],
            "warnings": [], "missingScripts": [],
        }

    for key in root.keys():
        if key not in ("version", "engine", "renderSettings", "entities"):
            warnings.append(f"Unknown top-level key '{key}'")
    if "version" in root and root["version"] != 1:
        warnings.append(f"Unexpected scene version {root['version']!r} (expected 1)")

    rs = root.get("renderSettings")
    if rs is not None and not isinstance(rs, dict):
        errors.append("renderSettings must be an object")
    elif isinstance(rs, dict):
        for k, v in rs.items():
            if k not in RENDER_SETTINGS_KEYS:
                warnings.append(f"Unknown renderSettings key '{k}'")
                continue
            if isinstance(v, (int, float)) and not isinstance(v, bool) and not math.isfinite(float(v)):
                errors.append(f"Non-finite renderSettings.{k}")
            expected = RENDER_SETTINGS_KEYS[k]
            if expected is float and not isinstance(v, (int, float)):
                warnings.append(f"renderSettings.{k} should be a number")
            elif expected is int and (isinstance(v, bool) or not isinstance(v, int)):
                warnings.append(f"renderSettings.{k} should be an integer")
            elif expected is bool and not isinstance(v, bool):
                warnings.append(f"renderSettings.{k} should be a boolean")
            elif expected is list and _lint_vec3(v) is not None:
                warnings.append(f"renderSettings.{k} should be [r, g, b]")
        if isinstance(rs.get("timeOfDay"), (int, float)) and not (0.0 <= float(rs["timeOfDay"]) <= 24.0):
            warnings.append("renderSettings.timeOfDay outside [0, 24]")
        if isinstance(rs.get("renderScale"), (int, float)) and not (0.5 <= float(rs["renderScale"]) <= 1.0):
            warnings.append("renderSettings.renderScale outside [0.5, 1.0]")
        if rs.get("tonemapMode") not in (None, 0, 1):
            warnings.append("renderSettings.tonemapMode should be 0 (AgX) or 1 (ACES)")
        if rs.get("upscalerMode") not in (None, 0, 1, 2):
            warnings.append("renderSettings.upscalerMode should be 0, 1, or 2")
        if rs.get("qualityPreset") not in (None, 0, 1, 2, 3):
            warnings.append("renderSettings.qualityPreset should be 0..3")

    entities = root.get("entities")
    if not isinstance(entities, list):
        errors.append("Missing or invalid 'entities' array")
        entities = []
    entity_count = len(entities)

    seen_ids: set[int] = set()
    seen_names: dict[str, int] = {}
    parent_map: dict[int, int] = {}

    def path_exists(raw_path: str) -> bool:
        if not raw_path:
            return True
        candidates = [Path(raw_path), p.parent / raw_path, ENGINE_DIR / raw_path,
                      ENGINE_DIR / "assets" / raw_path]
        return any(c.exists() for c in candidates)

    for i, e in enumerate(entities):
        if not isinstance(e, dict):
            errors.append(f"Entity[{i}] is not an object")
            continue
        label = str(e.get("name") or f"Entity[{i}]")
        if not isinstance(e.get("name"), str) or not e.get("name"):
            warnings.append(f"{label}: missing string 'name'")
        else:
            if e["name"] in seen_names:
                warnings.append(f"{label}: duplicate entity name (also id {seen_names[e['name']]})")
            else:
                seen_names[e["name"]] = int(e.get("id", 0) or 0)

        entity_id: int | None = None
        if "id" in e:
            if isinstance(e["id"], bool) or not isinstance(e["id"], int):
                errors.append(f"{label}: 'id' must be an integer")
            else:
                entity_id = int(e["id"])
                if entity_id == 0:
                    errors.append(f"{label}: entity id 0 is reserved")
                elif entity_id in seen_ids:
                    errors.append(f"{label}: duplicate entity id {entity_id}")
                else:
                    seen_ids.add(entity_id)
        else:
            warnings.append(f"{label}: missing integer 'id'")

        if "parent" in e:
            pid = e["parent"]
            if isinstance(pid, bool) or not isinstance(pid, int):
                errors.append(f"{label}: 'parent' must be an integer entity id")
            elif entity_id not in (None, 0) and pid != 0:
                parent_map[entity_id] = int(pid)

        if "transform" in e:
            tf = e["transform"]
            if not isinstance(tf, dict):
                errors.append(f"{label}: transform must be an object")
            else:
                for field in ("position", "rotationDeg"):
                    if field in tf:
                        issue = _lint_vec3(tf[field])
                        if issue:
                            errors.append(f"{label}: transform.{field} {issue}")
                if "rotationQuat" in tf:
                    q = tf["rotationQuat"]
                    if not isinstance(q, list) or len(q) != 4 or not all(_is_finite_number(v) for v in q):
                        errors.append(f"{label}: transform.rotationQuat must be [w, x, y, z] finite numbers")
                if "scale" in tf:
                    issue = _lint_vec3(tf["scale"])
                    if issue:
                        errors.append(f"{label}: transform.scale {issue}")
                    elif any(float(v) <= 0.0 for v in tf["scale"]):
                        errors.append(f"{label}: transform.scale must be > 0")

        if "meshRenderer" in e:
            mr = e["meshRenderer"]
            if not isinstance(mr, dict):
                errors.append(f"{label}: meshRenderer must be an object")
            else:
                for field in ("meshName", "materialName"):
                    if field in mr and not isinstance(mr[field], str):
                        errors.append(f"{label}: meshRenderer.{field} must be a string")
                if "albedoTint" in mr:
                    tint = mr["albedoTint"]
                    if not isinstance(tint, list) or len(tint) != 4 or not all(_is_finite_number(v) for v in tint):
                        errors.append(f"{label}: meshRenderer.albedoTint must be [r, g, b, a] finite numbers")

        if "script" in e:
            sc = e["script"]
            if not isinstance(sc, dict):
                errors.append(f"{label}: script must be an object")
            else:
                sp = sc.get("scriptPath", "")
                if not isinstance(sp, str):
                    errors.append(f"{label}: script.scriptPath must be a string")
                elif not sp:
                    warnings.append(f"{label}: script component has empty scriptPath")
                elif not path_exists(sp):
                    errors.append(f"{label}: missing script '{sp}'")
                    missing_scripts.append(sp)

        if "audioSource" in e:
            audio = e["audioSource"]
            if not isinstance(audio, dict):
                errors.append(f"{label}: audioSource must be an object")
            else:
                clip = audio.get("clipName", "")
                if isinstance(clip, str) and clip and clip not in AUDIO_CLIPS and clip not in AUDIO_CLIP_ALIASES:
                    warnings.append(f"{label}: unknown audio clip '{clip}'")

        if "rigidBody" in e:
            rb = e["rigidBody"]
            if not isinstance(rb, dict):
                errors.append(f"{label}: rigidBody must be an object")
            else:
                rb_type = rb.get("type", 0)
                if not _lint_enum(rb_type, ["static", "dynamic", "kinematic"], 0, 2):
                    errors.append(f"{label}: invalid rigidBody.type")
                is_dynamic = rb_type == 1 or (isinstance(rb_type, str) and rb_type.strip().lower() == "dynamic")
                if is_dynamic:
                    mass = rb.get("mass", 1.0)
                    if not _is_finite_number(mass) or float(mass) <= 0.0:
                        errors.append(f"{label}: dynamic rigidBody mass must be > 0")

        if "collider" in e:
            col = e["collider"]
            if not isinstance(col, dict):
                errors.append(f"{label}: collider must be an object")
            else:
                col_type = col.get("type", 0)
                if not _lint_enum(col_type, ["box", "sphere", "capsule", "mesh"], 0, 3):
                    errors.append(f"{label}: invalid collider.type")

        if "light" in e:
            light = e["light"]
            if not isinstance(light, dict):
                errors.append(f"{label}: light must be an object")
            else:
                light_type = light.get("type", 1)
                if not _lint_enum(light_type, ["directional", "point", "spot"], 0, 2):
                    errors.append(f"{label}: invalid light.type")
                intensity = light.get("intensity", 1.0)
                if not _is_finite_number(intensity) or float(intensity) < 0.0:
                    errors.append(f"{label}: invalid light intensity")
                if "color" in light:
                    issue = _lint_vec3(light["color"])
                    if issue:
                        errors.append(f"{label}: light.color {issue}")

    for child_id, parent_id in parent_map.items():
        if parent_id not in seen_ids:
            errors.append(f"Entity {child_id} references missing parent id {parent_id}")
            continue
        cur = parent_id
        visited = {child_id}
        while cur != 0:
            if cur in visited:
                errors.append(f"Hierarchy cycle detected involving entity id {child_id}")
                break
            visited.add(cur)
            cur = parent_map.get(cur, 0)

    valid = not errors
    return {
        "ok": valid,
        "valid": valid,
        "offline": True,
        "path": str(p),
        "entityCount": entity_count,
        "errors": errors,
        "warnings": warnings,
        "missingScripts": missing_scripts,
    }


def op_scene_add_entity(
    path_str: str,
    name: str,
    mesh: str | None = None,
    material: str | None = None,
    pos: list[float] | None = None,
    rot_deg: list[float] | None = None,
    scale: list[float] | None = None,
    parent: str | int | None = None,
    tag: str | None = None,
    tint: list[float] | None = None,
    roughness_mul: float | None = None,
    metallic_mul: float | None = None,
    emissive_mul: float | None = None,
    cast_shadows: bool = True,
    visible: bool = True,
    light: dict[str, Any] | None = None,
    rigid_body: dict[str, Any] | None = None,
    collider: dict[str, Any] | None = None,
    audio_source: dict[str, Any] | None = None,
    script: str | None = None,
    script_enabled: bool = True,
    camera: dict[str, Any] | None = None,
    player_controller: dict[str, Any] | None = None,
) -> dict[str, Any]:
    p, doc = _load_scene_doc(path_str)
    entities: list[dict[str, Any]] = doc["entities"]
    new_id = _next_entity_id(entities)
    r_deg = rot_deg if rot_deg is not None else [0.0, 0.0, 0.0]

    ent: dict[str, Any] = {
        "id": new_id,
        "name": name,
        "transform": {
            "position": pos if pos is not None else [0.0, 0.0, 0.0],
            "rotationDeg": r_deg,
            "rotationQuat": euler_deg_to_quat_wxyz(r_deg),
            "scale": scale if scale is not None else [1.0, 1.0, 1.0],
        },
    }
    if tag:
        ent["tag"] = tag
    if parent is not None:
        if isinstance(parent, int) or (isinstance(parent, str) and parent.isdigit()):
            ent["parent"] = int(parent)
        else:
            pidx = _find_entity_index(entities, None, str(parent))
            if pidx < 0:
                return {"ok": False, "error": f"Parent entity '{parent}' not found"}
            ent["parent"] = int(entities[pidx]["id"])
    if mesh or material:
        ent["meshRenderer"] = {
            "meshName": mesh or "Cube",
            "materialName": material or "Travertine",
            "castShadows": bool(cast_shadows),
            "visible": bool(visible),
            "albedoTint": tint if tint is not None else [1.0, 1.0, 1.0, 1.0],
            "roughnessMul": float(roughness_mul if roughness_mul is not None else 1.0),
            "metallicMul": float(metallic_mul if metallic_mul is not None else 1.0),
            "emissiveMul": float(emissive_mul if emissive_mul is not None else 1.0),
        }
    if light is not None:
        ent["light"] = normalize_component_enums("light", light)
    if rigid_body is not None:
        ent["rigidBody"] = normalize_component_enums("rigidBody", rigid_body)
    if collider is not None:
        ent["collider"] = normalize_component_enums("collider", collider)
    if audio_source is not None:
        ent["audioSource"] = audio_source
    if script is not None:
        ent["script"] = {"scriptPath": script, "enabled": bool(script_enabled)}
    if camera is not None:
        ent["camera"] = camera
    if player_controller is not None:
        ent["playerController"] = player_controller

    entities.append(ent)
    atomic_write_json(p, doc)
    return {"ok": True, "path": str(p), "entity": ent}


def op_scene_update_entity(
    path_str: str,
    entity_id: int | None = None,
    name: str | None = None,
    new_name: str | None = None,
    pos: list[float] | None = None,
    rot_deg: list[float] | None = None,
    scale: list[float] | None = None,
    mesh: str | None = None,
    material: str | None = None,
    visible: bool | None = None,
    cast_shadows: bool | None = None,
    patch: dict[str, Any] | None = None,
) -> dict[str, Any]:
    p, doc = _load_scene_doc(path_str)
    entities: list[dict[str, Any]] = doc["entities"]
    idx = _find_entity_index(entities, entity_id, name)
    if idx < 0:
        return {"ok": False, "error": f"Entity not found (id={entity_id}, name={name})"}
    ent = entities[idx]

    if new_name is not None:
        ent["name"] = new_name
    if any(x is not None for x in (pos, rot_deg, scale)):
        tf = ent.setdefault("transform", {
            "position": [0.0, 0.0, 0.0],
            "rotationDeg": [0.0, 0.0, 0.0],
            "rotationQuat": [1.0, 0.0, 0.0, 0.0],
            "scale": [1.0, 1.0, 1.0],
        })
        if pos is not None:
            tf["position"] = pos
        if rot_deg is not None:
            tf["rotationDeg"] = rot_deg
            tf["rotationQuat"] = euler_deg_to_quat_wxyz(rot_deg)
        if scale is not None:
            tf["scale"] = scale
    if any(x is not None for x in (mesh, material, visible, cast_shadows)):
        mr = ent.setdefault("meshRenderer", {
            "meshName": "Cube",
            "materialName": "Travertine",
            "castShadows": True,
            "visible": True,
            "albedoTint": [1.0, 1.0, 1.0, 1.0],
            "roughnessMul": 1.0,
            "metallicMul": 1.0,
            "emissiveMul": 1.0,
        })
        if mesh is not None:
            mr["meshName"] = mesh
        if material is not None:
            mr["materialName"] = material
        if visible is not None:
            mr["visible"] = visible
        if cast_shadows is not None:
            mr["castShadows"] = cast_shadows
    if patch:
        for k, v in patch.items():
            if k == "id":
                continue
            if k in _COMPONENT_ENUMS and isinstance(v, dict):
                v = normalize_component_enums(k, v)
            if isinstance(v, dict) and isinstance(ent.get(k), dict):
                ent[k].update(v)
                if k == "transform" and "rotationDeg" in v and "rotationQuat" not in v:
                    ent[k]["rotationQuat"] = euler_deg_to_quat_wxyz(v["rotationDeg"])
            else:
                ent[k] = v

    atomic_write_json(p, doc)
    return {"ok": True, "path": str(p), "entity": ent}


def op_scene_delete_entity(
    path_str: str,
    entity_id: int | None = None,
    name: str | None = None,
    recursive: bool = False,
) -> dict[str, Any]:
    p, doc = _load_scene_doc(path_str)
    entities: list[dict[str, Any]] = doc["entities"]
    idx = _find_entity_index(entities, entity_id, name)
    if idx < 0:
        return {"ok": False, "error": f"Entity not found (id={entity_id}, name={name})"}
    target_id = int(entities[idx]["id"])
    to_remove = {target_id}
    if recursive:
        changed = True
        while changed:
            changed = False
            for ent in entities:
                eid = int(ent.get("id", 0))
                if eid not in to_remove and int(ent.get("parent", 0) or 0) in to_remove:
                    to_remove.add(eid)
                    changed = True
    kept = []
    for ent in entities:
        if int(ent.get("id", 0)) in to_remove:
            continue
        if int(ent.get("parent", 0) or 0) in to_remove:
            ent.pop("parent", None)
        kept.append(ent)
    doc["entities"] = kept
    atomic_write_json(p, doc)
    return {"ok": True, "path": str(p), "deletedIds": sorted(to_remove), "remaining": len(kept)}


def op_scene_set_settings(path_str: str, updates: dict[str, Any]) -> dict[str, Any]:
    p, doc = _load_scene_doc(path_str)
    unknown = [k for k in updates.keys() if k not in RENDER_SETTINGS_KEYS]
    if unknown:
        return {"ok": False, "error": f"Unknown RenderSettings keys: {unknown}", "validKeys": sorted(RENDER_SETTINGS_KEYS)}
    rs = doc.setdefault("renderSettings", dict(DEFAULT_BLANK_SETTINGS))
    for k, v in updates.items():
        rs[k] = v
    atomic_write_json(p, doc)
    return {"ok": True, "path": str(p), "renderSettings": rs}


# ---------------------------------------------------------------------------
# Script Operations
# ---------------------------------------------------------------------------
def op_script_list(directory: str | None = None) -> dict[str, Any]:
    target = Path(directory) if directory else SCRIPTS_DIR
    if not target.is_absolute():
        target = ENGINE_DIR / target
    if not target.exists():
        return {"ok": True, "dir": str(target), "count": 0, "scripts": []}
    scripts = []
    for p in sorted(target.glob("*.luau")):
        text = p.read_text(encoding="utf-8", errors="replace")
        first_line = next((ln.strip().lstrip("-").strip() for ln in text.splitlines() if ln.strip()), "")
        scripts.append({
            "name": p.name,
            "path": p.relative_to(ENGINE_DIR).as_posix() if p.is_relative_to(ENGINE_DIR) else str(p),
            "sizeBytes": p.stat().st_size,
            "hasOnStart": bool(re.search(r"\bfunction\s+onStart\s*\(", text)),
            "hasOnUpdate": bool(re.search(r"\bfunction\s+onUpdate\s*\(", text)),
            "summary": first_line,
        })
    return {"ok": True, "dir": str(target), "count": len(scripts), "scripts": scripts}


def op_script_create(
    path_str: str,
    template: str = "blank",
    content: str | None = None,
    overwrite: bool = False,
) -> dict[str, Any]:
    p = resolve_engine_path(path_str, SCRIPTS_DIR)
    if p.suffix != ".luau":
        p = p.with_suffix(".luau")
    if p.exists() and not overwrite:
        return {"ok": False, "error": f"Script already exists (use --overwrite): {p}"}
    if content is None:
        if template not in SCRIPT_TEMPLATES:
            return {"ok": False, "error": f"Unknown template '{template}'. Choices: {sorted(SCRIPT_TEMPLATES)}"}
        content = SCRIPT_TEMPLATES[template]
    atomic_write_text(p, content)
    rel = p.relative_to(ENGINE_DIR).as_posix() if p.is_relative_to(ENGINE_DIR) else str(p)
    return {"ok": True, "path": str(p), "relativePath": rel, "template": template, "sizeBytes": len(content.encode("utf-8"))}


def op_script_attach(
    scene_path: str,
    script_path: str,
    entity_id: int | None = None,
    name: str | None = None,
    enabled: bool = True,
) -> dict[str, Any]:
    return op_scene_update_entity(
        scene_path,
        entity_id=entity_id,
        name=name,
        patch={"script": {"scriptPath": script_path, "enabled": bool(enabled)}},
    )


# ---------------------------------------------------------------------------
# World Builder, Prefab, Playtest & Standalone Export Operations (v3.0)
# ---------------------------------------------------------------------------
TERRAIN_PRESETS: dict[str, dict[str, Any]] = {
    "rolling": {"resolution": 128, "worldSize": 180.0, "maxHeight": 18.0, "uvTiling": 24.0},
    "valley": {"resolution": 128, "worldSize": 220.0, "maxHeight": 28.0, "uvTiling": 28.0},
    "canyon": {"resolution": 128, "worldSize": 200.0, "maxHeight": 38.0, "uvTiling": 26.0},
    "archipelago": {"resolution": 128, "worldSize": 240.0, "maxHeight": 16.0, "uvTiling": 30.0},
    "peaks": {"resolution": 128, "worldSize": 240.0, "maxHeight": 46.0, "uvTiling": 30.0},
    "plateau": {"resolution": 128, "worldSize": 180.0, "maxHeight": 12.0, "uvTiling": 22.0},
}


DEFAULT_OPEN_WORLD_CONFIG = ASSETS_DIR / "world" / "default_open_world.json"


def validate_open_world_config(doc: Any) -> list[str]:
    """Mirror of helios::openworld::validateWorldConfig for JSON configs."""
    errors: list[str] = []
    if not isinstance(doc, dict):
        return ["open-world config must be a JSON object"]

    def section(name: str) -> dict[str, Any]:
        value = doc.get(name, {})
        if not isinstance(value, dict):
            errors.append(f"'{name}' must be an object")
            return {}
        return value

    def num(sec: dict[str, Any], key: str, default: float) -> float:
        value = sec.get(key, default)
        if isinstance(value, bool) or not isinstance(value, (int, float)) or not math.isfinite(value):
            errors.append(f"'{key}' must be a finite number")
            return float(default)
        return float(value)

    chunk = section("chunk")
    streaming = section("streaming")
    generation = section("generation")
    rendering = section("rendering")
    width, depth, height = num(chunk, "width", 16), num(chunk, "depth", 16), num(chunk, "height", 64)
    if not 4 <= width <= 64:
        errors.append("chunk.width must be 4..64")
    if not 4 <= depth <= 64:
        errors.append("chunk.depth must be 4..64")
    if not 16 <= height <= 512:
        errors.append("chunk.height must be 16..512")
    if num(chunk, "blockSizeMeters", 1.0) <= 0:
        errors.append("chunk.blockSizeMeters must be > 0")

    render = num(streaming, "renderDistanceChunks", 8)
    simulate = num(streaming, "simulationDistanceChunks", 4)
    if not 1 <= render <= 64:
        errors.append("streaming.renderDistanceChunks must be 1..64")
    if not 0 <= simulate <= render:
        errors.append("streaming.simulationDistanceChunks must be 0..renderDistanceChunks")
    rings = streaming.get("lodRings", [])
    if not isinstance(rings, list) or not rings:
        errors.append("streaming.lodRings must be a non-empty list")
        rings = []
    prev_dist, prev_lod = -1.0, -1.0
    for i, ring in enumerate(rings):
        if not isinstance(ring, dict):
            errors.append(f"streaming.lodRings[{i}] must be an object")
            continue
        dist = num(ring, "maxDistanceChunks", 0)
        lod = num(ring, "lod", 0)
        stride = num(ring, "meshStride", 1)
        if dist <= prev_dist:
            errors.append("streaming.lodRings must increase in maxDistanceChunks")
        if lod <= prev_lod:
            errors.append("streaming.lodRings lod values must increase")
        if stride < 1 or int(stride) & (int(stride) - 1):
            errors.append(f"streaming.lodRings[{i}].meshStride must be a power of two")
        prev_dist, prev_lod = dist, lod

    if num(streaming, "lodHysteresisChunks", 0.5) < 0:
        errors.append("streaming.lodHysteresisChunks must be >= 0")
    if rendering.get("meshing", "greedy") not in ("greedy", "naive"):
        errors.append("rendering.meshing must be 'greedy' or 'naive'")
    for key in ("ambientOcclusion", "faceShading", "separateTransparentPass",
                "cullBottomFaces", "treatUnloadedAsAir", "frustumCulling"):
        if key in rendering and not isinstance(rendering[key], bool):
            errors.append(f"rendering.{key} must be a boolean")
    if not 0 <= num(rendering, "aoStrength", 0.65) <= 1:
        errors.append("rendering.aoStrength must be 0..1")
    for key, default in (("topShade", 1.0), ("bottomShade", 0.55),
                         ("xShade", 0.8), ("zShade", 0.68)):
        if not 0 <= num(rendering, key, default) <= 2:
            errors.append(f"rendering.{key} must be 0..2")
    if not 0 <= num(rendering, "uvPadding", 0.02) <= 0.25:
        errors.append("rendering.uvPadding must be 0..0.25")
    if num(rendering, "maxCachedChunkMeshes", 512) < 0:
        errors.append("rendering.maxCachedChunkMeshes must be >= 0")

    sea = num(generation, "seaLevel", 22)
    if not 0 <= sea < height:
        errors.append("generation.seaLevel outside chunk height")
    if not 0 <= num(generation, "baseHeight", 28) <= height:
        errors.append("generation.baseHeight outside chunk height")
    if num(generation, "terrainFrequency", 0.012) <= 0:
        errors.append("generation.terrainFrequency must be > 0")
    if not 1 <= num(generation, "terrainOctaves", 4) <= 8:
        errors.append("generation.terrainOctaves must be 1..8")
    if not 0 <= num(generation, "oreDensity", 0.012) <= 1:
        errors.append("generation.oreDensity must be 0..1")

    blocks = doc.get("blocks", [])
    block_names: set[str] = set()
    block_ids: set[int] = set()
    if not isinstance(blocks, list) or not blocks:
        errors.append("'blocks' must be a non-empty list")
        blocks = []
    for block in blocks:
        if not isinstance(block, dict) or not block.get("name"):
            errors.append("every block needs a name")
            continue
        if block["name"] in block_names:
            errors.append(f"duplicate block name '{block['name']}'")
        block_names.add(str(block["name"]))
        bid = block.get("id")
        if isinstance(bid, bool) or not isinstance(bid, int) or not 0 <= bid <= 65535:
            errors.append(f"block '{block['name']}' id must be an integer 0..65535")
        elif bid in block_ids:
            errors.append(f"duplicate block id {bid}")
        else:
            block_ids.add(bid)
        if block.get("renderPass", "auto") not in ("auto", "opaque", "transparent", "liquid"):
            errors.append(f"block '{block['name']}' renderPass must be auto/opaque/transparent/liquid")
        if not 0 <= num(block, "lightEmission", 0) <= 15:
            errors.append(f"block '{block['name']}' lightEmission must be 0..15")
    if 0 not in block_ids:
        errors.append("blocks must include air (id 0)")

    gen_blocks = generation.get("blocks", {})
    if isinstance(gen_blocks, dict):
        for role, name in gen_blocks.items():
            if name not in block_names:
                errors.append(f"generation.blocks.{role} references unknown block '{name}'")

    biomes = doc.get("biomes", [])
    if not isinstance(biomes, list) or not biomes:
        errors.append("'biomes' must be a non-empty list")
        biomes = []
    for biome in biomes:
        if not isinstance(biome, dict) or not biome.get("id"):
            errors.append("every biome needs an id")
            continue
        for axis in ("temperature", "moisture", "elevation"):
            rng = biome.get(axis, [0, 1])
            if (not isinstance(rng, list) or len(rng) != 2
                    or not all(isinstance(v, (int, float)) and not isinstance(v, bool) for v in rng)
                    or rng[0] > rng[1]):
                errors.append(f"biome '{biome['id']}' {axis} must be [min, max] with min <= max")
        for key in ("surfaceBlock", "subsurfaceBlock", "underwaterBlock"):
            if biome.get(key) not in block_names:
                errors.append(f"biome '{biome['id']}' {key} references unknown block '{biome.get(key)}'")
        if not 0 <= num(biome, "treeDensity", 0) <= 1:
            errors.append(f"biome '{biome['id']}' treeDensity must be 0..1")
    return errors


def op_world_voxel(config_path: str | None = None, center_chunk: list[float] | None = None) -> dict[str, Any]:
    """Validate a customizable open-world config and preview its streaming plan."""
    path = resolve_engine_path(config_path) if config_path else DEFAULT_OPEN_WORLD_CONFIG
    if not path.exists():
        return {"ok": False, "error": f"Open-world config not found: {path}"}
    doc = read_json_file(path)
    errors = validate_open_world_config(doc)
    if errors:
        return {"ok": False, "path": str(path), "errors": errors}

    chunk, streaming = doc.get("chunk", {}), doc.get("streaming", {})
    rendering_doc = doc.get("rendering", {})
    width = int(chunk.get("width", 16))
    depth = int(chunk.get("depth", 16))
    height = int(chunk.get("height", 64))
    render = int(streaming.get("renderDistanceChunks", 8))
    simulate = int(streaming.get("simulationDistanceChunks", 4))
    rings = streaming.get("lodRings", [])
    center = center_chunk or [0, 0]

    desired = simulated = 0
    lod_counts: dict[str, int] = {}
    nearest: list[dict[str, Any]] = []
    for dz in range(-render, render + 1):
        for dx in range(-render, render + 1):
            dist = math.hypot(dx, dz)
            if dist > render:
                continue
            desired += 1
            ring = next((r for r in rings if dist <= r.get("maxDistanceChunks", 0)), rings[-1])
            lod_counts[str(ring.get("lod", 0))] = lod_counts.get(str(ring.get("lod", 0)), 0) + 1
            if ring.get("simulate", False) and dist <= simulate:
                simulated += 1
            nearest.append({
                "coord": [int(center[0]) + dx, int(center[1]) + dz],
                "distanceChunks": round(dist, 3),
                "lod": ring.get("lod", 0),
                "meshStride": ring.get("meshStride", 1),
                "generateFeatures": bool(ring.get("generateFeatures", False)),
                "simulate": bool(ring.get("simulate", False)) and dist <= simulate,
            })
    nearest.sort(key=lambda r: (r["distanceChunks"], r["coord"]))
    voxels_per_chunk = width * depth * height
    return {
        "ok": True,
        "path": str(path),
        "name": doc.get("name", "Open World"),
        "seed": doc.get("seed", 1337),
        "chunk": {"width": width, "depth": depth, "height": height,
                  "blockSizeMeters": chunk.get("blockSizeMeters", 1.0),
                  "voxelsPerChunk": voxels_per_chunk,
                  "blockBytesPerChunk": voxels_per_chunk * 2},
        "streaming": {
            "renderDistanceChunks": render,
            "simulationDistanceChunks": simulate,
            "desiredChunkCount": desired,
            "simulatedChunkCount": simulated,
            "lodChunkCounts": lod_counts,
            "estimatedBlockMemoryMB": round(desired * voxels_per_chunk * 2 / (1024 * 1024), 2),
            "maxChunksLoadedPerFrame": streaming.get("maxChunksLoadedPerFrame", 4),
            "framesToFillRenderDistance": (
                math.ceil(desired / streaming["maxChunksLoadedPerFrame"])
                if streaming.get("maxChunksLoadedPerFrame") else 1
            ),
            "nearestChunks": nearest[:8],
        },
        "rendering": {
            "meshing": rendering_doc.get("meshing", "greedy"),
            "ambientOcclusion": rendering_doc.get("ambientOcclusion", True),
            "aoStrength": rendering_doc.get("aoStrength", 0.65),
            "faceShading": rendering_doc.get("faceShading", True),
            "separateTransparentPass": rendering_doc.get("separateTransparentPass", True),
            "cullBottomFaces": rendering_doc.get("cullBottomFaces", True),
            "treatUnloadedAsAir": rendering_doc.get("treatUnloadedAsAir", True),
            "uvPadding": rendering_doc.get("uvPadding", 0.02),
            "maxCachedChunkMeshes": rendering_doc.get("maxCachedChunkMeshes", 512),
            "frustumCulling": rendering_doc.get("frustumCulling", True),
            "lodHysteresisChunks": streaming.get("lodHysteresisChunks", 0.5),
        },
        "blockCount": len(doc.get("blocks", [])),
        "blocks": [b.get("name") for b in doc.get("blocks", [])],
        "biomeCount": len(doc.get("biomes", [])),
        "biomes": [b.get("id") for b in doc.get("biomes", [])],
    }


def op_world_terrain(
    scene_path: str | None = None,
    name: str = "Terrain",
    world_size: float | None = None,
    max_height: float | None = None,
    resolution: int | None = None,
    seed: int = 1337,
    style: str = "rolling",
    material: str = "MediterraneanTerrain",
    uv_tiling: float | None = None,
    pos: list[float] | None = None,
    heightmap_path: str = "",
    cast_shadows: bool = True,
    live: bool = False,
    ipc_dir: str | None = None,
) -> dict[str, Any]:
    if style not in TERRAIN_PRESETS:
        return {"ok": False, "error": f"Unknown terrain style '{style}'. Choices: {sorted(TERRAIN_PRESETS)}"}
    preset = TERRAIN_PRESETS[style]
    cfg = {
        "resolution": int(resolution if resolution is not None else preset["resolution"]),
        "worldSize": float(world_size if world_size is not None else preset["worldSize"]),
        "maxHeight": float(max_height if max_height is not None else preset["maxHeight"]),
        "seed": int(seed),
        "heightmapPath": heightmap_path,
        "uvTiling": float(uv_tiling if uv_tiling is not None else preset["uvTiling"]),
        "castShadows": bool(cast_shadows),
    }

    if live:
        payload = {"cmd": "set_terrain", "name": name, "materialName": material, **cfg}
        if pos is not None:
            payload["position"] = pos
        return send_live_command(Path(ipc_dir) if ipc_dir else DEFAULT_IPC_DIR, payload)

    if not scene_path:
        return {"ok": False, "error": "Provide --scene or --live"}
    p, doc = _load_scene_doc(scene_path)
    entities: list[dict[str, Any]] = doc["entities"]
    idx = _find_entity_index(entities, None, name)
    if idx >= 0:
        ent = entities[idx]
        ent["terrain"] = cfg
        if pos is not None:
            ent.setdefault("transform", {"position": [0.0, 0.0, 0.0], "rotationDeg": [0.0, 0.0, 0.0], "rotationQuat": [1.0, 0.0, 0.0, 0.0], "scale": [1.0, 1.0, 1.0]})["position"] = pos
        ent.setdefault("meshRenderer", {
            "meshName": "OuterTerrain",
            "materialName": material,
            "castShadows": bool(cast_shadows),
            "visible": True,
            "albedoTint": [1.0, 1.0, 1.0, 1.0],
            "roughnessMul": 1.0,
            "metallicMul": 1.0,
            "emissiveMul": 1.0,
        })["materialName"] = material
    else:
        ent = {
            "id": _next_entity_id(entities),
            "name": name,
            "transform": {
                "position": pos if pos is not None else [0.0, 0.0, 0.0],
                "rotationDeg": [0.0, 0.0, 0.0],
                "rotationQuat": [1.0, 0.0, 0.0, 0.0],
                "scale": [1.0, 1.0, 1.0],
            },
            "meshRenderer": {
                "meshName": "OuterTerrain",
                "materialName": material,
                "castShadows": bool(cast_shadows),
                "visible": True,
                "albedoTint": [1.0, 1.0, 1.0, 1.0],
                "roughnessMul": 1.0,
                "metallicMul": 1.0,
                "emissiveMul": 1.0,
            },
            "terrain": cfg,
            "rigidBody": {
                "type": 0, "mass": 1.0, "friction": 0.85, "restitution": 0.05,
                "linearVelocity": [0.0, 0.0, 0.0], "angularVelocity": [0.0, 0.0, 0.0], "enabled": True,
            },
            "collider": {
                "type": 3, "halfExtents": [cfg["worldSize"] * 0.5, cfg["maxHeight"] * 0.5, cfg["worldSize"] * 0.5],
                "radius": 0.5, "height": 1.0, "offset": [0.0, 0.0, 0.0],
            },
        }
        entities.append(ent)
    atomic_write_json(p, doc)
    return {"ok": True, "path": str(p), "style": style, "entity": ent}


def op_world_foliage(
    scene_path: str | None = None,
    name: str = "FoliageField",
    mesh: str = "GrassTuft",
    material: str = "MediterraneanTerrain",
    density: float = 0.65,
    max_instances: int = 4000,
    radius: float = 45.0,
    min_scale: float = 0.75,
    max_scale: float = 1.35,
    wind_strength: float = 1.0,
    seed: int = 2026,
    align_to_slope: bool = True,
    cast_shadows: bool = True,
    pos: list[float] | None = None,
    live: bool = False,
    ipc_dir: str | None = None,
) -> dict[str, Any]:
    cfg = {
        "meshName": mesh,
        "materialName": material,
        "density": float(density),
        "maxInstances": int(max_instances),
        "radius": float(radius),
        "minScale": float(min_scale),
        "maxScale": float(max_scale),
        "windStrength": float(wind_strength),
        "seed": int(seed),
        "alignToSlope": bool(align_to_slope),
        "castShadows": bool(cast_shadows),
    }
    if live:
        payload = {"cmd": "scatter_foliage", "name": name, **cfg}
        if pos is not None:
            payload["position"] = pos
        return send_live_command(Path(ipc_dir) if ipc_dir else DEFAULT_IPC_DIR, payload)

    if not scene_path:
        return {"ok": False, "error": "Provide --scene or --live"}
    p, doc = _load_scene_doc(scene_path)
    entities: list[dict[str, Any]] = doc["entities"]
    idx = _find_entity_index(entities, None, name)
    if idx >= 0:
        ent = entities[idx]
        ent["foliage"] = cfg
        if pos is not None:
            ent.setdefault("transform", {"position": [0.0, 0.0, 0.0], "rotationDeg": [0.0, 0.0, 0.0], "rotationQuat": [1.0, 0.0, 0.0, 0.0], "scale": [1.0, 1.0, 1.0]})["position"] = pos
    else:
        ent = {
            "id": _next_entity_id(entities),
            "name": name,
            "transform": {
                "position": pos if pos is not None else [0.0, 0.0, 0.0],
                "rotationDeg": [0.0, 0.0, 0.0],
                "rotationQuat": [1.0, 0.0, 0.0, 0.0],
                "scale": [1.0, 1.0, 1.0],
            },
            "foliage": cfg,
        }
        entities.append(ent)
    atomic_write_json(p, doc)
    return {"ok": True, "path": str(p), "entity": ent}


def _rot_y_point(x: float, z: float, yaw_rad: float, ox: float, oz: float) -> tuple[float, float]:
    c, s = math.cos(yaw_rad), math.sin(yaw_rad)
    return ox + x * c + z * s, oz - x * s + z * c


def op_world_architecture(
    scene_path: str,
    style: str = "colonnade",
    origin: list[float] | None = None,
    count: int = 5,
    spacing: float = 4.6,
    yaw_deg: float = 0.0,
    material: str = "CarvedMarble",
    accent_material: str = "TravertineFlagstone",
    with_lights: bool = True,
    with_physics: bool = True,
    name_prefix: str | None = None,
) -> dict[str, Any]:
    if style not in ("colonnade", "hall", "lantern_alley", "obstacle_course"):
        return {"ok": False, "error": f"Unknown architecture style '{style}'. Choices: colonnade, hall, lantern_alley, obstacle_course"}
    p, doc = _load_scene_doc(scene_path)
    entities: list[dict[str, Any]] = doc["entities"]
    ox, oy, oz = origin if origin is not None else [0.0, 0.0, 0.0]
    yaw_rad = math.radians(yaw_deg)
    prefix = name_prefix or style.title().replace("_", "")
    created: list[dict[str, Any]] = []

    def add(ename: str, mesh: str, mat: str, lx: float, ly: float, lz: float,
            scale: list[float] | None = None, lrot_y: float = 0.0,
            static_col: bool = False, dynamic_mass: float = 0.0,
            col_half: list[float] | None = None, light: dict[str, Any] | None = None,
            cast_shadows: bool = True, emissive_mul: float = 1.0) -> dict[str, Any]:
        wx, wz = _rot_y_point(lx, lz, yaw_rad, ox, oz)
        rdeg = [0.0, yaw_deg + lrot_y, 0.0]
        ent: dict[str, Any] = {
            "id": _next_entity_id(entities),
            "name": ename,
            "transform": {
                "position": [round(wx, 4), round(oy + ly, 4), round(wz, 4)],
                "rotationDeg": rdeg,
                "rotationQuat": euler_deg_to_quat_wxyz(rdeg),
                "scale": scale if scale is not None else [1.0, 1.0, 1.0],
            },
            "meshRenderer": {
                "meshName": mesh,
                "materialName": mat,
                "castShadows": cast_shadows,
                "visible": True,
                "albedoTint": [1.0, 1.0, 1.0, 1.0],
                "roughnessMul": 1.0,
                "metallicMul": 1.0,
                "emissiveMul": emissive_mul,
            },
        }
        if with_physics and (static_col or dynamic_mass > 0.0):
            ent["rigidBody"] = {
                "type": 1 if dynamic_mass > 0.0 else 0,
                "mass": float(dynamic_mass if dynamic_mass > 0.0 else 1.0),
                "friction": 0.65,
                "restitution": 0.12,
                "linearVelocity": [0.0, 0.0, 0.0],
                "angularVelocity": [0.0, 0.0, 0.0],
                "enabled": True,
            }
            if col_half is not None:
                ent["collider"] = {
                    "type": 0, "halfExtents": col_half, "radius": 0.5, "height": 1.0, "offset": [0.0, 0.0, 0.0],
                }
        if light is not None:
            ent["light"] = light
        entities.append(ent)
        created.append(ent)
        return ent

    def add_light(ename: str, lx: float, ly: float, lz: float, color: list[float], intensity: float, rng: float) -> None:
        wx, wz = _rot_y_point(lx, lz, yaw_rad, ox, oz)
        ent = {
            "id": _next_entity_id(entities),
            "name": ename,
            "transform": {
                "position": [round(wx, 4), round(oy + ly, 4), round(wz, 4)],
                "rotationDeg": [0.0, 0.0, 0.0],
                "rotationQuat": [1.0, 0.0, 0.0, 0.0],
                "scale": [1.0, 1.0, 1.0],
            },
            "light": {
                "type": 1, "color": color, "intensity": intensity, "range": rng,
                "innerConeDeg": 20.0, "outerConeDeg": 35.0, "castShadows": False,
            },
        }
        entities.append(ent)
        created.append(ent)

    count = max(2, int(count))
    span = max(3.2, float(spacing))

    if style == "colonnade":
        half_len = (count - 1) * span * 0.5
        corridor_half_w = 4.2
        floor_len = (count - 1) * span + 3.0
        add(f"{prefix}_Plinth", "Cube", accent_material, 0.0, -0.25, 0.0,
            scale=[floor_len, 0.5, corridor_half_w * 2.0 + 3.0], static_col=True,
            col_half=[floor_len * 0.5, 0.25, corridor_half_w + 1.5])
        for side_idx, side in enumerate((-1.0, 1.0)):
            side_tag = "N" if side < 0 else "S"
            sz = side * corridor_half_w
            for i in range(count):
                cx = -half_len + i * span
                add(f"{prefix}_Col_{side_tag}_{i}", "FlutedColumn", material, cx, 0.0, sz,
                    static_col=True, col_half=[0.55, 3.5, 0.55])
                if i < count - 1:
                    bx = cx + span * 0.5
                    add(f"{prefix}_Beam_{side_tag}_{i}", "EntablatureBeam", accent_material, bx, 7.0, sz,
                        scale=[span / 4.6, 1.0, 1.0], static_col=True, col_half=[span * 0.5, 0.59, 0.72])
            if with_lights:
                add(f"{prefix}_Brazier_{side_tag}", "BronzeBrazier", "AgedBronze", 0.0, 0.0, side * (corridor_half_w - 1.8),
                    static_col=True, col_half=[0.5, 0.72, 0.5])
                add(f"{prefix}_Coals_{side_tag}", "BrazierCoals", "GlowingCoals", 0.0, 1.18, side * (corridor_half_w - 1.8),
                    cast_shadows=False, emissive_mul=1.5)
                add_light(f"{prefix}_Light_{side_tag}", 0.0, 2.05, side * (corridor_half_w - 1.8), [1.0, 0.52, 0.14], 40.0, 18.0)

    elif style == "hall":
        hw = 7.0
        hl = max(6.5, (count - 1) * span * 0.5 + 1.5)
        add(f"{prefix}_Floor", "Cube", accent_material, 0.0, -0.3, 0.0,
            scale=[hw * 2.0 + 2.4, 0.6, hl * 2.0 + 2.4], static_col=True,
            col_half=[hw + 1.2, 0.3, hl + 1.2])
        for side_idx, sx in enumerate((-hw, hw)):
            tag = "W" if sx < 0 else "E"
            for i in range(count):
                cz = -hl + 1.5 + i * ((hl * 2.0 - 3.0) / max(1, count - 1))
                add(f"{prefix}_Col_{tag}_{i}", "FlutedColumn", material, sx, 0.0, cz,
                    static_col=True, col_half=[0.55, 3.5, 0.55])
            add(f"{prefix}_Beam_{tag}", "EntablatureBeam", accent_material, sx, 7.0, 0.0,
                scale=[(hl * 2.0) / 4.6, 1.0, 1.0], lrot_y=90.0, static_col=True,
                col_half=[hl, 0.59, 0.72])
        add(f"{prefix}_Pediment_N", "TemplePediment", material, 0.0, 7.05, -hl + 0.6,
            scale=[(hw * 2.0 + 1.4) / 14.9, 1.0, 1.0])
        add(f"{prefix}_Pediment_S", "TemplePediment", material, 0.0, 7.05, hl - 0.6,
            scale=[(hw * 2.0 + 1.4) / 14.9, 1.0, 1.0])
        add(f"{prefix}_Altar", "AltarPedestal", material, 0.0, 0.0, 0.0,
            static_col=True, col_half=[1.3, 0.77, 1.3])
        if with_lights:
            add_light(f"{prefix}_SanctuaryGlow", 0.0, 4.2, 0.0, [1.0, 0.72, 0.38], 55.0, 24.0)
            for sx in (-hw + 1.8, hw - 1.8):
                for sz in (-hl + 2.5, hl - 2.5):
                    add_light(f"{prefix}_CornerLight_{int(sx)}_{int(sz)}", sx, 3.2, sz, [1.0, 0.54, 0.16], 28.0, 16.0)
        # Include AudioReverbZone for rich pavilion acoustics
        wx, wz = _rot_y_point(0.0, 0.0, yaw_rad, ox, oz)
        rev_ent = {
            "id": _next_entity_id(entities),
            "name": f"{prefix}_ReverbZone",
            "transform": {
                "position": [round(wx, 4), round(oy + 4.0, 4), round(wz, 4)],
                "rotationDeg": [0.0, yaw_deg, 0.0],
                "rotationQuat": euler_deg_to_quat_wxyz([0.0, yaw_deg, 0.0]),
                "scale": [1.0, 1.0, 1.0],
            },
            "audioReverbZone": {
                "halfExtents": [hw, 4.5, hl],
                "decayTime": 2.4,
                "wetMix": 0.42,
                "occlusion": 0.35,
            },
        }
        entities.append(rev_ent)
        created.append(rev_ent)

    elif style == "lantern_alley":
        pairs = max(4, count)
        half_len = (pairs - 1) * span * 0.5
        half_w = 3.2
        walk_len = (pairs - 1) * span + 4.0
        add(f"{prefix}_Walkway", "Cube", accent_material, 0.0, -0.15, 0.0,
            scale=[half_w * 2.0 + 2.0, 0.3, walk_len], static_col=True,
            col_half=[half_w + 1.0, 0.15, walk_len * 0.5])
        palette = [[1.0, 0.56, 0.18], [1.0, 0.42, 0.14], [0.95, 0.68, 0.28], [0.42, 0.80, 1.0]]
        for i in range(pairs):
            lz = -half_len + i * span
            for side_idx, sx in enumerate((-half_w, half_w)):
                tag = "L" if sx < 0 else "R"
                add(f"{prefix}_Post_{tag}_{i}", "StonePillarPost", material, sx, 0.0, lz,
                    static_col=True, col_half=[0.35, 0.68, 0.35])
                add(f"{prefix}_Orb_{tag}_{i}", "Sphere", "OrbEmissive", sx, 1.62, lz,
                    scale=[0.46, 0.46, 0.46], cast_shadows=False, emissive_mul=2.2)
                if with_lights:
                    col = palette[(i + side_idx) % len(palette)]
                    add_light(f"{prefix}_Light_{tag}_{i}", sx, 1.9, lz, col, 26.0, 15.0)

    elif style == "obstacle_course":
        # Ground lane + stepped platforms + archways + dynamic physics crate stacks + finish beacon
        lane_len = max(24.0, count * 6.0)
        add(f"{prefix}_Runway", "Cube", accent_material, 0.0, -0.25, -lane_len * 0.5 + 3.0,
            scale=[8.0, 0.5, lane_len], static_col=True, col_half=[4.0, 0.25, lane_len * 0.5])
        for i in range(count):
            pz = -2.0 - i * 5.2
            py = 0.25 + (i % 3) * 0.55
            add(f"{prefix}_Platform_{i}", "Cube", material, ((i % 2) * 2 - 1) * 1.4, py * 0.5, pz,
                scale=[3.2, py, 2.6], static_col=True, col_half=[1.6, py * 0.5, 1.3])
            if i % 2 == 1:
                add(f"{prefix}_Arch_{i}", "StoneArchway", material, 0.0, 0.0, pz - 2.4,
                    static_col=False)
            # Dynamic crate stack to knock through in Play mode
            for k in range(2):
                add(f"{prefix}_Crate_{i}_{k}", "WoodenCrate", "CedarWood",
                    ((i % 2) * -2 + 1) * 2.1, 0.45 + k * 0.90, pz - 1.2,
                    dynamic_mass=8.0, col_half=[0.45, 0.45, 0.45])
        end_z = -2.0 - count * 5.2
        add(f"{prefix}_FinishAltar", "AltarPedestal", "GildedBronze", 0.0, 0.0, end_z,
            static_col=True, col_half=[1.3, 0.77, 1.3])
        add(f"{prefix}_FinishOrb", "Sphere", "SunCoreEmissive", 0.0, 2.4, end_z,
            scale=[0.85, 0.85, 0.85], cast_shadows=False, emissive_mul=2.0)
        if with_lights:
            add_light(f"{prefix}_FinishLight", 0.0, 3.0, end_z, [1.0, 0.80, 0.36], 48.0, 20.0)

    atomic_write_json(p, doc)
    return {"ok": True, "path": str(p), "style": style, "createdCount": len(created), "totalEntities": len(entities)}


def op_prefab_validate(path_str: str) -> dict[str, Any]:
    """Offline prefab validation: structure, hierarchy, transforms, script refs."""
    path = Path(path_str)
    if not path.is_absolute(): path = (ENGINE_DIR / path).resolve()
    errors=[]; warnings=[]
    try: doc=read_json_file(path)
    except Exception as e: return {"ok":False,"path":str(path),"errors":[str(e)],"warnings":[]}
    if not isinstance(doc,dict): errors.append("root must be a JSON object"); doc={}
    if doc.get("type") not in (None,"prefab"): warnings.append(f"type is {doc.get('type')!r}, expected 'prefab'")
    entities=doc.get("entities")
    if not isinstance(entities,list) or not entities:
        errors.append("entities must be a non-empty list"); entities=[]
    ids={}; names={}
    for i,e in enumerate(entities):
        if not isinstance(e,dict): errors.append(f"entities[{i}] must be an object"); continue
        eid=e.get("id"); name=e.get("name")
        if not isinstance(eid,int): errors.append(f"entities[{i}] id must be an integer")
        elif eid in ids: errors.append(f"duplicate entity id {eid}")
        else: ids[eid]=e
        if not isinstance(name,str) or not name.strip(): errors.append(f"entities[{i}] name must be non-empty")
        elif name in names: warnings.append(f"duplicate entity name {name!r}")
        else: names[name]=e
        t=e.get("transform") or {}
        for k in ("position","rotationDeg","scale"):
            v=t.get(k)
            if v is not None and (not isinstance(v,list) or len(v)!=3 or any(not isinstance(x,(int,float)) or not math.isfinite(x) for x in v)):
                errors.append(f"{name or i} transform.{k} must be 3 finite numbers")
        sc=t.get("scale")
        if isinstance(sc,list) and any(x==0 for x in sc if isinstance(x,(int,float))): errors.append(f"{name or i} has zero scale")
        sp=(e.get("script") or {}).get("scriptPath")
        if sp:
            cand=Path(sp); cand=cand if cand.is_absolute() else ENGINE_DIR/cand
            if not cand.exists(): errors.append(f"{name or i} script not found: {sp}")
    root=doc.get("rootId")
    if root is not None and root not in ids: errors.append(f"rootId {root} not found in entities")
    if doc.get("rootName") and doc["rootName"] not in names: warnings.append(f"rootName {doc['rootName']!r} not found")
    for e in entities:
        if not isinstance(e,dict): continue
        parent=e.get("parent")
        if parent is not None and parent not in ids: errors.append(f"{e.get('name')} parent {parent} not found")
        # cycle check
        seen=set(); cur=e
        while isinstance(cur,dict) and cur.get("parent") is not None:
            pid=cur["parent"]
            if pid in seen: errors.append(f"parent cycle involving {e.get('name')}"); break
            seen.add(pid); cur=ids.get(pid)
    counts={"entities":len(entities),"lights":sum(1 for e in entities if isinstance(e,dict) and e.get("light")),"meshRenderers":sum(1 for e in entities if isinstance(e,dict) and e.get("meshRenderer")),"scripts":sum(1 for e in entities if isinstance(e,dict) and e.get("script"))}
    if counts["lights"]>32: warnings.append(f"{counts['lights']} lights in one prefab is expensive to spawn repeatedly")
    return {"ok":not errors,"path":str(path),"rootId":root,"rootName":doc.get("rootName"),"counts":counts,"errors":errors,"warnings":warnings}


def op_prefab_list(directory: str | None = None) -> dict[str, Any]:
    target = Path(directory) if directory else PREFABS_DIR
    if not target.is_absolute():
        target = ENGINE_DIR / target
    if not target.exists():
        return {"ok": True, "dir": str(target), "count": 0, "prefabs": []}
    items: list[dict[str, Any]] = []
    for p in sorted(target.glob("*.json")):
        if not p.name.endswith(".prefab.json"):
            try:
                probe = read_json_file(p)
                if not (isinstance(probe, dict) and probe.get("type") == "prefab"):
                    continue
            except Exception:
                continue
        entry: dict[str, Any] = {
            "name": p.name,
            "path": p.relative_to(ENGINE_DIR).as_posix() if p.is_relative_to(ENGINE_DIR) else str(p),
            "sizeKB": round(p.stat().st_size / 1024, 2),
        }
        try:
            doc = read_json_file(p)
            entry["entityCount"] = len(doc.get("entities", []))
            entry["prefabName"] = doc.get("name", p.stem)
        except Exception as exc:
            entry["parseError"] = str(exc)
        items.append(entry)
    return {"ok": True, "dir": str(target), "count": len(items), "prefabs": items}


def op_prefab_save(
    out_path: str,
    entity_ref: str | int,
    scene_path: str | None = None,
    live: bool = False,
    ipc_dir: str | None = None,
) -> dict[str, Any]:
    target = resolve_engine_path(out_path, PREFABS_DIR)
    if not target.name.endswith(".prefab.json") and target.suffix != ".json":
        target = target.with_name(target.name + ".prefab.json")
    target.parent.mkdir(parents=True, exist_ok=True)

    if live:
        payload: dict[str, Any] = {"cmd": "save_prefab", "path": str(target)}
        if isinstance(entity_ref, int) or (isinstance(entity_ref, str) and entity_ref.isdigit()):
            payload["id"] = int(entity_ref)
        else:
            payload["name"] = str(entity_ref)
        return send_live_command(Path(ipc_dir) if ipc_dir else DEFAULT_IPC_DIR, payload)

    if not scene_path:
        return {"ok": False, "error": "Provide --scene or --live"}
    _, doc = _load_scene_doc(scene_path)
    entities: list[dict[str, Any]] = doc["entities"]
    eid = int(entity_ref) if (isinstance(entity_ref, int) or str(entity_ref).isdigit()) else None
    ename = None if eid is not None else str(entity_ref)
    root_idx = _find_entity_index(entities, eid, ename)
    if root_idx < 0:
        return {"ok": False, "error": f"Entity '{entity_ref}' not found in {scene_path}"}

    root_id = int(entities[root_idx]["id"])
    selected_ids = {root_id}
    changed = True
    while changed:
        changed = False
        for e in entities:
            cid = int(e.get("id", 0))
            if cid not in selected_ids and int(e.get("parent", 0) or 0) in selected_ids:
                selected_ids.add(cid)
                changed = True

    remap: dict[int, int] = {}
    subset: list[dict[str, Any]] = []
    # Root first with local id 1
    ordered = [entities[root_idx]] + [e for e in entities if int(e.get("id", 0)) in selected_ids and int(e.get("id", 0)) != root_id]
    for new_id, e in enumerate(ordered, start=1):
        remap[int(e["id"])] = new_id
    for e in ordered:
        copy_e = json.loads(json.dumps(e))
        old_id = int(copy_e["id"])
        copy_e["id"] = remap[old_id]
        if old_id == root_id:
            copy_e.pop("parent", None)
        elif "parent" in copy_e and int(copy_e["parent"]) in remap:
            copy_e["parent"] = remap[int(copy_e["parent"])]
        subset.append(copy_e)

    prefab_doc = {
        "version": 1,
        "engine": "Helios Engine",
        "type": "prefab",
        "name": entities[root_idx].get("name", target.stem),
        "rootId": 1,
        "entities": subset,
    }
    atomic_write_json(target, prefab_doc)
    return {"ok": True, "path": str(target), "entityCount": len(subset), "name": prefab_doc["name"]}


def op_prefab_spawn(
    prefab_path: str,
    scene_path: str | None = None,
    pos: list[float] | None = None,
    rot_deg: list[float] | None = None,
    scale: list[float] | None = None,
    name_override: str | None = None,
    live: bool = False,
    ipc_dir: str | None = None,
) -> dict[str, Any]:
    p_file = resolve_engine_path(prefab_path, PREFABS_DIR)
    if live:
        payload: dict[str, Any] = {"cmd": "spawn_prefab", "path": str(p_file)}
        if pos is not None:
            payload["position"] = pos
        if rot_deg is not None:
            payload["rotationDeg"] = rot_deg
        if scale is not None:
            payload["scale"] = scale
        if name_override:
            payload["name"] = name_override
        return send_live_command(Path(ipc_dir) if ipc_dir else DEFAULT_IPC_DIR, payload)

    if not scene_path:
        return {"ok": False, "error": "Provide --scene or --live"}
    if not p_file.exists():
        return {"ok": False, "error": f"Prefab file not found: {p_file}"}
    prefab_doc = read_json_file(p_file)
    p_ents = prefab_doc.get("entities", [])
    if not p_ents:
        return {"ok": False, "error": f"Prefab has no entities: {p_file}"}

    sc_file, doc = _load_scene_doc(scene_path)
    entities: list[dict[str, Any]] = doc["entities"]
    base_id = _next_entity_id(entities)
    root_local_id = int(prefab_doc.get("rootId", p_ents[0].get("id", 1)))
    remap: dict[int, int] = {}
    for idx, e in enumerate(p_ents):
        remap[int(e.get("id", idx + 1))] = base_id + idx

    rel_prefab = p_file.relative_to(ENGINE_DIR).as_posix() if p_file.is_relative_to(ENGINE_DIR) else str(p_file)
    spawned_ids: list[int] = []
    for idx, e in enumerate(p_ents):
        clone = json.loads(json.dumps(e))
        old_id = int(clone.get("id", idx + 1))
        clone["id"] = remap[old_id]
        if "parent" in clone and int(clone["parent"]) in remap:
            clone["parent"] = remap[int(clone["parent"])]
        else:
            clone.pop("parent", None)
        if old_id == root_local_id:
            if name_override:
                clone["name"] = name_override
            tf = clone.setdefault("transform", {
                "position": [0.0, 0.0, 0.0],
                "rotationDeg": [0.0, 0.0, 0.0],
                "rotationQuat": [1.0, 0.0, 0.0, 0.0],
                "scale": [1.0, 1.0, 1.0],
            })
            if pos is not None:
                tf["position"] = pos
            if rot_deg is not None:
                tf["rotationDeg"] = rot_deg
                tf["rotationQuat"] = euler_deg_to_quat_wxyz(rot_deg)
            if scale is not None:
                tf["scale"] = scale
            clone["prefabSource"] = rel_prefab
        entities.append(clone)
        spawned_ids.append(clone["id"])

    atomic_write_json(sc_file, doc)
    return {"ok": True, "scenePath": str(sc_file), "prefabPath": str(p_file), "spawnedIds": spawned_ids, "rootId": remap.get(root_local_id, spawned_ids[0])}


def op_playtest_audit(
    config: str = "Release",
    scene: str | None = None,
    demo: bool = False,
    valley: bool = False,
    frames: int = 45,
    res: str = "1280x720",
    screenshot: str | None = None,
    live: bool = False,
    ipc_dir: str | None = None,
) -> dict[str, Any]:
    if live:
        return send_live_command(Path(ipc_dir) if ipc_dir else DEFAULT_IPC_DIR, {"cmd": "playtest_audit"}, timeout=30.0)

    with tempfile.NamedTemporaryFile(prefix="helios_playtest_", suffix=".json", mode="w", encoding="utf-8", delete=False) as tf:
        batch_path = Path(tf.name)
        json.dump([
            {"cmd": "step_frames", "count": max(1, int(frames))},
            {"cmd": "playtest_audit"},
        ], tf)
    try:
        cap = op_capture(
            config=config,
            scene=scene,
            demo=demo,
            valley=valley,
            screenshot=screenshot,
            frames=max(frames + 5, 30),
            res=res,
            play=True,
            batch_commands=str(batch_path),
            timeout=180,
        )
    finally:
        try:
            batch_path.unlink(missing_ok=True)
        except OSError:
            pass

    rep = cap.get("report") if isinstance(cap.get("report"), dict) else {}
    audit_data: dict[str, Any] = {}
    for br in rep.get("batchResults", []) if isinstance(rep.get("batchResults"), list) else []:
        if isinstance(br, dict) and br.get("cmd") == "playtest_audit":
            d = br.get("data")
            if isinstance(d, str):
                try:
                    audit_data = json.loads(d)
                except Exception:
                    audit_data = {"raw": d}
            elif isinstance(d, dict):
                audit_data = d
            break

    passed = bool(audit_data.get("passed", cap.get("ok", False)))
    return {
        "ok": bool(cap.get("ok")) and passed,
        "passed": passed,
        "issues": audit_data.get("issues", []),
        "audit": audit_data,
        "avgFps": rep.get("avgFps"),
        "gpuMs": rep.get("gpuMs"),
        "vramUsedMB": rep.get("vramUsedMB"),
        "validationErrors": rep.get("validationErrors", 0),
        "screenshotPath": cap.get("screenshotPath"),
    }


def op_export_game(
    scene: str,
    out_dir: str,
    title: str = "Helios Game",
    config: str = "Release",
    width: int = 1600,
    height: int = 900,
    fullscreen: bool = False,
    vsync: bool = False,
    voxel: bool = False,
    world_config: str | None = None,
    skip_build: bool = False,
) -> dict[str, Any]:
    ps1 = SCRIPTS_PS_DIR / "export_game.ps1"
    if not ps1.exists():
        return {"ok": False, "error": f"export_game.ps1 not found at {ps1}"}
    cmd = [
        "powershell", "-NoProfile", "-ExecutionPolicy", "Bypass",
        "-File", str(ps1),
        "-Scene", scene,
        "-OutDir", out_dir,
        "-Title", title,
        "-Config", config,
        "-Width", str(width),
        "-Height", str(height),
        "-Json",
    ]
    if fullscreen:
        cmd.append("-Fullscreen")
    if vsync:
        cmd.append("-Vsync")
    if voxel:
        cmd.append("-Voxel")
    if world_config:
        cmd.extend(["-WorldConfig", world_config])
    if skip_build:
        cmd.append("-SkipBuild")

    res = run_proc(cmd, cwd=ENGINE_DIR, timeout=600)
    out_text = (res.stdout or "").strip()
    parsed: dict[str, Any] | None = None
    if out_text:
        try:
            parsed = json.loads(out_text)
        except json.JSONDecodeError:
            idx = out_text.find("{")
            if idx >= 0:
                try:
                    parsed = json.loads(out_text[idx:])
                except json.JSONDecodeError:
                    parsed = None
    if parsed is not None:
        return parsed
    return {
        "ok": res.returncode == 0,
        "exitCode": res.returncode,
        "stdout": out_text[-2000:],
        "stderr": (res.stderr or "")[-2000:],
    }


# ---------------------------------------------------------------------------
# Render Capture & Launch Operations
# ---------------------------------------------------------------------------
def op_capture(
    config: str = "Release",
    scene: str | None = None,
    demo: bool = False,
    valley: bool = False,
    voxel: bool = False,
    world_config: str | None = None,
    screenshot: str | None = None,
    frames: int = 90,
    res: str = "1920x1080",
    camera: str | None = None,
    time_of_day: float | None = None,
    play: bool = False,
    no_ui: bool = False,
    validation: bool = False,
    batch_commands: str | None = None,
    json_report: str | None = None,
    timeout: int = 180,
) -> dict[str, Any]:
    exe = exe_path(config)
    if not exe.exists():
        return {"ok": False, "error": f"Executable not found: {exe}. Run build first."}

    temp_report = False
    if json_report:
        rep_path = resolve_engine_path(json_report)
    else:
        fd, name = tempfile.mkstemp(prefix="helios_report_", suffix=".json")
        os.close(fd)
        rep_path = Path(name)
        temp_report = True

    cmd = [str(exe), "--frames", str(frames), "--res", res, "--json-report", str(rep_path)]
    if scene:
        cmd.extend(["--scene", str(resolve_engine_path(scene, SCENES_DIR))])
    elif voxel:
        cmd.append("--voxel")
    elif valley:
        cmd.append("--valley")
    elif demo:
        cmd.append("--demo")
    if world_config:
        cmd.extend(["--world-config", str(resolve_engine_path(world_config, ASSETS_DIR / "world"))])
    if screenshot:
        shot_path = resolve_engine_path(screenshot)
        shot_path.parent.mkdir(parents=True, exist_ok=True)
        cmd.extend(["--screenshot", str(shot_path)])
    if camera:
        cmd.extend(["--camera", camera])
    if time_of_day is not None:
        cmd.extend(["--time-of-day", str(time_of_day)])
    if play:
        cmd.append("--play")
    if no_ui:
        cmd.append("--no-ui")
    if validation:
        cmd.append("--validation")
    if batch_commands:
        cmd.extend(["--batch-commands", str(resolve_engine_path(batch_commands))])

    try:
        proc = run_proc(cmd, cwd=ENGINE_DIR, timeout=timeout)
        parsed_report: Any = None
        if rep_path.exists() and rep_path.stat().st_size > 0:
            try:
                parsed_report = read_json_file(rep_path)
            except Exception as exc:
                parsed_report = {"parseError": str(exc)}
        out: dict[str, Any] = {
            "ok": proc.returncode == 0,
            "exitCode": proc.returncode,
            "command": cmd,
            "report": parsed_report,
        }
        if screenshot:
            shot = resolve_engine_path(screenshot)
            out["screenshotExists"] = shot.exists()
            out["screenshotPath"] = str(shot)
        if proc.returncode != 0 or parsed_report is None:
            out["stdoutTail"] = (proc.stdout or "")[-2000:]
            out["stderrTail"] = (proc.stderr or "")[-2000:]
        return out
    finally:
        if temp_report:
            try:
                rep_path.unlink(missing_ok=True)
            except OSError:
                pass


def op_launch_editor(
    config: str = "Release",
    scene: str | None = None,
    demo: bool = False,
    valley: bool = False,
    voxel: bool = False,
    world_config: str | None = None,
    res: str = "1600x900",
    ipc_dir: str | None = None,
    wait_sec: float = 15.0,
) -> dict[str, Any]:
    exe = exe_path(config)
    if not exe.exists():
        return {"ok": False, "error": f"Executable not found: {exe}. Run build first."}
    ipc_path = Path(ipc_dir) if ipc_dir else DEFAULT_IPC_DIR
    if not ipc_path.is_absolute():
        ipc_path = (ENGINE_DIR / ipc_path).resolve()
    ipc_path.mkdir(parents=True, exist_ok=True)

    # Clear stale state.json so we detect the new instance cleanly
    state_file = ipc_path / "state.json"
    prev_mtime = state_file.stat().st_mtime_ns if state_file.exists() else 0

    cmd = [str(exe), "--res", res, "--agent-ipc", str(ipc_path)]
    if scene:
        cmd.extend(["--scene", str(resolve_engine_path(scene, SCENES_DIR))])
    elif voxel:
        cmd.append("--voxel")
    elif valley:
        cmd.append("--valley")
    elif demo:
        cmd.append("--demo")
    if world_config:
        cmd.extend(["--world-config", str(resolve_engine_path(world_config, ASSETS_DIR / "world"))])

    creationflags = 0
    if os.name == "nt":
        DETACHED_PROCESS = 0x00000008
        CREATE_NEW_PROCESS_GROUP = 0x00000200
        creationflags = DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP

    proc = subprocess.Popen(
        cmd,
        cwd=str(ENGINE_DIR),
        stdin=subprocess.DEVNULL,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
        creationflags=creationflags,
        close_fds=True,
    )

    deadline = time.monotonic() + wait_sec
    while time.monotonic() < deadline:
        if proc.poll() is not None:
            return {"ok": False, "pid": proc.pid, "exitCode": proc.returncode, "error": "Editor exited before writing state.json"}
        if state_file.exists():
            try:
                if state_file.stat().st_mtime_ns > prev_mtime:
                    st = read_json_file(state_file)
                    if isinstance(st, dict) and st.get("running", True) is not False:
                        return {"ok": True, "pid": proc.pid, "ipcDir": str(ipc_path), "state": st}
            except (json.JSONDecodeError, OSError, UnicodeDecodeError, ValueError):
                pass
        time.sleep(0.1)

    return {
        "ok": True,
        "pid": proc.pid,
        "ipcDir": str(ipc_path),
        "warning": f"Launched PID {proc.pid}, but fresh state.json was not seen within {wait_sec:.1f}s",
    }


# ---------------------------------------------------------------------------
# CLI Argument Parser & Dispatch
# ---------------------------------------------------------------------------
def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(prog="helios_cli", description="Helios Engine JSON-first CLI for AI agents.")
    p.add_argument("--pretty", action="store_true", help="Pretty-print JSON output")
    p.add_argument("--config", default="Release", choices=["Release", "Debug", "RelWithDebInfo"])
    sub = p.add_subparsers(dest="command", required=True)

    # doctor / status / build / validate / assets
    pd = sub.add_parser("doctor", help="Check toolchain, GPU, disk budget, and live IPC")
    pd.add_argument("--ipc-dir", default=None)

    ps = sub.add_parser("status", help="Engine binary, shaders, assets, disk, and live IPC")
    ps.add_argument("--ipc-dir", default=None)

    pb = sub.add_parser("build", help="Build Helios Engine via scripts/build.ps1")
    pb.add_argument("--shaders-only", action="store_true")
    pb.add_argument("--clean", action="store_true")
    pb.add_argument("--reconfigure", action="store_true")
    pb.add_argument("--jobs", type=int, default=0)

    pv = sub.add_parser("validate", help="Run shader validation, Vulkan validation pass, and optional scene check")
    pv.add_argument("--scene", default=None)
    pv.add_argument("--demo", action="store_true")
    pv.add_argument("--valley", action="store_true")
    pv.add_argument("--voxel", action="store_true")
    pv.add_argument("--world-config", default=None)
    pv.add_argument("--frames", type=int, default=20)
    pv.add_argument("--skip-shaders", action="store_true")
    pv.add_argument("--skip-vulkan", action="store_true")

    pa = sub.add_parser("assets", help="List live meshes, materials, textures, and audio clips")
    pa.add_argument("--category", choices=["meshes", "materials", "textures", "audioClips"], default=None)
    pa.add_argument("--filter", default=None)

    pm = sub.add_parser("model", help="Validate GLB/glTF models offline before import")
    m_sub = pm.add_subparsers(dest="model_cmd", required=True)
    p_mv = m_sub.add_parser("validate", help="Offline GLB/glTF check: structure, triangles, bounds, budgets")
    p_mv.add_argument("path"); p_mv.add_argument("--max-triangles", type=int, default=1000000)

    # scene
    psc = sub.add_parser("scene", help="Inspect, create, validate, and edit scene JSON files")
    sc_sub = psc.add_subparsers(dest="scene_cmd", required=True)

    p_sl = sc_sub.add_parser("list")
    p_sl.add_argument("--dir", default=None)

    p_si = sc_sub.add_parser("info")
    p_si.add_argument("path")
    p_si.add_argument("--full", action="store_true")

    p_scr = sc_sub.add_parser("create")
    p_scr.add_argument("path")
    p_scr.add_argument("--template", choices=["blank", "demo"], default="blank")
    p_scr.add_argument("--time-of-day", type=float, default=None)
    p_scr.add_argument("--overwrite", action="store_true")

    p_sval = sc_sub.add_parser("validate")
    p_sval.add_argument("path")

    p_slint = sc_sub.add_parser("lint", help="Offline structural scene validation (no compiled binary required)")
    p_slint.add_argument("path")
    p_saud = sc_sub.add_parser("audit", help="Offline health + performance-budget audit (no binary/GPU)")
    p_saud.add_argument("path")
    p_saud.add_argument("--max-entities", type=int, default=10000)
    p_saud.add_argument("--max-lights", type=int, default=512)
    p_saud.add_argument("--max-shadow-lights", type=int, default=64)
    p_saud.add_argument("--max-draw-calls", type=int, default=2000)

    p_sed = sc_sub.add_parser("export-demo")
    p_sed.add_argument("path")

    p_seb = sc_sub.add_parser("export-blank")
    p_seb.add_argument("path")

    p_sad = sc_sub.add_parser("add-entity")
    p_sad.add_argument("path")
    p_sad.add_argument("--name", required=True)
    p_sad.add_argument("--mesh", default=None)
    p_sad.add_argument("--material", default=None)
    p_sad.add_argument("--pos", default=None, help="x,y,z")
    p_sad.add_argument("--rot", default=None, help="rx,ry,rz in degrees")
    p_sad.add_argument("--scale", default=None, help="sx,sy,sz")
    p_sad.add_argument("--parent", default=None)
    p_sad.add_argument("--tag", default=None)
    p_sad.add_argument("--tint", default=None, help="r,g,b,a")
    p_sad.add_argument("--roughness-mul", type=float, default=None)
    p_sad.add_argument("--metallic-mul", type=float, default=None)
    p_sad.add_argument("--emissive-mul", type=float, default=None)
    p_sad.add_argument("--no-shadows", action="store_true")
    p_sad.add_argument("--hidden", action="store_true")
    p_sad.add_argument("--light-json", default=None)
    p_sad.add_argument("--rb-json", default=None)
    p_sad.add_argument("--collider-json", default=None)
    p_sad.add_argument("--audio-json", default=None)
    p_sad.add_argument("--script", default=None)
    p_sad.add_argument("--script-disabled", action="store_true", help="Attach --script in disabled state")
    p_sad.add_argument("--camera-json", default=None)
    p_sad.add_argument("--player-json", default=None)

    p_sup = sc_sub.add_parser("update-entity")
    p_sup.add_argument("path")
    p_sup.add_argument("--id", type=int, default=None)
    p_sup.add_argument("--name", default=None)
    p_sup.add_argument("--new-name", default=None)
    p_sup.add_argument("--pos", default=None)
    p_sup.add_argument("--rot", default=None)
    p_sup.add_argument("--scale", default=None)
    p_sup.add_argument("--mesh", default=None)
    p_sup.add_argument("--material", default=None)
    p_sup.add_argument("--visible", default=None)
    p_sup.add_argument("--cast-shadows", default=None)
    p_sup.add_argument("--json", dest="patch_json", default=None)

    p_sdel = sc_sub.add_parser("delete-entity")
    p_sdel.add_argument("path")
    p_sdel.add_argument("--id", type=int, default=None)
    p_sdel.add_argument("--name", default=None)
    p_sdel.add_argument("--recursive", action="store_true")

    p_sss = sc_sub.add_parser("set-settings")
    p_sss.add_argument("path")
    p_sss.add_argument("--key", default=None)
    p_sss.add_argument("--value", default=None)
    p_sss.add_argument("--json", dest="settings_json", default=None)

    # script
    pscr = sub.add_parser("script", help="List, create, and attach Luau scripts")
    scr_sub = pscr.add_subparsers(dest="script_cmd", required=True)

    p_scl = scr_sub.add_parser("list")
    p_scl.add_argument("--dir", default=None)

    p_scc = scr_sub.add_parser("create")
    p_scc.add_argument("path")
    p_scc.add_argument("--template", choices=sorted(SCRIPT_TEMPLATES), default="blank")
    src_group = p_scc.add_mutually_exclusive_group()
    src_group.add_argument("--content", default=None, help="Custom Luau source (overrides --template)")
    src_group.add_argument("--content-file", default=None, help="Read custom Luau source from a file")
    p_scc.add_argument("--overwrite", action="store_true")

    p_sca = scr_sub.add_parser("attach")
    p_sca.add_argument("scene")
    p_sca.add_argument("--entity", required=True, help="Entity ID or name")
    p_sca.add_argument("--script", required=True)
    p_sca.add_argument("--disabled", action="store_true")

    # capture
    pcap = sub.add_parser("capture", help="Render frames, capture PNG, and return JSON telemetry report")
    pcap.add_argument("--scene", default=None)
    pcap.add_argument("--demo", action="store_true")
    pcap.add_argument("--valley", action="store_true")
    pcap.add_argument("--voxel", action="store_true")
    pcap.add_argument("--world-config", default=None)
    pcap.add_argument("--screenshot", default=None)
    pcap.add_argument("--frames", type=int, default=90)
    pcap.add_argument("--res", default="1920x1080")
    pcap.add_argument("--camera", default=None, help="x,y,z,yawDeg,pitchDeg")
    pcap.add_argument("--time-of-day", type=float, default=None)
    pcap.add_argument("--play", action="store_true")
    pcap.add_argument("--no-ui", action="store_true")
    pcap.add_argument("--validation", action="store_true")
    pcap.add_argument("--batch-commands", default=None)
    pcap.add_argument("--json-report", default=None)
    pcap.add_argument("--timeout", type=int, default=180)

    # launch
    pln = sub.add_parser("launch", help="Launch interactive Helios Editor detached with live IPC")
    pln.add_argument("--scene", default=None)
    pln.add_argument("--demo", action="store_true")
    pln.add_argument("--valley", action="store_true")
    pln.add_argument("--voxel", action="store_true")
    pln.add_argument("--world-config", default=None)
    pln.add_argument("--res", default="1600x900")
    pln.add_argument("--ipc-dir", default=None)
    pln.add_argument("--wait-sec", type=float, default=15.0)

    # live IPC
    plv = sub.add_parser("live", help="Control a running Helios Editor via file-mailbox IPC")
    plv.add_argument("--ipc-dir", default=None)
    plv.add_argument("--timeout", type=float, default=15.0)
    lv_sub = plv.add_subparsers(dest="live_cmd", required=True)

    p_ls = lv_sub.add_parser("state")
    p_ls.add_argument("--query", action="store_true", help="Also send get_state command")

    p_le = lv_sub.add_parser("exec")
    p_le.add_argument("payload", help="JSON object string or @path/to/cmd.json")

    p_lsp = lv_sub.add_parser("spawn")
    p_lsp.add_argument("--name", required=True)
    p_lsp.add_argument("--mesh", default="Cube")
    p_lsp.add_argument("--material", default="Travertine")
    p_lsp.add_argument("--pos", default=None)
    p_lsp.add_argument("--rot", default=None)
    p_lsp.add_argument("--scale", default=None)
    p_lsp.add_argument("--parent", default=None)
    p_lsp.add_argument("--light-json", default=None)
    p_lsp.add_argument("--rb-json", default=None)
    p_lsp.add_argument("--collider-json", default=None)
    p_lsp.add_argument("--audio-json", default=None)
    p_lsp.add_argument("--script", default=None)

    p_lm = lv_sub.add_parser("modify")
    p_lm.add_argument("--id", type=int, default=None)
    p_lm.add_argument("--name", default=None)
    p_lm.add_argument("--pos", default=None)
    p_lm.add_argument("--rot", default=None)
    p_lm.add_argument("--scale", default=None)
    p_lm.add_argument("--mesh", default=None)
    p_lm.add_argument("--material", default=None)
    p_lm.add_argument("--visible", default=None)
    p_lm.add_argument("--json", dest="patch_json", default=None)

    p_ld = lv_sub.add_parser("delete")
    p_ld.add_argument("--id", type=int, default=None)
    p_ld.add_argument("--name", default=None)

    p_lc = lv_sub.add_parser("camera")
    p_lc.add_argument("--pos", default=None)
    p_lc.add_argument("--yaw", type=float, default=None)
    p_lc.add_argument("--pitch", type=float, default=None)

    p_lst = lv_sub.add_parser("setting")
    p_lst.add_argument("--key", default=None)
    p_lst.add_argument("--value", default=None)
    p_lst.add_argument("--json", dest="settings_json", default=None)

    for simple in ("play", "pause", "stop", "quit", "undo", "redo", "new-blank", "load-demo", "reload-shaders", "reload-scripts"):
        lv_sub.add_parser(simple)

    p_lsv = lv_sub.add_parser("save")
    p_lsv.add_argument("path")

    p_lld = lv_sub.add_parser("load")
    p_lld.add_argument("path")

    p_lshot = lv_sub.add_parser("screenshot")
    p_lshot.add_argument("path")

    p_llg = lv_sub.add_parser("logs")
    p_llg.add_argument("--limit", type=int, default=50)

    p_lsel = lv_sub.add_parser("select")
    p_lsel.add_argument("--id", type=int, default=None)
    p_lsel.add_argument("--name", default=None)

    p_lsh = lv_sub.add_parser("launch-sphere")
    p_lsh.add_argument("--speed", type=float, default=18.0)
    p_lsh.add_argument("--radius", type=float, default=0.35)

    # world builder (v3.0)
    pw = sub.add_parser("world", help="AI world-building generators (terrain, foliage, architecture, voxel open world)")
    w_sub = pw.add_subparsers(dest="world_cmd", required=True)

    pwv = w_sub.add_parser("voxel", help="Validate/preview a customizable open-world voxel config")
    pwv.add_argument("--world-config", default=None, help="World config JSON (default assets/world/default_open_world.json)")
    pwv.add_argument("--center-chunk", default=None, help="Center chunk as x,z for the streaming preview")

    pwt = w_sub.add_parser("terrain")
    pwt.add_argument("--scene", default=None)
    pwt.add_argument("--name", default="Terrain")
    pwt.add_argument("--size", type=float, default=None)
    pwt.add_argument("--max-height", type=float, default=None)
    pwt.add_argument("--resolution", type=int, default=None)
    pwt.add_argument("--seed", type=int, default=1337)
    pwt.add_argument("--style", choices=sorted(TERRAIN_PRESETS), default="rolling")
    pwt.add_argument("--material", default="MediterraneanTerrain")
    pwt.add_argument("--uv-tiling", type=float, default=None)
    pwt.add_argument("--pos", default=None)
    pwt.add_argument("--heightmap", default="")
    pwt.add_argument("--no-shadows", action="store_true")
    pwt.add_argument("--live", action="store_true")
    pwt.add_argument("--ipc-dir", default=None)

    pwf = w_sub.add_parser("foliage")
    pwf.add_argument("--scene", default=None)
    pwf.add_argument("--name", default="FoliageField")
    pwf.add_argument("--mesh", default="GrassTuft")
    pwf.add_argument("--material", default="MediterraneanTerrain")
    pwf.add_argument("--density", type=float, default=0.65)
    pwf.add_argument("--max-instances", type=int, default=4000)
    pwf.add_argument("--radius", type=float, default=45.0)
    pwf.add_argument("--min-scale", type=float, default=0.75)
    pwf.add_argument("--max-scale", type=float, default=1.35)
    pwf.add_argument("--wind-strength", type=float, default=1.0)
    pwf.add_argument("--seed", type=int, default=2026)
    pwf.add_argument("--no-align-slope", action="store_true")
    pwf.add_argument("--no-shadows", action="store_true")
    pwf.add_argument("--pos", default=None)
    pwf.add_argument("--live", action="store_true")
    pwf.add_argument("--ipc-dir", default=None)

    pwa = w_sub.add_parser("architecture")
    pwa.add_argument("--scene", required=True)
    pwa.add_argument("--style", choices=["colonnade", "hall", "lantern_alley", "obstacle_course"], default="colonnade")
    pwa.add_argument("--origin", default=None, help="x,y,z")
    pwa.add_argument("--count", type=int, default=5)
    pwa.add_argument("--spacing", type=float, default=4.6)
    pwa.add_argument("--yaw", type=float, default=0.0)
    pwa.add_argument("--material", default="CarvedMarble")
    pwa.add_argument("--accent-material", default="TravertineFlagstone")
    pwa.add_argument("--no-lights", action="store_true")
    pwa.add_argument("--no-physics", action="store_true")
    pwa.add_argument("--name-prefix", default=None)

    # prefabs (v3.0)
    ppf = sub.add_parser("prefab", help="List, save, and spawn reusable entity prefabs")
    pf_sub = ppf.add_subparsers(dest="prefab_cmd", required=True)

    ppfl = pf_sub.add_parser("list")
    ppfl.add_argument("--dir", default=None)

    ppfv = pf_sub.add_parser("validate", help="Offline prefab validation (no binary/GPU)")
    ppfv.add_argument("path")

    ppfs = pf_sub.add_parser("save")
    ppfs.add_argument("path")
    ppfs.add_argument("--entity", required=True, help="Entity ID or name")
    ppfs.add_argument("--scene", default=None)
    ppfs.add_argument("--live", action="store_true")
    ppfs.add_argument("--ipc-dir", default=None)

    ppfsp = pf_sub.add_parser("spawn")
    ppfsp.add_argument("path")
    ppfsp.add_argument("--scene", default=None)
    ppfsp.add_argument("--pos", default=None)
    ppfsp.add_argument("--rot", default=None)
    ppfsp.add_argument("--scale", default=None)
    ppfsp.add_argument("--name", default=None)
    ppfsp.add_argument("--live", action="store_true")
    ppfsp.add_argument("--ipc-dir", default=None)

    # playtest (v3.0)
    ppt = sub.add_parser("playtest", help="Run Play-mode physics + playtest_audit and return {passed, issues[]}")
    ppt.add_argument("--scene", default=None)
    ppt.add_argument("--demo", action="store_true")
    ppt.add_argument("--valley", action="store_true")
    ppt.add_argument("--frames", type=int, default=45)
    ppt.add_argument("--res", default="1280x720")
    ppt.add_argument("--screenshot", default=None)
    ppt.add_argument("--live", action="store_true")
    ppt.add_argument("--ipc-dir", default=None)

    # export-game (v3.0)
    pex = sub.add_parser("export-game", help="Package standalone game bundle via scripts/export_game.ps1")
    pex.add_argument("--scene", required=True)
    pex.add_argument("--out-dir", required=True)
    pex.add_argument("--title", default="Helios Game")
    pex.add_argument("--width", type=int, default=1600)
    pex.add_argument("--height", type=int, default=900)
    pex.add_argument("--fullscreen", action="store_true")
    pex.add_argument("--vsync", action="store_true")
    pex.add_argument("--voxel", action="store_true")
    pex.add_argument("--world-config", default=None)
    pex.add_argument("--skip-build", action="store_true")

    return p


def _json_opt(raw: str | None) -> Any:
    return _strict_json_loads(raw) if raw is not None else None


def dispatch(args: argparse.Namespace) -> dict[str, Any]:
    cmd = args.command
    if cmd == "doctor":
        return op_doctor(config=args.config, ipc_dir=args.ipc_dir)
    if cmd == "status":
        return op_status(config=args.config, ipc_dir=args.ipc_dir)
    if cmd == "build":
        return op_build(
            config=args.config,
            shaders_only=args.shaders_only,
            clean=args.clean,
            reconfigure=args.reconfigure,
            jobs=args.jobs,
        )
    if cmd == "validate":
        return op_validate(
            config=args.config,
            scene=args.scene,
            demo=args.demo,
            valley=args.valley,
            voxel=args.voxel,
            world_config=args.world_config,
            frames=args.frames,
            skip_shaders=args.skip_shaders,
            skip_vulkan=args.skip_vulkan,
        )
    if cmd == "assets":
        return op_assets(config=args.config, category=args.category, name_filter=args.filter)

    if cmd == "model":
        return op_model_validate(args.path, max_triangles=args.max_triangles)
    if cmd == "scene":
        sc = args.scene_cmd
        if sc == "list":
            return op_scene_list(args.dir)
        if sc == "info":
            return op_scene_info(args.path, full=args.full)
        if sc == "create":
            return op_scene_create(args.path, template=args.template, time_of_day=args.time_of_day, overwrite=args.overwrite, config=args.config)
        if sc == "validate":
            return op_scene_validate(args.path, config=args.config)
        if sc == "lint":
            return op_scene_lint(args.path)
        if sc == "audit":
            return op_scene_audit(args.path, max_entities=args.max_entities, max_lights=args.max_lights,
                                  max_shadow_lights=args.max_shadow_lights, max_draw_calls=args.max_draw_calls)
        if sc == "export-demo":
            return op_scene_export("demo", args.path, config=args.config)
        if sc == "export-blank":
            return op_scene_export("blank", args.path, config=args.config)
        if sc == "add-entity":
            return op_scene_add_entity(
                args.path,
                name=args.name,
                mesh=args.mesh,
                material=args.material,
                pos=parse_vec(args.pos, 3) if args.pos else None,
                rot_deg=parse_vec(args.rot, 3) if args.rot else None,
                scale=parse_vec(args.scale, 3) if args.scale else None,
                parent=args.parent,
                tag=args.tag,
                tint=parse_vec(args.tint, 4) if args.tint else None,
                roughness_mul=args.roughness_mul,
                metallic_mul=args.metallic_mul,
                emissive_mul=args.emissive_mul,
                cast_shadows=not args.no_shadows,
                visible=not args.hidden,
                light=_json_opt(args.light_json),
                rigid_body=_json_opt(args.rb_json),
                collider=_json_opt(args.collider_json),
                audio_source=_json_opt(args.audio_json),
                script=args.script,
                script_enabled=not args.script_disabled,
                camera=_json_opt(args.camera_json),
                player_controller=_json_opt(args.player_json),
            )
        if sc == "update-entity":
            return op_scene_update_entity(
                args.path,
                entity_id=args.id,
                name=args.name,
                new_name=args.new_name,
                pos=parse_vec(args.pos, 3) if args.pos else None,
                rot_deg=parse_vec(args.rot, 3) if args.rot else None,
                scale=parse_vec(args.scale, 3) if args.scale else None,
                mesh=args.mesh,
                material=args.material,
                visible=parse_bool_str(args.visible) if args.visible is not None else None,
                cast_shadows=parse_bool_str(args.cast_shadows) if args.cast_shadows is not None else None,
                patch=_json_opt(args.patch_json),
            )
        if sc == "delete-entity":
            return op_scene_delete_entity(args.path, entity_id=args.id, name=args.name, recursive=args.recursive)
        if sc == "set-settings":
            updates: dict[str, Any] = {}
            if args.settings_json:
                updates.update(_strict_json_loads(args.settings_json))
            if args.key is not None:
                if args.value is None:
                    raise ValueError("--value is required when using --key")
                updates[args.key] = parse_typed_value(args.value, args.key)
            if not updates:
                raise ValueError("Provide --key/--value or --json")
            return op_scene_set_settings(args.path, updates)

    if cmd == "script":
        sc = args.script_cmd
        if sc == "list":
            return op_script_list(args.dir)
        if sc == "create":
            content = args.content
            if args.content_file:
                content = Path(args.content_file).read_text(encoding="utf-8")
            return op_script_create(args.path, template=args.template, content=content, overwrite=args.overwrite)
        if sc == "attach":
            eid = int(args.entity) if args.entity.isdigit() else None
            ename = None if eid is not None else args.entity
            return op_script_attach(args.scene, args.script, entity_id=eid, name=ename, enabled=not args.disabled)

    if cmd == "capture":
        return op_capture(
            config=args.config,
            scene=args.scene,
            demo=args.demo,
            valley=args.valley,
            voxel=args.voxel,
            world_config=args.world_config,
            screenshot=args.screenshot,
            frames=args.frames,
            res=args.res,
            camera=args.camera,
            time_of_day=args.time_of_day,
            play=args.play,
            no_ui=args.no_ui,
            validation=args.validation,
            batch_commands=args.batch_commands,
            json_report=args.json_report,
            timeout=args.timeout,
        )

    if cmd == "launch":
        return op_launch_editor(
            config=args.config,
            scene=args.scene,
            demo=args.demo,
            valley=args.valley,
            voxel=args.voxel,
            world_config=args.world_config,
            res=args.res,
            ipc_dir=args.ipc_dir,
            wait_sec=args.wait_sec,
        )

    if cmd == "world":
        wc = args.world_cmd
        if wc == "voxel":
            return op_world_voxel(
                config_path=args.world_config,
                center_chunk=parse_vec(args.center_chunk, 2) if args.center_chunk else None,
            )
        if wc == "terrain":
            return op_world_terrain(
                scene_path=args.scene,
                name=args.name,
                world_size=args.size,
                max_height=args.max_height,
                resolution=args.resolution,
                seed=args.seed,
                style=args.style,
                material=args.material,
                uv_tiling=args.uv_tiling,
                pos=parse_vec(args.pos, 3) if args.pos else None,
                heightmap_path=args.heightmap,
                cast_shadows=not args.no_shadows,
                live=args.live,
                ipc_dir=args.ipc_dir,
            )
        if wc == "foliage":
            return op_world_foliage(
                scene_path=args.scene,
                name=args.name,
                mesh=args.mesh,
                material=args.material,
                density=args.density,
                max_instances=args.max_instances,
                radius=args.radius,
                min_scale=args.min_scale,
                max_scale=args.max_scale,
                wind_strength=args.wind_strength,
                seed=args.seed,
                align_to_slope=not args.no_align_slope,
                cast_shadows=not args.no_shadows,
                pos=parse_vec(args.pos, 3) if args.pos else None,
                live=args.live,
                ipc_dir=args.ipc_dir,
            )
        if wc == "architecture":
            return op_world_architecture(
                scene_path=args.scene,
                style=args.style,
                origin=parse_vec(args.origin, 3) if args.origin else None,
                count=args.count,
                spacing=args.spacing,
                yaw_deg=args.yaw,
                material=args.material,
                accent_material=args.accent_material,
                with_lights=not args.no_lights,
                with_physics=not args.no_physics,
                name_prefix=args.name_prefix,
            )

    if cmd == "prefab":
        pc = args.prefab_cmd
        if pc == "list":
            return op_prefab_list(args.dir)
        if pc == "validate":
            return op_prefab_validate(args.path)
        if pc == "save":
            eref: str | int = int(args.entity) if args.entity.isdigit() else args.entity
            return op_prefab_save(args.path, eref, scene_path=args.scene, live=args.live, ipc_dir=args.ipc_dir)
        if pc == "spawn":
            return op_prefab_spawn(
                args.path,
                scene_path=args.scene,
                pos=parse_vec(args.pos, 3) if args.pos else None,
                rot_deg=parse_vec(args.rot, 3) if args.rot else None,
                scale=parse_vec(args.scale, 3) if args.scale else None,
                name_override=args.name,
                live=args.live,
                ipc_dir=args.ipc_dir,
            )

    if cmd == "playtest":
        return op_playtest_audit(
            config=args.config,
            scene=args.scene,
            demo=args.demo,
            valley=args.valley,
            frames=args.frames,
            res=args.res,
            screenshot=args.screenshot,
            live=args.live,
            ipc_dir=args.ipc_dir,
        )

    if cmd == "export-game":
        return op_export_game(
            scene=args.scene,
            out_dir=args.out_dir,
            title=args.title,
            config=args.config,
            width=args.width,
            height=args.height,
            fullscreen=args.fullscreen,
            vsync=args.vsync,
            voxel=args.voxel,
            world_config=args.world_config,
            skip_build=args.skip_build,
        )

    if cmd == "live":
        ipc_path = Path(args.ipc_dir) if args.ipc_dir else DEFAULT_IPC_DIR
        if not ipc_path.is_absolute():
            ipc_path = (ENGINE_DIR / ipc_path).resolve()
        lc = args.live_cmd
        t = args.timeout

        if lc == "state":
            if args.query:
                return send_live_command(ipc_path, {"cmd": "get_state"}, timeout=t)
            return read_live_state(ipc_path)
        if lc == "exec":
            raw = args.payload
            if raw.startswith("@"):
                payload = read_json_file(Path(raw[1:]))
            else:
                payload = _strict_json_loads(raw)
            if not isinstance(payload, dict):
                raise ValueError("live exec payload must be a JSON object")
            return send_live_command(ipc_path, payload, timeout=t)
        if lc == "spawn":
            payload: dict[str, Any] = {
                "cmd": "spawn_entity",
                "name": args.name,
                "meshName": args.mesh,
                "materialName": args.material,
            }
            if args.pos:
                payload["position"] = parse_vec(args.pos, 3)
            if args.rot:
                payload["rotationDeg"] = parse_vec(args.rot, 3)
            if args.scale:
                payload["scale"] = parse_vec(args.scale, 3)
            if args.parent is not None:
                payload["parent"] = int(args.parent) if args.parent.isdigit() else args.parent
            if args.light_json:
                payload["light"] = _strict_json_loads(args.light_json)
            if args.rb_json:
                payload["rigidBody"] = _strict_json_loads(args.rb_json)
            if args.collider_json:
                payload["collider"] = _strict_json_loads(args.collider_json)
            if args.audio_json:
                payload["audioSource"] = _strict_json_loads(args.audio_json)
            if args.script:
                payload["script"] = {"scriptPath": args.script, "enabled": True}
            return send_live_command(ipc_path, payload, timeout=t)
        if lc == "modify":
            payload = {"cmd": "modify_entity"}
            if args.id is not None:
                payload["id"] = args.id
            if args.name is not None:
                payload["name"] = args.name
            if args.pos:
                payload["position"] = parse_vec(args.pos, 3)
            if args.rot:
                payload["rotationDeg"] = parse_vec(args.rot, 3)
            if args.scale:
                payload["scale"] = parse_vec(args.scale, 3)
            if args.mesh:
                payload["meshName"] = args.mesh
            if args.material:
                payload["materialName"] = args.material
            if args.visible is not None:
                payload["visible"] = parse_bool_str(args.visible)
            if args.patch_json:
                payload.update(_strict_json_loads(args.patch_json))
            return send_live_command(ipc_path, payload, timeout=t)
        if lc == "delete":
            payload = {"cmd": "delete_entity"}
            if args.id is not None:
                payload["id"] = args.id
            if args.name is not None:
                payload["name"] = args.name
            return send_live_command(ipc_path, payload, timeout=t)
        if lc == "camera":
            payload = {"cmd": "set_camera"}
            if args.pos:
                payload["pos"] = parse_vec(args.pos, 3)
            if args.yaw is not None:
                payload["yawDeg"] = args.yaw
            if args.pitch is not None:
                payload["pitchDeg"] = args.pitch
            return send_live_command(ipc_path, payload, timeout=t)
        if lc == "setting":
            payload = {"cmd": "set_setting"}
            if args.settings_json:
                payload["settings"] = _strict_json_loads(args.settings_json)
            if args.key is not None:
                if args.value is None:
                    raise ValueError("--value required with --key")
                payload["key"] = args.key
                payload["value"] = parse_typed_value(args.value, args.key)
            return send_live_command(ipc_path, payload, timeout=t)
        if lc in ("play", "pause", "stop", "quit", "undo", "redo"):
            return send_live_command(ipc_path, {"cmd": lc}, timeout=t)
        if lc in ("new-blank", "load-demo", "reload-shaders", "reload-scripts"):
            return send_live_command(ipc_path, {"cmd": lc.replace("-", "_")}, timeout=t)
        if lc == "save":
            return send_live_command(ipc_path, {"cmd": "save_scene", "path": str(resolve_engine_path(args.path, SCENES_DIR))}, timeout=t)
        if lc == "load":
            return send_live_command(ipc_path, {"cmd": "load_scene", "path": str(resolve_engine_path(args.path, SCENES_DIR))}, timeout=t)
        if lc == "screenshot":
            shot = resolve_engine_path(args.path)
            shot.parent.mkdir(parents=True, exist_ok=True)
            return send_live_command(ipc_path, {"cmd": "screenshot", "path": str(shot)}, timeout=t)
        if lc == "logs":
            return send_live_command(ipc_path, {"cmd": "get_logs", "limit": args.limit}, timeout=t)
        if lc == "select":
            payload = {"cmd": "select_entity"}
            if args.id is not None:
                payload["id"] = args.id
            if args.name is not None:
                payload["name"] = args.name
            return send_live_command(ipc_path, payload, timeout=t)
        if lc == "launch-sphere":
            return send_live_command(ipc_path, {"cmd": "launch_sphere", "speed": args.speed, "radius": args.radius}, timeout=t)

    raise ValueError(f"Unhandled command: {cmd}")


def _hoist_global_flags(argv: list[str]) -> list[str]:
    """Allow --pretty/--config before or after the subcommand."""
    globals_: list[str] = []
    rest: list[str] = []
    i = 0
    while i < len(argv):
        tok = argv[i]
        if tok == "--pretty":
            globals_.append(tok)
        elif tok == "--config" and i + 1 < len(argv):
            globals_.extend([tok, argv[i + 1]])
            i += 1
        elif tok.startswith("--config="):
            globals_.append(tok)
        else:
            rest.append(tok)
        i += 1
    return globals_ + rest


def main(argv: list[str] | None = None) -> int:
    parser = build_parser()
    try:
        raw_argv = list(sys.argv[1:] if argv is None else argv)
        args = parser.parse_args(_hoist_global_flags(raw_argv))
        result = dispatch(args)
        ok = bool(result.get("ok", True))
        if args.command == "live" and args.live_cmd == "state" and not args.query:
            ok = True
        indent = 2 if args.pretty else None
        sys.stdout.write(json.dumps(result, indent=indent) + "\n")
        return 0 if ok else 1
    except Exception as exc:
        sys.stdout.write(json.dumps({"ok": False, "error": str(exc)}) + "\n")
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
