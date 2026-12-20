#!/usr/bin/env python3
"""Build a relocatable macOS game from the opt-in Lua gameplay prototype."""

import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import uuid


COOK_BUDGET = 768 * 1024 * 1024
COOKED_TARGET = "desktop-vulkan-le64"
SYSTEM_LIBRARIES = ("/System/Library/", "/usr/lib/")


def checked_output(output, project_root, inputs):
    output = output.expanduser()
    output = output.parent.resolve(strict=True) / output.name
    if output.exists() or output.is_symlink():
        raise ValueError(f"output already exists: {output}")
    for protected in (project_root, *inputs):
        if output.is_relative_to(protected) or protected.is_relative_to(output):
            raise ValueError(f"output overlaps an input: {protected}")
    return output


def tool_output(*command):
    return subprocess.check_output(command, text=True)


def linked_libraries(binary):
    return [line.strip().split(" (compatibility version", 1)[0]
            for line in tool_output("otool", "-L", binary).splitlines()[1:]]


def package_runtime(runtime, loader, game):
    # Restrict the first export to the engine's dynamic Vulkan loader. Fail
    # explicitly instead of delivering a bundle with unresolved SDK paths.
    (loader_id,) = tool_output("otool", "-D", loader).splitlines()[1:]
    non_system = [lib for lib in linked_libraries(runtime) if not lib.startswith(SYSTEM_LIBRARIES)]
    if non_system != [loader_id] or any(not lib.startswith(SYSTEM_LIBRARIES) for lib in linked_libraries(loader)[1:]):
        raise ValueError("runtime must link only to system libraries and the supplied Vulkan loader")
    if "--playable" not in tool_output(runtime, "--help"):
        raise ValueError("--runtime must be the opt-in GameplayParityRuntime executable")

    binary = game / "GameRuntime"
    shutil.copy2(runtime, binary)
    (game / "lib").mkdir()
    relocatable_loader = game / "lib" / Path(loader_id).name
    shutil.copy2(loader, relocatable_loader)
    load_commands = tool_output("otool", "-l", runtime).splitlines()
    rpaths = [load_commands[index + 2].strip().removeprefix("path ").rsplit(" (offset ", 1)[0]
              for index, line in enumerate(load_commands) if line.strip() == "cmd LC_RPATH"]
    edit = ["install_name_tool", "-change", loader_id, f"@loader_path/lib/{relocatable_loader.name}"]
    for rpath in rpaths:
        edit.extend(("-delete_rpath", rpath))
    subprocess.run([*edit, binary], check=True)
    subprocess.run(["codesign", "--force", "--sign", "-", binary], check=True)
    subprocess.run(["codesign", "--verify", binary], check=True)


def write_launcher(game, scene_id):
    launcher = game / "Play.command"
    launcher.write_text(f'''#!/bin/sh
set -eu
bundle_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd -P)
export ZENGINE_ASSET_ROOT="$bundle_dir/ZodiacEngine"
exec "$bundle_dir/GameRuntime" --playable --cookedAuditSource \\
    --cookedPackage "$bundle_dir/Content" --cookedScene {scene_id}
''', encoding="utf-8")
    launcher.chmod(0o755)


def build(project, cooker, runtime, loader, output):
    assets = runtime.parent / "ZodiacEngine"
    output = checked_output(output, project.parent, (cooker, runtime, loader, assets))
    for path in (assets / "Settings", assets / "Shaders" / "Cache"):
        if not path.is_dir():
            raise ValueError(f"missing runtime assets: {path}")

    with tempfile.TemporaryDirectory(prefix=".build-game-", dir=output.parent) as staging:
        staging = Path(staging)
        game, cook = staging / "game", staging / "cook"
        game.mkdir()
        cook.mkdir()
        package_runtime(runtime, loader, game)
        subprocess.run([cooker, "cook-startup-gameplay", project, cook, str(COOK_BUDGET)], check=True)
        package = cook / "output" / COOKED_TARGET
        (scene,) = json.loads((package / "manifest.json").read_bytes())["scenes"]
        scene_id = uuid.UUID(scene["uuid"])
        if not scene_id.int:
            raise ValueError("cooker returned a nil startup scene UUID")
        package.rename(game / "Content")
        shutil.copytree(assets, game / "ZodiacEngine")
        write_launcher(game, scene_id)

        # Reserve the final path exclusively, then replace our empty directory
        # with the completed bundle on the same filesystem.
        output.mkdir()
        try:
            game.rename(output)
        except OSError:
            output.rmdir()
            raise
    return output / "Play.command"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project", type=Path, required=True, help="Saved project.json with one default scene")
    parser.add_argument("--cooker", type=Path, required=True, help="Built SceneCookProcess executable")
    parser.add_argument("--runtime", type=Path, required=True, help="Built GameplayParityRuntime executable")
    parser.add_argument("--vulkan-loader", type=Path, required=True, help="Vulkan loader dylib linked by that runtime")
    parser.add_argument("--output", type=Path, required=True, help="New output directory outside the project")
    args = parser.parse_args()
    if sys.platform != "darwin":
        parser.error("this prototype exporter supports macOS only")
    try:
        project, cooker, runtime, loader = (path.expanduser().resolve(strict=True)
                                             for path in (args.project, args.cooker, args.runtime, args.vulkan_loader))
        launcher = build(project, cooker, runtime, loader, args.output)
    except (OSError, ValueError, KeyError, TypeError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"Build Game failed: {error}\n")
    print(f"Build complete. Launch {launcher}")


if __name__ == "__main__":
    main()
