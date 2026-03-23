#include "risk_manager.hpp"
#include "log.hpp"

#include <chrono>
#include <cmath>
#include <ctime>
#include <stdexcept>
#include <string>
#include <vector>

namespace statarb {

RiskManager::RiskManager(const Config& cfg) : cfg_(cfg) {}

// ---------------------------------------------------------------------------
// Trading hours check: 09:20 – 15:10 IST (UTC+5:30)
// ---------------------------------------------------------------------------
bool RiskManager::is_trading_hours() const {
    auto now_utc = std::chrono::system_clock::now();
    std::time_t t = std::chrono::system_clock::to_time_t(now_utc);
    std::tm tm_ist{};
    // IST = UTC + 5:30 = +330 minutes
    t += 330 * 60;
    gmtime_r(&t, &tm_ist);

    int h = tm_ist.tm_hour;
    int m = tm_ist.tm_min;
    int total = h * 60 + m;

    const int open_time  = 9 * 60 + 20;   // 09:20
    const int close_time = 15 * 60 + 10;  // 15:10

    return (total >= open_time) && (total < close_time);
}

// ---------------------------------------------------------------------------
// Regime filter: compute Nifty 50 20-day realized vol from historical data
// ---------------------------------------------------------------------------
// ---------------------------------------------------------------------------
// Pure vol computation — no external dependencies, fully unit-testable
// ---------------------------------------------------------------------------
double RiskManager::compute_annualized_vol(const std::vector<double>& closes,
                                            int window) {
    int n = static_cast<int>(closes.size());
    if (n < 2) return 0.0;
    int w = std::min(window, n - 1);
    double sum_sq = 0.0;
    for (int i = n - w; i < n; ++i) {
        double ret = std::log(closes[i] / closes[i - 1]);
        sum_sq += ret * ret;
    }
    return std::sqrt(sum_sq / w) * std::sqrt(252.0) * 100.0;
}

void RiskManager::refresh_regime(kiteconnect::kite& kite) {
    try {
        auto now = std::chrono::system_clock::now();
        std::time_t t_to = std::chrono::system_clock::to_time_t(now);
        std::time_t t_from = t_to - 30LL * 24 * 3600;

        auto fmt_date = [](std::time_t t) -> std::string {
            std::tm tm{};
            gmtime_r(&t, &tm);
            char buf[16];
            std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d",
                tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
            return buf;
        };

        kiteconnect::historicalDataParams params;
        params.instrumentToken = cfg_.nifty_token;
        params.interval        = "day";
        params.from            = fmt_date(t_from) + " 09:15:00";
        params.to              = fmt_date(t_to)   + " 15:30:00";
        params.continuous      = false;
        params.oi              = false;

        auto bars = kite.getHistoricalData(params);
        if (bars.size() < 5) {
            log_warn("risk_manager", "insufficient Nifty history for regime check");
            regime_ok_.store(true);
            return;
        }

        // Extract close prices and delegate to the pure vol function
        std::vector<double> closes;
        closes.reserve(bars.size());
        for (const auto& b : bars) closes.push_back(b.close);

        double annual_vol = compute_annualized_vol(closes);
        bool ok = (annual_vol <= cfg_.nifty_vol_threshold);
        regime_ok_.store(ok);

        log_info("risk_manager",
            "Nifty 20d vol=" + std::to_string(annual_vol) +
            "% threshold=" + std::to_string(cfg_.nifty_vol_threshold) +
            "% regime=" + (ok ? "OK" : "HIGH_VOL"));

    } catch (const std::exception& e) {
        log_warn("risk_manager",
            std::string("regime refresh failed: ") + e.what() + " — assuming OK");
        regime_ok_.store(true);
    }
}

// ---------------------------------------------------------------------------
// Pre-trade checks
// ---------------------------------------------------------------------------
bool RiskManager::pre_trade_ok(const PairState& state,
                                const TradingSignal& signal,
                                const PositionTracker& tracker) const {
    if (signal.action == TradingSignal::Action::NONE) return false;

    // Exits always allowed (don't block closes on risk checks)
    if (signal.action == TradingSignal::Action::CLOSE) return true;

    // New entries: apply all guards
    if (halted_.load()) {
        log_debug("risk_manager", "halted — skipping new entry");
        return false;
    }

    // Daily loss check runs before trading-hours guard: a loss that hits the
    // limit outside market hours must still halt the engine for the next open.
    if (tracker.total_pnl() < -(cfg_.daily_loss_limit * cfg_.portfolio_value)) {
        log_warn("risk_manager", "daily loss limit hit — halting new entries");
        halted_.store(true);
        return false;
    }

    if (!is_trading_hours()) {
        log_debug("risk_manager", "outside trading hours");
        return false;
    }

    if (!regime_ok_.load()) {
        log_debug("risk_manager", "high vol regime — skipping entry");
        return false;
    }

    if (tracker.active_count() >= cfg_.max_active_pairs) {
        log_debug("risk_manager", "max active pairs reached");
        return false;
    }

    if (state.broken) {
        log_debug("risk_manager", state.cfg.symbol_a + "/" + state.cfg.symbol_b + " marked broken");
        return false;
    }

    // Circuit breaker: don't enter if z-score is already extreme
    if (std::abs(signal.z_score) > cfg_.z_stoploss) {
        log_debug("risk_manager", "z-score too extreme at entry: " + std::to_string(signal.z_score));
        return false;
    }

    return true;
}

} // namespace statarb
