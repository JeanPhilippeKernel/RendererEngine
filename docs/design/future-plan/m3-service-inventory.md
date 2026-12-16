# M3 simulation service inventory

This inventory records the implementation and outstanding qualification for M3.
The approved ownership and transition requirements remain in
[Editor Play Mode](editor-play-mode.md) and issue [#874](https://github.com/JeanPhilippeKernel/RendererEngine/issues/874).

| Area | Supported behavior and limits |
|---|---|
| Fixed-step loop | Play binds the separate runtime world B. Pause discards elapsed wall time; Step runs one fixed simulation wave and returns to Paused. Authoring world A is not ticked. |
| ECS systems | The application declares an ordered, bounded catalog of trusted world-scoped callbacks. The runtime service validates its instance and activation bindings during each step. |
| Deferred commands | Runtime commands are bounded and owned by B. A failed command batch stops the step; spawn callbacks are not admitted. |
| Actors | Editor-only proxies remain in A and their authored entities reconstruct in B. Ordinary actor restoration requires a separate adapter and is rejected. |
| Physics and audio | Live physics and audio restoration are not supported by this Play scope. A scene requiring an unsupported service is rejected. |
| Material overrides | Nonempty per-entity material overrides are rejected: rendering and retained-resource capture do not yet apply and pin those overrides. Mesh-baked materials remain supported. |
| Authoring session | `EditorSession` suspends and resumes the same A without clearing its history or dirty checkpoint. Authoring commands are unavailable outside Edit. |

The service policy is fail-closed: gameplay is supported only when the application
explicitly seals its complete ordered list of trusted ECS systems, keeps their code
loaded for the engine lifetime, and the prepared service matches that list and its
command budget. Legacy world-tick registrations, actor restoration, live physics
and audio remain unsupported. Pure ECS reconstruction alone is not evidence that a
Play session can run. Input routing and public controls remain independent gates.
The default editor catalog contains no gameplay callbacks. Applications that
need simulation must supply their trusted ECS systems before editor initialization;
an empty catalog does not establish a scripting or actor runtime.

The editor's default light and newly dropped or created objects use explicitly
marked, plain `Actor` proxies for authoring compatibility. Their lifecycle is
disabled, their authored entities are reconstructed as ECS entities in B, and
the proxies remain attached to A. This does not restore actors or make actor
handles available in B: regular actors, including subclasses, still fail admission.

The main-thread coordinator records legal modes and request outcomes; its
generation is distinct from the scene-publication generation. The host performs
the guarded world and service switches. The owner cancels any active preview,
drops queued editor requests, and keeps the
same authoring scene, epoch, dirty checkpoint and history. Resume checks the
stored scene, actor, command, tick, application, renderer and device bindings
and tracked structural/hierarchy revisions; a mismatch remains suspended for
recovery. These guards do not detect arbitrary direct writes to
component data by external code. Service isolation, external-change handling and
the coordinator are connected as described below.

A suspended session can now capture its in-memory document into an unpublished
`SceneInstance` using a finite route owned by the candidate's scene-storage
lease. Snapshot construction runs on a worker and does not itself reserve GPU
resources, prove overlap admission, activate services or switch bindings. The
schema registry is frozen for worker use before Play begins; codecs that have
not opted into the candidate-local contract are rejected. The
host accounts for the retained authoring world, candidate and return capacity
separately. Capture checks the retained
scene's suspension checkpoint before and after reconstruction and accepts only
an Enter still in preparation. These revision checks cannot detect arbitrary
direct component writes; services must prevent them while authoring is suspended.

The owner-thread preparation helper now coordinates suspension, captures scene
settings after cancelling the current preview, reserves an existing scene slot,
and owns the isolated snapshot and optional CPU render candidate until cancellation.
An untitled scene does not require a fabricated source path. Failure or cancellation
releases the candidate and attempts to resume the same authoring session; a
changed binding, publication generation or settings leave it suspended in an
explicit Enter recovery state. A snapshot or candidate can transfer to exclusive
worker ownership and return as the same engine instance. A transferred owner
keeps cleanup pending after cancellation until external users have drained,
preventing another preparation from reusing its storage. The editor's controls
and scene transition gates use this helper. A scene slot alone does not satisfy
the overlap budget.
Preparation can merge exact CPU pins from two quiescent authoring owners into
the snapshot. Conflicting versions fail without changing either source lease.
The retained resolver admits a mesh only while its current mesh, material and
texture CPU allocations match the snapshot's pins; individual cache accesses are
locked during CPU candidate construction. The host validates the authoring
closure after preparation and retains matching GPU versions before admission.
Play candidates now retain their prepared GPU
resource bundle after the initial frame is recorded; release follows candidate
retirement and existing render-reader drainage. CPU mesh payloads now have unique
identities carried into GPU geometry, and Play preparation rejects a bundle whose
mesh identities differ from the retained CPU versions. Material admission also
checks the CPU material version and the exact shader values and texture handle
generations captured during candidate preparation. A render-owner handoff can
now clone exact texture pins from a verified authoring frame into Play's resource
request; the request cannot proceed until every expected material is collected.
The preparation helper can tag a suspended authoring snapshot and the render
pipeline collects its material pins only after a complete frame is submitted.
Cancelled or incomplete frames do not publish the capture, and the external
candidate owner must retain its request until capture cleanup finishes. The
editor owns this preparation, tags suspended authoring frames and waits for
resource readiness.
Before recording, capture pauses managed texture writers in bounded slices after
active write scopes drain, pins expected images, and releases the pause between
slices. Captured pins protect those versions, and recording checks the eventual
frame against them. After submission, transfer to the scene request is also sliced.
Capture rejects direct command-buffer writes
whose GPU completion is not tracked. Scene-open, new-scene and save requests
are refused while authoring is suspended. Service and overlap admission and
runtime world switching are connected; qualification is still required.

Play capture now reserves a nonblocking pause of import-coordinator dispatch
before suspending authoring. Admission fails while a dispatched import, its
callback, or an enqueue operation is active. New enqueue requests are rejected
while paused. Queued jobs stay queued until cancellation or recovery has
drained the candidate and restored the authoring owner. This reservation does
not cover direct importer calls or callbacks that schedule separate work. The
import coordinator coalesces identical queued imports while retaining a bounded set of completion
callbacks; incompatible or full requests are rejected so recovery cannot mistake
a dropped import for completed work.
Import completion now rejects changed sidecar identity or source hash, a
replaced registry record, failed metadata publication, and a reported consumer
queue loss. It also hashes the source after the importer returns and rejects a
different hash before publishing metadata and loaded state against the current
record snapshot. A loss reported while the importer runs also rejects its
completion. This catches persistent source changes; it does not prove that
the importer read one stable source version or that asynchronous GPU work has
completed.
Recovery can track a bounded group of accepted imports through their callbacks,
including merged jobs, rejected requests and unexpected asset identities. Its
callback state survives owner reset, which does not cancel an accepted import;
shutdown delivers queued failures.
Unsupported source formats and a mismatched or missing expected sidecar fail
before enqueue without rewriting that sidecar. Callback success is not a GPU
publication fence, and the editor recovery owner is not yet connected.
Native meshes and materials have separate snapshot-guarded CPU staging paths.
They retain previous pinned payloads and keep registry records stale; both paths
hash and decode the same captured bytes. Stale material or texture
dependencies are refused. These paths do not establish watcher continuity,
update the sidecar or prove completion of renderer updates.
Engine shutdown closes import admission, drains accepted worker tasks, then
fails remaining queued jobs while their callback owners are still alive. A
dispatch pause does not prevent queued callbacks from being completed at
shutdown. This addresses teardown only; it is not an import or GPU readiness
fence for recovery.
The host also defers watcher delivery while preparation owns the authoring snapshot. A
change invalidates the candidate, and queued events replay after capture consumers
drain. The queue is bounded; overflow is reported and requests a project rescan,
which does not by itself prove that every lost event was reconciled. A persistent
recovery flag on both the context and asset registry therefore blocks later Play
preparation, including after that scan or replacement of only the VFS context.
A fresh context with a rebuilt registry is a separate lifetime, not a claim that
every source was reimported.
Verified overflow reconciliation remains open; direct registry and scanner
mutations are now covered by the source freeze described below.

The worker-side `WatchRecoveryAudit` can copy a bounded registry snapshot and
compare its existing source paths and sidecars without modifying the registry or
disk. It reports missing, changed, unreadable, unstable and concurrently changed
records. The caller supplies storage and source-size limits. This inventory is
not wired into Play. `WatchRecoveryTree` can separately enumerate a bounded,
retained physical root, including new and renamed paths, while rejecting
exhaustion, changed directory identities and observed directory timestamp changes.
Neither traversal proves a stable project snapshot or clears the overflow flag.
`VFSProjectInventoryRoot` anchors the mounted project backend while pinning the
mount topology; its tree excludes shadowed engine/cache mounts and the chosen
generated-cache subtree. The caller must still establish that this anchor and
the active native watcher refer to the same project, reconcile the registry and
caches, and establish watcher continuity before clearing the flag.
While a recovery observation is active, the context can capture its configured
watch path for a worker to compare against the inventory's native directory
identity. The owner revalidates the observation before using the result. This
rejects a different or replaced directory, but does not prove which directory
the native watcher actually registered or fence its queued events. The context,
captured path and inventory must remain alive and unchanged until the worker
returns and the owner completes revalidation.
The bounded comparison reports changed or missing registered sources and
unregistered scanner-supported files. It treats a rename as separate missing
and new candidates until sidecar identity has been verified; it does not apply
those differences. A rooted, strict sidecar reader can inspect a new candidate
without changing it and rejects observed source/sidecar instability. Registry
snapshots retain a bounded fingerprint of the source path and ordered importer
settings, allowing the audit to detect changes beyond the source hash. A matching
fingerprint does not prove that cached content was built from those settings;
the comparison marks metadata unverified until recovery revalidates or rebuilds
its dependent state. A changed sidecar UUID is reported separately from ordinary
metadata changes so reconciliation can reject the identity conflict.
The worker-side recovery plan now pairs missing paths with sidecar UUIDs, checks
bounded source hashes, and reports duplicate identities, unreadable sidecars
and content/settings differences. It can translate a valid plan into registry
changes and new-source work, rejecting identity conflicts and unreadable or
unstable observations. It does not authorize publication or clear recovery.
The registry exposes an exclusive, generation-checked recovery lease. It rejects
ordinary mutations while held and invalidates the lease if a mutation is rejected
or another loss is reported. Its snapshot-guarded rename preserves the existing
slot, marks the record stale atomically and refuses occupied destinations. It can
also mark an unchanged record stale and notify its existing reload and stale
listeners. A bounded worker traversal can collect the complete dependent graph
under that lease, including cycles and shared dependencies. Removal notifications
can be delivered while the record remains readable, followed by guarded removal
of the record and its dependency edges. A bounded batch can apply a verified
change set and mark its complete dependent closure stale before removals; shared
dependents are notified once. The caller must revalidate or rebuild affected
assets and await cache publication. A loss can race an
applied change or callback, requiring
reconciliation to restart; it does not roll back changes or notifications. The
lease does not verify the filesystem or watcher, or clear recovery; orchestration
remains outstanding.
Renderer hot-reload queues a mesh replacement after the new CPU payload is
published, rather than when the old payload first becomes stale. Recovery can
request an upload for a specific staged CPU version and check the render-thread
binding against that version and the completed batch timeline. Upload failures
and full queues report recovery required. This mesh proof is not yet connected
to an editor recovery owner and does not prove material or texture readiness.
Texture reload admission is deduplicated and reports queue loss; a failed
replacement keeps the old texture and requires recovery when no newer reload
supersedes it. A separate recovery transaction decodes the audited source
snapshot, stages the pixels, and guards publication on GPU acquisition and the
current registry and descriptor. A Linux software-Vulkan test exercises that
transaction with a test descriptor provider; the editor does not yet orchestrate
it, and it does not establish watcher continuity.
Recovery can hold a watcher observation lease despite the existing loss. New
delivered events, further loss reports, registry replacement and watcher shutdown
invalidate that observation. It does not fence native or debounce queues and
cannot by itself authorize clearing the recovery flag.
Play and recovery observations now refuse admission while the debouncer has
pending events and flush its polled events without the usual delay while the
lease is active. Events still waiting in a native queue need a separate native
continuity fence; this change does not establish one.
On macOS, a synchronous FSEvents flush alone is not sufficient evidence for that
fence: a preceding file write was observed after the flush completed. Recovery
must not clear the loss flag on the basis of that flush or a fixed delay.
Nor is the historical-stream completion marker a fence for prior filesystem
writes: locally, writes flushed before stream creation were delivered after that
marker. A continuously observed stream and its delayed events require a separate
reconciliation and publication protocol.
Changing a live macOS watch set also reports potential lost coverage, because
rebuilding the stream from the current event ID leaves a continuity gap.
macOS watches root-path changes and treats root/volume changes as lost coverage;
Linux reports root moves, unexpected root-watch removal and unmounts as loss.
Equivalent Windows root-change coverage and cross-platform ordering still need
qualification.
Native event handoff queues are bounded and report saturation as lost coverage
without growing their event buffers on the watcher thread. Linux and Windows
also bound their per-read event batches; event-buffer allocation failure prevents watcher
startup. Linux reports a recursive directory-capacity limit as lost coverage
instead of asserting. This does not establish a native continuity fence.
Directory enumeration now reports backend I/O failures instead of returning a
partial or empty merged listing; a directory absent from one overlay remains
eligible to be supplied by another. This is a prerequisite for reliable
recovery, not a complete enumeration or reconciliation protocol.
Project scans preserve an existing sidecar's import hash when source bytes have
changed and mark the registry record stale, including on first discovery. Import
enqueue still updates metadata separately, so a scan alone is not an import
receipt or a recovery fence.
Windows reports an unmatched rename old-name notification as lost continuity;
Linux pairs inotify move cookies across read buffers in a drain and reports an
unmatched old name or read failure as lost continuity. An ordinary move out of
the watched root can therefore also require recovery until a complete recovery
protocol is available.

The host inspects the authoring world for required gameplay,
actor restoration, physics, unclassified components and outstanding commands.
Its admission report rejects unsupported services and only grants an activation
permit after the required reservations and binding checks succeed. A reserved CPU
frame mailbox slot covers only the return-frame storage and is released on
cancellation. A separate movable reservation holds a scene-resource preparation
slot and can be consumed by a later admission without losing it on validation
failure. Neither reservation allocates return GPU resources, runtime service
capacity or retirement capacity. `TryEnterPlay` reports the rejection
without switching bindings or advancing the scene generation. A prepared renderer
bundle and a free mailbox slot are not sufficient evidence for Play.
The host rechecks the suspended authoring bindings before each active preparation
pump, including while the candidate is externally held. A changed binding enters
recovery without using the replacement renderer; recorded capture work must finish
before its candidate is released and authoring can resume.

The capture host can reserve an owner-thread runtime service for a bounded,
explicitly supplied list of trusted ECS callbacks. Preparation does not run the
callbacks or switch worlds. Once attached at publication, the
fixed-step loop verifies the instance, generation, application and service
bindings after every callback; command saturation stops the step before its
deferred batch is flushed. Spawn callbacks are not admitted by this service.
Callbacks must not access authoring or mutate shared global state; this is a
contract, not a plugin sandbox. Cancellation releases the service before the
candidate. Supplying a list alone does not prove completeness: gameplay admission
requires an exact match with the application-owned sealed catalog and no legacy
world-tick registrations.
Direct ECS writes already made to B before a failed step are not rolled back.

The host can also reserve B's initial mailbox frame with its exact resource
request and future scene generation. It rejects a changed viewport extent or
resize sequence. Before publication, the frame token can be checked against
the pipeline, source scene, generation and resource identity. The return frame
can be refreshed in its existing reserved slot, even if all mailbox slots are
occupied, including after the return bundle is bound. A refresh rejects a
camera, viewport extent or resize sequence that differs from the prepared GPU
bundle and discards the old return-frame reservation. Admission inspection also
invalidates stale runtime and return frames. The publication helpers
also require a matching current view, captured before committing. A moved camera
or resized viewport requires a new GPU
preparation before publication.

The host can now start a second, generation-specific GPU request for the retained
authoring frame. It copies instances in bounded slices, captures exact material
and texture versions from an accepted authoring frame, and keeps the request
alive through capture cancellation and GPU retirement. The reserved frame slot
can be refreshed with that bundle after it becomes ready. A failed start retains
the reserved resource slot. Entry also requires the other admission checks.

The render graph can retain two independent preparation banks, including their
targets, framebuffers, backends and descriptors. The return request names the
exact prepared Play environment; the renderer retains its sky snapshot and
texture versions while preparing the return bank. An unactivated source that is
released invalidates the return. The return bank can restore the retained sky
after a runtime sky change, and switching banks is refused until an activated
bank finishes recording. Entry still requires the service, publication, source
isolation and retirement reservations.

An explicit environment preparation may reuse a published atmosphere when its
verified bake, scene settings, light and quality match. The resource revision
remains stable while the new request has its own revision. HDRIs follow the
normal bake path because their current source hash does not identify every
imported artifact version.

The host can publish the prepared runtime and retained authoring
bindings under the scene-publication guard. A returned runtime candidate keeps
its scene storage and CPU asset leases until its GPU preparation and delayed
readers drain; the transition ledger blocks another entry during retirement.
The host also gates simulation, pause and single-step on the exact runtime
bindings and releases those bindings during shutdown. A CPU-hosted lifecycle
test covers return, a delayed reader, repeated entry and shutdown. These paths
were initially private. The admission report accepts only an
explicit sealed ECS system declaration and still rejects unclassified services.
Stop pauses B and asynchronously rebuilds the retained return bank
when its camera, viewport or presentation changes. Failed preparation retains A
and supports retry; a newer view during preparation is rebuilt before publication.
Earlier focused tests covered failure and retry, repeated resizing, and the camera
buffer on Vulkan. The public runtime input/UI path and its gameplay service scope
still need end-to-end lifecycle and visual qualification.

On preparation entry, the editor retires cancelled gizmo and inspector pointer
owners, including queued inspector drags, without erasing a later physical press.
It invalidates pending object and hover picks. A failure before suspension leaves
the existing drag alone; a later failure retains the cancelled before-state.

The toolbar now submits transition requests and the owner-thread driver prepares
services and return/runtime frame resources before attempting entry. A read-only
runtime selection belongs to the runtime scene adapter, and inspector/hierarchy
authoring and project mutations are gated while Play owns the source. The scene
tab reads the retained authoring owner, so its dirty indicator remains independent
of runtime changes. Watcher conflicts are surfaced and replayed after retirement.
Physical input is sampled
before simulation; trusted runtime systems receive a bounded per-world action
frame through their `WorldCommands` argument for the duration of a step. Viewport
ownership, focus, text UI and transitions gate that frame. Edges and impulses
are consumed once; held inputs rearm after neutral. Editor camera input is
disabled while the runtime is active. These changes still require lifecycle,
input, visual and platform qualification.

Overlap admission now checks that the scene, candidate, asset, upload and device
arenas belong to configured bounded roots, accounts for every configured root's
page-rounded capacity and tracker storage, verifies each actual root belongs to
a distinct configured owner, accounts for the bounded thumbnail material-read
scratch arenas and the exact native page footprints of both world owners and
the shared material capture handoff, and checks the GPU allocation and
retirement ledgers. It also requires the prepared return frame and GPU resources.
These are implementation ceilings, not calibrated platform or RSS guarantees.
The sealed gameplay catalog remains mandatory; authored actor restoration, live
physics/audio and unclassified component services still reject entry.

Admission diagnostics now expose configured CPU arena capacity, currently
reserved arena and tracker bytes, admitted GPU bytes and its limit, and pending
retirement counts. These are separate snapshots, not an atomic total or process
RSS. The public host now dispatches
snapshot construction, asset lease merging and CPU candidate preparation to
bounded worker tasks; cancellation keeps authoring suspended until a worker
reading it has drained. The source component capability scan is also performed
on that worker; actor, system and command state is rechecked on the owner thread
at admission. While waiting for return resources, the host rechecks owner identity
without rescanning the retained assets on every frame. After acquiring the source
freeze, it validates the candidate's retained versions on a worker using separate
cache locks for each lookup. Publication checks that the validated candidate and
freeze still match. Before that final check, frame capture and resource preparation
verify the retained GPU material and mesh identities; they cannot activate a world.
The final mesh identity check does not rescan submeshes under the cache lock:
the worker validated their closure while gathering material bindings, and the
frozen identities and each material binding are checked again before activation.
Publication and preparation need timing qualification against large scenes.

Before snapshot preparation, the host pauses source loads after active mesh
decodes and thumbnail source readers drain. New mesh decode work is refused, so
its standalone decode arena cannot overlap the admitted worlds. Before publication,
the host also takes a nonblocking source freeze under the asset cache lock after
registry mutations and callbacks drain and pending texture deletions clear.
Registry writes and cache ingestion are refused while that freeze is held; completed GPU texture
replacements remain queued until it is released. Registry lookups expose const
records. A rejected direct registry mutation records that recovery is required
rather than claiming that the project was reconciled. Direct texture removals
are queued with their GPU retirement and applied after the freeze. The freeze
remains held through cancellation or return and reader
retirement, and is released before deferred watcher changes are replayed.
The cache still exposes legacy mutable data to engine code: trusted systems must
respect the service contract and avoid direct writes. This is not a sandbox.

For a clean retained document, a close request while minimized can proceed
without waiting for a drawable return frame. The runtime binding and session are
kept alive until render and worker readers join, then detached during shutdown.
A dirty document still needs the normal visible save/discard decision; the
editor requests window restoration on close. Window managers may refuse that
request, in which case return and the decision wait for a drawable window.
