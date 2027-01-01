# Editor Assistant Plan

> **Status:** planned (design only; not implemented yet).
> **Related:** `README.md`, `ROADMAP.md`, `docs/AGENT_GUIDE.md`, `src/core/agent_bridge.cpp`.

## Goal

Add an optional in-editor assistant that helps authors understand and edit scenes,
scripts, and play sessions without leaving Helios. It should feel like an
extension of the existing editor and agent tooling, not a separate chatbot
bolted onto the side: it reads the current editor state, explains problems,
proposes concrete edits, previews changes, and applies them through the same
validated command surface used by the CLI, MCP server, and `--batch-commands`.

The assistant is a convenience layer, not a new source of truth. Everything it
can do must remain possible (and testable) through the documented CLI, MCP
tools, batch commands, or normal editor controls.

## Principles

- **Local-first and offline-capable.** No cloud service is required. The
  assistant must degrade to deterministic recipes and diagnostics with no model
  configured.
- **Explicit consent before mutation.** Read-only questions can run directly.
  Scene/script changes are shown as a preview and require confirmation.
- **Reuse the agent surface.** Prefer existing `AgentBridge` commands and
  `helios_cli.py` / `helios_mcp.py` capabilities over a second parallel API.
- **Reversible by default.** Applied edits participate in undo/redo; script and
  scene writes are backed up or snapshotted before commit.
- **Workspace-bounded.** All paths are resolved inside the checkout; edits outside
  the project root are rejected.
- **No hidden autonomy.** No background loops, no silent multi-step execution,
  no network access unless the user explicitly configures a provider.
- **Small and dependency-light.** Keep the engine binary and existing
  stdlib-only Python tooling free of mandatory third-party packages.

## User Experience

### Dockable panel

Add an **Assistant** tab (default: right/bottom dock, toggle under `View`) with:

1. **Header and status** - provider/mode badge (`Offline`, `Local`, `Configured
   provider`), busy indicator, stop button, clear-conversation action.
2. **Context chips** - attached automatically and editable by the user:
   - active scene path and dirty/unsaved state
   - selected entity (id, name, components)
   - current play/debug state (`Editing`, `Playing`, `Paused at file:line`)
   - recent errors from the Console and Script Debugger
3. **Conversation / activity log** - plain text responses, tool activity rows
   (`Read scene`, `Lint script`, `Proposed 2 edits`), and collapsible previews.
4. **Composer** - text input plus quick actions:
   - `Explain selection`
   - `Fix script error` (uses current debugger/console errors)
   - `Add a script to selected entity`
   - `Suggest lighting preset`
   - `What is paused?` (debugger-aware)
5. **Proposal card** - for any mutation: human-readable summary, unified diff or
   field-by-field change list, validation result (`scene lint`, `validate`, script
   compile check when available), and buttons:
   - `Apply`
   - `Apply and Play` (optional for playtest-oriented proposals)
   - `Copy command` (shows equivalent CLI/batch command)
   - `Discard`

### Modes

- **Ask (read-only):** inspect state, explain Lua errors, summarize scenes,
  suggest steps. Never mutates.
- **Propose (default for edits):** returns a deterministic edit proposal using
  tool calls; user applies manually from the proposal card.
- **Auto-apply (opt-in, explicit):** applies allowlisted reversible edits such as
  adding a breakpoint or updating a non-destructive render setting. Never enables
  arbitrary script writes without a confirmation.

## Architecture

### Components

```
EditorUI (src/editor/editor.cpp)
  Assistant panel / proposal cards / context chips
        │ requests + snapshots
        ▼
AssistantController (new src/core/editor_assistant.*)
  conversation state, context assembly, tool dispatch queue
        │
        ├── ToolRegistry ──► AgentBridge commands / offline diagnostics
        ├── ProposalStore ──► pending edits + validation + undo integration
        └── ProviderAdapter ──► OfflineRecipes | OpenAI-compatible HTTP (opt-in)
```

- **Main-thread execution.** Tools that touch ECS, scenes, volumes, or play mode
  run on the main thread in the existing application tick, queued like batch
  commands. Network/provider calls run asynchronously and never mutate engine
  state directly.
- **Context assembly.** Build a compact JSON context object from `EditorState`,
  `get_state` data, and `debug_state` when paused. Redact or omit paths outside
  the workspace. Truncate large lists with explicit counts.
- **Tool registry.** Phase 1 exposes a small, typed set:
  - `get_state`, `debug_state`
  - `scene_lint` (offline Python linter or in-process equivalent)
  - `list_assets`, `list_prefabs`, `script_list`
  - `scene_add_entity`, `scene_update_entity`, `script_create`, `script_attach`
  - `debug_set_breakpoints`, `debug_step`, `debug_continue`
  Each tool declares read-only vs mutating, argument schema, validation, and a
  stable error code.
- **Provider adapter.** Minimal interface:
  ```cpp
  struct AssistantProvider {
      virtual bool available() const = 0;
      virtual std::string name() const = 0;
      virtual AssistantReply send(const AssistantRequest&) = 0;
  };
  ```
  Ship `OfflineRecipesProvider` first (keyword/context-based deterministic
  helpers). A later opt-in adapter can call a user-configured OpenAI-compatible
  endpoint from a background thread; the engine never stores credentials in the
  repository and reads them from environment variables or a local gitignored
  config.
- **Proposal model.**
  ```cpp
  struct AssistantProposal {
      std::string id;
      std::string summary;
      std::vector<AssistantEdit> edits; // file text diff or structured ECS patch
      std::vector<AssistantCheck> checks;
      bool applicable = false;
  };
  ```
  Structured ECS edits execute through `UndoStack` transactions; file edits are
  written via temp-file + rename with a backup and reported as a single undoable
  editor action where supported.

### Integration points

- `EditorState`: assistant visibility flag, conversation/activity display state,
  pending proposal, context chips. No heavy provider objects in `types.hpp`.
- `Application`: owns `AssistantController`, pumps async replies, applies
  proposals during normal update, and groups edits into undo snapshots.
- `AgentBridge`: expose the same typed tool handlers so tests and external agents
  can drive the assistant's proposal evaluation through batch commands or IPC.
- `EditorUI`: new `drawAssistantPanel()` plus menu toggles in `View` / `Tools`
  and shortcut help entries.
- Script diagnostics: consume existing compile/runtime errors from
  `ScriptComponent::lastError` and `ScriptDebuggerState::errors`; when paused,
  include the selected frame, locals/upvalues, and call stack.

## Delivery Phases

### Phase 0 - Contracts and offline recipes
- Add `AssistantController`, `AssistantProposal`, and a minimal `ToolRegistry`.
- Implement offline recipes: explain selection, summarize scene, explain current
  compile/runtime error, identify selected entity's script, suggest render-setting
  adjustments using documented ranges.
- Add the Assistant panel in read-only/propose mode with context chips and a
  proposal card (Apply/Discard; validation via existing `scene lint` path).
- Tests: offline scripted requests produce expected proposals/JSON without any
  network or model; mutation requires explicit apply; paths outside workspace are
  rejected.

### Phase 1 - Validated edits and undo
- Add script creation/attachment and scene field update tools with previews and
  validation results.
- Integrate structured ECS edits with undo transactions; harden file writes with
  path checks, backups, and clear failure reporting.
- Add `--batch-commands` / IPC assistant proposal commands for deterministic
  tests and automation.
- Tests: apply proposal -> lint/validate -> undo restores exact prior state;
  failed validation blocks apply; malformed provider/tool output cannot mutate.

### Phase 2 - Provider adapter (opt-in)
- Add a provider interface with a disabled-by-default HTTP adapter configured
  through environment variables or gitignored local settings.
- Enforce bounded prompts, tool-schema-only outputs, timeouts, cancellation, and
  no-network startup behavior. Log provider errors locally without leaking keys.
- Tests: mocked provider responses through a local test double; no network calls
  when unconfigured; cancellation leaves editor state untouched.

### Phase 3 - Debugger-aware assistance
- `What is paused?` and `Explain this error` use `debug_state` (call stack,
  locals/upvalues, runtime errors, breakpoint hits) and propose concrete next
  actions: add/toggle breakpoint, step into/over/out, continue, or edit script.
- Script-focused suggestions remain proposals; the assistant can request a
  debugger action only after explicit confirmation from the proposal card.
- Tests: paused debugger scenario returns paused location, locals summary, and a
  valid action proposal; apply triggers the same debugger request path as UI.

### Phase 4 - Polish and discoverability
- Add quick-action buttons, command palette entries, and onboarding integration
  with `docs/BEGINNERS_GUIDE_PLAN.md`.
- Document configuration, privacy behavior, supported providers, and limitations
  in `docs/AGENT_GUIDE.md` and `README.md`.
- Add doc-link and offline tests to `tests/test_agent_tools.py` and runtime checks
  to a dedicated batch test.

## Safety and Privacy Checklist

- [ ] Default state performs zero network I/O and requires no API key.
- [ ] Read-only questions cannot mutate ECS/files; all mutations flow through
      proposals.
- [ ] Proposals display exact paths/fields and validation results before apply.
- [ ] Workspace path guard rejects absolute/relative escapes, symlink escapes,
      and writes to `.git/`, build outputs, and secrets/config files.
- [ ] Secrets and environment values are redacted from logs/context.
- [ ] Undo/redo restores structured edits; file edits are backed up before write.
- [ ] Tool execution is rate-limited/bounded per request and cancellable.
- [ ] Assistant activity is logged locally in Console without leaking provider
      credentials.

## Non-Goals (for the first implementation)

- Autonomous multi-minute agents modifying the project without approval.
- Bundling an LLM runtime or model weights in the engine binary.
- Cloud syncing conversations or telemetry.
- Replacing the CLI/MCP tooling; the assistant is another front-end over the same
  documented surface.
- Generating binary assets, meshes, or textures directly in Phase 0-1.

## Open Questions

- Should conversation history persist under `.helios/assistant/` per workspace,
  or stay session-local by default? (Current preference: session-local first.)
- Which structured file edit operations need undo support beyond scripts/scenes?
- What minimum offline diagnostics belong in the assistant panel before any
  provider support is added? (Target: scene summary, selection explanation,
  compile/runtime error explain, debugger state summary.)
