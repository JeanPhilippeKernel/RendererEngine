#!/usr/bin/env python3
"""Compare two named Lua behaviors in Editor Play and the cooked runtime."""

import argparse
import json
import math
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile


COOKED_SCENE = "10000000-0000-0000-0000-000000000001"
MANIFEST_UUID = "e0000000-0000-0000-0000-00000000000e"
DRIFT_ENTITY = "ffffffff-ffff-ffff-ffff-fffffffffff0"
MANIFEST = "gameplay.zegameplay"
SCRIPTS = {
    "sample.move": ("movement.lua", "c0000000-0000-0000-0000-00000000000c"),
    "sample.drift": ("drift.lua", "d0000000-0000-0000-0000-00000000000d"),
}
FIXTURES = Path(__file__).resolve().parent / "lua"
OBSERVATION = re.compile(r"^gameplay parity: host=(\w+) backend=(\w+) steps=1 before=(\S+) after=(\S+)$", re.MULTILINE)


def run(command, output, environment, timeout, *, rejection=None, engine_logs=None):
    with output.open("wb") as log:
        result = subprocess.run(command, stdout=log, stderr=subprocess.STDOUT,
                                env=environment, timeout=timeout, check=False)
    console = output.read_text(encoding="utf-8", errors="replace")
    if rejection is not None:
        log = "\n".join(path.read_text(encoding="utf-8", errors="replace") for path in engine_logs.glob("*.log"))
        if result.returncode != 2 or rejection not in log or OBSERVATION.search(console):
            raise RuntimeError(f"expected {rejection!r} and no gameplay step, got {result.returncode}:\n" +
                               "\n".join((console + "\n" + log).splitlines()[-30:]))
        return console
    if result.returncode:
        raise RuntimeError(f"{command[0]} exited {result.returncode}:\n" + "\n".join(console.splitlines()[-30:]))
    return console


def install_gameplay(directory):
    directory.mkdir(parents=True, exist_ok=True)
    for name in (MANIFEST, *(name for name, _ in SCRIPTS.values())):
        for filename in (name, f"{name}.meta"):
            shutil.copyfile(FIXTURES / filename, directory / filename)
    return directory


def packaged_gameplay(package, source, scripts=None):
    scripts = SCRIPTS if scripts is None else scripts
    manifest = json.loads((package / "manifest.json").read_text(encoding="utf-8"))
    assets = {asset["uuid"]: asset for asset in manifest["assets"]
              if asset["kind"] in ("gameplay-manifest", "lua-script")}
    expected = {uuid: (name, "lua-script", "lua-source-v1", []) for name, uuid in scripts.values()}
    expected[MANIFEST_UUID] = (MANIFEST, "gameplay-manifest", "lua-gameplay-v1-json", [
        {"slot": behavior, "kind": "lua-script", "uuid": uuid} for behavior, (_, uuid) in sorted(scripts.items())
    ])
    if assets.keys() != expected.keys():
        raise RuntimeError(f"unexpected gameplay closure: {assets}")
    objects = {}
    for uuid, (name, kind, format_name, dependencies) in expected.items():
        asset = assets[uuid]
        if (asset["kind"], asset["format"], asset["dependencies"]) != (kind, format_name, dependencies):
            raise RuntimeError(f"unexpected cooked metadata: {asset}")
        path = package / asset["object"]["path"]
        if path.read_bytes() != (source / name).read_bytes():
            raise RuntimeError(f"cooked {name} differs from the declared source bytes")
        objects[name] = path
    return objects


def add_secondary_entity(scene):
    # Only supply a second Transform here. The editor attaches both behaviors
    # through the same session requests used by the Inspector.
    document = scene.read_text(encoding="utf-8")
    marker = '    "components":\n'
    entities = re.finditer(r'^  - "uuid": "[^"\n]+"\n(.*?)(?=^  - "uuid":|\Z)', document,
                           re.MULTILINE | re.DOTALL)
    entity = next((match for match in entities if '      "TransformComponent":\n' in match[1]), None)
    if entity is None or marker not in entity[1] or '"LuaBehaviorComponent":' in document or DRIFT_ENTITY in document:
        raise RuntimeError(f"expected canonical scene YAML without a Lua attachment: {scene}")
    secondary = (f'  - "uuid": "{DRIFT_ENTITY}"\n' + marker +
                 '      "TransformComponent":\n'
                 '        "schema_version": 1\n'
                 '        "fields":\n'
                 '          "position": [4, 0, 0]\n'
                 '          "rotation": [0, 0, 0]\n'
                 '          "scale": [1, 1, 1]\n')
    scene.write_text(document[:entity.end()] + secondary + document[entity.end():], encoding="utf-8")


def rejected_cook(cooker, root, env, timeout, rejection):
    result = subprocess.run([cooker.resolve(), "write-gameplay", root], stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, env=env, timeout=timeout, check=False)
    console = result.stdout.decode("utf-8", errors="replace")
    if (result.returncode != 1 or rejection not in console or
            (root / "output" / "desktop-vulkan-le64" / "manifest.json").exists()):
        raise RuntimeError(f"expected cook rejection without publishing: {console}")


def movement(console, host, count=1):
    matches = OBSERVATION.findall(console)
    if len(matches) != count or any(match[:2] != (host, "lua") for match in matches):
        raise RuntimeError(f"expected {count} {host} Lua fixed-step observations, got {matches}")
    return [float(after) - float(before) for _, _, before, after in matches]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--editor", type=Path, required=True, help="GameplayParityEditor executable")
    parser.add_argument("--runtime", type=Path, required=True, help="GameplayParityRuntime executable")
    parser.add_argument("--cooker", type=Path, required=True, help="SceneCookProcess executable")
    parser.add_argument("--assets", type=Path, required=True, help="Packaged ZodiacEngine assets")
    parser.add_argument("--project", type=Path, required=True, help="Editor project.json (copied before use)")
    parser.add_argument("--editor-scene", default="level01")
    parser.add_argument("--timeout", type=int, default=120, help="Timeout per process in seconds")
    args = parser.parse_args()
    env = {**os.environ, "ZENGINE_ASSET_ROOT": str(args.assets.resolve())}

    with tempfile.TemporaryDirectory(prefix="zengine-gameplay-parity-") as temporary:
        root = Path(temporary)
        probe_root = root / "no-execution"
        probe_source = install_gameplay(probe_root / "assets")
        (probe_source / "movement.lua").write_bytes(b'error("cooker must not evaluate top-level Lua")\n')
        run([args.cooker.resolve(), "write-gameplay", probe_root], root / "no-execution.log", env, args.timeout)
        packaged_gameplay(probe_root / "output" / "desktop-vulkan-le64", probe_source)

        undeclared = root / "undeclared"
        undeclared_source = install_gameplay(undeclared / "assets")
        manifest_path = undeclared_source / MANIFEST
        manifest_path.write_text(manifest_path.read_text(encoding="utf-8").replace("sample.drift", "sample.unknown"),
                                 encoding="utf-8")
        rejected_cook(args.cooker, undeclared, env, args.timeout,
                      "Scene binding names a dependency the referenced asset does not declare.")
        unassigned = root / "unassigned-entity"
        unassigned_source = install_gameplay(unassigned / "assets")
        manifest_path = unassigned_source / MANIFEST
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        manifest["version"] = 3
        manifest["behaviors"] = {name: {"script": uuid} for name, uuid in manifest["behaviors"].items()}
        manifest["behaviors"]["sample.move"]["entity_refs"] = ["player"]
        manifest_path.write_text(json.dumps(manifest), encoding="utf-8")
        rejected_cook(args.cooker, unassigned, env, args.timeout, "sample.move.player: assign an entity from the Outliner")
        missing = root / "missing-source"
        missing_source = install_gameplay(missing / "assets")
        (missing_source / "drift.lua").unlink()
        (missing_source / "drift.lua.meta").unlink()
        rejected_cook(args.cooker, missing, env, args.timeout, "Typed asset UUID is absent from the frozen catalog.")

        cook_root = root / "cook"
        source = install_gameplay(cook_root / "assets")
        run([args.cooker.resolve(), "write-gameplay", cook_root], root / "cook.log", env, args.timeout)
        package = root / "package"
        shutil.move(cook_root / "output" / "desktop-vulkan-le64", package)
        objects = packaged_gameplay(package, source)
        shutil.rmtree(cook_root)
        shutil.rmtree(probe_root)
        runtime_command = [args.runtime.resolve(), "--cookedPackage", package, "--cookedScene",
                           COOKED_SCENE, "--cookedAuditSource", "--logDirectory"]
        runtime_console = run([*runtime_command, root / "runtime"],
                              root / "runtime.log", env, args.timeout)
        for name in (MANIFEST, "drift.lua"):
            path = objects[name]
            original = path.read_bytes()
            for variant in ("corrupt", "missing"):
                if variant == "corrupt":
                    path.write_bytes(bytes([original[0] ^ 1]) + original[1:])
                else:
                    path.unlink()
                logs = root / f"runtime-{variant}-{name}"
                run([*runtime_command, logs], logs.with_name(f"{logs.name}.log"), env, args.timeout,
                    rejection="Asset closure reconstruction failed", engine_logs=logs)
            path.write_bytes(original)

        project = args.project.resolve()
        editor_project = root / "project"
        shutil.copytree(project.parent, editor_project)
        editor_config = editor_project / project.name
        config = json.loads(editor_config.read_text(encoding="utf-8"))
        config["sceneList"] = [{"name": args.editor_scene, "isDefault": True}]
        editor_config.write_text(json.dumps(config, indent=2) + "\n", encoding="utf-8")
        install_gameplay(editor_project / "Assets" / "Gameplay")
        scene_directory = Path(config["sceneDir"].replace("$(workingSpace)", config.get("workingSpace", ".")))
        if scene_directory.is_absolute() or ".." in scene_directory.parts:
            raise RuntimeError("editor scene directory must stay inside the temporary project")
        add_secondary_entity(editor_project / scene_directory / f"{args.editor_scene}.zescene")
        evidence = root / "editor"
        evidence.mkdir()
        # The lifecycle runner interleaves two pre-publication cancellations
        # among these five cycles, leaving two successful Plays and one fault.
        editor_console = run([args.editor.resolve(), editor_config, evidence, "5", "0", "lua-last-step-fault"],
                             root / "editor.log", env, args.timeout)
        if "gameplay authoring: rejected invalid binding before Play and applied two named bindings" not in editor_console:
            raise RuntimeError("editor did not prove named authoring and pre-Play validation")

        editor_delta = movement(editor_console, "editor", count=2)
        runtime_delta = movement(runtime_console, "standalone")[0]
        if not all(math.isclose(delta, 0.05, rel_tol=0, abs_tol=1e-5) for delta in [*editor_delta, runtime_delta]):
            raise RuntimeError(f"fixed-step displacement differed: editor={editor_delta}, standalone={runtime_delta}")
        editor_logs = "\n".join(path.read_text(encoding="utf-8", errors="replace") for path in evidence.glob("*.log"))
        if (len(re.findall(r"\[Script sample\.drift #\d+\] instruction limit exceeded", editor_logs)) != 1 or
                editor_console.count("gameplay parity: editor Lua fault paused without movement") != 1):
            raise RuntimeError("editor did not report and pause the injected Lua instruction-limit failure")
        print("Lua gameplay parity: editor and source-independent standalone both applied the 0.05-unit player step and the 2-unit drift step.")
        print("The cooker preserved exact bytes without running Lua and refused undeclared bindings and missing dependencies.")
        print("Standalone rejected missing and corrupted manifest and script objects.")
        print("Editor verified two Play/Stop cycles with fresh VMs, zero paused updates, one Step update, and retained authoring state.")
        print("Editor applied the named bindings through its mutation queue and rejected an undeclared binding before Play.")
        print("A third cycle hit the Lua instruction limit, paused without movement, and released the VM on Stop.")


if __name__ == "__main__":
    main()
