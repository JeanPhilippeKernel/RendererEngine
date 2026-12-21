import json
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import patch

from Scripts import build_game


class BuildGameTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name).resolve()
        self.project = self.root / "project" / "project.json"
        self.project.parent.mkdir()
        self.project.write_text("{}", encoding="utf-8")
        self.runtime = self.root / "tools" / "Runtime"
        self.cooker = self.runtime.with_name("Cooker")
        self.loader = self.runtime.with_name("Loader")
        self.assets = self.runtime.parent / "ZodiacEngine"
        (self.assets / "Settings").mkdir(parents=True)
        (self.assets / "Shaders" / "Cache").mkdir(parents=True)
        self.output = self.root / "Game output"

    def test_existing_output_and_project_output_are_rejected(self):
        self.output.mkdir()
        sentinel = self.output / "keep.txt"
        sentinel.write_text("keep", encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "already exists"):
            build_game.build(self.project, self.cooker, self.runtime, self.loader, self.output)
        self.assertEqual(sentinel.read_text(encoding="utf-8"), "keep")
        with self.assertRaisesRegex(ValueError, "overlaps"):
            build_game.build(self.project, self.cooker, self.runtime, self.loader, self.project.parent / "Game")

    def test_failed_cook_never_publishes_or_leaves_staging(self):
        with patch.object(build_game, "package_runtime"), patch.object(
            build_game.subprocess, "run", side_effect=subprocess.CalledProcessError(2, "cook")
        ):
            with self.assertRaises(subprocess.CalledProcessError):
                build_game.build(self.project, self.cooker, self.runtime, self.loader, self.output)
        self.assertFalse(self.output.exists())
        self.assertEqual(list(self.root.glob(".build-game-*")), [])

    def test_launcher_uses_relocated_bundle_and_manifest_scene(self):
        scene_id = "e64026ed-6817-4068-a352-f88ab11facde"

        def fake_cook(args, *, check):
            executable, mode, project, workspace, _budget = args
            self.assertEqual((executable, mode, project), (self.cooker, "cook-startup-gameplay", self.project))
            self.assertTrue(check)
            package = workspace / "output" / build_game.COOKED_TARGET
            package.mkdir(parents=True)
            (package / "manifest.json").write_text(json.dumps({"scenes": [{"uuid": scene_id}]}), encoding="utf-8")

        def fake_runtime(_runtime, _loader, game):
            binary = game / "GameRuntime"
            binary.write_text('#!/bin/sh\nprintf "%s\\n" "$ZENGINE_ASSET_ROOT" "$@"\n', encoding="utf-8")
            binary.chmod(0o755)

        with patch.object(build_game, "package_runtime", side_effect=fake_runtime), patch.object(
            build_game.subprocess, "run", side_effect=fake_cook
        ):
            launcher = build_game.build(self.project, self.cooker, self.runtime, self.loader, self.output)
        relocated = self.output.rename(self.root / "Moved Game")
        result = subprocess.check_output([relocated / launcher.name], cwd=self.project.parent, text=True)
        self.assertEqual(result.splitlines(), [str(relocated / "ZodiacEngine"), "--playable", "--cookedAuditSource",
                                               "--cookedPackage", str(relocated / "Content"), "--cookedScene", scene_id])
        self.assertEqual(sorted(path.name for path in relocated.iterdir()),
                         ["Content", "GameRuntime", "Play.command", "ZodiacEngine"])


if __name__ == "__main__":
    unittest.main()
