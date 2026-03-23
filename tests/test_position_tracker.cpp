// =============================================================================
// PositionTracker unit tests
//
// Critical correctness requirement:
//   P&L formula for SHORT_A_LONG_B must use DIFFERENT close prices than
//   LONG_A_SHORT_B.  This was a real bug found during the code review:
//     LONG_A_SHORT_B close:  sell A at bid_a, buy  B at ask_b
//     SHORT_A_LONG_B close:  buy  A at ask_a, sell B at bid_b
//
// P&L formulas (verified in PositionTracker::close):
//   LONG_A_SHORT_B:  realized = (close_a - entry_a)*qty_a - (close_b - entry_b)*qty_b
//   SHORT_A_LONG_B:  realized = -(close_a - entry_a)*qty_a + (close_b - entry_b)*qty_b
// =============================================================================

#include <cmath>
#include <string>

#include <gtest/gtest.h>

#include "position_tracker.hpp"
#include "types.hpp"

namespace statarb {
namespace {

// ─── 1. active_count ─────────────────────────────────────────────────────────

TEST(PositionTracker, StartsWithZeroActivePositions) {
    PositionTracker pt;
    EXPECT_EQ(pt.active_count(), 0);
}

TEST(PositionTracker, ActiveCountIncrementsOnOpen) {
    PositionTracker pt;
    pt.open("AAA/BBB", PairPosition::LONG_A_SHORT_B,
            100.0, 100.0, 10, 10);
    EXPECT_EQ(pt.active_count(), 1);
    pt.open("CCC/DDD", PairPosition::SHORT_A_LONG_B,
            200.0, 200.0, 5, 5);
    EXPECT_EQ(pt.active_count(), 2);
}

TEST(PositionTracker, ActiveCountDecrementsOnClose) {
    PositionTracker pt;
    pt.open("AAA/BBB", PairPosition::LONG_A_SHORT_B,
            100.0, 100.0, 10, 10);
    pt.close("AAA/BBB", 105.0, 98.0);
    EXPECT_EQ(pt.active_count(), 0);
}

// ─── 2. Unrealized P&L — LONG_A_SHORT_B ─────────────────────────────────────

TEST(PositionTracker, UnrealizedPnlLongAShortB_ArisesAndBFalls) {
    // LONG A at 100, SHORT B at 100, qty=10 each
    // New prices: A=110, B=90
    // Unrealized = (110-100)*10 - (90-100)*10 = 100 + 100 = 200
    PositionTracker pt;
    pt.open("P", PairPosition::LONG_A_SHORT_B, 100.0, 100.0, 10, 10);
    pt.update_prices("P", 110.0, 90.0, 1.0);
    EXPECT_NEAR(pt.unrealized_pnl(), 200.0, 1e-9);
}

TEST(PositionTracker, UnrealizedPnlLongAShortB_ALossAndBGain) {
    // A drops, B rises → loss on both legs
    // Unrealized = (90-100)*10 - (110-100)*10 = -100 - 100 = -200
    PositionTracker pt;
    pt.open("P", PairPosition::LONG_A_SHORT_B, 100.0, 100.0, 10, 10);
    pt.update_prices("P", 90.0, 110.0, 1.0);
    EXPECT_NEAR(pt.unrealized_pnl(), -200.0, 1e-9);
}

// ─── 3. Unrealized P&L — SHORT_A_LONG_B ─────────────────────────────────────

TEST(PositionTracker, UnrealizedPnlShortALongB_AFallsAndBRises) {
    // SHORT A at 100, LONG B at 100, qty=10 each
    // New prices: A=90 (profit on short), B=110 (profit on long)
    // Unrealized = -(90-100)*10 + (110-100)*10 = 100 + 100 = 200
    PositionTracker pt;
    pt.open("P", PairPosition::SHORT_A_LONG_B, 100.0, 100.0, 10, 10);
    pt.update_prices("P", 90.0, 110.0, 1.0);
    EXPECT_NEAR(pt.unrealized_pnl(), 200.0, 1e-9);
}

TEST(PositionTracker, UnrealizedPnlShortALongB_ARisesAndBFalls) {
    // A rises (loss on short), B falls (loss on long) → both negative
    // Unrealized = -(110-100)*10 + (90-100)*10 = -100 - 100 = -200
    PositionTracker pt;
    pt.open("P", PairPosition::SHORT_A_LONG_B, 100.0, 100.0, 10, 10);
    pt.update_prices("P", 110.0, 90.0, 1.0);
    EXPECT_NEAR(pt.unrealized_pnl(), -200.0, 1e-9);
}

// ─── 4. Realized P&L — LONG_A_SHORT_B ────────────────────────────────────────

TEST(PositionTracker, RealizedPnlLongAShortB_ProfitableClose) {
    // Entry: long A at 100, short B at 100 — qty 10 each
    // Close: sell A at bid_a=108, buy B at ask_b=95
    // realized = (108-100)*10 - (95-100)*10 = 80 + 50 = 130
    PositionTracker pt;
    pt.open("P", PairPosition::LONG_A_SHORT_B, 100.0, 100.0, 10, 10);
    double realized = pt.close("P", /*close_a=*/108.0, /*close_b=*/95.0);
    EXPECT_NEAR(realized, 130.0, 1e-9);
    EXPECT_NEAR(pt.realized_pnl(), 130.0, 1e-9);
}

TEST(PositionTracker, RealizedPnlLongAShortB_LossClose) {
    // Entry at 100/100, close at 95/105 → loss
    // realized = (95-100)*10 - (105-100)*10 = -50 - 50 = -100
    PositionTracker pt;
    pt.open("P", PairPosition::LONG_A_SHORT_B, 100.0, 100.0, 10, 10);
    double realized = pt.close("P", 95.0, 105.0);
    EXPECT_NEAR(realized, -100.0, 1e-9);
}

// ─── 5. Realized P&L — SHORT_A_LONG_B (regression for direction bug) ─────────

TEST(PositionTracker, RealizedPnlShortALongB_ProfitableClose) {
    // Entry: short A at bid_a=100 (sold), long B at ask_b=100 (bought) — qty 10
    // Mean reversion: A fell, B rose.
    // Close: buy  A at ask_a=92  (price dropped → profit on short)
    //        sell B at bid_b=108 (price rose   → profit on long)
    //
    // realized = -(92-100)*10 + (108-100)*10 = 80 + 80 = 160
    PositionTracker pt;
    pt.open("P", PairPosition::SHORT_A_LONG_B, 100.0, 100.0, 10, 10);
    double realized = pt.close("P", /*close_a=*/92.0, /*close_b=*/108.0);
    EXPECT_NEAR(realized, 160.0, 1e-9)
        << "SHORT_A_LONG_B close: profit on short A (A fell) + long B (B rose)";
}

TEST(PositionTracker, RealizedPnlShortALongB_LossClose) {
    // A rose, B fell → loss on both legs
    // Close: buy A at 108, sell B at 92
    // realized = -(108-100)*10 + (92-100)*10 = -80 - 80 = -160
    PositionTracker pt;
    pt.open("P", PairPosition::SHORT_A_LONG_B, 100.0, 100.0, 10, 10);
    double realized = pt.close("P", 108.0, 92.0);
    EXPECT_NEAR(realized, -160.0, 1e-9)
        << "SHORT_A_LONG_B close: loss when A rose and B fell";
}

// ─── 6. Direction-aware close prices affect P&L magnitude ────────────────────

TEST(PositionTracker, LongAndShortCloseAtSamePricesGiveMirroredPnl) {
    // Entry at same prices, same quantities.
    // If we close at (close_a=95, close_b=105):
    //   LONG_A:  (95-100)*10 - (105-100)*10 = -50 - 50 = -100
    //   SHORT_A: -(95-100)*10 + (105-100)*10 = +50 + 50 = +100
    PositionTracker pt_long, pt_short;
    pt_long.open ("PL", PairPosition::LONG_A_SHORT_B,  100.0, 100.0, 10, 10);
    pt_short.open("PS", PairPosition::SHORT_A_LONG_B, 100.0, 100.0, 10, 10);

    double pnl_long  = pt_long.close ("PL", 95.0, 105.0);
    double pnl_short = pt_short.close("PS", 95.0, 105.0);

    EXPECT_NEAR(pnl_long,  -100.0, 1e-9);
    EXPECT_NEAR(pnl_short,  100.0, 1e-9);
    EXPECT_NEAR(pnl_long + pnl_short, 0.0, 1e-9)
        << "Opposite positions at same prices must have zero net P&L";
}

// ─── 7. total_pnl = realized + unrealized ────────────────────────────────────

TEST(PositionTracker, TotalPnlCombinesRealizedAndUnrealized) {
    PositionTracker pt;
    // First pair: opened and closed (realized)
    pt.open("P1", PairPosition::LONG_A_SHORT_B, 100.0, 100.0, 10, 10);
    pt.close("P1", 110.0, 100.0);  // realized = 100

    // Second pair: still open (unrealized)
    pt.open("P2", PairPosition::SHORT_A_LONG_B, 100.0, 100.0, 10, 10);
    pt.update_prices("P2", 90.0, 110.0, 1.0);  // unrealized = 200

    EXPECT_NEAR(pt.realized_pnl(),   100.0, 1e-9);
    EXPECT_NEAR(pt.unrealized_pnl(), 200.0, 1e-9);
    EXPECT_NEAR(pt.total_pnl(),      300.0, 1e-9);
}

// ─── 8. gross_exposure ───────────────────────────────────────────────────────

TEST(PositionTracker, GrossExposure) {
    PositionTracker pt;
    // open at entry_price * qty for both legs
    pt.open("P", PairPosition::LONG_A_SHORT_B, 200.0, 150.0, 5, 8);
    // exposure = 200*5 + 150*8 = 1000 + 1200 = 2200
    EXPECT_NEAR(pt.gross_exposure(), 2200.0, 1e-9);
}

// ─── 9. Close on unknown pair_id returns 0 ───────────────────────────────────

TEST(PositionTracker, CloseUnknownPairReturnsZero) {
    PositionTracker pt;
    double pnl = pt.close("NONEXISTENT", 100.0, 100.0);
    EXPECT_DOUBLE_EQ(pnl, 0.0);
}

// ─── 10. Multiple pairs accumulate correctly ─────────────────────────────────

TEST(PositionTracker, MultiplePairsAccumulateRealizedPnl) {
    PositionTracker pt;
    pt.open("P1", PairPosition::LONG_A_SHORT_B, 100.0, 100.0, 10, 10);
    pt.open("P2", PairPosition::LONG_A_SHORT_B, 200.0, 200.0, 5, 5);

    double r1 = pt.close("P1", 110.0, 100.0);  // +100
    double r2 = pt.close("P2", 210.0, 200.0);  // +50

    EXPECT_NEAR(r1, 100.0, 1e-9);
    EXPECT_NEAR(r2,  50.0, 1e-9);
    EXPECT_NEAR(pt.realized_pnl(), 150.0, 1e-9);
    EXPECT_EQ  (pt.active_count(), 0);
}

} // namespace
} // namespace statarb
