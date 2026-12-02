#!/usr/bin/env python3
"""Validate the Play runner's same-build visual restoration smoke test."""
import argparse
import hashlib
import json
from pathlib import Path

from analyze_play_trace import read_cycles
from compare_scene_capture import compare_region, read_ppm
from validate_play_lifecycle import verify_log


def evaluate_captures(before1, before2, paused, after):
    width, height = before1[:2]
    rectangle = (0, 0, width, height)
    repeat = compare_region(before1, before2, rectangle)
    restored = compare_region(before2, after, rectangle)
    runtime = compare_region(before2, paused, rectangle)
    colors = set()
    pixels = before2[2]
    for offset in range(0, len(pixels), 3):
        colors.add(pixels[offset:offset + 3])
        if len(colors) >= 16:
            break
    if len(colors) < 16:
        raise ValueError("authoring capture lacks visible scene detail")
    if not repeat["passed"]:
        raise ValueError("pre-Play captures exceed the repeatability tolerance")
    if not restored["passed"]:
        raise ValueError("authoring capture after Stop exceeds the visual tolerance")
    if runtime["changed_fraction"] <= 0.005:
        raise ValueError("runtime movement did not visibly change the capture")
    runtime["passed"] = True  # The negative control must differ from authoring.
    return {"viewport": [width, height], "repeat": repeat, "after_stop": restored,
            "runtime_negative_control": runtime,
            "pixel_sha256": {name: hashlib.sha256(capture[2]).hexdigest()
                             for name, capture in (("before1", before1), ("before2", before2),
                                                   ("paused", paused), ("after", after))},
            "scope": "same-device Play/Stop restoration smoke; not a reviewed visual reference or platform qualification"}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--evidence", type=Path, required=True)
    parser.add_argument("--process-log", type=Path, required=True)
    parser.add_argument("--runner-exit-code", type=int, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    if args.runner_exit_code != 0:
        raise ValueError("visual runner did not exit successfully")
    read_cycles(args.evidence / "play-cycles.csv", 1, 0)
    verify_log((args.evidence / "engine_dump.log").read_text(encoding="utf-8"),
               args.process_log.read_text(encoding="utf-8"))
    captures = [read_ppm(args.evidence / name) for name in
                ("authoring-before-1.ppm", "authoring-before-2.ppm", "runtime-paused.ppm", "authoring-after.ppm")]
    report = evaluate_captures(*captures)
    with args.output.open("x", encoding="utf-8") as output:
        json.dump(report, output, indent=2, allow_nan=False)
        output.write("\n")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError, TypeError) as error:
        raise SystemExit(f"invalid Play visual evidence: {error}") from error
