#!/usr/bin/env python3
"""Summarize Play trace evidence; this does not certify stall attribution."""
import argparse
import bisect
import csv
import json
import math
from pathlib import Path

from analyze_cooked_runtime_trace import render_outliers
from validate_scene_lifecycle import distribution


MAIN = ("SceneLoad.Play.Main.RequestPlay", "SceneLoad.Play.Main.RequestStop", "SceneLoad.Play.Main.Transition",
        "SceneLoad.Play.Main.ActiveResources", "SceneLoad.Play.Main.TagFrame")
OTHER_LOADING_MAIN = ("SceneLoad.Main.PlatformEvents", "SceneLoad.Main.VfsTick", "SceneLoad.Main.ImportTick", "SceneLoad.Main.SchedulerDrain",
                      "SceneLoad.Main.OverlayBuild", "SceneLoad.Main.PrepareScene", "SceneLoad.Main.PublishFrame",
                      "SceneLoad.Main.ImportPanelPoll", "SceneLoad.Main.Process", "SceneLoad.Main.CookedStartup", "SceneLoad.Main.ResourceAdmission")
PER_FRAME_LOADING_MAIN = OTHER_LOADING_MAIN[:8]
COMMIT = ("SceneLoad.Play.Main.EnterGuardedCommit", "SceneLoad.Play.Main.StopGuardedCommit")
FRAME = ("SceneLoad.Main.FrameWorkMs", "SceneLoad.Main.FrameIntervalMs",
         "SceneLoad.Render.FrameWorkMs", "SceneLoad.Render.FrameIntervalMs")


def read_cycles(path, cycles, warmup):
    with Path(path).open(newline="", encoding="utf-8") as stream:
        reader = csv.DictReader(stream)
        required = {"cycle", "phase", "operation", "generation_before", "generation_after", "start_ns", "end_ns", "cancel_worker_ready"}
        if not reader.fieldnames or len(reader.fieldnames) != len(set(reader.fieldnames)) or not required.issubset(reader.fieldnames):
            raise ValueError("incomplete or duplicate cycle columns")
        rows = list(reader)
    if cycles < 1 or warmup < 0 or len(rows) != cycles + warmup:
        raise ValueError("unexpected number of completed cycles")
    result = []
    for index, row in enumerate(rows):
        if None in row or any(value is None for value in row.values()):
            raise ValueError("malformed cycle row")
        cycle, before, after, start, end = (int(row[key]) for key in ("cycle", "generation_before", "generation_after", "start_ns", "end_ns"))
        operation = "play" if index % 2 == 0 else "cancel-dispatched" if index % 4 == 3 else "cancel"
        phase = "warmup" if index < warmup else "measured"
        ready = int(row["cancel_worker_ready"])
        if cycle != index or row["phase"] != phase or row["operation"] != operation or before < 1 or after != before + (2 if operation == "play" else 0) or not 0 < start < end or ready not in (0, 1) or (operation != "cancel-dispatched" and ready):
            raise ValueError(f"invalid cycle {index}")
        if result and (before != result[-1]["after"] or start < result[-1]["end"]):
            raise ValueError("cycle generations or windows are not continuous")
        entry = {"operation": operation, "phase": phase, "before": before, "after": after, "start": start, "end": end, "cancel_worker_ready": bool(ready)}
        if "first_submission_ns" in row:
            first_submission = int(row["first_submission_ns"])
            if (operation == "play" and not start <= first_submission <= end) or (operation != "play" and first_submission != 0):
                raise ValueError(f"invalid first submission in cycle {index}")
            entry["first_submission"] = first_submission
        if "first_gpu_completion_observed_ns" in row:
            completion = int(row["first_gpu_completion_observed_ns"])
            if completion and (operation != "play" or "first_submission" not in entry or not entry["first_submission"] <= completion <= end):
                raise ValueError(f"invalid GPU completion observation in cycle {index}")
            entry["gpu_completion_observed"] = completion
        result.append(entry)
    return result


def read_trace(path):
    records = []
    with Path(path).open(newline="", encoding="utf-8") as stream:
        reader = csv.DictReader(stream)
        if reader.fieldnames != ["kind", "name", "timestamp_ns", "value"]:
            raise ValueError("invalid trace header")
        for row in reader:
            if None in row or any(value is None for value in row.values()):
                raise ValueError("malformed trace row")
            name = row["name"]
            if not name.startswith("SceneLoad."):
                continue
            kind, timestamp, value = row["kind"], int(row["timestamp_ns"]), float(row["value"])
            if kind not in ("scope_ns", "value") or timestamp < 0 or not math.isfinite(value) or value < 0:
                raise ValueError("invalid trace observation")
            records.append((kind, name, timestamp, value))
    if not records:
        raise ValueError("empty trace")
    return records


def main_work(records, window):
    starts = sorted(timestamp for kind, name, timestamp, _ in records if kind == "value" and name == FRAME[1])
    work = sorted((timestamp, value) for kind, name, timestamp, value in records if kind == "value" and name == FRAME[0])
    frames = []
    inferred_bounds = 0
    previous_end = -1
    for end, duration in work:
        first = bisect.bisect_right(starts, previous_end)
        last = bisect.bisect_left(starts, end)
        if last - first == 1:
            begin = starts[first]
            inferred = False
        else:
            begin = end - duration * 1_000_000
            inferred = True
        previous_end = end
        if end >= window[0] and begin <= window[1]:
            frames.append((end, begin))
            inferred_bounds += inferred
    ends = [timestamp for timestamp, _ in frames]
    totals = {}
    unassigned = []
    per_frame = {index: {name: 0 for name in PER_FRAME_LOADING_MAIN} for index in range(len(frames))}
    full_frames = sum(begin >= window[0] and end <= window[1] for end, begin in frames)
    for kind, name, end, duration in records:
        if kind != "scope_ns" or name not in MAIN + OTHER_LOADING_MAIN:
            continue
        in_window = window[0] <= end <= window[1]
        in_boundary_frame = frames and frames[0][1] <= end <= frames[-1][0]
        if not in_window and not in_boundary_frame:
            continue
        index = bisect.bisect_left(ends, end)
        if index >= len(frames) or end - duration < frames[index][1]:
            unassigned.append({"name": name, "end_ns": end, "duration_ms": duration / 1_000_000})
            continue
        totals.setdefault(index, []).append((end - duration, end))
        if index in per_frame and name in PER_FRAME_LOADING_MAIN:
            per_frame[index][name] += 1
    elapsed = []
    for spans in totals.values():
        spans.sort()
        begin, end = spans[0]
        total = 0
        for next_begin, next_end in spans[1:]:
            if next_begin <= end:
                end = max(end, next_end)
            else:
                total += end - begin
                begin, end = next_begin, next_end
        elapsed.append((total + end - begin) / 1_000_000)
    return {"per_frame_ms": distribution(elapsed) if elapsed else None,
            "unassigned_scopes": unassigned,
            "scope_coverage": {"full_frames": full_frames, "boundary_frames": len(frames) - full_frames, "inferred_frame_bounds": inferred_bounds,
                               "missing": {name: sum(counts[name] == 0 for counts in per_frame.values()) for name in PER_FRAME_LOADING_MAIN},
                               "duplicate": {name: sum(counts[name] > 1 for counts in per_frame.values()) for name in PER_FRAME_LOADING_MAIN}},
            "note": "Union of observed Play, platform events, VFS, import, scheduler, overlay, scene preparation, publication and scene-open scopes; nested spans are counted once. Platform, overlay and frame scopes include non-loading work. Coverage reports optional scopes as missing when their feature is disabled; other loading work requires separate accounting."}


def main_frame_outliers(records, window, threshold_ms=4.0, limit=10):
    """Describe slow frames without assuming observed scopes are loader work."""
    starts = sorted(t for k, n, t, _ in records if k == "value" and n == FRAME[1])
    if len(starts) < 2 or any(a >= b for a, b in zip(starts, starts[1:])):
        raise ValueError("invalid main-frame sequence")
    work = [(t, v) for k, n, t, v in records if k == "value" and n == FRAME[0]]
    candidates = []
    for end, duration in work:
        index = bisect.bisect_right(starts, end) - 1
        if index < 0 or index + 1 >= len(starts):
            continue
        begin = starts[index]
        if end >= window[0] and begin <= window[1] and duration > threshold_ms:
            candidates.append((duration, begin, end))
    candidates.sort(reverse=True)
    scopes = [(name, end, duration) for kind, name, end, duration in records
              if kind == "scope_ns" and name.startswith(("SceneLoad.Main.", "SceneLoad.Play.Main.", "SceneLoad.UI."))]
    result = []
    for duration, begin, end in candidates[:limit]:
        spans, details = [], []
        for name, scope_end, scope_duration in scopes:
            start = max(begin, scope_end - scope_duration)
            stop = min(end, scope_end)
            if stop <= start:
                continue
            spans.append((start, stop))
            details.append({"name": name, "duration_ms": scope_duration / 1_000_000,
                            "overlap_ms": (stop - start) / 1_000_000})
        spans.sort()
        covered = 0
        if spans:
            left, right = spans[0]
            for next_left, next_right in spans[1:]:
                if next_left <= right:
                    right = max(right, next_right)
                else:
                    covered += right - left
                    left, right = next_left, next_right
            covered += right - left
        details.sort(key=lambda item: item["overlap_ms"], reverse=True)
        result.append({"frame_begin_ns": begin, "frame_end_ns": end, "work_ms": duration,
                       "observed_scope_union_ms": covered / 1_000_000,
                       "unscoped_between_markers_ms": max(0, end - begin - covered) / 1_000_000,
                       "largest_scopes": details[:10]})
    return {"threshold_ms": threshold_ms, "count": len(candidates), "largest_frames": result,
            "note": "Diagnostic overlaps, not loader attribution. Nested scopes are listed separately; the union counts them once. Unscoped time is between profiler markers, not necessarily idle or non-loading work."}


def overlapping_play_workers(records, interval):
    end = interval["interval_end_ns"]
    start = end - interval["interval_ms"] * 1_000_000
    workers = []
    for kind, name, worker_end, duration in records:
        if kind != "scope_ns" or name != "SceneLoad.Play.Worker.Preparation" or worker_end < start or worker_end - duration > end:
            continue
        values = {}
        for key in ("WallMs", "CpuMs", "NonCpuMs"):
            matches = [value for k, n, timestamp, value in records
                       if k == "value" and n == "SceneLoad.Play.Worker." + key and worker_end - 5_000_000 <= timestamp <= worker_end]
            values[key] = matches[0] if len(matches) == 1 else None
        workers.append({"end_ns": worker_end, "duration_ms": duration / 1_000_000,
                        "overlap_ms": max(0, min(end, worker_end) - max(start, worker_end - duration)) / 1_000_000,
                        "whole_task_wall_ms": values["WallMs"], "whole_task_cpu_ms": values["CpuMs"],
                        "whole_task_non_cpu_ms": values["NonCpuMs"]})
    return workers


def play_outlier_context(cycles, records, interval):
    end = interval["interval_end_ns"]
    start = end - interval["interval_ms"] * 1_000_000
    context = []
    stages = {"enter_commit": COMMIT[0], "stop_commit": COMMIT[1],
              "worker_preparation": "SceneLoad.Play.Worker.Preparation"}
    for index, cycle in enumerate(cycles):
        if cycle["end"] < start or cycle["start"] > end:
            continue
        ages = {}
        for label, stage in stages.items():
            completed = [timestamp for kind, name, timestamp, _ in records
                         if kind == "scope_ns" and name == stage
                         and cycle["start"] <= timestamp <= start]
            ages[label + "_age_ms"] = (start - max(completed)) / 1_000_000 if completed else None
        context.append({"cycle": index, "operation": cycle["operation"], **ages})
    return context


def analyze(cycles, records):
    first, last = cycles[0]["start"], cycles[-1]["end"]
    # Exclude a 200 ms boundary on both sides of each transition window.
    steady = (first - 4_500_000_000, first - 200_000_000)
    post = (last + 200_000_000, last + 4_500_000_000)
    timestamps = [timestamp for _, _, timestamp, _ in records]
    if steady[0] <= 0 or min(timestamps) > steady[0] or max(timestamps) < post[1]:
        raise ValueError("trace does not cover both steady windows")
    windows = {"before": steady, "transitions": (first, last), "after": post}
    results = {}
    for label, window in windows.items():
        frame_data = {}
        for stage in FRAME:
            values = [value for kind, name, timestamp, value in records
                      if kind == "value" and name == stage and window[0] <= timestamp <= window[1]]
            if len(values) < 2:
                raise ValueError(f"missing {stage} observations in {label}")
            frame_data[stage] = distribution(values)
        results[label] = {"window_ns": window, "frame_ms": frame_data}
        if label != "transitions" and frame_data["SceneLoad.Render.FrameIntervalMs"]["count"] < 120:
            raise ValueError(f"insufficient rendered frames in {label} steady window")
    transition = windows["transitions"]
    play_count = sum(cycle["operation"] == "play" for cycle in cycles)
    scope_data = {}
    for stage in COMMIT:
        values = [value / 1_000_000 for kind, name, timestamp, value in records
                  if kind == "scope_ns" and name == stage and transition[0] <= timestamp <= transition[1]]
        if len(values) < play_count:
            raise ValueError(f"incomplete {stage} observations")
        scope_data[stage] = distribution(values)
    results["transitions"]["commit_ms"] = scope_data
    for stage in MAIN:
        count = sum(kind == "scope_ns" and name == stage and transition[0] <= timestamp <= transition[1]
                    for kind, name, timestamp, _ in records)
        if count < play_count:
            raise ValueError(f"incomplete {stage} observations")
    results["transitions"]["main_work"] = main_work(records, transition)
    if not results["transitions"]["main_work"]["per_frame_ms"]:
        raise ValueError("missing main Play scopes")
    results["transitions"]["main_outliers"] = main_frame_outliers(records, transition)
    steady_p95 = min(results[label]["frame_ms"]["SceneLoad.Render.FrameIntervalMs"]["p95_ms"]
                     for label in ("before", "after"))
    results["transitions"]["render_outliers"] = render_outliers(records, transition, steady_p95)
    for interval in results["transitions"]["render_outliers"]["largest_intervals"]:
        interval["overlapping_play_workers"] = overlapping_play_workers(records, interval)
        interval["play_cycle_context"] = play_outlier_context(cycles, records, interval)
    return {"scope": "diagnostic only; frame overlap does not prove attribution or acceptance", "windows": results}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cycles-csv", type=Path, required=True)
    parser.add_argument("--trace", type=Path, required=True)
    parser.add_argument("--cycles", type=int, required=True)
    parser.add_argument("--warmup", type=int, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    report = analyze(read_cycles(args.cycles_csv, args.cycles, args.warmup), read_trace(args.trace))
    with args.output.open("x", encoding="utf-8") as stream:
        json.dump(report, stream, indent=2, allow_nan=False)
        stream.write("\n")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError, TypeError) as error:
        raise SystemExit(f"invalid Play trace evidence: {error}") from error
