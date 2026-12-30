from pathlib import Path
import subprocess
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).parents[1]))
from taa_validation import supports_camera_cut_probe


class CameraCutProbeCapabilityTest(unittest.TestCase):
    @patch("taa_validation.subprocess.run")
    def test_probe_is_detected_from_help(self, run):
        run.return_value = subprocess.CompletedProcess([], 0, "--cookedCameraCutProbe\n", "")
        self.assertTrue(supports_camera_cut_probe(Path("obelisk"), 10))
        run.assert_called_once_with(["obelisk", "--help"], check=True, timeout=10,
                                    capture_output=True, text=True)

    @patch("taa_validation.subprocess.run")
    def test_default_build_skips_probe(self, run):
        run.return_value = subprocess.CompletedProcess([], 0, "--cookedStandalone\n", "")
        self.assertFalse(supports_camera_cut_probe(Path("obelisk"), 10))
