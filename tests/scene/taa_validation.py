#!/usr/bin/env python3
"""Exercise TAA accumulation and transparency in source and cooked scenes.

Requires a desktop Vulkan session and the SceneCookProcess and Obelisk targets.
The output directory must exist and be empty. This is a generated fixture,
not a visual-quality qualification for every material or type of motion.
"""

import argparse
import json
from pathlib import Path
import re
import shutil
import subprocess

from compare_scene_capture import compare_region, read_ppm
from cooked_scene_smoke import require_zero_source_audit
from renderer_settings_parity import SCENE, capture


def pixel(image, x, y):
    width, _, data = image
    offset = 3 * (y * width + x)
    return tuple(data[offset:offset + 3])


def supports_camera_cut_probe(engine, timeout):
    help_output = subprocess.run([str(engine), "--help"], check=True, timeout=timeout,
                                 capture_output=True, text=True)
    return "--cookedCameraCutProbe" in help_output.stdout


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cooker", required=True, type=Path)
    parser.add_argument("--obelisk", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--timeout", type=float, default=120)
    parser.add_argument("--require-validation", action="store_true")
    parser.add_argument("--require-camera-cut-probe", action="store_true",
                        help="fail if the runtime was built without the camera-cut probe")
    args = parser.parse_args()
    cooker = args.cooker.resolve(strict=True)
    engine = args.obelisk.resolve(strict=True)
    output = args.output.resolve(strict=True)
    if args.timeout <= 0 or not output.is_dir() or any(output.iterdir()):
        parser.error("--output must be an existing empty directory and --timeout positive")
    has_camera_cut_probe = supports_camera_cut_probe(engine, args.timeout)
    if args.require_camera_cut_probe and not has_camera_cut_probe:
        parser.error("Obelisk lacks --cookedCameraCutProbe; build with ZENGINE_ENABLE_CAMERA_CUT_PROBE=ON")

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
    config = {"projectName": "TemporalAAFixture", "workingSpace": ".", "sceneDir": "scenes",
              "assetDirs": {key: "assets" for key in ("textureDir", "soundDir", "meshDir", "materialDir", "spriteDir", "environmentMapDir")},
              "sceneList": [{"name": "fixture", "isDefault": True}]}
    (project / "project.json").write_text(json.dumps(config), encoding="utf-8")
    (project / "Settings").mkdir()
    settings_path = project / "Settings" / "Renderer.json"
    settings = {"version": 1, "anti_aliasing": {"method": "none", "fxaa": {
        "edge_threshold": 0.2, "minimum_edge_threshold": 0.04}}}
    material_path = project / "assets" / "material.zematerial"
    material = json.loads(material_path.read_text(encoding="utf-8"))

    def source_image(name):
        settings_path.write_text(json.dumps(settings), encoding="utf-8")
        image = output / f"{name}.ppm"
        capture(engine, ["--launchEditor", "true", "--projectConfigFile", project / "project.json",
                         "--sourceCapture", image, "--cookedExpectedDraws", "1", "--cookedRuntimeView",
                         "--cookedFixedWindow", "--sourceImport", "/assets/sky.hdr"],
                output / f"{name}-log", args.timeout, args.require_validation)
        return read_ppm(image)

    unfiltered = source_image("opaque-none")
    settings["anti_aliasing"]["method"] = "taa"
    filtered = source_image("opaque-taa")
    width, height, _ = unfiltered
    if filtered[:2] != unfiltered[:2]:
        raise ValueError("TAA changed the capture dimensions")

    # The generated scene is a black triangle against a nearly white background.
    # Its unfiltered edges contain no intermediate grey values; temporal
    # accumulation must produce intermediate pixels along those same edges.
    dark = [(x, y) for y in range(height // 4, 3 * height // 4)
            for x in range(width // 4, 3 * width // 4) if max(pixel(unfiltered, x, y)) < 16]
    if len(dark) < 100:
        raise ValueError("fixture triangle was not visible")
    left = max(0, min(x for x, _ in dark) - 2)
    right = min(width, max(x for x, _ in dark) + 3)
    top = max(0, min(y for _, y in dark) - 2)
    bottom = min(height, max(y for _, y in dark) + 3)

    def intermediate_count(image):
        return sum(16 < max(pixel(image, x, y)) < 220
                   for y in range(top, bottom) for x in range(left, right))

    none_edges = intermediate_count(unfiltered)
    taa_edges = intermediate_count(filtered)
    if taa_edges <= none_edges + 25:
        raise ValueError(f"TAA did not accumulate intermediate edge colors: none={none_edges}, taa={taa_edges}")

    material["alpha_mode"] = "BLEND"
    material["albedo_color"][3] = 0.4
    material_path.write_text(json.dumps(material), encoding="utf-8")
    settings["anti_aliasing"]["method"] = "none"
    transparent_none = source_image("transparent-none")
    settings["anti_aliasing"]["method"] = "taa"
    transparent_taa = source_image("transparent-taa")
    center_x = sum(x for x, _ in dark) // len(dark)
    center_y = sum(y for _, y in dark) // len(dark)
    baseline_color = pixel(unfiltered, center_x, center_y)
    background_color = pixel(unfiltered, left, top)
    transparent_color = pixel(transparent_none, center_x, center_y)
    taa_color = pixel(transparent_taa, center_x, center_y)
    if (max(transparent_color) <= max(baseline_color) + 20 or
            max(transparent_color) >= max(background_color) - 4):
        raise ValueError("the fixture did not produce visible partial transparency")
    if max(abs(a - b) for a, b in zip(transparent_color, taa_color)) > 4:
        raise ValueError(f"transparent interior changed unexpectedly with TAA: {transparent_color} vs {taa_color}")

    cooked = output / "cooked"
    cooked.mkdir()
    subprocess.run([str(cooker), "smoke-offline", str(project / "project.json"), str(cooked), "805306368"],
                   check=True, timeout=args.timeout)
    package = cooked / "output" / "desktop-vulkan-le64"
    manifest = json.loads((package / "manifest.json").read_text(encoding="utf-8"))
    if manifest["renderer_settings"]["anti_aliasing"]["method"] != "taa":
        raise ValueError("cooked package did not retain TAA")
    runtime_path = output / "runtime.ppm"
    log = capture(engine, ["--cookedStandalone", "--cookedAuditSource", "--cookedFixedWindow",
                           "--cookedPackage", package, "--cookedScene", SCENE, "--cookedExitAfterFrame",
                           "--cookedExpectedDraws", "1", "--cookedCapture", runtime_path],
                  output / "runtime-log", args.timeout, args.require_validation)
    require_zero_source_audit(log)
    match = re.search(r"\[TemporalAA\] accepted_frames=(\d+) history_frames=(\d+)", log)
    if not match or int(match[1]) < 2 or int(match[2]) < 1:
        raise ValueError("the cooked capture did not submit a frame that reused temporal history")
    runtime = read_ppm(runtime_path)
    if runtime[:2] != transparent_taa[:2]:
        raise ValueError("source and cooked capture dimensions differ")
    comparison = compare_region(transparent_taa, runtime, (0, 0, width, height))
    if comparison["changed_pixels"]:
        raise ValueError(f"source and cooked TAA output differ: {comparison}")

    def steady_run(name, probe):
        command = ["--cookedStandalone", "--cookedAuditSource", "--cookedFixedWindow",
                   "--cookedPackage", package, "--cookedScene", SCENE, "--cookedExitAfterFrame",
                   "--cookedExpectedDraws", "1", "--cookedSteadyFrames", "36"]
        if probe:
            command.append("--cookedCameraCutProbe")
        steady_log = capture(engine, command, output / f"{name}-log", args.timeout, args.require_validation)
        require_zero_source_audit(steady_log)
        counts = re.search(r"\[TemporalAA\] accepted_frames=(\d+) history_frames=(\d+)", steady_log)
        if not counts:
            raise ValueError(f"{name} did not report temporal history")
        accepted, reused = map(int, counts.groups())
        if accepted < 30 or reused < 20 or reused > accepted:
            raise ValueError(f"{name} did not sustain temporal accumulation: {accepted}, {reused}")
        return steady_log, accepted, reused

    _, baseline_accepted, baseline_reused = steady_run("steady-baseline", False)
    camera_cut = {"skipped": "Obelisk was built without the camera-cut probe"}
    if has_camera_cut_probe:
        cut_log, cut_accepted, cut_reused = steady_run("camera-cut", True)
        phases = re.findall(r"\[CameraCutProbe\] offset=(true|false) submitted_frames=(\d+) "
                            r"accepted_frames=(\d+) history_frames=(\d+)", cut_log)
        if len(phases) != 2 or [phase[0] for phase in phases] != ["true", "false"]:
            raise ValueError(f"camera-cut probe did not complete both transitions: {phases}")
        if (cut_accepted - cut_reused) < (baseline_accepted - baseline_reused) + 2:
            raise ValueError("camera cuts did not cause two additional history rejections")
        if int(phases[1][3]) - int(phases[0][3]) < 3 or cut_reused - int(phases[1][3]) < 3:
            raise ValueError("temporal history did not recover after both camera cuts")
        camera_cut = {"accepted": cut_accepted, "reused": cut_reused, "phases": phases}
    print(json.dumps({"opaque_intermediate_pixels": {"none": none_edges, "taa": taa_edges},
                      "transparent_interior": {"none": transparent_color, "taa": taa_color},
                      "accepted_frames": int(match[1]), "history_frames": int(match[2]),
                      "steady_baseline": {"accepted": baseline_accepted, "reused": baseline_reused},
                      "camera_cut": camera_cut,
                      "source_vs_cooked": comparison}, indent=2))


if __name__ == "__main__":
    main()
