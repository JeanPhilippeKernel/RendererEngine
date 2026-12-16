import csv
import hashlib
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).parents[1]))
from analyze_play_trace import FRAME, analyze, main_frame_outliers, main_work, overlapping_play_workers, play_outlier_context, read_cycles
from validate_play_lifecycle import verify, verify_first_use, verify_fixed_geometry, verify_log, verify_reclamation, verify_visibility
from validate_play_performance import evaluate, require_visible_window


class PlayTraceTest(unittest.TestCase):
    def test_conservative_timing_requires_complete_frames_and_bounds(self):
        cycles = [
            {"start": 10_000_000_000, "end": 10_300_000_000, "operation": "play", "phase": "measured", "cancel_worker_ready": False},
            {"start": 10_400_000_000, "end": 10_500_000_000, "operation": "cancel", "phase": "measured", "cancel_worker_ready": False},
            {"start": 10_600_000_000, "end": 10_700_000_000, "operation": "play", "phase": "measured", "cancel_worker_ready": False},
            {"start": 10_800_000_000, "end": 10_900_000_000, "operation": "cancel-dispatched", "phase": "measured", "cancel_worker_ready": False},
        ]
        records = []
        for start in range(5_000_000_000, 16_000_000_001, 10_000_000):
            records.extend([
                ("value", FRAME[1], start, 10.0),
                ("value", FRAME[0], start + 2_000_000, 1.0),
                ("value", FRAME[2], start + 8_000_000, 1.0),
                ("value", FRAME[3], start + 9_000_000, 10.0),
            ])
        for frame in (10_050_000_000, 10_650_000_000):
            for stage in ("RequestPlay", "RequestStop", "Transition", "ActiveResources", "TagFrame", "EnterGuardedCommit", "StopGuardedCommit"):
                records.append(("scope_ns", "SceneLoad.Play.Main." + stage, frame + 1_800_000, 50_000))
        log = f"play trace: records={len(records)} dropped=0 expired=0 exported=1\n"
        engine = "[VulkanValidation] khronos_enabled=1\nEngine destroyed\n"
        report = evaluate(cycles, records, log, engine, 0)
        self.assertEqual(report["transition_render_excess_ms"], 0)
        with self.assertRaisesRegex(ValueError, "geometry evidence"):
            evaluate(cycles, records, log, engine, 0, require_fixed_geometry=True)
        fixed_log = log + "play geometry: framebuffer=2560x1440 viewport=1200x800 resize_sequence=1\n"
        self.assertEqual(evaluate(cycles, records, fixed_log, engine, 0, require_fixed_geometry=True)["fixed_geometry"]["viewport"], [1200, 800])
        with self.assertRaisesRegex(ValueError, "visibility evidence"):
            evaluate(cycles, records, log, engine, 0, require_visible=True)
        visible = records + [("value", "SceneLoad.Main.WindowOcclusionVisible", 5_000_000_000, 1)]
        visible_log = log.replace(f"records={len(records)}", f"records={len(visible)}")
        self.assertTrue(evaluate(cycles, visible, visible_log, engine, 0, require_visible=True)["visible_window_required"])
        occluded = visible + [("value", "SceneLoad.Main.WindowOcclusionVisible", 10_500_000_000, 0)]
        with self.assertRaisesRegex(ValueError, "occluded"):
            evaluate(cycles, occluded, visible_log.replace(f"records={len(visible)}", f"records={len(occluded)}"), engine, 0, require_visible=True)
        def replace(name, timestamp, value):
            return [(k, n, t, value if n == name and t == timestamp else v) for k, n, t, v in records]
        with self.assertRaisesRegex(ValueError, "main-thread frame"):
            evaluate(cycles, replace(FRAME[0], 10_052_000_000, 4.1), log, engine, 0)
        baseline = evaluate(cycles, replace(FRAME[0], 6_002_000_000, 4.1), log, engine, 0)
        self.assertEqual(baseline["whole_main_frame_max_ms"]["before"], 4.1)
        with self.assertRaisesRegex(ValueError, "render-frame interval"):
            evaluate(cycles, replace(FRAME[3], 10_059_000_000, 19.0), log, engine, 0)
        with self.assertRaisesRegex(ValueError, "guarded commit"):
            evaluate(cycles, replace("SceneLoad.Play.Main.EnterGuardedCommit", 10_051_800_000, 2_100_000), log, engine, 0)
        duplicate = records + [("scope_ns", "SceneLoad.Play.Main.EnterGuardedCommit", 10_051_900_000, 50_000)]
        with self.assertRaisesRegex(ValueError, "do not match"):
            evaluate(cycles, duplicate, log.replace(f"records={len(records)}", f"records={len(duplicate)}"), engine, 0)
        with self.assertRaisesRegex(ValueError, "capture"):
            evaluate(cycles, records, log.replace("dropped=0", "dropped=1"), engine, 0)
        missing = [r for r in records if not (r[1] == FRAME[0] and r[2] == 10_052_000_000)]
        with self.assertRaisesRegex(ValueError, "missing or duplicated"):
            evaluate(cycles, missing, log.replace(f"records={len(records)}", f"records={len(missing)}"), engine, 0)

    def test_reclamation_requires_complete_unique_baselines_and_runner_identity(self):
        cycles = [{"phase": "warmup"} for _ in range(8)] + [{"phase": "measured"}]
        baseline = "".join(f"zero-retention baseline ledger[{i}]={1 if i == 7 else i * 10}\n" for i in range(8))
        baseline += "zero-retention baseline pin[0]=1\nzero-retention baseline pin[8193]=2\n"
        with tempfile.TemporaryDirectory() as directory:
            runner = Path(directory) / "runner"
            runner.write_bytes(b"qualified runner")
            digest = hashlib.sha256(runner.read_bytes()).hexdigest()
            report = verify_reclamation(cycles, baseline, runner, digest, 0)
            self.assertEqual(report["baseline"]["occupied_scene_slots"], 1)
            self.assertEqual(report["nonzero_asset_pins"], {"0": 1, "8193": 2})
            for invalid in (baseline.replace("zero-retention baseline ledger[0]=0\n", ""),
                            baseline + "zero-retention baseline ledger[0]=0\n",
                            baseline + "zero-retention baseline pin[24576]=1\n",
                            baseline + "zero-retention baseline pin[1]=0\n",
                            baseline + "zero-retention baseline ledger[9]=garbage\n",
                            baseline.replace("ledger[7]=1", "ledger[7]=2")):
                with self.assertRaises(ValueError):
                    verify_reclamation(cycles, invalid, runner, digest, 0)
            with self.assertRaises(ValueError):
                verify_reclamation(cycles, baseline, runner, "0" * 64, 0)
            with self.assertRaises(ValueError):
                verify_reclamation(cycles, baseline, runner, digest, 1)
            with self.assertRaises(ValueError):
                verify_reclamation(cycles[1:], baseline, runner, digest, 0)

    def test_lifecycle_log_rejects_missing_validation_and_errors(self):
        clean = "[VulkanValidation] khronos_enabled=1\nEngine destroyed\n"
        verify_log(clean, "")
        for invalid in ("Engine destroyed", clean + "Validation Error: VUID-test", clean + "synchronization validation is disabled"):
            with self.assertRaises(ValueError):
                verify_log(invalid, "")

    def test_aggregate_uses_disjoint_main_scopes_and_reports_unassigned(self):
        records = [
            ("value", "SceneLoad.Main.FrameWorkMs", 100, 0.0001),
            ("scope_ns", "SceneLoad.Play.Main.RequestPlay", 40, 20),
            ("scope_ns", "SceneLoad.Play.Main.Transition", 80, 30),
            ("scope_ns", "SceneLoad.Play.Main.TagFrame", 90, 5),
            ("scope_ns", "SceneLoad.Play.Main.EnterGuardedCommit", 70, 10),
            ("scope_ns", "SceneLoad.Main.SchedulerDrain", 65, 10),
            ("scope_ns", "SceneLoad.Main.SchedulerDrain", 66, 3),
            ("scope_ns", "SceneLoad.Main.PlatformEvents", 19, 4),
            ("scope_ns", "SceneLoad.Main.VfsTick", 25, 10),
            ("scope_ns", "SceneLoad.Play.Main.RequestStop", 110, 5),
        ]
        report = main_work(records, (0, 110))
        self.assertAlmostEqual(report["per_frame_ms"]["max_ms"], 0.00006)
        self.assertEqual(len(report["unassigned_scopes"]), 1)
        self.assertEqual(report["unassigned_scopes"][0]["name"], "SceneLoad.Play.Main.RequestStop")
        self.assertEqual(report["scope_coverage"]["full_frames"], 1)
        self.assertEqual(report["scope_coverage"]["missing"]["SceneLoad.Main.PlatformEvents"], 0)
        self.assertEqual(report["scope_coverage"]["missing"]["SceneLoad.Main.ImportTick"], 1)
        self.assertEqual(report["scope_coverage"]["duplicate"]["SceneLoad.Main.SchedulerDrain"], 1)

    def test_main_outlier_breakdown_clips_and_unions_nested_scopes(self):
        records = [
            ("value", FRAME[1], 1_000_000, 1),
            ("value", FRAME[0], 7_000_000, 6.0),
            ("value", FRAME[1], 8_000_000, 7),
            ("scope_ns", "SceneLoad.Main.OverlayBuild", 5_000_000, 3_000_000),
            ("scope_ns", "SceneLoad.UI.Hierarchy", 4_000_000, 1_000_000),
            ("scope_ns", "SceneLoad.Play.Main.Transition", 7_500_000, 1_500_000),
            ("scope_ns", "SceneLoad.Worker.Preparation", 6_000_000, 6_000_000),
        ]
        report = main_frame_outliers(records, (1_000_000, 7_000_000))
        self.assertEqual(report["count"], 1)
        frame = report["largest_frames"][0]
        self.assertEqual(frame["work_ms"], 6.0)
        self.assertEqual(frame["observed_scope_union_ms"], 4.0)
        self.assertEqual(frame["unscoped_between_markers_ms"], 2.0)
        self.assertEqual([scope["name"] for scope in frame["largest_scopes"]],
                         ["SceneLoad.Main.OverlayBuild", "SceneLoad.UI.Hierarchy", "SceneLoad.Play.Main.Transition"])
        self.assertEqual(frame["largest_scopes"][-1]["overlap_ms"], 1.0)
        self.assertEqual(main_frame_outliers(records, (1_000_000, 7_000_000), limit=0)["count"], 1)
        with self.assertRaisesRegex(ValueError, "frame sequence"):
            main_frame_outliers(records + [("value", FRAME[1], 1_000_000, 1)], (1_000_000, 7_000_000))

    def test_worker_diagnostics_report_overlap_and_whole_task_cpu(self):
        records = [
            ("scope_ns", "SceneLoad.Play.Worker.Preparation", 20_000_000, 15_000_000),
            ("value", "SceneLoad.Play.Worker.WallMs", 19_999_000, 15.0),
            ("value", "SceneLoad.Play.Worker.CpuMs", 19_999_100, 10.0),
            ("value", "SceneLoad.Play.Worker.NonCpuMs", 19_999_200, 5.0),
        ]
        result = overlapping_play_workers(records, {"interval_end_ns": 15_000_000, "interval_ms": 5.0})
        self.assertEqual(len(result), 1)
        self.assertEqual(result[0]["overlap_ms"], 5.0)
        self.assertEqual(result[0]["whole_task_cpu_ms"], 10.0)
        self.assertEqual(overlapping_play_workers(records, {"interval_end_ns": 4_000_000, "interval_ms": 1.0}), [])

    def test_main_work_uses_frame_start_markers_when_duration_rounding_shifts_boundary(self):
        records = [("value", FRAME[1], 1000, 1), ("value", FRAME[0], 1500, 0.000495),
                   ("scope_ns", "SceneLoad.Main.PlatformEvents", 1100, 99),
                   ("scope_ns", "SceneLoad.Main.VfsTick", 1200, 50),
                   ("scope_ns", "SceneLoad.Main.ImportTick", 1300, 50),
                   ("scope_ns", "SceneLoad.Main.SchedulerDrain", 1400, 50)]
        result = main_work(records, (900, 1600))
        self.assertEqual(result["unassigned_scopes"], [])
        self.assertEqual(result["scope_coverage"]["inferred_frame_bounds"], 0)
        self.assertEqual(result["scope_coverage"]["missing"]["SceneLoad.Main.PlatformEvents"], 0)
        self.assertAlmostEqual(result["per_frame_ms"]["max_ms"], 0.000249)
        duplicate_start = records + [("value", FRAME[1], 1002, 1)]
        self.assertEqual(main_work(duplicate_start, (900, 1600))["scope_coverage"]["inferred_frame_bounds"], 1)

    def test_main_work_includes_entire_frames_at_transition_boundaries(self):
        records = [("value", FRAME[1], 100, 1), ("value", FRAME[0], 200, 0.0001),
                   ("value", FRAME[1], 210, 1), ("value", FRAME[0], 310, 0.0001),
                   ("scope_ns", "SceneLoad.Main.PlatformEvents", 140, 30),
                   ("scope_ns", "SceneLoad.Main.PlatformEvents", 300, 80)]
        result = main_work(records, (150, 260))
        self.assertEqual(result["scope_coverage"]["boundary_frames"], 2)
        self.assertEqual(result["scope_coverage"]["missing"]["SceneLoad.Main.PlatformEvents"], 0)
        self.assertEqual(result["unassigned_scopes"], [])
        self.assertAlmostEqual(result["per_frame_ms"]["max_ms"], 0.00008)

    def test_outlier_context_only_uses_completed_work_in_overlapping_cycles(self):
        cycles = [{"start": 1_000_000, "end": 30_000_000, "operation": "play"},
                  {"start": 31_000_000, "end": 50_000_000, "operation": "cancel"}]
        records = [("scope_ns", "SceneLoad.Play.Main.EnterGuardedCommit", 5_000_000, 1),
                   ("scope_ns", "SceneLoad.Play.Main.StopGuardedCommit", 10_000_000, 1),
                   ("scope_ns", "SceneLoad.Play.Worker.Preparation", 12_000_000, 1),
                   ("scope_ns", "SceneLoad.Play.Worker.Preparation", 24_000_000, 5_000_000)]
        result = play_outlier_context(cycles, records, {"interval_end_ns": 22_000_000, "interval_ms": 2.0})
        self.assertEqual(result, [{"cycle": 0, "operation": "play", "enter_commit_age_ms": 15.0,
                                   "stop_commit_age_ms": 10.0, "worker_preparation_age_ms": 8.0}])
        result = play_outlier_context(cycles, records, {"interval_end_ns": 32_000_000, "interval_ms": 3.0})
        self.assertEqual([entry["cycle"] for entry in result], [0, 1])
        self.assertIsNone(result[1]["worker_preparation_age_ms"])
        self.assertEqual(play_outlier_context(cycles, records, {"interval_end_ns": 60_000_000, "interval_ms": 1.0}), [])

    def test_visible_performance_window_requires_continuous_known_visibility(self):
        windows = {"before": {"window_ns": (100, 200)}, "after": {"window_ns": (400, 500)}}
        marker = "SceneLoad.Main.WindowOcclusionVisible"
        require_visible_window([("value", marker, 90, 1), ("value", marker, 501, 0)], windows)
        for records in ([], [("value", marker, 101, 1)], [("value", marker, 90, 0)],
                        [("value", marker, 90, 1), ("value", marker, 250, 0), ("value", marker, 300, 1)],
                        [("value", marker, 90, 1), ("value", marker, 300, 2)],
                        [("value", marker, 90, 1), ("value", marker, 90, 0)]):
            with self.assertRaises(ValueError):
                require_visible_window(records, windows)

    def test_resource_visibility_requires_a_visible_window_across_all_cycles(self):
        cycles = [{"start": 100, "end": 200}, {"start": 250, "end": 300}]
        def event(timestamp, value):
            return f"[CookedWindowVisibility] timestamp_ns={timestamp} visible={value}\n"
        verify_visibility(cycles, event(90, 1) + event(301, 0))
        for log in ("", event(101, 1), event(90, 0), event(90, 1) + event(225, 0) + event(240, 1),
                    event(90, 1) + event(260, 2), event(90, 1) + event(90, 0), event(90, 3)):
            with self.assertRaises(ValueError):
                verify_visibility(cycles, log)

    def test_first_use_requires_one_visible_play_and_a_submission_timestamp(self):
        cycles = [{"start": 1_000_000, "end": 4_000_000, "phase": "measured", "operation": "play", "first_submission": 2_000_000}]
        log = "[VulkanValidation] khronos_enabled=1\n[CookedWindowVisibility] timestamp_ns=1 visible=1\nEngine destroyed\n"
        self.assertEqual(verify_first_use(cycles, log, "")["first_submission_ms"], 1.0)
        for invalid in ([], cycles * 2, [{**cycles[0], "phase": "warmup"}], [{**cycles[0], "operation": "cancel"}],
                        [{key: value for key, value in cycles[0].items() if key != "first_submission"}],
                        [{**cycles[0], "first_submission": 4_000_001}]):
            with self.assertRaises(ValueError):
                verify_first_use(invalid, log, "")
        with self.assertRaises(ValueError):
            verify_first_use(cycles, log.replace("visible=1", "visible=0"), "")
        with self.assertRaisesRegex(ValueError, "completion observation is required"):
            verify_first_use(cycles, log, "", require_gpu_completion=True)
        completed = [{**cycles[0], "gpu_completion_observed": 2_500_000}]
        self.assertEqual(verify_first_use(completed, log, "", require_gpu_completion=True)["gpu_completion_observed_ms"], 1.5)
        with self.assertRaisesRegex(ValueError, "invalid GPU completion"):
            verify_first_use([{**cycles[0], "gpu_completion_observed": 1_500_000}], log, "", require_gpu_completion=True)

    def test_fixed_geometry_requires_one_valid_framebuffer_and_viewport(self):
        line = "play geometry: framebuffer=2560x1440 viewport=1200x800 resize_sequence=4\n"
        self.assertEqual(verify_fixed_geometry(line), {"framebuffer": [2560, 1440], "viewport": [1200, 800], "resize_sequence": 4})
        for invalid in ("", line + line, line + "play geometry: broken\n", line.replace("2560", "0"),
                        line.replace("800", "4294967296"), line.replace("sequence=4", "sequence=-1")):
            with self.assertRaises(ValueError):
                verify_fixed_geometry(invalid)

    def test_trace_requires_complete_windows_and_both_commits(self):
        cycles = [{"start": 10_000_000_000, "end": 12_000_000_000, "operation": "play", "phase": "measured"}]
        records = []
        for start in (5_500_000_000, 12_200_000_000):
            for frame in range(120):
                timestamp = start + frame * 30_000_000
                records.extend(("value", name, timestamp, 1.0) for name in FRAME)
        records.extend(("value", name, 11_000_000_000, 1.0) for name in FRAME)
        records.extend(("value", name, 11_100_000_000, 1.0) for name in FRAME)
        records.extend([
            ("scope_ns", "SceneLoad.Play.Main.Transition", 10_999_900_000, 100_000),
            ("scope_ns", "SceneLoad.Play.Main.RequestPlay", 10_999_700_000, 10_000),
            ("scope_ns", "SceneLoad.Play.Main.RequestStop", 10_999_720_000, 10_000),
            ("scope_ns", "SceneLoad.Play.Main.ActiveResources", 10_999_740_000, 10_000),
            ("scope_ns", "SceneLoad.Play.Main.TagFrame", 10_999_760_000, 10_000),
            ("scope_ns", "SceneLoad.Play.Main.EnterGuardedCommit", 10_999_950_000, 10_000),
            ("scope_ns", "SceneLoad.Play.Main.StopGuardedCommit", 10_999_960_000, 10_000),
            ("value", FRAME[0], 5_000_000_000, 1.0),
            ("value", FRAME[0], 17_000_000_000, 1.0),
        ])
        report = analyze(cycles, records)
        self.assertEqual(report["windows"]["before"]["frame_ms"][FRAME[3]]["count"], 120)
        self.assertAlmostEqual(report["windows"]["transitions"]["main_work"]["per_frame_ms"]["max_ms"], 0.14)
        asymmetric = [(k, n, t, 10.0 if n == FRAME[3] and t < 10_000_000_000 else
                       9.5 if n == FRAME[3] and t == 11_000_000_000 else v)
                      for k, n, t, v in records]
        outliers = analyze(cycles, asymmetric)["windows"]["transitions"]["render_outliers"]
        self.assertEqual(outliers["threshold_ms"], 9.0)
        self.assertEqual(outliers["count"], 1)
        with self.assertRaisesRegex(ValueError, "StopGuardedCommit"):
            analyze(cycles, [record for record in records if record[1] != "SceneLoad.Play.Main.StopGuardedCommit"])
        with self.assertRaisesRegex(ValueError, "cover both steady"):
            analyze(cycles, [record for record in records if record[2] < 16_500_000_000])

    def test_rejects_missing_cycles_and_invalid_generation(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "cycles.csv"
            rows = [
                {"cycle": 0, "phase": "warmup", "operation": "play", "generation_before": 2, "generation_after": 4, "start_ns": 1, "end_ns": 2, "cancel_worker_ready": 0},
                {"cycle": 1, "phase": "measured", "operation": "cancel", "generation_before": 4, "generation_after": 4, "start_ns": 3, "end_ns": 4, "cancel_worker_ready": 0},
            ]
            def write():
                with path.open("w", newline="", encoding="utf-8") as stream:
                    writer = csv.DictWriter(stream, fieldnames=rows[0].keys())
                    writer.writeheader()
                    writer.writerows(rows)
            write()
            self.assertEqual(len(read_cycles(path, 1, 1)), 2)
            with self.assertRaisesRegex(ValueError, "number"):
                read_cycles(path, 2, 1)
            rows[1]["generation_after"] = 5
            write()
            with self.assertRaisesRegex(ValueError, "invalid cycle"):
                read_cycles(path, 1, 1)

    def test_first_submission_timing_is_generation_scoped_and_separates_first_play(self):
        rows = [
            {"cycle": 0, "phase": "warmup", "operation": "play", "generation_before": 2, "generation_after": 4, "start_ns": 1_000_000, "end_ns": 4_000_000, "cancel_worker_ready": 0, "first_submission_ns": 2_000_000},
            {"cycle": 1, "phase": "warmup", "operation": "cancel", "generation_before": 4, "generation_after": 4, "start_ns": 5_000_000, "end_ns": 6_000_000, "cancel_worker_ready": 0, "first_submission_ns": 0},
            {"cycle": 2, "phase": "measured", "operation": "play", "generation_before": 4, "generation_after": 6, "start_ns": 7_000_000, "end_ns": 10_000_000, "cancel_worker_ready": 0, "first_submission_ns": 9_000_000},
            {"cycle": 3, "phase": "measured", "operation": "cancel-dispatched", "generation_before": 6, "generation_after": 6, "start_ns": 11_000_000, "end_ns": 12_000_000, "cancel_worker_ready": 0, "first_submission_ns": 0},
            {"cycle": 4, "phase": "measured", "operation": "play", "generation_before": 6, "generation_after": 8, "start_ns": 13_000_000, "end_ns": 16_000_000, "cancel_worker_ready": 0, "first_submission_ns": 15_000_000},
            {"cycle": 5, "phase": "measured", "operation": "cancel", "generation_before": 8, "generation_after": 8, "start_ns": 17_000_000, "end_ns": 18_000_000, "cancel_worker_ready": 0, "first_submission_ns": 0},
        ]
        for row in rows:
            row["first_gpu_completion_observed_ns"] = row["first_submission_ns"] + 500_000 if row["operation"] == "play" else 0
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "cycles.csv"
            def write():
                with path.open("w", newline="", encoding="utf-8") as stream:
                    writer = csv.DictWriter(stream, fieldnames=rows[0].keys())
                    writer.writeheader()
                    writer.writerows(rows)
            write()
            cycles = read_cycles(path, 4, 2)
            report = verify(cycles, "[VulkanValidation] khronos_enabled=1\nEngine destroyed\n", "")
            timing = report["first_submission_ms"]
            self.assertEqual(timing["first_play"], {"phase": "warmup", "elapsed_ms": 1.0})
            self.assertEqual(timing["subsequent"]["measured"]["max_ms"], 2.0)
            completion = verify(cycles, "[VulkanValidation] khronos_enabled=1\nEngine destroyed\n", "", require_gpu_completion=True)["gpu_completion_observed_ms"]
            self.assertEqual(completion["first_play"]["elapsed_ms"], 1.5)
            self.assertEqual(completion["subsequent"]["measured"]["max_ms"], 2.5)
            verify(cycles, "[VulkanValidation] khronos_enabled=1\nEngine destroyed\n", "", require_first_submission=True)
            legacy = [{key: value for key, value in row.items() if key != "first_submission"} for row in cycles]
            with self.assertRaisesRegex(ValueError, "timestamps are required"):
                verify(legacy, "[VulkanValidation] khronos_enabled=1\nEngine destroyed\n", "", require_first_submission=True)
            for row, value in ((rows[0], 4_000_001), (rows[1], 5_000_000)):
                previous = row["first_submission_ns"]
                row["first_submission_ns"] = value
                write()
                with self.assertRaisesRegex(ValueError, "invalid first submission"):
                    read_cycles(path, 4, 2)
                row["first_submission_ns"] = previous
            rows[2]["first_gpu_completion_observed_ns"] = 8_000_000
            write()
            with self.assertRaisesRegex(ValueError, "invalid GPU completion"):
                read_cycles(path, 4, 2)


if __name__ == "__main__":
    unittest.main()
