# Scene runtime tools

This directory contains the scene-runtime smoke, parity, capacity and timing
tools, plus the validators shared by their reports. Paths in the CLI examples
below are relative to the repository root.

- `cooked_scene_smoke.py` exercises standalone and editor-hosted cooked scenes,
  replacement, cancellation and injected failures.
- `cooked_scene_parity.py` and `sampleproject_cooked_parity.py` compare source
  and cooked scene behavior. `sampleproject_cooked_runtime.py` captures and
  compares the rendered SampleProject scene.
- `renderer_settings_parity.py` checks FXAA settings in a copied project and
  compares source and standalone cooked captures on a desktop Vulkan session.
- `taa_validation.py` checks temporal edge accumulation, transparency, source
  and cooked parity, and history rejection and recovery across camera cuts in
  a generated scene. It requires desktop Vulkan and is not a visual-quality
  qualification for every scene or material.
  Build the test executable with `-DZENGINE_ENABLE_CAMERA_CUT_PROBE=ON` to
  enable its camera-cut scenario; the probe is excluded by default. Without
  it the scenario is reported as skipped; use `--require-camera-cut-probe`
  to make its absence a failure.
  Rejected history uses the reconstructed current image, including reactive
  pixels, so accepted and rejected frames share a sampling convention. Such
  pixels have no temporal accumulation and can still shimmer; returning raw
  jittered samples would not stabilize them and can reintroduce cut-frame pops.
- `taa_motion_validation.py` captures a generated opaque triangle moving with
  a fixed camera, verifies history reuse, visible movement and a clear strip
  behind the triangle, and reports edge statistics. Build `TemporalMotionFixture`, `Obelisk`, and `SceneCookProcess`;
  use `--output` with an empty directory to retain its captures. Set
  `ZENGINE_TEMPORAL_MOTION_REQUIRE_VALIDATION=ON` to require Vulkan validation
  in the registered CTest. This fixture does not measure general ghosting or renderer performance.
- `taa_stability_metrics.py` reports pixel variation across static, lossless
  PPM captures. For meaningful comparisons use the same scene, camera, region
  and sample phases; lower variation alone does not establish image quality.
  For example: `python3 tests/scene/taa_stability_metrics.py --region 0,150,1280,450 captures/*.ppm`.
- `cooked_capacity_probe.py` creates synthetic capacity fixtures.
  `sampleproject_cooked_timing.py` collects timing observations.
- `analyze_cooked_runtime_trace.py` and `analyze_cooked_timing_samples.py`
  analyze those observations. `compare_scene_capture.py`,
  `validate_scene_lifecycle.py`, `verify_scene_sanitizer_results.py` and
  `cooked_capture_identity.py` provide shared validation and provenance checks.
- `PlayLifecycleProcess` in `visual` mode captures a single Play/Stop cycle;
  `validate_play_visual.py` checks repeatability, restoration and a visible
  runtime movement control. Use a populated scene and retain the process exit
  code and validation log. This is a smoke test, not a reviewed reference.
- `validate_play_performance.py` checks a conservative bound for one captured
  Play trace, requiring complete frame records and the runner's launch hash. An
  outlier requires attribution; a passing trace does not qualify the full profile.
  On macOS, `PlayLifecycleProcess` supports `trace-visible`, and the validator's
  `--require-visible` rejects occlusion or unknown visibility observed by the
  engine's window polling during measurement. `--require-fixed-geometry` also
  requires the fixed test window's recorded framebuffer and viewport sizes.
- `analyze_play_trace.py` reports the cycle and most recent completed Play work
  for each render outlier. It also breaks down slow main-thread frames, counting
  overlapping scopes once in the covered total. Timing overlap and elapsed time
  are diagnostic and do not establish causation.
- `PlayLifecycleProcess` in `resources` mode records process-lifetime tracked
  allocator peaks, configured ceilings, and Play owner and thumbnail scratch
  reservations. `validate_play_resources.py` checks their structure, bounds,
  GPU budget refusals, lifecycle log and runner identity. Pool peaks need
  not coincide, CPU slab backing is nested, and driver residency and RSS are
  excluded; these observations do not qualify a calibrated resource profile.
  An optional count after the expected draw count asserts the number of distinct
  material bindings retained by the Play candidate.
  New cycle records also include request-to-first-submission timestamps; these
  do not measure GPU completion or presentation. Use
  `--require-first-submission` to reject legacy records without those timestamps.
  Resource mode also polls the first submission's GPU timeline and records an
  upper bound on completion; use `--require-gpu-completion` to require it.
  The main-thread poll can perturb timing, does not measure presentation and
  is not collected in frame-timing trace mode.
  On macOS, `resources-visible` records window visibility; pass
  `--require-visible` to reject occluded or unknown Play-cycle observations.
  Polling cannot prove drawable availability or visibility between polls.
  `--first-use-only` checks one visible, measured Play in a fresh runner;
  its timing does not establish a cold filesystem cache.
  Visible modes use a fixed-size test window and fail on observed framebuffer
  or viewport changes. `--require-fixed-geometry` requires its recorded sizes.

Run a tool with `python3 tests/scene/<tool>.py --help`. Run the Python checks
with `python3 -m unittest discover -s tests/scene/unit -v`.

For gameplay host parity, configure with `-DZENGINE_ENABLE_RUNTIME_DESKTOP_TESTS=ON`
and build `GameplayParityRuntime`, `GameplayParityEditor`, and `SceneCookProcess`.
Run `gameplay_host_parity.py --help` for the executable and asset paths. It
compares one fixed step with two named Lua behaviors across both hosts, exercises editor
Pause/Step/Stop across two successive Play worlds, and verifies that a third
Play can Stop and release the VM after a Lua instruction-limit failure on Step.
Each attached entity names a behavior and a `.zegameplay` manifest UUID. The
manifest maps `sample.move` and `sample.drift` to Lua script UUIDs. The runner
attaches both behaviors through the Inspector's session mutation path and
checks that an undeclared binding is rejected before Play. The cooker validates the scene's
named bindings and emits the manifest and exact `lua-source-v1` bytes without
loading Lua. The runner also cooks a script whose top-level code would fail if
executed, and checks that invalid bindings fail without publishing. Standalone
runs after the authoring tree is deleted and rejects missing or digest-mismatched
manifest and script objects. Neither host applies a partial transform update
when a behavior faults during the step. This remains an opt-in prototype; the
parity runner does not validate the regular editor's live reload.
The world owns the VMs: they compile before publication, start on the first
admitted step, and closes on Stop or teardown. Fixture limits include 16 declarations,
16 bound instances, 64 KiB per script, 256 KiB of shared Lua allocator bytes per world,
and 10,000 Lua instructions per protected call;
these are prototype limits, not shipping budgets.
The 256 KiB limit counts Lua-requested live bytes across the world's VMs and
reload candidates. They share an engine-owned slab sized at four times that limit plus 64 KiB for allocation metadata,
fragmentation and reallocation overlap (1,088 KiB with the default limit).
Arena page tracking and the separately owned world state add overhead; this
slab capacity is not a measurement of process RSS.
The VM and source-text arenas are independent owners, outside the memory
manager's configured root budget. `LuaFixedBehavior::MemoryUsage` exposes
the VM's live, peak, committed and reserved values for profiling integration.
The regular editor supports opt-in Lua authoring and Play. The stock standalone
runtime and `PlayLifecycleProcess` do not link Lua. Run
`ctest -R '^GameplayLuaFixtureTests$'` for the Lua boundary checks.

In a profiling-enabled build without Tracy, set `ZENGINE_LUA_RELOAD_PROFILE`
to a CSV path when running `LuaLiveReloadTest.RepeatedReplacementRetiresOldInstancesAndPreservesOthers`
to capture the reload source-read, validation, preparation, publication and
retirement scopes. The fixture timings do not measure a rendered frame.

To play the same sample from source and from a cooked package, create an empty
output directory and run:

```sh
python3 tests/scene/prepare_lua_movement_sample.py \
  --project /path/to/SampleProject/project.json \
  --cooker /path/to/SceneCookProcess --output /path/to/empty-output
```

The script copies `level01`, attaches `sample.move` to the player, adds a
visible goal beacon and an authored camera, and cooks that exact scene. With
`--game collect`, it instead attaches a player controller and three independent
pickup behaviors. Both use the same editor, runtime, and `Scripts/build_game.py`
export command. The script prints both direct launch commands.
Set `ZENGINE_ASSET_ROOT` to the packaged engine assets before launching. In the
editor, press **Play** and keep the pointer over the viewport. Use **Left/Right**
to move toward the beacon. Reaching it freezes the player and shows “Goal
reached — press R to retry.” **R** returns the player to the start and clears the
win. The standalone sample accepts the same controls when focused. Release keys
held before focus or Play and press them again. **Stop** restores the authored
view with no gameplay HUD and leaves the authored player transform unchanged.
In **Collect**, use **A/D** to visit all three pickups in any order. Each
disappears when collected, the HUD shows progress, and **Space** restores the
player and all pickups. The prototype moves a collected pickup under the
floor; it does not need a native visibility or collision API.

The goal and pickup samples use version 3 manifests. A declaration such as
`"collect.pickup": {"script": "<pickup.lua asset UUID>", "actor_refs": ["player"]}`
exposes a required `player` field on each pickup attachment. Its script returns
`{ update }` and reads `tracked.player`; it never embeds the Player's scene UUID.
Each behavior may declare up to four references to entities with Transforms in
the same scene. The per-step signature is
`update(dt, self, actions, tracked, bindings, settings)`: local position snapshots,
scalar action values, user-facing action key labels, and numeric settings. Scripts may return
`x, y, z, text`, or `nil, nil, nil, text` to leave their attachment unchanged.
The status overlay displays the first nonempty script text in stable binding
order (up to 63 printable ASCII bytes). Tracked positions are read-only, use
each entity's local coordinates, and are from before any of that step's Lua
writes. A missing tracked transform or invalid result faults the step without
publishing partial position or status writes. Legacy manifests still support
numeric tracked positions sourced from `{ update, tracked_uuid_1, ... }` and
the displacement callback used by the lifecycle regression fixture.
Neither API exposes ECS pointers or promises shipping API stability.

Versions 2 and 3 of `gameplay.zegameplay` declare the action names the script reads.
For example, `"sample.move_x": ["Left", "Right"]` exposes a held axis of −1 to
+1; `"sample.retry": "R"` is true only on the pressing step. Supported keys are
`A`–`Z`, `Left`, `Right`, `Up`, `Down`, and `Space`, with up to 16 named actions.
`actions` is a per-callback value snapshot, so modifying it cannot affect the
engine or another script. Version 1 bindings still receive the original
positional controls. Scripts using version 2 or 3 use the named table instead; the
positional movement and reset values are neutral. The sample banner reads its
key labels from the declared movement and retry actions.

To produce a movable macOS folder from the prepared `project.json`, see
[Build Game](../../Runtime/README.md#build-game-prototype-macos). The exported
folder includes a `Play.command` launcher and does not need the source project.

For interactive authoring, use the prepared disposable project or enable Lua
gameplay in the Hub. In **Details → Lua Behavior → Author Gameplay**, enter a
behavior name and select **Create Lua Behavior**. This writes a starter
`Assets/Gameplay/behavior_<name>.lua`, creates the manifest if needed, and writes
both UUID sidecars. An eligible selected entity without an attachment gets the
new behavior; existing bindings are not replaced. Edit the starter script in a
code editor. Use the same Inspector section to add entity references and save
numeric parameters for the attached behavior, or to save project-wide input
actions. Version 1 and 2 catalogs still load but are not rewritten by these controls.
With `ZENGINE_ASSET_ROOT` set to the packaged engine assets, launch regular Obelisk
(with editor Lua enabled, the default), or open the project from the Hub using
the same build:

```sh
Obelisk --launchEditor 1 --projectConfigFile /path/to/project.json
```

Select an entity with a Transform, then choose a name in **Details → Lua
Behavior**. For the pickup, select the pickup itself, choose `collect.pickup`,
then drag the Player from the Outliner into its `player` field. Use **Clear**
to remove a target, **Remove** to remove the attachment, or **Refresh** after
changing the manifest or scripts on disk. Play and Build Game require all
declared references to resolve to live entities with Transforms. The cooker
checks the captured scene and manifest before publishing, without executing Lua.
If an assigned entity is deleted,
clear or reassign that field before saving; the scene rejects dangling UUIDs.
Save writes the manifest UUID, behavior name, and named target UUIDs into the
scene. The same `pickup.lua` can therefore be reused on multiple entities or
in other scenes. A v3 behavior can also declare up to four bounded float settings
in `number_params`, for example `"pickup_radius": {"default": 0.13, "min": 0.01, "max": 5}`.
Edit the radius on one pickup and press Enter to store its override. **Reset**
removes the override so the instance uses the manifest default again. Lua reads
the resulting value as `settings.pickup_radius`. Attachment, reference and
radius changes support undo/redo and affect the scene's saved state.

For a macOS visible-window trace, use a copy of the project and a Debug runner:

```sh
runner="$PWD/Result.Darwin.arm64.Debug/Tetragrama/tests/Debug/PlayLifecycleProcess"
output="$(mktemp -d)"
cp -R SampleProject "$output/project"
python3 -c 'import json, pathlib, sys; p = pathlib.Path(sys.argv[1]); c = json.loads(p.read_text()); c["sceneList"] = [{"name": "level01", "isDefault": True}]; p.write_text(json.dumps(c, indent=2) + "\n")' "$output/project/project.json"
mkdir "$output/trace"
runner_sha256="$(shasum -a 256 "$runner" | cut -d ' ' -f 1)"
ZENGINE_ASSET_ROOT="$PWD/Result.Darwin.arm64.Debug/Obelisk/Debug/ZodiacEngine" \
  "$runner" "$output/project/project.json" "$output/trace" 4 0 trace-visible >"$output/process.log" 2>&1
runner_exit_code=$?
python3 tests/scene/validate_play_performance.py --cycles-csv "$output/trace/play-cycles.csv" \
  --trace "$output/trace/play-trace.csv" --engine-log "$output/trace/engine_dump.log" \
  --process-log "$output/process.log" --runner-exit-code "$runner_exit_code" \
  --runner "$runner" --runner-sha256 "$runner_sha256" --cycles 4 --warmup 0 \
  --require-visible --require-fixed-geometry --output "$output/report.json"
```

Raw M2 observations and their limitations are indexed in
[`scene-runtime-evidence`](evidence/README.md).
