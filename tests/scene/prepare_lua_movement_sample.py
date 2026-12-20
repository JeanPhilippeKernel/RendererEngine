#!/usr/bin/env python3
"""Prepare and cook a playable copy of SampleProject's level01 scene."""

import argparse
import json
from pathlib import Path
import re
import shlex
import shutil
import subprocess

from gameplay_host_parity import FIXTURES, MANIFEST, MANIFEST_UUID, packaged_gameplay
from sampleproject_cooked_runtime import CAMERA_ENTITY, HIERARCHY_MESH, SCENE

GOAL_ENTITY = "eae07f73-e236-4205-a9c6-1fd34ca97ab4"
GOAL_DISTANCE = 1.25
GOAL_HEIGHT = 1.9
PICKUPS = (
    ("pickup_left", "6646f5d6-5213-4fd8-9abb-c2015ab01a01", -1.3),
    ("pickup_near", "6646f5d6-5213-4fd8-9abb-c2015ab01a02", 0.8),
    ("pickup_far", "6646f5d6-5213-4fd8-9abb-c2015ab01a03", 1.9),
)
COLLECT_SCRIPTS = {
    "collect.player": ("collect.lua", "6646f5d6-5213-4fd8-9abb-c2015ab01a04"),
    "collect.pickup": ("pickup.lua", "6646f5d6-5213-4fd8-9abb-c2015ab01a05"),
}
GOAL_SCRIPTS = {"sample.move": ("goal.lua", "6646f5d6-5213-4fd8-9abb-c2015ab01a06")}


def player_geometry(scene, player):
    start = scene.index(player) + len(player)
    components = scene[start:].split('\n  - "uuid":', 1)[0]
    mesh = re.search(r'^          "mesh_uuid": "([0-9a-f-]+)"$', components, re.MULTILINE)
    position = re.search(r'^          "position": \[([^\]]+)\]$', components, re.MULTILINE)
    if mesh is None or position is None:
        raise ValueError("expected the player to have a mesh and an authored position")
    return mesh[1], tuple(float(value) for value in position[1].split(","))


def binding(behavior, references=None):
    fields = "".join(f'          "ref_{index}_name": "{name}"\n'
                     f'          "ref_{index}_target": "{uuid}"\n'
                     for index, (name, uuid) in enumerate(sorted((references or {}).items()), 1))
    return ('      "LuaBehaviorComponent":\n'
            '        "schema_version": 1\n'
            '        "fields":\n'
            f'          "manifest_uuid": "{MANIFEST_UUID}"\n'
            f'          "behavior": "{behavior}"\n' + fields)


def marker(uuid, name, mesh, x, y, z, behavior="", references=None):
    script = binding(behavior, references) if behavior else ""
    return f'''  - "uuid": "{uuid}"
    "components":
{script}      "MeshComponent":
        "schema_version": 1
        "fields":
          "mesh_uuid": "{mesh}"
      "NameComponent":
        "schema_version": 1
        "fields":
          "value": "{name}"
      "TransformComponent":
        "schema_version": 1
        "fields":
          "position": [{x:.8g}, {y:.8g}, {z:.8g}]
          "rotation": [0, 0, 0]
          "scale": [0.35, 0.35, 0.35]
'''


def install_playable_gameplay(directory, scripts, actions, references):
    directory.mkdir(parents=True, exist_ok=True)
    behaviors = {key: {"script": uuid, "entity_refs": sorted(references[key])} for key, (_, uuid) in scripts.items()}
    if "collect.pickup" in behaviors:
        behaviors["collect.pickup"]["number_params"] = {"pickup_radius": {"default": 0.13, "min": 0.01, "max": 5.0}}
    manifest = {"version": 3, "behaviors": behaviors, "actions": actions}
    (directory / MANIFEST).write_text(json.dumps(manifest) + "\n", encoding="utf-8")
    shutil.copyfile(FIXTURES / f"{MANIFEST}.meta", directory / f"{MANIFEST}.meta")
    for name, uuid in scripts.values():
        shutil.copyfile(FIXTURES / name, directory / name)
        meta = {"uuid": uuid, "importer": "LuaScriptImporter", "settings": []}
        (directory / f"{name}.meta").write_text(json.dumps(meta) + "\n", encoding="utf-8")
    return directory


def prepare(project, output, game="goal"):
    if not output.is_dir() or any(output.iterdir()) or output == project.parent or project.parent in output.parents:
        raise ValueError("--output must be an existing empty directory outside the source project")
    config = json.loads(project.read_text(encoding="utf-8"))
    if config.get("workingSpace") != "." or config.get("sceneDir") != "$(workingSpace)/Scenes":
        raise ValueError("expected the SampleProject layout")
    scene = (project.parent / "Scenes" / "level01.zescene").read_text(encoding="utf-8")
    player = f'  - "uuid": "{HIERARCHY_MESH}"\n    "components":\n'
    if (scene.count(player) != 1 or not re.search(fr'^  "uuid": "{SCENE}"$', scene, re.MULTILINE)
            or '"CameraComponent":' in scene or '"LuaBehaviorComponent":' in scene
            or any(uuid in scene for uuid in (GOAL_ENTITY, *(pickup[1] for pickup in PICKUPS)))):
        raise ValueError("expected the original level01 scene with its cat mesh and no gameplay attachment or camera")
    mesh, (x, y, z) = player_geometry(scene, player)
    if game == "collect":
        behavior = "collect.player"
        references = {behavior: {slot: entity for slot, entity, _ in PICKUPS}, "collect.pickup": {"player": HIERARCHY_MESH}}
        markers = "".join(marker(uuid, f"Pickup {index}", mesh, x + offset, y + GOAL_HEIGHT, z, "collect.pickup", references["collect.pickup"])
                          for index, (_, uuid, offset) in enumerate(PICKUPS, start=1))
        scripts = COLLECT_SCRIPTS
        actions = {"collect.move": ["A", "D"], "collect.retry": "Space"}
    else:
        behavior = "sample.move"
        markers = marker(GOAL_ENTITY, "Goal beacon", mesh, x + GOAL_DISTANCE, y + GOAL_HEIGHT, z)
        scripts = GOAL_SCRIPTS
        actions = {"sample.move_x": ["Left", "Right"], "sample.retry": "R"}
        references = {behavior: {"goal": GOAL_ENTITY}}
    for path in project.parent.rglob("*"):
        if path.is_symlink():
            raise ValueError(f"the project contains a symlink: {path}")
    copied_root = output / "project"
    shutil.copytree(project.parent, copied_root)
    config["sceneList"] = [{"name": "level01", "isDefault": True}]
    config["enableLuaGameplay"] = True
    copied_project = copied_root / project.name
    copied_project.write_text(json.dumps(config, indent=2) + "\n", encoding="utf-8")
    (copied_root / "Scenes" / "level01.zescene").write_text(
        scene.replace(player, player + binding(behavior, references[behavior])).rstrip() + "\n" + CAMERA_ENTITY + markers,
        encoding="utf-8")
    gameplay = install_playable_gameplay(copied_root / "Assets" / "Gameplay", scripts, actions, references)
    return copied_project, gameplay


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True, help="Existing empty directory outside the project")
    parser.add_argument("--cooker", type=Path, required=True)
    parser.add_argument("--game", choices=("goal", "collect"), default="goal")
    args = parser.parse_args()
    output = args.output.resolve(strict=True)
    project, gameplay = prepare(args.project.resolve(strict=True), output, args.game)
    cook = output / "cook"
    cook.mkdir()
    subprocess.run([str(args.cooker.resolve(strict=True)), "smoke-gameplay", str(project), str(cook), "805306368"],
                   check=True, timeout=180)
    package = cook / "output" / "desktop-vulkan-le64"
    packaged_gameplay(package, gameplay, COLLECT_SCRIPTS if args.game == "collect" else GOAL_SCRIPTS)
    print(shlex.join(["Obelisk", "--launchEditor", "1", "--projectConfigFile", str(project), "--logDirectory", str(output / "editor-logs")]))
    print(shlex.join(["GameplayParityRuntime", "--playable", "--cookedPackage", str(package), "--cookedScene", SCENE,
                      "--logDirectory", str(output / "runtime-logs")]))


if __name__ == "__main__":
    main()
