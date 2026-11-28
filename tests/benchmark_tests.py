"""Check reported latency budgets and exit gates against actual measured JSON."""
import json
import math
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

EXE = str(Path(sys.argv[1]).resolve())
sys.argv = [sys.argv[0]]


class BenchmarkTests(unittest.TestCase):
    def measured(self, extra):
        with tempfile.TemporaryDirectory() as directory:
            report = Path(directory) / "result.json"
            result = subprocess.run([EXE, "--orders", "8", "--json", str(report), *extra],
                                    capture_output=True, text=True, timeout=60)
            self.assertTrue(report.exists(), result.stderr)
            return result, json.loads(report.read_text())

    def test_default_five_ms_and_gate_exit_match_measurements(self):
        result, report = self.measured(["--enforce-latency", "--enforce-ingress-latency"])
        self.assertEqual(report["schema_version"], 2)
        self.assertEqual(report["storage_mode"], "process_memory")
        self.assertEqual(report["core_latency_target_ns"], 5_000_000)
        passed = []
        for scenario, flag in [("optimized", "core_p99_target_passed"),
                               ("ram_event_capture", "ram_event_p99_target_passed"),
                               ("concurrent_ingress", "ingress_p99_target_passed")]:
            expected = report[scenario]["p99_ns"] < report["core_latency_target_ns"]
            self.assertEqual(report[flag], expected)
            passed.append(expected)
        self.assertEqual(result.returncode, 0 if all(passed) else 1)
        self.assertEqual(report["optimized"]["commands"], 8)
        self.assertEqual(report["optimized"]["final_orders"], report["ram_event_capture"]["final_orders"])
        self.assertEqual(report["optimized"]["final_orders"], report["vector_reference"]["final_orders"])
        self.assertGreater(report["captured_events"], 0)
        for scenario in ("optimized", "vector_reference", "ram_event_capture", "concurrent_ingress"):
            metrics = report[scenario]
            for key in ("seconds", "commands_per_second", "p50_ns", "p95_ns", "p99_ns", "max_ns"):
                self.assertTrue(math.isfinite(metrics[key]), (scenario, key))
                self.assertGreaterEqual(metrics[key], 0)
            self.assertGreater(metrics["seconds"], 0)
            self.assertLessEqual(metrics["p50_ns"], metrics["p95_ns"])
            self.assertLessEqual(metrics["p95_ns"], metrics["p99_ns"])
            self.assertLessEqual(metrics["p99_ns"], metrics["max_ns"])
            expected_rate = metrics["commands"] / metrics["seconds"]
            self.assertAlmostEqual(metrics["commands_per_second"] / expected_rate, 1.0, places=8)

    def test_original_resume_target_override(self):
        result, report = self.measured(["--latency-target-ms", "2"])
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(report["core_latency_target_ns"], 2_000_000)
        self.assertIn("Core + RAM events p99 < 2 ms:", result.stdout)

    def test_rejects_invalid_budgets_and_options(self):
        cases = [["--latency-target-ms", value] for value in ("0", "-5", "1001", "5ms", "1.5")]
        cases += [["--latency-target-ms"], ["--orders", "7"], ["--unknown"], ["--json"]]
        cases += [["--orders", value] for value in ("0", "-1", "1e3", "1000001", "18446744073709551616")]
        for args in cases:
            with self.subTest(args=args):
                result = subprocess.run([EXE, *args], capture_output=True, text=True, timeout=10)
                self.assertEqual(result.returncode, 1)
                self.assertTrue(result.stderr)


if __name__ == "__main__":
    unittest.main()
