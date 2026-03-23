// =============================================================================
// ArbEngine unit tests
//
// State machine being tested:
//   FLAT ──[z < -z_entry]──► LONG_A_SHORT_B   (buy A, sell B)
//   FLAT ──[z > +z_entry]──► SHORT_A_LONG_B   (sell A, buy B)
//   LONG_A_SHORT_B ──[z > -z_exit]──► FLAT    (profit exit)
//   LONG_A_SHORT_B ──[z < -z_stoploss]──► FLAT (stop-loss)
//   SHORT_A_LONG_B ──[z < +z_exit]──► FLAT    (profit exit)
//   SHORT_A_LONG_B ──[z > +z_stoploss]──► FLAT (stop-loss)
//
// Strategy for forcing z-score to specific values without needing long warmup:
//   - Use window=3 (fast warmup)
//   - Warmup with pa=pb=1000 → spread≈0, sigma floored at 1e-8
//   - After warmup, ANY price deviation gives |z| >> z_stoploss
//   - Use pa >> pb to get z >> +z_entry (SHORT_A)
//   - Use pa << pb to get z << -z_entry (LONG_A)
//   - Use pa = pb to revert z back to ≈0 (exit)
// =============================================================================

#include <cmath>
#include <gtest/gtest.h>

#include "arb_engine.hpp"
#include "config.hpp"
#include "types.hpp"

namespace statarb {
namespace {

// ─── helpers ─────────────────────────────────────────────────────────────────

Config make_cfg() {
    Config c;
    c.api_key           = "test";
    c.access_token      = "test";
    c.spread_window     = 30;        // window=30 → single outlier gives |z|=(N-1)/√N≈5.3
    c.z_entry           = 2.0;
    c.z_exit            = 0.5;
    c.z_stoploss        = 4.0;
    c.risk_per_pair     = 0.02;
    c.portfolio_value   = 500000.0;
    c.min_spread_rupees = 0.01;      // near-zero to avoid blocking test signals
    c.max_active_pairs  = 10;
    c.daily_loss_limit  = 0.02;
    c.max_holding_bars  = 120;
    return c;
}

PairState make_pair(const Config& cfg,
                    int32_t token_a = 1001, int32_t token_b = 1002) {
    PairState ps;
    ps.cfg.token_a    = token_a;
    ps.cfg.exchange_a = "NSE";
    ps.cfg.symbol_a   = "AAA";
    ps.cfg.token_b    = token_b;
    ps.cfg.exchange_b = "NSE";
    ps.cfg.symbol_b   = "BBB";
    ps.cfg.beta       = 1.0;
    ps.spread.window  = cfg.spread_window;
    return ps;
}

kiteconnect::tick make_tick(int32_t token, double bid, double ask) {
    kiteconnect::tick t;
    t.instrumentToken = token;
    t.lastPrice       = (bid + ask) / 2.0;
    kiteconnect::depthWS b, a;
    b.price = bid; a.price = ask;
    t.marketDepth.buy.push_back(b);
    t.marketDepth.sell.push_back(a);
    return t;
}

// Warm up with neutral pa≈pb so spread≈0 and sigma hits the 1e-8 floor.
// After warmup, ANY price divergence produces |z| >> z_stoploss.
void warmup(ArbEngine& eng, PairState& state,
            double pa = 1000.0, double pb = 1000.0) {
    for (int i = 0; i < state.spread.window; ++i) {
        auto ta = make_tick(state.cfg.token_a, pa - 0.5, pa + 0.5);
        auto tb = make_tick(state.cfg.token_b, pb - 0.5, pb + 0.5);
        eng.on_tick(state, ta, tb);
    }
}

// Push a tick pair where A is much cheaper than B (z << -z_entry → LONG_A).
TradingSignal push_low_a(ArbEngine& eng, PairState& state,
                         double pa = 970.0, double pb = 1000.0) {
    auto ta = make_tick(state.cfg.token_a, pa - 0.5, pa + 0.5);
    auto tb = make_tick(state.cfg.token_b, pb - 0.5, pb + 0.5);
    return eng.on_tick(state, ta, tb);
}

// Push a tick pair where A is much more expensive than B (z >> +z_entry → SHORT_A).
TradingSignal push_high_a(ArbEngine& eng, PairState& state,
                          double pa = 1030.0, double pb = 1000.0) {
    auto ta = make_tick(state.cfg.token_a, pa - 0.5, pa + 0.5);
    auto tb = make_tick(state.cfg.token_b, pb - 0.5, pb + 0.5);
    return eng.on_tick(state, ta, tb);
}

// Push a tick pair with pa≈pb so spread reverts to near mean (z ≈ 0 → exit).
TradingSignal push_neutral(ArbEngine& eng, PairState& state,
                           double pa = 1000.0, double pb = 1000.0) {
    auto ta = make_tick(state.cfg.token_a, pa - 0.5, pa + 0.5);
    auto tb = make_tick(state.cfg.token_b, pb - 0.5, pb + 0.5);
    return eng.on_tick(state, ta, tb);
}

using Action = TradingSignal::Action;

// ─── 1. Warmup gate ───────────────────────────────────────────────────────────

TEST(ArbEngine, NoSignalDuringWarmup) {
    Config cfg    = make_cfg();
    ArbEngine eng(cfg);
    PairState ps  = make_pair(cfg);

    // Push window-1 ticks with extreme prices — must still be silent
    for (int i = 0; i < cfg.spread_window - 1; ++i) {
        auto ta = make_tick(ps.cfg.token_a, 500.0, 501.0);  // price crashed
        auto tb = make_tick(ps.cfg.token_b, 999.5, 1000.5);
        auto sig = eng.on_tick(ps, ta, tb);
        EXPECT_EQ(sig.action, Action::NONE)
            << "Must not generate signal during warmup (tick " << i << ")";
    }
}

// ─── 2. Entry signals ────────────────────────────────────────────────────────

TEST(ArbEngine, OpenLongAWhenAIsCheap) {
    Config cfg    = make_cfg();
    ArbEngine eng(cfg);
    PairState ps  = make_pair(cfg);
    warmup(eng, ps);

    auto sig = push_low_a(eng, ps);

    EXPECT_EQ(sig.action, Action::OPEN_LONG_A)
        << "Cheap A relative to B must trigger OPEN_LONG_A";
    EXPECT_GT(sig.quantity_a, 0);
    EXPECT_GT(sig.quantity_b, 0);
    EXPECT_GT(sig.ask_a, 0.0);  // buy A at ask
    EXPECT_GT(sig.bid_b, 0.0);  // sell B at bid
}

TEST(ArbEngine, OpenShortAWhenAIsExpensive) {
    Config cfg    = make_cfg();
    ArbEngine eng(cfg);
    PairState ps  = make_pair(cfg);
    warmup(eng, ps);

    auto sig = push_high_a(eng, ps);

    EXPECT_EQ(sig.action, Action::OPEN_SHORT_A)
        << "Expensive A relative to B must trigger OPEN_SHORT_A";
    EXPECT_GT(sig.quantity_a, 0);
    EXPECT_GT(sig.quantity_b, 0);
    EXPECT_GT(sig.bid_a, 0.0);  // sell A at bid
    EXPECT_GT(sig.ask_b, 0.0);  // buy B at ask
}

TEST(ArbEngine, NeutralZScoreProducesNoEntrySignal) {
    Config cfg    = make_cfg();
    ArbEngine eng(cfg);
    PairState ps  = make_pair(cfg);
    warmup(eng, ps);

    // pa == pb → spread near mean (0) → z ≈ 0 → no signal
    auto sig = push_neutral(eng, ps);
    EXPECT_EQ(sig.action, Action::NONE)
        << "Neutral spread must not trigger an entry";
}

// ─── 3. No entry when already positioned ─────────────────────────────────────

TEST(ArbEngine, NoNewEntrySignalWhenAlreadyLong) {
    Config cfg    = make_cfg();
    ArbEngine eng(cfg);
    PairState ps  = make_pair(cfg);
    warmup(eng, ps);

    // Open LONG_A position
    push_low_a(eng, ps);
    ps.position = PairPosition::LONG_A_SHORT_B;  // simulate order fill

    // Push another extreme low — should not return another OPEN signal
    auto sig = push_low_a(eng, ps);
    EXPECT_NE(sig.action, Action::OPEN_LONG_A)
        << "Must not re-enter when already long";
    EXPECT_NE(sig.action, Action::OPEN_SHORT_A);
}

// ─── 4. Exit signals — LONG_A_SHORT_B ────────────────────────────────────────

TEST(ArbEngine, CloseLongAOnMeanReversion) {
    Config cfg    = make_cfg();
    ArbEngine eng(cfg);
    PairState ps  = make_pair(cfg);
    warmup(eng, ps);

    // Enter long
    push_low_a(eng, ps);
    ps.position  = PairPosition::LONG_A_SHORT_B;
    ps.quantity_a = 10; ps.quantity_b = 10;

    // Prices revert: pa ≈ pb → spread near 0 → z > -z_exit → CLOSE
    auto sig = push_neutral(eng, ps);
    EXPECT_EQ(sig.action, Action::CLOSE)
        << "Mean reversion must close LONG_A_SHORT_B";
}

TEST(ArbEngine, StoplossLongA) {
    Config cfg    = make_cfg();
    ArbEngine eng(cfg);
    PairState ps  = make_pair(cfg);
    warmup(eng, ps);

    push_low_a(eng, ps);
    ps.position  = PairPosition::LONG_A_SHORT_B;
    ps.quantity_a = 10; ps.quantity_b = 10;

    // Diverge further: A drops even more → z << -z_stoploss → CLOSE (stoploss)
    auto sig = push_low_a(eng, ps, /*pa=*/800.0, /*pb=*/1000.0);
    EXPECT_EQ(sig.action, Action::CLOSE)
        << "Extreme divergence must trigger stoploss on LONG_A_SHORT_B";
}

// ─── 5. Exit signals — SHORT_A_LONG_B ────────────────────────────────────────

TEST(ArbEngine, CloseShortAOnMeanReversion) {
    Config cfg    = make_cfg();
    ArbEngine eng(cfg);
    PairState ps  = make_pair(cfg);
    warmup(eng, ps);

    push_high_a(eng, ps);
    ps.position  = PairPosition::SHORT_A_LONG_B;
    ps.quantity_a = 10; ps.quantity_b = 10;

    auto sig = push_neutral(eng, ps);
    EXPECT_EQ(sig.action, Action::CLOSE)
        << "Mean reversion must close SHORT_A_LONG_B";
}

TEST(ArbEngine, StoplossShortA) {
    Config cfg    = make_cfg();
    ArbEngine eng(cfg);
    PairState ps  = make_pair(cfg);
    warmup(eng, ps);

    push_high_a(eng, ps);
    ps.position  = PairPosition::SHORT_A_LONG_B;
    ps.quantity_a = 10; ps.quantity_b = 10;

    // A keeps rising → z >> +z_stoploss → CLOSE
    auto sig = push_high_a(eng, ps, /*pa=*/1200.0, /*pb=*/1000.0);
    EXPECT_EQ(sig.action, Action::CLOSE)
        << "Extreme divergence must trigger stoploss on SHORT_A_LONG_B";
}

// ─── 6. Broken pair guard ─────────────────────────────────────────────────────

TEST(ArbEngine, BrokenPairProducesNoSignal) {
    Config cfg    = make_cfg();
    ArbEngine eng(cfg);
    PairState ps  = make_pair(cfg);
    ps.broken     = true;
    warmup(eng, ps);

    auto sig = push_low_a(eng, ps);
    EXPECT_EQ(sig.action, Action::NONE)
        << "Broken pair must produce no signal";

    sig = push_high_a(eng, ps);
    EXPECT_EQ(sig.action, Action::NONE);
}

// ─── 7. Min spread rupees filter ─────────────────────────────────────────────

TEST(ArbEngine, MinSpreadFilterBlocksEntry) {
    Config cfg = make_cfg();
    cfg.min_spread_rupees = 1000.0;   // impossibly large threshold
    ArbEngine eng(cfg);
    PairState ps = make_pair(cfg);
    warmup(eng, ps);

    auto sig = push_low_a(eng, ps);
    EXPECT_EQ(sig.action, Action::NONE)
        << "min_spread_rupees filter must block entry when threshold is huge";
}

// ─── 8. Position sizing ───────────────────────────────────────────────────────

TEST(ArbEngine, PositionSizingIsPositive) {
    Config cfg    = make_cfg();
    ArbEngine eng(cfg);
    PairState ps  = make_pair(cfg);
    warmup(eng, ps);

    auto sig = push_low_a(eng, ps);
    if (sig.action == Action::OPEN_LONG_A) {
        EXPECT_GE(sig.quantity_a, 1);
        EXPECT_GE(sig.quantity_b, 1);
    }
}

TEST(ArbEngine, PositionSizingBetaHedge) {
    // With beta = 2.0, qty_b should be ≈ 2 * qty_a (rounded)
    Config cfg    = make_cfg();
    ArbEngine eng(cfg);
    PairState ps  = make_pair(cfg);
    ps.cfg.beta   = 2.0;
    warmup(eng, ps);

    auto sig = push_low_a(eng, ps);
    if (sig.action == Action::OPEN_LONG_A && sig.quantity_a > 0) {
        double ratio = static_cast<double>(sig.quantity_b) / sig.quantity_a;
        EXPECT_NEAR(ratio, 2.0, 0.6)  // within ±0.6 due to rounding
            << "qty_b should be ≈ beta * qty_a";
    }
}

// ─── 9. Prices in signal ─────────────────────────────────────────────────────

TEST(ArbEngine, LongASignalCarriesBidAsk) {
    Config cfg    = make_cfg();
    ArbEngine eng(cfg);
    PairState ps  = make_pair(cfg);
    warmup(eng, ps);

    // pa = 970, bid=969.5, ask=970.5
    auto sig = push_low_a(eng, ps, 970.0, 1000.0);
    if (sig.action == Action::OPEN_LONG_A) {
        EXPECT_NEAR(sig.ask_a, 970.5, 1e-6)   // buy A at ask
            << "OPEN_LONG_A: ask_a should match constructed tick";
        EXPECT_NEAR(sig.bid_b, 999.5, 1e-6)   // sell B at bid
            << "OPEN_LONG_A: bid_b should match constructed tick";
    }
}

TEST(ArbEngine, ShortASignalCarriesBidAsk) {
    Config cfg    = make_cfg();
    ArbEngine eng(cfg);
    PairState ps  = make_pair(cfg);
    warmup(eng, ps);

    // pa = 1030, bid=1029.5, ask=1030.5
    auto sig = push_high_a(eng, ps, 1030.0, 1000.0);
    if (sig.action == Action::OPEN_SHORT_A) {
        EXPECT_NEAR(sig.bid_a, 1029.5, 1e-6)  // sell A at bid
            << "OPEN_SHORT_A: bid_a should match constructed tick";
        EXPECT_NEAR(sig.ask_b, 1000.5, 1e-6)  // buy B at ask
            << "OPEN_SHORT_A: ask_b should match constructed tick";
    }
}

// ─── 10. Fallback to lastPrice when depth is empty ───────────────────────────

TEST(ArbEngine, FallsBackToLastPriceWhenDepthEmpty) {
    Config cfg    = make_cfg();
    ArbEngine eng(cfg);
    PairState ps  = make_pair(cfg);
    warmup(eng, ps);

    // Create a tick with empty market depth (only lastPrice set)
    kiteconnect::tick ta, tb;
    ta.instrumentToken = ps.cfg.token_a;
    ta.lastPrice = 800.0;  // no depth — should use this as both bid and ask
    tb.instrumentToken = ps.cfg.token_b;
    tb.lastPrice = 1000.0;
    // marketDepth is empty (default constructed)

    // Should not crash; spread = log(800) - log(1000) should be computed
    EXPECT_NO_THROW(eng.on_tick(ps, ta, tb));
}

} // namespace
} // namespace statarb
