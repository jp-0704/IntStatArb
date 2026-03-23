#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace statarb {

// ---------------------------------------------------------------------------
// Pair configuration (loaded from pairs.csv)
// ---------------------------------------------------------------------------
struct PairConfig {
    uint32_t    token_a;          // e.g. NSE instrument token
    std::string exchange_a;       // "NSE"
    std::string symbol_a;         // e.g. "TATASTEEL"
    uint32_t    token_b;          // e.g. BSE instrument token
    std::string exchange_b;       // "BSE"
    std::string symbol_b;         // e.g. "TATASTEEL"
    double      beta         = 1.0;  // cointegrating vector: spread = log(P_a) - beta*log(P_b)
    double      half_life    = 60.0; // Ornstein-Uhlenbeck half-life in 5-min bars
};

// ---------------------------------------------------------------------------
// Rolling spread statistics
// ---------------------------------------------------------------------------
struct SpreadState {
    int    window   = 60;         // lookback window (bars)
    double spread   = 0.0;        // current spread value
    double mu       = 0.0;        // rolling mean
    double sigma    = 1.0;        // rolling std deviation
    double z_score  = 0.0;        // (spread - mu) / sigma
    int    bars_held = 0;         // 5-min bars in current position
    int    last_bar_epoch5 = 0;  // floor(unix_seconds / 300) at last bar boundary

    // Welford online algorithm accumulators
    double wf_mean   = 0.0;
    double wf_m2     = 0.0;
    int    wf_count  = 0;         // elements currently in ring (also Welford count)

    // Pre-allocated ring buffer (no heap allocs after first tick).
    // Lazy-initialised to `window` elements by SpreadCalc::update on first call.
    std::vector<double> ring_buf;
    int                 rb_head = 0;  // index of oldest element
};

// ---------------------------------------------------------------------------
// Current position state for one pair
// ---------------------------------------------------------------------------
enum class PairPosition { FLAT, LONG_A_SHORT_B, SHORT_A_LONG_B };

inline std::string position_to_str(PairPosition p) {
    switch (p) {
        case PairPosition::LONG_A_SHORT_B:  return "LONG_A_SHORT_B";
        case PairPosition::SHORT_A_LONG_B:  return "SHORT_A_LONG_B";
        default:                            return "FLAT";
    }
}

// ---------------------------------------------------------------------------
// Full state for one active pair
// ---------------------------------------------------------------------------
struct PairState {
    PairConfig    cfg;
    SpreadState   spread;
    PairPosition  position     = PairPosition::FLAT;

    std::string   order_id_a;
    std::string   order_id_b;
    int           quantity_a   = 0;
    int           quantity_b   = 0;
    double        entry_spread = 0.0;
    double        entry_price_a = 0.0;
    double        entry_price_b = 0.0;
    double        unrealized_pnl = 0.0;

    // True once we have had at least one tick for each leg
    bool          has_tick_a   = false;
    bool          has_tick_b   = false;

    // Broken pair: do not trade for rest of session (|z| > Z_STOPLOSS)
    bool          broken          = false;

    // Set to true when a signal has been queued for execution.
    // Prevents duplicate signals from being enqueued for the same pair
    // before the first one is processed and position state is updated.
    bool          exec_in_flight  = false;
};

// ---------------------------------------------------------------------------
// Signal produced by the arb engine for one pair
// ---------------------------------------------------------------------------
struct TradingSignal {
    enum class Action { NONE, OPEN_LONG_A, OPEN_SHORT_A, CLOSE };

    Action  action       = Action::NONE;
    double  z_score      = 0.0;
    double  bid_a        = 0.0;  // best bid of leg A
    double  ask_a        = 0.0;  // best ask of leg A
    double  bid_b        = 0.0;
    double  ask_b        = 0.0;
    int     quantity_a   = 0;
    int     quantity_b   = 0;
};

// ---------------------------------------------------------------------------
// Risk constants (all overridable via .env)
// ---------------------------------------------------------------------------
constexpr double DEFAULT_Z_ENTRY      =  2.0;
constexpr double DEFAULT_Z_EXIT       =  0.5;
constexpr double DEFAULT_Z_STOPLOSS   =  4.0;
constexpr double DEFAULT_RISK_PER_PAIR = 0.02;   // 2% of portfolio per pair
constexpr double MIN_SPREAD_RUPEES    =  0.40;    // minimum spread to enter (₹)
constexpr int    MAX_HOLDING_BARS     = 120;      // force-exit after 10 hours (120 * 5min)

} // namespace statarb
