# Intraday Statistical Arbitrage Engine

**Intraday statistical arbitrage engine for Indian equities (NSE/BSE), written in C++17 on top of the Zerodha Kite Connect API.**

Trades mean-reverting spread relationships between cointegrated equity pairs. All signal generation, risk management, and order execution live in C++. Python is strictly offline: pair discovery, cointegration testing, and beta estimation only.

---

## Table of Contents

1. [Strategy](#1-strategy)
2. [Architecture](#2-architecture)
3. [Prerequisites](#3-prerequisites)
4. [Installation](#4-installation)
5. [Configuration](#5-configuration)
6. [Pair Selection](#6-pair-selection)
7. [Daily Startup](#7-daily-startup)
8. [Running](#8-running)
9. [Risk Controls](#9-risk-controls)
10. [Expected Performance](#10-expected-performance)
11. [Testing](#11-testing)
12. [Project Structure](#12-project-structure)
13. [Troubleshooting](#13-troubleshooting)
14. [Disclaimer](#14-disclaimer)

---

## 1. Strategy

### Signal

```
spread(t) = log(P_a(t)) − β · log(P_b(t))
z(t)      = (spread(t) − μ) / σ
```

`β` is estimated offline via OLS regression. `μ` and `σ` are maintained with Welford's online algorithm over a ring buffer (O(1) per tick, zero heap allocations after warmup).

### Entry / Exit Rules

| Condition | Action |
|-----------|--------|
| `z < −Z_ENTRY` | Buy A / Sell B (`LONG_A_SHORT_B`) |
| `z > +Z_ENTRY` | Sell A / Buy B (`SHORT_A_LONG_B`) |
| `z > −Z_EXIT` while LONG | Close — profit exit |
| `z < +Z_EXIT` while SHORT | Close — profit exit |
| `|z| > Z_STOPLOSS` | Close — stop-loss |
| `bars_held ≥ MAX_HOLDING_BARS` | Close — max hold time |

Defaults: `Z_ENTRY=2.0`, `Z_EXIT=0.5`, `Z_STOPLOSS=4.0`.

### Position Sizing

```
qty_a = floor( (RISK_PER_PAIR × PORTFOLIO_VALUE) / (σ_spread × ask_a) )
qty_b = round( qty_a × β )
```

---

## 2. Architecture

```
Kite WS ──► TickFeed ──► on_tick() ──► SpreadCalc / ArbEngine
                          (≤50μs)          ↓
                                     exec_queue_
                                          ↓
                                  execution_loop()  ← dedicated thread
                                     RiskManager
                                     OrderManager (REST)
                                     PositionTracker

Background thread: Nifty vol regime refresh (60 min), EOD halt at 15:05 IST
```

`tick_mtx_` is held only during spread math (~5 μs). It is **never** held during REST order calls — tick processing is never blocked by order placement.

| Component | Responsibility |
|-----------|----------------|
| `SpreadCalc` | Ring-buffer Welford z-score |
| `ArbEngine` | Signal generation, position sizing |
| `RiskManager` | Pre-trade guards, daily loss limit, vol regime |
| `OrderManager` | Leg-by-leg LIMIT orders, leg-B rollback on failure |
| `PositionTracker` | Realized/unrealized P&L, gross exposure |
| `PortfolioManager` | Thread orchestration, tick routing, EOD square-off |
| `TickFeed` | Kite WebSocket, auto-reconnect (5 retries, 5 s max) |

---

## 3. Prerequisites

- Linux x86-64 (Ubuntu 22.04+ recommended)
- GCC 11+ / Clang 14+, CMake ≥ 3.14
- OpenSSL, zlib, libuv, libuWS (v0.14)

```bash
sudo apt-get install -y build-essential cmake libssl-dev zlib1g-dev libuv1-dev

# uWS v0.14
git clone https://github.com/uNetworking/uWebSockets.git
cd uWebSockets && make && sudo make install
```

- Active Zerodha account with a [Kite Connect](https://kite.trade/developers) developer app (API key + secret)

---

## 4. Installation

```bash
# Clone this repo and cppkiteconnect as a sibling directory
git clone https://github.com/<you>/IndiStatArb.git
cd ..
git clone https://github.com/zerodhatech/cppkiteconnect.git
cd IndiStatArb

# Build
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
# → build/statarb   (trading engine)
# → build/auth      (daily OAuth helper)
```

### Run tests

```bash
cmake -B build_test -DCMAKE_BUILD_TYPE=Debug
cmake --build build_test --target statarb_tests -j$(nproc)
./build_test/statarb_tests
# [  PASSED  ] 89 tests.
```

---

## 5. Configuration

```bash
cp .env.example .env
$EDITOR .env
```

| Variable | Default | Description |
|----------|---------|-------------|
| `KITE_API_KEY` | — | **Required.** Kite API key |
| `KITE_ACCESS_TOKEN` | — | **Required.** Daily access token (regenerate each morning) |
| `KITE_API_SECRET` | — | Required for `./build/auth` login flow only |
| `PAIRS_CSV` | `pairs.csv` | Path to pairs file |
| `Z_ENTRY` | `2.0` | Entry threshold (std devs) |
| `Z_EXIT` | `0.5` | Profit-exit threshold |
| `Z_STOPLOSS` | `4.0` | Stop-loss threshold |
| `SPREAD_WINDOW` | `60` | Rolling lookback (ticks) |
| `PORTFOLIO_VALUE` | `500000` | Book size in ₹ |
| `RISK_PER_PAIR` | `0.02` | Capital risked per pair (fraction) |
| `MAX_ACTIVE_PAIRS` | `5` | Max concurrent positions |
| `DAILY_LOSS_LIMIT` | `0.02` | Halt if P&L < −2% of book |
| `NIFTY_VOL_THRESHOLD` | `25.0` | Skip entries if Nifty 20d vol > 25% |
| `MIN_SPREAD_RUPEES` | `0.40` | Min ₹ spread to enter |
| `MAX_HOLDING_BARS` | `120` | Force-exit after N ticks |

**pairs.csv format:**

```
token_a,exchange_a,symbol_a,token_b,exchange_b,symbol_b,beta,half_life
884737,NSE,TATASTEEL,1346049,BSE,TATASTEEL,1.0,18.5
2953217,NSE,TCS,408065,NSE,INFY,1.12,31.7
```

Find instrument tokens:

```bash
python3 python/fetch_historical.py --find-token NSE:TATASTEEL
```

---

## 6. Pair Selection

```bash
# Download historical OHLCV data
python3 python/fetch_historical.py \
    --symbols NSE:TATASTEEL NSE:JSWSTEEL NSE:TCS NSE:INFY \
    --interval 5minute --days 180 --out data/

# Run cointegration screen (Engle-Granger + Johansen)
python3 python/find_pairs.py \
    --data-dir data/ --pvalue 0.05 \
    --min-half-life 5 --max-half-life 80 \
    --out pairs_candidates.csv
```

Good pair criteria: EG p-value < 0.05, Hurst exponent < 0.5, half-life 10–60 bars, in-sample Sharpe > 1.5. **Re-screen monthly** — cointegration relationships decay.

---

## 7. Daily Startup

Kite access tokens expire at midnight.

```bash
# Generate fresh token
./build/auth
# → prints ACCESS_TOKEN=xxxxxxxx

# Update .env and start
sed -i "s/^KITE_ACCESS_TOKEN=.*/KITE_ACCESS_TOKEN=xxxxxxxx/" .env
./build/statarb
```

One-liner:

```bash
TOKEN=$(./build/auth --print-token) && \
  sed -i "s/^KITE_ACCESS_TOKEN=.*/KITE_ACCESS_TOKEN=${TOKEN}/" .env && \
  ./build/statarb
```

---

## 8. Running

### Foreground

```bash
./build/statarb 2>&1 | tee -a logs/$(date +%Y-%m-%d).log
```

### systemd (recommended for live trading)

```ini
# /etc/systemd/system/statarb.service
[Unit]
Description=IndiStatArb Engine
After=network.target

[Service]
Type=simple
User=trader
WorkingDirectory=/home/trader/IndiStatArb
ExecStart=/home/trader/IndiStatArb/build/statarb
Restart=no
StandardOutput=append:/home/trader/IndiStatArb/logs/statarb.log
StandardError=append:/home/trader/IndiStatArb/logs/statarb.log
Environment=KITE_ACCESS_TOKEN=<today_token>

[Install]
WantedBy=multi-user.target
```

### Graceful shutdown

`Ctrl+C` or `SIGTERM` → halts new entries → drains exec queue → squares off all open positions via MARKET orders → logs final P&L → exits.

---

## 9. Risk Controls

| Guard | Trigger | Effect |
|-------|---------|--------|
| Halted flag | Manual / daily loss limit | Blocks new entries; CLOSE always passes |
| Trading hours | Outside 09:20–15:10 IST | Blocks new entries |
| Daily loss limit | P&L < −(DAILY_LOSS_LIMIT × PORTFOLIO_VALUE) | Auto-halts engine |
| Regime filter | Nifty 20d vol > NIFTY_VOL_THRESHOLD | Blocks new entries; refreshed hourly |
| Max active pairs | active_count ≥ MAX_ACTIVE_PAIRS | Blocks new entries |
| Broken pair | Set after stop-loss | Blocks that pair for the session |
| Z-score circuit breaker | `|z| > Z_STOPLOSS` at entry | Blocks extreme-z entries |
| Tick staleness | Leg tick > 5 s old | Skips pair |
| Exec-in-flight | Signal queued, not yet filled | Prevents duplicate entries |
| EOD force-exit | 15:05 IST | Halts new entries, squares off at 15:25 |
| Leg-B rollback | Leg B order fails | Cancels Leg A to keep book flat |

---

## 10. Expected Performance

> **Directional estimates only. Not a guarantee. Run walk-forward backtests on your specific pairs before deploying real capital.**

| Pair type | Win rate | Daily P&L / pair | Approx. annual Sharpe |
|-----------|----------|------------------|-----------------------|
| Cross-exchange (NSE/BSE same stock) | 65–80% | ₹500–₹1,500 | 2.0–4.0 |
| Sector cross-name (e.g. TCS/INFY) | 55–70% | ₹1,000–₹4,000 | 1.2–2.5 |

**₹5L book, 5 pairs, base-case defaults:** estimated 3–6% monthly return before taxes and slippage.

Key transaction costs: STT 0.025% (sell side), exchange charges ~0.00335%/leg, Zerodha flat ₹20/order intraday. At ₹15k notional, round-trip brokerage is ~₹10 — largely negligible.

### When it stops working

- Cointegration breaks → `broken` flag fires repeatedly → re-screen pairs
- Nifty vol > 25% → regime filter halts entries by design
- Stale access token → engine fails to connect at startup

---

## 11. Testing

89 unit tests across 5 suites, < 1 second total runtime.

| Suite | Tests | Coverage |
|-------|-------|----------|
| `SpreadCalc` | 15 | 100% |
| `ArbEngine` | 16 | 100% |
| `PositionTracker` | 16 | 100% |
| `RiskManager` | 19 | 100% (testable lines) |
| `Config` | 22 | 97% |

`order_manager`, `portfolio_manager`, `tick_feed`, and `main` are integration boundaries (live Kite API). They are not unit-tested.

---

## 12. Project Structure

```
IndiStatArb/
├── src/
│   ├── main.cpp               # Entry point
│   ├── config.cpp             # .env + pairs.csv loader
│   ├── spread_calc.cpp        # Welford ring-buffer z-score
│   ├── arb_engine.cpp         # Signal generation, position sizing
│   ├── order_manager.cpp      # Kite REST LIMIT orders
│   ├── portfolio_manager.cpp  # Thread orchestration, tick routing
│   ├── position_tracker.cpp   # P&L accounting
│   ├── risk_manager.cpp       # Pre-trade guards, regime filter
│   ├── tick_feed.cpp          # Kite WebSocket subscriber
│   └── log.cpp                # Thread-safe ISO-8601 logger
├── include/                   # Header files
├── tests/                     # GoogleTest unit tests
├── python/
│   ├── fetch_historical.py    # Download OHLCV data
│   └── find_pairs.py          # Cointegration screen
├── auth.cpp                   # Daily OAuth token helper
├── CMakeLists.txt
├── .env.example
└── pairs.csv.example
```

---

## 13. Troubleshooting

| Symptom | Cause | Fix |
|---------|-------|-----|
| `Required env var not set: KITE_ACCESS_TOKEN` | Token expired or missing | Run `./build/auth`, update `.env` |
| `Cannot open pairs file` | Wrong path | Run from project root; check `PAIRS_CSV` |
| WebSocket connects then closes | Invalid/expired token | Regenerate token |
| Orders placed, never fill | Stale bid/ask at order time | Widen limit price by one tick or use IOC |
| Engine halts after first trade | Daily loss limit hit | Check `DAILY_LOSS_LIMIT`; first trade may have been a large stop-loss |
| z-score never reaches `Z_ENTRY` | `SPREAD_WINDOW` too large for pair's half-life | Set `SPREAD_WINDOW` ≈ 2–4× half-life |

---

## 14. Disclaimer

This software is provided for **educational and research purposes only**. Trading involves significant risk of loss. The software interacts with live brokerage accounts and **can place real orders and incur real losses**. You are solely responsible for all financial outcomes. Always test with paper trading before deploying real capital. Ensure compliance with SEBI regulations and your broker's terms of service.

---

*Built with [cppkiteconnect](https://github.com/zerodhatech/cppkiteconnect) · Zerodha Kite Connect API*
