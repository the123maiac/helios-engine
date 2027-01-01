# Beginners Guide Plan

> **Status:** planned (design only; not implemented yet).
> **Related:** `README.md`, `ROADMAP.md`, `docs/EDITOR_ASSISTANT_PLAN.md`,
> `docs/AGENT_GUIDE.md`, `docs/scene.schema.json`.

## Goal

Help a first-time user go from launching `helios_engine.exe` to building, running,
debugging, and exporting a small playable scene in one sitting. The guide should
live both as an in-editor onboarding path and as a concise written quickstart so
users can learn by doing without reading the full system reference first.

## Audience and Prerequisites

- New user on Windows with a successful Release build (`build/Release/helios_engine.exe`).
- No prior Helios knowledge; basic familiarity with 3D editors or scripting helps
  but is not assumed.
- The guide assumes the default blank starter scene (`SunLight` + `Ground`) and
  uses only built-in assets, scripts, physics, and the standalone exporter.

## Learning Outcomes

By the end of the guide, a beginner should be able to:

1. Navigate the editor panels and understand the compact status bar/mode badges.
2. Select, move, rotate, and scale an entity with the viewport gizmo and Inspector.
3. Adjust lighting/environment settings and save a scene.
4. Enter Play mode, pause/resume, and understand the player controls.
5. Create and attach a Luau script using lifecycle callbacks (`onStart`,
   `onUpdate`) and `engine.*` helpers.
6. Set a breakpoint, inspect the call stack/locals, and use Continue / Step Into /
   Step Over / Step Out in the Script Debugger.
7. Export a standalone game folder and run `helios_runtime.exe`.
8. Optionally use the CLI/MCP tooling and Agent Assistant once comfortable.

## Guide Structure

### Chapter 0 - Launch and orient
- Launch from PowerShell:
  `.\build\Release\helios_engine.exe` (blank scene) or `--demo` / `--valley`.
- Tour the workspace: Viewport, Outliner, Inspector, Content Browser, Console,
  Script Debugger, status bar, and main menus.
- Identify `EDIT`, `PLAY`, and `DEBUG PAUSED` states in the status bar.

### Chapter 1 - Edit your first scene
- Select `Ground` / `SunLight` in the Outliner; inspect components.
- Use `W/E/R` gizmos and the Inspector to move/rotate/scale an entity.
- Add a simple prop via the editor/content workflow or CLI example.
- Experiment with undo/redo (`Ctrl+Z`/`Ctrl+Y`) and check the status message/undo
  labels.
- Save the scene (`Ctrl+S`) and note the JSON scene path.

### Chapter 2 - Light and look
- Adjust `timeOfDay`, sun/sky/fog, exposure, and quality controls in the
  Environment panel.
- Explain the quality presets and RT/raster fallback indicator.
- Optional checkpoint: capture a screenshot using the documented `--screenshot`
  flag.

### Chapter 3 - Play and physics
- Press `F5` to enter Play mode.
- Move with `WASD`, jump with `Space`, sprint with `Shift`, launch a sphere with
  left click; release cursor with `Esc`.
- Pause/resume and stop cleanly; explain that stopping restores the authored
  scene snapshot.

### Chapter 4 - Your first Luau script
- Create `assets/scripts/my_spin.luau` with a template:
  `python tools\helios_cli.py script create assets\scripts\my_spin.luau --template spin`
  (or use the in-editor/agent workflow when available).
- Attach it to an entity via Inspector or CLI:
  `python tools\helios_cli.py script attach assets\scenes\blank_starter.json --entity Ground --script assets\scripts\my_spin.luau`.
- Walk through `onStart(entity)` and `onUpdate(entity, dt)` and a few `engine.*`
  calls (`getEntityRot`, `setEntityRot`, `log`).
- Demonstrate hot reload: save the `.luau` file while playing and observe the
  automatic reload.

### Chapter 5 - Debug a script
- Open `View -> Script Debugger`.
- Enter Play mode and set a breakpoint (panel or `F9` while paused).
- Use `F6` Continue/Pause, `F7` Step Into, `F8` Step Over, `Shift+F8` Step Out.
- Inspect call stack, selected-frame locals/upvalues, runtime errors, and loaded
  scripts; explain `Abort` and clean stop.
- Guided exercise: breakpoint in `onUpdate`, step into a helper function, inspect
  an argument and a local, then continue.

### Chapter 6 - Share a standalone build
- Export with `scripts\export_game.ps1`:
  `.\scripts\export_game.ps1 -Scene assets\scenes\blank_starter.json -OutDir dist\MyFirstGame -Title "My First Game"`.
- Show the exported folder layout and run `helios_runtime.exe`.
- Mention the export size budget and referenced-asset manifest.

### Chapter 7 - Next steps
- Point to the Agent Assistant plan, CLI/MCP quick start, `--batch-commands`,
  documented scenes (`--demo`, `--valley`), and `docs/AGENT_GUIDE.md`.
- Provide a small troubleshooting table: missing build, script compile error,
  missing asset, no GPU/RT fallback, script not running (disabled component or
  wrong callback name).

## Delivery Formats

### Written quickstart
- Add `docs/BEGINNERS_GUIDE.md` as the canonical text version, derived from the
  same chapter content and linked from `README.md` and `Help -> Beginner's Guide`.
- Keep commands copy-pasteable from the engine checkout root, use only built-in
  assets, and cross-link relevant reference docs instead of duplicating them.
- Test doc links and key command snippets in `tests/test_agent_tools.py`.

### In-editor guide
- Add a non-modal **Beginner's Guide** panel or tab under `Help -> Beginner's
  Guide` (also accessible from a welcome card on first launch).
- Left column: chapter/step checklist with progress indicators. Right column:
  short explanation, `Try it` action button when safe, and `Show me` link that
  focuses/highlights the relevant panel or menu.
- Progress is stored locally under `.helios/` (gitignored); no telemetry.
- A `Reset progress` action restores the checklist.

## Implementation Architecture

```
GuideRegistry (docs + static step metadata)
   │
   ├── GuideStep { id, title, body, chapter, action?, completionKey }
   ├── EditorState::guideProgress (step ids -> complete)
   └── EditorUI::drawBeginnersGuidePanel()
            │
            ├── safe actions -> existing editor requests / AgentBridge commands
            └── completion predicates -> EditorState / Application events
```

- **Step metadata** lives in C++ alongside the panel (or a small embedded table)
  so the UI works offline without parsing Markdown at runtime.
- **Safe actions** call existing editor request flags (`requestPlay`,
  `requestNewEmptyScene`, open panel toggles) or documented batch commands. They
  must never bypass confirmation for destructive actions.
- **Automatic completion** can be wired in phases:
  1. manual checkboxes;
  2. detect simple events (played scene, saved scene, paused at breakpoint,
     opened debugger, exported game);
  3. optional mini-check states stored under `.helios/onboarding.json`.
- **Cross-linking:** the debugger chapter uses the actual `Script Debugger`
  panel and shortcuts; no duplicate debugger implementation.
- **Help content:** `F1`/Help modal gets a `Beginner's Guide` entry and the
  existing shortcut reference links to the relevant chapter.

## Delivery Phases

### Phase 0 - Written guide alignment
- Write `docs/BEGINNERS_GUIDE.md` for chapters 0-6 using only shipped controls,
  default assets, and verified commands.
- Link it from `README.md`, `ROADMAP.md`, and the Help menu; add offline doc/link
  checks.

### Phase 1 - Static in-editor checklist
- Add a toggleable **Beginner's Guide** panel with manual checkboxes, chapter
  navigation, and `.helios/` progress persistence.
- Include `Try it` actions for safe operations: open blank scene, enter Play
  mode, open Script Debugger, open Export help.
- Tests: panel toggles via menu/batch command, progress persists/reset, no
  actions run without explicit click.

### Phase 2 - Event-driven progress and guided demo
- Wire completion predicates for scene save, Play mode, breakpoint hit, script
  hot reload, and standalone export.
- Add a small `docs`-tested sample script snippet and optional "guided demo"
  scene action that creates a temporary tutorial scene under `assets/scenes/` or
  `.helios/` without overwriting user files.
- Tests: batch command/UI-equivalent flow advances the expected step IDs.

### Phase 3 - Polish and accessibility
- Add panel highlighting/focus hints, `Esc`/keyboard navigation, readable text
  wrapping, and compact mode for small viewports.
- Ensure all guide commands work in headless/doc checks and all screenshots/docs
  match the shipped UI labels.
- Link debugger/assistant onboarding together: after the debugger chapter,
  suggest the assistant plan when available; in the meantime point users to
  `docs/AGENT_GUIDE.md`.

## Acceptance Criteria

- [ ] A new user can complete the written quickstart from a clean Release build
      using only built-in assets and documented controls.
- [ ] The in-editor guide opens from `Help`, shows chapter progress, and persists
      progress locally without network access.
- [ ] Every shortcut and menu label in the guide matches the actual UI
      (`F5` Play/Stop, `F6` Pause/Continue, `F7` Step Into, `F8` Step Over,
      `Shift+F8` Step Out, `F9` breakpoint toggle, `Ctrl+S`, `Ctrl+Z`/`Ctrl+Y`).
- [ ] Guide links and key snippets are checked by offline tests.
- [ ] Guide actions are non-destructive or confirmed, and do not overwrite user
      scenes/scripts.

## Non-Goals (for the first implementation)

- A full video course or hosted documentation site.
- Replacing `docs/AGENT_GUIDE.md` or the scene schema reference.
- Mandatory telemetry/analytics or online accounts.
- Requiring the Editor Assistant or a model provider to complete the guide.
