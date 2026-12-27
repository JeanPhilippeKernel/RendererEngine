# Gameplay scripting backend ABI

**Status:** The C ABI header, lifecycle host, statically linked Lua adapter and
source-only editor reload are implemented on this branch. This is the foundation
of a supported engine interface; external backend loading and release
qualification are still required before the first compatibility commitment.
C# is not implemented. The sketches below omit details present in the header.

**Purpose:** Define the engine's common gameplay interface for independently
built game code and language adapters. The host-services ABI is the shared
route to engine capabilities; language adapters translate that same contract
into Lua, C# or another language's API. Lua is the first adapter.

**Related:** [Gameplay script host and live reload](gameplay-script-host-and-reload.md).

## 1. Boundary

```text
  Editor / runtime / cooker
             │
             ▼
  Gameplay host (engine C++)
    • scene, fields, scheduler, diagnostics, reload policy
             │
             │  versioned C backend ABI
             ▼
  Native backend adapter                   Supplied separately
    ├── Lua adapter ─── Lua C API ──────► Lua scripts
    ├── C# adapter ─── CLR hosting ─────► C# assemblies
    └── other adapter ──────────────────► other runtime
```

The ABI is the engine-owned boundary for gameplay: its host-services table
exposes engine capabilities and its backend table registers and drives a
language runtime. Native game code can use the same host-services contract;
language adapters translate it for scripts. Every language still needs its own
runtime integration, bindings, editor schema, debugger/build support and
packaging. A C# adapter may need a native/managed bridge behind this boundary,
but its gameplay operations must use the same engine service semantics.
The currently implemented services cover only a small part of the intended
gameplay API; broader Actor, component, physics, audio and UI capabilities
need their own lifetime, threading and permission contracts.

V1 is intended to be a **supported, versioned engine interface**. Before its
first release, finalize the public header and qualify it across the supported
platforms. After release, a major version preserves existing layouts and
semantics; compatible additions use size-prefixed records, new optional
capabilities and minor versions. Incompatible changes require a new major
version and explicit negotiation. Previously released backend fixtures must
remain part of compatibility testing.

The current Lua adapter is statically registered; independent compilation
alone does not implement external backend loading. A supported release also
requires a documented dynamic entry point, controlled discovery and packaging,
module lifetime management and cross-platform conformance tests. Signing and
native-module hot unload require separate policy and are not implied by this
interface. Native backends and project scripts are trusted in-process code,
not a sandbox.

The existing `RuntimeWorldBehavior` remains the engine's scheduling boundary.
An engine-owned adapter invokes backend operations through the ABI while
retaining the existing sealed schedule, Play world isolation and standalone
behavior. No public ABI exposes `Scene`, `WorldCommands`, `std::span`, engine
containers, C++ exceptions, STL types, allocator classes or Lua/CLR objects.

## 2. Lifecycle

```text
REGISTER BACKEND
  query version + validate function table and capabilities
              │
CREATE PLAY WORLD
  validate catalog / fields → backend prepares private world state
              │
FIRST ACTIVE UPDATE
  activate once → initialize each Actor on its first callback
  → run ordered fixed or frame updates → publish admitted results
              │
SOURCE EDIT DURING PLAY
  plan affected set → prepare candidate → safe-point publish or discard
              │
STOP / REPLACE SCENE
  cancel candidates → quiesce → release world → eventually release backend
```

Prepare does not execute gameplay. Activation may execute user code and can
fail; it is called in the existing admitted update phase, not inside a guarded
world-publication commit. A successful world creation transfers exactly one
backend-owned world object to the host. Release accepts a prepared but never
activated world as well as an active or failed world. No callback may reach a
world after its release returns. Pause schedules neither frame nor fixed
updates; Step admits exactly one fixed update. A reload can publish while
paused at a quiescent boundary.

One backend world can own multiple script instances, as the current Lua world
does. The host owns scene entities, attachment identities, per-instance field
values, execution order, script assets and their source snapshots. The current
ABI invokes `fixed_update` and `frame_update` once per host-selected instance
for their respective schedules and stages position writes until the entire
callback wave succeeds. Backend worlds own runtime objects,
closures and candidate generations. Multiple backends in one world and their
ordering require explicit host admission; the first Lua integration does not
enable mixed-language projects.

## 3. ABI shape

A backend query entry point returns a read-only table. The current Lua adapter
is statically linked via `ZE_QueryLuaScriptBackend`; a standardized dynamic
export is future work. Function pointers carry an explicit platform calling
convention. `struct_size` is the byte size
of the table actually supplied; major/minor versions and capability flags are
fixed-width integers. The real header must define export/calling-convention
macros for each qualified platform. The following abbreviated C sketch shows
the shape; supporting records and constants require the specifications below.

```c
/* Illustrative: not a compilable or published SDK header. */
typedef int32_t  ZE_ScriptStatus;
typedef uint64_t ZE_ScriptWorldId;
typedef uint64_t ZE_ScriptInstanceId;
typedef uint64_t ZE_ScriptCallToken;

typedef struct ZE_ScriptBackendWorld ZE_ScriptBackendWorld;
typedef struct ZE_ScriptReloadPlan ZE_ScriptReloadPlan;
typedef struct ZE_ScriptReloadCandidate ZE_ScriptReloadCandidate;
typedef struct ZE_ScriptHostAPI ZE_ScriptHostAPI;
typedef struct ZE_ScriptWorldDesc ZE_ScriptWorldDesc;
typedef struct ZE_ScriptStepDesc ZE_ScriptStepDesc;
typedef struct ZE_ScriptReloadRequest ZE_ScriptReloadRequest;
typedef struct ZE_ScriptDiagnostic ZE_ScriptDiagnostic;

typedef struct ZE_ScriptBackendAPI {
    uint32_t struct_size;
    uint32_t abi_major;
    uint32_t abi_minor;
    uint32_t reserved;
    uint64_t capabilities;

    ZE_ScriptStatus (ZE_SCRIPT_CALL *create_world)(const ZE_ScriptHostAPI*,
        const ZE_ScriptWorldDesc*, ZE_ScriptBackendWorld**, ZE_ScriptDiagnostic*);
    ZE_ScriptStatus (ZE_SCRIPT_CALL *activate)(ZE_ScriptBackendWorld*, ZE_ScriptDiagnostic*);
    ZE_ScriptStatus (ZE_SCRIPT_CALL *fixed_update)(ZE_ScriptBackendWorld*,
        const ZE_ScriptStepDesc*, ZE_ScriptDiagnostic*);
    ZE_ScriptStatus (ZE_SCRIPT_CALL *frame_update)(ZE_ScriptBackendWorld*,
        const ZE_ScriptStepDesc*, ZE_ScriptDiagnostic*);
    ZE_ScriptStatus (ZE_SCRIPT_CALL *stop_instance)(ZE_ScriptBackendWorld*,
        const ZE_ScriptStepDesc*, ZE_ScriptDiagnostic*);
    void (ZE_SCRIPT_CALL *destroy_world)(ZE_ScriptBackendWorld*);

    /* Optional as a complete group when code reload is advertised. */
    ZE_ScriptStatus (ZE_SCRIPT_CALL *plan_reload)(ZE_ScriptBackendWorld*,
        const ZE_ScriptReloadRequest*, ZE_ScriptReloadPlan**, ZE_ScriptDiagnostic*);
    ZE_ScriptStatus (ZE_SCRIPT_CALL *read_affected)(const ZE_ScriptReloadPlan*,
        ZE_ScriptInstanceId* output, uint64_t capacity, uint64_t* required);
    ZE_ScriptStatus (ZE_SCRIPT_CALL *prepare_reload)(ZE_ScriptBackendWorld*,
        const ZE_ScriptReloadPlan*, ZE_ScriptReloadCandidate**, ZE_ScriptDiagnostic*);
    void (ZE_SCRIPT_CALL *publish_reload)(ZE_ScriptBackendWorld*, ZE_ScriptReloadCandidate*);
    void (ZE_SCRIPT_CALL *discard_reload)(ZE_ScriptBackendWorld*, ZE_ScriptReloadCandidate*);
    void (ZE_SCRIPT_CALL *release_plan)(ZE_ScriptBackendWorld*, ZE_ScriptReloadPlan*);
    void (ZE_SCRIPT_CALL *collect_retired)(ZE_ScriptBackendWorld*);
} ZE_ScriptBackendAPI;

ZE_EXPORT const ZE_ScriptBackendAPI* ZE_SCRIPT_CALL proposed_backend_query(
    uint32_t host_abi_major, uint32_t host_max_minor);
```

- Query returns `NULL` for an incompatible major, or a backend-owned immutable
  table valid until the adapter is unloaded. A returned table cannot require a
  minor newer than the host offered. The host verifies the prefix before reading
  later fields, rejects missing required functions, checks capabilities and
  copies the admitted pointers while the adapter remains loaded.
- A minor version may append fields and optional functions; it cannot change the
  meaning, layout or calling convention of an existing field. Both sides check
  `struct_size` before accessing appended fields. A breaking change increments
  the major. Reserved fields must be zero on input and ignored on receipt unless
  a future compatible version assigns them meaning.
- Reload capability is optional, but when advertised every function in that
  group must be present and obey its transaction. The host validates affected
  identities and Lua advertises source-only replacement through ABI 1.3.
  Diagnostics report failures and restart requirements through the Console. Never infer safe
  reload, schema migration or sandboxing from language name.
- Table layout, record alignment, pointer width, calling convention, float
  representation and symbol naming must be specified and validated per target
  ABI/toolchain. A single process uses a matching architecture; a C ABI does
  not make a Windows DLL, Linux shared object and macOS dylib interchangeable.
  Test the header as both C and C++, with independently built modules and
  layout checks on each supported target.

`ZE_ScriptStatus` is a fixed-width integer with documented constants, not a C enum
whose storage width is implementation-defined. Failures leave output objects
null or otherwise in a documented empty state. A diagnostic is written into a
caller-owned bounded UTF-8 buffer with explicit capacity and written/required
lengths; truncation is reported. No backend exception, Lua longjmp, managed
exception or unwind may cross the C boundary. The adapter translates failures
to status and diagnostics at its own language boundary.

## 4. Ownership, handles and threads

| Item | Owner and validity |
| --- | --- |
| Backend API table and function code | Backend; valid while its binary remains loaded. Host keeps it loaded until all worlds, plans, candidates and callbacks are retired. |
| Host service table and context | Host; backend may retain the table only for the admitted backend lifetime. The opaque context is passed back, never dereferenced by the backend. |
| World, plan and candidate objects | Backend; opaque to host, destroyed through backend functions. A successful publish consumes its candidate; discard consumes an unpublished candidate. Each plan is released once after its candidate is prepared or abandoned. |
| World/Actor/instance IDs and call tokens | Host; opaque fixed-width values with world/generation validation. Invalid or stale values return an error. Zero is invalid. Values are never raw pointers or durable scene identities. |
| Asset IDs, field keys and source snapshots | Host; stable asset/schema identities have explicit byte representation and version. Views are borrowed only for the documented call. The backend copies data it needs to retain using admitted storage. |
| Diagnostics and output arrays | Caller; backend writes no more than capacity and does not retain pointers. A too-small array reports the required count without publishing a partial result. |

Persistent scene references use UUIDs and schema keys, not runtime handles.
Every string is UTF-8 pointer plus fixed-width byte count, not an assumed
NUL-terminated or locale-dependent string. Arrays have explicit element count
and capacity. Define exact byte ordering for UUIDs and any serialized values in
the final header; struct memory is never a persistence format. Buffer pointers
may be null only when the corresponding count is zero, unless a specific
operation documents a size-query form. Length arithmetic and host resource
limits are checked before allocation or copying.

V1 serializes backend calls for a world on its owner thread and forbids
unregistered backend threads or asynchronous callbacks into the host. The host
may perform bounded file I/O in separate engine-owned work; backend compilation
on a worker, cancellation and shutdown require an explicit capability before
such work can call a backend concurrently. A backend may use its
own internal workers only if a later capability specifies their complete
quiescence and lifetime; it cannot retain callback-scoped pointers or access the
world from them. Blocking native calls and uncooperative trusted backends
cannot be stopped by this ABI.

Each side frees only its own allocations. The host admits per-world backend,
compiler, snapshot and overlapping candidate memory against documented
budgets; an allocation route/accounting callback may be exposed by a later
version or by a separately specified v1 host service. Merely calling a host
allocator does not make foreign runtime memory bounded without complete
accounting. Capacity and OOM failures must leave the active world usable.

## 5. Host services and gameplay data

`ZE_ScriptHostAPI` is also a versioned, size-prefixed C function table. Current
services include:

- Read bounded named input actions, time step, host-owned number fields,
  validated Actor references, Transform and RigidBody values.
- Stage the current Actor's position and status, and request its deferred destruction.
- Emit bounded diagnostic text through the game log.

For example, the service table could expose the following typed calls:

```c
/* Illustrative signatures; records, status codes and layout still need review. */
typedef uint64_t ZE_ScriptActorHandle;
typedef struct ZE_ScriptText { const char* data; uint64_t size; } ZE_ScriptText;
typedef struct ZE_ScriptVec3 { float x, y, z; } ZE_ScriptVec3;

typedef struct ZE_ScriptHostAPI {
    uint32_t struct_size, abi_major, abi_minor, reserved;
    void* context;
    ZE_ScriptStatus (ZE_SCRIPT_CALL *read_number)(void*, ZE_ScriptCallToken,
        ZE_ScriptInstanceId, ZE_ScriptText field, double* output);
    ZE_ScriptStatus (ZE_SCRIPT_CALL *read_position)(void*, ZE_ScriptCallToken,
        ZE_ScriptActorHandle, ZE_ScriptVec3* output);
    ZE_ScriptStatus (ZE_SCRIPT_CALL *stage_position)(void*, ZE_ScriptCallToken,
        ZE_ScriptActorHandle, const ZE_ScriptVec3* value);
} ZE_ScriptHostAPI;
```

Reads use the snapshot for the current fixed or frame callback wave, so one
script's staged write does not change another script's view during that wave.
The host checks field type, Actor lifetime, finite coordinates and write permission;
the adapter translates failures into its language's error model. Real APIs
need documented limits and explicit status codes, not just these signatures.

A host-issued call token scopes these operations to one world, generation and
callback phase. The host validates it on each call; expired tokens and handles
fail. Data returned by a call is copied or borrowed only for its documented
lifetime. Candidate initialization receives no mutation-capable call token.
The backend cannot publish writes, create subscriptions or schedule work while
preparing a candidate. Native adapters are trusted and this check does not
prevent malicious code from making operating-system calls.

The host snapshots relevant input and validates/reserves the complete staged
write set before applying it. An unsuccessful update discards uncommitted
results; it must preserve the current Lua sample's pre-write observation and
whole-step result behavior. Existing `WorldCommands` is not assumed to provide
a general atomic multi-write transaction. Deferred self-destruction is available;
spawning, arbitrary component reflection, audio, UI and plugin services require separate capability and
lifetime contracts. Diagnostic logging is observable and is not rolled back.

ABI 1.1 adds an optional, call-scoped `log` host service. Lua scripts can use
`log.info("message")`, `log.warn("message")` and `log.error("message")`
inside initialization and Actor callbacks. Messages are limited to 1024 bytes and go to the
engine's GAME channel, including the script instance identity; the editor
Console receives the same events. The service validates the active call and
instance, and logging is not undone if the update fails. Candidate initialization
logs are bounded and held privately until the replacement is published; failed
or discarded candidates emit none. Lua errors include their
source line in the backend diagnostic and are also sent to that channel. ABI 1.4
adds optional source names for initial creation and reload. Editor Play uses the
verified project filename; source-independent cooked runs fall back to the
component identity when no filename is available.

The Lua adapter exposes typed Transform and RigidBody reads on the attached
Actor and declared Actor references:

```lua
return {
    on_fixed_update = function(self, dt)
        local transform = self:get_component("Transform")
        local target = self.references.target
        local target_body = target and target:get_component("RigidBody")
        if target_body then
            local p = transform.position
            transform:set_position(p.x + dt, p.y, p.z)
        end
    end
}
```

An absent component returns `nil`; an unknown type is an error. Transform
position, rotation (radians), and scale and RigidBody motion type, mass,
friction, and restitution are copied snapshots. Changing a copied table does
not change the world. `set_position` stages a finite local-space position on
the attached Actor; other Actor writes are rejected, and a failed callback wave
discards staged positions. Reads see the pre-write world throughout the wave.
Actor methods and component setters expire at the
end of their callback and must be reacquired on the next update. RigidBody is
currently a descriptor; these reads do not add physics simulation or forces.

`ZE_ScriptWorldDesc`, `ZE_ScriptStepDesc` and their nested records must specify stable
script/behavior identities, instance ordering, schema/version, typed fields,
source snapshots, current handles, limits and input snapshot lifetime. Start
with explicitly typed fixed-width number, boolean, Actor-reference and byte
view operations; define representations and validation before adding strings,
vectors, collections or opaque blobs. Unknown fields/types and missing
required values produce a diagnostic; they are never silently reinterpreted.
The existing Lua codec remains in use; no compatibility commitment applies
before the engine reaches stability.

## 6. Reload contract

A reload request contains a host-owned immutable source snapshot, asset and
schema identities, source revision and world/request generations. The backend
plans the **complete** affected set, including the minimum runtime unit and any
supported reverse dependencies. The host verifies that IDs belong to the live
world, contain no duplicates and match the admitted catalog. V1 Lua supports a
changed declared script, not imports; a future C# backend might report every
instance from an affected assembly. If a backend cannot establish a safe set,
it refuses the request.

`read_affected` supports a size query and then fills the host-provided array. A
plan and its borrowed data remain valid until `release_plan`; a prepared
candidate owns everything needed after plan release. Preparation compiles and
initializes a replacement without mutating the active generation. All candidate
instances must be ready, resources reserved and publication reduced to a
no-allocation, no-callback pointer/handle exchange before the host admits it.
The host rechecks world, instance, schema, source and request generations at a
quiescent boundary between callbacks. It then calls `publish_reload` once; ownership of
the candidate transfers to the backend's active world. It calls
`discard_reload` on every rejected or superseded candidate instead. After a
successful exchange, `collect_retired` releases the old generation and emits
buffered initialization logs outside publication.

`publish_reload` is a no-fail contract for a **trusted** backend. It must not
execute user code, allocate, block, invoke host callbacks or produce observable
side effects. A crash or backend violating that contract is not recoverable
rollback. Host-owned field values and runtime world data remain current; they
are read or bound from the host at publication/update, rather than restored
from a stale snapshot taken before gameplay continued. Temporary state of the
reported affected instances resets. Unaffected state and host scheduling order
remain unchanged. Syntax, load, descriptor or capacity failure before
publication keeps all old instances; a failure during a later update follows
the normal gameplay error policy and does not reverse the swap.

Stop, scene replacement or project close revokes admission, cancels pending
requests and drains callbacks before releasing anything. A newer edit supersedes
an older request. Watcher overflow, ambiguous identity or schema/manifest change
requires a verified reconciliation or restart diagnostic. The retained Edit
world, Play asset snapshot and normal deferred VFS event stream are not mutated
by candidate preparation. Detailed watcher integration is defined in the
[host proposal](gameplay-script-host-and-reload.md#file-watching-and-retained-play).

## 7. C# and other backends

A C# adapter can host CoreCLR and translate these calls to managed code through
its own managed/native boundary. This ABI does not define that bridge or make
arbitrary managed objects valid ABI values. Assembly identity, dependency
closure, target runtime packaging and debugger support are backend-specific.
A collectible `AssemblyLoadContext` may make an entire assembly or dependent
closure the reload unit. Static state in the old context resets, and strong
references, delegates, tasks or threads can prevent unloading. Unload is
asynchronous; bound retained generations and report contexts that fail to
retire. No claim of per-file reload is made when the assembly boundary is
larger.

Managed constructors and static initializers can perform side effects or fail
to stop. The C# backend must meet candidate isolation and quiescence before it
advertises transactional reload, or decline and request restart. Runtime
Hot Reload/Edit and Continue has a different capability and edit matrix; it
must be modeled separately. Python, native C++ and other adapters likewise need
their own lifetime, packaging and trust design. The backend ABI does not
provide those integrations automatically.

## 8. Delivery and acceptance

1. Finalize the public C header and conformance rules, including platform calling
   conventions, exact record layouts, ownership and the compatibility policy.
2. Implement an engine-owned ABI adapter for the existing Lua lifecycle. Keep
   the editor workflow, existing scene/cook data and standalone sample behavior
   unchanged. Do not advertise reload until its guarantees are implemented.
3. Build a separate C or C++ fixture against the header and exercise version
   negotiation, capabilities, errors and lifecycle. The fixture can describe a
   reload unit containing multiple instances; it is not a C# implementation.
4. Implement Lua affected-only reload and VFS/Play integration under the host
   proposal.
5. Add a supported loader and packaging workflow for independently built backend
   libraries, with a stable exported query entry point. Keep each library
   loaded until all worlds, callbacks and backend-owned objects are retired.
6. Qualify C and C++ adapters, version negotiation, old binary fixtures and
   dynamic loading on each supported platform before declaring ABI v1 stable.

Acceptance includes matching editor and cooked-runtime sample results; C and
C++ compilation and layout tests on claimed Windows/Linux/macOS targets;
major/minor/table-size and capability mismatch tests; buffer-size and stale
handle tests; prepared-but-unstarted release; error and allocation injection;
repeated create/stop/reload cycles; no callbacks after retirement; full
candidate rollback before publication; and thread/lifetime checks. Measure ABI
call and batching costs and reload memory/frame impact before making performance
or production-readiness claims. Existing manual Windows testing preferences
remain applicable until the user chooses otherwise.
