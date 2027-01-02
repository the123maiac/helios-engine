# Helios Engine — Beginners Guide

Build your first 3D game in **Helios Engine** in 10 minutes — no C++ required.

## 1. Launch the Editor

Download **`HeliosEngine-vX.Y.Z-win64.zip`** from GitHub Releases (or use `assets\windows\Launch_Helios_Editor.bat`):

```powershell
.\Launch_Helios_Editor.bat                 # Blank starter canvas
.\Launch_Helios_Editor.bat --scene assets\scenes\arena_starter.json   # Playable Solar Arena example
.\Launch_Helios_Editor.bat --valley        # Open-world Sunlit Valley showcase
```

**Essential Controls:**
- **Fly camera:** Hold `RMB` + `WASD` (`Q`/`E` down/up), scroll to adjust speed
- **Transform gizmos:** `W` move, `E` rotate, `R` scale, `F` focus selected entity
- **Play / Stop:** `F5` (`WASD` move, `Shift` sprint, `Space` jump with coyote time & jump buffer, `LMB` launch physics sphere)
- **Undo / Redo:** `Ctrl+Z` / `Ctrl+Y`, **Save:** `Ctrl+S`

## 2. Import 3D Models (`.glb` / `.gltf`)

- Use **`File -> Import glTF / GLB...`** or click **`+ Import GLB`** inside the **Content Browser**.
- Or drag and drop any `.glb` / `.gltf` file straight into the 3D Viewport.
- Helios automatically imports embedded textures (`baseColor`, `normal`, `metallicRoughness` / `occlusion` ORM, `emissive`), `KHR_materials_emissive_strength`, node `matrix` transforms, and synthesizes missing smooth normals & UV tangents.

## 3. Add Gameplay with Luau Scripts

Create a `.luau` file inside `assets/scripts/` (or attach one by double-clicking it in the Content Browser with an entity selected):

```lua
function onStart(id)
    engine.log("Ready on entity " .. tostring(id))
end

function onUpdate(id, dt)
    local rx, ry, rz = engine.getEntityRot(id)
    engine.setEntityRot(id, rx, ry + dt * 1.5, rz)
end
```

Press **`F5`** to run it! Scripts hot-reload automatically when saved. Use **`F6`** (Pause/Continue), **`F7`** (Step Into), **`F8`** (Step Over), **`Shift+F8`** (Step Out), and **`F9`** (Breakpoint) inside the **Script Debugger** tab.

See [`docs/LUAU_API.md`](LUAU_API.md) for every `engine.*` function.

## 4. Validate & Audit Your Scene

- In the editor: **`Tools -> Audit Scene`** checks missing meshes/materials, non-positive scales, and duplicate entity names.
- From CLI / CI:
  ```powershell
  python tools\helios_cli.py scene lint assets\scenes\arena_starter.json
  python tools\helios_cli.py scene audit assets\scenes\arena_starter.json
  ```

## 5. Use the Built-In AI Assistant

Click **`AI`** in the toolbar (or `View -> AI Assistant`):
- Paste an **NVIDIA NIM** (`nvapi-...`) or **Hugging Face** (`hf_...`) API key (or set `NVIDIA_API_KEY` / `HF_TOKEN`).
- Switch between **Builder**, **Luau Coder**, **LookDev**, and **Debugger** modes.
- Stream responses live from frontier open-source models (Kimi K3.1 Pro, Mistral Large 4, Nemotron 3 Ultra, DeepSeek V4, or any live `/v1/models` entry), review checkboxes inside Proposal Cards, and apply undoably (`Ctrl+Z`).
- No key? **Offline Recipes** (`Sunset`, `Neon Night`, `Build Shrine`, `Physics Tower`, `Spin Script`, `Fix Err`) work out of the box!

## 6. Play Multiplayer

Open `assets/scenes/arena_starter.json` (`File -> Open Playable Arena Example`), press `F5`, then press **`H`** to host or **`J`** to join on localhost/LAN. For internet play across NAT/routers, see [`docs/MULTIPLAYER_GUIDE.md`](MULTIPLAYER_GUIDE.md).

## 7. Export a Standalone Game (~5.5 MB)

```powershell
.\scripts\export_game.ps1 -Scene assets\scenes\arena_starter.json -OutDir dist\SolarArena -Title "Solar Arena"
```

This creates a self-contained folder with `helios_runtime.exe` (no editor UI), compiled shaders, and only the assets referenced by your scene.
