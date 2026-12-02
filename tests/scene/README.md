# Scene runtime tools

This directory contains the scene-runtime smoke, parity, capacity and timing
tools, plus the validators shared by their reports. Paths in the CLI examples
below are relative to the repository root.

- `cooked_scene_smoke.py` exercises standalone and editor-hosted cooked scenes,
  replacement, cancellation and injected failures.
- `cooked_scene_parity.py` and `sampleproject_cooked_parity.py` compare source
  and cooked scene behavior. `sampleproject_cooked_runtime.py` captures and
  compares the rendered SampleProject scene.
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
