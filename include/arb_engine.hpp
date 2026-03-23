#pragma once

#include "config.hpp"
#include "spread_calc.hpp"
#include "types.hpp"

#include "kitepp.hpp"

namespace statarb {

// Per-pair state machine.
// Consumes latest ticks for both legs and produces a TradingSignal.
class ArbEngine {
  public:
    explicit ArbEngine(const Config& cfg);

    // Called whenever a new tick arrives for either leg of a pair.
    // tick_a and tick_b must be the most recent ticks for each leg.
    // Returns a signal; action == NONE means no trade needed.
    [[nodiscard]] TradingSignal on_tick(PairState& state,
                          const kiteconnect::tick& tick_a,
                          const kiteconnect::tick& tick_b) const;

  private:
    // Compute best bid/ask from market depth. Returns last price if depth is empty.
    static double best_bid(const kiteconnect::tick& t);
    static double best_ask(const kiteconnect::tick& t);
    static double mid(const kiteconnect::tick& t);

    // Compute position size for leg A given spread volatility and price.
    int size_quantity(double sigma_spread,
                      double price_a,
                      double risk_per_pair,
                      double portfolio_value) const;

    [[nodiscard]] TradingSignal check_entry(const PairState& state,
                              const kiteconnect::tick& tick_a,
                              const kiteconnect::tick& tick_b) const;

    [[nodiscard]] TradingSignal check_exit(const PairState& state,
                             const kiteconnect::tick& tick_a,
                             const kiteconnect::tick& tick_b) const;

    const Config& cfg_;
    SpreadCalc    calc_;
};

} // namespace statarb
