# ZEngine — Lua Scripting

**Priority:** Next-year plan
**Status:** Opt-in prototype — trusted Lua behaviors can be attached by manifest
UUID and name, played in the editor, and loaded from cooked assets in a standalone
sample. Two example games (reach a goal, collect three pickups) use the same
opt-in host and exporter. Lua owns the game rules, retry, and status text.
The API below is still design work; live reload is not implemented.
**Depends on:** a stable scripting/plugin lifecycle, VFS asset policy, ECS/scene schema,
and a decision to support embedded scripting.

## Direction

Lua is a hosted-language prototype, not an extension of a shipped C++ game-DLL
system. The movement sample validates a narrow end-to-end path; the remaining VM,
binding, scheduler, coroutine, and performance requirements are not API commitments.

The prototype's v2 gameplay manifest also maps project-named actions to a
bounded keyboard set. The hosts reserve physical key slots before polling;
an unpublished world only copies its verified logical map. This keeps scene
preparation from rebinding input in a running world. Both hosts read the
routed fixed-step snapshot and give Lua a fresh table of scalar action values.
The attached-entity prototype can read its own and up to four declared tracked
local positions and stage a replacement for its own position. It reads the
same pre-write world during the entire step. No game-specific entity IDs or
status strings are required in the playable host. The old local-X callback
still runs in the lifecycle regression fixture. This does not provide general
component reflection, cross-entity mutation, or a UI scripting API.

## Required design

- Select the Lua version, distribution/licensing policy, allocator/GC limits, error
  reporting, debugger tooling, and main-thread ownership model.
- Expose capability-oriented bindings with validated opaque entity/component values.
  Scripts never retain raw ECS addresses, mutable pointers, or process-local IDs across
  callbacks or scene replacement.
- Define script asset identity, module imports, sandbox permissions, deterministic/replay
  policy, coroutine lifetime, cancellation, and errors at every engine boundary.
- Define authored script-component codecs using stable asset UUIDs and field schemas;
  runtime VM references/coroutines are rebuilt, never serialized.
- Specify reload only at a safe point that invalidates callbacks/tasks and preserves or
  explicitly resets state according to a documented migration policy.

## Acceptance gates

- Syntax/runtime errors, runaway work, cancellation, asset reload, scene replacement,
  and shutdown cannot retain an invalid engine object or stall a frame indefinitely.
- Script component scenes round-trip across a fresh process through declared codecs.
- GCs, coroutine limits, binding calls, and sandbox permissions have stress and
  adversarial tests before designer-facing use.
