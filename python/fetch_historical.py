#!/usr/bin/env python3
"""
fetch_historical.py
Download 5-minute OHLCV data for a universe of symbols via Kite Connect REST API.
Saves one CSV per symbol to data/EXCHANGE_SYMBOL.csv.

Usage:
    python3 fetch_historical.py
    python3 fetch_historical.py --find-token NSE:TATASTEEL
    python3 fetch_historical.py --days 252   # ~1 year of 5-min bars
"""

import argparse
import logging
import os
import sys
import time
from datetime import datetime, timedelta
from pathlib import Path
from typing import Optional
from zoneinfo import ZoneInfo

try:
    from dotenv import load_dotenv
    load_dotenv(dotenv_path=Path(__file__).resolve().parent.parent / ".env")
except ImportError:
    pass

from kiteconnect import KiteConnect

log = logging.getLogger(__name__)

# Indian Standard Time — Kite API timestamps are in IST
_IST = ZoneInfo("Asia/Kolkata")

# ---------------------------------------------------------------------------
# Universe: Nifty 200 sector-aligned pairs — expand as needed
# Format: (exchange, tradingsymbol)
# ---------------------------------------------------------------------------
UNIVERSE: list[tuple[str, str]] = [
    # Banking
    ("NSE", "HDFCBANK"),
    ("NSE", "ICICIBANK"),
    ("NSE", "AXISBANK"),
    ("NSE", "KOTAKBANK"),
    ("NSE", "SBIN"),
    # IT
    ("NSE", "TCS"),
    ("NSE", "INFY"),
    ("NSE", "WIPRO"),
    ("NSE", "HCLTECH"),
    # Auto
    ("NSE", "MARUTI"),
    ("NSE", "TATAMOTORS"),
    ("NSE", "M&M"),
    # Energy
    ("NSE", "RELIANCE"),
    ("NSE", "ONGC"),
    ("NSE", "BPCL"),
    # Metals
    ("NSE", "TATASTEEL"),
    ("NSE", "HINDALCO"),
    ("NSE", "JSWSTEEL"),
    # Pharma
    ("NSE", "SUNPHARMA"),
    ("NSE", "DRREDDY"),
    ("NSE", "CIPLA"),
]


def get_kite() -> KiteConnect:
    """Build an authenticated KiteConnect instance from environment variables."""
    api_key      = os.environ.get("KITE_API_KEY", "")
    access_token = os.environ.get("KITE_ACCESS_TOKEN", "")
    if not api_key or not access_token:
        sys.exit("[ERROR] KITE_API_KEY and KITE_ACCESS_TOKEN must be set in .env")
    kite = KiteConnect(api_key=api_key)
    kite.set_access_token(access_token)
    return kite


def _build_instrument_cache(kite: KiteConnect,
                             exchange: str) -> dict[str, int]:
    """Return {tradingsymbol: instrument_token} for EQ instruments on *exchange*.

    Fetches the full instrument list once and caches it so that every call to
    ``find_token`` for the same exchange is O(1) rather than O(M) with a
    repeated API call.
    """
    instruments = kite.instruments(exchange)
    return {
        inst["tradingsymbol"]: int(inst["instrument_token"])
        for inst in instruments
        if inst.get("instrument_type") == "EQ"
    }


def find_token(cache: dict[str, int], symbol: str) -> Optional[int]:
    """Look up *symbol* in a pre-built instrument cache. Returns None if absent."""
    return cache.get(symbol)


def fetch_symbol(kite: KiteConnect,
                 exchange: str,
                 symbol: str,
                 token: int,
                 days: int,
                 out_dir: Path) -> bool:
    """Fetch historical 5-min bars for one symbol and write to *out_dir*.

    The Kite API limits historical_data requests to 60 calendar days per call
    for the 5-minute interval.  This function splits the requested range into
    60-day chunks and assembles the results.

    Timestamps are expressed in IST (Asia/Kolkata) as required by the API.
    """
    # Use IST for API requests — Kite server interprets datetime strings as IST.
    to_date   = datetime.now(tz=_IST)
    from_date = to_date - timedelta(days=days)

    all_rows: list[dict] = []
    chunk_end = to_date

    while chunk_end > from_date:
        chunk_start = max(from_date, chunk_end - timedelta(days=60))
        try:
            data = kite.historical_data(
                instrument_token=token,
                from_date=chunk_start.strftime("%Y-%m-%d %H:%M:%S"),
                to_date=chunk_end.strftime("%Y-%m-%d %H:%M:%S"),
                interval="5minute",
            )
            all_rows.extend(data)
            time.sleep(0.35)   # stay well within 3 req/s rate limit
        except Exception as exc:  # noqa: BLE001
            # Per-chunk errors are non-fatal; log and continue to next chunk.
            log.warning("%s:%s chunk %s→%s error: %s",
                        exchange, symbol, chunk_start.date(), chunk_end.date(), exc)
        chunk_end = chunk_start - timedelta(seconds=1)

    if not all_rows:
        print(f"  [WARN] No data returned for {exchange}:{symbol}")
        return False

    # Deduplicate by timestamp string and sort chronologically.
    seen: set[str] = set()
    deduped: list[dict] = []
    for row in all_rows:
        key = str(row["date"])
        if key not in seen:
            seen.add(key)
            deduped.append(row)
    deduped.sort(key=lambda r: r["date"])

    out_file = out_dir / f"{exchange}_{symbol}.csv"
    # Write atomically via a temp file to prevent partial writes.
    tmp_file = out_file.with_suffix(".csv.tmp")
    try:
        with open(tmp_file, "w", encoding="utf-8") as f:
            f.write("datetime,open,high,low,close,volume\n")
            for row in deduped:
                f.write(f"{row['date']},{row['open']},{row['high']},"
                        f"{row['low']},{row['close']},{row['volume']}\n")
        tmp_file.replace(out_file)
    except OSError as exc:
        tmp_file.unlink(missing_ok=True)
        log.error("Could not write %s: %s", out_file, exc)
        return False

    print(f"  [{exchange}:{symbol}] {len(deduped)} bars -> {out_file}")
    return True


def main() -> None:
    logging.basicConfig(level=logging.WARNING, format="%(levelname)s %(message)s")

    parser = argparse.ArgumentParser(
        description="Download 5-min OHLCV history via Kite Connect"
    )
    parser.add_argument("--days", type=int, default=252,
                        help="Trading days of history to fetch (default: 252 = ~1yr)")
    parser.add_argument("--find-token", metavar="EXCHANGE:SYMBOL",
                        help="Look up instrument token for a symbol and exit")
    args = parser.parse_args()

    kite = get_kite()

    if args.find_token:
        parts = args.find_token.split(":", 1)
        if len(parts) != 2:
            sys.exit("[ERROR] Use --find-token EXCHANGE:SYMBOL")
        exch, sym = parts[0].upper(), parts[1].upper()
        cache = _build_instrument_cache(kite, exch)
        token = find_token(cache, sym)
        if token is not None:
            print(f"{args.find_token} -> instrument_token={token}")
        else:
            print(f"[WARN] Not found: {args.find_token}")
        return

    out_dir = Path(__file__).resolve().parent.parent / "data"
    out_dir.mkdir(exist_ok=True)

    # Convert trading days to approximate calendar days (accounts for weekends
    # and ~10 NSE holidays per year; 1.5× is a safe upper bound).
    calendar_days = int(args.days * 1.5)

    print(f"Fetching {args.days} trading days (~{calendar_days} calendar days) "
          f"for {len(UNIVERSE)} symbols...")

    # --- FIX: build per-exchange instrument cache once, outside the symbol loop ---
    exchanges = {exch for exch, _ in UNIVERSE}
    caches: dict[str, dict[str, int]] = {}
    for exch in exchanges:
        try:
            caches[exch] = _build_instrument_cache(kite, exch)
            print(f"  Cached {len(caches[exch])} EQ instruments for {exch}")
        except Exception as exc:  # noqa: BLE001
            log.error("Could not fetch instrument list for %s: %s", exch, exc)
            caches[exch] = {}

    ok = 0
    for exchange, symbol in UNIVERSE:
        cache = caches.get(exchange, {})
        token = find_token(cache, symbol)
        if token is None:
            print(f"  [WARN] Token not found for {exchange}:{symbol} — skipping")
            continue
        print(f"  Fetching {exchange}:{symbol} (token={token})...")
        if fetch_symbol(kite, exchange, symbol, token, calendar_days, out_dir):
            ok += 1

    print(f"\nDone: {ok}/{len(UNIVERSE)} symbols fetched to {out_dir}/")


if __name__ == "__main__":
    main()
