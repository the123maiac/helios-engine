"""Generate a hero Frontier Desert Buggy PBR GLB asset for Helios Engine using Blender 5.2.

Substitute asset generator for Hugging Face TRELLIS.2 (HF_TOKEN is not set in the
environment). Produces a multi-part, sleek modern rally/desert scout buggy with
packed procedural PBR textures (512x512 Base Color, Normal, ORM-compatible
Metallic-Roughness, Clearcoat chassis finish, and Emissive LED arrays), full UV
unwraps (TEXCOORD_0), and weighted smooth normals (NORMAL).

Usage (headless):
    "C:\\Program Files\\Blender Foundation\\Blender 5.2\\blender.exe" --background \\
        --python "c:\\Users\\zecha\\Downloads\\breach thing\\engine\\scripts\\generate_frontier_buggy.py"

Output:
    c:\\Users\\zecha\\Downloads\\breach thing\\engine\\assets\\models\\frontier_buggy.glb

Coordinate conventions:
    - Authored in Blender Z-up meters: +X right, +Y forward, +Z up.
    - Exported with glTF +Y Up (right-handed Y-up meters, facing -Z forward,
      bottom of tires resting strictly at y = 0.0).
    - Target envelope: length ~4.2 m, width ~2.1 m, height ~1.75 m.
"""

from __future__ import annotations

import math
import struct
import sys
import tempfile
import json
from pathlib import Path
from typing import Callable, Dict, List, Optional, Sequence, Tuple

import bmesh
import bpy
import numpy as np
from mathutils import Euler, Matrix, Vector

# ---------------------------------------------------------------------------
# Configuration & Proportions (Blender Z-up meters: +X right, +Y fwd, +Z up)
# ---------------------------------------------------------------------------
SCRIPT_DIR = Path(__file__).resolve().parent
ENGINE_DIR = SCRIPT_DIR.parent
OUTPUT_GLB = ENGINE_DIR / "assets" / "models" / "frontier_buggy.glb"

TEX_SIZE = 512
RNG_SEED = 7319

TARGET_MIN_TRIS = 12_000
TARGET_MAX_TRIS = 35_000
MAX_GLB_BYTES = 10 * 1024 * 1024

# Stance & wheel dimensions
FRONT_AXLE_Y = 1.38
REAR_AXLE_Y = -1.38
WHEEL_CENTER_X = 0.875
TIRE_WIDTH = 0.35
TIRE_CARCASS_R = 0.415
TIRE_LUG_H = 0.025
TIRE_OUTER_R = TIRE_CARCASS_R + TIRE_LUG_H  # 0.440 m -> ~34.6 in Baja tire
AXLE_Z = TIRE_OUTER_R  # bottom of tire sits right at z = 0.0
RIM_OUTER_R = 0.238
RIM_INNER_R = 0.205

Vec2 = Tuple[float, float]
Vec3 = Tuple[float, float, float]


# ---------------------------------------------------------------------------
# Procedural Noise & Texture Synthesis (NumPy 512x512 seamless periodic)
# ---------------------------------------------------------------------------
def _fade(t: np.ndarray) -> np.ndarray:
    return t * t * t * (t * (t * 6.0 - 15.0) + 10.0)


def _clamp01(x: np.ndarray) -> np.ndarray:
    return np.clip(x, 0.0, 1.0).astype(np.float32)


def _lerp_color(c0: Sequence[float], c1: Sequence[float], t: np.ndarray) -> np.ndarray:
    t3 = np.clip(t, 0.0, 1.0)[..., None]
    a = np.array(c0, dtype=np.float32)
    b = np.array(c1, dtype=np.float32)
    return a + (b - a) * t3


def _periodic_value_noise(size: int, freq: int, rng: np.random.Generator) -> np.ndarray:
    grid = rng.random((freq, freq), dtype=np.float32)
    coords = np.linspace(0.0, float(freq), size, endpoint=False, dtype=np.float32)
    i0 = np.floor(coords).astype(np.int32) % freq
    i1 = (i0 + 1) % freq
    f = _fade(coords - np.floor(coords))
    g00 = grid[np.ix_(i0, i0)]
    g10 = grid[np.ix_(i0, i1)]
    g01 = grid[np.ix_(i1, i0)]
    g11 = grid[np.ix_(i1, i1)]
    fx = f[None, :]
    fy = f[:, None]
    nx0 = g00 + (g10 - g00) * fx
    nx1 = g01 + (g11 - g01) * fx
    return nx0 + (nx1 - nx0) * fy


def _periodic_fbm(
    size: int, base_freq: int, octaves: int, persistence: float, rng: np.random.Generator
) -> np.ndarray:
    acc = np.zeros((size, size), dtype=np.float32)
    amp = 1.0
    amp_sum = 0.0
    freq = base_freq
    for _ in range(octaves):
        acc += _periodic_value_noise(size, freq, rng) * amp
        amp_sum += amp
        amp *= persistence
        freq = min(freq * 2, size // 2)
    return acc / max(amp_sum, 1e-6)


def _height_to_normal(height: np.ndarray, strength: float) -> np.ndarray:
    """Convert periodic heightmap [0, 1] into OpenGL (+Y up) tangent-space normal map."""
    dx = (np.roll(height, -1, axis=1) - np.roll(height, 1, axis=1)) * 0.5 * strength
    dy = (np.roll(height, -1, axis=0) - np.roll(height, 1, axis=0)) * 0.5 * strength
    nx = -dx
    ny = -dy
    nz = np.ones_like(height)
    inv_len = 1.0 / np.maximum(np.sqrt(nx * nx + ny * ny + nz * nz), 1e-6)
    rgb = np.stack(
        [nx * inv_len * 0.5 + 0.5, ny * inv_len * 0.5 + 0.5, nz * inv_len * 0.5 + 0.5],
        axis=-1,
    )
    return _clamp01(rgb)


def _save_and_pack_image(
    name: str, rgb: np.ndarray, colorspace: str, tmp_dir: Path
) -> bpy.types.Image:
    h, w, c = rgb.shape
    assert c == 3
    rgba = np.ones((h, w, 4), dtype=np.float32)
    rgba[..., :3] = np.clip(rgb, 0.0, 1.0)
    png_path = tmp_dir / f"{name}.png"
    img = bpy.data.images.new(name=name, width=w, height=h, alpha=False, float_buffer=False)
    img.colorspace_settings.name = colorspace
    img.pixels.foreach_set(rgba.ravel())
    img.filepath_raw = str(png_path)
    img.file_format = "PNG"
    img.save()
    bpy.data.images.remove(img)
    packed = bpy.data.images.load(str(png_path), check_existing=False)
    packed.name = name
    packed.colorspace_settings.name = colorspace
    packed.pack()
    return packed


def generate_chassis_textures(tmp_dir: Path) -> Tuple[bpy.types.Image, bpy.types.Image, bpy.types.Image]:
    """Painted desert-ochre / burnt-orange metallic body shell with subtle brushed grain & metallic flake."""
    rng = np.random.default_rng(RNG_SEED + 1)
    n = TEX_SIZE
    u = np.linspace(0.0, 1.0, n, endpoint=False, dtype=np.float32)
    gx, gy = np.meshgrid(u, u)

    broad = _periodic_fbm(n, 4, 4, 0.52, rng)
    micro = _periodic_fbm(n, 16, 3, 0.48, rng)
    flake = _periodic_fbm(n, 32, 2, 0.42, rng)
    brush_h = np.sin((gy * 36.0 + micro * 0.9) * 2.0 * math.pi) * 0.5 + 0.5

    # Rich burnt-orange / desert-ochre metallic palette (sRGB)
    ochre_deep = (0.68, 0.24, 0.07)
    ochre_mid = (0.85, 0.36, 0.10)
    ochre_hot = (0.94, 0.49, 0.16)
    base = _lerp_color(ochre_deep, ochre_mid, _clamp01(0.35 + 0.58 * broad + 0.07 * brush_h))
    sparkle = np.clip((flake - 0.68) / 0.30, 0.0, 1.0)
    base = _lerp_color(base, ochre_hot, sparkle * 0.22)

    # Subtle panel dust warmth in broad low spots (very restrained so paint stays crisp & heroic)
    dust = np.clip((broad - 0.64) * 1.2, 0.0, 0.20)
    base = _lerp_color(base, (0.76, 0.56, 0.38), dust * 0.40)

    # Pure smooth automotive metallic clearcoat finish (zero ripple/banding artifacts)
    height = 0.50 + 0.022 * micro + 0.008 * flake
    normal = _height_to_normal(height, strength=0.45)

    # ORM: R=AO, G=Roughness, B=Metallic
    ao = _clamp01(0.95 + 0.05 * broad - 0.03 * dust)
    rough = _clamp01(0.19 + 0.07 * (1.0 - broad) + 0.11 * dust - 0.03 * sparkle)
    metal = _clamp01(0.72 + 0.06 * sparkle - 0.14 * dust)
    orm = np.stack([ao, rough, metal], axis=-1)

    return (
        _save_and_pack_image("buggy_chassis_basecolor", base, "sRGB", tmp_dir),
        _save_and_pack_image("buggy_chassis_normal", normal, "Non-Color", tmp_dir),
        _save_and_pack_image("buggy_chassis_orm", orm, "Non-Color", tmp_dir),
    )


def generate_gunmetal_textures(tmp_dir: Path) -> Tuple[bpy.types.Image, bpy.types.Image, bpy.types.Image]:
    """Matte powder-coated dark gunmetal roll cage, suspension A-arms, skid plates, trim."""
    rng = np.random.default_rng(RNG_SEED + 2)
    n = TEX_SIZE
    u = np.linspace(0.0, 1.0, n, endpoint=False, dtype=np.float32)
    gx, gy = np.meshgrid(u, u)

    macro = _periodic_fbm(n, 6, 4, 0.52, rng)
    grain = _periodic_fbm(n, 24, 3, 0.50, rng)
    pebble = _periodic_fbm(n, 48, 2, 0.45, rng)
    brushed = np.sin((gy * 44.0 + macro * 1.2) * 2.0 * math.pi) * 0.5 + 0.5

    dark = (0.13, 0.15, 0.18)
    mid = (0.21, 0.24, 0.28)
    edge = (0.29, 0.32, 0.36)
    base = _lerp_color(dark, mid, _clamp01(0.30 + 0.55 * macro + 0.15 * brushed))
    speck = np.clip((grain - 0.65) * 2.2, 0.0, 0.4)
    base = _lerp_color(base, edge, speck * 0.5)

    height = 0.50 + 0.18 * grain + 0.08 * pebble + 0.05 * brushed
    normal = _height_to_normal(height, strength=2.9)

    ao = _clamp01(0.86 + 0.14 * macro - 0.06 * (1.0 - grain))
    rough = _clamp01(0.46 + 0.16 * (1.0 - macro) + 0.09 * pebble - 0.05 * brushed)
    metal = _clamp01(0.76 + 0.10 * brushed - 0.10 * (1.0 - grain))
    orm = np.stack([ao, rough, metal], axis=-1)

    return (
        _save_and_pack_image("buggy_gunmetal_basecolor", base, "sRGB", tmp_dir),
        _save_and_pack_image("buggy_gunmetal_normal", normal, "Non-Color", tmp_dir),
        _save_and_pack_image("buggy_gunmetal_orm", orm, "Non-Color", tmp_dir),
    )


def generate_rubber_textures(tmp_dir: Path) -> Tuple[bpy.types.Image, bpy.types.Image, bpy.types.Image]:
    """Knobby dark vulcanized off-road tire rubber with subtle dusty tread valleys & deep normal map."""
    rng = np.random.default_rng(RNG_SEED + 3)
    n = TEX_SIZE
    u = np.linspace(0.0, 1.0, n, endpoint=False, dtype=np.float32)
    gx, gy = np.meshgrid(u, u)

    noise_med = _periodic_fbm(n, 12, 4, 0.52, rng)
    noise_fine = _periodic_fbm(n, 48, 3, 0.55, rng)

    # Periodic diagonal knobby mud-terrain tread pattern (integer multiples for seamless tiling!)
    # 12 repeats along circumference (gy), 6 columns across width (gx)
    chevron_phase = np.abs(gx - 0.5) * 2.0  # symmetric V across width
    diag = (gy * 12.0 + chevron_phase * 1.0) % 1.0
    col = (gx * 6.0) % 1.0
    lug_v = np.clip(1.0 - np.abs(diag - 0.5) * 2.6, 0.0, 1.0)
    lug_u = np.clip(1.0 - np.abs(col - 0.5) * 2.5, 0.0, 1.0)
    lug_height = np.clip(np.minimum(lug_v, lug_u) * 3.0, 0.0, 1.0)

    # Micro siping cuts across lugs
    sipe = np.sin((gy * 48.0 - chevron_phase * 4.0) * 2.0 * math.pi)
    sipe_cut = np.clip((sipe - 0.86) * 7.0, 0.0, 1.0) * lug_height
    tread = _clamp01(lug_height - sipe_cut * 0.65)

    # Dark vulcanized rubber with restrained desert dust tucked in grooves
    rubber_dark = (0.065, 0.070, 0.076)
    rubber_top = (0.125, 0.130, 0.138)
    dust_groove = (0.24, 0.19, 0.14)
    base = _lerp_color(rubber_dark, rubber_top, _clamp01(tread * 0.72 + noise_fine * 0.25))
    groove_mask = _clamp01(1.0 - tread) * (0.45 + 0.55 * noise_med)
    base = _lerp_color(base, dust_groove, groove_mask * 0.42)

    height = 0.15 + 0.72 * tread + 0.10 * noise_fine + 0.03 * noise_med
    normal = _height_to_normal(height, strength=7.5)

    ao = _clamp01(0.58 + 0.42 * tread)
    rough = _clamp01(0.76 + 0.18 * (1.0 - tread) + 0.06 * noise_fine)
    metal = np.full_like(rough, 0.02)
    orm = np.stack([ao, rough, metal], axis=-1)

    return (
        _save_and_pack_image("buggy_rubber_basecolor", base, "sRGB", tmp_dir),
        _save_and_pack_image("buggy_rubber_normal", normal, "Non-Color", tmp_dir),
        _save_and_pack_image("buggy_rubber_orm", orm, "Non-Color", tmp_dir),
    )


def generate_alloy_textures(tmp_dir: Path) -> Tuple[bpy.types.Image, bpy.types.Image, bpy.types.Image]:
    """Machined brushed aluminum/titanium alloy for rims, shock bodies, brake discs, trim."""
    rng = np.random.default_rng(RNG_SEED + 4)
    n = TEX_SIZE
    u = np.linspace(0.0, 1.0, n, endpoint=False, dtype=np.float32)
    gx, gy = np.meshgrid(u, u)

    fine = _periodic_fbm(n, 32, 3, 0.5, rng)
    grooves = np.sin((gy * 140.0 + fine * 0.6) * 2.0 * math.pi) * 0.5 + 0.5
    macro = _periodic_fbm(n, 8, 3, 0.5, rng)

    base = _lerp_color((0.64, 0.67, 0.71), (0.84, 0.86, 0.89), _clamp01(0.35 + 0.45 * grooves + 0.2 * macro))
    height = 0.5 + 0.28 * grooves + 0.08 * fine
    normal = _height_to_normal(height, strength=2.4)

    ao = _clamp01(0.90 + 0.10 * grooves)
    rough = _clamp01(0.18 + 0.12 * (1.0 - grooves) + 0.05 * macro)
    metal = _clamp01(0.94 + 0.04 * grooves)
    orm = np.stack([ao, rough, metal], axis=-1)

    return (
        _save_and_pack_image("buggy_alloy_basecolor", base, "sRGB", tmp_dir),
        _save_and_pack_image("buggy_alloy_normal", normal, "Non-Color", tmp_dir),
        _save_and_pack_image("buggy_alloy_orm", orm, "Non-Color", tmp_dir),
    )


def generate_cockpit_textures(tmp_dir: Path) -> Tuple[bpy.types.Image, bpy.types.Image, bpy.types.Image]:
    """Tactical ribbed ballistic charcoal fabric / stitched synthetic leather for seats & dash."""
    rng = np.random.default_rng(RNG_SEED + 5)
    n = TEX_SIZE
    u = np.linspace(0.0, 1.0, n, endpoint=False, dtype=np.float32)
    gx, gy = np.meshgrid(u, u)

    grain = _periodic_fbm(n, 48, 3, 0.5, rng)
    # Diamond-quilted stitch grid (12x12 tiles)
    du = np.abs(((gx * 12.0 + gy * 12.0) % 1.0) - 0.5) * 2.0
    dv = np.abs(((gx * 12.0 - gy * 12.0) % 1.0) - 0.5) * 2.0
    quilt = np.sqrt(np.clip(du * dv, 0.0, 1.0))
    seam = np.clip((0.12 - np.minimum(du, dv)) / 0.12, 0.0, 1.0)

    base = _lerp_color((0.09, 0.10, 0.12), (0.17, 0.18, 0.21), _clamp01(0.35 + 0.45 * quilt + 0.2 * grain))
    # Subtle burnt-orange accent stitching thread along valleys
    base = _lerp_color(base, (0.36, 0.20, 0.11), seam * 0.22)

    height = 0.50 + 0.24 * quilt - 0.28 * seam + 0.08 * grain
    normal = _height_to_normal(height, strength=4.2)

    ao = _clamp01(0.75 + 0.25 * (1.0 - seam))
    rough = _clamp01(0.70 + 0.14 * seam + 0.08 * grain)
    metal = np.full_like(rough, 0.05)
    orm = np.stack([ao, rough, metal], axis=-1)

    return (
        _save_and_pack_image("buggy_cockpit_basecolor", base, "sRGB", tmp_dir),
        _save_and_pack_image("buggy_cockpit_normal", normal, "Non-Color", tmp_dir),
        _save_and_pack_image("buggy_cockpit_orm", orm, "Non-Color", tmp_dir),
    )


def generate_accent_textures(tmp_dir: Path) -> Tuple[bpy.types.Image, bpy.types.Image, bpy.types.Image]:
    """Anodized rally crimson-orange metal for coilover springs, brake calipers, tow hooks, bolts."""
    rng = np.random.default_rng(RNG_SEED + 6)
    n = TEX_SIZE
    u = np.linspace(0.0, 1.0, n, endpoint=False, dtype=np.float32)
    gx, gy = np.meshgrid(u, u)

    fine = _periodic_fbm(n, 24, 3, 0.5, rng)
    brushed = np.sin((gy * 96.0 + fine * 0.8) * 2.0 * math.pi) * 0.5 + 0.5

    base = _lerp_color((0.72, 0.15, 0.06), (0.90, 0.28, 0.10), _clamp01(0.40 + 0.40 * brushed + 0.2 * fine))
    height = 0.50 + 0.12 * brushed + 0.06 * fine
    normal = _height_to_normal(height, strength=1.8)

    ao = _clamp01(0.92 + 0.08 * brushed)
    rough = _clamp01(0.28 + 0.10 * (1.0 - brushed) + 0.04 * fine)
    metal = _clamp01(0.84 + 0.06 * brushed)
    orm = np.stack([ao, rough, metal], axis=-1)

    return (
        _save_and_pack_image("buggy_accent_basecolor", base, "sRGB", tmp_dir),
        _save_and_pack_image("buggy_accent_normal", normal, "Non-Color", tmp_dir),
        _save_and_pack_image("buggy_accent_orm", orm, "Non-Color", tmp_dir),
    )


def generate_led_textures(
    tmp_dir: Path, name: str, core_rgb: Vec3, tint_rgb: Vec3, segments: int
) -> Tuple[bpy.types.Image, bpy.types.Image, bpy.types.Image, bpy.types.Image]:
    """Crisp segmented LED optical lens array (BaseColor, Normal, ORM, Emissive)."""
    n = TEX_SIZE
    u = np.linspace(0.0, 1.0, n, endpoint=False, dtype=np.float32)
    gx, gy = np.meshgrid(u, u)

    # Concentric fresnel rings + horizontal optical flutes
    r = np.sqrt((gx - 0.5) ** 2 + (gy - 0.5) ** 2) * 2.0
    fresnel = np.sin(r * 22.0 * math.pi) * 0.5 + 0.5
    seg_x = np.abs(((gx * segments) % 1.0) - 0.5) * 2.0
    seg_mask = np.clip((0.88 - seg_x) / 0.18, 0.25, 1.0)
    radial_falloff = _clamp01(1.0 - 0.35 * r * r)

    glow = _clamp01(seg_mask * (0.72 + 0.28 * radial_falloff))
    base = _lerp_color(tint_rgb, core_rgb, _clamp01(glow * 0.85 + fresnel * 0.15))
    emissive = _lerp_color((0.0, 0.0, 0.0), core_rgb, glow) * 0.90 + np.array(tint_rgb, dtype=np.float32) * (0.18 * radial_falloff)[..., None]
    emissive = _clamp01(emissive)

    height = 0.5 + 0.25 * fresnel + 0.18 * seg_mask
    normal = _height_to_normal(height, strength=3.0)

    ao = np.ones_like(glow)
    rough = np.full_like(glow, 0.09)
    metal = np.full_like(glow, 0.10)
    orm = np.stack([ao, rough, metal], axis=-1)

    return (
        _save_and_pack_image(f"{name}_basecolor", base, "sRGB", tmp_dir),
        _save_and_pack_image(f"{name}_normal", normal, "Non-Color", tmp_dir),
        _save_and_pack_image(f"{name}_orm", orm, "Non-Color", tmp_dir),
        _save_and_pack_image(f"{name}_emissive", emissive, "sRGB", tmp_dir),
    )


# ---------------------------------------------------------------------------
# Material Creation (Principled BSDF + glTF ORM, Clearcoat, Emission)
# ---------------------------------------------------------------------------
def _ensure_gltf_output_group() -> bpy.types.NodeTree:
    group_name = "glTF Material Output"
    if group_name in bpy.data.node_groups:
        return bpy.data.node_groups[group_name]
    group = bpy.data.node_groups.new(group_name, "ShaderNodeTree")
    group.interface.new_socket(name="Occlusion", in_out="INPUT", socket_type="NodeSocketFloat")
    in_node = group.nodes.new("NodeGroupInput")
    in_node.location = (-200, 0)
    return group


def _build_pbr_material(
    name: str,
    base_img: bpy.types.Image,
    normal_img: bpy.types.Image,
    orm_img: bpy.types.Image,
    normal_strength: float = 1.0,
    coat_weight: float = 0.0,
    coat_roughness: float = 0.06,
    emissive_img: Optional[bpy.types.Image] = None,
    emissive_strength: float = 0.0,
) -> bpy.types.Material:
    mat = bpy.data.materials.new(name=name)
    if mat.node_tree is None:
        mat.use_nodes = True
    nt = mat.node_tree
    nt.nodes.clear()

    out = nt.nodes.new("ShaderNodeOutputMaterial")
    out.location = (520, 0)
    bsdf = nt.nodes.new("ShaderNodeBsdfPrincipled")
    bsdf.location = (180, 0)
    nt.links.new(bsdf.outputs["BSDF"], out.inputs["Surface"])

    if coat_weight > 0.0:
        if "Coat Weight" in bsdf.inputs:
            bsdf.inputs["Coat Weight"].default_value = coat_weight
        if "Coat Roughness" in bsdf.inputs:
            bsdf.inputs["Coat Roughness"].default_value = coat_roughness

    uv_node = nt.nodes.new("ShaderNodeTexCoord")
    uv_node.location = (-740, 0)

    tex_base = nt.nodes.new("ShaderNodeTexImage")
    tex_base.image = base_img
    tex_base.location = (-440, 280)
    nt.links.new(uv_node.outputs["UV"], tex_base.inputs["Vector"])
    nt.links.new(tex_base.outputs["Color"], bsdf.inputs["Base Color"])

    tex_orm = nt.nodes.new("ShaderNodeTexImage")
    tex_orm.image = orm_img
    tex_orm.location = (-440, -10)
    nt.links.new(uv_node.outputs["UV"], tex_orm.inputs["Vector"])

    sep = nt.nodes.new("ShaderNodeSeparateColor")
    sep.location = (-130, -10)
    nt.links.new(tex_orm.outputs["Color"], sep.inputs["Color"])
    nt.links.new(sep.outputs["Green"], bsdf.inputs["Roughness"])
    nt.links.new(sep.outputs["Blue"], bsdf.inputs["Metallic"])

    gltf_out = nt.nodes.new("ShaderNodeGroup")
    gltf_out.node_tree = _ensure_gltf_output_group()
    gltf_out.location = (180, -300)
    nt.links.new(sep.outputs["Red"], gltf_out.inputs["Occlusion"])

    tex_nrm = nt.nodes.new("ShaderNodeTexImage")
    tex_nrm.image = normal_img
    tex_nrm.location = (-440, -310)
    nt.links.new(uv_node.outputs["UV"], tex_nrm.inputs["Vector"])

    nrm_map = nt.nodes.new("ShaderNodeNormalMap")
    nrm_map.inputs["Strength"].default_value = normal_strength
    nrm_map.location = (-130, -310)
    nt.links.new(tex_nrm.outputs["Color"], nrm_map.inputs["Color"])
    nt.links.new(nrm_map.outputs["Normal"], bsdf.inputs["Normal"])

    if emissive_img is not None:
        tex_em = nt.nodes.new("ShaderNodeTexImage")
        tex_em.image = emissive_img
        tex_em.location = (-440, 560)
        nt.links.new(uv_node.outputs["UV"], tex_em.inputs["Vector"])
        nt.links.new(tex_em.outputs["Color"], bsdf.inputs["Emission Color"])
        bsdf.inputs["Emission Strength"].default_value = emissive_strength

    return mat


# ---------------------------------------------------------------------------
# BMesh Modeling Primitives & UV Helpers
# ---------------------------------------------------------------------------
def _apply_box_uv(bm: bmesh.types.BMesh, uv_layer, faces: Sequence[bmesh.types.BMFace], scale: float = 1.0) -> None:
    bm.normal_update()
    for f in faces:
        if not f.is_valid:
            continue
        n = f.normal
        ax, ay, az = abs(n.x), abs(n.y), abs(n.z)
        for loop in f.loops:
            co = loop.vert.co
            if az >= ax and az >= ay:
                loop[uv_layer].uv = (co.x * scale, co.y * scale)
            elif ax >= ay:
                loop[uv_layer].uv = (co.y * scale, co.z * scale)
            else:
                loop[uv_layer].uv = (co.x * scale, co.z * scale)


def _add_beveled_box(
    bm: bmesh.types.BMesh,
    uv_layer,
    center: Vec3,
    size: Vec3,
    rot_euler: Tuple[float, float, float] = (0.0, 0.0, 0.0),
    bevel_offset: float = 0.01,
    bevel_segments: int = 1,
    uv_scale: float = 1.2,
    matrix_override: Optional[Matrix] = None,
) -> List[bmesh.types.BMFace]:
    if matrix_override is not None:
        mat = matrix_override @ Matrix.Diagonal((size[0], size[1], size[2], 1.0))
    else:
        mat = (
            Matrix.Translation(Vector(center))
            @ Euler(rot_euler, "XYZ").to_matrix().to_4x4()
            @ Matrix.Diagonal((size[0], size[1], size[2], 1.0))
        )
    res = bmesh.ops.create_cube(bm, size=1.0, matrix=mat)
    verts = res["verts"]
    edges = list({e for v in verts for e in v.link_edges})
    faces = list({f for v in verts for f in v.link_faces})
    if bevel_offset > 0.0 and bevel_segments > 0:
        b_res = bmesh.ops.bevel(
            bm,
            geom=edges,
            offset=bevel_offset,
            segments=bevel_segments,
            affect="EDGES",
            clamp_overlap=True,
        )
        faces = [f for f in (set(faces) | set(b_res.get("faces", []))) if f.is_valid]
    bmesh.ops.recalc_face_normals(bm, faces=faces)
    for f in faces:
        f.smooth = True
    _apply_box_uv(bm, uv_layer, faces, scale=uv_scale)
    return faces


def _fillet_polyline(points: Sequence[Vector], radius: float, segs: int = 3) -> List[Vector]:
    """Smoothly round interior corners of a 3D polyline (for roll-cage tube bends)."""
    if len(points) < 3 or radius <= 0.0:
        return list(points)
    out: List[Vector] = [points[0].copy()]
    for i in range(1, len(points) - 1):
        p_prev, p_cur, p_next = points[i - 1], points[i], points[i + 1]
        v_in = p_prev - p_cur
        v_out = p_next - p_cur
        l_in, l_out = v_in.length, v_out.length
        if l_in < 1e-4 or l_out < 1e-4:
            out.append(p_cur.copy())
            continue
        r = min(radius, l_in * 0.42, l_out * 0.42)
        a = p_cur + v_in.normalized() * r
        b = p_cur + v_out.normalized() * r
        for s in range(segs + 1):
            t = s / segs
            # Quadratic Bezier corner fillet
            pt = (1.0 - t) ** 2 * a + 2.0 * (1.0 - t) * t * p_cur + (t ** 2) * b
            out.append(pt)
    out.append(points[-1].copy())
    return out


def _add_tube_path(
    bm: bmesh.types.BMesh,
    uv_layer,
    points: Sequence[Vector],
    radius: float,
    sides: int = 12,
    cap_ends: bool = True,
    closed: bool = False,
    uv_scale_u: float = 1.6,
) -> List[bmesh.types.BMFace]:
    """Sweep a smooth cylindrical tube along a 3D polyline with parallel-transport frames & UVs."""
    pts = [Vector(p) for p in points]
    n_pts = len(pts)
    if n_pts < 2:
        return []

    tangents: List[Vector] = []
    for i in range(n_pts):
        if closed:
            t = pts[(i + 1) % n_pts] - pts[(i - 1) % n_pts]
        elif i == 0:
            t = pts[1] - pts[0]
        elif i == n_pts - 1:
            t = pts[-1] - pts[-2]
        else:
            t1 = (pts[i] - pts[i - 1]).normalized()
            t2 = (pts[i + 1] - pts[i]).normalized()
            t = t1 + t2
            if t.length < 1e-5:
                t = t2
        tangents.append(t.normalized())

    # Initial orthonormal frame
    t0 = tangents[0]
    ref = Vector((0.0, 0.0, 1.0)) if abs(t0.z) < 0.9 else Vector((1.0, 0.0, 0.0))
    normal = t0.cross(ref).normalized()
    binormal = t0.cross(normal).normalized()

    rings: List[List[bmesh.types.BMVert]] = []
    arc_lens: List[float] = [0.0]
    for i in range(n_pts):
        if i > 0:
            arc_lens.append(arc_lens[-1] + (pts[i] - pts[i - 1]).length)
            prev_t = tangents[i - 1]
            cur_t = tangents[i]
            rot_axis = prev_t.cross(cur_t)
            if rot_axis.length > 1e-6:
                angle = prev_t.angle(cur_t)
                rot_m = Matrix.Rotation(angle, 3, rot_axis.normalized())
                normal = (rot_m @ normal).normalized()
                normal = (normal - cur_t * normal.dot(cur_t)).normalized()
            binormal = cur_t.cross(normal).normalized()
        ring: List[bmesh.types.BMVert] = []
        for s in range(sides):
            ang = 2.0 * math.pi * s / sides
            offset = (normal * math.cos(ang) + binormal * math.sin(ang)) * radius
            ring.append(bm.verts.new(pts[i] + offset))
        rings.append(ring)

    faces: List[bmesh.types.BMFace] = []
    seg_count = n_pts if closed else n_pts - 1
    for i in range(seg_count):
        ni = (i + 1) % n_pts
        u0 = arc_lens[i] * uv_scale_u
        u1 = (arc_lens[ni] if ni != 0 else (arc_lens[-1] + (pts[0] - pts[-1]).length)) * uv_scale_u
        for s in range(sides):
            ns = (s + 1) % sides
            v0 = s / sides
            v1 = (s + 1) / sides
            f = bm.faces.new((rings[i][s], rings[ni][s], rings[ni][ns], rings[i][ns]))
            f.smooth = True
            for loop, uv in zip(f.loops, ((u0, v0), (u1, v0), (u1, v1), (u0, v1))):
                loop[uv_layer].uv = uv
            faces.append(f)

    if cap_ends and not closed:
        f_start = bm.faces.new(list(reversed(rings[0])))
        f_start.smooth = False
        f_end = bm.faces.new(rings[-1])
        f_end.smooth = False
        for fc in (f_start, f_end):
            for s, loop in enumerate(fc.loops):
                ang = 2.0 * math.pi * s / sides
                loop[uv_layer].uv = (0.5 + 0.4 * math.cos(ang), 0.5 + 0.4 * math.sin(ang))
            faces.append(fc)

    return faces


def _add_tube_segment(
    bm: bmesh.types.BMesh,
    uv_layer,
    p0: Vec3,
    p1: Vec3,
    radius: float,
    sides: int = 12,
    cap_ends: bool = True,
) -> List[bmesh.types.BMFace]:
    return _add_tube_path(bm, uv_layer, [Vector(p0), Vector(p1)], radius, sides=sides, cap_ends=cap_ends)


def _add_loft_grid(
    bm: bmesh.types.BMesh,
    uv_layer,
    stations: Sequence[Sequence[Vector]],
    closed_u: bool = False,
    cap_start: bool = False,
    cap_end: bool = False,
    uv_scale_u: float = 0.85,
    uv_scale_v: float = 0.85,
) -> List[bmesh.types.BMFace]:
    """Loft a quad surface through stations[s][p] with true arc-length UVs."""
    n_s = len(stations)
    n_p = len(stations[0])
    verts: List[List[bmesh.types.BMVert]] = [
        [bm.verts.new(Vector(pt)) for pt in st] for st in stations
    ]
    # Compute cumulative arc length along stations (v) and profile (u)
    v_coords = [0.0]
    for s in range(1, n_s):
        c0 = sum((Vector(p) for p in stations[s - 1]), Vector()) / n_p
        c1 = sum((Vector(p) for p in stations[s]), Vector()) / n_p
        v_coords.append(v_coords[-1] + (c1 - c0).length)

    u_coords = [0.0]
    mid_st = stations[n_s // 2]
    for p in range(1, n_p):
        u_coords.append(u_coords[-1] + (Vector(mid_st[p]) - Vector(mid_st[p - 1])).length)
    u_close = u_coords[-1] + (Vector(mid_st[0]) - Vector(mid_st[-1])).length

    faces: List[bmesh.types.BMFace] = []
    p_end = n_p if closed_u else n_p - 1
    for s in range(n_s - 1):
        v0 = v_coords[s] * uv_scale_v
        v1 = v_coords[s + 1] * uv_scale_v
        for p in range(p_end):
            pn = (p + 1) % n_p
            u0 = u_coords[p] * uv_scale_u
            u1 = (u_close if pn == 0 else u_coords[pn]) * uv_scale_u
            f = bm.faces.new((verts[s][p], verts[s + 1][p], verts[s + 1][pn], verts[s][pn]))
            f.smooth = True
            for loop, uv in zip(f.loops, ((u0, v0), (u0, v1), (u1, v1), (u1, v0))):
                loop[uv_layer].uv = uv
            faces.append(f)

    if cap_start and closed_u:
        fs = bm.faces.new(list(reversed(verts[0])))
        _apply_box_uv(bm, uv_layer, [fs], scale=uv_scale_u)
        faces.append(fs)
    if cap_end and closed_u:
        fe = bm.faces.new(verts[-1])
        _apply_box_uv(bm, uv_layer, [fe], scale=uv_scale_u)
        faces.append(fe)

    return faces


def _add_mirrored_loft(
    bm: bmesh.types.BMesh,
    uv_layer,
    stations_pos_x: Sequence[Sequence[Vec3]],
    closed_u: bool = False,
    cap_start: bool = False,
    cap_end: bool = False,
    uv_scale_u: float = 0.85,
    uv_scale_v: float = 0.85,
) -> List[bmesh.types.BMFace]:
    """Loft right (+X) side AND mirrored left (-X) side cleanly with outward normals."""
    st_r = [[Vector(p) for p in st] for st in stations_pos_x]
    st_l = [[Vector((-p[0], p[1], p[2])) for p in reversed(st)] for st in stations_pos_x]
    faces_r = _add_loft_grid(bm, uv_layer, st_r, closed_u=closed_u, cap_start=cap_start, cap_end=cap_end, uv_scale_u=uv_scale_u, uv_scale_v=uv_scale_v)
    faces_l = _add_loft_grid(bm, uv_layer, st_l, closed_u=closed_u, cap_start=cap_start, cap_end=cap_end, uv_scale_u=uv_scale_u, uv_scale_v=uv_scale_v)
    all_f = faces_r + faces_l
    bmesh.ops.recalc_face_normals(bm, faces=all_f)
    return all_f


def _add_solid_thick_panel(
    bm: bmesh.types.BMesh,
    uv_layer,
    outer_stations: Sequence[Sequence[Vector]],
    thickness: float,
    normal_bias: Vector = Vector((0.0, 0.0, -1.0)),
    uv_scale: float = 0.9,
) -> List[bmesh.types.BMFace]:
    """Build a closed, manifold thickened sheet from an open outer station grid (fenders/hood/roof)."""
    n_s = len(outer_stations)
    n_p = len(outer_stations[0])
    # Compute smooth per-vertex offset direction using grid tangents (fallback bias)
    inner_stations: List[List[Vector]] = []
    for s in range(n_s):
        row_in: List[Vector] = []
        for p in range(n_p):
            p_cur = outer_stations[s][p]
            ds = outer_stations[min(s + 1, n_s - 1)][p] - outer_stations[max(s - 1, 0)][p]
            dp = outer_stations[s][min(p + 1, n_p - 1)] - outer_stations[s][max(p - 1, 0)]
            n = dp.cross(ds)
            if n.length < 1e-6:
                n = normal_bias.copy()
            else:
                n.normalize()
                if n.dot(normal_bias) < 0.0:
                    n = -n
            row_in.append(p_cur + n * thickness)
        inner_stations.append(row_in)

    # Combine into a closed ring per station: outer[0..n_p-1] + inner[n_p-1..0]
    closed_stations = [list(outer_stations[s]) + list(reversed(inner_stations[s])) for s in range(n_s)]
    faces = _add_loft_grid(
        bm, uv_layer, closed_stations, closed_u=True, cap_start=True, cap_end=True, uv_scale_u=uv_scale, uv_scale_v=uv_scale
    )
    bmesh.ops.recalc_face_normals(bm, faces=faces)
    return faces


def _add_mirrored_thick_panel(
    bm: bmesh.types.BMesh,
    uv_layer,
    outer_pos_x: Sequence[Sequence[Vec3]],
    thickness: float,
    normal_bias: Vec3 = (0.0, 0.0, -1.0),
    uv_scale: float = 0.9,
) -> None:
    st_r = [[Vector(p) for p in st] for st in outer_pos_x]
    _add_solid_thick_panel(bm, uv_layer, st_r, thickness, Vector(normal_bias), uv_scale)
    st_l = [[Vector((-p[0], p[1], p[2])) for p in st] for st in outer_pos_x]
    _add_solid_thick_panel(bm, uv_layer, st_l, thickness, Vector((-normal_bias[0], normal_bias[1], normal_bias[2])), uv_scale)


def _add_collar_ring(
    bm: bmesh.types.BMesh,
    uv_layer,
    center: Vector,
    axis: Vector,
    outer_r: float,
    length: float,
    sides: int = 12,
) -> None:
    ax = axis.normalized()
    p0 = center - ax * (length * 0.5)
    p1 = center + ax * (length * 0.5)
    _add_tube_path(bm, uv_layer, [p0, p1], outer_r, sides=sides, cap_ends=True)


def _add_disc_cylinder(
    bm: bmesh.types.BMesh,
    uv_layer,
    center: Vec3,
    axis: Vec3,
    radius: float,
    thickness: float,
    segments: int = 24,
    uv_scale: float = 2.0,
) -> List[bmesh.types.BMFace]:
    ax = Vector(axis).normalized()
    c = Vector(center)
    p0 = c - ax * (thickness * 0.5)
    p1 = c + ax * (thickness * 0.5)
    faces = _add_tube_path(bm, uv_layer, [p0, p1], radius, sides=segments, cap_ends=True, uv_scale_u=uv_scale)
    # Give circular end caps planar radial UVs so LED lenses & brake discs look crisp!
    ref = Vector((0.0, 0.0, 1.0)) if abs(ax.z) < 0.9 else Vector((1.0, 0.0, 0.0))
    u_vec = ax.cross(ref).normalized()
    v_vec = ax.cross(u_vec).normalized()
    for f in faces:
        if len(f.verts) > 4:
            for loop in f.loops:
                d = loop.vert.co - c
                uu = 0.5 + d.dot(u_vec) / max(radius * 2.0, 1e-5)
                vv = 0.5 + d.dot(v_vec) / max(radius * 2.0, 1e-5)
                loop[uv_layer].uv = (uu, vv)
    return faces


def _make_mesh_object(
    name: str,
    bm: bmesh.types.BMesh,
    material: bpy.types.Material,
    collection: bpy.types.Collection,
    sharp_angle_deg: float = 46.0,
    weighted_normals: bool = True,
) -> bpy.types.Object:
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
    threshold = math.radians(sharp_angle_deg)
    for f in bm.faces:
        f.smooth = True
    for e in bm.edges:
        if len(e.link_faces) == 2:
            e.smooth = e.calc_face_angle(0.0) < threshold
        else:
            e.smooth = False

    mesh = bpy.data.meshes.new(name)
    bm.to_mesh(mesh)
    bm.free()
    if not mesh.uv_layers:
        mesh.uv_layers.new(name="UVMap")
    else:
        mesh.uv_layers[0].name = "UVMap"
    mesh.materials.append(material)

    obj = bpy.data.objects.new(name, mesh)
    collection.objects.link(obj)
    if weighted_normals:
        mod = obj.modifiers.new(name="WeightedNormal", type="WEIGHTED_NORMAL")
        mod.mode = "FACE_AREA"
        mod.weight = 50
        mod.keep_sharp = True
        mod.use_face_influence = False
    return obj


# ---------------------------------------------------------------------------
# Sub-Assembly Builders
# ---------------------------------------------------------------------------
def build_chassis_and_bumpers(
    mats: Dict[str, bpy.types.Material], col: bpy.types.Collection
) -> List[bpy.types.Object]:
    """Lower chassis tub, rock sliders, ribbed skid plates, rear diffuser, bull bars, tow hooks, exhaust."""
    bm_g = bmesh.new()
    uv_g = bm_g.loops.layers.uv.new("UVMap")
    bm_a = bmesh.new()
    uv_a = bm_a.loops.layers.uv.new("UVMap")
    bm_al = bmesh.new()
    uv_al = bm_al.loops.layers.uv.new("UVMap")

    # Sculpted closed chassis tub lofted from rear axle bulkhead (-1.68) to front bulkhead (+1.68)
    # Station tuple: (y, half_w_bot, half_w_mid, z_bot, z_mid, z_top)
    tub_profile = [
        (-1.66, 0.28, 0.38, 0.48, 0.62, 0.78),
        (-1.38, 0.30, 0.38, 0.40, 0.56, 0.76),  # rear differential pinch
        (-0.88, 0.42, 0.58, 0.37, 0.49, 0.68),  # cabin rear flare
        (-0.40, 0.52, 0.64, 0.36, 0.46, 0.60),  # cabin floor under seats
        (0.42,  0.52, 0.63, 0.36, 0.46, 0.62),  # footwell
        (0.86,  0.40, 0.52, 0.38, 0.50, 0.70),  # front bulkhead taper
        (1.38,  0.29, 0.36, 0.41, 0.57, 0.74),  # front differential pinch
        (1.70,  0.27, 0.35, 0.49, 0.64, 0.76),  # front nose core
    ]
    tub_stations: List[List[Vector]] = []
    for y, hwb, hwm, zb, zm, zt in tub_profile:
        # 8-point chamfered octagon cross-section CCW when viewed from +Y
        ring = [
            Vector((hwb * 0.75, y, zb)),
            Vector((hwb, y, zb + 0.04)),
            Vector((hwm, y, zm)),
            Vector((hwm * 0.90, y, zt)),
            Vector((-hwm * 0.90, y, zt)),
            Vector((-hwm, y, zm)),
            Vector((-hwb, y, zb + 0.04)),
            Vector((-hwb * 0.75, y, zb)),
        ]
        tub_stations.append(ring)
    _add_loft_grid(bm_g, uv_g, tub_stations, closed_u=True, cap_start=True, cap_end=True, uv_scale_u=0.9, uv_scale_v=0.9)

    # Angled front skid plate (y = 0.98 -> 1.94, high approach angle)
    skid_f = [
        [Vector((-0.34, 0.98, 0.37)), Vector((0.0, 0.98, 0.355)), Vector((0.34, 0.98, 0.37))],
        [Vector((-0.32, 1.48, 0.40)), Vector((0.0, 1.48, 0.385)), Vector((0.32, 1.48, 0.40))],
        [Vector((-0.30, 1.94, 0.62)), Vector((0.0, 1.96, 0.605)), Vector((0.30, 1.94, 0.62))],
    ]
    _add_solid_thick_panel(bm_al, uv_al, skid_f, thickness=0.026, normal_bias=Vector((0.0, 0.0, 1.0)), uv_scale=1.2)
    # 3 stamped skid-plate stiffening ribs
    for rx in (-0.17, 0.0, 0.17):
        _add_tube_segment(bm_g, uv_g, (rx, 1.06, 0.365), (rx, 1.90, 0.605), radius=0.011, sides=6)

    # Rear skid plate / aero diffuser (y = -1.00 -> -1.88)
    skid_r = [
        [Vector((-0.36, -1.00, 0.38)), Vector((0.0, -1.00, 0.37)), Vector((0.36, -1.00, 0.38))],
        [Vector((-0.38, -1.48, 0.44)), Vector((0.0, -1.48, 0.42)), Vector((0.38, -1.48, 0.44))],
        [Vector((-0.40, -1.88, 0.64)), Vector((0.0, -1.90, 0.62)), Vector((0.40, -1.88, 0.64))],
    ]
    _add_solid_thick_panel(bm_g, uv_g, skid_r, thickness=0.028, normal_bias=Vector((0.0, 0.0, 1.0)), uv_scale=1.1)
    # 4 vertical diffuser strakes underneath rear skid plate
    for sx in (-0.28, -0.10, 0.10, 0.28):
        fin = [
            Vector((sx, -1.25, 0.42)),
            Vector((sx, -1.86, 0.62)),
            Vector((sx, -1.86, 0.50)),
            Vector((sx, -1.30, 0.38)),
        ]
        _add_solid_thick_panel(bm_g, uv_g, [fin[:2], [fin[3], fin[2]]], thickness=0.018, normal_bias=Vector((1.0, 0.0, 0.0)), uv_scale=1.5)

    # Tubular side rock sliders / nerf bars (both flanks)
    for side in (-1.0, 1.0):
        slider_pts = _fillet_polyline([
            Vector((side * 0.56, 0.78, 0.44)),
            Vector((side * 0.75, 0.66, 0.43)),
            Vector((side * 0.77, -0.68, 0.43)),
            Vector((side * 0.58, -0.82, 0.45)),
        ], radius=0.08, segs=4)
        _add_tube_path(bm_g, uv_g, slider_pts, radius=0.024, sides=10)
        # Upper rub rail kicking slightly upward toward rear wheel arch
        rub_pts = _fillet_polyline([
            Vector((side * 0.62, 0.72, 0.55)),
            Vector((side * 0.80, 0.58, 0.52)),
            Vector((side * 0.82, -0.66, 0.56)),
            Vector((side * 0.62, -0.80, 0.60)),
        ], radius=0.07, segs=3)
        _add_tube_path(bm_g, uv_g, rub_pts, radius=0.018, sides=10)
        # Outrigger cross-struts tying slider into chassis tub
        for oy in (-0.54, 0.0, 0.50):
            _add_tube_segment(bm_g, uv_g, (side * 0.54, oy, 0.43), (side * 0.76, oy, 0.43), radius=0.018, sides=8)
            _add_tube_segment(bm_g, uv_g, (side * 0.76, oy, 0.43), (side * 0.81, oy, 0.54), radius=0.014, sides=8)

    # Front pre-runner tubular bull-bar bumper (reaches y ~ +2.07)
    bull_main = _fillet_polyline([
        Vector((-0.44, 1.82, 0.66)),
        Vector((-0.37, 2.02, 0.66)),
        Vector((0.37, 2.02, 0.66)),
        Vector((0.44, 1.82, 0.66)),
    ], radius=0.09, segs=4)
    _add_tube_path(bm_g, uv_g, bull_main, radius=0.026, sides=12)
    bull_top = _fillet_polyline([
        Vector((-0.46, 1.78, 0.74)),
        Vector((-0.30, 2.06, 0.745)),
        Vector((0.30, 2.06, 0.745)),
        Vector((0.46, 1.78, 0.74)),
    ], radius=0.08, segs=4)
    _add_tube_path(bm_g, uv_g, bull_top, radius=0.020, sides=10)
    # Bull-bar diagonal gussets + center cross plate + tow hooks
    for side in (-1.0, 1.0):
        _add_tube_segment(bm_g, uv_g, (side * 0.28, 1.98, 0.66), (side * 0.26, 2.04, 0.745), radius=0.017, sides=8)
        _add_tube_segment(bm_g, uv_g, (side * 0.34, 1.80, 0.62), (side * 0.34, 1.98, 0.66), radius=0.020, sides=8)
        # Anodized red recovery tow shackle loop
        _add_beveled_box(bm_a, uv_a, (side * 0.28, 1.99, 0.61), (0.042, 0.095, 0.056), bevel_offset=0.008)
        _add_tube_path(
            bm_a, uv_a,
            [Vector((side * 0.28, 2.02, 0.59)), Vector((side * 0.28, 2.085, 0.59)), Vector((side * 0.28, 2.085, 0.63)), Vector((side * 0.28, 2.02, 0.63))],
            radius=0.011, sides=8,
        )

    # Rear tubular bash bumper + twin tow hooks (reaches y ~ -2.07)
    rear_bar = _fillet_polyline([
        Vector((-0.50, -1.78, 0.70)),
        Vector((-0.44, -2.01, 0.70)),
        Vector((0.44, -2.01, 0.70)),
        Vector((0.50, -1.78, 0.70)),
    ], radius=0.09, segs=4)
    _add_tube_path(bm_g, uv_g, rear_bar, radius=0.025, sides=12)
    rear_top = _fillet_polyline([
        Vector((-0.46, -1.80, 0.88)),
        Vector((-0.38, -2.04, 0.86)),
        Vector((0.38, -2.04, 0.86)),
        Vector((0.46, -1.80, 0.88)),
    ], radius=0.08, segs=4)
    _add_tube_path(bm_g, uv_g, rear_top, radius=0.020, sides=10)
    for side in (-1.0, 1.0):
        _add_tube_segment(bm_g, uv_g, (side * 0.34, -2.01, 0.70), (side * 0.32, -2.03, 0.86), radius=0.017, sides=8)
        _add_beveled_box(bm_a, uv_a, (side * 0.34, -2.00, 0.65), (0.042, 0.085, 0.052), bevel_offset=0.008)
        # Twin angled machined alloy exhaust tips exiting rear bash zone
        _add_tube_path(bm_al, uv_al, [Vector((side * 0.21, -1.68, 0.75)), Vector((side * 0.23, -2.08, 0.78))], radius=0.042, sides=14)
        # Hollow dark inner exhaust core cap so tips look deep
        _add_disc_cylinder(bm_g, uv_g, (side * 0.23, -2.082, 0.78), (0.0, -1.0, 0.08), radius=0.032, thickness=0.01, segments=12)

    # Front and rear differential housings (visible between A-arms!)
    _add_beveled_box(bm_g, uv_g, (0.0, FRONT_AXLE_Y, AXLE_Z), (0.28, 0.28, 0.22), bevel_offset=0.04, bevel_segments=2)
    _add_beveled_box(bm_g, uv_g, (0.0, REAR_AXLE_Y, AXLE_Z), (0.30, 0.32, 0.24), bevel_offset=0.045, bevel_segments=2)

    # Subtle rear engine valve covers & intake plenum peeking inside rear engine bay
    for side in (-1.0, 1.0):
        _add_beveled_box(bm_al, uv_al, (side * 0.21, -1.16, 0.90), (0.14, 0.42, 0.14), rot_euler=(0.0, side * 0.32, 0.0), bevel_offset=0.02)
        _add_beveled_box(bm_a, uv_a, (side * 0.22, -1.16, 0.98), (0.09, 0.36, 0.035), rot_euler=(0.0, side * 0.32, 0.0), bevel_offset=0.006)
        _add_tube_segment(bm_al, uv_al, (side * 0.24, -1.36, 0.96), (side * 0.22, -1.78, 0.80), radius=0.026, sides=10)

    return [
        _make_mesh_object("Chassis_Gunmetal", bm_g, mats["gunmetal"], col, sharp_angle_deg=44.0),
        _make_mesh_object("Chassis_Alloy", bm_al, mats["alloy"], col, sharp_angle_deg=48.0),
        _make_mesh_object("Chassis_Accents", bm_a, mats["accent"], col, sharp_angle_deg=48.0),
    ]


def build_body_shell(
    mats: Dict[str, bpy.types.Material], col: bpy.types.Collection
) -> List[bpy.types.Object]:
    """Sculpted aerodynamic burnt-orange body panels, chamfered fenders, hood scoop, engine shroud, roof, windshield."""
    bm_p = bmesh.new()  # painted desert-ochre metallic chassis
    uv_p = bm_p.loops.layers.uv.new("UVMap")
    bm_g = bmesh.new()  # gunmetal trim, louvers, windshield frame, intakes
    uv_g = bm_g.loops.layers.uv.new("UVMap")
    bm_al = bmesh.new()  # hood pins, latches
    uv_al = bm_al.loops.layers.uv.new("UVMap")

    # 1. Sculpted aerodynamic nose & hood with central raised power dome (y = 0.56 -> 1.88)
    # Each station has symmetric cross-section points from x=0 out to side fender seam
    hood_y = [0.56, 0.88, 1.24, 1.56, 1.82, 1.90]
    hood_params = [
        # (half_w, z_center, z_dome_edge, z_shoulder, z_flank)
        (0.56, 0.985, 0.975, 0.955, 0.84),
        (0.53, 0.975, 0.960, 0.935, 0.81),
        (0.49, 0.950, 0.925, 0.895, 0.77),
        (0.45, 0.910, 0.882, 0.855, 0.74),
        (0.40, 0.850, 0.825, 0.805, 0.70),
        (0.36, 0.790, 0.772, 0.760, 0.67),
    ]
    hood_outer_r: List[List[Vec3]] = []
    for y, (hw, zc, zd, zs, zf) in zip(hood_y, hood_params):
        # Center -> dome ridge -> crease -> shoulder -> lower flank
        hood_outer_r.append([
            (0.0, y, zc),
            (hw * 0.34, y, zd),
            (hw * 0.52, y, zs - 0.008),
            (hw * 0.86, y, zs),
            (hw, y, zf),
        ])
    # Full symmetric hood surface (left to right)
    hood_full: List[List[Vector]] = []
    for row in hood_outer_r:
        left_part = [Vector((-p[0], p[1], p[2])) for p in reversed(row[1:])]
        right_part = [Vector(p) for p in row]
        hood_full.append(left_part + right_part)
    _add_solid_thick_panel(bm_p, uv_p, hood_full, thickness=0.038, normal_bias=Vector((0.0, 0.0, -1.0)), uv_scale=0.85)

    # Front nose radiator fascia & slatted gunmetal grille
    _add_beveled_box(bm_g, uv_g, (0.0, 1.875, 0.72), (0.64, 0.08, 0.16), rot_euler=(0.18, 0.0, 0.0), bevel_offset=0.012)
    for gi in range(4):
        gz = 0.665 + gi * 0.036
        _add_beveled_box(bm_g, uv_g, (0.0, 1.915 - gi * 0.006, gz), (0.52, 0.03, 0.014), rot_euler=(0.18, 0.0, 0.0), bevel_offset=0.003)

    # 2. Raised Louvered Hood Scoop (gunmetal insert + 5 angled louver vents + alloy latch pins)
    scoop_stations = [
        [Vector((-0.21, 0.90, 0.965)), Vector((-0.17, 0.90, 1.032)), Vector((0.17, 0.90, 1.032)), Vector((0.21, 0.90, 0.965))],
        [Vector((-0.19, 1.24, 0.942)), Vector((-0.15, 1.24, 1.005)), Vector((0.15, 1.24, 1.005)), Vector((0.19, 1.24, 0.942))],
        [Vector((-0.16, 1.54, 0.896)), Vector((-0.13, 1.54, 0.940)), Vector((0.13, 1.54, 0.940)), Vector((0.16, 1.54, 0.896))],
    ]
    _add_solid_thick_panel(bm_g, uv_g, scoop_stations, thickness=0.025, normal_bias=Vector((0.0, 0.0, -1.0)), uv_scale=1.2)
    # 5 angled louver blades across scoop
    for li in range(5):
        t = li / 4.0
        ly = 0.98 + t * 0.44
        lz = 1.028 - t * 0.072
        lw = 0.30 - t * 0.06
        _add_beveled_box(bm_p, uv_p, (0.0, ly, lz), (lw, 0.055, 0.014), rot_euler=(0.30, 0.0, 0.0), bevel_offset=0.004)
    # Twin hood latch pins on front nose shoulders
    for side in (-1.0, 1.0):
        _add_disc_cylinder(bm_al, uv_al, (side * 0.27, 1.66, 0.875), (0.0, -0.22, 1.0), radius=0.020, thickness=0.016, segments=12)
        _add_disc_cylinder(bm_g, uv_g, (side * 0.27, 1.66, 0.868), (0.0, -0.22, 1.0), radius=0.032, thickness=0.010, segments=12)

    # 3. Chamfered Front Fenders (high-clearance Baja trophy half-arch exposing coilover suspension!)
    f_arch_angs = np.linspace(math.radians(38.0), math.radians(146.0), 9)
    f_fender_r: List[List[Vec3]] = []
    for idx, ang in enumerate(f_arch_angs):
        ca, sa = math.cos(ang), math.sin(ang)
        t_end = math.sin(math.pi * idx / (len(f_arch_angs) - 1))  # 0 at tips, 1 at crest
        r_in = 0.56
        y_base = FRONT_AXLE_Y + ca * r_in
        z_base = AXLE_Z + sa * r_in
        flare = 0.87 + 0.10 * t_end  # tapered sculpted tips
        f_fender_r.append([
            (0.40, y_base - 0.015 * ca, max(0.76, z_base - 0.02)),
            (0.66, y_base, z_base + 0.035),
            (flare * 0.90, y_base + 0.01 * ca, z_base + 0.012),
            (flare, y_base + 0.015 * ca, z_base - 0.038),
        ])
    _add_mirrored_thick_panel(bm_p, uv_p, f_fender_r, thickness=0.032, normal_bias=(0.0, 0.0, -1.0), uv_scale=0.9)
    # Dark gunmetal outer fender arch lip trim hugging outer rim cleanly
    f_trim_r = [[(p[0] + 0.008, p[1], p[2] - 0.012) for p in row[2:]] for row in f_fender_r]
    _add_mirrored_thick_panel(bm_g, uv_g, f_trim_r, thickness=0.022, normal_bias=(-1.0, 0.0, -0.5), uv_scale=1.2)
    # Integrated sculpted headlight cheek cowls behind nose (leaves round headlights 100% unobstructed!)
    for side in (-1.0, 1.0):
        _add_beveled_box(bm_p, uv_p, (side * 0.36, 1.70, 0.775), (0.18, 0.22, 0.095), rot_euler=(-0.18, 0.0, side * 0.12), bevel_offset=0.020, bevel_segments=1)

    # 4. Sculpted Side Pods / Door Sills (low aggressive dip, tapering seamlessly under rear fender arch!)
    side_y = [-0.94, -0.62, -0.24, 0.16, 0.52, 0.86]
    side_params = [
        # (x_in, x_mid, x_out, z_bot, z_mid, z_top)
        (0.45, 0.64, 0.78, 0.49, 0.70, 0.88),  # tucks cleanly into rear haunch!
        (0.48, 0.70, 0.83, 0.46, 0.67, 0.84),
        (0.52, 0.70, 0.80, 0.44, 0.62, 0.74),  # low-cut open door waist
        (0.52, 0.69, 0.79, 0.44, 0.63, 0.75),
        (0.50, 0.67, 0.77, 0.46, 0.68, 0.86),  # rises toward front cowl
        (0.44, 0.60, 0.71, 0.50, 0.72, 0.88),  # meets front fender/cowl
    ]
    side_r: List[List[Vec3]] = []
    for y, (xi, xm, xo, zb, zm, zt) in zip(side_y, side_params):
        side_r.append([
            (xi, y, zt),
            (xm, y, zt - 0.018),
            (xo, y, zm + 0.04),
            (xo * 0.94, y, zb + 0.04),
            (xm * 0.90, y, zb),
        ])
    _add_mirrored_thick_panel(bm_p, uv_p, side_r, thickness=0.036, normal_bias=(-1.0, 0.0, 0.0), uv_scale=0.9)
    # Matte gunmetal two-tone lower rocker skirt strip + flush molded side radiator vents
    for side in (-1.0, 1.0):
        _add_beveled_box(bm_g, uv_g, (side * 0.74, -0.04, 0.485), (0.095, 1.56, 0.068), bevel_offset=0.012)
        # Flush molded side air-intake scoop tucked cleanly into flank slope
        _add_beveled_box(bm_g, uv_g, (side * 0.79, -0.58, 0.74), (0.065, 0.34, 0.14), rot_euler=(0.06, 0.0, -side * 0.04), bevel_offset=0.010)
        for vi in range(3):
            vz = 0.695 + vi * 0.042
            _add_beveled_box(bm_g, uv_g, (side * 0.822, -0.58, vz), (0.022, 0.28, 0.011), rot_euler=(0.06, 0.0, -side * 0.04), bevel_offset=0.002)

    # 5. Chamfered Rear Fenders / Muscular Haunches (high-clearance tapered trophy arch!)
    r_arch_angs = np.linspace(math.radians(38.0), math.radians(148.0), 9)
    r_fender_r: List[List[Vec3]] = []
    for idx, ang in enumerate(r_arch_angs):
        ca, sa = math.cos(ang), math.sin(ang)
        t_end = math.sin(math.pi * idx / (len(r_arch_angs) - 1))
        r_in = 0.58
        y_base = REAR_AXLE_Y + ca * r_in
        z_base = AXLE_Z + sa * r_in
        flare = 0.89 + 0.105 * t_end
        r_fender_r.append([
            (0.42, y_base, max(0.76, z_base - 0.02)),
            (0.68, y_base, z_base + 0.045),
            (flare * 0.90, y_base + 0.01 * ca, z_base + 0.016),
            (flare, y_base + 0.015 * ca, z_base - 0.040),
        ])
    _add_mirrored_thick_panel(bm_p, uv_p, r_fender_r, thickness=0.034, normal_bias=(0.0, 0.0, -1.0), uv_scale=0.9)
    r_trim_r = [[(p[0] + 0.008, p[1], p[2] - 0.014) for p in row[2:]] for row in r_fender_r]
    _add_mirrored_thick_panel(bm_g, uv_g, r_trim_r, thickness=0.024, normal_bias=(-1.0, 0.0, -0.5), uv_scale=1.2)

    # 6. Rear Engine Shroud & Fastback Louvered Deck (y = -0.66 -> -1.84)
    shroud_y = [-0.66, -0.96, -1.32, -1.62, -1.84]
    shroud_params = [
        # (hw_top, hw_side, z_center, z_edge, z_side)
        (0.46, 0.62, 1.32, 1.24, 0.98),
        (0.43, 0.58, 1.24, 1.16, 0.96),
        (0.39, 0.53, 1.14, 1.08, 0.92),
        (0.38, 0.49, 1.06, 1.02, 0.89),
        (0.42, 0.48, 1.01, 0.99, 0.88),
    ]
    shroud_full: List[List[Vector]] = []
    for y, (hwt, hws, zc, ze, zs) in zip(shroud_y, shroud_params):
        row = [
            (-hws, y, zs),
            (-hwt, y, ze),
            (-hwt * 0.48, y, zc),
            (0.0, y, zc + 0.015),
            (hwt * 0.48, y, zc),
            (hwt, y, ze),
            (hws, y, zs),
        ]
        shroud_full.append([Vector(p) for p in row])
    _add_solid_thick_panel(bm_p, uv_p, shroud_full, thickness=0.036, normal_bias=Vector((0.0, 0.0, -1.0)), uv_scale=0.85)
    # Recessed dark rear engine louver bay + 6 proud angled heat-extraction slats
    _add_beveled_box(bm_g, uv_g, (0.0, -1.24, 1.158), (0.46, 0.72, 0.036), rot_euler=(0.275, 0.0, 0.0), bevel_offset=0.008)
    for li in range(6):
        t = li / 5.0
        ly = -0.94 - t * 0.58
        lz = 1.278 - t * 0.168
        _add_beveled_box(bm_p, uv_p, (0.0, ly, lz), (0.41, 0.062, 0.016), rot_euler=(0.48, 0.0, 0.0), bevel_offset=0.003)

    # Rear rally deck lip spoiler + twin chamfered pylons & sleek endplates
    _add_beveled_box(bm_p, uv_p, (0.0, -1.78, 1.155), (0.96, 0.23, 0.032), rot_euler=(-0.18, 0.0, 0.0), bevel_offset=0.008, bevel_segments=1)
    for side in (-1.0, 1.0):
        # Spoiler pylons anchored solidly into rear engine shroud deck
        _add_beveled_box(bm_g, uv_g, (side * 0.28, -1.73, 1.07), (0.030, 0.15, 0.17), rot_euler=(0.12, 0.0, 0.0), bevel_offset=0.005)
        # Sleek compact chamfered wing endplates aligned cleanly with wing blade
        _add_beveled_box(bm_g, uv_g, (side * 0.49, -1.78, 1.158), (0.020, 0.27, 0.105), rot_euler=(-0.18, 0.0, 0.0), bevel_offset=0.005)

    # Rear vertical taillight fascia panel (gunmetal backing slab)
    _add_beveled_box(bm_g, uv_g, (0.0, -1.825, 0.94), (0.94, 0.075, 0.145), bevel_offset=0.012)

    # 7. Sleek Curved Roof Canopy Panel + dark matte gunmetal inner headliner
    roof_y = [-0.66, -0.32, 0.02, 0.30]
    roof_params = [
        (0.54, 1.565, 1.535),
        (0.54, 1.605, 1.570),
        (0.53, 1.605, 1.570),
        (0.51, 1.575, 1.545),
    ]
    roof_full: List[List[Vector]] = []
    liner_full: List[List[Vector]] = []
    for y, (hw, zc, ze) in zip(roof_y, roof_params):
        row = [
            Vector((-hw, y, ze)),
            Vector((-hw * 0.52, y, zc - 0.006)),
            Vector((-0.14, y, zc + 0.008)),
            Vector((0.0, y, zc + 0.016)),
            Vector((0.14, y, zc + 0.008)),
            Vector((hw * 0.52, y, zc - 0.006)),
            Vector((hw, y, ze)),
        ]
        roof_full.append(row)
        liner_full.append([Vector((p.x * 0.96, p.y, p.z - 0.028)) for p in row])
    _add_solid_thick_panel(bm_p, uv_p, roof_full, thickness=0.024, normal_bias=Vector((0.0, 0.0, -1.0)), uv_scale=0.9)
    _add_solid_thick_panel(bm_g, uv_g, liner_full, thickness=0.014, normal_bias=Vector((0.0, 0.0, -1.0)), uv_scale=1.1)
    # Center roof scoop intake blister for cockpit air!
    _add_beveled_box(bm_g, uv_g, (0.0, -0.18, 1.63), (0.28, 0.38, 0.052), rot_euler=(-0.06, 0.0, 0.0), bevel_offset=0.012)
    _add_beveled_box(bm_g, uv_g, (0.0, 0.005, 1.632), (0.22, 0.03, 0.034), bevel_offset=0.004)

    # 8. Sloped Windshield Frame + Slim Smoked Visor Brow + Side Mirrors
    # Lower cowl frame bar + upper header bar + left/right A-pillar trim + center mullion
    _add_beveled_box(bm_g, uv_g, (0.0, 0.58, 0.995), (1.08, 0.08, 0.055), rot_euler=(-0.48, 0.0, 0.0), bevel_offset=0.010)
    _add_beveled_box(bm_g, uv_g, (0.0, 0.28, 1.545), (1.00, 0.08, 0.055), rot_euler=(-0.50, 0.0, 0.0), bevel_offset=0.010)
    # Slim smoked polycarbonate upper sun-visor deflector (keeps lower cockpit 100% open & visible!)
    _add_beveled_box(bm_g, uv_g, (0.0, 0.325, 1.475), (0.98, 0.018, 0.145), rot_euler=(-0.52, 0.0, 0.0), bevel_offset=0.005)
    # Center slim wiper / gusset mullion
    _add_tube_segment(bm_g, uv_g, (0.0, 0.57, 1.00), (0.0, 0.28, 1.54), radius=0.011, sides=8)
    # Side mirrors on A-pillar mounts
    for side in (-1.0, 1.0):
        _add_tube_segment(bm_g, uv_g, (side * 0.55, 0.52, 1.07), (side * 0.72, 0.48, 1.11), radius=0.014, sides=8)
        _add_beveled_box(bm_g, uv_g, (side * 0.76, 0.47, 1.12), (0.12, 0.075, 0.085), rot_euler=(0.0, 0.0, side * 0.18), bevel_offset=0.014, bevel_segments=2)
        _add_beveled_box(bm_al, uv_al, (side * 0.76, 0.432, 1.12), (0.095, 0.012, 0.065), rot_euler=(0.0, 0.0, side * 0.18), bevel_offset=0.002)

    return [
        _make_mesh_object("Body_PaintedOchre", bm_p, mats["chassis"], col, sharp_angle_deg=42.0),
        _make_mesh_object("Body_TrimGunmetal", bm_g, mats["gunmetal"], col, sharp_angle_deg=44.0),
        _make_mesh_object("Body_HardwareAlloy", bm_al, mats["alloy"], col, sharp_angle_deg=50.0),
    ]


def build_roll_cage_and_lightbar(
    mats: Dict[str, bpy.types.Material], col: bpy.types.Collection
) -> List[bpy.types.Object]:
    """Full welded tubular steel roll cage with cross-bracing, gussets, and 6-pod roof LED light bar."""
    bm_g = bmesh.new()
    uv_g = bm_g.loops.layers.uv.new("UVMap")
    bm_al = bmesh.new()
    uv_al = bm_al.loops.layers.uv.new("UVMap")
    bm_l = bmesh.new()
    uv_l = bm_l.loops.layers.uv.new("UVMap")

    main_r = 0.026
    brace_r = 0.020

    # Sweeping Left & Right continuous exoskeleton rails (front tower -> A-pillar -> roof -> fastback -> rear tower)
    for side in (-1.0, 1.0):
        rail = _fillet_polyline([
            Vector((side * 0.36, 1.66, 0.72)),   # front bumper core tie-in
            Vector((side * 0.39, 1.38, 0.91)),   # front shock tower node
            Vector((side * 0.49, 0.88, 0.94)),   # cowl shoulder
            Vector((side * 0.56, 0.59, 0.99)),   # A-pillar base
            Vector((side * 0.52, 0.27, 1.56)),   # A-pillar top / windshield corner
            Vector((side * 0.54, -0.66, 1.56)),  # B-pillar top / roof rear
            Vector((side * 0.46, -1.32, 1.15)),  # fastback mid node
            Vector((side * 0.40, -1.78, 0.90)),  # rear bash bar node
        ], radius=0.14, segs=4)
        _add_tube_path(bm_g, uv_g, rail, radius=main_r, sides=12)

        # B-pillar hoop leg down to cabin rock rail
        b_leg = _fillet_polyline([
            Vector((side * 0.54, -0.66, 1.56)),
            Vector((side * 0.59, -0.69, 1.06)),
            Vector((side * 0.58, -0.62, 0.52)),
        ], radius=0.12, segs=3)
        _add_tube_path(bm_g, uv_g, b_leg, radius=main_r, sides=12)

        # Front A-pillar downward leg into chassis tub
        _add_tube_segment(bm_g, uv_g, (side * 0.56, 0.59, 0.99), (side * 0.53, 0.56, 0.52), radius=main_r, sides=12)

        # Side door safety bar (low hip protection so open cockpit still looks open & readable!)
        _add_tube_segment(bm_g, uv_g, (side * 0.54, 0.56, 0.68), (side * 0.59, -0.66, 0.74), radius=brace_r, sides=10)

        # Rear shock tower diagonal leg tying rear shock mount cleanly into B-pillar!
        _add_tube_segment(bm_g, uv_g, (side * 0.58, -0.69, 1.06), (side * 0.40, REAR_AXLE_Y + 0.06, 1.00), radius=brace_r, sides=10)
        _add_tube_segment(bm_g, uv_g, (side * 0.40, REAR_AXLE_Y + 0.06, 1.00), (side * 0.36, REAR_AXLE_Y - 0.14, 0.66), radius=brace_r, sides=10)
        # Front shock tower leg into chassis tub
        _add_tube_segment(bm_g, uv_g, (side * 0.39, FRONT_AXLE_Y - 0.06, 0.90), (side * 0.34, FRONT_AXLE_Y - 0.12, 0.58), radius=brace_r, sides=10)
        _add_tube_segment(bm_g, uv_g, (side * 0.39, FRONT_AXLE_Y - 0.06, 0.90), (side * 0.34, FRONT_AXLE_Y + 0.16, 0.66), radius=brace_r, sides=10)

        # Welded collar clamp rings at key cage joints for real motorsport fabrication detail
        for jp, ax in [
            (Vector((side * 0.56, 0.59, 0.99)), Vector((0.0, -0.4, 0.9))),
            (Vector((side * 0.52, 0.27, 1.56)), Vector((0.0, 1.0, 0.0))),
            (Vector((side * 0.54, -0.66, 1.56)), Vector((0.0, 0.0, 1.0))),
            (Vector((side * 0.39, 1.38, 0.91)), Vector((0.0, 1.0, 0.0))),
        ]:
            _add_collar_ring(bm_al, uv_al, jp, ax, outer_r=0.032, length=0.045, sides=10)

    # Transverse crossbars
    _add_tube_segment(bm_g, uv_g, (-0.39, 1.38, 0.91), (0.39, 1.38, 0.91), radius=brace_r, sides=10)  # front shock brace
    _add_tube_segment(bm_g, uv_g, (-0.56, 0.59, 0.98), (0.56, 0.59, 0.98), radius=brace_r, sides=10)  # dash cowl bar
    _add_tube_segment(bm_g, uv_g, (-0.52, 0.27, 1.56), (0.52, 0.27, 1.56), radius=main_r, sides=12)   # windshield header
    _add_tube_segment(bm_g, uv_g, (-0.54, -0.66, 1.56), (0.54, -0.66, 1.56), radius=main_r, sides=12) # B-pillar header
    _add_tube_segment(bm_g, uv_g, (-0.58, -0.69, 0.98), (0.58, -0.69, 0.98), radius=brace_r, sides=10) # seat harness bar!
    _add_tube_segment(bm_g, uv_g, (-0.40, -1.32, 1.00), (0.40, -1.32, 1.00), radius=brace_r, sides=10) # rear shock brace
    _add_tube_segment(bm_g, uv_g, (-0.40, -1.78, 0.90), (0.40, -1.78, 0.90), radius=brace_r, sides=10) # rear tail bar

    # Roof V-bracing under canopy
    _add_tube_segment(bm_g, uv_g, (-0.52, 0.25, 1.55), (0.0, -0.65, 1.55), radius=0.017, sides=8)
    _add_tube_segment(bm_g, uv_g, (0.52, 0.25, 1.55), (0.0, -0.65, 1.55), radius=0.017, sides=8)
    # Rear fastback X-bracing behind cockpit (visible classic rally cage signature!)
    _add_tube_segment(bm_g, uv_g, (-0.54, -0.66, 1.55), (0.45, -1.32, 1.15), radius=0.018, sides=8)
    _add_tube_segment(bm_g, uv_g, (0.54, -0.66, 1.55), (-0.45, -1.32, 1.15), radius=0.018, sides=8)
    _add_tube_segment(bm_g, uv_g, (-0.57, -0.69, 1.02), (0.57, -0.69, 1.48), radius=0.016, sides=8)

    # Rear roof antenna whip (tiny sleek desert comms antenna!)
    _add_tube_segment(bm_g, uv_g, (0.36, -0.64, 1.58), (0.39, -0.78, 1.74), radius=0.006, sides=6)

    # Roof Light Bar (mounted right at z ~ 1.66..1.74 -> total vehicle height ~1.74 m!)
    bar_y = 0.255
    bar_z = 1.675
    for side in (-1.0, 1.0):
        # Twin angled mounting brackets linking windshield header rail to light bar
        _add_beveled_box(bm_g, uv_g, (side * 0.44, bar_y, 1.615), (0.026, 0.085, 0.125), rot_euler=(-0.18, 0.0, 0.0), bevel_offset=0.005)
    # Finned aluminum extrusion housing
    _add_beveled_box(bm_g, uv_g, (0.0, bar_y - 0.015, bar_z), (0.94, 0.105, 0.105), bevel_offset=0.015, bevel_segments=2)
    # Cooling fins along top & back
    for fi in range(3):
        fz = bar_z - 0.032 + fi * 0.032
        _add_beveled_box(bm_g, uv_g, (0.0, bar_y - 0.072, fz), (0.86, 0.025, 0.010), bevel_offset=0.002)
    # 6 individual LED reflector pods inside roof light bar
    for i in range(6):
        lx = -0.375 + i * 0.15
        _add_disc_cylinder(bm_al, uv_al, (lx, bar_y + 0.035, bar_z), (0.0, 1.0, 0.0), radius=0.044, thickness=0.024, segments=16)
        _add_disc_cylinder(bm_l, uv_l, (lx, bar_y + 0.046, bar_z), (0.0, 1.0, 0.0), radius=0.037, thickness=0.012, segments=16)

    return [
        _make_mesh_object("RollCage_Gunmetal", bm_g, mats["gunmetal"], col, sharp_angle_deg=44.0),
        _make_mesh_object("RollCage_CollarsAlloy", bm_al, mats["alloy"], col, sharp_angle_deg=50.0),
        _make_mesh_object("RoofLightBar_LED", bm_l, mats["led_headlight"], col, sharp_angle_deg=60.0),
    ]


def _add_single_wheel_and_suspension(
    bm_rub: bmesh.types.BMesh, uv_rub,
    bm_al: bmesh.types.BMesh, uv_al,
    bm_g: bmesh.types.BMesh, uv_g,
    bm_acc: bmesh.types.BMesh, uv_acc,
    axle_y: float,
    side: float,
    is_front: bool,
) -> None:
    """Build 1 rugged off-road wheel (carcass + 3D chevron lugs + deep-dish alloy rim + brake) + suspension."""
    wx = side * WHEEL_CENTER_X
    wz = AXLE_Z
    hw = TIRE_WIDTH * 0.5

    # 1. Tire Carcass (multi-station lathe profile with rounded bulging sidewalls & rim guard)
    # Profile points (local_x, radius) symmetric across tire width
    tire_prof = [
        (-hw * 0.72, RIM_OUTER_R - 0.008),
        (-hw * 0.86, RIM_OUTER_R + 0.032),
        (-hw * 1.00, 0.310),  # widest sidewall bulge
        (-hw * 0.96, 0.378),
        (-hw * 0.80, TIRE_CARCASS_R - 0.006),  # chamfered shoulder
        (-hw * 0.45, TIRE_CARCASS_R),
        (hw * 0.45, TIRE_CARCASS_R),
        (hw * 0.80, TIRE_CARCASS_R - 0.006),
        (hw * 0.96, 0.378),
        (hw * 1.00, 0.310),
        (hw * 0.86, RIM_OUTER_R + 0.032),
        (hw * 0.72, RIM_OUTER_R - 0.008),
    ]
    n_seg = 32
    carc_stations: List[List[Vector]] = []
    for s in range(n_seg + 1):
        ang = 2.0 * math.pi * s / n_seg
        ca, sa = math.cos(ang), math.sin(ang)
        st = [Vector((wx + lx, axle_y + ca * rr, wz + sa * rr)) for lx, rr in tire_prof]
        carc_stations.append(st)
    _add_loft_grid(bm_rub, uv_rub, carc_stations, closed_u=False, uv_scale_u=1.6, uv_scale_v=0.9)

    # 2. Molded 3D Deep-Tread Mud-Terrain Blocks (16 staggered rows x 4 sculpted tapered lugs per tire!)
    n_rows = 16
    for r_i in range(n_rows):
        base_ang = 2.0 * math.pi * r_i / n_rows
        stagger = (0.5 if (r_i % 2 == 1) else 0.0) * (2.0 * math.pi / n_rows)
        for lx_off, lug_w, lug_len, ang_shift, tilt_z in [
            (-hw * 0.62, 0.088, 0.084, 0.0, 0.24),
            (-hw * 0.19, 0.078, 0.088, stagger * 0.45, -0.32),
            (hw * 0.19,  0.078, 0.088, stagger * 0.45, 0.32),
            (hw * 0.62,  0.088, 0.084, stagger * 0.9, -0.24),
        ]:
            ang = base_ang + ang_shift
            ca, sa = math.cos(ang), math.sin(ang)
            rad_c = TIRE_CARCASS_R + TIRE_LUG_H * 0.38
            pos = Vector((wx + lx_off, axle_y + ca * rad_c, wz + sa * rad_c))
            n_rad = Vector((0.0, ca, sa))
            n_ax = Vector((1.0, 0.0, 0.0))
            n_tan = n_rad.cross(n_ax).normalized()
            cs, sn = math.cos(tilt_z), math.sin(tilt_z)
            ax_t = n_ax * cs + n_tan * sn
            tan_t = -n_ax * sn + n_tan * cs
            rot_m = Matrix((
                (ax_t.x, tan_t.x, n_rad.x, pos.x),
                (ax_t.y, tan_t.y, n_rad.y, pos.y),
                (ax_t.z, tan_t.z, n_rad.z, pos.z),
                (0.0, 0.0, 0.0, 1.0),
            ))
            # Crisp tapered trapezoidal lug (12 tris each — chunky silhouette, stays cleanly under 35k!)
            mat_lug = rot_m @ Matrix.Diagonal((lug_w, lug_len, TIRE_LUG_H * 1.15, 1.0))
            res = bmesh.ops.create_cube(bm_rub, size=1.0, matrix=mat_lug)
            inv_lug = mat_lug.inverted()
            l_faces = list({f for v in res["verts"] for f in v.link_faces})
            for v in res["verts"]:
                lv = inv_lug @ v.co
                if lv.z > 0.0:
                    lv.x *= 0.78
                    lv.y *= 0.74
                    v.co = mat_lug @ lv
            bmesh.ops.recalc_face_normals(bm_rub, faces=l_faces)
            for f in l_faces:
                f.smooth = False
            _apply_box_uv(bm_rub, uv_rub, l_faces, scale=2.2)

    # 3. Deep-Dish Alloy Beadlock Outer Lip + Dark Gunmetal Inner Barrel + 8 Machined Spokes
    rim_in_x = wx - side * (hw * 0.78)
    rim_out_x = wx + side * (hw * 0.78)
    rim_face_x = wx + side * (hw * 0.56)
    n_rseg = 24
    # Inner barrel pocket in dark gunmetal for awesome wheel depth & spoke contrast!
    inner_barrel_prof = [
        (rim_in_x, RIM_INNER_R),
        (rim_in_x, RIM_OUTER_R + 0.004),
        (rim_in_x + side * 0.030, RIM_OUTER_R + 0.004),
        (rim_in_x + side * 0.045, RIM_INNER_R + 0.010),
        (rim_face_x, RIM_INNER_R),
        (rim_in_x, RIM_INNER_R),
    ]
    ib_stations = [
        [Vector((px, axle_y + math.cos(2.0 * math.pi * s / n_rseg) * rr, wz + math.sin(2.0 * math.pi * s / n_rseg) * rr)) for px, rr in inner_barrel_prof]
        for s in range(n_rseg + 1)
    ]
    _add_loft_grid(bm_g, uv_g, ib_stations, closed_u=False, uv_scale_u=1.6, uv_scale_v=1.6)
    # Bright machined outer beadlock ring
    outer_lip_prof = [
        (rim_face_x, RIM_INNER_R + 0.002),
        (rim_out_x - side * 0.028, RIM_INNER_R + 0.012),
        (rim_out_x - side * 0.020, RIM_OUTER_R + 0.008),
        (rim_out_x, RIM_OUTER_R + 0.008),
        (rim_out_x, RIM_INNER_R + 0.014),
        (rim_face_x, RIM_INNER_R - 0.004),
    ]
    ol_stations = [
        [Vector((px, axle_y + math.cos(2.0 * math.pi * s / n_rseg) * rr, wz + math.sin(2.0 * math.pi * s / n_rseg) * rr)) for px, rr in outer_lip_prof]
        for s in range(n_rseg + 1)
    ]
    _add_loft_grid(bm_al, uv_al, ol_stations, closed_u=False, uv_scale_u=1.8, uv_scale_v=1.8)

    # Outer Beadlock Ring Bolts (10 anodized red-orange bolt heads around outer rim lip)
    for bi in range(10):
        ang = 2.0 * math.pi * bi / 10
        by = axle_y + math.cos(ang) * (RIM_OUTER_R - 0.010)
        bz = wz + math.sin(ang) * (RIM_OUTER_R - 0.010)
        _add_disc_cylinder(bm_acc, uv_acc, (rim_out_x + side * 0.004, by, bz), (side, 0.0, 0.0), radius=0.011, thickness=0.014, segments=6)

    # 8 Sculpted Machined Alloy Spokes (bold sweeping dish from recessed hub to outer lip)
    hub_x = wx + side * (hw * 0.28)
    for si in range(8):
        ang = 2.0 * math.pi * si / 8
        ca, sa = math.cos(ang), math.sin(ang)
        p_in = Vector((hub_x + side * 0.02, axle_y + ca * 0.064, wz + sa * 0.064))
        p_out = Vector((rim_face_x + side * 0.048, axle_y + ca * (RIM_INNER_R + 0.005), wz + sa * (RIM_INNER_R + 0.005)))
        mid = (p_in + p_out) * 0.5
        d_vec = (p_out - p_in).normalized()
        n_ax = Vector((side, 0.0, 0.0))
        n_tan = d_vec.cross(n_ax).normalized()
        n_dep = n_tan.cross(d_vec).normalized()
        rot_m = Matrix((
            (d_vec.x, n_tan.x, n_dep.x, mid.x),
            (d_vec.y, n_tan.y, n_dep.y, mid.y),
            (d_vec.z, n_tan.z, n_dep.z, mid.z),
            (0.0, 0.0, 0.0, 1.0),
        ))
        _add_beveled_box(
            bm_al, uv_al, (0, 0, 0),
            ((p_out - p_in).length + 0.020, 0.042, 0.032),
            bevel_offset=0.006, bevel_segments=1, uv_scale=2.5, matrix_override=rot_m,
        )

    # Center hub cap + 6 lug nuts
    _add_disc_cylinder(bm_g, uv_g, (hub_x + side * 0.03, axle_y, wz), (side, 0.0, 0.0), radius=0.070, thickness=0.08, segments=14)
    _add_disc_cylinder(bm_acc, uv_acc, (hub_x + side * 0.072, axle_y, wz), (side, 0.0, 0.0), radius=0.029, thickness=0.022, segments=8)
    for li in range(6):
        ang = 2.0 * math.pi * li / 6
        ly = axle_y + math.cos(ang) * 0.050
        lz = wz + math.sin(ang) * 0.050
        _add_disc_cylinder(bm_al, uv_al, (hub_x + side * 0.072, ly, lz), (side, 0.0, 0.0), radius=0.009, thickness=0.022, segments=6)

    # 4. Brake Disc Rotor (smaller dark satin steel recessed deeper!) + Anodized 4-Piston Caliper
    rotor_x = wx - side * 0.095
    _add_disc_cylinder(bm_g, uv_g, (rotor_x, axle_y, wz), (side, 0.0, 0.0), radius=0.145, thickness=0.024, segments=20, uv_scale=2.6)
    cal_ang = math.radians(148.0 if is_front else 32.0)
    cy_cal = axle_y + math.cos(cal_ang) * 0.135
    cz_cal = wz + math.sin(cal_ang) * 0.135
    _add_beveled_box(bm_acc, uv_acc, (rotor_x + side * 0.015, cy_cal, cz_cal), (0.072, 0.090, 0.118), rot_euler=(cal_ang, 0.0, 0.0), bevel_offset=0.012, bevel_segments=1)

    # 5. Wheel Upright / Steering Knuckle + Double-Wishbone Tubular A-Arms + CV Half-Shaft
    knuckle_x = side * 0.695
    _add_beveled_box(bm_g, uv_g, (knuckle_x, axle_y, wz), (0.085, 0.12, 0.25), bevel_offset=0.014)
    # CV axle half-shaft tube from differential output to wheel hub
    _add_tube_segment(bm_g, uv_g, (side * 0.14, axle_y, wz), (rotor_x, axle_y, wz), radius=0.022, sides=10)
    # CV rubber boots
    _add_collar_ring(bm_rub, uv_rub, Vector((side * 0.23, axle_y, wz)), Vector((side, 0.0, 0.0)), outer_r=0.036, length=0.07, sides=10)
    _add_collar_ring(bm_rub, uv_rub, Vector((side * 0.62, axle_y, wz)), Vector((side, 0.0, 0.0)), outer_r=0.036, length=0.07, sides=10)

    # Lower A-arm (wide rugged V connecting chassis rail to lower ball joint)
    lo_out = (side * 0.68, axle_y, 0.335)
    lo_in_f = (side * 0.30, axle_y + 0.21, 0.38)
    lo_in_r = (side * 0.30, axle_y - 0.21, 0.38)
    _add_tube_segment(bm_g, uv_g, lo_in_f, lo_out, radius=0.020, sides=8)
    _add_tube_segment(bm_g, uv_g, lo_in_r, lo_out, radius=0.020, sides=8)
    _add_tube_segment(bm_g, uv_g, (side * 0.50, axle_y + 0.10, 0.36), (side * 0.50, axle_y - 0.10, 0.36), radius=0.015, sides=8)

    # Upper A-arm
    up_out = (side * 0.68, axle_y, 0.555)
    up_in_f = (side * 0.33, axle_y + 0.16, 0.59)
    up_in_r = (side * 0.33, axle_y - 0.16, 0.59)
    _add_tube_segment(bm_g, uv_g, up_in_f, up_out, radius=0.017, sides=8)
    _add_tube_segment(bm_g, uv_g, up_in_r, up_out, radius=0.017, sides=8)

    # 6. Heavy-Duty Coilover Suspension Strut (alloy damper + true 3D helical spring + piggyback reservoir)
    sh_y_bias = -0.04 if is_front else 0.04
    sh_bot = Vector((side * 0.54, axle_y + sh_y_bias * 0.5, 0.36))
    sh_top = Vector((side * 0.39, axle_y + sh_y_bias * 1.4, 0.90 if is_front else 1.00))
    sh_axis = (sh_top - sh_bot).normalized()
    sh_len = (sh_top - sh_bot).length
    # Upper alloy shock body + lower chrome damper shaft
    _add_tube_path(bm_al, uv_al, [sh_bot, sh_top], radius=0.020, sides=10)
    _add_tube_path(bm_g, uv_g, [sh_bot + sh_axis * (sh_len * 0.45), sh_top], radius=0.030, sides=10)
    # Piggyback remote nitrogen reservoir tucked beside shock top
    ref = Vector((0.0, 1.0, 0.0))
    side_perp = sh_axis.cross(ref).normalized()
    res_p0 = sh_top - sh_axis * 0.06 + side_perp * 0.055 * side
    res_p1 = sh_top - sh_axis * 0.24 + side_perp * 0.055 * side
    _add_tube_path(bm_al, uv_al, [res_p0, res_p1], radius=0.021, sides=10)

    # True 3D helical coil spring (7 turns around damper, anodized orange-red!)
    u_vec = sh_axis.cross(Vector((0.0, 1.0, 0.0))).normalized()
    v_vec = sh_axis.cross(u_vec).normalized()
    turns = 7.0
    helix_steps = 56
    helix_pts: List[Vector] = []
    helix_r = 0.044
    t_start, t_end = 0.16, 0.84
    for hi in range(helix_steps + 1):
        frac = hi / helix_steps
        t_pos = t_start + frac * (t_end - t_start)
        ang = frac * turns * 2.0 * math.pi
        pt = sh_bot + sh_axis * (sh_len * t_pos) + (u_vec * math.cos(ang) + v_vec * math.sin(ang)) * helix_r
        helix_pts.append(pt)
    _add_tube_path(bm_acc, uv_acc, helix_pts, radius=0.0085, sides=6, cap_ends=True)


def build_wheels_and_suspension(
    mats: Dict[str, bpy.types.Material], col: bpy.types.Collection
) -> List[bpy.types.Object]:
    bm_rub = bmesh.new()
    uv_rub = bm_rub.loops.layers.uv.new("UVMap")
    bm_al = bmesh.new()
    uv_al = bm_al.loops.layers.uv.new("UVMap")
    bm_g = bmesh.new()
    uv_g = bm_g.loops.layers.uv.new("UVMap")
    bm_acc = bmesh.new()
    uv_acc = bm_acc.loops.layers.uv.new("UVMap")

    for axle_y, is_front in ((FRONT_AXLE_Y, True), (REAR_AXLE_Y, False)):
        for side in (-1.0, 1.0):
            _add_single_wheel_and_suspension(
                bm_rub, uv_rub, bm_al, uv_al, bm_g, uv_g, bm_acc, uv_acc,
                axle_y=axle_y, side=side, is_front=is_front,
            )

    return [
        _make_mesh_object("Wheels_TireRubber", bm_rub, mats["rubber"], col, sharp_angle_deg=48.0),
        _make_mesh_object("Wheels_AlloyRims", bm_al, mats["alloy"], col, sharp_angle_deg=46.0),
        _make_mesh_object("Suspension_Gunmetal", bm_g, mats["gunmetal"], col, sharp_angle_deg=46.0),
        _make_mesh_object("Suspension_CoiloversAccents", bm_acc, mats["accent"], col, sharp_angle_deg=52.0),
    ]


def build_cockpit(
    mats: Dict[str, bpy.types.Material], col: bpy.types.Collection
) -> List[bpy.types.Object]:
    """Open detailed cockpit: floor, center console, shifter, twin bucket seats, harnesses, dash, steering wheel, pedals."""
    bm_c = bmesh.new()  # quilted ballistic charcoal cockpit fabric/leather
    uv_c = bm_c.loops.layers.uv.new("UVMap")
    bm_g = bmesh.new()  # dark gunmetal frame/console/column
    uv_g = bm_g.loops.layers.uv.new("UVMap")
    bm_al = bmesh.new()  # alloy spokes, shifter knob, pedals, gauges bezel
    uv_al = bm_al.loops.layers.uv.new("UVMap")
    bm_a = bmesh.new()  # orange racing harness & 12-o'clock steering marker
    uv_a = bm_a.loops.layers.uv.new("UVMap")

    # Ribbed cabin floorpan & center console tunnel
    _add_beveled_box(bm_c, uv_c, (0.0, -0.04, 0.45), (0.98, 1.24, 0.045), bevel_offset=0.01)
    _add_beveled_box(bm_g, uv_g, (0.0, 0.02, 0.60), (0.19, 1.12, 0.25), bevel_offset=0.02, bevel_segments=1)
    _add_beveled_box(bm_c, uv_c, (0.0, -0.18, 0.73), (0.16, 0.48, 0.035), bevel_offset=0.012)
    # Sequential rally gear shifter + handbrake lever + alloy knobs
    _add_tube_segment(bm_al, uv_al, (0.0, 0.14, 0.71), (0.0, 0.08, 0.90), radius=0.010, sides=8)
    _add_disc_cylinder(bm_a, uv_a, (0.0, 0.08, 0.915), (0.0, -0.25, 1.0), radius=0.022, thickness=0.042, segments=12)
    _add_tube_segment(bm_g, uv_g, (0.04, -0.02, 0.72), (0.04, -0.18, 0.85), radius=0.011, sides=8)
    _add_disc_cylinder(bm_al, uv_al, (0.04, -0.19, 0.858), (0.0, -0.7, 0.7), radius=0.014, thickness=0.045, segments=8)

    # Twin sculpted racing bucket seats (driver x=-0.29, passenger x=+0.29)
    for sx in (-0.29, 0.29):
        # Seat cushion base + angled raised thigh bolsters
        _add_beveled_box(bm_c, uv_c, (sx, -0.14, 0.56), (0.36, 0.44, 0.095), rot_euler=(-0.10, 0.0, 0.0), bevel_offset=0.028, bevel_segments=2)
        for bs in (-1.0, 1.0):
            _add_beveled_box(bm_c, uv_c, (sx + bs * 0.175, -0.12, 0.62), (0.095, 0.42, 0.14), rot_euler=(-0.10, -bs * 0.22, 0.0), bevel_offset=0.026, bevel_segments=2)
        # Reclined contoured backrest + side waist bolsters + winged shoulder supports + headrest
        _add_beveled_box(bm_c, uv_c, (sx, -0.37, 0.85), (0.33, 0.095, 0.54), rot_euler=(0.24, 0.0, 0.0), bevel_offset=0.028, bevel_segments=2)
        for bs in (-1.0, 1.0):
            _add_beveled_box(bm_c, uv_c, (sx + bs * 0.165, -0.32, 0.84), (0.09, 0.18, 0.44), rot_euler=(0.24, -bs * 0.18, 0.0), bevel_offset=0.024, bevel_segments=2)
            _add_beveled_box(bm_c, uv_c, (sx + bs * 0.175, -0.38, 1.08), (0.10, 0.17, 0.18), rot_euler=(0.24, -bs * 0.14, 0.0), bevel_offset=0.022, bevel_segments=1)
        # Integrated headrest
        _add_beveled_box(bm_c, uv_c, (sx, -0.46, 1.21), (0.24, 0.095, 0.20), rot_euler=(0.20, 0.0, 0.0), bevel_offset=0.028, bevel_segments=2)
        # Hard composite seat backing shell
        _add_beveled_box(bm_g, uv_g, (sx, -0.42, 0.86), (0.34, 0.04, 0.54), rot_euler=(0.24, 0.0, 0.0), bevel_offset=0.014)
        # 4-point anodized racing harness straps hugged tightly onto reclined backrest
        for bs in (-1.0, 1.0):
            _add_beveled_box(bm_a, uv_a, (sx + bs * 0.085, -0.325, 0.87), (0.044, 0.018, 0.44), rot_euler=(0.24, 0.0, 0.0), bevel_offset=0.004)
            _add_tube_segment(bm_a, uv_a, (sx + bs * 0.085, -0.41, 1.02), (sx + bs * 0.095, -0.68, 0.98), radius=0.014, sides=6)

    # Swept sculpted dashboard console
    _add_beveled_box(bm_c, uv_c, (0.0, 0.47, 0.88), (1.06, 0.26, 0.17), rot_euler=(-0.18, 0.0, 0.0), bevel_offset=0.032, bevel_segments=2)
    # Hooded driver instrument binnacle + alloy display bezel
    _add_beveled_box(bm_g, uv_g, (-0.29, 0.44, 0.96), (0.31, 0.19, 0.11), rot_euler=(-0.18, 0.0, 0.0), bevel_offset=0.02)
    _add_beveled_box(bm_al, uv_al, (-0.29, 0.355, 0.94), (0.24, 0.024, 0.085), rot_euler=(-0.22, 0.0, 0.0), bevel_offset=0.006)
    # Passenger grab handle bar
    grab_pts = _fillet_polyline([
        Vector((0.18, 0.42, 0.89)),
        Vector((0.20, 0.31, 0.89)),
        Vector((0.42, 0.31, 0.89)),
        Vector((0.44, 0.42, 0.89)),
    ], radius=0.03, segs=3)
    _add_tube_path(bm_g, uv_g, grab_pts, radius=0.014, sides=8)
    # Center rally navigation tablet screen bezel
    _add_beveled_box(bm_g, uv_g, (0.0, 0.34, 0.84), (0.17, 0.028, 0.14), rot_euler=(-0.32, 0.0, 0.0), bevel_offset=0.006)
    _add_beveled_box(bm_al, uv_al, (0.0, 0.328, 0.84), (0.145, 0.010, 0.115), rot_euler=(-0.32, 0.0, 0.0), bevel_offset=0.003)

    # Steering Wheel (driver side x = -0.29, angled 22 deg toward driver)
    sw_c = Vector((-0.29, 0.23, 0.905))
    sw_ax = Vector((0.0, -0.927, 0.375)).normalized()
    _add_tube_path(bm_g, uv_g, [Vector((-0.29, 0.56, 0.78)), sw_c], radius=0.022, sides=10)
    u_sw = Vector((1.0, 0.0, 0.0))
    v_sw = sw_ax.cross(u_sw).normalized()
    ring_pts = [sw_c + (u_sw * math.cos(2.0 * math.pi * i / 24) + v_sw * math.sin(2.0 * math.pi * i / 24)) * 0.155 for i in range(24)]
    _add_tube_path(bm_c, uv_c, ring_pts, radius=0.018, sides=10, closed=True)
    # 12-o'clock anodized orange rally centering marker!
    mark_pts = [sw_c + (u_sw * math.cos(ang) + v_sw * math.sin(ang)) * 0.155 for ang in np.linspace(math.pi * 0.44, math.pi * 0.56, 4)]
    _add_tube_path(bm_a, uv_a, mark_pts, radius=0.020, sides=8, cap_ends=True)
    # Center boss + 3 machined alloy spokes
    _add_disc_cylinder(bm_g, uv_g, tuple(sw_c), tuple(sw_ax), radius=0.044, thickness=0.04, segments=12)
    for ang_deg in (0.0, 180.0, -90.0):
        ang = math.radians(ang_deg)
        p_end = sw_c + (u_sw * math.cos(ang) + v_sw * math.sin(ang)) * 0.148
        _add_tube_segment(bm_al, uv_al, tuple(sw_c), tuple(p_end), radius=0.013, sides=6)

    # Alloy pedal box (brake, throttle, clutch)
    for px in (-0.37, -0.29, -0.21):
        _add_beveled_box(bm_al, uv_al, (px, 0.54, 0.54), (0.048, 0.016, 0.085), rot_euler=(-0.55, 0.0, 0.0), bevel_offset=0.004)

    return [
        _make_mesh_object("Cockpit_SeatsAndDash", bm_c, mats["cockpit"], col, sharp_angle_deg=50.0),
        _make_mesh_object("Cockpit_FrameGunmetal", bm_g, mats["gunmetal"], col, sharp_angle_deg=44.0),
        _make_mesh_object("Cockpit_AlloyTrim", bm_al, mats["alloy"], col, sharp_angle_deg=48.0),
        _make_mesh_object("Cockpit_HarnessesAccent", bm_a, mats["accent"], col, sharp_angle_deg=50.0),
    ]


def build_lights(
    mats: Dict[str, bpy.types.Material], col: bpy.types.Collection
) -> List[bpy.types.Object]:
    """Twin glowing round LED headlights, auxiliary rally fog pods, and rear brake tail-light strip."""
    bm_g = bmesh.new()
    uv_g = bm_g.loops.layers.uv.new("UVMap")
    bm_al = bmesh.new()
    uv_al = bm_al.loops.layers.uv.new("UVMap")
    bm_hl = bmesh.new()
    uv_hl = bm_hl.loops.layers.uv.new("UVMap")
    bm_tl = bmesh.new()
    uv_tl = bm_tl.loops.layers.uv.new("UVMap")

    # Twin round front LED headlights (lifted cleanly above bull-bar top, facing +Y -> glTF -Z!)
    for side in (-1.0, 1.0):
        hx, hy, hz = side * 0.34, 1.855, 0.835
        # Gunmetal outer bezel housing + inner parabolic alloy reflector + glowing warm-white LED lens
        _add_disc_cylinder(bm_g, uv_g, (hx, hy - 0.025, hz), (0.0, 1.0, 0.05), radius=0.095, thickness=0.085, segments=20)
        _add_disc_cylinder(bm_al, uv_al, (hx, hy + 0.012, hz + 0.002), (0.0, 1.0, 0.05), radius=0.082, thickness=0.022, segments=20)
        _add_disc_cylinder(bm_hl, uv_hl, (hx, hy + 0.024, hz + 0.003), (0.0, 1.0, 0.05), radius=0.072, thickness=0.014, segments=20)

        # Twin smaller bumper-mounted rally fog pods on lower bull-bar
        fx, fy, fz = side * 0.21, 1.975, 0.735
        _add_disc_cylinder(bm_g, uv_g, (fx, fy - 0.02, fz), (0.0, 1.0, 0.0), radius=0.056, thickness=0.070, segments=16)
        _add_disc_cylinder(bm_al, uv_al, (fx, fy + 0.012, fz), (0.0, 1.0, 0.0), radius=0.048, thickness=0.018, segments=16)
        _add_disc_cylinder(bm_hl, uv_hl, (fx, fy + 0.022, fz), (0.0, 1.0, 0.0), radius=0.042, thickness=0.012, segments=16)

    # Full-width rear brake tail-light LED strip (glowing crimson-red, facing -Y -> glTF +Z)
    _add_beveled_box(bm_tl, uv_tl, (0.0, -1.868, 0.945), (0.86, 0.024, 0.072), bevel_offset=0.006, bevel_segments=1, uv_scale=1.2)
    # High-mount center CHMSL third brake bar under rear spoiler!
    _add_beveled_box(bm_tl, uv_tl, (0.0, -1.835, 1.028), (0.34, 0.022, 0.028), bevel_offset=0.005, bevel_segments=1, uv_scale=2.0)

    return [
        _make_mesh_object("Lights_HousingsGunmetal", bm_g, mats["gunmetal"], col, sharp_angle_deg=44.0),
        _make_mesh_object("Lights_ReflectorsAlloy", bm_al, mats["alloy"], col, sharp_angle_deg=50.0),
        _make_mesh_object("Lights_HeadlightsLED", bm_hl, mats["led_headlight"], col, sharp_angle_deg=60.0),
        _make_mesh_object("Lights_TaillightsLED", bm_tl, mats["led_taillight"], col, sharp_angle_deg=60.0),
    ]


# ---------------------------------------------------------------------------
# Scene Cleanup, Grounding, Preview Render & GLB Verification
# ---------------------------------------------------------------------------
def _reset_scene() -> None:
    bpy.ops.wm.read_factory_settings(use_empty=True)


def _compute_world_stats(objects: Sequence[bpy.types.Object]) -> Tuple[int, Vector, Vector, List[str]]:
    deps = bpy.context.evaluated_depsgraph_get()
    total_tris = 0
    bmin = Vector((1e9, 1e9, 1e9))
    bmax = Vector((-1e9, -1e9, -1e9))
    issues: List[str] = []
    for obj in objects:
        if obj.type != "MESH":
            continue
        eval_obj = obj.evaluated_get(deps)
        mesh = eval_obj.to_mesh()
        mesh.calc_loop_triangles()
        total_tris += len(mesh.loop_triangles)
        if not mesh.uv_layers:
            issues.append(f"{obj.name}: missing UV layer")
        elif len(mesh.uv_layers[0].data) == 0:
            issues.append(f"{obj.name}: empty UV layer")
        mw = obj.matrix_world
        for v in mesh.vertices:
            wc = mw @ v.co
            bmin.x = min(bmin.x, wc.x)
            bmin.y = min(bmin.y, wc.y)
            bmin.z = min(bmin.z, wc.z)
            bmax.x = max(bmax.x, wc.x)
            bmax.y = max(bmax.y, wc.y)
            bmax.z = max(bmax.z, wc.z)
        eval_obj.to_mesh_clear()
    return total_tris, bmin, bmax, issues


def _ground_and_center(objects: Sequence[bpy.types.Object]) -> None:
    _, bmin, bmax, _ = _compute_world_stats(objects)
    cx = 0.5 * (bmin.x + bmax.x)
    cy = 0.5 * (bmin.y + bmax.y)
    shift = Vector((-cx, -cy, -bmin.z))
    for obj in objects:
        obj.location += shift
    bpy.context.view_layer.update()


def _verify_glb(path: Path) -> Dict[str, object]:
    data = path.read_bytes()
    if len(data) < 20:
        raise RuntimeError("GLB too small to be valid")
    magic, version, length = struct.unpack_from("<4sII", data, 0)
    if magic != b"glTF" or version != 2 or length != len(data):
        raise RuntimeError(f"Invalid GLB header: magic={magic!r}, version={version}, len={length}/{len(data)}")

    offset = 12
    json_chunk = None
    bin_chunk = None
    while offset < len(data):
        chunk_len, chunk_type = struct.unpack_from("<I4s", data, offset)
        offset += 8
        chunk_bytes = data[offset:offset + chunk_len]
        offset += chunk_len
        if chunk_type == b"JSON":
            json_chunk = json.loads(chunk_bytes.decode("utf-8"))
        elif chunk_type == b"BIN\x00":
            bin_chunk = chunk_bytes

    if json_chunk is None or bin_chunk is None:
        raise RuntimeError("Missing JSON or BIN chunk in GLB")

    meshes = json_chunk.get("meshes", [])
    materials = json_chunk.get("materials", [])
    textures = json_chunk.get("textures", [])
    images = json_chunk.get("images", [])
    accessors = json_chunk.get("accessors", [])

    prim_count = 0
    tri_count = 0
    missing_attrs: List[str] = []
    pos_min = [1e9, 1e9, 1e9]
    pos_max = [-1e9, -1e9, -1e9]
    for m in meshes:
        for pi, p in enumerate(m.get("primitives", [])):
            prim_count += 1
            attrs = p.get("attributes", {})
            for req in ("POSITION", "NORMAL", "TEXCOORD_0"):
                if req not in attrs:
                    missing_attrs.append(f"{m.get('name', '?')}[{pi}] missing {req}")
            if "indices" in p:
                tri_count += accessors[p["indices"]]["count"] // 3
            if "POSITION" in attrs:
                acc = accessors[attrs["POSITION"]]
                for k in range(3):
                    pos_min[k] = min(pos_min[k], acc["min"][k])
                    pos_max[k] = max(pos_max[k], acc["max"][k])

    return {
        "bytes": len(data),
        "meshes": len(meshes),
        "primitives": prim_count,
        "materials": len(materials),
        "textures": len(textures),
        "images": len(images),
        "triangles": tri_count,
        "bounds_min_gltf": [round(x, 4) for x in pos_min],
        "bounds_max_gltf": [round(x, 4) for x in pos_max],
        "missing_attrs": missing_attrs,
    }


def _render_preview_if_requested() -> None:
    """Optional preview render triggered via --preview-dir=<path> after --."""
    argv = sys.argv
    if "--" not in argv:
        return
    extra = argv[argv.index("--") + 1:]
    preview_dir: Optional[Path] = None
    for a in extra:
        if a.startswith("--preview-dir="):
            preview_dir = Path(a.split("=", 1)[1])
    if preview_dir is None:
        return

    preview_dir.mkdir(parents=True, exist_ok=True)
    scene = bpy.context.scene
    scene.render.engine = "BLENDER_EEVEE"
    scene.render.resolution_x = 960
    scene.render.resolution_y = 600
    scene.render.film_transparent = False
    scene.world = bpy.data.worlds.new("PreviewWorld")
    if scene.world.node_tree is None:
        scene.world.use_nodes = True
    bg = scene.world.node_tree.nodes.get("Background")
    if bg:
        bg.inputs[0].default_value = (0.36, 0.42, 0.50, 1.0)
        bg.inputs[1].default_value = 0.85

    # Ground plane for visual contact check (NOT exported!)
    bpy.ops.mesh.primitive_plane_add(size=18.0, location=(0.0, 0.0, 0.0))
    ground = bpy.context.active_object
    gm = bpy.data.materials.new("PreviewGround")
    if gm.node_tree is None:
        gm.use_nodes = True
    gm.node_tree.nodes["Principled BSDF"].inputs["Base Color"].default_value = (0.58, 0.49, 0.37, 1.0)
    gm.node_tree.nodes["Principled BSDF"].inputs["Roughness"].default_value = 0.90
    ground.data.materials.append(gm)

    # Sun + fill lights
    sun_d = bpy.data.lights.new("PreviewSun", type="SUN")
    sun_d.energy = 3.8
    sun_o = bpy.data.objects.new("PreviewSun", sun_d)
    sun_o.rotation_euler = Euler((math.radians(50), math.radians(15), math.radians(40)))
    scene.collection.objects.link(sun_o)

    fill_d = bpy.data.lights.new("PreviewFill", type="AREA")
    fill_d.energy = 260.0
    fill_d.size = 6.0
    fill_o = bpy.data.objects.new("PreviewFill", fill_d)
    fill_o.location = (-5.0, -4.0, 3.8)
    fill_o.rotation_euler = (Vector((0, 0, 0.8)) - fill_o.location).to_track_quat("-Z", "Y").to_euler()
    scene.collection.objects.link(fill_o)

    cam_d = bpy.data.cameras.new("PreviewCam")
    cam_d.lens = 42.0
    cam_o = bpy.data.objects.new("PreviewCam", cam_d)
    scene.collection.objects.link(cam_o)
    scene.camera = cam_o

    views = [
        ("front34.png", Vector((4.2, 4.4, 2.0)), Vector((0.0, 0.0, 0.78))),
        ("rear34.png", Vector((-4.1, -4.3, 2.0)), Vector((0.0, 0.0, 0.82))),
        ("side.png", Vector((5.8, 0.0, 1.0)), Vector((0.0, 0.0, 0.82))),
    ]
    for fname, pos, target in views:
        cam_o.location = pos
        cam_o.rotation_euler = (target - pos).to_track_quat("-Z", "Y").to_euler()
        scene.render.filepath = str(preview_dir / fname)
        bpy.ops.render.render(write_still=True)


def main() -> int:
    _reset_scene()
    col = bpy.data.collections.new("FrontierBuggy")
    bpy.context.scene.collection.children.link(col)
    OUTPUT_GLB.parent.mkdir(parents=True, exist_ok=True)

    with tempfile.TemporaryDirectory(prefix="helios_buggy_tex_") as tmp_str:
        tmp_dir = Path(tmp_str)
        print("[gen] Synthesizing 512x512 procedural PBR textures...", flush=True)
        ch_b, ch_n, ch_o = generate_chassis_textures(tmp_dir)
        gm_b, gm_n, gm_o = generate_gunmetal_textures(tmp_dir)
        rb_b, rb_n, rb_o = generate_rubber_textures(tmp_dir)
        al_b, al_n, al_o = generate_alloy_textures(tmp_dir)
        ck_b, ck_n, ck_o = generate_cockpit_textures(tmp_dir)
        ac_b, ac_n, ac_o = generate_accent_textures(tmp_dir)
        hl_b, hl_n, hl_o, hl_e = generate_led_textures(
            tmp_dir, "buggy_led_headlight", (1.00, 0.96, 0.82), (1.00, 0.84, 0.56), segments=6
        )
        tl_b, tl_n, tl_o, tl_e = generate_led_textures(
            tmp_dir, "buggy_led_taillight", (1.00, 0.14, 0.08), (0.68, 0.04, 0.03), segments=12
        )
        print("[gen] All 512x512 textures synthesized and packed.", flush=True)

        mats = {
            "chassis": _build_pbr_material(
                "Mat_DesertOchreChassis", ch_b, ch_n, ch_o,
                normal_strength=0.22, coat_weight=1.0, coat_roughness=0.05,
            ),
            "gunmetal": _build_pbr_material(
                "Mat_GunmetalSteel", gm_b, gm_n, gm_o, normal_strength=0.80,
            ),
            "rubber": _build_pbr_material(
                "Mat_TireRubber", rb_b, rb_n, rb_o, normal_strength=1.25,
            ),
            "alloy": _build_pbr_material(
                "Mat_MachinedAlloy", al_b, al_n, al_o, normal_strength=0.55,
            ),
            "cockpit": _build_pbr_material(
                "Mat_CockpitBallistic", ck_b, ck_n, ck_o, normal_strength=0.95,
            ),
            "accent": _build_pbr_material(
                "Mat_AnodizedRallyAccent", ac_b, ac_n, ac_o, normal_strength=0.45,
            ),
            "led_headlight": _build_pbr_material(
                "Mat_LED_Headlight", hl_b, hl_n, hl_o,
                normal_strength=0.45, emissive_img=hl_e, emissive_strength=5.2,
            ),
            "led_taillight": _build_pbr_material(
                "Mat_LED_Taillight", tl_b, tl_n, tl_o,
                normal_strength=0.45, emissive_img=tl_e, emissive_strength=4.6,
            ),
        }

        print("[gen] Building Frontier Buggy assemblies...", flush=True)
        created: List[bpy.types.Object] = []
        created += build_chassis_and_bumpers(mats, col)
        created += build_body_shell(mats, col)
        created += build_roll_cage_and_lightbar(mats, col)
        created += build_wheels_and_suspension(mats, col)
        created += build_cockpit(mats, col)
        created += build_lights(mats, col)

        _ground_and_center(created)

        total_tris, bmin, bmax, issues = _compute_world_stats(created)
        dims = bmax - bmin
        print(f"[gen] Mesh count: {len(created)}")
        print(f"[gen] Total triangles: {total_tris} (target {TARGET_MIN_TRIS}..{TARGET_MAX_TRIS})")
        print(f"[gen] Blender Z-up bounds: min={tuple(round(v, 4) for v in bmin)} max={tuple(round(v, 4) for v in bmax)}")
        print(f"[gen] Dimensions (W, L, H): ({dims.x:.3f}, {dims.y:.3f}, {dims.z:.3f}) m")
        for iss in issues:
            print(f"[gen][WARN] {iss}", file=sys.stderr)
        if not (TARGET_MIN_TRIS <= total_tris <= TARGET_MAX_TRIS):
            print(f"[gen][WARN] Triangle count {total_tris} outside [{TARGET_MIN_TRIS}, {TARGET_MAX_TRIS}]", file=sys.stderr)

        bpy.ops.object.select_all(action="DESELECT")
        for obj in created:
            obj.select_set(True)
        bpy.context.view_layer.objects.active = created[0]
        bpy.ops.object.transform_apply(location=True, rotation=True, scale=True)

        bpy.ops.export_scene.gltf(
            filepath=str(OUTPUT_GLB),
            export_format="GLB",
            use_selection=True,
            export_yup=True,
            export_apply=True,
            export_texcoords=True,
            export_normals=True,
            export_tangents=False,
            export_materials="EXPORT",
            export_image_format="AUTO",
            export_cameras=False,
            export_lights=False,
            export_unused_textures=False,
            export_keep_originals=False,
        )

    info = _verify_glb(OUTPUT_GLB)
    print(f"[gen] GLB Verification: {json.dumps(info, indent=2)}")
    if info["bytes"] >= MAX_GLB_BYTES:
        print("[gen][WARN] GLB exceeds 10 MB limit!", file=sys.stderr)
        return 1
    if info["missing_attrs"]:
        print(f"[gen][ERROR] Missing attributes: {info['missing_attrs']}", file=sys.stderr)
        return 2

    _render_preview_if_requested()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
