#pragma once

#include "types.hpp"

namespace statarb {

// Pure stateless helper — updates a SpreadState in-place given new prices.
// Uses Welford's online algorithm for rolling mean/variance.
class SpreadCalc {
  public:
    // Compute new spread and z-score from the latest bid/ask mid-prices.
    // price_a and price_b are mid-prices: (bid + ask) / 2.
    // Modifies state in-place. Returns updated reference for convenience.
    static SpreadState& update(SpreadState& state, double price_a, double price_b, double beta);

  private:
    // Add a new spread value to the rolling window.
    static void push(SpreadState& state, double new_spread);
};

} // namespace statarb
