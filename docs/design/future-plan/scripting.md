# ZEngine — Scripting and Game Logic

**Priority:** P1 for rapid game-logic iteration
**Status:** An opt-in Lua gameplay prototype is implemented for editor Play and
cooked standalone execution. An experimental backend ABI and Lua adapter are
being implemented; live reload, a native game-DLL loader and a stable public
game API remain design work.
**Depends on:** an explicit game runtime boundary, stable ECS/scene schemas, system
lifecycle, and platform loading/security policy.

## Direction

Lua is the first hosted gameplay language, with a deliberately narrow prototype
API. Compiled game code, other hosted languages, and plugins have different ABI,
tooling, safety, persistence, and reload constraints; none is currently a stable
public ZEngine extension interface. See the [script host and reload proposal](gameplay-script-host-and-reload.md) for the proposed language-neutral direction.

The earlier `GameAPI.h`, `ZGame_*` entry points, loader, and reload sequence were
design sketches. They do not declare a supported binary contract. In particular, no
in-process hot reload is safe merely because ECS data is outside the dynamic library:
function pointers, component codecs, registrations, queued work, and live objects must
all have a defined teardown/rebuild protocol.

## Required design decisions

- Define the supported models beyond the Lua prototype: native game modules,
  additional hosted languages, or a constrained combination. State supported
  platforms, toolchains, debug/release compatibility, and distribution model.
- If native dynamic libraries are supported, define a versioned C-compatible ABI with
  opaque handles, explicit ownership, fixed-width types, and callbacks. C ABI text
  fields retain `const char*`; engine-internal C++ APIs use `cstring` where suitable.
- Define registration timing and the lifetime of systems, components, callbacks,
  background work, render passes, assets, and editor extensions. Do not unload while
  any code/data reference can remain live.
- Require stable schema keys, codecs, migrations, and unknown-data policy before
  plugin/game components become serializable. Process-local component IDs, C++ layouts,
  and raw memory bytes are not persistence formats.
- Define error containment, permission/trust model, observability, debugging, reload
  rollback, and production build behavior.

## Delivery order

1. Define an experimental language-neutral [backend ABI](gameplay-scripting-backend-abi.md)
   around the existing Lua gameplay lifecycle without changing current editor
   or standalone behavior.
2. Add affected-only Lua code reload after quiescence, callback invalidation,
   schema compatibility, and pre-publication rollback behavior are proven.
3. Design language-neutral persistence and qualify additional language backends
   separately. A native game module or third-party SDK needs its own ABI contract.

## Acceptance gates

- Invalid, incompatible, or failing game code cannot leave registered callbacks, tasks,
  render work, or component data referring to unloaded code.
- Scene load/save, Play/Stop, editor shutdown, and normal process shutdown obey the
  same extension lifetime contract.
- ABI/version errors and reload failures return structured diagnostics and preserve a
  runnable prior state where rollback is promised.
