#!/usr/bin/env python3
"""Capture a moving opaque mesh with a fixed camera and report TAA edge data.

Requires a desktop Vulkan session, SceneCookProcess, Obelisk, and
TemporalMotionFixture.
This checks a simple high-contrast mesh, including a strip behind its motion;
it is not a general ghosting benchmark.
"""

import argparse
import json
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

from compare_scene_capture import read_ppm, validate_capture_log_text
from cooked_scene_smoke import read_console_log, read_process_logs, require_zero_source_audit, validation_layer_status_text
from renderer_settings_parity import capture as source_capture
from sampleproject_cooked_runtime import run_capture


SCENE = "10000000-0000-0000-0000-000000000001"


def edge_statistics(image):
    width, height, data = image

    def color(x, y):
        start = 3 * (y * width + x)
        return data[start:start + 3]

    def contrast(first, second):
        return max(abs(a - b) for a, b in zip(first, second))

    # The generated scene has a uniform background at the left viewport edge.
    # Detect the opaque interior by contrast, rather than assuming black RGB.
    background = [color(0, y) for y in range(height)]
    foreground = [(x, y) for y in range(height) for x in range(width)
                  if contrast(color(x, y), background[y]) >= 64]
    if len(foreground) < 100:
        raise ValueError("the opaque fixture triangle was not visible")
    left, right = min(x for x, _ in foreground), max(x for x, _ in foreground)
    top, bottom = min(y for _, y in foreground), max(y for _, y in foreground)
    if left < 41 or right >= width - 4 or top < 4 or bottom >= height - 4:
        raise ValueError("the triangle is clipped or too close to the viewport edge")
    peak = max(contrast(color(x, y), background[y]) for x, y in foreground)
    intermediate = sum(peak * 0.04 < contrast(color(x, y), background[y]) < peak * 0.9
                       for y in range(top - 3, bottom + 4)
                       for x in range(left - 3, right + 4))

    # A sloped triangle has a different leading edge on each row. Compare a
    # strip behind that row's own edge to a farther background reference.
    row_left = {}
    for x, y in foreground:
        row_left[y] = min(row_left.get(y, x), x)
    trail_pixels = 0
    for y, edge in row_left.items():
        reference = color(edge - 40, y)
        for x in range(edge - 30, edge - 3):
            if contrast(color(x, y), reference) > 12:
                trail_pixels += 1
    return {"bounds": [left, top, right, bottom], "foreground_pixels": len(foreground),
            "intermediate_edge_pixels": intermediate, "trail_pixels": trail_pixels}


def run(args, output):
    cooker, obelisk, fixture = (path.resolve(strict=True) for path in (args.cooker, args.obelisk, args.fixture))
    baseline = output / "baseline"
    baseline.mkdir()
    subprocess.run([str(cooker), "write-camera", str(baseline)], check=True, timeout=args.timeout)
    project = output / "project"
    project.mkdir()
    for part in ("assets", "_cache", "scenes"):
        shutil.copytree(baseline / part, project / part)
    shutil.copyfile(project / "scenes" / "scène_東京.scene", project / "scenes" / "fixture.zescene")
    (project / "assets" / "sky.hdr").write_bytes(
        b"#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y 2 +X 4\n" + b"\x80\x80\x80\x81" * 8)
    config = {"projectName": "TemporalMotionFixture", "workingSpace": ".", "sceneDir": "scenes",
              "assetDirs": {key: "assets" for key in ("textureDir", "soundDir", "meshDir", "materialDir", "spriteDir", "environmentMapDir")},
              "sceneList": [{"name": "fixture", "isDefault": True}]}
    (project / "project.json").write_text(json.dumps(config), encoding="utf-8")
    (project / "Settings").mkdir()
    material_path = project / "assets" / "material.zematerial"
    material = json.loads(material_path.read_text(encoding="utf-8"))
    material["alpha_mode"] = "OPAQUE"
    material["albedo_color"][3] = 1.0
    material_path.write_text(json.dumps(material), encoding="utf-8")
    settings_path = project / "Settings" / "Renderer.json"
    source_capture(obelisk, ["--launchEditor", "true", "--projectConfigFile", project / "project.json",
                              "--sourceCapture", output / "import.ppm", "--cookedExpectedDraws", "1",
                              "--cookedRuntimeView", "--cookedFixedWindow", "--sourceImport", "/assets/sky.hdr"],
                   output / "import-log", args.timeout, args.require_validation)

    def cook(method):
        settings = {"version": 1, "anti_aliasing": {"method": method, "fxaa": {
            "edge_threshold": 0.2, "minimum_edge_threshold": 0.04}}}
        settings_path.write_text(json.dumps(settings), encoding="utf-8")
        directory = output / f"cook-{method}"
        directory.mkdir()
        subprocess.run([str(cooker), "smoke-offline", str(project / "project.json"), str(directory), "805306368"],
                       check=True, timeout=args.timeout)
        return directory / "output" / "desktop-vulkan-le64"

    packages = {method: cook(method) for method in ("none", "taa")}

    def capture(name, method, moving, frames):
        directory = output / f"{name}-log"
        directory.mkdir()
        image = output / f"{name}.ppm"
        command = [str(fixture), "--package", str(packages[method]), "--scene", SCENE,
                   "--capture", str(image), "--logs", str(directory), "--frames", str(frames)]
        if moving:
            command.append("--move")
        run_capture(command, directory, args.timeout)
        log = read_process_logs(directory)
        validate_capture_log_text(log)
        require_zero_source_audit(log)
        if args.require_validation and not validation_layer_status_text(log):
            raise ValueError(f"Vulkan validation was not enabled for {name}")
        observation = re.search(r"\[TemporalMotionFixture\] moving=(\d+) steps=(\d+) distance=([\d.]+) valid=(\d+)",
                                read_console_log(directory / "stderr.log"))
        if (not observation or int(observation[1]) != moving or int(observation[2]) < 4 or
                int(observation[4]) != 1 or (moving and float(observation[3]) <= 0.1)):
            raise ValueError(f"{name} did not complete valid mesh updates")
        if method == "taa":
            history = re.search(r"\[TemporalAA\] accepted_frames=(\d+) history_frames=(\d+)", log)
            if not history or int(history[2]) < 30:
                raise ValueError(f"{name} did not accumulate temporal history")
        return edge_statistics(read_ppm(image))

    results = {"none_static": capture("none-static", "none", False, 90),
               "taa_static": capture("taa-static", "taa", False, 90),
               "taa_moving_early": capture("taa-moving-early", "taa", True, 90),
               "taa_moving_late": capture("taa-moving-late", "taa", True, 150)}
    if results["taa_static"]["intermediate_edge_pixels"] <= results["none_static"]["intermediate_edge_pixels"] + 25:
        raise ValueError("static TAA did not accumulate visible edge samples")
    movement = results["taa_moving_late"]["bounds"][0] - results["taa_moving_early"]["bounds"][0]
    if movement < 20:
        raise ValueError(f"the rendered mesh did not visibly move right: {movement} pixels")
    for name in ("taa_moving_early", "taa_moving_late"):
        if results[name]["trail_pixels"] > 25:
            raise ValueError(f"{name} left a visible trail behind the triangle: {results[name]['trail_pixels']} pixels")
    results["observed_horizontal_movement_pixels"] = movement
    (output / "report.json").write_text(json.dumps(results, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(results, indent=2))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cooker", required=True, type=Path)
    parser.add_argument("--obelisk", required=True, type=Path)
    parser.add_argument("--fixture", required=True, type=Path)
    parser.add_argument("--output", type=Path, help="retain captures in this existing empty directory")
    parser.add_argument("--timeout", type=float, default=120)
    parser.add_argument("--require-validation", action="store_true")
    args = parser.parse_args()
    if args.timeout <= 0:
        parser.error("timeout must be positive")
    if args.output:
        output = args.output.resolve(strict=True)
        if not output.is_dir() or any(output.iterdir()):
            parser.error("output must be an existing empty directory")
        run(args, output)
    else:
        with tempfile.TemporaryDirectory(prefix="taa-motion-") as temporary:
            run(args, Path(temporary))


if __name__ == "__main__":
    main()
