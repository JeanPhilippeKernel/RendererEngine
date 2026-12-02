#!/usr/bin/env python3
"""Validate a completed Play lifecycle runner's cycle and Vulkan evidence."""
import argparse
from collections import Counter
import hashlib
import json
from pathlib import Path
import re

from analyze_play_trace import read_cycles
from validate_scene_lifecycle import distribution


def verify_log(engine_log, process_log):
    if "[VulkanValidation] khronos_enabled=1" not in engine_log:
        raise ValueError("Khronos validation was not enabled")
    if "synchronization validation is disabled" in engine_log.lower():
        raise ValueError("Vulkan synchronization validation was unavailable")
    if "Engine destroyed" not in engine_log:
        raise ValueError("engine shutdown was not observed")
    combined = (engine_log + "\n" + process_log).lower()
    if any(marker in combined for marker in ("[error]", "validation error", "vuid-", "play lifecycle failed")):
        raise ValueError("an engine, Vulkan or lifecycle error was reported")


def verify_visibility(cycles, engine_log):
    events = [(int(timestamp), int(value)) for timestamp, value in
              re.findall(r"\[CookedWindowVisibility\] timestamp_ns=(\d+) visible=(\d+)", engine_log)]
    if not events or any(value not in (0, 1, 2) for _, value in events):
        raise ValueError("window visibility evidence is missing or invalid")
    if any(a[0] >= b[0] for a, b in zip(events, events[1:])):
        raise ValueError("window visibility events are ambiguous")
    start, end = cycles[0]["start"], cycles[-1]["end"]
    prior = [value for timestamp, value in events if timestamp <= start]
    if not prior or prior[-1] != 1 or any(value != 1 for timestamp, value in events if start < timestamp <= end):
        raise ValueError("window was occluded or visibility was unknown during Play cycles")


def verify_fixed_geometry(process_log):
    lines = [line for line in process_log.splitlines() if line.startswith("play geometry:")]
    match = re.fullmatch(r"play geometry: framebuffer=(\d+)x(\d+) viewport=(\d+)x(\d+) resize_sequence=(\d+)", lines[0]) if len(lines) == 1 else None
    if not match:
        raise ValueError("fixed-window geometry evidence is missing or ambiguous")
    width, height, viewport_width, viewport_height, sequence = map(int, match.groups())
    if any(not 0 < value <= (1 << 32) - 1 for value in (width, height, viewport_width, viewport_height)) or sequence > (1 << 64) - 1:
        raise ValueError("fixed-window geometry is invalid")
    return {"framebuffer": [width, height], "viewport": [viewport_width, viewport_height], "resize_sequence": sequence}


def verify_first_use(cycles, engine_log, process_log, *, require_fixed_geometry=False, require_gpu_completion=False):
    verify_log(engine_log, process_log)
    if len(cycles) != 1 or cycles[0]["phase"] != "measured" or cycles[0]["operation"] != "play":
        raise ValueError("first-use evidence requires exactly one measured Play cycle")
    if "first_submission" not in cycles[0] or not cycles[0]["start"] <= cycles[0]["first_submission"] <= cycles[0]["end"]:
        raise ValueError("a valid first-submission timestamp is required")
    verify_visibility(cycles, engine_log)
    result = {"first_submission_ms": (cycles[0]["first_submission"] - cycles[0]["start"]) / 1_000_000,
              "scope": "first Play request to accepted scene-frame submission with visibility observed by engine polling; not GPU completion, presentation or cold-cache evidence"}
    completion = cycles[0].get("gpu_completion_observed", 0)
    if require_gpu_completion and not completion:
        raise ValueError("first GPU completion observation is required")
    if completion:
        if not cycles[0]["first_submission"] <= completion <= cycles[0]["end"]:
            raise ValueError("invalid GPU completion observation")
        result["gpu_completion_observed_ms"] = (completion - cycles[0]["start"]) / 1_000_000
        result["gpu_completion_scope"] = "upper bound observed by a main-thread poll of the first submission's render timeline; polling can perturb timing and excludes presentation"
    if require_fixed_geometry:
        result["fixed_geometry"] = verify_fixed_geometry(process_log)
    return result


def verify_reclamation(cycles, process_log, runner, runner_sha256, exit_code):
    if sum(row["phase"] == "warmup" for row in cycles) < 8:
        raise ValueError("zero-retention evidence requires at least eight warm-up cycles")
    if exit_code != 0:
        raise ValueError("zero-retention runner did not exit successfully")
    if not runner or not runner_sha256 or not re.fullmatch(r"[0-9a-f]{64}", runner_sha256):
        raise ValueError("zero-retention evidence requires the runner and its launch SHA-256")
    actual = hashlib.sha256(Path(runner).read_bytes()).hexdigest()
    if actual != runner_sha256:
        raise ValueError("runner SHA-256 differs from the launch identity")
    ledgers, pins = {}, {}
    for line in process_log.splitlines():
        if not line.startswith("zero-retention baseline "):
            continue
        match = re.fullmatch(r"zero-retention baseline (ledger|pin)\[(\d+)\]=(\d+)", line)
        if not match:
            raise ValueError("malformed zero-retention baseline")
        kind, index, value = match.group(1), int(match.group(2)), int(match.group(3))
        values = ledgers if kind == "ledger" else pins
        if index in values or value > (1 << (64 if kind == "ledger" else 32)) - 1:
            raise ValueError("duplicate or out-of-range zero-retention baseline")
        if kind == "pin" and (index >= 8192 * 3 or value == 0):
            raise ValueError("invalid zero-retention asset pin")
        values[index] = value
    if set(ledgers) != set(range(8)) or ledgers[7] != 1:
        raise ValueError("incomplete zero-retention ledger baseline")
    names = ("cpu_container_live_bytes", "cpu_container_live_blocks", "gpu_allocation_bytes", "gpu_admitted_bytes",
             "gpu_allocation_count", "gpu_reserved_records", "retirement_reserved", "occupied_scene_slots")
    return {"runner_sha256": actual, "baseline": dict(zip(names, (ledgers[i] for i in range(8)))),
            "nonzero_asset_pins": {str(index): value for index, value in sorted(pins.items())},
            "scope": "runner-checked per-cycle equality of the listed ledgers and CPU asset pins; not all allocations, RSS or driver residency"}


def verify(cycles, engine_log, process_log, *, zero_retention=False, runner=None, runner_sha256=None, exit_code=None, require_first_submission=False, require_visible=False, require_fixed_geometry=False, require_gpu_completion=False):
    verify_log(engine_log, process_log)
    if require_visible:
        verify_visibility(cycles, engine_log)
    measured = [row for row in cycles if row["phase"] == "measured"]
    counts = Counter(row["operation"] for row in measured)
    pending = sum(row["operation"] == "cancel-dispatched" and not row["cancel_worker_ready"] for row in measured)
    if not counts["play"] or not counts["cancel"] or not counts["cancel-dispatched"] or not pending:
        raise ValueError("measured cycles do not cover Play and both cancellation paths")
    report = {"warmup_cycles": len(cycles) - len(measured), "measured_cycles": len(measured),
              "measured_operations": dict(counts), "dispatched_cancellations_observed_pending": pending,
              "scope": "lifecycle and validation log evidence; not performance, full reclamation or deterministic race qualification"}
    if require_fixed_geometry:
        report["fixed_geometry"] = verify_fixed_geometry(process_log)
    has_first_submissions = all("first_submission" in row for row in cycles)
    if require_first_submission and not has_first_submissions:
        raise ValueError("first-submission timestamps are required")
    if has_first_submissions:
        plays = [row for row in cycles if row["operation"] == "play"]
        first = plays[0]
        subsequent = {}
        for phase in ("warmup", "measured"):
            values = [(row["first_submission"] - row["start"]) / 1_000_000 for row in plays[1:] if row["phase"] == phase]
            subsequent[phase] = distribution(values) if values else None
        report["first_submission_ms"] = {
            "first_play": {"phase": first["phase"], "elapsed_ms": (first["first_submission"] - first["start"]) / 1_000_000},
            "subsequent": subsequent,
            "scope": "request to first accepted scene-frame submission; excludes GPU completion and presentation"}
    plays = [row for row in cycles if row["operation"] == "play"]
    completions = [row.get("gpu_completion_observed", 0) for row in plays]
    if (require_gpu_completion or any(completions)) and (not has_first_submissions or not all(completions)):
        raise ValueError("complete first GPU completion observations are required")
    if completions and all(completions):
        if any(not row["first_submission"] <= row["gpu_completion_observed"] <= row["end"] for row in plays):
            raise ValueError("invalid GPU completion observation")
        subsequent = {}
        for phase in ("warmup", "measured"):
            values = [(row["gpu_completion_observed"] - row["start"]) / 1_000_000 for row in plays[1:] if row["phase"] == phase]
            subsequent[phase] = distribution(values) if values else None
        first = plays[0]
        report["gpu_completion_observed_ms"] = {
            "first_play": {"phase": first["phase"], "elapsed_ms": (first["gpu_completion_observed"] - first["start"]) / 1_000_000},
            "subsequent": subsequent,
            "scope": "upper bound observed by main-thread polling of each first submission's render timeline; polling can perturb timing and excludes presentation"}
    if zero_retention:
        report["reclamation"] = verify_reclamation(cycles, process_log, runner, runner_sha256, exit_code)
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cycles-csv", type=Path, required=True)
    parser.add_argument("--cycles", type=int, required=True)
    parser.add_argument("--warmup", type=int, required=True)
    parser.add_argument("--engine-log", type=Path, required=True)
    parser.add_argument("--process-log", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--zero-retention", action="store_true")
    parser.add_argument("--require-first-submission", action="store_true")
    parser.add_argument("--require-visible", action="store_true")
    parser.add_argument("--require-fixed-geometry", action="store_true")
    parser.add_argument("--require-gpu-completion", action="store_true")
    parser.add_argument("--runner", type=Path)
    parser.add_argument("--runner-sha256")
    parser.add_argument("--runner-exit-code", type=int)
    args = parser.parse_args()
    report = verify(read_cycles(args.cycles_csv, args.cycles, args.warmup),
                    args.engine_log.read_text(encoding="utf-8"), args.process_log.read_text(encoding="utf-8"),
                    zero_retention=args.zero_retention, runner=args.runner, runner_sha256=args.runner_sha256,
                      exit_code=args.runner_exit_code, require_first_submission=args.require_first_submission,
                      require_visible=args.require_visible, require_fixed_geometry=args.require_fixed_geometry,
                      require_gpu_completion=args.require_gpu_completion)
    with args.output.open("x", encoding="utf-8") as stream:
        json.dump(report, stream, indent=2)
        stream.write("\n")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError, TypeError) as error:
        raise SystemExit(f"invalid Play lifecycle evidence: {error}") from error
