#pragma once

#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "types.hpp"

namespace statarb {

class PositionTracker {
  public:
    // Record opening of a pair position
    void open(const std::string& pair_id,
              PairPosition direction,
              double price_a, double price_b,
              int qty_a, int qty_b);

    // Update unrealized P&L with latest prices
    void update_prices(const std::string& pair_id,
                       double price_a, double price_b,
                       double beta);

    // Record close of a position and compute realized P&L
    double close(const std::string& pair_id,
                 double close_price_a, double close_price_b);

    // Returns total unrealized + realized P&L
    double total_pnl() const;
    double realized_pnl() const;
    double unrealized_pnl() const;
    double gross_exposure() const;
    int    active_count() const;

  private:
    struct PosRecord {
        PairPosition direction;
        double entry_price_a;
        double entry_price_b;
        int    qty_a;
        int    qty_b;
        double beta;
        double unrealized_pnl = 0.0;
    };

    mutable std::mutex mtx_;
    std::unordered_map<std::string, PosRecord> positions_;
    double realized_pnl_ = 0.0;
};

} // namespace statarb
