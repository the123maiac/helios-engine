"""Generate a hero Sanctuary Obelisk PBR GLB asset for Helios Engine using Blender 5.2.

Substitute asset generator for Hugging Face TRELLIS.2 (HF_TOKEN is not set in the
environment). Produces a multi-part, sunlit ancient Mediterranean temple obelisk
with packed procedural PBR textures (Base Color, Normal, ORM-compatible Metallic-
Roughness, and Emissive rune inlays), full UV unwraps (TEXCOORD_0), and weighted
smooth normals (NORMAL).

Usage (headless):
    "C:\\Program Files\\Blender Foundation\\Blender 5.2\\blender.exe" --background \\
        --python "c:\\Users\\zecha\\Downloads\\breach thing\\engine\\scripts\\generate_sanctuary_obelisk.py"

Output:
    c:\\Users\\zecha\\Downloads\\breach thing\\engine\\assets\\models\\sanctuary_obelisk.glb

Coordinate conventions:
    - Authored in Blender Z-up meters (footprint ~3.2 m x 3.2 m, height ~7.2 m).
    - Exported with glTF +Y Up (right-handed Y-up meters, bottom resting at y = 0.0).
"""

from __future__ import annotations

import math
import os
import sys
import tempfile
from pathlib import Path
from typing import Callable, Iterable, List, Optional, Sequence, Tuple

import bmesh
import bpy
import numpy as np
from mathutils import Euler, Matrix, Vector

# ---------------------------------------------------------------------------
# Configuration
# ---------------------------------------------------------------------------
SCRIPT_DIR = Path(__file__).resolve().parent
ENGINE_DIR = SCRIPT_DIR.parent
OUTPUT_GLB = ENGINE_DIR / "assets" / "models" / "sanctuary_obelisk.glb"

TEX_SIZE_PRIMARY = 1024  # Marble & Bronze Base Color / Normal / ORM
TEX_SIZE_PACKED = 512    # Rune emissive & inlay maps (crisp on narrow strips, keeps GLB compact)
RNG_SEED = 4207

TARGET_MIN_TRIS = 12_000
TARGET_MAX_TRIS = 30_000
MAX_GLB_BYTES = 10 * 1024 * 1024

Vec2 = Tuple[float, float]
Vec3 = Tuple[float, float, float]


# ---------------------------------------------------------------------------
# Procedural Noise & Texture Synthesis (NumPy, seamless periodic)
# ---------------------------------------------------------------------------
def _fade(t: np.ndarray) -> np.ndarray:
    return t * t * t * (t * (t * 6.0 - 15.0) + 10.0)


def _periodic_value_noise(
    size: int, freq: int, rng: np.random.Generator
) -> np.ndarray:
    """Fast seamless periodic 2D value noise in [0, 1]."""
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
    size: int,
    base_freq: int,
    octaves: int,
    persistence: float,
    rng: np.random.Generator,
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


def _periodic_worley(size: int, cells: int, rng: np.random.Generator) -> Tuple[np.ndarray, np.ndarray]:
    """Seamless periodic Worley F1 and F2-F1 distance fields for hammered bronze dimples."""
    pts_x = (np.arange(cells, dtype=np.float32)[None, :] + 0.15 + 0.70 * rng.random((cells, cells), dtype=np.float32))
    pts_y = (np.arange(cells, dtype=np.float32)[:, None] + 0.15 + 0.70 * rng.random((cells, cells), dtype=np.float32))

    # Build wrapped 3x3 offsets relative to each pixel's cell
    coords = np.linspace(0.0, float(cells), size, endpoint=False, dtype=np.float32)
    gx, gy = np.meshgrid(coords, coords)
    cx = np.floor(gx).astype(np.int32)
    cy = np.floor(gy).astype(np.int32)

    d1 = np.full((size, size), 1e9, dtype=np.float32)
    d2 = np.full((size, size), 1e9, dtype=np.float32)

    for oy in (-1, 0, 1):
        ny = (cy + oy) % cells
        shift_y = np.where(cy + oy < 0, -cells, np.where(cy + oy >= cells, cells, 0)).astype(np.float32)
        for ox in (-1, 0, 1):
            nx = (cx + ox) % cells
            shift_x = np.where(cx + ox < 0, -cells, np.where(cx + ox >= cells, cells, 0)).astype(np.float32)
            dx = (pts_x[ny, nx] + shift_x) - gx
            dy = (pts_y[ny, nx] + shift_y) - gy
            dist = np.sqrt(dx * dx + dy * dy)
            mask1 = dist < d1
            d2 = np.where(mask1, d1, np.minimum(d2, dist))
            d1 = np.where(mask1, dist, d1)

    return d1, d2 - d1


def _box_blur_periodic(img: np.ndarray, radius: int, passes: int = 2) -> np.ndarray:
    """Separable periodic box blur (approximates Gaussian for crisp rune bloom halos)."""
    out = img.astype(np.float32).copy()
    k = 2 * radius + 1
    for _ in range(passes):
        acc_x = np.zeros_like(out)
        for d in range(-radius, radius + 1):
            acc_x += np.roll(out, d, axis=1)
        out = acc_x / float(k)
        acc_y = np.zeros_like(out)
        for d in range(-radius, radius + 1):
            acc_y += np.roll(out, d, axis=0)
        out = acc_y / float(k)
    return out


def _height_to_normal(height: np.ndarray, strength: float) -> np.ndarray:
    """Convert periodic heightmap [0, 1] into OpenGL (+Y up) tangent-space normal map [0, 1]."""
    # Periodic central differences (axis=1 is +X/U, axis=0 is +Y/V in Blender image bottom-up layout)
    dx = (np.roll(height, -1, axis=1) - np.roll(height, 1, axis=1)) * 0.5 * strength
    dy = (np.roll(height, -1, axis=0) - np.roll(height, 1, axis=0)) * 0.5 * strength
    nx = -dx
    ny = -dy
    nz = np.ones_like(height)
    inv_len = 1.0 / np.maximum(np.sqrt(nx * nx + ny * ny + nz * nz), 1e-6)
    rgb = np.stack([nx * inv_len * 0.5 + 0.5, ny * inv_len * 0.5 + 0.5, nz * inv_len * 0.5 + 0.5], axis=-1)
    return np.clip(rgb, 0.0, 1.0).astype(np.float32)


def _clamp01(x: np.ndarray) -> np.ndarray:
    return np.clip(x, 0.0, 1.0).astype(np.float32)


def _lerp_color(c0: Sequence[float], c1: Sequence[float], t: np.ndarray) -> np.ndarray:
    t3 = np.clip(t, 0.0, 1.0)[..., None]
    a = np.array(c0, dtype=np.float32)
    b = np.array(c1, dtype=np.float32)
    return a + (b - a) * t3


def _save_and_pack_image(
    name: str,
    rgb: np.ndarray,
    colorspace: str,
    tmp_dir: Path,
) -> bpy.types.Image:
    """Write float32 RGB array [0,1] (bottom-up HxWx3) as lossless PNG and pack into Blender."""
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
    # Reload packed PNG directly so glTF exporter copies compressed lossless PNG cleanly
    bpy.data.images.remove(img)
    packed = bpy.data.images.load(str(png_path), check_existing=False)
    packed.name = name
    packed.colorspace_settings.name = colorspace
    packed.pack()
    return packed


def generate_marble_textures(tmp_dir: Path) -> Tuple[bpy.types.Image, bpy.types.Image, bpy.types.Image]:
    """Generate sunlit veined Mediterranean Pentelic/travertine marble PBR maps."""
    rng = np.random.default_rng(RNG_SEED + 1)
    n = TEX_SIZE_PRIMARY
    u = np.linspace(0.0, 1.0, n, endpoint=False, dtype=np.float32)
    gx, gy = np.meshgrid(u, u)

    warp_x = _periodic_fbm(n, 4, 5, 0.55, rng)
    warp_y = _periodic_fbm(n, 4, 5, 0.55, rng)
    fine = _periodic_fbm(n, 16, 4, 0.52, rng)
    micro = _periodic_fbm(n, 48, 3, 0.5, rng)
    chisel = np.sin((gy * 22.0 + warp_y * 0.45) * 2.0 * math.pi) * 0.5 + 0.5
    chisel_fine = np.sin((gx * 96.0 + fine * 1.4) * 2.0 * math.pi) * 0.5 + 0.5

    # Diagonal mineral veins (periodic integer multiples of 2*pi so tiling is seamless!)
    phase_main = (gx * 2.0 + gy * 1.0 + (warp_x - 0.5) * 1.65 + (warp_y - 0.5) * 1.15) * 2.0 * math.pi
    vein_soft = np.abs(np.sin(phase_main))
    vein_sharp = np.power(np.clip(1.0 - vein_soft, 0.0, 1.0), 7.5)

    phase_gold = (gx * 1.0 - gy * 2.0 + (warp_y - 0.5) * 1.8 + (fine - 0.5) * 0.6) * 2.0 * math.pi
    vein_gold = np.power(np.clip(1.0 - np.abs(np.sin(phase_gold)), 0.0, 1.0), 10.5)

    # Fine travertine pore streaks along horizontal bedding
    pore_noise = _periodic_fbm(n, 32, 3, 0.55, rng)
    pores = np.clip((pore_noise - 0.72) / 0.16, 0.0, 1.0) * (0.45 + 0.55 * chisel)

    # Base ivory-cream sunlit marble color (sRGB)
    base = _lerp_color((0.83, 0.78, 0.69), (0.94, 0.90, 0.83), _clamp01(0.35 + 0.55 * fine + 0.15 * chisel))
    # Subtle warm travertine clouding
    cloud = _periodic_fbm(n, 3, 3, 0.5, rng)
    base = _lerp_color(base, (0.78, 0.71, 0.59), np.clip((cloud - 0.42) * 0.55, 0.0, 0.35))
    # Slate-taupe mineral veins
    base = _lerp_color(base, (0.46, 0.44, 0.41), vein_sharp * 0.62)
    # Warm honey-gold secondary veins (Mediterranean sunstone warmth)
    base = _lerp_color(base, (0.74, 0.58, 0.34), vein_gold * 0.50)
    # Slightly weathered dusty pore recesses
    base = _lerp_color(base, (0.64, 0.56, 0.45), pores * 0.45)

    # Subtle ashlar horizontal dressed stone bands (gives scale at medium distance)
    seam_y = np.exp(-((np.minimum(np.mod(gy * 4.0, 1.0), 1.0 - np.mod(gy * 4.0, 1.0))) / 0.008) ** 2)
    base = base * (1.0 - seam_y[..., None] * 0.14)

    # Heightmap for honed marble normal
    height = (
        0.55
        + 0.10 * fine
        + 0.04 * micro
        + 0.03 * chisel_fine * 0.25
        - 0.22 * vein_sharp
        - 0.12 * vein_gold
        - 0.30 * pores
        - 0.28 * seam_y
    )
    normal = _height_to_normal(height, strength=4.2)

    # ORM: R=AO, G=Roughness, B=Metallic
    ao = _clamp01(1.0 - 0.18 * pores - 0.14 * seam_y - 0.09 * vein_sharp)
    rough = _clamp01(0.28 + 0.14 * (1.0 - fine) + 0.16 * vein_sharp + 0.26 * pores + 0.14 * seam_y + 0.05 * micro)
    metal = np.zeros_like(rough)
    orm = np.stack([ao, rough, metal], axis=-1)

    return (
        _save_and_pack_image("sanctuary_marble_basecolor", base, "sRGB", tmp_dir),
        _save_and_pack_image("sanctuary_marble_normal", normal, "Non-Color", tmp_dir),
        _save_and_pack_image("sanctuary_marble_orm", orm, "Non-Color", tmp_dir),
    )


def generate_bronze_textures(tmp_dir: Path) -> Tuple[bpy.types.Image, bpy.types.Image, bpy.types.Image]:
    """Generate hammered antique Corinthian bronze PBR maps with soft forged dimples and subtle patina."""
    rng = np.random.default_rng(RNG_SEED + 2)
    n = TEX_SIZE_PRIMARY

    d1, edge_d = _periodic_worley(n, 30, rng)
    d1_fine, _ = _periodic_worley(n, 64, rng)
    fbm_patina = _periodic_fbm(n, 6, 5, 0.56, rng)
    fbm_macro = _periodic_fbm(n, 3, 4, 0.52, rng)
    fbm_micro = _periodic_fbm(n, 36, 3, 0.5, rng)

    # Soft forged hammered dimples (gentle spherical bowls, subtle edges — avoids harsh cell cracking)
    dimple_big = _clamp01(1.0 - np.clip(d1 * 1.15, 0.0, 1.0) ** 2)
    dimple_small = _clamp01(1.0 - np.clip(d1_fine * 1.25, 0.0, 1.0) ** 2)
    hammer_h = 0.65 * (1.0 - dimple_big) + 0.35 * (1.0 - dimple_small)
    ridge = _clamp01(1.0 - edge_d * 5.0) * 0.25

    # Fine brushed directional sheen
    u = np.linspace(0.0, 1.0, n, endpoint=False, dtype=np.float32)
    _, gy = np.meshgrid(u, u)
    brush = np.sin((gy * 220.0 + fbm_micro * 2.0) * 2.0 * math.pi) * 0.5 + 0.5

    # Warm sunlit antique Corinthian bronze palette
    warm_gold = (0.78, 0.58, 0.28)
    deep_bronze = (0.44, 0.30, 0.14)
    burnished = (0.89, 0.72, 0.40)
    verdigris = (0.31, 0.53, 0.47)

    base = _lerp_color(deep_bronze, warm_gold, _clamp01(0.35 + 0.42 * fbm_macro + 0.22 * hammer_h + 0.12 * fbm_micro))
    # Subtle warm burnished rim highlights (never cell-wireframe looking)
    base = _lerp_color(base, burnished, _clamp01(ridge + (hammer_h - 0.55) * 0.45))
    # Very restrained Mediterranean verdigris oxidation in macro crevices only
    patina_mask = _clamp01((fbm_patina - 0.60) * 3.8) * (0.35 + 0.65 * dimple_big) * 0.42
    base = _lerp_color(base, verdigris, patina_mask)

    height = 0.50 + 0.20 * hammer_h + 0.08 * fbm_micro + 0.02 * brush - 0.05 * patina_mask
    normal = _height_to_normal(height, strength=3.4)

    # ORM: R=AO, G=Roughness, B=Metallic
    ao = _clamp01(0.84 + 0.16 * hammer_h - 0.10 * patina_mask)
    rough = _clamp01(0.24 + 0.14 * (1.0 - fbm_macro) + 0.08 * dimple_big + 0.34 * patina_mask + 0.04 * brush)
    metal = _clamp01(0.97 - 0.52 * patina_mask)
    orm = np.stack([ao, rough, metal], axis=-1)

    return (
        _save_and_pack_image("sanctuary_bronze_basecolor", base, "sRGB", tmp_dir),
        _save_and_pack_image("sanctuary_bronze_normal", normal, "Non-Color", tmp_dir),
        _save_and_pack_image("sanctuary_bronze_orm", orm, "Non-Color", tmp_dir),
    )


def _draw_segment(canvas: np.ndarray, x0: float, y0: float, x1: float, y1: float, width: float, val: float) -> None:
    """Anti-aliased line segment stamp onto normalized [0,1]x[0,1] canvas."""
    h, w = canvas.shape
    px0, py0 = x0 * w, y0 * h
    px1, py1 = x1 * w, y1 * h
    rad = width * w
    min_x = max(0, int(min(px0, px1) - rad - 2))
    max_x = min(w, int(max(px0, px1) + rad + 3))
    min_y = max(0, int(min(py0, py1) - rad - 2))
    max_y = min(h, int(max(py0, py1) + rad + 3))
    if min_x >= max_x or min_y >= max_y:
        return
    xs = np.arange(min_x, max_x, dtype=np.float32)[None, :]
    ys = np.arange(min_y, max_y, dtype=np.float32)[:, None]
    vx, vy = px1 - px0, py1 - py0
    l2 = vx * vx + vy * vy + 1e-8
    t = np.clip(((xs - px0) * vx + (ys - py0) * vy) / l2, 0.0, 1.0)
    dx = xs - (px0 + t * vx)
    dy = ys - (py0 + t * vy)
    dist = np.sqrt(dx * dx + dy * dy)
    stroke = np.clip(1.0 - (dist - rad * 0.6) / max(rad * 0.55, 1.0), 0.0, 1.0) * val
    canvas[min_y:max_y, min_x:max_x] = np.maximum(canvas[min_y:max_y, min_x:max_x], stroke)


def _draw_circle_ring(
    canvas: np.ndarray, cx: float, cy: float, r: float, width: float, val: float
) -> None:
    h, w = canvas.shape
    u = (np.arange(w, dtype=np.float32)[None, :] + 0.5) / w
    v = (np.arange(h, dtype=np.float32)[:, None] + 0.5) / h
    dist = np.abs(np.sqrt((u - cx) ** 2 + (v - cy) ** 2) - r)
    ring = np.clip(1.0 - (dist - width * 0.55) / max(width * 0.5, 1.0 / w), 0.0, 1.0) * val
    canvas[:] = np.maximum(canvas, ring)


def _draw_filled_diamond(canvas: np.ndarray, cx: float, cy: float, rx: float, ry: float, val: float) -> None:
    h, w = canvas.shape
    u = (np.arange(w, dtype=np.float32)[None, :] + 0.5) / w
    v = (np.arange(h, dtype=np.float32)[:, None] + 0.5) / h
    d = np.abs(u - cx) / max(rx, 1e-5) + np.abs(v - cy) / max(ry, 1e-5)
    mask = np.clip((1.0 - d) / 0.14, 0.0, 1.0) * val
    canvas[:] = np.maximum(canvas, mask)


def generate_rune_textures(
    tmp_dir: Path,
) -> Tuple[bpy.types.Image, bpy.types.Image, bpy.types.Image, bpy.types.Image]:
    """Generate crisp golden-cyan ancient sanctuary rune texture set (BaseColor, Normal, ORM, Emissive)."""
    n = TEX_SIZE_PACKED
    cyan_mask = np.zeros((n, n), dtype=np.float32)
    gold_mask = np.zeros((n, n), dtype=np.float32)

    # Vertical gold framing borders + inner meander ticks (works great on vertical rune strips & ring tracks!)
    for bx in (0.10, 0.16, 0.84, 0.90):
        _draw_segment(gold_mask, bx, 0.0, bx, 1.0, 0.012, 1.0)
    # Periodic meander cross-bars
    for i in range(16):
        y = (i + 0.5) / 16.0
        _draw_segment(gold_mask, 0.10, y, 0.16, y, 0.008, 0.85)
        _draw_segment(gold_mask, 0.84, y, 0.90, y, 0.008, 0.85)
        if i % 2 == 0:
            _draw_segment(gold_mask, 0.16, y, 0.24, y, 0.007, 0.65)
            _draw_segment(gold_mask, 0.76, y, 0.84, y, 0.007, 0.65)

    # Central spine constellation axis
    _draw_segment(cyan_mask, 0.50, 0.02, 0.50, 0.98, 0.010, 0.75)

    # Stacked sacred Mediterranean sanctuary runes / astrolabe glyphs (5 major tiers)
    centers_y = [0.11, 0.30, 0.50, 0.70, 0.89]
    for idx, cy in enumerate(centers_y):
        if idx in (0, 4):
            # Radiant diamond sun-sigil
            _draw_filled_diamond(cyan_mask, 0.50, cy, 0.09, 0.042, 1.0)
            _draw_circle_ring(gold_mask, 0.50, cy, 0.145, 0.014, 1.0)
            for a in range(8):
                ang = a * math.pi * 0.25
                _draw_segment(
                    gold_mask,
                    0.50 + math.cos(ang) * 0.15,
                    cy + math.sin(ang) * 0.075,
                    0.50 + math.cos(ang) * 0.24,
                    cy + math.sin(ang) * 0.095,
                    0.009,
                    0.95,
                )
        elif idx == 2:
            # Central Sanctuary Eye / Sun-Halo glyph
            _draw_circle_ring(cyan_mask, 0.50, cy, 0.165, 0.022, 1.0)
            _draw_circle_ring(gold_mask, 0.50, cy, 0.225, 0.014, 1.0)
            _draw_filled_diamond(cyan_mask, 0.50, cy, 0.075, 0.055, 1.0)
            _draw_segment(cyan_mask, 0.22, cy, 0.78, cy, 0.012, 0.95)
            _draw_segment(gold_mask, 0.28, cy - 0.08, 0.50, cy - 0.14, 0.011, 0.9)
            _draw_segment(gold_mask, 0.72, cy - 0.08, 0.50, cy - 0.14, 0.011, 0.9)
            _draw_segment(gold_mask, 0.28, cy + 0.08, 0.50, cy + 0.14, 0.011, 0.9)
            _draw_segment(gold_mask, 0.72, cy + 0.08, 0.50, cy + 0.14, 0.011, 0.9)
        else:
            # Sacred geometric chevron-trident rune
            dy = 0.072
            s = 1.0 if idx == 1 else -1.0
            _draw_segment(cyan_mask, 0.30, cy - dy * s, 0.50, cy + dy * s, 0.019, 1.0)
            _draw_segment(cyan_mask, 0.70, cy - dy * s, 0.50, cy + dy * s, 0.019, 1.0)
            _draw_segment(cyan_mask, 0.34, cy - 0.02 * s, 0.66, cy - 0.02 * s, 0.015, 0.95)
            _draw_segment(gold_mask, 0.28, cy + 0.025 * s, 0.50, cy - 0.068 * s, 0.012, 0.95)
            _draw_segment(gold_mask, 0.72, cy + 0.025 * s, 0.50, cy - 0.068 * s, 0.012, 0.95)
            _draw_circle_ring(gold_mask, 0.50, cy, 0.062, 0.012, 1.0)

    # Inter-glyph connector chevrons
    for my in (0.205, 0.40, 0.60, 0.795):
        _draw_segment(gold_mask, 0.35, my - 0.018, 0.50, my + 0.018, 0.010, 0.9)
        _draw_segment(gold_mask, 0.65, my - 0.018, 0.50, my + 0.018, 0.010, 0.9)
        _draw_filled_diamond(cyan_mask, 0.50, my, 0.032, 0.016, 0.95)

    # Soft radiant bloom halo around glyphs
    cyan_glow = _clamp01(cyan_mask + _box_blur_periodic(cyan_mask, radius=5, passes=2) * 0.85)
    gold_glow = _clamp01(gold_mask + _box_blur_periodic(gold_mask, radius=4, passes=2) * 0.55)

    # Subtle obsidian-teal backing texture
    rng = np.random.default_rng(RNG_SEED + 3)
    stone_bg = _periodic_fbm(n, 16, 3, 0.5, rng)

    bg_color = _lerp_color((0.04, 0.11, 0.14), (0.09, 0.22, 0.26), stone_bg)
    cyan_col = np.array([0.16, 0.95, 1.00], dtype=np.float32)
    cyan_hot = np.array([0.78, 1.00, 1.00], dtype=np.float32)
    gold_col = np.array([1.00, 0.76, 0.26], dtype=np.float32)

    base = bg_color.copy()
    base = base * (1.0 - gold_mask[..., None]) + gold_col * gold_mask[..., None]
    base = base * (1.0 - cyan_mask[..., None]) + cyan_hot * cyan_mask[..., None]
    base = _clamp01(base)

    # Emissive map: glowing cyan energy cores + warm golden aura borders
    emissive = (
        cyan_glow[..., None] * cyan_col * 0.92
        + cyan_mask[..., None] * np.array([0.45, 0.55, 0.55], dtype=np.float32)
        + gold_glow[..., None] * gold_col * 0.72
        + gold_mask[..., None] * np.array([0.32, 0.22, 0.08], dtype=np.float32)
    )
    emissive = _clamp01(emissive)

    # Engraved normal map
    height = 0.50 + 0.24 * gold_mask - 0.18 * cyan_mask + 0.04 * stone_bg
    normal = _height_to_normal(height, strength=5.0)

    # ORM: crystal cyan is glossy, gold lines are metallic, stone backing semi-matte
    ao = _clamp01(0.90 + 0.10 * stone_bg - 0.08 * cyan_mask)
    rough = _clamp01(0.36 * (1.0 - np.maximum(cyan_mask, gold_mask)) + 0.14 * cyan_mask + 0.24 * gold_mask)
    metal = _clamp01(0.15 * (1.0 - cyan_mask) + 0.85 * gold_mask)
    orm = np.stack([ao, rough, metal], axis=-1)

    return (
        _save_and_pack_image("sanctuary_rune_basecolor", base, "sRGB", tmp_dir),
        _save_and_pack_image("sanctuary_rune_normal", normal, "Non-Color", tmp_dir),
        _save_and_pack_image("sanctuary_rune_orm", orm, "Non-Color", tmp_dir),
        _save_and_pack_image("sanctuary_rune_emissive", emissive, "sRGB", tmp_dir),
    )


# ---------------------------------------------------------------------------
# Material Creation (Principled BSDF + glTF ORM & Emission)
# ---------------------------------------------------------------------------
def _ensure_gltf_output_group() -> bpy.types.NodeTree:
    """Create the standard glTF Material Output node group so R channel of ORM exports as AO."""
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

    # Shared UV coordinate node (explicit TEXCOORD_0)
    uv_node = nt.nodes.new("ShaderNodeTexCoord")
    uv_node.location = (-740, 0)

    # Base Color
    tex_base = nt.nodes.new("ShaderNodeTexImage")
    tex_base.image = base_img
    tex_base.location = (-440, 280)
    nt.links.new(uv_node.outputs["UV"], tex_base.inputs["Vector"])
    nt.links.new(tex_base.outputs["Color"], bsdf.inputs["Base Color"])

    # ORM (R=AO, G=Roughness, B=Metallic)
    tex_orm = nt.nodes.new("ShaderNodeTexImage")
    tex_orm.image = orm_img
    tex_orm.location = (-440, -10)
    nt.links.new(uv_node.outputs["UV"], tex_orm.inputs["Vector"])

    sep = nt.nodes.new("ShaderNodeSeparateColor")
    sep.location = (-130, -10)
    nt.links.new(tex_orm.outputs["Color"], sep.inputs["Color"])
    nt.links.new(sep.outputs["Green"], bsdf.inputs["Roughness"])
    nt.links.new(sep.outputs["Blue"], bsdf.inputs["Metallic"])

    # Hook Occlusion channel into standard glTF Material Output so R channel is preserved as AO
    gltf_out = nt.nodes.new("ShaderNodeGroup")
    gltf_out.node_tree = _ensure_gltf_output_group()
    gltf_out.location = (180, -300)
    nt.links.new(sep.outputs["Red"], gltf_out.inputs["Occlusion"])

    # Normal Map
    tex_nrm = nt.nodes.new("ShaderNodeTexImage")
    tex_nrm.image = normal_img
    tex_nrm.location = (-440, -310)
    nt.links.new(uv_node.outputs["UV"], tex_nrm.inputs["Vector"])

    nrm_map = nt.nodes.new("ShaderNodeNormalMap")
    nrm_map.inputs["Strength"].default_value = normal_strength
    nrm_map.location = (-130, -310)
    nt.links.new(tex_nrm.outputs["Color"], nrm_map.inputs["Color"])
    nt.links.new(nrm_map.outputs["Normal"], bsdf.inputs["Normal"])

    # Emissive (Sanctuary runes)
    if emissive_img is not None:
        tex_em = nt.nodes.new("ShaderNodeTexImage")
        tex_em.image = emissive_img
        tex_em.location = (-440, 560)
        nt.links.new(uv_node.outputs["UV"], tex_em.inputs["Vector"])
        nt.links.new(tex_em.outputs["Color"], bsdf.inputs["Emission Color"])
        bsdf.inputs["Emission Strength"].default_value = emissive_strength

    return mat


# ---------------------------------------------------------------------------
# Geometry / BMesh Helpers
# ---------------------------------------------------------------------------
def _make_mesh_object(
    name: str,
    bm: bmesh.types.BMesh,
    material: bpy.types.Material,
    collection: bpy.types.Collection,
    sharp_angle_deg: float = 42.0,
    weighted_normals: bool = True,
    recalc_normals: bool = True,
) -> bpy.types.Object:
    """Finalize BMesh into a Blender object with smooth shading, sharp angles, and weighted normals."""
    if recalc_normals:
        bmesh.ops.recalc_face_normals(bm, faces=bm.faces)

    # Mark crisp architectural crease edges sharp while keeping chamfers/curves buttery smooth
    threshold = math.radians(sharp_angle_deg)
    for f in bm.faces:
        f.smooth = True
    for e in bm.edges:
        if len(e.link_faces) == 2:
            ang = e.calc_face_angle(0.0)
            e.smooth = ang < threshold
        else:
            e.smooth = False

    mesh = bpy.data.meshes.new(name)
    bm.to_mesh(mesh)
    bm.free()

    # Ensure primary UV layer is consistently named UVMap -> TEXCOORD_0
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


def _chamfer_oct_points(half_w: float, chamfer: float) -> List[Vec2]:
    """Counter-clockwise 8-vertex chamfered square polygon centered at (0, 0)."""
    c = min(max(chamfer, 0.005), half_w * 0.85)
    a = half_w
    b = half_w - c
    return [
        (b, -a),
        (a, -b),
        (a, b),
        (b, a),
        (-b, a),
        (-a, b),
        (-a, -b),
        (-b, -a),
    ]


def _subdivide_closed_poly(pts: Sequence[Vec2], subdivs_per_edge: int) -> List[Vec2]:
    """Subdivide each segment of a closed 2D ring for crisp bevel highlights & smooth shading."""
    if subdivs_per_edge <= 1:
        return list(pts)
    out: List[Vec2] = []
    n = len(pts)
    for i in range(n):
        p0 = pts[i]
        p1 = pts[(i + 1) % n]
        for s in range(subdivs_per_edge):
            t = s / subdivs_per_edge
            out.append((p0[0] + (p1[0] - p0[0]) * t, p0[1] + (p1[1] - p0[1]) * t))
    return out


def _build_profiled_stack(
    bm: bmesh.types.BMesh,
    uv_layer,
    profile_rz: Sequence[Tuple[float, float, float]],
    ring_fn: Callable[[float, float], List[Vec2]],
    uv_scale: float = 0.55,
    cap_bottom: bool = True,
    cap_top: bool = True,
) -> None:
    """Loft a closed horizontal ring across (half_w, chamfer, z) profile stations with arc-length UVs."""
    rings: List[List[bmesh.types.BMVert]] = []
    v_coords: List[float] = []
    cum_v = 0.0
    prev_r = profile_rz[0][0]
    prev_z = profile_rz[0][2]

    for idx, (hw, ch, z) in enumerate(profile_rz):
        if idx > 0:
            cum_v += math.hypot(hw - prev_r, z - prev_z)
        v_coords.append(cum_v * uv_scale)
        prev_r, prev_z = hw, z
        pts2 = ring_fn(hw, ch)
        rings.append([bm.verts.new((p[0], p[1], z)) for p in pts2])

    m = len(rings[0])
    # Compute perimeter arc-length U per ring to eliminate taper stretching
    for r_idx in range(len(rings) - 1):
        r0 = rings[r_idx]
        r1 = rings[r_idx + 1]
        v0 = v_coords[r_idx]
        v1 = v_coords[r_idx + 1]
        perim0 = [0.0]
        perim1 = [0.0]
        for i in range(m):
            perim0.append(perim0[-1] + (r0[(i + 1) % m].co - r0[i].co).length)
            perim1.append(perim1[-1] + (r1[(i + 1) % m].co - r1[i].co).length)
        for i in range(m):
            j = (i + 1) % m
            f = bm.faces.new((r0[i], r0[j], r1[j], r1[i]))
            f.smooth = True
            uvs = [
                (perim0[i] * uv_scale, v0),
                (perim0[i + 1] * uv_scale, v0),
                (perim1[i + 1] * uv_scale, v1),
                (perim1[i] * uv_scale, v1),
            ]
            for loop, uv in zip(f.loops, uvs):
                loop[uv_layer].uv = uv

    if cap_bottom:
        c_bot = bm.verts.new((0.0, 0.0, profile_rz[0][2]))
        r0 = rings[0]
        for i in range(m):
            j = (i + 1) % m
            f = bm.faces.new((r0[j], r0[i], c_bot))
            for loop in f.loops:
                loop[uv_layer].uv = (loop.vert.co.x * uv_scale, loop.vert.co.y * uv_scale)

    if cap_top:
        c_top = bm.verts.new((0.0, 0.0, profile_rz[-1][2]))
        rt = rings[-1]
        for i in range(m):
            j = (i + 1) % m
            f = bm.faces.new((rt[i], rt[j], c_top))
            for loop in f.loops:
                loop[uv_layer].uv = (loop.vert.co.x * uv_scale, loop.vert.co.y * uv_scale)


def _add_box_uv(bm: bmesh.types.BMesh, uv_layer, faces: Iterable[bmesh.types.BMFace], scale: float = 0.75) -> None:
    """Assign clean world-space triplanar/box UVs to a collection of faces."""
    for f in faces:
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


def _add_chamfered_box(
    bm: bmesh.types.BMesh,
    uv_layer,
    size: Vec3,
    center: Vec3 = (0.0, 0.0, 0.0),
    rot_euler: Optional[Euler] = None,
    bevel: float = 0.008,
    bevel_segs: int = 1,
    uv_scale: float = 0.85,
) -> List[bmesh.types.BMFace]:
    mat = Matrix.Translation(center)
    if rot_euler is not None:
        mat = mat @ rot_euler.to_matrix().to_4x4()
    scale_m = Matrix.Diagonal((size[0], size[1], size[2], 1.0))
    res = bmesh.ops.create_cube(bm, size=1.0, matrix=mat @ scale_m)
    verts = res["verts"]
    edges = list({e for v in verts for e in v.link_edges})
    faces = list({f for v in verts for f in v.link_faces})
    if bevel > 0.0:
        b_res = bmesh.ops.bevel(
            bm,
            geom=edges,
            offset=bevel,
            offset_type="OFFSET",
            segments=bevel_segs,
            profile=0.5,
            affect="EDGES",
            clamp_overlap=True,
        )
        faces = [f for f in (set(faces) | set(b_res.get("faces", []))) if f.is_valid]
    bmesh.ops.recalc_face_normals(bm, faces=faces)
    _add_box_uv(bm, uv_layer, faces, scale=uv_scale)
    return faces


def _add_uv_sphere_rivet(
    bm: bmesh.types.BMesh,
    uv_layer,
    pos: Vector,
    normal_dir: Vector,
    radius: float,
    height_scale: float = 0.62,
    segments: int = 6,
    rings: int = 3,
    uv_scale: float = 2.0,
) -> None:
    """Add a domed bronze rivet oriented along normal_dir."""
    up = Vector((0.0, 0.0, 1.0))
    quat = up.rotation_difference(normal_dir.normalized())
    mat = Matrix.Translation(pos) @ quat.to_matrix().to_4x4() @ Matrix.Diagonal((1.0, 1.0, height_scale, 1.0))
    res = bmesh.ops.create_uvsphere(
        bm,
        u_segments=segments,
        v_segments=rings,
        radius=radius,
        matrix=mat,
    )
    faces = list({f for v in res["verts"] for f in v.link_faces})
    _add_box_uv(bm, uv_layer, faces, scale=uv_scale)


def _add_lofted_tube(
    bm: bmesh.types.BMesh,
    uv_layer,
    frames: Sequence[Tuple[Vector, Vector, Vector, float, float]],
    sides: int = 10,
    cross_fn: Optional[Callable[[float], Vec2]] = None,
    cap_ends: bool = True,
    uv_scale: float = 1.1,
) -> None:
    """Loft a tube through (center, normal, binormal, rx, ry) frames with smooth arc UVs."""
    rings: List[List[bmesh.types.BMVert]] = []
    v_acc = 0.0
    v_coords: List[float] = []
    for i, (center, nrm, binrm, rx, ry) in enumerate(frames):
        if i > 0:
            v_acc += (center - frames[i - 1][0]).length
        v_coords.append(v_acc * uv_scale)
        ring: List[bmesh.types.BMVert] = []
        for s in range(sides):
            ang = 2.0 * math.pi * s / sides
            cx, cy = cross_fn(ang) if cross_fn else (math.cos(ang), math.sin(ang))
            co = center + nrm * (cx * rx) + binrm * (cy * ry)
            ring.append(bm.verts.new(co))
        rings.append(ring)

    for i in range(len(rings) - 1):
        r0, r1 = rings[i], rings[i + 1]
        v0, v1 = v_coords[i], v_coords[i + 1]
        for s in range(sides):
            sn = (s + 1) % sides
            f = bm.faces.new((r0[s], r0[sn], r1[sn], r1[s]))
            f.smooth = True
            u0 = s / sides * 1.6
            u1 = (s + 1) / sides * 1.6
            for loop, uv in zip(f.loops, ((u0, v0), (u1, v0), (u1, v1), (u0, v1))):
                loop[uv_layer].uv = uv

    if cap_ends:
        c0 = bm.verts.new(frames[0][0])
        for s in range(sides):
            sn = (s + 1) % sides
            f = bm.faces.new((rings[0][sn], rings[0][s], c0))
            for loop in f.loops:
                loop[uv_layer].uv = (0.5, 0.5)
        c1 = bm.verts.new(frames[-1][0])
        for s in range(sides):
            sn = (s + 1) % sides
            f = bm.faces.new((rings[-1][s], rings[-1][sn], c1))
            for loop in f.loops:
                loop[uv_layer].uv = (0.5, 0.5)


def _add_rune_quad_panel(
    bm: bmesh.types.BMesh,
    uv_layer,
    center: Vector,
    right_dir: Vector,
    up_dir: Vector,
    normal_dir: Vector,
    w_bot: float,
    w_top: float,
    height: float,
    thickness: float = 0.018,
    v_min: float = 0.0,
    v_max: float = 1.0,
) -> None:
    """Create a beveled rectangular/trapezoidal rune inlay tablet with exact [0..1] front UVs."""
    r = right_dir.normalized()
    u = up_dir.normalized()
    n = normal_dir.normalized()
    hh = height * 0.5
    b_w0, b_w1 = w_bot * 0.5, w_top * 0.5
    f_w0, f_w1 = b_w0 * 0.88, b_w1 * 0.88

    pts_back = [
        center - r * b_w0 - u * hh - n * thickness,
        center + r * b_w0 - u * hh - n * thickness,
        center + r * b_w1 + u * hh - n * thickness,
        center - r * b_w1 + u * hh - n * thickness,
    ]
    pts_front = [
        center - r * f_w0 - u * (hh * 0.985),
        center + r * f_w0 - u * (hh * 0.985),
        center + r * f_w1 + u * (hh * 0.985),
        center - r * f_w1 + u * (hh * 0.985),
    ]
    vb = [bm.verts.new(p) for p in pts_back]
    vf = [bm.verts.new(p) for p in pts_front]

    front = bm.faces.new(vf)
    for loop, uv in zip(front.loops, ((0.06, v_min), (0.94, v_min), (0.94, v_max), (0.06, v_max))):
        loop[uv_layer].uv = uv
    back = bm.faces.new((vb[3], vb[2], vb[1], vb[0]))
    for loop in back.loops:
        loop[uv_layer].uv = (0.05, 0.05)
    for i in range(4):
        j = (i + 1) % 4
        side = bm.faces.new((vb[i], vb[j], vf[j], vf[i]))
        for loop, uv in zip(side.loops, ((0.06, 0.1), (0.12, 0.1), (0.12, 0.2), (0.06, 0.2))):
            loop[uv_layer].uv = uv


# ---------------------------------------------------------------------------
# Architectural Sub-Assemblies
# ---------------------------------------------------------------------------
def build_marble_plinth(
    mat_marble: bpy.types.Material,
    mat_bronze: bpy.types.Material,
    mat_rune: bpy.types.Material,
    col: bpy.types.Collection,
) -> List[bpy.types.Object]:
    """Build 3 bevelled octagonal/chamfered marble tiers with molding grooves, dentils, trims & plaques."""
    objs: List[bpy.types.Object] = []

    def oct_ring_smooth(hw: float, ch: float) -> List[Vec2]:
        return _subdivide_closed_poly(_chamfer_oct_points(hw, ch), 2)

    def oct_ring_crisp(hw: float, ch: float) -> List[Vec2]:
        return _chamfer_oct_points(hw, ch)

    # --- Tier 1: Wide stylobate foundation (Z = 0.00 .. 0.48 m, footprint ~3.12 m) ---
    bm1 = bmesh.new()
    uv1 = bm1.loops.layers.uv.new("UVMap")
    tier1_prof = [
        (1.56, 0.46, 0.00),
        (1.56, 0.46, 0.10),
        (1.54, 0.45, 0.13),
        (1.48, 0.43, 0.145),  # Recessed molding groove bottom
        (1.48, 0.43, 0.205),  # Recessed molding groove top
        (1.53, 0.45, 0.22),
        (1.54, 0.45, 0.29),
        (1.58, 0.47, 0.34),   # Projecting torus belly
        (1.57, 0.47, 0.385),
        (1.51, 0.44, 0.415),
        (1.46, 0.42, 0.45),
        (1.41, 0.41, 0.48),   # Upper seat ledge
    ]
    _build_profiled_stack(bm1, uv1, tier1_prof, oct_ring_smooth, uv_scale=0.45)

    # --- Tier 2: Carved middle pedestal (Z = 0.46 .. 0.98 m) ---
    tier2_prof = [
        (1.24, 0.38, 0.46),
        (1.24, 0.38, 0.52),
        (1.21, 0.37, 0.545),
        (1.14, 0.34, 0.565),  # Deep scotia groove housing bronze trim band
        (1.14, 0.34, 0.615),
        (1.20, 0.36, 0.635),
        (1.16, 0.35, 0.66),
        (1.15, 0.34, 0.84),   # Main vertical dado zone
        (1.22, 0.37, 0.875),
        (1.27, 0.39, 0.915),  # Crowning cornice overhang
        (1.27, 0.39, 0.955),
        (1.22, 0.37, 0.98),
    ]
    _build_profiled_stack(bm1, uv1, tier2_prof, oct_ring_smooth, uv_scale=0.52)

    # Carved marble dentils under Tier 2 cornice (7 per cardinal face = 28)
    for face_idx in range(4):
        ang = face_idx * math.pi * 0.5
        rot = Euler((0.0, 0.0, ang))
        rmat = rot.to_matrix()
        for k in range(-3, 4):
            local = Vector((k * 0.19, 1.215, 0.878))
            p = rmat @ local
            _add_chamfered_box(bm1, uv1, (0.092, 0.082, 0.054), (p.x, p.y, p.z), rot, bevel=0.006, uv_scale=0.8)

    # --- Tier 3: Upper altar crown & obelisk seat (Z = 0.96 .. 1.58 m) ---
    tier3_prof = [
        (0.95, 0.30, 0.96),
        (0.95, 0.30, 1.03),
        (0.91, 0.28, 1.06),
        (0.84, 0.26, 1.09),   # Recessed waist
        (0.84, 0.26, 1.35),
        (0.91, 0.29, 1.39),
        (0.98, 0.31, 1.445),  # Upper altar cornice
        (0.98, 0.31, 1.495),
        (0.91, 0.28, 1.525),
        (0.76, 0.22, 1.55),
        (0.72, 0.20, 1.58),   # Seat platform for shaft collar
    ]
    _build_profiled_stack(bm1, uv1, tier3_prof, oct_ring_smooth, uv_scale=0.60)

    # Tier 3 dentils (5 per face = 20)
    for face_idx in range(4):
        ang = face_idx * math.pi * 0.5
        rot = Euler((0.0, 0.0, ang))
        rmat = rot.to_matrix()
        for k in range(-2, 3):
            local = Vector((k * 0.20, 0.915, 1.398))
            p = rmat @ local
            _add_chamfered_box(bm1, uv1, (0.090, 0.082, 0.050), (p.x, p.y, p.z), rot, bevel=0.006, uv_scale=0.85)

    # Tier 3 corner chamfered pilasters (4 diagonal pilasters proud of Tier 3 chamfer at r=1.004 m)
    for side in range(4):
        ang = math.pi * 0.25 + side * math.pi * 0.5
        dist = 1.015
        px, py = math.cos(ang) * dist, math.sin(ang) * dist
        rot = Euler((0.0, 0.0, ang))
        _add_chamfered_box(bm1, uv1, (0.085, 0.21, 0.30), (px, py, 1.22), rot, bevel=0.012, uv_scale=0.75)

    objs.append(_make_mesh_object("Plinth_Marble", bm1, mat_marble, col, sharp_angle_deg=44.0))

    # --- Bronze plinth trim bands & cardinal plaques ---
    bm_b = bmesh.new()
    uv_b = bm_b.loops.layers.uv.new("UVMap")
    # Tier 1 groove bronze band
    _build_profiled_stack(
        bm_b, uv_b,
        [(1.485, 0.43, 0.153), (1.508, 0.44, 0.163), (1.508, 0.44, 0.187), (1.485, 0.43, 0.197)],
        oct_ring_crisp, uv_scale=0.85, cap_bottom=False, cap_top=False,
    )
    # Tier 2 scotia bronze belt
    _build_profiled_stack(
        bm_b, uv_b,
        [(1.145, 0.34, 0.573), (1.178, 0.355, 0.583), (1.178, 0.355, 0.599), (1.145, 0.34, 0.609)],
        oct_ring_crisp, uv_scale=0.95, cap_bottom=False, cap_top=False,
    )

    bm_r = bmesh.new()
    uv_r = bm_r.loops.layers.uv.new("UVMap")

    # Cardinal bronze relief plaques on Tier 2 dado + Tier 3 glowing sanctuary diamond inserts
    for face_idx in range(4):
        ang = face_idx * math.pi * 0.5
        rot = Euler((0.0, 0.0, ang))
        rmat = rot.to_matrix()
        # Tier 2 ornate bronze plaque frame
        p_mid = rmat @ Vector((0.0, 1.158, 0.748))
        _add_chamfered_box(bm_b, uv_b, (0.68, 0.042, 0.165), (p_mid.x, p_mid.y, p_mid.z), rot, bevel=0.008, uv_scale=1.1)
        # Raised horizontal border bars
        for dz in (-0.068, 0.068):
            pb = rmat @ Vector((0.0, 1.176, 0.748 + dz))
            _add_chamfered_box(bm_b, uv_b, (0.72, 0.025, 0.022), (pb.x, pb.y, pb.z), rot, bevel=0.004, uv_scale=1.2)
        # Corner rivets on plaque
        for rx in (-0.28, 0.28):
            for rz in (-0.045, 0.045):
                pr = rmat @ Vector((rx, 1.180, 0.748 + rz))
                nr = rmat @ Vector((0.0, 1.0, 0.0))
                _add_uv_sphere_rivet(bm_b, uv_b, pr, nr, radius=0.014, segments=6, rings=3)
        # Glowing rune inlay centered in Tier 2 plaque (horizontal diamond glyph)
        pr_c = rmat @ Vector((0.0, 1.182, 0.748))
        right = rmat @ Vector((-1.0, 0.0, 0.0))
        up = Vector((0.0, 0.0, 1.0))
        nrm = rmat @ Vector((0.0, 1.0, 0.0))
        _add_rune_quad_panel(bm_r, uv_r, pr_c, up, right, nrm, 0.092, 0.092, 0.42, 0.014, 0.32, 0.68)

        # Tier 3 smaller framed rune altar niche
        p3 = rmat @ Vector((0.0, 0.856, 1.225))
        _add_chamfered_box(bm_b, uv_b, (0.38, 0.046, 0.24), (p3.x, p3.y, p3.z), rot, bevel=0.009, uv_scale=1.15)
        pr3 = rmat @ Vector((0.0, 0.881, 1.225))
        _add_rune_quad_panel(bm_r, uv_r, pr3, right, up, nrm, 0.20, 0.20, 0.16, 0.014, 0.37, 0.63)

    objs.append(_make_mesh_object("Plinth_BronzeTrim", bm_b, mat_bronze, col, sharp_angle_deg=48.0))
    objs.append(_make_mesh_object("Plinth_RuneInlays", bm_r, mat_rune, col, sharp_angle_deg=60.0))
    return objs


def build_corner_claw_pedestals(
    mat_bronze: bpy.types.Material,
    mat_rune: bpy.types.Material,
    col: bpy.types.Collection,
) -> List[bpy.types.Object]:
    """Build 4 sculpted bronze lion-claw / acanthus-scroll buttress pedestals at the diagonal corners."""
    bm_b = bmesh.new()
    uv_b = bm_b.loops.layers.uv.new("UVMap")
    bm_r = bmesh.new()
    uv_r = bm_r.loops.layers.uv.new("UVMap")

    def claw_cross(ang: float) -> Vec2:
        # Ridged dorsal claw profile (flattened bottom, crisp spine on top)
        x = math.cos(ang)
        y = math.sin(ang)
        if y > 0:
            y = math.pow(y, 0.72) * 1.15
        else:
            y *= 0.68
        return (x, y)

    for corner_i in range(4):
        yaw = math.pi * 0.25 + corner_i * math.pi * 0.5
        rot = Euler((0.0, 0.0, yaw))
        rmat = rot.to_matrix()

        # Local frame: +X points radially outward from obelisk center, +Z up, base at Tier 1 top (Z=0.48)
        # Seated cleanly outside Tier 2 chamfer (r=1.39m dado, r=1.52m cornice) onto Tier 1 ledge (r=1.70m)
        base_r = 1.54
        base_z = 0.48

        def to_world(lx: float, ly: float, lz: float) -> Vector:
            return rmat @ Vector((base_r + lx, ly, base_z + lz))

        # Stepped bronze pedestal footpad resting cleanly on Tier 1 ledge
        _add_chamfered_box(bm_b, uv_b, (0.34, 0.34, 0.055), to_world(-0.02, 0.0, 0.0275), rot, bevel=0.009, uv_scale=1.2)
        _add_chamfered_box(bm_b, uv_b, (0.28, 0.27, 0.065), to_world(-0.04, 0.0, 0.085), rot, bevel=0.010, uv_scale=1.2)
        # 4 footpad anchor rivets
        for rx in (-0.14, 0.10):
            for ry in (-0.125, 0.125):
                _add_uv_sphere_rivet(bm_b, uv_b, to_world(rx, ry, 0.056), Vector((0.0, 0.0, 1.0)), 0.016, segments=6, rings=3)

        # 3 sculpted hooked bronze claws gripping firmly onto the diagonal Tier 1 marble ledge (r <= 1.704 m)
        for claw_idx, spread_y in enumerate((-0.105, 0.0, 0.105)):
            is_mid = claw_idx == 1
            length = 0.180 if is_mid else 0.145
            rad_base = 0.048 if is_mid else 0.040
            splay = spread_y * 0.42
            frames = []
            segs = 8
            for s in range(segs + 1):
                t = s / segs
                lx = -0.02 + t * length
                ly = spread_y + t * splay
                # Arches up from knuckle then hooks down firmly to press into Tier 1 top ledge (Z=0.48 -> lz=0.0)
                lz = 0.125 + math.sin(t * math.pi * 0.90) * 0.075 - (t ** 2.0) * 0.128
                pos = to_world(lx, ly, max(lz, 0.008))
                binrm = (rmat @ Vector((-splay, length, 0.0))).normalized()
                nrm = Vector((0.0, 0.0, 1.0))
                scale_t = max(0.18, 1.0 - t * 0.82)
                frames.append((pos, binrm, nrm, rad_base * scale_t, rad_base * 1.15 * scale_t))
            _add_lofted_tube(bm_b, uv_b, frames, sides=8, cross_fn=claw_cross, uv_scale=1.6)

        # Swept S-scroll volute buttress arm curving around Tier 2 cornice up onto Tier 3 pilaster
        scroll_frames = []
        s_segs = 14
        for s in range(s_segs + 1):
            t = s / s_segs
            # Outer bow clears Tier 2 cornice (r=1.52m at Z=0.92m -> lx=-0.02m), then arches in to Tier 3 (r=1.03m)
            if t < 0.55:
                u_t = t / 0.55
                lx = -0.02 + 0.12 * math.sin(u_t * math.pi * 0.85)
                lz = 0.11 + 0.44 * u_t
            else:
                u_t = (t - 0.55) / 0.45
                lx = 0.04 - 0.54 * (u_t ** 1.15)
                lz = 0.55 + 0.21 * math.sin(u_t * math.pi * 0.5)
            rx = 0.095 * (1.0 - 0.30 * t) + 0.018 * math.sin(t * math.pi)
            ry = 0.082 * (1.0 - 0.20 * t)
            pos = to_world(lx, 0.0, lz)
            side = (rmat @ Vector((0.0, 1.0, 0.0))).normalized()
            fwd = (rmat @ Vector((1.0, 0.0, 0.0))).normalized()
            scroll_frames.append((pos, side, fwd, rx, ry))
        _add_lofted_tube(bm_b, uv_b, scroll_frames, sides=10, uv_scale=1.2)

        # Side spiral volute boss medallions flanking the lower & upper scroll curves
        for lz, lx, r_boss in ((0.24, 0.05, 0.072), (0.74, -0.40, 0.062)):
            for sy in (-1.0, 1.0):
                p = to_world(lx, sy * 0.092, lz)
                n_side = (rmat @ Vector((0.0, sy, 0.0))).normalized()
                _add_uv_sphere_rivet(bm_b, uv_b, p, n_side, r_boss, height_scale=0.38, segments=10, rings=4)
                p_pin = to_world(lx, sy * 0.118, lz)
                _add_uv_sphere_rivet(bm_b, uv_b, p_pin, n_side, r_boss * 0.32, height_scale=0.65, segments=6, rings=3)

        # Crown clasp cap gripping Tier 3 pilaster + forward bezel with glowing cyan-gold rune cabochon
        _add_chamfered_box(bm_b, uv_b, (0.15, 0.22, 0.11), to_world(-0.50, 0.0, 0.74), rot, bevel=0.012, uv_scale=1.4)
        cab_pos = to_world(0.155, 0.0, 0.36)
        cab_nrm = (rmat @ Vector((0.94, 0.0, 0.34))).normalized()
        _add_uv_sphere_rivet(bm_b, uv_b, cab_pos, cab_nrm, 0.062, height_scale=0.45, segments=10, rings=3)
        _add_uv_sphere_rivet(
            bm_r, uv_r,
            cab_pos + cab_nrm * 0.016, cab_nrm,
            0.039, height_scale=0.60, segments=8, rings=3, uv_scale=4.0,
        )

    return [
        _make_mesh_object("CornerClaws_Bronze", bm_b, mat_bronze, col, sharp_angle_deg=50.0),
        _make_mesh_object("CornerClaws_Runes", bm_r, mat_rune, col, sharp_angle_deg=60.0),
    ]


def _obelisk_face_half_w(z: float) -> float:
    """Linear taper for the obelisk shaft from Z=1.58 (hw=0.56) to Z=5.96 (hw=0.34)."""
    t = max(0.0, min(1.0, (z - 1.58) / (5.96 - 1.58)))
    return 0.56 + (0.34 - 0.56) * t


def _shaft_ring_2d(z: float) -> List[Vec2]:
    """Generate 4-sided chamfered obelisk cross-section with classical flutes and central rune channel."""
    hw = _obelisk_face_half_w(z)
    ch = hw * 0.175
    # Smoothly fade rune channel and flutes near lower/upper bronze collars
    fade_bot = max(0.0, min(1.0, (z - 1.84) / 0.16))
    fade_top = max(0.0, min(1.0, (5.72 - z) / 0.16))
    mask = fade_bot * fade_top
    mask = mask * mask * (3.0 - 2.0 * mask)

    rune_d = 0.044 * mask
    flute_d = 0.020 * mask
    # Canonical normalized positions along +Y face from -b to +b (b = hw - ch)
    b = hw - ch
    # 13 profile points across each cardinal face (2 flutes left, central rune recess, 2 flutes right)
    face_pts_u_d = [
        (-1.00, 0.0),
        (-0.82, 0.0),
        (-0.70, flute_d),
        (-0.56, 0.0),
        (-0.44, flute_d),
        (-0.30, 0.0),
        (-0.22, 0.0),
        (-0.17, rune_d),
        (0.17, rune_d),
        (0.22, 0.0),
        (0.30, 0.0),
        (0.44, flute_d),
        (0.56, 0.0),
        (0.70, flute_d),
        (0.82, 0.0),
        (1.00, 0.0),
    ]

    ring: List[Vec2] = []
    # Rotate through 4 faces in CCW order: -Y, +X, +Y, -X
    for face in range(4):
        ang = face * math.pi * 0.5
        ca, sa = math.cos(ang), math.sin(ang)
        # Exclude duplicate endpoint on next chamfer start
        for u_n, depth in face_pts_u_d:
            lx = u_n * b
            ly = -hw + depth
            rx = lx * ca - ly * sa
            ry = lx * sa + ly * ca
            ring.append((rx, ry))
    return ring


def build_obelisk_shaft_and_collars(
    mat_marble: bpy.types.Material,
    mat_bronze: bpy.types.Material,
    mat_rune: bpy.types.Material,
    col: bpy.types.Collection,
) -> List[bpy.types.Object]:
    """Build tapered fluted marble shaft, recessed rune inlays, 3 ornate bronze collars, and pyramidion."""
    objs: List[bpy.types.Object] = []

    # --- 1. Tapered Fluted Marble Shaft (Z = 1.56 .. 5.98 m) ---
    bm_s = bmesh.new()
    uv_s = bm_s.loops.layers.uv.new("UVMap")
    z_levels = [
        1.56, 1.80, 1.86, 1.96, 2.15, 2.50, 2.90, 3.30, 3.52,
        3.62, 3.84, 3.96, 4.30, 4.70, 5.10, 5.46, 5.62, 5.72, 5.84, 5.98,
    ]
    rings = []
    for z in z_levels:
        pts2 = _shaft_ring_2d(z)
        rings.append([bm_s.verts.new((p[0], p[1], z)) for p in pts2])

    m = len(rings[0])
    uv_scale = 0.52
    for r_i in range(len(rings) - 1):
        r0, r1 = rings[r_i], rings[r_i + 1]
        v0 = (z_levels[r_i] - 1.56) * uv_scale
        v1 = (z_levels[r_i + 1] - 1.56) * uv_scale
        for i in range(m):
            j = (i + 1) % m
            f = bm_s.faces.new((r0[i], r0[j], r1[j], r1[i]))
            f.smooth = True
            u0 = i / m * 2.2
            u1 = (i + 1) / m * 2.2
            for loop, uv in zip(f.loops, ((u0, v0), (u1, v0), (u1, v1), (u0, v1))):
                loop[uv_s].uv = uv

    # Caps
    cb = bm_s.verts.new((0.0, 0.0, z_levels[0]))
    for i in range(m):
        f = bm_s.faces.new((rings[0][(i + 1) % m], rings[0][i], cb))
        for loop in f.loops:
            loop[uv_s].uv = (loop.vert.co.x * uv_scale, loop.vert.co.y * uv_scale)
    ct = bm_s.verts.new((0.0, 0.0, z_levels[-1]))
    for i in range(m):
        f = bm_s.faces.new((rings[-1][i], rings[-1][(i + 1) % m], ct))
        for loop in f.loops:
            loop[uv_s].uv = (loop.vert.co.x * uv_scale, loop.vert.co.y * uv_scale)

    # Carved Marble Pyramidion Core (Z = 5.95 .. 6.92 m)
    pyr_prof = [
        (0.365, 0.062, 5.95),
        (0.352, 0.060, 6.02),
        (0.305, 0.052, 6.18),
        (0.240, 0.041, 6.40),
        (0.175, 0.030, 6.62),
        (0.115, 0.020, 6.82),
        (0.080, 0.015, 6.92),
    ]
    _build_profiled_stack(
        bm_s, uv_s, pyr_prof,
        lambda hw, ch: _subdivide_closed_poly(_chamfer_oct_points(hw, ch), 2),
        uv_scale=0.65,
    )
    objs.append(_make_mesh_object("Obelisk_Shaft_Marble", bm_s, mat_marble, col, sharp_angle_deg=34.0))

    # --- 2. Recessed Glowing Vertical Rune Inlays + Pyramidion Sigils ---
    bm_r = bmesh.new()
    uv_r = bm_r.loops.layers.uv.new("UVMap")
    # Split each face rune strip into lower (Z=1.96..3.52) and upper (Z=3.92..5.60) flanking mid collar
    taper_slope = (0.34 - 0.56) / (5.96 - 1.58)
    for face_idx in range(4):
        ang = face_idx * math.pi * 0.5
        rot = Euler((0.0, 0.0, ang))
        rmat = rot.to_matrix()
        right = rmat @ Vector((-1.0, 0.0, 0.0))
        n_base = rmat @ Vector((0.0, 1.0, 0.0))
        # Tilt panel cleanly with tapered obelisk slope
        up = (Vector((0.0, 0.0, 1.0)) + n_base * taper_slope).normalized()
        nrm = right.cross(up).normalized()
        if nrm.dot(n_base) < 0:
            nrm = -nrm

        for z0, z1, vmin, vmax in ((1.96, 3.52, 0.0, 0.96), (3.92, 5.58, 0.04, 1.0)):
            zm = 0.5 * (z0 + z1)
            hw_m = _obelisk_face_half_w(zm) - 0.024
            hw0 = _obelisk_face_half_w(z0)
            hw1 = _obelisk_face_half_w(z1)
            w0 = (hw0 * 0.825) * 0.30
            w1 = (hw1 * 0.825) * 0.30
            c = n_base * hw_m + Vector((0.0, 0.0, zm))
            _add_rune_quad_panel(bm_r, uv_r, c, right, up, nrm, w0, w1, (z1 - z0), thickness=0.026, v_min=vmin, v_max=vmax)

        # Pyramidion glowing diamond sigil perched inside the bronze capstone faces
        pz0, pz1 = 6.26, 6.70
        pzm = 0.5 * (pz0 + pz1)
        phw_m = 0.352 + (0.080 - 0.352) * ((pzm - 6.02) / (6.92 - 6.02))
        pyr_slope = (0.080 - 0.352) / (6.92 - 6.02)
        p_up = (Vector((0.0, 0.0, 1.0)) + n_base * pyr_slope).normalized()
        p_nrm = right.cross(p_up).normalized()
        if p_nrm.dot(n_base) < 0:
            p_nrm = -p_nrm
        pc = n_base * (phw_m + 0.016) + Vector((0.0, 0.0, pzm))
        _add_rune_quad_panel(bm_r, uv_r, pc, right, p_up, p_nrm, 0.145, 0.068, 0.36, thickness=0.016, v_min=0.32, v_max=0.68)

    # Small glowing sun-crystal octahedron crowning the very tip at Z = 7.20 m
    res_oct = bmesh.ops.create_icosphere(bm_r, subdivisions=1, radius=0.078)
    for v in res_oct["verts"]:
        v.co.z = v.co.z * 1.45 + 7.085
        v.co.x *= 0.85
        v.co.y *= 0.85
    for f in {f for v in res_oct["verts"] for f in v.link_faces}:
        for loop in f.loops:
            loop[uv_r].uv = (0.50 + loop.vert.co.x * 1.2, 0.50 + (loop.vert.co.z - 7.085) * 1.5)

    # --- 3. Sculpted Bronze Collars, Rune Bridge Clasps, Edge Ribs, Capstone & Finial ---
    bm_b = bmesh.new()
    uv_b = bm_b.loops.layers.uv.new("UVMap")

    def add_collar(z_bot: float, z_top: float, bulge: float, rivet_count_per_face: int, add_diamonds: bool = False) -> None:
        hw_b = _obelisk_face_half_w(z_bot)
        hw_t = _obelisk_face_half_w(z_top)
        ch_b = hw_b * 0.18
        ch_t = hw_t * 0.18
        zm = 0.5 * (z_bot + z_top)
        hw_m = _obelisk_face_half_w(zm)
        ch_m = hw_m * 0.18
        prof = [
            (hw_b + 0.015, ch_b, z_bot),
            (hw_b + bulge * 1.15, ch_b * 1.10, z_bot + 0.045),
            (hw_b + bulge * 1.15, ch_b * 1.10, z_bot + 0.080),
            (hw_m + bulge * 0.62, ch_m * 1.05, z_bot + 0.105),
            (hw_m + bulge * 0.62, ch_m * 1.05, z_top - 0.105),
            (hw_t + bulge * 1.28, ch_t * 1.12, z_top - 0.075),
            (hw_t + bulge * 1.28, ch_t * 1.12, z_top - 0.032),
            (hw_t + 0.015, ch_t, z_top),
        ]
        _build_profiled_stack(
            bm_b, uv_b, prof,
            _chamfer_oct_points,
            uv_scale=0.95, cap_bottom=True, cap_top=True,
        )
        # Perimeter domed rivets + optional diamond fretwork / cabochons
        for face_idx in range(4):
            ang = face_idx * math.pi * 0.5
            rot = Euler((0.0, 0.0, ang))
            rmat = rot.to_matrix()
            n_dir = rmat @ Vector((0.0, 1.0, 0.0))
            span = (hw_m - ch_m) * 1.55
            for ri in range(rivet_count_per_face):
                t = (ri + 0.5) / rivet_count_per_face - 0.5
                for zr in (z_bot + 0.062, z_top - 0.055):
                    hw_r = _obelisk_face_half_w(zr) + bulge * 1.18
                    p = rmat @ Vector((t * span, hw_r, zr))
                    _add_uv_sphere_rivet(bm_b, uv_b, p, n_dir, radius=0.018, height_scale=0.68, segments=6, rings=3)
            if add_diamonds:
                for dx_n in (-0.52, 0.52):
                    pd = rmat @ Vector((dx_n * (hw_m - ch_m), hw_m + bulge * 0.68, zm))
                    _add_chamfered_box(bm_b, uv_b, (0.068, 0.028, 0.068), (pd.x, pd.y, pd.z),
                                       Euler((0.0, math.pi * 0.25, ang)), bevel=0.005, uv_scale=1.5)
                # Central glowing cabochon bezel on mid-collar
                pc = rmat @ Vector((0.0, hw_m + bulge * 0.66, zm))
                _add_uv_sphere_rivet(bm_b, uv_b, pc, n_dir, radius=0.055, height_scale=0.45, segments=8, rings=3)
                _add_uv_sphere_rivet(bm_r, uv_r, pc + n_dir * 0.014, n_dir, radius=0.033, height_scale=0.6, segments=8, rings=3, uv_scale=4.0)

    # Lower boot collar, mid-shaft ornate collar, upper neck capital collar
    add_collar(1.56, 1.94, bulge=0.068, rivet_count_per_face=4, add_diamonds=True)
    add_collar(3.52, 3.90, bulge=0.072, rivet_count_per_face=4, add_diamonds=True)
    add_collar(5.58, 5.96, bulge=0.088, rivet_count_per_face=5, add_diamonds=False)

    # Bronze horizontal bridge clasps locking the rune inlays cleanly into the stone channels
    for z_clasp in (2.38, 2.98, 4.46, 5.04):
        hw_c = _obelisk_face_half_w(z_clasp)
        w_clasp = hw_c * 0.34
        for face_idx in range(4):
            ang = face_idx * math.pi * 0.5
            rot = Euler((0.0, 0.0, ang))
            rmat = rot.to_matrix()
            p = rmat @ Vector((0.0, hw_c - 0.005, z_clasp))
            _add_chamfered_box(bm_b, uv_b, (w_clasp, 0.038, 0.034), (p.x, p.y, p.z), rot, bevel=0.005, uv_scale=1.5)
            for rx in (-w_clasp * 0.36, w_clasp * 0.36):
                pr = rmat @ Vector((rx, hw_c + 0.014, z_clasp))
                _add_uv_sphere_rivet(bm_b, uv_b, pr, rmat @ Vector((0.0, 1.0, 0.0)), 0.011, segments=6, rings=3)

    # 4 Bronze Corner Edge Ribs hugging proud along the pyramidion chamfer corners
    for corner_i in range(4):
        yaw = math.pi * 0.25 + corner_i * math.pi * 0.5
        ca, sa = math.cos(yaw), math.sin(yaw)
        rib_frames = []
        for s in range(9):
            t = s / 8.0
            z = 5.96 + t * (6.92 - 5.96)
            hw_z = 0.362 + (0.080 - 0.362) * t
            ch_z = 0.062 + (0.015 - 0.062) * t
            r = math.sqrt(2.0) * (hw_z - 0.5 * ch_z) + 0.008
            pos = Vector((ca * r, sa * r, z))
            rad = Vector((ca, sa, 0.0))
            tan = Vector((-sa, ca, 0.0))
            w = 0.034 * (1.0 - 0.38 * t)
            rib_frames.append((pos, tan, rad, w, w * 0.78))
        _add_lofted_tube(bm_b, uv_b, rib_frames, sides=6, uv_scale=1.4)

    # Bronze Apex Capstone Collar + Lotus Finial Calyx cradling the glowing solar crystal at Z=7.20 m
    cap_prof = [
        (0.118, 0.020, 6.80),
        (0.128, 0.022, 6.85),
        (0.095, 0.018, 6.91),
        (0.068, 0.015, 6.96),
        (0.098, 0.022, 7.00),
        (0.055, 0.014, 7.02),
    ]
    _build_profiled_stack(
        bm_b, uv_b, cap_prof,
        lambda hw, ch: _subdivide_closed_poly(_chamfer_oct_points(hw, ch), 2),
        uv_scale=1.3,
    )
    # 4 slender curved bronze prong cradle petals holding the apex solar crystal (top touches ~7.19 m)
    for pi in range(4):
        yaw = pi * math.pi * 0.5 + math.pi * 0.25
        ca, sa = math.cos(yaw), math.sin(yaw)
        pframes = []
        for s in range(6):
            t = s / 5.0
            rad_dist = 0.056 + math.sin(t * math.pi * 0.85) * 0.045
            pz = 6.97 + t * 0.19
            pos = Vector((ca * rad_dist, sa * rad_dist, pz))
            pframes.append((pos, Vector((-sa, ca, 0.0)), Vector((ca, sa, 0.0)), 0.014 * (1.0 - 0.45 * t), 0.010))
        _add_lofted_tube(bm_b, uv_b, pframes, sides=6, uv_scale=1.6)

    objs.append(_make_mesh_object("Obelisk_Collars_Bronze", bm_b, mat_bronze, col, sharp_angle_deg=46.0))
    objs.append(_make_mesh_object("Obelisk_Runes_Emissive", bm_r, mat_rune, col, sharp_angle_deg=60.0))
    return objs


def _build_astrolabe_ring(
    name: str,
    major_r: float,
    radial_w: float,
    axial_h: float,
    segments: int,
    center: Vector,
    tilt_euler: Euler,
    fin_count: int,
    mat_bronze: bpy.types.Material,
    mat_rune: bpy.types.Material,
    col: bpy.types.Collection,
) -> List[bpy.types.Object]:
    """Build a detailed I-beam/chamfered hammered-bronze astrolabe halo ring with rune track & pointer fins."""
    xform = Matrix.Translation(center) @ tilt_euler.to_matrix().to_4x4()
    bm_b = bmesh.new()
    uv_b = bm_b.loops.layers.uv.new("UVMap")
    bm_r = bmesh.new()
    uv_r = bm_r.loops.layers.uv.new("UVMap")

    hw = radial_w * 0.5
    hh = axial_h * 0.5
    # Stepped chamfered astrolabe profile (offset_r, offset_z) CCW
    prof_rz = [
        (hw, -hh * 0.55),
        (hw, hh * 0.55),
        (hw * 0.68, hh),
        (-hw * 0.68, hh),
        (-hw, hh * 0.55),
        (-hw * 0.72, hh * 0.25),   # Recessed inner glowing track lip
        (-hw * 0.72, -hh * 0.25),
        (-hw, -hh * 0.55),
        (-hw * 0.68, -hh),
        (hw * 0.68, -hh),
    ]
    m_p = len(prof_rz)
    rings: List[List[bmesh.types.BMVert]] = []
    for s in range(segments):
        ang = 2.0 * math.pi * s / segments
        ca, sa = math.cos(ang), math.sin(ang)
        ring = []
        for dr, dz in prof_rz:
            rr = major_r + dr
            local = Vector((ca * rr, sa * rr, dz))
            ring.append(bm_b.verts.new(xform @ local))
        rings.append(ring)

    # Arc-length U around circumference
    circ_len = 2.0 * math.pi * major_r
    for s in range(segments):
        sn = (s + 1) % segments
        u0 = (s / segments) * circ_len * 0.65
        u1 = ((s + 1) / segments) * circ_len * 0.65
        for p_i in range(m_p):
            p_n = (p_i + 1) % m_p
            v0 = (p_i / m_p) * 0.85
            v1 = ((p_i + 1) / m_p) * 0.85
            f = bm_b.faces.new((rings[s][p_i], rings[sn][p_i], rings[sn][p_n], rings[s][p_n]))
            f.smooth = True
            for loop, uv in zip(f.loops, ((u0, v0), (u1, v0), (u1, v1), (u0, v1))):
                loop[uv_b].uv = uv

    # Recessed glowing cyan-gold rune band running along the inner track (closed 4-sided ribbon)
    track_prof = [
        (major_r - hw * 0.72, -hh * 0.24),
        (major_r - hw * 0.72, hh * 0.24),
        (major_r - hw * 0.62, hh * 0.24),
        (major_r - hw * 0.62, -hh * 0.24),
    ]
    tr_rings: List[List[bmesh.types.BMVert]] = []
    for s in range(segments):
        ang = 2.0 * math.pi * s / segments
        ca, sa = math.cos(ang), math.sin(ang)
        tr_rings.append([bm_r.verts.new(xform @ Vector((ca * rr, sa * rr, zz))) for rr, zz in track_prof])
    for s in range(segments):
        sn = (s + 1) % segments
        v0 = (s / segments) * 3.0
        v1 = ((s + 1) / segments) * 3.0
        for pi in range(4):
            pn = (pi + 1) % 4
            f = bm_r.faces.new((tr_rings[s][pi], tr_rings[sn][pi], tr_rings[sn][pn], tr_rings[s][pn]))
            f.smooth = True
            u0, u1 = (0.18, 0.82) if pi == 0 else (0.06, 0.14)
            for loop, uv in zip(f.loops, ((u0, v0), (u0, v1), (u1, v1), (u1, v0))):
                loop[uv_r].uv = uv

    # Also put a slender glowing accent stripe recessed along the outer vertical rim
    outer_prof = [
        (major_r + hw * 0.96, -hh * 0.18),
        (major_r + hw * 1.015, -hh * 0.18),
        (major_r + hw * 1.015, hh * 0.18),
        (major_r + hw * 0.96, hh * 0.18),
    ]
    or_rings: List[List[bmesh.types.BMVert]] = []
    for s in range(segments):
        ang = 2.0 * math.pi * s / segments
        ca, sa = math.cos(ang), math.sin(ang)
        or_rings.append([bm_r.verts.new(xform @ Vector((ca * rr, sa * rr, zz))) for rr, zz in outer_prof])
    for s in range(segments):
        sn = (s + 1) % segments
        v0 = (s / segments) * 4.0
        v1 = ((s + 1) / segments) * 4.0
        for pi in range(4):
            pn = (pi + 1) % 4
            f = bm_r.faces.new((or_rings[s][pi], or_rings[sn][pi], or_rings[sn][pn], or_rings[s][pn]))
            f.smooth = True
            u0, u1 = (0.20, 0.80) if pi == 1 else (0.06, 0.14)
            for loop, uv in zip(f.loops, ((u0, v0), (u0, v1), (u1, v1), (u1, v0))):
                loop[uv_r].uv = uv

    # Sculpted tapered astrolabe compass arrow fins + rivets around outer perimeter
    for i in range(fin_count):
        ang = 2.0 * math.pi * i / fin_count
        ca, sa = math.cos(ang), math.sin(ang)
        rad_dir = Vector((ca, sa, 0.0))
        tan_dir = Vector((-sa, ca, 0.0))
        up_dir = Vector((0.0, 0.0, 1.0))
        is_major = (i % max(1, fin_count // 4)) == 0
        fin_len = radial_w * (1.55 if is_major else 0.90)
        fin_h = axial_h * (1.35 if is_major else 0.85)
        fin_t = radial_w * (0.50 if is_major else 0.36)
        r_start = major_r + hw * 0.82
        fin_frames = []
        for st, (df, sx, sz) in enumerate((
            (0.00, 1.05, 1.08),
            (0.28, 1.15, 0.92),
            (0.72, 0.55, 0.45),
            (1.00, 0.06, 0.08),
        )):
            pos_l = rad_dir * (r_start + fin_len * df)
            fin_frames.append((
                xform @ pos_l,
                (xform.to_3x3() @ tan_dir).normalized(),
                (xform.to_3x3() @ up_dir).normalized(),
                fin_t * 0.5 * sx,
                fin_h * 0.5 * sz,
            ))
        _add_lofted_tube(bm_b, uv_b, fin_frames, sides=6, cap_ends=True, uv_scale=1.5)

        # Glowing cardinal cabochon jewels embedded on top/bottom faces of major index lugs
        if is_major:
            for sz in (-1.0, 1.0):
                p_world = xform @ Vector((ca * (major_r + hw * 0.15), sa * (major_r + hw * 0.15), sz * (hh + 0.004)))
                n_world = (xform.to_3x3() @ Vector((0.0, 0.0, sz))).normalized()
                _add_uv_sphere_rivet(bm_b, uv_b, p_world, n_world, 0.036, height_scale=0.45, segments=8, rings=3)
                _add_uv_sphere_rivet(bm_r, uv_r, p_world + n_world * 0.010, n_world, 0.022, height_scale=0.58, segments=6, rings=3, uv_scale=4.0)
        else:
            for sz in (-1.0, 1.0):
                p_world = xform @ Vector((ca * major_r, sa * major_r, sz * (hh + 0.002)))
                n_world = (xform.to_3x3() @ Vector((0.0, 0.0, sz))).normalized()
                _add_uv_sphere_rivet(bm_b, uv_b, p_world, n_world, 0.017, height_scale=0.60, segments=6, rings=3)

    return [
        _make_mesh_object(f"{name}_Bronze", bm_b, mat_bronze, col, sharp_angle_deg=44.0),
        _make_mesh_object(f"{name}_RuneTrack", bm_r, mat_rune, col, sharp_angle_deg=65.0),
    ]


# ---------------------------------------------------------------------------
# Scene Cleanup, Validation & Export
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
        mat_w = obj.matrix_world
        for v in mesh.vertices:
            wc = mat_w @ v.co
            bmin.x = min(bmin.x, wc.x)
            bmin.y = min(bmin.y, wc.y)
            bmin.z = min(bmin.z, wc.z)
            bmax.x = max(bmax.x, wc.x)
            bmax.y = max(bmax.y, wc.y)
            bmax.z = max(bmax.z, wc.z)
        eval_obj.to_mesh_clear()

    return total_tris, bmin, bmax, issues


def _ground_and_center(objects: Sequence[bpy.types.Object]) -> None:
    """Shift root objects so bottom sits strictly at Blender Z = 0.0 and X/Y are centered on 0.0."""
    _, bmin, bmax, _ = _compute_world_stats(objects)
    cx = 0.5 * (bmin.x + bmax.x)
    cy = 0.5 * (bmin.y + bmax.y)
    shift = Vector((-cx, -cy, -bmin.z))
    for obj in objects:
        obj.location += shift
    bpy.context.view_layer.update()


def main() -> int:
    _reset_scene()
    col = bpy.data.collections.new("SanctuaryObelisk")
    bpy.context.scene.collection.children.link(col)

    OUTPUT_GLB.parent.mkdir(parents=True, exist_ok=True)

    with tempfile.TemporaryDirectory(prefix="helios_obelisk_tex_") as tmp_str:
        tmp_dir = Path(tmp_str)
        print("[gen] Synthesizing seamless procedural PBR textures...", flush=True)
        m_base, m_nrm, m_orm = generate_marble_textures(tmp_dir)
        b_base, b_nrm, b_orm = generate_bronze_textures(tmp_dir)
        r_base, r_nrm, r_orm, r_em = generate_rune_textures(tmp_dir)
        print("[gen] Textures synthesized and packed.", flush=True)

        mat_marble = _build_pbr_material("Mat_CarvedMarble", m_base, m_nrm, m_orm, normal_strength=0.95)
        mat_bronze = _build_pbr_material("Mat_HammeredBronze", b_base, b_nrm, b_orm, normal_strength=1.10)
        mat_rune = _build_pbr_material(
            "Mat_SanctuaryRune",
            r_base, r_nrm, r_orm,
            normal_strength=0.75,
            emissive_img=r_em,
            emissive_strength=2.6,
        )

        print("[gen] Building Sanctuary Obelisk geometry...")
        created: List[bpy.types.Object] = []
        created += build_marble_plinth(mat_marble, mat_bronze, mat_rune, col)
        created += build_corner_claw_pedestals(mat_bronze, mat_rune, col)
        created += build_obelisk_shaft_and_collars(mat_marble, mat_bronze, mat_rune, col)

        # Two counter-tilted floating hammered-bronze astrolabe halo rings (clean air gap around upper shaft)
        created += _build_astrolabe_ring(
            name="AstrolabeOuter",
            major_r=1.36,
            radial_w=0.145,
            axial_h=0.092,
            segments=72,
            center=Vector((0.0, 0.0, 5.14)),
            tilt_euler=Euler((math.radians(24.0), math.radians(17.0), math.radians(12.0))),
            fin_count=12,
            mat_bronze=mat_bronze,
            mat_rune=mat_rune,
            col=col,
        )
        created += _build_astrolabe_ring(
            name="AstrolabeInner",
            major_r=0.98,
            radial_w=0.115,
            axial_h=0.072,
            segments=60,
            center=Vector((0.0, 0.0, 5.14)),
            tilt_euler=Euler((math.radians(-31.0), math.radians(26.0), math.radians(-28.0))),
            fin_count=8,
            mat_bronze=mat_bronze,
            mat_rune=mat_rune,
            col=col,
        )

        _ground_and_center(created)

        total_tris, bmin, bmax, issues = _compute_world_stats(created)
        dims = bmax - bmin
        print(f"[gen] Mesh count: {len(created)}")
        print(f"[gen] Total triangles: {total_tris} (target {TARGET_MIN_TRIS}..{TARGET_MAX_TRIS})")
        print(f"[gen] Blender Z-up bounds: min={tuple(round(v, 4) for v in bmin)} max={tuple(round(v, 4) for v in bmax)}")
        print(f"[gen] Dimensions (W, D, H): ({dims.x:.3f}, {dims.y:.3f}, {dims.z:.3f}) m")
        if issues:
            for iss in issues:
                print(f"[gen][WARN] {iss}", file=sys.stderr)
        if not (TARGET_MIN_TRIS <= total_tris <= TARGET_MAX_TRIS):
            print(
                f"[gen][WARN] Triangle count {total_tris} outside [{TARGET_MIN_TRIS}, {TARGET_MAX_TRIS}]",
                file=sys.stderr,
            )

        # Export GLB with packed textures, +Y Up, modifiers applied
        bpy.ops.object.select_all(action="DESELECT")
        for obj in created:
            obj.select_set(True)
        bpy.context.view_layer.objects.active = created[0]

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

    size_bytes = OUTPUT_GLB.stat().st_size
    print(f"[gen] Exported GLB: {OUTPUT_GLB} ({size_bytes:,} bytes, {size_bytes / (1024 * 1024):.2f} MB)")
    if size_bytes >= MAX_GLB_BYTES:
        print(f"[gen][WARN] GLB exceeds 10 MB limit!", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
