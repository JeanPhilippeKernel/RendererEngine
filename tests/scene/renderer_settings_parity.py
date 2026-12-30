#!/usr/bin/env python3
"""Exercise project renderer settings across a copied project and cooked runtime.

Requires a desktop Vulkan session, SceneCookProcess and Obelisk. Output must be
an empty directory. This is a generated-fixture smoke test, not a visual golden.
"""
import argparse
import json
from pathlib import Path
import shutil
import subprocess

from compare_scene_capture import compare_region, read_ppm, validate_capture_log_text
from cooked_scene_smoke import read_process_logs, require_zero_source_audit
from sampleproject_cooked_runtime import run_capture, validation_layer_status_text


SCENE = "10000000-0000-0000-0000-000000000001"


def capture(engine, args, directory, timeout, require_validation):
    directory.mkdir()
    run_capture([str(engine), *map(str, args), "--logDirectory", str(directory)], directory, timeout)
    log = read_process_logs(directory)
    validate_capture_log_text(log)
    if require_validation and not validation_layer_status_text(log):
        raise ValueError(f"Vulkan validation was not enabled for {directory}")
    return log


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cooker", required=True, type=Path)
    parser.add_argument("--obelisk", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--timeout", type=float, default=120)
    parser.add_argument("--require-validation", action="store_true")
    args = parser.parse_args()
    cooker, engine = args.cooker.resolve(strict=True), args.obelisk.resolve(strict=True)
    output = args.output.resolve(strict=True)
    if args.timeout <= 0 or not output.is_dir() or any(output.iterdir()):
        parser.error("--output must be an existing empty directory and --timeout positive")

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
    config = {"projectName": "RendererSettingsFixture", "workingSpace": ".", "sceneDir": "scenes",
              "assetDirs": {key: "assets" for key in ("textureDir", "soundDir", "meshDir", "materialDir", "spriteDir", "environmentMapDir")},
              "sceneList": [{"name": "fixture", "isDefault": True}]}
    (project / "project.json").write_text(json.dumps(config), encoding="utf-8")
    (project / "Settings").mkdir()
    settings_path = project / "Settings" / "Renderer.json"
    settings = {"version": 1, "anti_aliasing": {"method": "none", "fxaa": {
        "edge_threshold": 0.2, "minimum_edge_threshold": 0.04, "quality": "medium"},
        "taa": {"history_weight": 0.75, "jitter_scale": 0.5, "jitter_samples": 16, "sharpness": 0.25}}}

    def source_image(name, import_sky=False):
        settings_path.write_text(json.dumps(settings), encoding="utf-8")
        image = output / f"{name}.ppm"
        command = ["--launchEditor", "true", "--projectConfigFile", project / "project.json",
                   "--sourceCapture", image, "--cookedExpectedDraws", "1",
                   "--cookedRuntimeView", "--cookedFixedWindow"]
        if import_sky:
            command += ["--sourceImport", "/assets/sky.hdr"]
        capture(engine, command, output / f"{name}-log", args.timeout, args.require_validation)
        return read_ppm(image)

    unfiltered = source_image("none", True)
    settings["anti_aliasing"]["method"] = "fxaa"
    settings["anti_aliasing"]["fxaa"]["edge_threshold"] = 1.0
    settings["anti_aliasing"]["fxaa"]["minimum_edge_threshold"] = 1.0
    insensitive = source_image("fxaa-high-threshold", True)
    if unfiltered[:2] != insensitive[:2] or compare_region(unfiltered, insensitive, (0, 0, *unfiltered[:2]))["changed_pixels"]:
        raise ValueError("FXAA thresholds did not suppress filtering in the fixture")
    settings["anti_aliasing"]["fxaa"]["edge_threshold"] = 0.2
    settings["anti_aliasing"]["fxaa"]["minimum_edge_threshold"] = 0.04
    filtered = source_image("fxaa", True)
    if unfiltered[:2] != filtered[:2]:
        raise ValueError("source capture dimensions changed")
    region = (0, 0, *filtered[:2])
    effect = compare_region(unfiltered, filtered, region)
    if not effect["changed_pixels"]:
        raise ValueError("FXAA did not change any pixels in the fixture")

    settings["anti_aliasing"]["fxaa"]["quality"] = "low"
    low_quality = source_image("fxaa-low", True)
    settings["anti_aliasing"]["fxaa"]["quality"] = "high"
    high_quality = source_image("fxaa-high", True)
    quality_effect = compare_region(low_quality, high_quality, region)
    if not quality_effect["changed_pixels"]:
        raise ValueError("FXAA quality did not change any pixels in the fixture")
    filtered = high_quality

    settings["anti_aliasing"]["method"] = "taa"
    settings["anti_aliasing"]["taa"]["sharpness"] = 0.0
    taa_unsharpened = source_image("taa-unsharpened", True)
    settings["anti_aliasing"]["taa"]["sharpness"] = 1.0
    taa_sharpened = source_image("taa-sharpened", True)
    sharpness_effect = compare_region(taa_unsharpened, taa_sharpened, region)
    if not sharpness_effect["changed_pixels"]:
        raise ValueError("TAA sharpness did not change any pixels in the fixture")
    settings["anti_aliasing"]["taa"]["sharpness"] = 0.25
    settings["anti_aliasing"]["method"] = "fxaa"
    settings_path.write_text(json.dumps(settings), encoding="utf-8")

    copied = output / "copied-project"
    shutil.copytree(project, copied)
    cook_output = output / "cooked"
    cook_output.mkdir()
    subprocess.run([str(cooker), "smoke-offline", str(copied / "project.json"),
                    str(cook_output), "805306368"], check=True, timeout=args.timeout)
    package = cook_output / "output" / "desktop-vulkan-le64"
    manifest = json.loads((package / "manifest.json").read_text(encoding="utf-8"))
    cooked_settings = manifest["renderer_settings"]
    cooked_fxaa = cooked_settings["anti_aliasing"]["fxaa"]
    if (manifest["manifest_version"] != 2 or cooked_settings["version"] != 1 or
            cooked_settings["anti_aliasing"]["method"] != "fxaa" or
            abs(cooked_fxaa["edge_threshold"] - 0.2) > 1e-6 or
            abs(cooked_fxaa["minimum_edge_threshold"] - 0.04) > 1e-6 or
            cooked_fxaa["quality"] != "high" or
            cooked_settings["anti_aliasing"]["taa"] != settings["anti_aliasing"]["taa"]):
        raise ValueError("cooked settings differ from the copied project")

    cooked_image = output / "runtime.ppm"
    log = capture(engine, ["--cookedStandalone", "--cookedAuditSource", "--cookedFixedWindow",
                           "--cookedPackage", package, "--cookedScene", SCENE, "--cookedExitAfterFrame",
                           "--cookedExpectedDraws", "1", "--cookedCapture", cooked_image],
                  output / "runtime-log", args.timeout, args.require_validation)
    require_zero_source_audit(log)
    runtime = read_ppm(cooked_image)
    if filtered[:2] != runtime[:2]:
        raise ValueError("source and cooked capture dimensions differ")
    comparison = compare_region(filtered, runtime, region)
    if comparison["changed_pixels"]:
        raise ValueError(f"source and cooked renderer settings differ: {comparison}")
    print(json.dumps({"fxaa_effect": effect, "quality_effect": quality_effect, "sharpness_effect": sharpness_effect, "source_vs_cooked": comparison}, indent=2))


if __name__ == "__main__":
    main()
