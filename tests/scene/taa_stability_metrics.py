#!/usr/bin/env python3
"""Measure per-pixel color variation across lossless RGB8 scene captures.

Supply captures of the same settled, static scene and matching sample phases.
This reports variation; it does not prove perceptual quality or ghosting.
"""

import argparse
from collections import Counter
import json
from pathlib import Path

from compare_scene_capture import read_ppm


def parse_region(value):
    try:
        values = tuple(int(part) for part in value.split(","))
    except ValueError as error:
        raise argparse.ArgumentTypeError("region must be x,y,width,height") from error
    if len(values) != 4 or values[0] < 0 or values[1] < 0 or values[2] < 1 or values[3] < 1:
        raise argparse.ArgumentTypeError("region must be x,y,width,height with positive extent")
    return values


# Eight-bit values are expanded into independent 16-bit integer lanes. Python
# performs each block's comparisons in native big-integer code; the spare high
# bit prevents subtraction from borrowing into the next byte's lane.
_BLOCK_BYTES = 8192


def _pack(values):
    lanes = bytearray(len(values) * 2)
    lanes[::2] = values
    return int.from_bytes(lanes, "little")


def _update_extrema(minimum, maximum, values):
    for start in range(0, len(values), _BLOCK_BYTES):
        end = min(start + _BLOCK_BYTES, len(values))
        count = end - start
        high = int.from_bytes(b"\x00\x80" * count, "little")
        low = int.from_bytes(b"\xff\x00" * count, "little")
        sample = _pack(values[start:end])
        old_min = _pack(minimum[start:end])
        old_max = _pack(maximum[start:end])
        min_mask = ((((old_min | high) - sample) & high) >> 15) * 255
        max_mask = ((((old_max | high) - sample) & high) >> 15) * 255
        new_min = (sample & min_mask) | (old_min & (low ^ min_mask))
        new_max = (old_max & max_mask) | (sample & (low ^ max_mask))
        minimum[start:end] = new_min.to_bytes(count * 2, "little")[::2]
        maximum[start:end] = new_max.to_bytes(count * 2, "little")[::2]


def _channel_ranges(minimum, maximum):
    result = bytearray(len(minimum))
    for start in range(0, len(minimum), _BLOCK_BYTES):
        end = min(start + _BLOCK_BYTES, len(minimum))
        differences = _pack(maximum[start:end]) - _pack(minimum[start:end])
        result[start:end] = differences.to_bytes((end - start) * 2, "little")[::2]
    return result


def measure(paths, region=None):
    width, height, first = read_ppm(paths[0])
    x, y, extent_x, extent_y = region or (0, 0, width, height)
    if x + extent_x > width or y + extent_y > height:
        raise ValueError("region lies outside the capture")

    def crop(pixels):
        result = bytearray()
        for row in range(y, y + extent_y):
            start = (row * width + x) * 3
            result.extend(pixels[start:start + extent_x * 3])
        return result

    minimum = crop(first)
    maximum = minimum.copy()
    for path in paths[1:]:
        frame_width, frame_height, pixels = read_ppm(path)
        if (frame_width, frame_height) != (width, height):
            raise ValueError("capture dimensions differ")
        _update_extrema(minimum, maximum, crop(pixels))
    channel_ranges = _channel_ranges(minimum, maximum)
    lowest = channel_ranges[::3]
    highest = lowest.copy()
    _update_extrema(lowest, highest, channel_ranges[1::3])
    _update_extrema(lowest, highest, channel_ranges[2::3])
    histogram = Counter(highest)
    count = extent_x * extent_y
    total = sum(value * frequency for value, frequency in histogram.items())
    over_5 = sum(frequency for value, frequency in histogram.items() if value > 5)
    over_15 = sum(frequency for value, frequency in histogram.items() if value > 15)
    return {"frames": len(paths), "region": [x, y, extent_x, extent_y], "pixels": count,
            "pixels_over_5": over_5, "pixels_over_15": over_15, "mean_max_channel_range": total / count}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("captures", nargs="+", type=Path, help="two or more lossless RGB8 PPM captures")
    parser.add_argument("--region", type=parse_region, help="x,y,width,height region to measure")
    args = parser.parse_args()
    if len(args.captures) < 2:
        parser.error("at least two captures are required")
    print(json.dumps(measure(args.captures, args.region), indent=2))


if __name__ == "__main__":
    main()
