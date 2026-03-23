#pragma once

#include <mutex>
#include <string>

#include "kitepp.hpp"
#include "config.hpp"
#include "types.hpp"

namespace statarb {

// Result of a two-leg order placement
struct LegOrderResult {
    std::string order_id_a;
    std::string order_id_b;
    bool        success    = false;
    std::string error;
};

// Thread-safe wrapper around kiteconnect::kite for order placement.
// Fires both legs as fast as the network allows — no artificial sleep.
// Handles exception translation and atomic two-leg placement with
// automatic cancellation on partial failure.
class OrderManager {
  public:
    explicit OrderManager(const Config& cfg);

    // Place both legs atomically.
    // OPEN_LONG_A:  BUY A at ask_a, SELL B at bid_b
    // OPEN_SHORT_A: SELL A at bid_a, BUY B at ask_b
    // CLOSE (LONG_A_SHORT_B): SELL A at bid_a, BUY B at ask_b
    // CLOSE (SHORT_A_LONG_B): BUY A at ask_a, SELL B at bid_b
    [[nodiscard]] LegOrderResult open_long_a(const PairState& state, const TradingSignal& sig);
    [[nodiscard]] LegOrderResult open_short_a(const PairState& state, const TradingSignal& sig);
    [[nodiscard]] LegOrderResult close_long_a(const PairState& state, const TradingSignal& sig);
    [[nodiscard]] LegOrderResult close_short_a(const PairState& state, const TradingSignal& sig);

    // Cancel a single order (best-effort)
    void cancel(const std::string& order_id);

    // Square off all open positions at market price (end-of-day)
    void square_off_all(const std::vector<PairState>& pairs);

  private:
    // Caller must hold mtx_.
    std::string place_limit(const std::string& exchange,
                             const std::string& symbol,
                             const std::string& transaction_type,
                             int quantity,
                             double price);

    kiteconnect::kite kite_;
    const Config& cfg_;
    mutable std::mutex mtx_;
};

} // namespace statarb
