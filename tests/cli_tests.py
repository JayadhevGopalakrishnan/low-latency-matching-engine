"""Black-box parser/event tests. Run with the matching_cli executable path."""
import csv
import io
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

EXE = str(Path(sys.argv[1]).resolve())
sys.argv = [sys.argv[0]]


class CliTests(unittest.TestCase):
    def run_cli(self, text):
        return subprocess.run([EXE], input=text, text=True, capture_output=True, check=False, timeout=30)

    def test_trade_and_depth(self):
        result = self.run_cli("NEW,1,SELL,LIMIT,100,8,GTC\nNEW,2,BUY,MARKET,0,3,IOC\nBOOK\n")
        self.assertEqual(result.returncode, 0, result.stderr)
        events = list(csv.DictReader(io.StringIO(result.stdout)))
        trade = next(e for e in events if e["event"] == "TRADE")
        self.assertEqual((trade["order_id"], trade["maker_id"], trade["price"], trade["quantity"]),
                         ("2", "1", "100", "3"))
        self.assertEqual(events[-1]["event"], "LEVEL")
        self.assertEqual(events[-1]["quantity"], "5")

    def test_malformed_input_recovers(self):
        bad = ["NEW,1,BUY,LIMIT,100,-1,GTC", "NEW,-1,BUY,LIMIT,100,3,GTC",
               "NEW,1,BUY,LIMIT,100,4294967296,GTC", "NEW,18446744073709551616,BUY,LIMIT,100,3,GTC",
               "NEW,1,BUY,LIMIT,9223372036854775808,3,GTC", "NEW,1,BYE,LIMIT,100,3,GTC",
               "NEW,1,BUY,LIMIT,100abc,3,GTC", "CANCEL,1,extra", "BOOK,extra", "wat"]
        result = self.run_cli("\n".join(bad) + "\nNEW,5,BUY,LIMIT,100,3,GTC\nBOOK\n")
        self.assertEqual(result.returncode, 2)
        self.assertEqual(result.stderr.count("Line "), len(bad))
        self.assertIn("RESTING,5,0,BUY,100,3,NONE", result.stdout)

    def test_business_rejections(self):
        result = self.run_cli("NEW,0,BUY,LIMIT,100,3,GTC\nCANCEL,8\n")
        self.assertEqual(result.returncode, 0)
        self.assertIn("INVALID_ORDER", result.stdout)
        self.assertIn("UNKNOWN_ORDER", result.stdout)

    def test_buffered_snapshots_preserve_command_order_and_large_quantities(self):
        result = self.run_cli("NEW,1,SELL,LIMIT,100,4294967295,GTC\n"
                              "NEW,2,SELL,LIMIT,100,4294967295,GTC\nBOOK\n"
                              "CANCEL,1\nBOOK\n")
        self.assertEqual(result.returncode, 0, result.stderr)
        rows = list(csv.DictReader(io.StringIO(result.stdout)))
        self.assertEqual([row["event"] for row in rows],
                         ["ACCEPTED", "RESTING", "ACCEPTED", "RESTING", "LEVEL", "CANCELLED", "LEVEL"])
        self.assertEqual(rows[4]["quantity"], "8589934590")
        self.assertEqual(rows[6]["quantity"], "4294967295")

    def test_file_comments_crlf_and_whitespace(self):
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / "orders.csv"
            source.write_bytes(b" # comment\r\naction,id,side,type,price,quantity,tif\r\n\r\n NEW , 1 , BUY , LIMIT , 100 , 3 , GTC\r\nBOOK\r\n")
            result = subprocess.run([EXE, str(source)], text=True, capture_output=True, check=False, timeout=30)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn("LEVEL,0,1,BUY,100,3,NONE", result.stdout)

    def test_missing_file_and_help(self):
        with tempfile.TemporaryDirectory() as directory:
            result = subprocess.run([EXE, str(Path(directory) / "missing.csv")], capture_output=True, timeout=10)
            self.assertEqual(result.returncode, 1)
        self.assertEqual(subprocess.run([EXE, "--help"], capture_output=True, timeout=10).returncode, 0)

    def test_generator_reproducible(self):
        generator = Path(__file__).resolve().parents[1] / "scripts" / "generate_orders.py"
        with tempfile.TemporaryDirectory() as directory:
            a, b = Path(directory) / "a.csv", Path(directory) / "b.csv"
            for path in (a, b):
                subprocess.run([sys.executable, str(generator), "--count", "20000", "--output", str(path)],
                               check=True, capture_output=True, timeout=30)
            self.assertEqual(a.read_bytes(), b.read_bytes())
            result = subprocess.run([EXE, str(a)], capture_output=True, text=True, timeout=30)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn("TRADE,", result.stdout)


if __name__ == "__main__":
    unittest.main()

