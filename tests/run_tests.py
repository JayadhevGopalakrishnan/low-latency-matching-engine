"""Run all correctness suites with process timeouts and a machine-readable report."""
import argparse
from datetime import datetime, timezone
import json
from pathlib import Path
import subprocess
import sys
import time

ROOT = Path(__file__).resolve().parents[1]


def executable(build, name):
    for candidate in (build / f"{name}.exe", build / name, build / "Release" / f"{name}.exe"):
        if candidate.is_file():
            return str(candidate)
    raise FileNotFoundError(f"Missing executable {name} in {build}; build the project first")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, default=ROOT / "build")
    parser.add_argument("--report", type=Path)
    parser.add_argument("--timeout", type=float, default=180, help="Maximum seconds per suite")
    parser.add_argument("--stress", action="store_true", help="1.6 million generated property commands and larger concurrency runs")
    args = parser.parse_args()
    if not 0 < args.timeout <= 3600:
        parser.error("--timeout must be greater than zero and at most 3600")
    build = args.build_dir.resolve()
    report_path = args.report or build / "test-results.json"
    extra = ["--stress"] if args.stress else []
    specs = [
        ("engine", "engine_tests", None, []),
        ("properties", "property_tests", None, extra),
        ("concurrency", "concurrency_tests", None, extra),
        ("cli", "matching_cli", "cli_tests.py", []),
        ("cli_adversarial", "matching_cli", "cli_adversarial_tests.py", []),
        ("benchmark_reporting", "engine_bench", "benchmark_tests.py", []),
    ]
    results = []
    for name, binary, script, options in specs:
        print(f"Running {name}...", flush=True)
        started = time.monotonic()
        item = {"suite": name, "status": "failed", "return_code": None, "stdout": "", "stderr": ""}
        try:
            exe = executable(build, binary)
            command = [sys.executable, str(ROOT / "tests" / script), exe] if script else [exe, *options]
            item["command"] = command
            result = subprocess.run(command, cwd=ROOT, capture_output=True, text=True,
                                    encoding="utf-8", errors="replace", timeout=args.timeout)
            item.update(return_code=result.returncode, stdout=result.stdout, stderr=result.stderr,
                        status="passed" if result.returncode == 0 else "failed")
        except subprocess.TimeoutExpired as error:
            item["status"] = "timeout"
            item["stdout"] = (error.stdout or b"").decode("utf-8", errors="replace") if isinstance(error.stdout, bytes) else (error.stdout or "")
            item["stderr"] = f"Suite exceeded {args.timeout:g}s; process terminated"
        except OSError as error:
            item["stderr"] = str(error)
        item["elapsed_seconds"] = round(time.monotonic() - started, 6)
        results.append(item)
        for output in (item["stdout"], item["stderr"]):
            if output:
                print(output.rstrip(), flush=True)
        print(f"{item['status'].upper()}: {name} ({item['elapsed_seconds']:.2f}s)", flush=True)
    passed = sum(result["status"] == "passed" for result in results)
    report = {"schema_version": 1, "recorded_at_utc": datetime.now(timezone.utc).isoformat(),
              "stress": args.stress, "passed": passed, "total": len(results), "suites": results}
    report_path.parent.mkdir(parents=True, exist_ok=True)
    report_path.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(f"{passed}/{len(results)} suites passed. Report: {report_path}")
    return 0 if passed == len(results) else 1


if __name__ == "__main__":
    raise SystemExit(main())
