#include "position_tracker.hpp"
#include "log.hpp"

#include <cmath>
#include <stdexcept>

namespace statarb {

void PositionTracker::open(const std::string& pair_id,
                            PairPosition direction,
                            double price_a, double price_b,
                            int qty_a, int qty_b) {
    std::lock_guard<std::mutex> lk(mtx_);
    PosRecord rec;
    rec.direction     = direction;
    rec.entry_price_a = price_a;
    rec.entry_price_b = price_b;
    rec.qty_a         = qty_a;
    rec.qty_b         = qty_b;
    rec.beta          = (qty_a > 0) ? static_cast<double>(qty_b) / qty_a : 1.0;
    positions_[pair_id] = rec;
    log_info("position_tracker", "opened " + pair_id +
             " dir=" + position_to_str(direction) +
             " qty_a=" + std::to_string(qty_a) +
             " qty_b=" + std::to_string(qty_b));
}

void PositionTracker::update_prices(const std::string& pair_id,
                                     double price_a, double price_b,
                                     double /*beta*/) {
    std::lock_guard<std::mutex> lk(mtx_);
    auto it = positions_.find(pair_id);
    if (it == positions_.end()) return;

    PosRecord& rec = it->second;
    double pnl_a = (price_a - rec.entry_price_a) * rec.qty_a;
    double pnl_b = (price_b - rec.entry_price_b) * rec.qty_b;

    if (rec.direction == PairPosition::LONG_A_SHORT_B) {
        rec.unrealized_pnl = pnl_a - pnl_b;
    } else {
        rec.unrealized_pnl = -pnl_a + pnl_b;
    }
}

double PositionTracker::close(const std::string& pair_id,
                               double close_price_a, double close_price_b) {
    std::lock_guard<std::mutex> lk(mtx_);
    auto it = positions_.find(pair_id);
    if (it == positions_.end()) return 0.0;

    PosRecord& rec = it->second;
    double pnl_a = (close_price_a - rec.entry_price_a) * rec.qty_a;
    double pnl_b = (close_price_b - rec.entry_price_b) * rec.qty_b;
    double realized = (rec.direction == PairPosition::LONG_A_SHORT_B)
                        ? pnl_a - pnl_b
                        : -pnl_a + pnl_b;

    realized_pnl_ += realized;
    log_info("position_tracker", "closed " + pair_id +
             " realized_pnl=" + std::to_string(realized) +
             " total=" + std::to_string(realized_pnl_));

    positions_.erase(it);
    return realized;
}

// ---------------------------------------------------------------------------
// total_pnl() computes both components under a single lock acquisition to
// avoid the double-lock deadlock that would occur if it called the public
// realized_pnl() and unrealized_pnl() helpers (each of which locks mtx_,
// and std::mutex is not re-entrant).
// ---------------------------------------------------------------------------
double PositionTracker::total_pnl() const {
    std::lock_guard<std::mutex> lk(mtx_);
    double unrealized = 0.0;
    for (const auto& [_, rec] : positions_) unrealized += rec.unrealized_pnl;
    return realized_pnl_ + unrealized;
}

double PositionTracker::realized_pnl() const {
    std::lock_guard<std::mutex> lk(mtx_);
    return realized_pnl_;
}

double PositionTracker::unrealized_pnl() const {
    std::lock_guard<std::mutex> lk(mtx_);
    double total = 0.0;
    for (const auto& [_, rec] : positions_) total += rec.unrealized_pnl;
    return total;
}

double PositionTracker::gross_exposure() const {
    std::lock_guard<std::mutex> lk(mtx_);
    double total = 0.0;
    for (const auto& [_, rec] : positions_) {
        total += rec.entry_price_a * rec.qty_a;
        total += rec.entry_price_b * rec.qty_b;
    }
    return total;
}

int PositionTracker::active_count() const {
    std::lock_guard<std::mutex> lk(mtx_);
    return static_cast<int>(positions_.size());
}

} // namespace statarb
