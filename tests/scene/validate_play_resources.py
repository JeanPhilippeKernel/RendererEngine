#!/usr/bin/env python3
"""Validate bounded Play allocator observations; not a calibrated resource profile."""
import argparse
import csv
import hashlib
import json
from pathlib import Path
import re

from analyze_play_trace import read_cycles
from validate_play_lifecycle import verify, verify_first_use


BASE_METRICS = {
    "cpu_configured_reserved_bytes", "cpu_configured_tracking_bytes",
    "cpu_current_reserved_bytes", "cpu_current_tracking_bytes",
    "cpu_reservation_limit_bytes", "cpu_preview_scratch_reservation_bytes",
    "cpu_owner_overhead_reservation_bytes",
    "cpu_asset_slab_backing_bytes", "cpu_asset_slab_peak_live_bytes",
    "cpu_upload_backing_bytes", "cpu_upload_sum_pool_peaks_bytes",
    "gpu_peak_allocation_bytes", "gpu_peak_admitted_bytes", "gpu_limit_bytes",
    "gpu_peak_allocation_count", "gpu_record_capacity",
    "retirement_peak_records", "retirement_capacity",
}
DOMAIN_METRICS = {f"gpu_domain_{index}_{suffix}" for index in range(6)
                  for suffix in ("peak_admitted_bytes", "limit_bytes", "refusals")}


def read_resources(path):
    values = {}
    with Path(path).open(newline="", encoding="utf-8") as stream:
        reader = csv.DictReader(stream)
        if reader.fieldnames != ["metric", "value"]:
            raise ValueError("invalid resource CSV header")
        for row in reader:
            if None in row or not row["metric"] or not re.fullmatch(r"[0-9]+", row["value"] or ""):
                raise ValueError("invalid resource observation")
            name, value = row["metric"], int(row["value"])
            if name in values or value > (1 << 64) - 1:
                raise ValueError("duplicate or out-of-range resource observation")
            values[name] = value
    if set(values) != BASE_METRICS | DOMAIN_METRICS:
        raise ValueError("incomplete or unexpected resource observations")
    if not values["gpu_peak_admitted_bytes"] or not values["gpu_peak_allocation_bytes"] or not values["gpu_peak_allocation_count"]:
        raise ValueError("GPU peak observations are empty")
    if values["gpu_peak_allocation_bytes"] > values["gpu_peak_admitted_bytes"]:
        raise ValueError("GPU allocation peak exceeds the admitted peak")
    cpu_reserved = (max(values["cpu_configured_reserved_bytes"], values["cpu_current_reserved_bytes"])
                    + max(values["cpu_configured_tracking_bytes"], values["cpu_current_tracking_bytes"])
                    + values["cpu_preview_scratch_reservation_bytes"]
                    + values["cpu_owner_overhead_reservation_bytes"])
    if (not values["cpu_reservation_limit_bytes"] or not values["cpu_preview_scratch_reservation_bytes"]
            or not values["cpu_owner_overhead_reservation_bytes"] or cpu_reserved > values["cpu_reservation_limit_bytes"]):
        raise ValueError("invalid Play CPU reservation bound")
    for peak, limit in (("cpu_current_reserved_bytes", "cpu_configured_reserved_bytes"),
                        ("cpu_current_tracking_bytes", "cpu_configured_tracking_bytes"),
                        ("cpu_asset_slab_peak_live_bytes", "cpu_asset_slab_backing_bytes"),
                        ("cpu_upload_sum_pool_peaks_bytes", "cpu_upload_backing_bytes"),
                        ("gpu_peak_admitted_bytes", "gpu_limit_bytes"),
                        ("gpu_peak_allocation_count", "gpu_record_capacity"),
                        ("retirement_peak_records", "retirement_capacity")):
        if values[limit] == 0 or values[peak] > values[limit]:
            raise ValueError(f"invalid resource bound: {peak}")
    for index in range(6):
        if values[f"gpu_domain_{index}_limit_bytes"] == 0 or values[f"gpu_domain_{index}_peak_admitted_bytes"] > values[f"gpu_domain_{index}_limit_bytes"]:
            raise ValueError(f"invalid GPU domain bound: {index}")
        if values[f"gpu_domain_{index}_peak_admitted_bytes"] > values["gpu_peak_admitted_bytes"]:
            raise ValueError(f"GPU domain peak exceeds the total peak: {index}")
        if values[f"gpu_domain_{index}_refusals"]:
            raise ValueError(f"GPU budget refusal occurred: {index}")
    if not any(values[f"gpu_domain_{index}_peak_admitted_bytes"] for index in range(6)):
        raise ValueError("GPU domain peak observations are empty")
    return values


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--resources", type=Path, required=True)
    parser.add_argument("--cycles-csv", type=Path, required=True)
    parser.add_argument("--cycles", type=int, required=True)
    parser.add_argument("--warmup", type=int, required=True)
    parser.add_argument("--engine-log", type=Path, required=True)
    parser.add_argument("--process-log", type=Path, required=True)
    parser.add_argument("--runner", type=Path, required=True)
    parser.add_argument("--runner-sha256", required=True)
    parser.add_argument("--runner-exit-code", type=int, required=True)
    parser.add_argument("--require-first-submission", action="store_true")
    parser.add_argument("--require-visible", action="store_true")
    parser.add_argument("--first-use-only", action="store_true", help="require one visible first Play with a submission timestamp")
    parser.add_argument("--require-fixed-geometry", action="store_true")
    parser.add_argument("--require-gpu-completion", action="store_true")
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    if args.runner_exit_code != 0 or not re.fullmatch(r"[0-9a-f]{64}", args.runner_sha256) or hashlib.sha256(args.runner.read_bytes()).hexdigest() != args.runner_sha256:
        raise ValueError("runner failed or differs from the launch identity")
    cycles = read_cycles(args.cycles_csv, args.cycles, args.warmup)
    engine_log = args.engine_log.read_text(encoding="utf-8")
    process_log = args.process_log.read_text(encoding="utf-8")
    lifecycle = (verify_first_use(cycles, engine_log, process_log, require_fixed_geometry=args.require_fixed_geometry,
                                  require_gpu_completion=args.require_gpu_completion) if args.first_use_only else
                 verify(cycles, engine_log, process_log, require_first_submission=args.require_first_submission,
                        require_visible=args.require_visible, require_fixed_geometry=args.require_fixed_geometry,
                        require_gpu_completion=args.require_gpu_completion))
    visible = args.require_visible or args.first_use_only
    report = {"scope": "process-lifetime allocator peaks and configured arena ceilings, plus Play owner and thumbnail scratch reservations; excludes other native owners, RSS and GPU driver residency; pool peaks are not simultaneous and nested backing must not be summed; not a calibrated profile",
              "runner_sha256": args.runner_sha256, "visible_window_required": visible,
              "visibility_scope": "macOS window visibility observed by engine polling; does not prove drawable availability or visibility between polls" if visible else None,
              "lifecycle": lifecycle,
              "observations": read_resources(args.resources)}
    with args.output.open("x", encoding="utf-8") as stream:
        json.dump(report, stream, indent=2, allow_nan=False)
        stream.write("\n")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError, TypeError) as error:
        raise SystemExit(f"invalid Play resource evidence: {error}") from error
