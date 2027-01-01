#!/usr/bin/env python3
"""
Helios Engine — Zero-dependency MCP stdio server (JSON-RPC 2.0).

Supports MCP protocol versions 2024-11-05 and 2025-03-26 using only the
Python 3 standard library. All diagnostics go strictly to stderr; stdout
carries only newline-delimited JSON-RPC 2.0 messages.
"""

from __future__ import annotations

import json
import sys
import traceback
from pathlib import Path
from typing import Any, Callable

# Ensure sibling helios_cli.py is importable regardless of cwd
_TOOLS_DIR = Path(__file__).resolve().parent
if str(_TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(_TOOLS_DIR))

import helios_cli as cli  # noqa: E402

SERVER_NAME = "helios-engine"
SERVER_VERSION = "1.2.0"
SUPPORTED_PROTOCOLS = ("2025-03-26", "2024-11-05")


def _log(msg: str) -> None:
    sys.stderr.write(f"[helios-mcp] {msg}\n")
    sys.stderr.flush()


def _send(obj: dict[str, Any]) -> None:
    sys.stdout.write(json.dumps(obj, separators=(",", ":")) + "\n")
    sys.stdout.flush()


def _tool_result(data: Any, is_error: bool = False) -> dict[str, Any]:
    return {
        "content": [{"type": "text", "text": json.dumps(data, indent=2)}],
        "isError": is_error,
    }


def _vec_schema(n: int, desc: str) -> dict[str, Any]:
    return {
        "type": "array",
        "items": {"type": "number"},
        "minItems": n,
        "maxItems": n,
        "description": desc,
    }


TOOLS: list[tuple[dict[str, Any], Callable[[dict[str, Any]], dict[str, Any]]]] = [
    (
        {
            "name": "helios_doctor",
            "description": "Diagnose Helios Engine toolchain (Python, MSVC, CMake, Ninja, Vulkan SDK, glslc, spirv-val), GPU capabilities, 50 GB disk budget, and live editor IPC status.",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "config": {"type": "string", "enum": ["Release", "Debug", "RelWithDebInfo"], "default": "Release"},
                    "ipcDir": {"type": "string", "description": "Optional override IPC mailbox directory."},
                },
            },
        },
        lambda a: cli.op_doctor(config=a.get("config", "Release"), ipc_dir=a.get("ipcDir")),
    ),
    (
        {
            "name": "helios_status",
            "description": "Return concise status of the compiled Helios Engine binary, shader counts, scene/script assets, disk usage, and live editor IPC state.",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "config": {"type": "string", "enum": ["Release", "Debug", "RelWithDebInfo"], "default": "Release"},
                    "ipcDir": {"type": "string"},
                },
            },
        },
        lambda a: cli.op_status(config=a.get("config", "Release"), ipc_dir=a.get("ipcDir")),
    ),
    (
        {
            "name": "helios_build",
            "description": "Build Helios Engine (or shaders only) via engine/scripts/build.ps1 and return parsed compiler/shader errors and warnings.",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "config": {"type": "string", "enum": ["Release", "Debug", "RelWithDebInfo"], "default": "Release"},
                    "shadersOnly": {"type": "boolean", "default": False},
                    "clean": {"type": "boolean", "default": False},
                    "reconfigure": {"type": "boolean", "default": False},
                    "jobs": {"type": "integer", "default": 0},
                },
            },
        },
        lambda a: cli.op_build(
            config=a.get("config", "Release"),
            shaders_only=bool(a.get("shadersOnly", False)),
            clean=bool(a.get("clean", False)),
            reconfigure=bool(a.get("reconfigure", False)),
            jobs=int(a.get("jobs", 0) or 0),
        ),
    ),
    (
        {
            "name": "helios_validate",
            "description": "Validate GLSL shaders (glslc + spirv-val Vulkan 1.3), run a short Vulkan validation-layer pass on the GPU, and optionally validate a scene JSON file.",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "config": {"type": "string", "enum": ["Release", "Debug", "RelWithDebInfo"], "default": "Release"},
                    "scene": {"type": "string", "description": "Optional scene JSON path to validate."},
                    "demo": {"type": "boolean", "default": False},
                    "valley": {"type": "boolean", "default": False},
                    "voxel": {"type": "boolean", "default": False},
                    "worldConfig": {"type": "string", "description": "Optional voxel world config JSON path."},
                    "frames": {"type": "integer", "default": 20},
                    "skipShaders": {"type": "boolean", "default": False},
                    "skipVulkan": {"type": "boolean", "default": False},
                },
            },
        },
        lambda a: cli.op_validate(
            config=a.get("config", "Release"),
            scene=a.get("scene"),
            demo=bool(a.get("demo", False)),
            valley=bool(a.get("valley", False)),
            voxel=bool(a.get("voxel", False)),
            world_config=a.get("worldConfig"),
            frames=int(a.get("frames", 20) or 20),
            skip_shaders=bool(a.get("skipShaders", False)),
            skip_vulkan=bool(a.get("skipVulkan", False)),
        ),
    ),
    (
        {
            "name": "helios_assets_list",
            "description": "List available built-in procedural meshes, PBR materials, textures, and synthesized audio clips from the live Helios Engine binary.",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "category": {"type": "string", "enum": ["meshes", "materials", "textures", "audioClips"]},
                    "filter": {"type": "string", "description": "Optional case-insensitive substring filter."},
                    "config": {"type": "string", "enum": ["Release", "Debug", "RelWithDebInfo"], "default": "Release"},
                },
            },
        },
        lambda a: cli.op_assets(
            config=a.get("config", "Release"),
            category=a.get("category"),
            name_filter=a.get("filter"),
        ),
    ),
    (
        {
            "name": "helios_scene_list",
            "description": "List scene JSON files under engine/assets/scenes (or a custom directory) with entity counts and time-of-day.",
            "inputSchema": {
                "type": "object",
                "properties": {"dir": {"type": "string"}},
            },
        },
        lambda a: cli.op_scene_list(directory=a.get("dir")),
    ),
    (
        {
            "name": "helios_scene_info",
            "description": "Inspect a Helios scene JSON file (renderSettings and entity summary, or full component data).",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "path": {"type": "string", "description": "Scene path (relative to engine/assets/scenes or engine/ or absolute)."},
                    "full": {"type": "boolean", "default": False},
                },
                "required": ["path"],
            },
        },
        lambda a: cli.op_scene_info(a["path"], full=bool(a.get("full", False))),
    ),
    (
        {
            "name": "helios_scene_create",
            "description": "Create a new Helios scene JSON from the 'blank' starter grid or the 'demo' Temple Courtyard showcase.",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "path": {"type": "string"},
                    "template": {"type": "string", "enum": ["blank", "demo"], "default": "blank"},
                    "timeOfDay": {"type": "number", "description": "Optional hour 0..24."},
                    "overwrite": {"type": "boolean", "default": False},
                    "config": {"type": "string", "enum": ["Release", "Debug", "RelWithDebInfo"], "default": "Release"},
                },
                "required": ["path"],
            },
        },
        lambda a: cli.op_scene_create(
            a["path"],
            template=a.get("template", "blank"),
            time_of_day=a.get("timeOfDay"),
            overwrite=bool(a.get("overwrite", False)),
            config=a.get("config", "Release"),
        ),
    ),
    (
        {
            "name": "helios_scene_validate",
            "description": "Validate a Helios scene JSON headlessly (checks missing meshes/materials/scripts, invalid parents, duplicate IDs, NaN/Inf transforms, non-positive scales).",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "path": {"type": "string"},
                    "config": {"type": "string", "enum": ["Release", "Debug", "RelWithDebInfo"], "default": "Release"},
                },
                "required": ["path"],
            },
        },
        lambda a: cli.op_scene_validate(a["path"], config=a.get("config", "Release")),
    ),
    (
        {
            "name": "helios_scene_lint",
            "description": "Offline structural scene lint (no compiled binary or GPU required): checks JSON shape, IDs, parents/cycles, transforms, components, scripts, and RenderSettings.",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "path": {"type": "string", "description": "Scene JSON path."},
                },
                "required": ["path"],
            },
        },
        lambda a: cli.op_scene_lint(a["path"]),
    ),
    (
        {
            "name": "helios_scene_add_entity",
            "description": "Add a new entity (with optional meshRenderer, light, rigidBody, collider, audioSource, script, camera, playerController) to a scene JSON atomically.",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "path": {"type": "string"},
                    "name": {"type": "string"},
                    "mesh": {"type": "string"},
                    "material": {"type": "string"},
                    "position": _vec_schema(3, "[x, y, z] meters, Y-up right-handed."),
                    "rotationDeg": _vec_schema(3, "[rx, ry, rz] degrees."),
                    "scale": _vec_schema(3, "[sx, sy, sz] positive scale."),
                    "parent": {"description": "Optional parent entity ID (int) or name (string)."},
                    "tag": {"type": "string"},
                    "albedoTint": _vec_schema(4, "[r, g, b, a]."),
                    "roughnessMul": {"type": "number"},
                    "metallicMul": {"type": "number"},
                    "emissiveMul": {"type": "number"},
                    "castShadows": {"type": "boolean", "default": True},
                    "visible": {"type": "boolean", "default": True},
                    "light": {"type": "object"},
                    "rigidBody": {"type": "object"},
                    "collider": {"type": "object"},
                    "audioSource": {"type": "object"},
                    "script": {"type": "string"},
                    "scriptEnabled": {"type": "boolean", "default": True},
                    "camera": {"type": "object"},
                    "playerController": {"type": "object"},
                },
                "required": ["path", "name"],
            },
        },
        lambda a: cli.op_scene_add_entity(
            a["path"],
            name=a["name"],
            mesh=a.get("mesh"),
            material=a.get("material"),
            pos=a.get("position"),
            rot_deg=a.get("rotationDeg"),
            scale=a.get("scale"),
            parent=a.get("parent"),
            tag=a.get("tag"),
            tint=a.get("albedoTint"),
            roughness_mul=a.get("roughnessMul"),
            metallic_mul=a.get("metallicMul"),
            emissive_mul=a.get("emissiveMul"),
            cast_shadows=bool(a.get("castShadows", True)),
            visible=bool(a.get("visible", True)),
            light=a.get("light"),
            rigid_body=a.get("rigidBody"),
            collider=a.get("collider"),
            audio_source=a.get("audioSource"),
            script=a.get("script"),
            script_enabled=bool(a.get("scriptEnabled", True)),
            camera=a.get("camera"),
            player_controller=a.get("playerController"),
        ),
    ),
    (
        {
            "name": "helios_scene_update_entity",
            "description": "Update an existing entity in a scene JSON by id or name (transform, mesh/material, visibility, castShadows, or arbitrary component patch).",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "path": {"type": "string"},
                    "id": {"type": "integer"},
                    "name": {"type": "string"},
                    "newName": {"type": "string"},
                    "position": _vec_schema(3, "[x, y, z] meters."),
                    "rotationDeg": _vec_schema(3, "[rx, ry, rz] degrees."),
                    "scale": _vec_schema(3, "[sx, sy, sz]."),
                    "mesh": {"type": "string"},
                    "material": {"type": "string"},
                    "visible": {"type": "boolean"},
                    "castShadows": {"type": "boolean"},
                    "patch": {"type": "object", "description": "Optional dict of component updates merged into the entity."},
                },
                "required": ["path"],
            },
        },
        lambda a: cli.op_scene_update_entity(
            a["path"],
            entity_id=a.get("id"),
            name=a.get("name"),
            new_name=a.get("newName"),
            pos=a.get("position"),
            rot_deg=a.get("rotationDeg"),
            scale=a.get("scale"),
            mesh=a.get("mesh"),
            material=a.get("material"),
            visible=a.get("visible"),
            cast_shadows=a.get("castShadows"),
            patch=a.get("patch"),
        ),
    ),
    (
        {
            "name": "helios_scene_delete_entity",
            "description": "Delete an entity from a scene JSON by id or name (optionally cascading to children).",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "path": {"type": "string"},
                    "id": {"type": "integer"},
                    "name": {"type": "string"},
                    "recursive": {"type": "boolean", "default": False},
                },
                "required": ["path"],
            },
        },
        lambda a: cli.op_scene_delete_entity(
            a["path"],
            entity_id=a.get("id"),
            name=a.get("name"),
            recursive=bool(a.get("recursive", False)),
        ),
    ),
    (
        {
            "name": "helios_scene_set_settings",
            "description": "Update one or more RenderSettings fields in a scene JSON (e.g. timeOfDay, sunIntensity, fogDensity, tonemapMode, bloomIntensity, skyTint).",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "path": {"type": "string"},
                    "settings": {"type": "object", "description": "Map of RenderSettings key -> value."},
                },
                "required": ["path", "settings"],
            },
        },
        lambda a: cli.op_scene_set_settings(a["path"], a["settings"]),
    ),
    (
        {
            "name": "helios_script_list",
            "description": "List Luau scripts in engine/assets/scripts (or custom dir) with detected callbacks.",
            "inputSchema": {
                "type": "object",
                "properties": {"dir": {"type": "string"}},
            },
        },
        lambda a: cli.op_script_list(directory=a.get("dir")),
    ),
    (
        {
            "name": "helios_script_create",
            "description": "Create a Luau script using a verified engine.* template (bob, spin, flicker, daycycle, blank) or custom source code.",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "path": {"type": "string"},
                    "template": {"type": "string", "enum": sorted(cli.SCRIPT_TEMPLATES), "default": "blank"},
                    "content": {"type": "string", "description": "Optional custom Luau source (overrides template)."},
                    "overwrite": {"type": "boolean", "default": False},
                },
                "required": ["path"],
            },
        },
        lambda a: cli.op_script_create(
            a["path"],
            template=a.get("template", "blank"),
            content=a.get("content"),
            overwrite=bool(a.get("overwrite", False)),
        ),
    ),
    (
        {
            "name": "helios_script_attach",
            "description": "Attach a Luau script to an entity in a scene JSON by id or name (creates or replaces its script component).",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "scene": {"type": "string", "description": "Scene JSON path."},
                    "entity": {
                        "anyOf": [{"type": "integer"}, {"type": "string"}],
                        "description": "Entity ID (int) or name (string).",
                    },
                    "script": {"type": "string", "description": "Script path, e.g. assets/scripts/my_script.luau."},
                    "enabled": {"type": "boolean", "default": True},
                },
                "required": ["scene", "entity", "script"],
            },
        },
        lambda a: cli.op_script_attach(
            a["scene"],
            a["script"],
            entity_id=(
                int(a["entity"])
                if isinstance(a["entity"], int)
                or (isinstance(a["entity"], str) and a["entity"].isdigit())
                else None
            ),
            name=(
                a["entity"]
                if isinstance(a["entity"], str) and not a["entity"].isdigit()
                else None
            ),
            enabled=bool(a.get("enabled", True)),
        ),
    ),
    (
        {
            "name": "helios_render_capture",
            "description": "Render frames on the GPU, optionally capture a PNG screenshot and execute --batch-commands, and return the parsed JSON telemetry report (FPS, GPU ms, VRAM, draw calls, logs).",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "scene": {"type": "string"},
                    "demo": {"type": "boolean", "default": False},
                    "valley": {"type": "boolean", "default": False},
                    "voxel": {"type": "boolean", "default": False},
                    "worldConfig": {"type": "string", "description": "Optional voxel world config JSON path."},
                    "screenshot": {"type": "string"},
                    "frames": {"type": "integer", "default": 90},
                    "res": {"type": "string", "default": "1920x1080"},
                    "camera": {"type": "string", "description": "x,y,z,yawDeg,pitchDeg"},
                    "timeOfDay": {"type": "number"},
                    "play": {"type": "boolean", "default": False},
                    "noUi": {"type": "boolean", "default": False},
                    "validation": {"type": "boolean", "default": False},
                    "batchCommands": {"type": "string", "description": "Optional path to JSON array of agent commands."},
                    "jsonReport": {"type": "string"},
                    "config": {"type": "string", "enum": ["Release", "Debug", "RelWithDebInfo"], "default": "Release"},
                },
            },
        },
        lambda a: cli.op_capture(
            config=a.get("config", "Release"),
            scene=a.get("scene"),
            demo=bool(a.get("demo", False)),
            valley=bool(a.get("valley", False)),
            voxel=bool(a.get("voxel", False)),
            world_config=a.get("worldConfig"),
            screenshot=a.get("screenshot"),
            frames=int(a.get("frames", 90) or 90),
            res=a.get("res", "1920x1080"),
            camera=a.get("camera"),
            time_of_day=a.get("timeOfDay"),
            play=bool(a.get("play", False)),
            no_ui=bool(a.get("noUi", False)),
            validation=bool(a.get("validation", False)),
            batch_commands=a.get("batchCommands"),
            json_report=a.get("jsonReport"),
        ),
    ),
    (
        {
            "name": "helios_launch_editor",
            "description": "Launch the interactive Helios Editor detached with live file-mailbox IPC enabled and wait briefly for its state.json heartbeat.",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "scene": {"type": "string"},
                    "demo": {"type": "boolean", "default": False},
                    "valley": {"type": "boolean", "default": False},
                    "voxel": {"type": "boolean", "default": False},
                    "worldConfig": {"type": "string", "description": "Optional voxel world config JSON path."},
                    "res": {"type": "string", "default": "1600x900"},
                    "ipcDir": {"type": "string"},
                    "waitSec": {"type": "number", "default": 15.0},
                    "config": {"type": "string", "enum": ["Release", "Debug", "RelWithDebInfo"], "default": "Release"},
                },
            },
        },
        lambda a: cli.op_launch_editor(
            config=a.get("config", "Release"),
            scene=a.get("scene"),
            demo=bool(a.get("demo", False)),
            valley=bool(a.get("valley", False)),
            voxel=bool(a.get("voxel", False)),
            world_config=a.get("worldConfig"),
            res=a.get("res", "1600x900"),
            ipc_dir=a.get("ipcDir"),
            wait_sec=float(a.get("waitSec", 15.0) or 15.0),
        ),
    ),
    (
        {
            "name": "helios_live_state",
            "description": "Read the live state.json heartbeat of a running Helios Editor (optionally sending get_state over IPC).",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "ipcDir": {"type": "string"},
                    "query": {"type": "boolean", "default": False},
                    "timeout": {"type": "number", "default": 10.0},
                },
            },
        },
        lambda a: (
            cli.send_live_command(
                Path(a["ipcDir"]) if a.get("ipcDir") else cli.DEFAULT_IPC_DIR,
                {"cmd": "get_state"},
                timeout=float(a.get("timeout", 10.0) or 10.0),
            )
            if a.get("query")
            else cli.read_live_state(Path(a["ipcDir"]) if a.get("ipcDir") else cli.DEFAULT_IPC_DIR)
        ),
    ),
    (
        {
            "name": "helios_live_command",
            "description": "Send a live IPC command JSON object (e.g. spawn_entity, modify_entity, delete_entity, set_camera, set_setting, play, pause, stop, launch_sphere, screenshot, get_logs, save_scene, load_scene, load_voxel, voxel_set_block, voxel_get_block, voxel_stats, undo, redo, reload_shaders, reload_scripts, quit) to a running Helios Editor.",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "command": {"type": "object", "description": "JSON command object with required 'cmd' field."},
                    "ipcDir": {"type": "string"},
                    "timeout": {"type": "number", "default": 15.0},
                },
                "required": ["command"],
            },
        },
        lambda a: cli.send_live_command(
            Path(a["ipcDir"]) if a.get("ipcDir") else cli.DEFAULT_IPC_DIR,
            a["command"],
            timeout=float(a.get("timeout", 15.0) or 15.0),
        ),
    ),
    (
        {
            "name": "helios_generate_terrain",
            "description": "Add or update a procedural TerrainComponent entity in a scene JSON (or live editor via IPC).",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "scene": {"type": "string", "description": "Scene JSON path (required unless live=true)."},
                    "name": {"type": "string", "default": "Terrain"},
                    "size": {"type": "number", "description": "World size in meters."},
                    "maxHeight": {"type": "number", "description": "Max terrain elevation in meters."},
                    "resolution": {"type": "integer", "description": "Heightfield grid resolution (e.g. 128)."},
                    "seed": {"type": "integer", "default": 1337},
                    "style": {"type": "string", "enum": sorted(cli.TERRAIN_PRESETS), "default": "rolling"},
                    "material": {"type": "string", "default": "MediterraneanTerrain"},
                    "uvTiling": {"type": "number"},
                    "position": _vec_schema(3, "[x, y, z] origin."),
                    "heightmapPath": {"type": "string", "default": ""},
                    "castShadows": {"type": "boolean", "default": True},
                    "live": {"type": "boolean", "default": False},
                    "ipcDir": {"type": "string"},
                },
            },
        },
        lambda a: cli.op_world_terrain(
            scene_path=a.get("scene"),
            name=a.get("name", "Terrain"),
            world_size=a.get("size"),
            max_height=a.get("maxHeight"),
            resolution=a.get("resolution"),
            seed=int(a.get("seed", 1337) or 1337),
            style=a.get("style", "rolling"),
            material=a.get("material", "MediterraneanTerrain"),
            uv_tiling=a.get("uvTiling"),
            pos=a.get("position"),
            heightmap_path=a.get("heightmapPath", ""),
            cast_shadows=bool(a.get("castShadows", True)),
            live=bool(a.get("live", False)),
            ipc_dir=a.get("ipcDir"),
        ),
    ),
    (
        {
            "name": "helios_scatter_foliage",
            "description": "Add or update a GPU-instanced FoliageComponent field in a scene JSON (or live editor via IPC).",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "scene": {"type": "string", "description": "Scene JSON path (required unless live=true)."},
                    "name": {"type": "string", "default": "FoliageField"},
                    "mesh": {"type": "string", "default": "GrassTuft"},
                    "material": {"type": "string", "default": "MediterraneanTerrain"},
                    "density": {"type": "number", "default": 0.65},
                    "maxInstances": {"type": "integer", "default": 4000},
                    "radius": {"type": "number", "default": 45.0},
                    "minScale": {"type": "number", "default": 0.75},
                    "maxScale": {"type": "number", "default": 1.35},
                    "windStrength": {"type": "number", "default": 1.0},
                    "seed": {"type": "integer", "default": 2026},
                    "alignToSlope": {"type": "boolean", "default": True},
                    "castShadows": {"type": "boolean", "default": True},
                    "position": _vec_schema(3, "[x, y, z] field center."),
                    "live": {"type": "boolean", "default": False},
                    "ipcDir": {"type": "string"},
                },
            },
        },
        lambda a: cli.op_world_foliage(
            scene_path=a.get("scene"),
            name=a.get("name", "FoliageField"),
            mesh=a.get("mesh", "GrassTuft"),
            material=a.get("material", "MediterraneanTerrain"),
            density=float(a.get("density", 0.65)),
            max_instances=int(a.get("maxInstances", 4000)),
            radius=float(a.get("radius", 45.0)),
            min_scale=float(a.get("minScale", 0.75)),
            max_scale=float(a.get("maxScale", 1.35)),
            wind_strength=float(a.get("windStrength", 1.0)),
            seed=int(a.get("seed", 2026)),
            align_to_slope=bool(a.get("alignToSlope", True)),
            cast_shadows=bool(a.get("castShadows", True)),
            pos=a.get("position"),
            live=bool(a.get("live", False)),
            ipc_dir=a.get("ipcDir"),
        ),
    ),
    (
        {
            "name": "helios_build_architecture",
            "description": "Procedurally construct flush-grounded classical architecture (colonnade, hall, lantern_alley, obstacle_course) using verified Helios meshes/materials.",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "scene": {"type": "string"},
                    "style": {"type": "string", "enum": ["colonnade", "hall", "lantern_alley", "obstacle_course"], "default": "colonnade"},
                    "origin": _vec_schema(3, "[x, y, z] world origin."),
                    "count": {"type": "integer", "default": 5},
                    "spacing": {"type": "number", "default": 4.6},
                    "yawDeg": {"type": "number", "default": 0.0},
                    "material": {"type": "string", "default": "CarvedMarble"},
                    "accentMaterial": {"type": "string", "default": "TravertineFlagstone"},
                    "withLights": {"type": "boolean", "default": True},
                    "withPhysics": {"type": "boolean", "default": True},
                    "namePrefix": {"type": "string"},
                },
                "required": ["scene"],
            },
        },
        lambda a: cli.op_world_architecture(
            scene_path=a["scene"],
            style=a.get("style", "colonnade"),
            origin=a.get("origin"),
            count=int(a.get("count", 5)),
            spacing=float(a.get("spacing", 4.6)),
            yaw_deg=float(a.get("yawDeg", 0.0)),
            material=a.get("material", "CarvedMarble"),
            accent_material=a.get("accentMaterial", "TravertineFlagstone"),
            with_lights=bool(a.get("withLights", True)),
            with_physics=bool(a.get("withPhysics", True)),
            name_prefix=a.get("namePrefix"),
        ),
    ),
    (
        {
            "name": "helios_list_prefabs",
            "description": "List reusable .prefab.json entity hierarchies under engine/assets/prefabs.",
            "inputSchema": {
                "type": "object",
                "properties": {"dir": {"type": "string"}},
            },
        },
        lambda a: cli.op_prefab_list(directory=a.get("dir")),
    ),
    (
        {
            "name": "helios_save_prefab",
            "description": "Save an entity and its descendants to a .prefab.json file (from a scene JSON or live editor via IPC).",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "path": {"type": "string", "description": "Output prefab path."},
                    "entity": {"description": "Entity ID (int) or name (string)."},
                    "scene": {"type": "string", "description": "Scene JSON path (required unless live=true)."},
                    "live": {"type": "boolean", "default": False},
                    "ipcDir": {"type": "string"},
                },
                "required": ["path", "entity"],
            },
        },
        lambda a: cli.op_prefab_save(
            out_path=a["path"],
            entity_ref=a["entity"],
            scene_path=a.get("scene"),
            live=bool(a.get("live", False)),
            ipc_dir=a.get("ipcDir"),
        ),
    ),
    (
        {
            "name": "helios_spawn_prefab",
            "description": "Instantiate a .prefab.json into a scene JSON (remapping IDs & parent links) or into a running editor via IPC.",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "path": {"type": "string", "description": "Prefab JSON path."},
                    "scene": {"type": "string", "description": "Scene JSON path (required unless live=true)."},
                    "position": _vec_schema(3, "[x, y, z]."),
                    "rotationDeg": _vec_schema(3, "[rx, ry, rz] degrees."),
                    "scale": _vec_schema(3, "[sx, sy, sz]."),
                    "name": {"type": "string", "description": "Optional root name override."},
                    "live": {"type": "boolean", "default": False},
                    "ipcDir": {"type": "string"},
                },
                "required": ["path"],
            },
        },
        lambda a: cli.op_prefab_spawn(
            prefab_path=a["path"],
            scene_path=a.get("scene"),
            pos=a.get("position"),
            rot_deg=a.get("rotationDeg"),
            scale=a.get("scale"),
            name_override=a.get("name"),
            live=bool(a.get("live", False)),
            ipc_dir=a.get("ipcDir"),
        ),
    ),
    (
        {
            "name": "helios_undo",
            "description": "Trigger Undo in the running Helios Editor over live IPC.",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "ipcDir": {"type": "string"},
                    "timeout": {"type": "number", "default": 10.0},
                },
            },
        },
        lambda a: cli.send_live_command(
            Path(a["ipcDir"]) if a.get("ipcDir") else cli.DEFAULT_IPC_DIR,
            {"cmd": "undo"},
            timeout=float(a.get("timeout", 10.0) or 10.0),
        ),
    ),
    (
        {
            "name": "helios_redo",
            "description": "Trigger Redo in the running Helios Editor over live IPC.",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "ipcDir": {"type": "string"},
                    "timeout": {"type": "number", "default": 10.0},
                },
            },
        },
        lambda a: cli.send_live_command(
            Path(a["ipcDir"]) if a.get("ipcDir") else cli.DEFAULT_IPC_DIR,
            {"cmd": "redo"},
            timeout=float(a.get("timeout", 10.0) or 10.0),
        ),
    ),
    (
        {
            "name": "helios_playtest_audit",
            "description": "Run Play-mode physics + playtest_audit (floating props, NaNs, missing assets, camera clipping, FPS/VRAM) and return {passed, issues[]}.",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "scene": {"type": "string"},
                    "demo": {"type": "boolean", "default": False},
                    "valley": {"type": "boolean", "default": False},
                    "frames": {"type": "integer", "default": 45},
                    "res": {"type": "string", "default": "1280x720"},
                    "screenshot": {"type": "string"},
                    "live": {"type": "boolean", "default": False},
                    "ipcDir": {"type": "string"},
                    "config": {"type": "string", "enum": ["Release", "Debug", "RelWithDebInfo"], "default": "Release"},
                },
            },
        },
        lambda a: cli.op_playtest_audit(
            config=a.get("config", "Release"),
            scene=a.get("scene"),
            demo=bool(a.get("demo", False)),
            valley=bool(a.get("valley", False)),
            frames=int(a.get("frames", 45) or 45),
            res=a.get("res", "1280x720"),
            screenshot=a.get("screenshot"),
            live=bool(a.get("live", False)),
            ipc_dir=a.get("ipcDir"),
        ),
    ),
    (
        {
            "name": "helios_export_game",
            "description": "Package a compact standalone game bundle (helios_runtime.exe + shaders + referenced assets + game.json + launcher .bat) via scripts/export_game.ps1.",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "scene": {"type": "string"},
                    "outDir": {"type": "string"},
                    "title": {"type": "string", "default": "Helios Game"},
                    "width": {"type": "integer", "default": 1600},
                    "height": {"type": "integer", "default": 900},
                    "fullscreen": {"type": "boolean", "default": False},
                    "vsync": {"type": "boolean", "default": False},
                    "voxel": {"type": "boolean", "default": False},
                    "worldConfig": {"type": "string", "description": "Optional voxel world config JSON to bundle into assets/world/."},
                    "skipBuild": {"type": "boolean", "default": False},
                    "config": {"type": "string", "enum": ["Release", "Debug", "RelWithDebInfo"], "default": "Release"},
                },
                "required": ["scene", "outDir"],
            },
        },
        lambda a: cli.op_export_game(
            scene=a["scene"],
            out_dir=a["outDir"],
            title=a.get("title", "Helios Game"),
            config=a.get("config", "Release"),
            width=int(a.get("width", 1600)),
            height=int(a.get("height", 900)),
            fullscreen=bool(a.get("fullscreen", False)),
            vsync=bool(a.get("vsync", False)),
            voxel=bool(a.get("voxel", False)),
            world_config=a.get("worldConfig"),
            skip_build=bool(a.get("skipBuild", False)),
        ),
    ),
]

TOOL_MAP: dict[str, Callable[[dict[str, Any]], dict[str, Any]]] = {t["name"]: fn for t, fn in TOOLS}


def handle_request(msg: dict[str, Any]) -> dict[str, Any] | None:
    method = msg.get("method")
    req_id = msg.get("id")
    raw_params = msg.get("params")

    if not isinstance(method, str) or not method:
        if req_id is None:
            return None
        return {
            "jsonrpc": "2.0",
            "id": req_id,
            "error": {"code": -32600, "message": "Invalid Request: 'method' must be a non-empty string"},
        }

    # Notifications have no id and require no response
    if req_id is None:
        return None

    if raw_params is None:
        params: dict[str, Any] = {}
    elif isinstance(raw_params, dict):
        params = raw_params
    else:
        return {
            "jsonrpc": "2.0",
            "id": req_id,
            "error": {"code": -32602, "message": "Invalid params: expected JSON object"},
        }

    if method == "initialize":
        requested = params.get("protocolVersion")
        chosen = requested if requested in SUPPORTED_PROTOCOLS else SUPPORTED_PROTOCOLS[0]
        return {
            "jsonrpc": "2.0",
            "id": req_id,
            "result": {
                "protocolVersion": chosen,
                "capabilities": {"tools": {"listChanged": False}},
                "serverInfo": {"name": SERVER_NAME, "version": SERVER_VERSION},
            },
        }

    if method == "ping":
        return {"jsonrpc": "2.0", "id": req_id, "result": {}}

    if method == "tools/list":
        return {
            "jsonrpc": "2.0",
            "id": req_id,
            "result": {"tools": [t for t, _ in TOOLS]},
        }

    if method == "tools/call":
        name = params.get("name")
        if not isinstance(name, str) or not name:
            return {
                "jsonrpc": "2.0",
                "id": req_id,
                "error": {"code": -32602, "message": "Invalid params: 'name' must be a non-empty string"},
            }
        raw_args = params.get("arguments")
        if raw_args is None:
            args: dict[str, Any] = {}
        elif isinstance(raw_args, dict):
            args = raw_args
        else:
            return {
                "jsonrpc": "2.0",
                "id": req_id,
                "error": {"code": -32602, "message": "Invalid params: 'arguments' must be a JSON object"},
            }
        fn = TOOL_MAP.get(name)
        if fn is None:
            return {
                "jsonrpc": "2.0",
                "id": req_id,
                "error": {"code": -32602, "message": f"Unknown tool: {name}"},
            }
        try:
            res = fn(args)
            is_err = isinstance(res, dict) and (res.get("ok") is False)
            return {"jsonrpc": "2.0", "id": req_id, "result": _tool_result(res, is_error=is_err)}
        except KeyError as exc:
            return {
                "jsonrpc": "2.0",
                "id": req_id,
                "error": {"code": -32602, "message": f"Missing required argument: {exc}"},
            }
        except Exception as exc:
            _log(f"Tool '{name}' failed: {exc}\n{traceback.format_exc()}")
            return {
                "jsonrpc": "2.0",
                "id": req_id,
                "result": _tool_result({"ok": False, "error": str(exc)}, is_error=True),
            }

    return {
        "jsonrpc": "2.0",
        "id": req_id,
        "error": {"code": -32601, "message": f"Method not found: {method}"},
    }


def main() -> int:
    for stream in (sys.stdin, sys.stdout, sys.stderr):
        if hasattr(stream, "reconfigure"):
            try:
                stream.reconfigure(encoding="utf-8", errors="replace")
            except Exception:
                pass
    _log(f"{SERVER_NAME} {SERVER_VERSION} ready on stdio ({len(TOOLS)} tools)")
    for raw_line in sys.stdin:
        line = raw_line.strip()
        if not line:
            continue
        try:
            msg = json.loads(line)
        except json.JSONDecodeError as exc:
            _send({"jsonrpc": "2.0", "id": None, "error": {"code": -32700, "message": f"Parse error: {exc}"}})
            continue
        if isinstance(msg, dict):
            resp = handle_request(msg)
            if resp is not None:
                _send(resp)
        else:
            _send({"jsonrpc": "2.0", "id": None, "error": {"code": -32600, "message": "Expected JSON object"}})
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
