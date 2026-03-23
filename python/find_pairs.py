#!/usr/bin/env python3
"""
find_pairs.py
Engle-Granger cointegration analysis → pairs.csv for the C++ IndiStatArb engine.

Usage:
    python3 find_pairs.py                          # default: daily bars, p<0.10
    python3 find_pairs.py --intraday               # use raw 5-min bars
    python3 find_pairs.py --pvalue 0.20            # relaxed threshold
    python3 find_pairs.py --top 10 --verbose       # see all p-values
    python3 find_pairs.py --all-sectors            # don't restrict to same-sector
    python3 find_pairs.py --no-tokens              # skip Kite token lookup
"""

import argparse
import logging
import os
import sys
from itertools import combinations
from pathlib import Path
from typing import Optional

import numpy as np
import pandas as pd
from statsmodels.tsa.stattools import coint
from scipy.stats import linregress

try:
    from dotenv import load_dotenv
    load_dotenv(dotenv_path=Path(__file__).parent.parent / ".env")
except ImportError:
    pass

try:
    from kiteconnect import KiteConnect
except ImportError:
    KiteConnect = None  # type: ignore[assignment,misc]

log = logging.getLogger(__name__)

# ---------------------------------------------------------------------------
# Sector groupings  (keys must match EXCHANGE_SYMBOL stem of data CSVs)
# ---------------------------------------------------------------------------
SECTORS: dict[str, list[str]] = {
    "banking": ["NSE_HDFCBANK", "NSE_ICICIBANK", "NSE_AXISBANK",
                "NSE_KOTAKBANK", "NSE_SBIN"],
    "it":      ["NSE_TCS", "NSE_INFY", "NSE_WIPRO", "NSE_HCLTECH"],
    "auto":    ["NSE_MARUTI", "NSE_TATAMOTORS", "NSE_M&M"],
    "energy":  ["NSE_RELIANCE", "NSE_ONGC", "NSE_BPCL"],
    "metals":  ["NSE_TATASTEEL", "NSE_HINDALCO", "NSE_JSWSTEEL"],
    "pharma":  ["NSE_SUNPHARMA", "NSE_DRREDDY", "NSE_CIPLA"],
}

# Minimum bars required for a series to be included at all.
# Must be >= the per-pair minimum used in the main loop (30).
_MIN_BARS_LOAD = 30


def load_prices(data_dir: Path, resample_daily: bool) -> dict[str, pd.Series]:
    """Load log close prices from *data_dir*.

    Each CSV must have a datetime index column and a ``close`` column.
    Rows with non-positive close prices are dropped before taking the log
    to prevent NaN / -inf contamination downstream.

    Returns a dict mapping file-stem → log-price Series.
    """
    prices: dict[str, pd.Series] = {}
    for f in sorted(data_dir.glob("*.csv")):
        try:
            df = pd.read_csv(f, index_col=0, parse_dates=True,
                             comment="#", low_memory=False)
            df.index = pd.to_datetime(df.index, utc=False)
            df = df.sort_index()

            if "close" not in df.columns:
                log.warning("Skipping %s: no 'close' column", f.name)
                continue

            series: pd.Series = df["close"].dropna()

            # --- FIX: drop non-positive prices before log transform ---
            # Corporate actions, bad ticks, or zero-volume days can produce
            # zero or negative close prices that make np.log produce -inf / NaN.
            n_bad = (series <= 0).sum()
            if n_bad:
                log.warning("%s: dropping %d non-positive price(s)", f.name, n_bad)
            series = series[series > 0]

            if resample_daily:
                series = series.resample("B").last().dropna()

            if len(series) < _MIN_BARS_LOAD:
                continue

            prices[f.stem] = np.log(series)

        except (KeyError, ValueError, pd.errors.EmptyDataError,
                pd.errors.ParserError) as exc:
            # Specific, expected failure modes — log and continue.
            log.warning("Failed to load %s: %s", f.name, exc)
        except Exception as exc:  # noqa: BLE001  (truly unexpected)
            log.error("Unexpected error loading %s: %s", f.name, exc)

    return prices


def compute_beta(log_a: pd.Series, log_b: pd.Series) -> float:
    """OLS hedge ratio: log_a = beta * log_b + c  →  spread = log_a - beta*log_b.

    linregress(x, y) returns slope for y = slope*x + intercept, so
    linregress(log_b, log_a) correctly gives beta for the spread definition
    used throughout this codebase.
    """
    slope, _, _, _, _ = linregress(log_b.values, log_a.values)
    return float(slope)


def compute_half_life(spread: pd.Series) -> float:
    """Ornstein-Uhlenbeck half-life in bars via AR(1) regression.

    Regresses Δspread_t on spread_{t-1}.  The mean-reversion speed λ is
    the magnitude of the negative slope; half-life = ln(2) / λ.

    Returns ``inf`` when:
    - fewer than 10 observations after differencing
    - slope is non-negative (no mean reversion)
    - |1 + slope| >= 1 (explosive or unit-root process)
    - |1 + slope| is effectively zero (instantaneous reversion; numerical noise)
    """
    delta = spread.diff().dropna()
    lagged = spread.shift(1).dropna()
    # After diff+dropna and shift+dropna the indices should already match,
    # but align defensively in case of any index irregularity.
    delta, lagged = delta.align(lagged, join="inner")

    if len(delta) < 10:
        return float("inf")

    slope, _, _, _, _ = linregress(lagged.values, delta.values)

    # slope must be negative for mean reversion
    if slope >= 0:
        return float("inf")

    lambda_val = abs(1.0 + slope)

    # --- FIX: guard against log(0) and non-mean-reverting regimes ---
    # If lambda_val >= 1 the process is explosive or a random walk.
    # If lambda_val is near zero, slope ≈ -1, giving a near-zero half-life
    # that is numerically unreliable.
    if lambda_val >= 1.0 or lambda_val < 1e-10:
        return float("inf")

    return float(np.log(2) / (-np.log(lambda_val)))


def _build_instrument_cache(kite: "KiteConnect",  # type: ignore[name-defined]
                             exchanges: set[str]) -> dict[str, dict[str, int]]:
    """Fetch instrument lists once per exchange and return a nested cache.

    Returns: ``{exchange: {tradingsymbol: instrument_token}}``

    Avoids the O(N_pairs × M_instruments) cost of calling
    ``kite.instruments()`` inside the per-pair loop.
    """
    cache: dict[str, dict[str, int]] = {}
    for exch in exchanges:
        try:
            instruments = kite.instruments(exch)
            cache[exch] = {
                inst["tradingsymbol"]: int(inst["instrument_token"])
                for inst in instruments
                if inst.get("instrument_type") == "EQ"
            }
            log.info("Cached %d EQ instruments for %s", len(cache[exch]), exch)
        except Exception as exc:  # noqa: BLE001
            log.warning("Could not fetch instruments for %s: %s", exch, exc)
            cache[exch] = {}
    return cache


def get_token(instrument_cache: dict[str, dict[str, int]],
              exchange: str, symbol: str) -> Optional[int]:
    """Look up an instrument token from the pre-built cache."""
    return instrument_cache.get(exchange, {}).get(symbol)


def parse_key(key: str) -> tuple[str, str]:
    """Split 'NSE_HDFCBANK' → ('NSE', 'HDFCBANK')."""
    parts = key.split("_", 1)
    if len(parts) != 2:
        raise ValueError(f"Unexpected key format: {key!r}")
    return parts[0], parts[1]


def main() -> None:
    logging.basicConfig(
        level=logging.WARNING,
        format="%(levelname)s %(message)s",
    )

    parser = argparse.ArgumentParser(
        description="Engle-Granger cointegration screener → pairs.csv"
    )
    parser.add_argument("--top",            type=int,   default=10)
    parser.add_argument("--pvalue",         type=float, default=0.10,
                        help="Cointegration p-value threshold (default: 0.10)")
    parser.add_argument("--max-half-life",  type=float, default=500,
                        help="Max OU half-life in bars (default: 500)")
    parser.add_argument("--intraday",       action="store_true",
                        help="Use raw 5-min bars instead of resampling to daily")
    parser.add_argument("--all-sectors",    action="store_true",
                        help="Test all symbol pairs, not just same-sector")
    parser.add_argument("--verbose",        action="store_true",
                        help="Print p-values for all pairs, including failing ones")
    parser.add_argument("--no-tokens",      action="store_true",
                        help="Skip Kite instrument-token lookup")
    args = parser.parse_args()

    data_dir = Path(__file__).resolve().parent.parent / "data"
    out_file  = Path(__file__).resolve().parent.parent / "pairs.csv"

    if not data_dir.exists() or not list(data_dir.glob("*.csv")):
        sys.exit(f"[ERROR] No CSV files in {data_dir}\n"
                 "Run fetch_historical.py first.")

    resample_daily = not args.intraday
    bar_label = "daily" if resample_daily else "5-min"
    no_tokens_note = "  [--no-tokens: Kite lookup disabled]" if args.no_tokens else ""

    prices = load_prices(data_dir, resample_daily)
    n_bars = next(iter(prices.values())).shape[0] if prices else 0
    print(f"Loaded {len(prices)} symbols ({bar_label} bars). "
          f"Bars per symbol (first): {n_bars}{no_tokens_note}")

    if not prices:
        sys.exit("[ERROR] No usable price series found in data/.")

    # Build candidate pairs
    if args.all_sectors:
        all_keys = list(prices.keys())
        candidate_pairs = [
            ("any", a, b)
            for a, b in combinations(all_keys, 2)
        ]
    else:
        candidate_pairs = [
            (sector, a, b)
            for sector, members in SECTORS.items()
            for a, b in combinations(members, 2)
            if a in prices and b in prices
        ]

    if not candidate_pairs:
        sys.exit("[ERROR] No matching symbol pairs found in data/ directory.")

    print(f"Testing {len(candidate_pairs)} candidate pairs "
          f"(p<{args.pvalue}, max_hl={args.max_half_life} bars)...\n")

    all_rows:  list[dict] = []
    pass_rows: list[dict] = []

    for sector, a, b in candidate_pairs:
        log_a, log_b = prices[a].align(prices[b], join="inner")
        if len(log_a) < 30:
            continue

        try:
            _, pvalue, _ = coint(log_a, log_b)
        except (ValueError, np.linalg.LinAlgError) as exc:
            log.warning("coint(%s, %s) failed: %s", a, b, exc)
            continue

        beta   = compute_beta(log_a, log_b)
        spread = log_a - beta * log_b
        hl     = compute_half_life(spread)

        row: dict = {
            "sector": sector, "key_a": a, "key_b": b,
            "pvalue": pvalue, "beta": beta, "half_life": hl, "n": len(log_a),
        }
        all_rows.append(row)

        # Beta sanity: must be in [0.1, 10.0] — a near-zero beta means
        # the hedge ratio is degenerate (spread ≈ single stock)
        beta_ok = 0.1 <= abs(beta) <= 10.0

        if (pvalue <= args.pvalue
                and hl <= args.max_half_life
                and not np.isinf(hl)
                and beta_ok):
            pass_rows.append(row)

    # Verbose: show all p-values sorted
    if args.verbose or not pass_rows:
        all_rows.sort(key=lambda r: r["pvalue"])
        label = ("All pairs" if args.verbose
                 else "Top pairs by p-value (none passed filters)")
        print(f"{label}:")
        print(f"  {'Pair':<40} {'Sector':<10} {'p-val':>8} {'half_life':>12} {'n':>6}")
        print("  " + "-" * 80)
        pass_set = set(id(r) for r in pass_rows)
        for r in all_rows[:20]:
            ea, sa = parse_key(r["key_a"])
            eb, sb = parse_key(r["key_b"])
            pair_str = f"{ea}:{sa}/{eb}:{sb}"
            hl_str = f"{r['half_life']:.1f}" if not np.isinf(r["half_life"]) else "inf"
            marker = " *" if id(r) in pass_set else ""
            print(f"  {pair_str:<40} {r['sector']:<10} {r['pvalue']:8.4f} "
                  f"{hl_str:>12} {r['n']:>6}{marker}")
        print()

        if not pass_rows:
            best_p = all_rows[0]["pvalue"] if all_rows else 1.0
            print(f"[HINT] Best p-value found: {best_p:.4f}")
            if best_p < 0.30:
                print(f"       Try: python3 find_pairs.py --pvalue {best_p + 0.05:.2f} --verbose")
            else:
                print("       Try: python3 find_pairs.py --pvalue 0.20 --all-sectors --verbose")
            return

    # Sort passing pairs by half-life ascending (fastest mean-reversion first)
    pass_rows.sort(key=lambda r: r["half_life"])
    pass_rows = pass_rows[: args.top]

    # --- FIX: build instrument cache once, not per-pair ---
    instrument_cache: dict[str, dict[str, int]] = {}
    if not args.no_tokens and KiteConnect is not None:
        api_key      = os.environ.get("KITE_API_KEY", "")
        access_token = os.environ.get("KITE_ACCESS_TOKEN", "")
        if api_key and access_token:
            kite = KiteConnect(api_key=api_key)
            kite.set_access_token(access_token)
            exchanges = {parse_key(r["key_a"])[0] for r in pass_rows} | \
                        {parse_key(r["key_b"])[0] for r in pass_rows}
            instrument_cache = _build_instrument_cache(kite, exchanges)
        else:
            print("[WARN] KITE_API_KEY / KITE_ACCESS_TOKEN not set; tokens will be 0.")

    print(f"Top {len(pass_rows)} cointegrated pairs (sorted by half-life):")
    print(f"  {'Pair':<40} {'Sector':<10} {'p-val':>8} {'beta':>8} {'half_life':>12}")
    print("  " + "-" * 80)

    out_rows: list[dict] = []
    for r in pass_rows:
        exch_a, sym_a = parse_key(r["key_a"])
        exch_b, sym_b = parse_key(r["key_b"])
        pair_str = f"{exch_a}:{sym_a}/{exch_b}:{sym_b}"
        hl_str   = f"{r['half_life']:.1f}"
        print(f"  {pair_str:<40} {r['sector']:<10} {r['pvalue']:8.4f} "
              f"{r['beta']:8.4f} {hl_str:>12}")

        token_a = get_token(instrument_cache, exch_a, sym_a) or 0
        token_b = get_token(instrument_cache, exch_b, sym_b) or 0

        out_rows.append({
            "token_a":    token_a,
            "exchange_a": exch_a,
            "symbol_a":   sym_a,
            "token_b":    token_b,
            "exchange_b": exch_b,
            "symbol_b":   sym_b,
            "beta":       round(r["beta"], 6),
            "half_life":  round(r["half_life"], 2),
        })

    # Write atomically: write to a temp path, then rename.
    # Avoids truncating the existing pairs.csv on a partial write.
    tmp_path = out_file.with_suffix(".csv.tmp")
    try:
        with open(tmp_path, "w", encoding="utf-8") as f:
            f.write("# Generated by find_pairs.py\n")
            f.write("token_a,exchange_a,symbol_a,token_b,exchange_b,symbol_b,beta,half_life\n")
            for row in out_rows:
                f.write(f"{row['token_a']},{row['exchange_a']},{row['symbol_a']},"
                        f"{row['token_b']},{row['exchange_b']},{row['symbol_b']},"
                        f"{row['beta']},{row['half_life']}\n")
        tmp_path.replace(out_file)
    except OSError as exc:
        tmp_path.unlink(missing_ok=True)
        sys.exit(f"[ERROR] Could not write {out_file}: {exc}")

    print(f"\n-> Written {len(out_rows)} pairs to {out_file}")
    if any(r["token_a"] == 0 or r["token_b"] == 0 for r in out_rows):
        print("[WARN] Some tokens are 0. Fill them manually or set KITE credentials.")


if __name__ == "__main__":
    main()
