import csv
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).parents[1]))
from validate_play_resources import BASE_METRICS, DOMAIN_METRICS, read_resources


class PlayResourceEvidenceTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.path = Path(self.temporary.name) / "resources.csv"
        self.values = {name: 0 for name in BASE_METRICS | DOMAIN_METRICS}
        for name in ("cpu_configured_reserved_bytes", "cpu_configured_tracking_bytes",
                     "cpu_asset_slab_backing_bytes", "cpu_upload_backing_bytes",
                     "gpu_limit_bytes", "gpu_record_capacity", "retirement_capacity"):
            self.values[name] = 100
        for index in range(6):
            self.values[f"gpu_domain_{index}_limit_bytes"] = 100
        self.values.update(cpu_reservation_limit_bytes=1000, cpu_preview_scratch_reservation_bytes=10,
                           cpu_owner_overhead_reservation_bytes=20)

    def write(self, rows):
        with self.path.open("w", newline="", encoding="utf-8") as stream:
            writer = csv.writer(stream)
            writer.writerow(("metric", "value"))
            writer.writerows(rows)

    def test_accepts_complete_observations_and_rejects_corrupt_or_over_budget_data(self):
        self.values["gpu_peak_admitted_bytes"] = 80
        self.values["gpu_peak_allocation_bytes"] = 75
        self.values["gpu_peak_allocation_count"] = 1
        self.values["gpu_domain_0_peak_admitted_bytes"] = 60
        self.write(self.values.items())
        self.assertEqual(read_resources(self.path)["gpu_peak_admitted_bytes"], 80)
        invalid = [list(self.values.items())[:-1], list(self.values.items()) + [("gpu_limit_bytes", 100)],
                   list(self.values.items()) + [("unexpected", 0)]]
        for rows in invalid:
            self.write(rows)
            with self.assertRaises(ValueError):
                read_resources(self.path)
        self.values["gpu_domain_0_peak_admitted_bytes"] = 101
        self.write(self.values.items())
        with self.assertRaisesRegex(ValueError, "GPU domain"):
            read_resources(self.path)
        self.values["gpu_domain_0_peak_admitted_bytes"] = 0
        self.values["cpu_asset_slab_peak_live_bytes"] = 101
        self.write(self.values.items())
        with self.assertRaisesRegex(ValueError, "resource bound"):
            read_resources(self.path)
        self.values["cpu_asset_slab_peak_live_bytes"] = 0
        self.values["gpu_peak_admitted_bytes"] = 0
        self.write(self.values.items())
        with self.assertRaisesRegex(ValueError, "empty"):
            read_resources(self.path)

    def test_rejects_refusals_and_inconsistent_gpu_peaks(self):
        self.values.update(gpu_peak_admitted_bytes=80, gpu_peak_allocation_bytes=75,
                           gpu_peak_allocation_count=1, gpu_domain_0_peak_admitted_bytes=60)
        for name, invalid, error in (
                ("gpu_domain_1_refusals", 1, "budget refusal"),
                ("gpu_domain_0_peak_admitted_bytes", 81, "domain peak exceeds"),
                ("gpu_peak_allocation_bytes", 81, "allocation peak exceeds"),
                ("gpu_domain_0_peak_admitted_bytes", 0, "domain peak observations are empty")):
            previous = self.values[name]
            self.values[name] = invalid
            self.write(self.values.items())
            with self.assertRaisesRegex(ValueError, error):
                read_resources(self.path)
            self.values[name] = previous

    def test_rejects_exhausted_or_missing_play_cpu_reservations(self):
        self.values.update(gpu_peak_admitted_bytes=80, gpu_peak_allocation_bytes=75,
                           gpu_peak_allocation_count=1, gpu_domain_0_peak_admitted_bytes=60)
        for name, invalid in (("cpu_reservation_limit_bytes", 229),
                              ("cpu_owner_overhead_reservation_bytes", 0),
                              ("cpu_preview_scratch_reservation_bytes", 0)):
            previous = self.values[name]
            self.values[name] = invalid
            self.write(self.values.items())
            with self.assertRaisesRegex(ValueError, "CPU reservation"):
                read_resources(self.path)
            self.values[name] = previous


if __name__ == "__main__":
    unittest.main()
