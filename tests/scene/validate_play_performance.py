#!/usr/bin/env python3
"""Check a conservative per-trace bound; this is not full profile qualification."""
import argparse
from bisect import bisect_right
import hashlib
import json
from pathlib import Path
import re

from analyze_cooked_runtime_trace import render_outliers
from analyze_play_trace import FRAME, analyze, overlapping_play_workers, read_cycles, read_trace
from validate_play_lifecycle import verify


def main_frame_work(records, window):
    starts = sorted(t for k, n, t, _ in records if k == "value" and n == FRAME[1])
    work = sorted((t, v) for k, n, t, v in records if k == "value" and n == FRAME[0])
    if len(starts) < 2 or any(a >= b for a, b in zip(starts, starts[1:])):
        raise ValueError("invalid main-frame sequence")
    first = bisect_right(starts, window[0]) - 1
    last = bisect_right(starts, window[1])
    if first < 0 or last >= len(starts):
        raise ValueError("main-frame coverage does not bracket the window")
    work_times = [t for t, _ in work]
    values = []
    for index in range(first, last):
        begin = bisect_right(work_times, starts[index])
        end = bisect_right(work_times, starts[index + 1])
        if end - begin != 1:
            raise ValueError("main-frame work is missing or duplicated")
        values.append(work[begin][1])
    return values


def render_intervals(records, window):
    intervals = sorted((t, v) for k, n, t, v in records if k == "value" and n == FRAME[3])
    work = sorted(t for k, n, t, _ in records if k == "value" and n == FRAME[2])
    if len(intervals) < 2 or any(a[0] >= b[0] for a, b in zip(intervals, intervals[1:])):
        raise ValueError("invalid render-frame sequence")
    selected = [i for i, (t, v) in enumerate(intervals)
                if t >= window[0] and t - v * 1_000_000 <= window[1]]
    if not selected or selected[0] == 0 or intervals[selected[-1]][0] < window[1]:
        raise ValueError("render-frame coverage does not bracket the window")
    for index in selected:
        if bisect_right(work, intervals[index][0]) - bisect_right(work, intervals[index - 1][0]) != 1:
            raise ValueError("render-frame work is missing or duplicated")
    return [intervals[i][1] for i in selected]


def require_visible_window(records, windows):
    events = sorted((timestamp, value) for kind, name, timestamp, value in records
                    if kind == "value" and name == "SceneLoad.Main.WindowOcclusionVisible")
    if not events or any(value not in (0, 1, 2) for _, value in events):
        raise ValueError("window visibility evidence is missing or invalid")
    if any(a[0] >= b[0] for a, b in zip(events, events[1:])):
        raise ValueError("window visibility events are ambiguous")
    start = windows["before"]["window_ns"][0]
    end = windows["after"]["window_ns"][1]
    prior = [value for timestamp, value in events if timestamp <= start]
    if not prior or prior[-1] != 1 or any(value != 1 for timestamp, value in events if start < timestamp <= end):
        raise ValueError("window was occluded or visibility was unknown during measurement")


def evaluate(cycles, records, process_log, engine_log, exit_code, require_visible=False, require_fixed_geometry=False):
    if exit_code != 0:
        raise ValueError("runner did not exit successfully")
    lifecycle = verify(cycles, engine_log, process_log, require_fixed_geometry=require_fixed_geometry)
    matches = re.findall(r"^play trace: records=(\d+) dropped=(\d+) expired=(\d+) exported=(\d+)$", process_log, re.MULTILINE)
    if len(matches) != 1 or tuple(map(int, matches[0])) != (len(records), 0, 0, 1):
        raise ValueError("trace capture is incomplete or its record count differs")
    diagnostic = analyze(cycles, records)
    windows = diagnostic["windows"]
    if require_visible:
        require_visible_window(records, windows)
    main = {name: main_frame_work(records, window["window_ns"]) for name, window in windows.items()}
    for name in ("before", "after"):
        start, end = windows[name]["window_ns"]
        if any(kind == "scope_ns" and stage.startswith("SceneLoad.Play.") and start <= timestamp <= end
               for kind, stage, timestamp, _ in records):
            raise ValueError("steady window contains Play work")
    if max(main["transitions"]) > 4.0:
        raise ValueError("a whole main-thread frame exceeds 4 ms; attribution is required")
    transition = windows["transitions"]
    commits = {name: values["max_ms"] for name, values in transition["commit_ms"].items()}
    play_cycles = [cycle for cycle in cycles if cycle["operation"] == "play"]
    for name in commits:
        times = [t for kind, stage, t, _ in records if kind == "scope_ns" and stage == name
                 and transition["window_ns"][0] <= t <= transition["window_ns"][1]]
        if len(times) != len(play_cycles) or any(sum(cycle["start"] <= t <= cycle["end"] for t in times) != 1 for cycle in play_cycles):
            raise ValueError("guarded commit records do not match the Play cycles")
    if any(value > 2.0 for value in commits.values()):
        raise ValueError("a guarded commit exceeds 2 ms")
    for name in ("before", "after"):
        render_intervals(records, windows[name]["window_ns"])
    intervals = render_intervals(records, transition["window_ns"])
    baseline = min(windows[name]["frame_ms"][FRAME[3]]["p95_ms"] for name in ("before", "after"))
    excess = max(0.0, max(intervals) - baseline)
    if excess > 8.0:
        raise ValueError("a whole render-frame interval exceeds steady p95 by more than 8 ms; attribution is required")
    steady_outliers = {}
    for name in ("before", "after"):
        outliers = render_outliers(records, windows[name]["window_ns"], baseline)
        for interval in outliers["largest_intervals"]:
            interval["overlapping_play_workers"] = overlapping_play_workers(records, interval)
        steady_outliers[name] = outliers
    return {"scope": "conservative bound for this trace only; not a frozen-profile or cross-platform qualification",
            "whole_main_frame_max_ms": {name: max(values) for name, values in main.items()},
            "guarded_commit_max_ms": commits,
            "steady_render_p95_ms": baseline,
            "steady_render_distributions_ms": {name: windows[name]["frame_ms"][FRAME[3]] for name in ("before", "after")},
            "steady_render_outliers": steady_outliers,
            "transition_render_max_ms": max(intervals),
            "transition_render_excess_ms": excess,
            "transition_render_intervals": len(intervals),
            "visible_window_required": require_visible,
            "fixed_geometry": lifecycle.get("fixed_geometry")}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cycles-csv", type=Path, required=True)
    parser.add_argument("--trace", type=Path, required=True)
    parser.add_argument("--engine-log", type=Path, required=True)
    parser.add_argument("--process-log", type=Path, required=True)
    parser.add_argument("--runner-exit-code", type=int, required=True)
    parser.add_argument("--runner", type=Path, required=True)
    parser.add_argument("--runner-sha256", required=True)
    parser.add_argument("--cycles", type=int, required=True)
    parser.add_argument("--warmup", type=int, required=True)
    parser.add_argument("--require-visible", action="store_true", help="reject macOS window occlusion observed during the measured windows")
    parser.add_argument("--require-fixed-geometry", action="store_true")
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    if not re.fullmatch(r"[0-9a-f]{64}", args.runner_sha256) or hashlib.sha256(args.runner.read_bytes()).hexdigest() != args.runner_sha256:
        raise ValueError("runner differs from the recorded launch identity")
    report = evaluate(read_cycles(args.cycles_csv, args.cycles, args.warmup), read_trace(args.trace),
                      args.process_log.read_text(encoding="utf-8"), args.engine_log.read_text(encoding="utf-8"),
                      args.runner_exit_code, args.require_visible, args.require_fixed_geometry)
    report["runner_sha256"] = args.runner_sha256
    with args.output.open("x", encoding="utf-8") as stream:
        json.dump(report, stream, indent=2, allow_nan=False)
        stream.write("\n")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError, TypeError) as error:
        raise SystemExit(f"unqualified Play performance trace: {error}") from error
