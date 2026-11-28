"""External-protocol regression, boundary, recovery, and replay tests."""
import csv
import io
from pathlib import Path
import random
import subprocess
import sys
import tempfile
import unittest

EXE = str(Path(sys.argv[1]).resolve())
FIXTURES = Path(__file__).resolve().parent / "fixtures"
sys.argv = [sys.argv[0]]


class AdversarialCliTests(unittest.TestCase):
    def run_cli(self, text):
        return subprocess.run([EXE], input=text, text=True, capture_output=True, timeout=30)

    def rows(self, text):
        return list(csv.DictReader(io.StringIO(text)))

    def test_exact_regression_fixture_via_file_and_stdin(self):
        source = FIXTURES / "priority_and_residuals.csv"
        expected = (FIXTURES / "priority_and_residuals.expected.csv").read_text(encoding="utf-8")
        file_run = subprocess.run([EXE, str(source)], text=True, capture_output=True, timeout=30)
        stdin_run = self.run_cli(source.read_text(encoding="utf-8"))
        for result in (file_run, stdin_run):
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stderr, "")
            self.assertEqual(result.stdout.strip(), expected.strip())

    def test_empty_comments_and_empty_snapshots(self):
        for text in ("", "\n  \r\n# comment\n", "BOOK\nBOOK\n"):
            with self.subTest(text=text):
                result = self.run_cli(text)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(self.rows(result.stdout), [])

    def test_boundary_ids_prices_quantities_and_id_reuse(self):
        maximum_id, maximum_price, maximum_qty = 2**64 - 1, 2**63 - 1, 2**32 - 1
        text = (f"NEW,{maximum_id},SELL,LIMIT,{maximum_price},{maximum_qty},GTC\n"
                f"NEW,1,BUY,LIMIT,{maximum_price},1,GTC\n"
                f"CANCEL,{maximum_id}\n"
                f"NEW,{maximum_id},SELL,MARKET,0,1,GTC\nBOOK")
        result = self.run_cli(text)
        self.assertEqual(result.returncode, 0, result.stderr)
        rows = self.rows(result.stdout)
        self.assertEqual(next(r for r in rows if r["event"] == "TRADE")["price"], str(maximum_price))
        self.assertEqual(next(r for r in rows if r["event"] == "CANCELLED")["quantity"], str(maximum_qty - 1))
        self.assertEqual(rows[-1]["event"], "EXPIRED")

    def test_malformed_tokens_recover_with_exact_line_numbers(self):
        tokens = ["", "-1", "+1", "1.0", "1e2", "0x10", "12x", "18446744073709551616"]
        bad = [f"NEW,{token},BUY,LIMIT,100,2,GTC" for token in tokens]
        bad += ["NEW,1,BUY,LIMIT,9223372036854775808,1,GTC",
                "NEW,1,BUY,LIMIT,-9223372036854775809,1,GTC",
                "NEW,1,BUY,LIMIT,100,4294967296,GTC",
                "NEW,1,BUY,LIMIT,100,-1,GTC", "NEW,1,buy,LIMIT,100,2,GTC",
                'NEW,"1",BUY,LIMIT,100,2,GTC', "NEW,1,BUY,LIMIT,100,2,GTC,extra",
                "NEW,1,BUY,LIMIT,100,2", "CANCEL", "CANCEL,1,", "BOOK,", "UNKNOWN"]
        result = self.run_cli("\n".join(bad) + "\nNEW,9,BUY,LIMIT,100,2,GTC\nBOOK\n")
        self.assertEqual(result.returncode, 2)
        diagnostics = result.stderr.splitlines()
        self.assertEqual(len(diagnostics), len(bad))
        for number, diagnostic in enumerate(diagnostics, 1):
            self.assertTrue(diagnostic.startswith(f"Line {number}: "), diagnostic)
        self.assertEqual([r["event"] for r in self.rows(result.stdout)], ["ACCEPTED", "RESTING", "LEVEL"])

    def test_semantic_rejections_cannot_cross_or_mutate_book(self):
        invalid = ["NEW,0,SELL,LIMIT,1,9,GTC", "NEW,1,SELL,LIMIT,1,9,GTC",
                   "NEW,2,SELL,LIMIT,1,0,GTC", "NEW,3,BUY,MARKET,100,8,IOC",
                   "NEW,4,SELL,LIMIT,0,8,GTC", "NEW,5,SELL,LIMIT,-1,8,GTC", "CANCEL,999"]
        result = self.run_cli("NEW,1,BUY,LIMIT,100,10,GTC\nBOOK\n" + "\n".join(invalid) + "\nBOOK\n")
        self.assertEqual(result.returncode, 0, result.stderr)
        rows = self.rows(result.stdout)
        self.assertEqual([r for r in rows if r["event"] == "LEVEL"], [rows[2], rows[2]])
        self.assertEqual(sum(r["event"] == "REJECTED" for r in rows), len(invalid))
        self.assertFalse(any(r["event"] == "TRADE" for r in rows))

    def test_depth_cap_and_snapshot_immutability(self):
        text = "".join(f"NEW,{i+1},BUY,LIMIT,{100-i},1,GTC\n" for i in range(15))
        text += "".join(f"NEW,{i+101},SELL,LIMIT,{200+i},2,GTC\n" for i in range(15))
        text += "BOOK\nNEW,1000,BUY,MARKET,0,30,IOC\nBOOK\n"
        result = self.run_cli(text)
        self.assertEqual(result.returncode, 0, result.stderr)
        rows = self.rows(result.stdout)
        levels = [r for r in rows if r["event"] == "LEVEL"]
        self.assertEqual(len(levels), 30)  # 20 before sweep, 10 remaining bids afterward.
        self.assertEqual([int(r["price"]) for r in levels[:10]], list(range(100, 90, -1)))
        self.assertEqual([int(r["price"]) for r in levels[10:20]], list(range(200, 210)))
        self.assertEqual(levels[:10], levels[20:])
        self.assertEqual(sum(int(r["quantity"]) for r in rows if r["event"] == "TRADE"), 30)

    def test_large_seeded_batch_determinism_and_quantity_accounting(self):
        rng = random.Random(20261128)
        commands = []
        for order_id in range(1, 30001):
            side = rng.choice(["BUY", "SELL"])
            kind = "MARKET" if rng.randrange(4) == 0 else "LIMIT"
            price = 0 if kind == "MARKET" else rng.randrange(90, 111)
            tif = rng.choice(["GTC", "IOC"])
            commands.append(f"NEW,{order_id},{side},{kind},{price},{rng.randrange(1, 31)},{tif}")
        text = "\n".join(commands) + "\nBOOK\n"
        first, second = self.run_cli(text), self.run_cli(text)
        self.assertEqual(first.returncode, 0, first.stderr)
        self.assertEqual(second.returncode, 0, second.stderr)
        self.assertEqual(first.stdout, second.stdout)
        accepted, traded, expired = 0, 0, 0
        rows = self.rows(first.stdout)
        for row in rows:
            if row["event"] == "ACCEPTED": accepted += int(row["quantity"])
            elif row["event"] == "TRADE": traded += int(row["quantity"])
            elif row["event"] == "EXPIRED": expired += int(row["quantity"])
        # Final BOOK can truncate populated levels, so obtain exact remaining liquidity by
        # draining both sides after the identical prefix.
        drained = self.run_cli(text + "NEW,30001,BUY,MARKET,0,4294967295,IOC\n"
                              "NEW,30002,SELL,MARKET,0,4294967295,IOC\n")
        self.assertEqual(drained.returncode, 0, drained.stderr)
        remaining = sum(int(r["quantity"]) for r in self.rows(drained.stdout)
                        if r["event"] == "TRADE" and int(r["order_id"]) > 30000)
        self.assertEqual(accepted, 2 * traded + expired + remaining)

    def test_unreadable_input_and_invalid_usage(self):
        with tempfile.TemporaryDirectory() as directory:
            missing = subprocess.run([EXE, str(Path(directory) / "absent.csv")], capture_output=True, timeout=10)
            self.assertEqual(missing.returncode, 1)
        usage = subprocess.run([EXE, "a.csv", "b.csv"], capture_output=True, timeout=10)
        self.assertEqual(usage.returncode, 2)


if __name__ == "__main__":
    unittest.main()
