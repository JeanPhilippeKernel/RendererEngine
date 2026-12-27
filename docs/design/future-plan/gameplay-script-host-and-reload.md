# Gameplay script host and live reload

**Status:** The C ABI host, Lua adapter and source-only editor reload are
implemented on this branch. The ABI is intended as a supported engine interface;
external backend loading and platform, race and performance qualification
remain before release. The C# backend remains proposed work.

**Scope:** A language-neutral gameplay scripting contract and the first
implementation of source-only Lua reload during editor Play. C# is a future
backend used to test the contract, not part of this implementation.

**Related:** [Lua Scripting](next-year-plans/lua-scripting.md),
[Scripting and Game Logic](scripting.md), and
[Game / Runtime Boundary](game-runtime-boundary.md).

## Goal and developer experience

A developer attaches scripts to scene objects and edits their exposed values using
the existing component and Inspector workflows. While Play is running, saving a
script reloads its affected instances without restarting the scene. An error in
the replacement leaves the previous version active and reports which script
failed. Unrelated instances keep running and retain their temporary state.

The host owns this experience and policy. A backend implements it for a
specific language. Lua is first; adding a C# backend later must not require a
separate editor workflow or a scene format tied to C# objects.

### Actor-facing Lua callbacks

```lua
return {
    on_create = function(self)
        self.state.elapsed = 0
    end,
    on_update = function(self, dt)
        self.state.elapsed = self.state.elapsed + dt
    end,
    on_fixed_update = function(self, dt)
        local transform = self:get_component("Transform")
        local p = transform.position
        transform:set_position(p.x + dt, p.y, p.z)
    end,
    on_reload = function(self)
        self.state.elapsed = 0
    end,
    on_destroy = function(self)
        log.info("Actor stopped")
    end,
}
```

Every callback is optional. `self` is the attached Actor; its data lives in
ECS components. `self.fields` contains declared numeric values,
`self.references` contains declared Actor references, and `self.actions`
contains named input. `self.state` belongs to one script instance and is
transient. Components and Actor method values are callback-scoped and must not
be retained. Declared references must be assigned to objects with a Transform
before Play; a referenced Actor destroyed during Play becomes `nil`. The
current API can read `Transform` and `RigidBody`; position writes and
`self:destroy()` apply only to the attached Actor.

`on_create` runs once immediately before that instance's first update, and
`on_destroy` runs once before a created Actor's components are retired.
Fixed callbacks run at the simulation timestep; `on_update` runs once per
active frame after fixed steps. Pause runs neither; Step runs one fixed step.
Reload replaces only affected instances, resets their transient state and
invokes `on_reload` before their next update without replaying `on_create`.
An instance that never reached its first update has no create/destroy callback.

```text
   Save script                       Play world
       │                                 │
       ▼                                 │
  Detect + identify asset                │
       │                                 │
       ▼                                 │
  Find affected instances               │
       │                                 │
       ▼                                 │
  Backend prepares candidate             │
       │                                 │
       ▼                                 ▼
  Validate ──failure──► keep old   Safe point between callbacks
       │                                 │
       └──────── success ───────────────►│
                                         ▼
                               Publish all affected replacements
                                         │
                                         ▼
                              Next scheduled gameplay update
```

This is an editor iteration feature. Standalone games continue to load cooked
script assets; live reload and authoring-file access are not enabled in shipped
builds by this proposal.

## Current implementation and gaps

- A project opts into Lua. The editor creates or attaches a Lua script and
  displays declared numeric and entity-reference fields. A generated gameplay
  catalog and script asset UUIDs connect those attachments to source files.
- Scene data currently uses `LuaBehaviorComponent`, the Lua manifest UUID and
  a behavior name. The cooker validates and packages script sources. The
  editor's runtime behavior preparation consumes captured `LuaWorldSource`
  resources, and standalone uses the cooked path.
- `RuntimeWorldBehavior` supplies prepare, update, release and status callbacks
  to the sealed runtime system catalog. On this branch, `LuaWorldState` drives
  a statically linked Lua adapter through the ABI; the adapter
  owns a separate `LuaFixedBehavior` VM per instance. Those VMs share the
  world's bounded Lua heap. The backend supports transactional replacement;
  the host still treats an update failure as a world failure.
- Lua chunks are compiled during preparation and initialized after publication.
  Their named callbacks receive an Actor, whose components remain backed by ECS.
  Execution uses bounded VM allocation and instruction limits. The current API
  supports named input, number fields, Actor references, Transform and RigidBody
  reads, own-position writes, logging and deferred self-destruction.
- Play captures its source and retains an authoring world. Its VFS watch
  deferral remains active through Play retirement. Normal authoring-side event
  delivery therefore cannot simply be assumed available for reload.

These observations describe the current implementation, not production
guarantees. There is no general C# backend, module import graph, external
backend loader or stable public plugin ABI today. The older scripting
design documents include pre-implementation statements and need reconciliation
when this proposal is accepted.

## Host contract

The **gameplay host** owns world and instance identities, lifecycle order,
script asset/version selection, reload decisions, budgets, diagnostics and
publication. A backend owns its language runtime, compilation, instances and
language-specific cleanup. The editor invokes maintenance at a quiescent
boundary; the standalone host has no live reload service.

The host and backend communicate through the engine's versioned gameplay C ABI.
Its host services are the common interface to engine capabilities across
languages. Its compatibility commitment begins after external loading and
platform qualification. The [backend ABI
proposal](gameplay-scripting-backend-abi.md) describes negotiation, ownership,
services and reload operations. The contract must represent:

| Host operation | Backend responsibility |
| --- | --- |
| Prepare a world | Validate the selected scripts and allocate unpublished world state. |
| Start and update | Run the declared lifecycle in stable host-selected order, report bounded diagnostics, and obey world ownership. |
| Plan reload | Describe the complete affected set and minimum reload unit, or refuse the request with a reason. |
| Prepare candidate | Compile and initialize unpublished replacements under admitted capabilities and budgets. |
| Publish / discard | Exchange the candidate as one generation at a safe point, or destroy it without changing the active generation. |
| Retire / stop | Revoke access and release backend objects only after readers and callbacks have quiesced. |

These names describe behavior rather than prescribed C++ signatures. Use the
engine's existing ownership, allocation and container patterns where they fit;
choose concrete interfaces only after checking their lifetime and allocation
requirements. Values crossing the host boundary are bounded, typed engine
values or validated world-scoped handles, not raw ECS addresses or retained
language object pointers. A backend cannot claim independent replacement when
its shared state or lifetime makes that unsafe.

The current scene and cooker store a Lua behavior attachment and field values.
A future language-neutral script component should
identify a script asset and stable behavior/type plus typed, schema-keyed
fields. It must not serialize VM handles, CLR objects, native pointers or
process-local IDs. Until the engine is stable, no backward-compatibility
commitment is made for those formats. Renaming the
component alone does not provide language independence. Multiple scripts per
entity and general game-defined component schemas are separate decisions.

## First reload policy

- **Trigger:** source bytes of an already declared Lua script change during
  editor Play. Resolve the changed path to its existing asset identity; verify
  the source and sidecar under the same project/VFS rules used by the editor.
- **Affected set:** all live instances of that script in the active world. If a
  supported future import graph exists, include its transitive reverse
  dependents and their instances. Lua imports are not currently supported, so
  the first version must not pretend such a graph exists.
- **Preserved:** the active runtime world, engine-owned current values,
  entity references and Inspector-authored values, other scripts' state, the
  retained authoring world and the scheduled instance order. The existing Lua
  number/reference fields are host-owned; no automatic migration of arbitrary
  Lua variables is implied.
- **Reset:** temporary language-owned state of affected instances, including
  closures and local variables. A score stored only in a Lua closure resets;
  one stored in an admitted engine-owned runtime field survives. This is
  visible in the reload diagnostic.
- **Lifecycle:** replacement chunk initialization happens during candidate
  preparation. `on_create` and `on_destroy` are not replayed for replacement;
  `on_reload` runs before the affected Actor's next scheduled frame or fixed
  callback. Its transient `self.state` starts empty.
- **Out of scope:** schema, default, manifest, identity or import changes;
  adding/removing fields; changing the scheduler; native module rebuilds;
  standalone reload; cross-language state migration. Detect incompatible
  changes and give a restart/re-enter-Play diagnostic rather than silently
  applying a partial reload.

The default value/reset policy is the proposed v1 behavior for review. It does
not change an authored scene file or save transient Play-world mutations back
to Edit mode.

## Transaction and safety

1. **Observe and snapshot.** Coalesce duplicate change notifications, resolve
   asset identity, and read bounded immutable bytes. Pin a content digest,
   manifest/schema identity, active world generation, instance identities and
   a monotonically increasing request generation. A later edit supersedes an
   earlier request. Incomplete writes are retried or reported; never publish
   bytes that could not be read consistently.
2. **Prepare away from publication.** The backend validates the source and
   prepares a candidate for every affected instance. Candidate initialization
   is protected by the backend's memory and execution limits. It has no access
   to mutable world services and cannot publish game commands, register
   callbacks, or modify the active generation. The initial backend ABI
   serializes calls on the world owner thread. Moving compilation to a
   worker-owned compiler state requires a separately admitted threading
   capability; the active Lua VM stays on its owner thread. Closures cannot be
   moved between Lua states. Any intermediate bytecode is host-process/build-
   specific and is not a portable cooked artifact.
3. **Admit at a safe point.** The world owner waits for active callbacks to
   return, then rechecks request, source, schema, world, entity and backend
   generations, the full affected set, and the capacity needed for publication.
   Stop, scene replacement and project close take priority and cancel pending
   candidates. A paused world may publish at a quiescent boundary without
   advancing simulation; Step still performs exactly the requested step.
4. **Publish or discard.** Once all checks and reservations pass, replace all
   affected instance references as one no-fail owner-thread operation, with
   no gameplay callback interleaved. If any pre-publication stage fails, discard
   every candidate and keep every old instance. Release old language objects
   only when no reader or callback can reach them. A later update failure is a
   gameplay failure, reported under the existing pause/Stop policy; it is not a
   rollback of the already published generation.

The promise covers host-managed state and effects. It cannot roll back native
process effects or arbitrary file/network operations. A backend is eligible for
this transaction only when candidate initialization is constrained sufficiently
to prevent such effects, or refuses reload. Neither in-process native code nor
C# code is a security boundary against hostile projects.

Lua VM stacks and failure state are instance-owned, with a shared bounded world
heap. Candidates compile and initialize separately, and the host validates the
affected set and source again before publishing. Retired VMs are released after
the pointer exchange. Allocation/error boundaries, race cases and frame costs
still require the acceptance work below.

## File watching and retained Play

The normal VFS watcher can be the source of notifications only after its Play
deferral behavior is explicitly extended. A bounded, read-only reload signal
must not consume, publish, reorder or drop the authoring events retained for
Edit-mode recovery. It must not change the frozen Play asset snapshot, registry,
scene, import state or retained authoring resources. Source bytes for a reload
are a separate candidate owned by the reload request.

On watcher overflow, missing identity, ambiguous rename, unreadable file or
loss of coverage, do not guess which script changed. Report that reload is
pending or requires a restart, and only resume after a bounded reconciliation
of the declared script set succeeds. Race tests must cover events arriving
while Play is admitted, active, paused and stopping, and ensure normal watcher
recovery still receives its events. An explicit retry action is useful, but
automatic source-change detection is part of the intended first experience.

## C# compatibility, later

A future C# backend should use the same host-visible asset identity, lifecycle,
typed fields, affected-set reporting and safe-point policy. The host asks the
backend for the **actual** minimum replacement set; it does not assume one file
always equals one independently reloadable unit.

For assembly replacement, a collectible `AssemblyLoadContext` can hold a
version of a game assembly. If multiple scripts share an assembly, replacing it
can affect all their live instances; referenced assemblies and dependents can
widen the set. Smaller independently built modules can reduce the scope, at a
build and dependency-management cost. Static fields belong to the replaced
context and reset with it; Inspector fields must be reconstructed from the
host's typed values. Renamed or incompatible fields follow an explicit schema
policy, not reflection-based silent data loss.

Before a context can unload, all references to its types and objects, event
handlers, delegates, scheduled work, background threads and host-held handles
must be released. `Unload()` initiates collection; actual unloading is
asynchronous and is not guaranteed while references remain. Detect retained
contexts, report them and bound accumulated generations/memory. Runtime hot
reload/Edit and Continue has different platform and edit restrictions; it is
an optional future capability, not a substitute for the contract above.

C# constructors, static initializers and user code can perform arbitrary side
effects or fail to terminate. A future backend must define how candidate
creation, side effects and quiescence meet the contract before promising
rollback. If it cannot prove that for a change, it must refuse live reload or
require a restart. No managed C# bridge, runtime deployment or cross-language migration is
selected by this document.

## Resource limits and diagnostics

The host admits old and candidate generations concurrently under explicit
per-world memory, compiler-workspace, source, instance and retirement budgets.
Allocation or capacity refusal leaves the old generation active. Limits and
latency targets require measurement on supported configurations; no particular
number is claimed here. Bound request queues, coalesce duplicate events and
cancel superseded work. Measure source read, compile, candidate initialization,
safe-point wait/publication, cleanup and total frame impact separately.

Diagnostics identify the asset, source revision, backend, world, affected
instances, stage, error location when available and whether the old generation
remains active. Report successful resets and required restarts. Instruction
limits do not interrupt a blocking native call or guarantee a wall-clock
frame deadline.

The current editor reports the script name and error on a failed replacement,
and confirms that the running version remains active. The complete structured
diagnostic context and measured resource and frame budgets above are still
qualification work, as are broader lifecycle race and platform checks.

## Delivery and acceptance

1. **Host boundary:** map current Lua behavior into the backend ABI
   and host lifecycle without changing its scene format, editor workflow, cooker or
   standalone behavior. Prove existing Play/Stop and sample-game parity.
2. **Replaceable Lua instances:** isolate instance/candidate failure and
   ownership; demonstrate that one instance's state can be replaced while
   another remains live. Keep code reload disabled until lifecycle and budgets
   are verified.
3. **Editor reload:** integrate bounded source detection with Play watch
   deferral, candidate preparation and safe-point publication. Ship only the
   source-only policy above; add clear diagnostics and recovery.
4. **Language-neutral persistence and additional backends:** separately design
   and migrate the component/codec and schema contract. Implement C# only with
   its own runtime, packaging, unload and platform qualification plan.

Acceptance requires, at minimum:

- Two scripts, multiple instances and repeated edits: only the affected set
  resets, current host-owned values survive, and unaffected state and ordering
  remain intact. Verify Play and Pause/Step behavior.
- Syntax, initialization, invalid descriptor, missing source, resource-limit
  and allocation failures leave all affected old instances operational.
  Exercise failure after publication separately and verify Stop still works.
- Race edit against another edit, entity/scene replacement, Stop, project close,
  shutdown, watcher overflow and recovery. Stale candidates never publish and
  retained authoring/asset state is not mutated.
- Repeat reload/retirement under load with bounded memory, check no stale
  callbacks or handles, and measure frame and safe-point costs without assuming
  an unmeasured hitch allowance.
- Verify scene save/reopen and cook/runtime parity with existing Lua scenes;
  fresh-process standalone execution must not depend on authoring source paths.
  Qualify each claimed platform; Windows validation may be performed separately.
- Exercise the host with a small fake backend whose reload unit covers multiple
  scripts and can refuse preparation. This tests the language-neutral contract
  without claiming a C# implementation exists.
