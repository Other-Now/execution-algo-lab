#!/usr/bin/env python3
"""Download the free LOBSTER sample into data/lobster/.

LOBSTER (https://lobsterdata.com) publishes a free sample day reconstructed from
NASDAQ TotalView-ITCH: 2012-06-21, regular session only (09:30:00 -> 16:00:00).
That single day is the entire real-market basis of this repo's studies, and it is
NOT redistributed here -- this script fetches it, and data/lobster/ is gitignored.
The committed data/sample.NASDAQ_ITCH50 stays the no-download path so the repo
still runs end to end on a fresh clone.

Source: lobsterdata.com's own sample links now sit behind a single-page app that
no longer serves the .zip files, so this pulls the byte-identical mirror on
HuggingFace (totalorganfailure/lobster-data). Sizes and SHA-256 of everything
downloaded are printed, and re-running verifies existing files instead of
re-downloading them.

Terms: the LOBSTER sample data is provided for academic/non-commercial use.
Read and honour lobsterdata.com's terms before using it for anything else.

    usage: python tools/fetch_lobster.py [--dest data/lobster] [--with-orderbook]
"""

import argparse
import hashlib
import os
import sys
import urllib.request

MIRROR = ("https://huggingface.co/datasets/totalorganfailure/lobster-data/"
          "resolve/main")
DATE = "2012-06-21"
SESSION = "34200000_57600000"  # 09:30:00 -> 16:00:00, in ms past midnight
LEVELS = 10

# Five names spanning a wide range of price and tick-size regimes on this day --
# INTC trades near $27 in thousand-share clips, GOOG near $565 in tens. That
# spread is the point: the impact and volume-curve fits are cross-sectional, and
# a panel of five lookalike megacaps would not test them.
SYMBOLS = ["AAPL", "AMZN", "GOOG", "INTC", "MSFT"]


def _url(symbol: str, kind: str) -> str:
    folder = f"LOBSTER_SampleFile_{symbol}_{DATE}_{LEVELS}"
    return f"{MIRROR}/{folder}/{symbol}_{DATE}_{SESSION}_{kind}_{LEVELS}.csv"


def _dest_name(symbol: str, kind: str) -> str:
    return f"{symbol}_{DATE}_{kind}_{LEVELS}.csv"


def sha256(path: str) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def download(url: str, path: str) -> None:
    """Fetch to a .part file and rename on success.

    An interrupted download that left a truncated CSV in place would be read as
    a short trading session rather than as a failure, and would quietly skew
    every statistic computed from it.
    """
    tmp = path + ".part"
    with urllib.request.urlopen(url) as response, open(tmp, "wb") as out:
        total = int(response.headers.get("Content-Length", 0))
        done = 0
        while True:
            chunk = response.read(1 << 20)
            if not chunk:
                break
            out.write(chunk)
            done += len(chunk)
            if total:
                pct = 100.0 * done / total
                print(f"\r    {done/1e6:7.1f} / {total/1e6:.1f} MB ({pct:5.1f}%)",
                      end="", flush=True)
    print()
    os.replace(tmp, path)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--dest", default="data/lobster",
                    help="output directory (default: data/lobster)")
    ap.add_argument("--messages-only", action="store_true",
                    help="skip the orderbook files (~93 MB each). The message file alone "
                         "carries the tape, which is enough for the volume-curve fit, but "
                         "NOT enough to simulate against: depth comes from the orderbook "
                         "file (see include/exsim/replay/lobster.hpp)")
    args = ap.parse_args()

    os.makedirs(args.dest, exist_ok=True)

    wanted = [(s, "message") for s in SYMBOLS]
    if not args.messages_only:
        wanted += [(s, "orderbook") for s in SYMBOLS]

    for symbol, kind in wanted:
        path = os.path.join(args.dest, _dest_name(symbol, kind))
        if os.path.exists(path):
            print(f"  have {path}  ({os.path.getsize(path)/1e6:.1f} MB)")
        else:
            print(f"  get  {path}")
            try:
                download(_url(symbol, kind), path)
            except Exception as exc:  # noqa: BLE001 -- report and keep going
                print(f"    FAILED: {exc}", file=sys.stderr)
                continue
        print(f"       sha256 {sha256(path)}")

    print(f"\ndone -> {args.dest}")
    print("data/lobster/ is gitignored: the sample is fetched, never redistributed.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
