"""Generate reproducible mock order flow. Uses only Python's standard library."""
import argparse
import csv
import random
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--count", type=int, default=20000)
    parser.add_argument("--seed", type=int, default=42)
    parser.add_argument("--output", type=Path, default=Path("data/generated.csv"))
    args = parser.parse_args()
    if args.count < 1:
        parser.error("--count must be positive")
    rng = random.Random(args.seed)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with args.output.open("w", newline="", encoding="utf-8") as stream:
        writer = csv.writer(stream)
        writer.writerow(["action", "id", "side", "type", "price", "quantity", "tif"])
        next_id = 1
        for _ in range(args.count):
            if next_id > 1 and rng.random() < 0.15:
                # May refer to an already-filled ID: exercises UNKNOWN_ORDER.
                writer.writerow(["CANCEL", rng.randrange(1, next_id)])
                continue
            side = rng.choice(["BUY", "SELL"])
            kind = "MARKET" if rng.random() < 0.20 else "LIMIT"
            price = 0 if kind == "MARKET" else rng.randrange(9975, 10026)
            tif = "IOC" if kind == "MARKET" or rng.random() < 0.15 else "GTC"
            writer.writerow(["NEW", next_id, side, kind, price, rng.randint(1, 100), tif])
            next_id += 1
        writer.writerow(["BOOK"])
    print(f"Wrote {args.count} commands + BOOK to {args.output} (seed={args.seed})")


if __name__ == "__main__":
    main()

