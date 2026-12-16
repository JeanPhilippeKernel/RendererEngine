from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).parents[1]))
from validate_play_visual import evaluate_captures


class PlayVisualTest(unittest.TestCase):
    def test_requires_detail_a_stable_return_and_visible_runtime_change(self):
        width, height = 40, 40
        pixels = bytearray(width * height * 3)
        for index in range(32):
            pixels[index * 3] = index * 7
        before = (width, height, bytes(pixels))
        changed = bytearray(pixels)
        for index in range(100, 120):
            changed[index * 3] = 255
        runtime = (width, height, bytes(changed))
        self.assertTrue(evaluate_captures(before, before, runtime, before)["after_stop"]["passed"])
        with self.assertRaisesRegex(ValueError, "visible scene detail"):
            blank = (width, height, bytes(len(pixels)))
            evaluate_captures(blank, blank, runtime, blank)
        with self.assertRaisesRegex(ValueError, "runtime movement"):
            evaluate_captures(before, before, before, before)
        with self.assertRaisesRegex(ValueError, "after Stop"):
            evaluate_captures(before, before, runtime, runtime)
        with self.assertRaisesRegex(ValueError, "repeatability"):
            evaluate_captures(before, runtime, runtime, runtime)


if __name__ == "__main__":
    unittest.main()
