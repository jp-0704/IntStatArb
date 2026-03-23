#pragma once

#include <atomic>
#include <chrono>
#include <string>

#include "kitepp.hpp"
#include "config.hpp"
#include "position_tracker.hpp"
#include "types.hpp"

namespace statarb {

class RiskManager {
  public:
    explicit RiskManager(const Config& cfg);

    // Pre-trade check: returns true if signal is safe to act on.
    // NOTE: may set halted_ = true as a side effect when daily loss limit is
    // breached.  halted_ is mutable so this is valid on a const instance.
    bool pre_trade_ok(const PairState& state,
                      const TradingSignal& signal,
                      const PositionTracker& tracker) const;

    // True during NSE/BSE trading hours: 09:20 – 15:10 IST
    bool is_trading_hours() const;

    // True if Nifty 20-day realized vol is below threshold
    bool regime_ok() const { return regime_ok_.load(); }

    // Must be called at startup and periodically (e.g. every 1hr)
    void refresh_regime(kiteconnect::kite& kite);

    // Force disable all new entries (e.g. at 15:05)
    void set_halted(bool halted) { halted_.store(halted); }
    bool is_halted() const { return halted_.load(); }

    // Pure vol formula — extracted for unit testing.
    // closes: chronological close prices.  window: max look-back (clamped to n-1).
    // Returns annualized realized vol in percent (e.g. 18.5 means 18.5%).
    // Returns 0.0 when fewer than 2 closes are provided.
    static double compute_annualized_vol(const std::vector<double>& closes,
                                         int window = 20);

  private:
    const Config& cfg_;
    std::atomic<bool> regime_ok_{true};
    // mutable: pre_trade_ok() is logically const but may auto-halt on daily
    // loss limit breach without requiring a const_cast.
    mutable std::atomic<bool> halted_{false};
};

} // namespace statarb
