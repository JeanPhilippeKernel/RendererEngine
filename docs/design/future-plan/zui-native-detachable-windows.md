# ZUI native detachable windows

**Status:** Implemented. The editor can detach and redock supported tabs and
groups across up to three floating dock hosts and restore the workspace on restart.
The Viewport has a native window path. Native Windows verification is tracked
in [#890](https://github.com/JeanPhilippeKernel/RendererEngine/issues/890).

**Goal:** Detach editor tabs/panels into native windows, move them to other
monitors, and dock or merge them back without losing panel, scene or editor
state. Support macOS, Windows and Linux. On Wayland, provide explicit window
and dock commands when the compositor does not support cross-window drag or
window positioning.

The older [floating windows sketch](ui-docking-floating-windows.md) describes
panels floating **inside one editor window**. It predates the current layout
and input/render ownership, and is not a complete native-window design.

## Current implementation

- `ZUIDockWorkspace` registers panel managers as hosts, checks view uniqueness,
  and supports validated cross-host tab and panel moves. The editor registers
  its main host. An `EditorFloatingDockHost` can register an empty dock host, build a
  moved view in its own context, and refuses detachment while it owns views.
  The editor connects individual panel moves to native window creation, the
  Window menu and cross-window drag on supported desktop backends. A version 6
  workspace snapshot stores all hosts, stable view keys, visibility, detached
  geometry and both boundary leaves of a panel's former neighboring subtree.
  Closing a detached window uses those leaves to restore the original split
  and proportion. Version 5 snapshots still load and the version 4 layout
  remains the startup fallback.
  Cross-window drags preview the destination tab or split using the same
  validation as the final drop. Escape cancels the drag.
- Floating dock hosts can hold multiple tabs and splits. The Content Browser can
  detach and display graph-generated thumbnails after their graphics work
  completes. A detached Viewport samples a dedicated copy of the scene color.
  Its input and picking follow the dock workspace owner. The Window menu provides Detach, Move, and Dock Back
  commands where global window coordinates are unavailable.
- The Window menu enumerates the editor panel registry. A startup extension view
  can register with a stable namespaced ID, a display title, and a detachable
  capability. IDs, not titles, identify views in the native layout and docking
  commands. This does not add a plugin loader or support unregistering live views.
- Each `ZUILayer` can bind and retire its own ZUI context, including independent
  modifier, pointer and focus-loss state. The floating dock host routes its native
  events to that layer. Both window kinds use the same GLFW clipboard and cursor
  handling. Committed native characters and clipboard input preserve UTF-8
  through text editing. Typing, multibyte deletion, copy, cut and paste were
  verified in the detached Content Browser search on macOS. Numeric edit
  drafts are keyed within each window's context. In a detached Details panel,
  Escape discarded a transform draft and Enter committed it to the editor
  session. The committed value survived redocking and could be undone from the
  main editor. The atlas renders
  its supported repertoire and uses a placeholder for unsupported Unicode
  glyphs. The macOS text-input client places the native candidate window at
  the active text field and previews marked text until commit. In SampleProject,
  the macOS Japanese input method produced marked text and committed `日本`
  in the detached Content Browser search. The AppKit client reported the
  candidate rectangle at the detached search caret. AppKit's
  UTF-16 selection maps to a caret or highlighted range in the UTF-8 preview.
  The preview belongs to the focused field in its own window. Windows uses
  its IMM composition messages for the preview and caret and keeps committed
  characters on GLFW's existing text path. On Wayland, text-input-v3
  protocol routes preedit and commits to the focused window and positions
  candidates at the field caret. The single-line field advertises up to
  4000 UTF-8 bytes around its selection and validates surrounding-text edit
  offsets against the advertised text. A deletion and replacement in one
  protocol batch form one undo step. The local Wayland protocol check covered
  focus transfer, stale edits, invalid UTF-8 offsets and teardown. The widget
  regression covered selection replacement, undo and rejecting an edit after
  the field changes. Under Sway, a native input-method client replaced a
  multibyte selection and its surrounding characters in the detached Content
  Browser search. The field reported the new text and caret over the protocol,
  and one Ctrl+Z restored the original text. In Sway with Fcitx5 Pinyin, the
  detached Content Browser displayed
  a marked selection during composition, then matched a Chinese-named file
  and folder after commit. Moving focus to the main Outliner cleared the
  unfinished composition and left both search fields unchanged, even when
  Fcitx5 sent a late commit. The current atlas substitutes glyphs for those
  characters. The native Windows IME check remains open. On
  X11, a focused text field requests XIM preedit callbacks through the
  engine's GLFW patch. ZUI renders the reported caret in the marked text,
  and GLFW owns filtering and committed-character delivery. Input methods
  without callback support retain the GLFW fallback when available. In two real
  GLFW windows on Xvfb, IBus Pinyin updated the preview as each key arrived,
  committed one UTF-8 string, and cleared the second window's preview on
  focus loss. This exercise did not inspect candidate placement visually.
- `GameWindow` can create a hidden auxiliary window with independent callbacks;
  `GLFWRuntime` shares GLFW lifetime. Native tests exercise two windows and
  two Vulkan surfaces, including rendering and retirement on each surface.
- `VulkanDevice` has one primary `VkSurfaceKHR` and `DeviceSwapchain`; render
  and resource-lifetime code references the primary frame and timeline. The
  primary editor now uses an independently instantiable ZUI overlay mailbox,
  and an auxiliary renderer owns per-frame GPU uploads. Editor-owned auxiliary
  contexts and payload production now have a per-window mailbox and bounded
  arenas, exercised with a moved dock view. A render session consumes this
  handoff, records and presents frames, and polls retirement; legacy and dynamic
  Vulkan paths are tested. The editor render loop drives an auxiliary session.
  Draw commands preserve
  texture generations where the producer supplies a handle; index-only
  commands remain explicitly unidentified. An auxiliary frame can acquire a
  deduplicated set of exact texture-version pins, rejecting unidentified, stale
  and conflicting identities. A per-frame descriptor snapshot can hold an
  independent binding set until presentation retirement; a two-window Vulkan
  test samples different retained textures and checks cancellation and reuse.
  The snapshot owns the pins through retirement. Its default resource-manager
  resolver checks tracked producer completion, graphics-family acquisition,
  image layout and exact retained identity; a completed synchronous font upload
  also supplies a proof. A direct write or reconstruction invalidates the old
  proof. The two-window GPU fixture exercises this resolver after its upload
  fence signals. The asset preview pass publishes its completed immutable
  images for auxiliary sampling. The scene graph copies the exact scene-color
  version while that resource is live. It transitions the dedicated copy for
  shader reads and orders future copies after auxiliary reads on the graphics
  queue. When the main window is minimized and the detached Viewport window
  is visible, the scene keeps rendering and accepting viewport input. This
  path reuses the graphics frame fences, timeline and submission callbacks,
  skips primary swapchain acquisition and presentation, and caps scene frames
  at 60 Hz. Restoring the main window resumes primary presentation. Both
  directions and camera input while minimized were verified on macOS.
- On devices with a spare presentation queue that can record copies, and
  transfer destination support for the window surface, the graphics owner composes
  ZUI into one image per detached window. The presentation worker waits on
  the draw submission's semaphore, copies the image, and presents on its
  own queue. The graphics owner skips composition while that image is in
  use. The worker retries copy submissions rejected for allocation pressure
  and drops a rejected present after retiring its synchronization objects.
  Queue reservation prefers the graphics family, then considers spare
  present-capable compute and transfer queues. On X11 with a compatible
  visual and a BGRA render format, a host without a spare presentation queue
  copies the composed ZUI frame into a mapped readback buffer. A worker
  waits for its graphics fence, then presents the pixels over its own XCB
  connection. There is one bitmap in flight per X11 detached window.
  On Wayland the worker copies into one of two shared-memory buffers, and
  the GLFW thread attaches the latest ready buffer to the native surface.
  Each buffer is reused after the compositor releases it. The render owner
  skips auxiliary drawing while both buffers are held. This path preserves
  the native surface scale and viewport managed by GLFW. On Win32 the
  worker draws a top-down bitmap through an independent cached device
  context. On macOS the worker prepares Core Graphics images and AppKit
  publishes them to a child layer. At most three image buffers are live.
  Core Animation can retain the pixels through a transaction or past the
  window's layer reset. The shared Vulkan presentation fallback requests
  mailbox mode and falls back to FIFO on surfaces without mailbox. Minimize and close events
  stop requesting new presents synchronously. The render owner continues
  polling submitted work to retire its leases. Render graph resize waits
  on its graphics, compute, and transfer queues only.
- Auxiliary swapchains support nonblocking acquisition. A separate presenter
  submits and presents frames using per-slot graphics and presentation fences,
  and can cancel an acquisition without waiting for the GPU on the render
  thread. The device can use `VK_KHR_swapchain_maintenance1` or
  `VK_EXT_swapchain_maintenance1`. A present allocation failure leaves the
  wait unqueued, so the presenter consumes the graphics signal with a fenced
  submission and releases the image. Out-of-date and surface-loss results
  still enqueue the presentation wait. The presenter polls the presentation
  fence before recreating the swapchain or returning the views to the main
  window. Injected results exercised all three paths on macOS. A driver that
  never signals an enqueued present fence still prevents that window's
  live-device retirement. On macOS, with the Console detached on a 60 Hz
  external display, the primary render interval measured 8.36 ms at the
  median with the presentation worker. The shared queue previously measured
  16.69 ms with the same scene and viewport geometry.
- A matched SampleProject run on Apple M4 Pro and MoltenVK kept the primary
  dock tree and 3024×1834 framebuffer fixed while detaching the Console onto
  the built-in 2× display. Across seven-second steady windows, main-frame p99
  went from 5.57 to 5.78 ms and render-frame p99 from 8.91 to 8.96 ms. Two
  detached render intervals exceeded 25 ms, with a maximum of 35.65 ms. The
  redocked phase had one such interval at 38.88 ms. Four native resize drags
  held AppKit event polling for up to
  1.56 s per drag while the render thread continued. Its resize-phase p99
  was 19.18 ms and its maximum was 28.95 ms. GPU allocator records went from
  77 to 84 and returned to 77, releasing 15.1 MiB on redock. Process RSS at the
  end of the three steady windows was 432.5, 441.1, and 443.9 MiB. This short
  run leaves long-session RSS stability open. The capture dropped zero
  records and Vulkan logged no validation errors.
- A separate capture with render-stage timings attributed two detached
  intervals of 25.01 and 26.48 ms to 22.35 and 23.68 ms spent joining primary
  render-graph recording batches. Primary submit and present together took
  at most 0.60 ms in those frames. In a complete replay the detached steady
  maximum was 10.39 ms. During four resizes, five of six intervals above
  25 ms spent 22.66–27.15 ms in primary `vkQueueSubmit2`. The sixth spent
  26.34 ms joining primary recording batches. The auxiliary render-thread
  call peaked at 0.27 ms during detached steady rendering and 0.89 ms during
  resize. Its duration does not measure GPU or driver contention between
  queues. The 35.65 and 38.88 ms intervals from the first matched run lacked
  render-stage samples and did not recur at the same points in the replay.
- AppKit and Win32 hold the main thread inside GLFW event polling during
  native resize tracking. Detached hosts now publish reflowed UI through
  their existing mailbox during that interval. AppKit uses a tracking-mode
  timer, while Win32 services size changes and a retry timer at up to 30 Hz.
  Vulkan submission stays on the render owner. The Viewport displays the
  current scene export during tracking and requests the final scene render
  extent when the regular editor update resumes. An AppKit run-loop probe
  verified timer delivery during tracking and cancellation on unbind.
  A SampleProject run at 2× drove three window sizes inside the AppKit
  tracking run loop during GLFW event polling. The detached Viewport
  published a matching Core Animation image at each size and shut down
  with Khronos validation enabled. A later run moved the detached window
  programmatically to an external 1× display and back to the built-in 2×
  display. It published matching bitmap frames at two sizes per display
  while the tracking run loop was active. Both runs simulated resize
  gestures while the desktop was locked. A later visible title-bar drag
  and picking check exercised both physical display scales.
- macOS Khronos validation layer 1.4.335 can crash during concurrent
  presentation. Editor runs keep its validation enabled with the
  submit-time synchronization check disabled for that layer version.
  On confirmed device loss, the render owner stops auxiliary submissions,
  drains the graphics queue and releases frame leases before reporting the
  failed window to the UI owner. A macOS fault-injection run reported loss
  from auxiliary acquire and queue idle, retired the detached swapchain,
  and exited cleanly.
- Without maintenance1, core Vulkan keeps a present semaphore per swapchain
  image and reuses it only after reacquiring that image. If acquisition was
  cancelled or a present was rejected before enqueue, the presenter consumes
  the pending semaphore and retains the acquired image for the next frame.
  Retirement polls the graphics fences before waiting for presentation queue
  idle. This wait can affect the primary renderer when both windows share the
  queue. It occurs on retirement, including resize and close, while frame
  submission uses nonblocking acquisition. A Linux X11 validation run hid
  maintenance1, injected submit and present allocation failures, and verified
  continued rendering, resize and redock with no validation errors. Overlay
  payloads from before a resize are skipped until the producer publishes matching
  dimensions. One explicit resize created one replacement swapchain.
  macOS tests exercise ZUI rendering on two surfaces using the production
  shaders, frame leases and pixel readback. The editor connects its ZUI payloads,
  texture leases and supported panel transactions to this path.
- With Vulkan presentation on both surfaces, a one-queue llvmpipe X11 run
  showed a 217.9 ms gap between primary presents after injecting 120.4 ms
  into an auxiliary `vkQueuePresentKHR` call. Both surfaces used mailbox mode.
  With X11 bitmap presentation, seven to eight primary presents completed
  during an injected 750 ms delay in the bitmap worker. Closing the detached
  window during a second 750 ms delay kept its native handle alive through
  retirement while the primary window presented ten more frames. The detached
  Viewport also passed minimize, restore, resize to 890×660, redock and
  shutdown with Khronos validation enabled.
- The detached X11 bitmap viewport ran for 105 minutes and 18 seconds of
  active editor runtime on single-queue llvmpipe after the readback barrier
  fix. Across 85 samples in the final 42 minutes, RSS stayed between 822.8
  and 830.6 MiB and ended at 823.5 MiB. The viewport still rendered at the
  end of the soak, then redocked and the editor exited cleanly after
  1,430,028 main frames. Khronos validation recorded neither of the original
  transfer synchronization hazards and logged no other validation errors.
- On one-queue llvmpipe under Weston, the primary window presented ten
  frames during an injected 750 ms delay in the detached Wayland worker.
  The detached Viewport rendered after restoring and again after detaching
  through the Window menu. Redocking and shutdown passed with Khronos
  validation enabled.
- On the same presentation path, SampleProject completed 24 consecutive
  Viewport detach/redock cycles and shut down cleanly after 29,021 main
  frames. Redocked samples held 19 file descriptors and 46–47 threads.
  After the first few cycles, most redocked RSS samples were near 844 MiB,
  transient peaks returned to that range, and the last sample was 844 MiB.
  Vulkan validation logged no errors across the cycles or at shutdown.
- On macOS, the SampleProject editor requested one Vulkan queue and used
  bitmap readback for the detached Viewport. An injected 750 ms pause during
  creation of the detached image allowed 90 primary presents. The detached
  frame was captured from its Core Graphics pixel provider, and the editor
  shut down with Khronos validation enabled. A hidden AppKit window check
  verified BGRA pixels, three-buffer backpressure, and retained images after
  layer reset. A later mouse-drag check used the separate Vulkan
  presentation queue on physical 1× and 2× displays.
- The Win32 worker matches the window's DPI context for client-size
  queries and GDI drawing, then restores its prior context. A cross-built
  two-window fixture ran under Wine and Xvfb at 144 DPI with the production
  presenter and live resize callbacks. The fixture confirmed that Windows
  reported 144 DPI for the detached HWND. It verified top-down BGRA pixels,
  dropping stale-size frames, resize notifications, minimize and restore,
  and continued UI message dispatch while a detached worker was delayed.
  The worker and target had different DPI contexts for five draws, and the
  worker's original context was restored after each draw.
  The current Win32 bitmap, live-resize, text-input and GLFW runtime units
  cross-compiled to x86-64 Windows objects with MinGW, along with the shared
  ZUI input and widget units.
  The native Windows editor run and hardware verification of
  alternate-family queue reservation remain open.
- On macOS, the existing Play lifecycle runner completed Play, Pause,
  Step and Stop in SampleProject with the Viewport detached. The runner
  verified that the runtime received the unsaved transform and grid edits,
  then recovered the authoring world and its undo history. The saved
  workspace still placed the Viewport in its detached host after shutdown.

## User-visible contract

- Drag a tab or group into a native window; move/resize it across monitors;
  dock as a tab or split into any eligible editor window. A destination's
  capacity, locked tabs and viewport rules are checked before the source is
  changed. A rejected/cancelled operation retains the original arrangement.
- A detached window can host tabs and dock splits. Closing it returns its views
  to the main workspace, preserving view identity and unsaved editor state.
  Closing the main window follows the existing editor close/save policy.
- The viewport can be detached and redocked with working camera input,
  picking, gizmos, asset drops, Play/Pause/Stop and correct resize/scale.
  There remains one active scene and one viewport owner; moving a view does not
  duplicate or recreate the scene, history or gameplay world.
- Layout, visibility, tab order, floating-window size and recoverable monitor
  placement persist across restart. Reset Layout restores the default workspace.
  Invalid files, removed views and disconnected monitors never make a panel
  permanently inaccessible.
- Windows have ordinary OS focus, keyboard navigation, clipboard, drag/drop,
  popups, dialogs, minimize/restore, resize and close behavior. Per-window DPI
  and different monitor scales do not change logical panel identity.

### Platform behavior

On platforms where pointer capture and screen coordinates support it, dragging
a panel across native windows shows drop targets and commits on release. A
Wayland compositor can deny global window coordinates and window placement;
the engine must not assume X11 behavior or call unsupported GLFW positioning
APIs as if they succeeded. On that path, **Detach to New Window** and **Move to
Window / Dock to Main** commands provide the same ownership and docking result;
the compositor chooses initial placement. The fallback must be discoverable and
keyboard accessible. Platform support is claimed only after interactive testing
on that backend; it is not inferred from compilation.

The Linux arm64 Debug build was exercised on Mesa llvmpipe. Under Xvfb, Detach
Viewport opened a second X11 window and closing it returned the view. Dragging
the Content Browser outside the editor opened a native window. Dragging it
back highlighted the target split and docked it on release. The X11 drag and
shutdown check completed with Vulkan validation enabled and no errors after
correcting the geometry descriptor limits, indirect-buffer write ordering and
primary swapchain transition. The Weston rerun verified Detach Viewport,
Dock Viewport to Main, moving Outliner into the detached Viewport window and
exiting while those tabs were detached. Vulkan validation logged no errors.
Weston still logged missing drag-and-drop cursor aliases.

Mesa llvmpipe exposed one queue, so the current Linux checks exercised shared
presentation. X11 restored the detached Viewport and Console together, resized
the Viewport, and returned each panel on native close. Weston restored the
Viewport and verified both Window menu commands and clean exit. Vulkan
validation reported no errors on either backend.

On macOS with MoltenVK, a 900×650 logical Viewport moved from the built-in 2×
display to a physical 1× display and recreated at 900×650 pixels. Picking on
the external display selected the actor in the Retina editor's Details panel.
Restart restored the detached window at the same position and size. Closing
it returned the Viewport to the primary dock. A simulated disconnect moved
the same window back to the Retina display, where the Viewport resumed
rendering at 2×.

In a separate SampleProject run, an OS mouse drag moved the same visible
detached Viewport by its title bar from the built-in 2× screen to the
physical 1× display. Its logical client area stayed 850×560 while the Vulkan
swapchain changed from 1700×1120 to 850×560. Captures on both screens showed
the same live scene and viewport controls. Picking the actor in the moved
viewport highlighted it in the scene and selected it in the main editor's
Outliner and Details panel on the 2× display. Khronos validation logged no
errors during the move or picking.

The editor resamples work areas on monitor connection changes and at a
low rate while detached windows are open. This detects taskbar, resolution,
and display arrangement changes that do not emit a connection event. The
editor preserves windows with reachable title bars and fits unreachable
windows using their native frame insets. On X11, changing only the EWMH
work area moved the same detached Viewport from [80, 120, 850, 620] to
[80, 410, 850, 590]. Expanding the work area left it in place. Redock and
shutdown passed with Vulkan validation. On macOS, a process-local work-area
simulation moved and resized the detached Viewport while preserving its
dock tree and views. The captured bitmap confirmed rendering after
recovery. In the physical unplug check, the same native Viewport moved from
the external display to its former position on the built-in display. It
retained its 850×560 logical client area and selected actor, then resumed
rendering with a 1700×1120 swapchain at 2×. Khronos validation logged no
errors. Hardware-driver coverage on native Windows remains open.

On X11, a mesh drop onto an exposed detached Viewport added one actor, while
releasing over a covering window left the scene unchanged. With an unsaved
mesh placement, Ctrl+N from the detached Viewport activated the main editor
and opened its consent dialog. The detached projection menu ignored clicks
while the prompt was visible and opened again after Escape cancelled it.

With the final Linux editor build running on X11, native file drops at two
positions on the detached Viewport toolbar imported zero assets. A drop of
the same uppercase-extension OBJ over the scene imported one mesh. The
editor used X11 bitmap readback with Khronos validation enabled. The smoke
check logged no Vulkan validation errors. The same check passed under Sway
using a native Wayland drag source and Wayland bitmap readback. The Wayland
trace recorded the final viewport-local drop positions at (100, 52) and
(265, 52) on the toolbar and (430, 325) over the scene. All three transfers
delivered the file URI, exactly one triggered an import, and Khronos
validation logged no errors.

## Ownership and state

```text
Main/UI thread                         Render thread
────────────────────────────────────────────────────────────────
Dock workspace                         shared Vulkan device/queues
  view registry + stable IDs             ├─ primary surface/swapchain
  workspace drag/capture                 └─ auxiliary surface/swapchains
  ├─ main window: tree + ZUI context          per-window frame slots
  └─ native window: tree + ZUI context         per-window ZUI payloads
        │                                    │
        └─ bounded immutable UI packets ─────┘
```

The workspace is authoritative for panel/view ownership; each visible view
belongs to exactly one host and one dock leaf. OS windows and dock nodes have
stable IDs plus lifetime generations. Each native window owns its own dock
tree, `ZUIContext`, input/focus state, logical dimensions and scale, and
retained UI payload slots. A workspace-level drag session identifies source
and destination by IDs/generations rather than retaining pointers into a
mutable tree. A window's visual order and focus come from the OS; tab/split
order inside it belongs to ZUI.

Native windows are created/destroyed and events are polled on the platform's
required UI thread. GLFW process initialization, callback ownership and
termination are shared and shut down only after the last window. Window close,
focus, input, text/IME, scroll, cursor and clipboard events carry the correct
window identity. A closed or regenerated window cannot receive stale events.
Only the focused view/window receives keyboard and pointer actions; losing
capture cancels drags and active interactions, including editor transactions.

Per-window contexts may share immutable theme/font resources through explicit
leases, but not mutable interaction/focus state or scratch arenas. View code
must use the supplied context rather than a process-static current context.
Cross-window dialogs and popups have an owning window and cannot leave capture
stuck when that window closes. Input transitions must preserve the existing
editor/gameplay routing and active-preview cancellation rules.

## Native window and renderer lifecycle

A detach is an asynchronous transaction:

```text
request → reserve panel/window/UI/render capacity → create hidden OS window
        → create/validate surface + swapchain on render owner
        → revalidate source and destination generations
        → transfer ownership and publish first UI frame → show window
```

Failure, cancellation, source close, app shutdown, or stale generations before
commit destroys the candidate in reverse order and leaves the source panel and
layout intact. Redock similarly reserves destination capacity before removing
source ownership. Post-commit close/resize uses normal retirement; it must not
pretend to roll back a published move.

The renderer uses the existing Vulkan device where the selected queue can
present to the new surface. It verifies surface support and format/present-mode
compatibility per window; an unsupported surface rejects detach without
corrupting the primary renderer. Each surface has independent acquire/present,
frame slots, image/fence/semaphore ownership, resize/minimize and swapchain
recreation. UI vertex/index buffers, payloads, descriptors and referenced
textures are retained until the exact submissions that use them complete.
The existing primary `SwapchainPtr`/timeline assumptions must be audited and
refactored; GPU completion for one window is not proof that another window or
its presentation has finished.

Destroy a native window only after UI/render readers, in-flight GPU work and
platform presentation no longer use its resources. Handle out-of-date,
surface loss, zero extent, device loss and close while work is pending. Queue
synchronization is explicit; do not call `vkDeviceWaitIdle` for routine drag,
resize or frame presentation. A blocked/minimized auxiliary surface must not
stall the main viewport or other windows. Resource and window-count limits are
finite and configurable; exact default budgets require measurement.

## Layout persistence and recovery

Introduce a versioned workspace layout that can describe multiple hosts,
window roles, per-window dock trees, stable view IDs, active/hidden tabs and
logical geometry. Preserve and migrate existing v4 layouts, including view
visibility and legacy titles. Validate duplicates, cycles, counts, topology,
non-finite values and unknown views into temporary bounded storage before
replacing the current layout. An unsupported/corrupt file falls back to a
recoverable default without losing registered views.

Save atomically using the existing safe filesystem approach; an interrupted
write must leave the previous usable layout. Store monitor identifiers only as
hints, clamp recovered geometry to available work areas where the platform can
provide them, and restore to a reachable default when a display disappears.
Wayland may choose placement; do not claim exact restoration when its compositor
controls window position. Window close and project/engine shutdown need a
consistent snapshot: no half-detached workspace is persisted.

## Delivery slices

1. **Workspace and transactions:** model multiple dock hosts, stable view/window
   identities, transactional cross-host moves, failure/close and compatible
   layout persistence. Keep existing single-window behavior working.
2. **Native window lifetime/input:** shared platform initialization, auxiliary
   windows, per-window contexts and event routing, focus/capture/close rules,
   DPI and the Wayland fallback. Use a test window before connecting live views.
3. **Rendering:** add bounded per-surface GPU state, per-window ZUI payloads,
   atlas/texture ownership and exact retirement; prove two independent windows
   can render, resize and close without disrupting the primary viewport.
4. **Docking integration:** detach/redock real panels, splits and tabs; support
   the viewport and editor interaction paths, restore saved workspaces and
   handle monitor changes.
5. **Qualification:** visual and interactive tests, platform backend matrix,
   long-session/resource and failure tests, profiling, and documentation.

Slices are dependency-ordered work toward the complete feature; an intermediate
single-window or blank-window test is not feature completion. The existing M3
Play and frame-stall/resource qualification requirements remain in force.

## Acceptance and validation

- Unit tests cover ownership uniqueness, all tab/group moves, capacity refusal,
  stale IDs, close during drag, cancellation, repeated split/merge, v4 migration,
  corrupt layouts and removed/missing views. No partial move or duplicate view.
- Desktop GPU tests create at least two real native windows, exercise resize,
  zero-size/minimize, concurrent submissions, surface failure and delayed GPU
  completion with Vulkan validation. Closing one never destroys shared GLFW,
  the device, an in-flight atlas or another window's resources.
- Interactive visual tests verify tab/whole-panel drag, native move/resize,
  dock targets, z-order/popups, focus, keyboard/IME, clipboard, pointer capture,
  mixed DPI and different monitor arrangements. Include the detached viewport,
  camera/picking/gizmo, asset drag/drop and Play/Stop with unsaved edits.
- Verify native-drag behavior on macOS, Windows and X11; verify the explicit
  Wayland fallback on a real compositor, recording unsupported capabilities.
  The owner runs local Windows tests; CI still builds/tests supported platforms.
- Repeat detach/redock/resize/close and shutdown with delayed CPU/GPU readers;
  establish bounded CPU/GPU/presentation resources and no monotonic growth.
  Measure main-frame and render stalls against a matched single-window baseline;
  record device, driver, monitor scaling, resolution and workload.
