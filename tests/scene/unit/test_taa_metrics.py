from pathlib import Path
import random
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).parents[1]))
from taa_motion_validation import edge_statistics
from taa_stability_metrics import measure


class TemporalMetricsTest(unittest.TestCase):
    def test_stability_matches_scalar_reference_for_crop_and_block_boundary(self):
        randomizer = random.Random(1234)
        width, height = 102, 30
        frames = [bytes(randomizer.randrange(256) for _ in range(width * height * 3)) for _ in range(4)]
        with tempfile.TemporaryDirectory() as directory:
            paths = []
            for index, frame in enumerate(frames):
                path = Path(directory) / f"{index}.ppm"
                path.write_bytes(f"P6\n{width} {height}\n255\n".encode() + frame)
                paths.append(path)
            region = (1, 1, 100, 28)
            actual = measure(paths, region)
        x, y, w, h = region
        changes = []
        for row in range(y, y + h):
            for col in range(x, x + w):
                index = 3 * (row * width + col)
                changes.append(max(max(frame[index + channel] for frame in frames) -
                                   min(frame[index + channel] for frame in frames)
                                   for channel in range(3)))
        self.assertEqual(actual["pixels_over_5"], sum(value > 5 for value in changes))
        self.assertEqual(actual["pixels_over_15"], sum(value > 15 for value in changes))
        self.assertAlmostEqual(actual["mean_max_channel_range"], sum(changes) / len(changes))

    def test_trail_is_measured_from_each_row_and_accepts_gray_foreground(self):
        width, height = 180, 80
        pixels = bytearray([220, 220, 220] * width * height)
        for row in range(10, 70):
            edge = 60 + (row - 10) // 2
            for col in range(edge, 120):
                offset = 3 * (row * width + col)
                pixels[offset:offset + 3] = bytes([80, 80, 80])
        baseline = edge_statistics((width, height, pixels))
        self.assertEqual(baseline["trail_pixels"], 0)
        row = 60
        edge = 60 + (row - 10) // 2
        for col in range(edge - 20, edge - 15):
            offset = 3 * (row * width + col)
            pixels[offset:offset + 3] = bytes([190, 190, 190])
        with_trail = edge_statistics((width, height, pixels))
        self.assertEqual(with_trail["trail_pixels"], 5)


if __name__ == "__main__":
    unittest.main()
