#include "arb_engine.hpp"
#include "log.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <string>

namespace statarb {

ArbEngine::ArbEngine(const Config& cfg) : cfg_(cfg) {}

// ---------------------------------------------------------------------------
// Bid / Ask extraction from tick market depth
// ---------------------------------------------------------------------------

double ArbEngine::best_bid(const kiteconnect::tick& t) {
    if (!t.marketDepth.buy.empty())
        return t.marketDepth.buy[0].price;
    return t.lastPrice; // fallback to last traded price
}

double ArbEngine::best_ask(const kiteconnect::tick& t) {
    if (!t.marketDepth.sell.empty())
        return t.marketDepth.sell[0].price;
    return t.lastPrice;
}

double ArbEngine::mid(const kiteconnect::tick& t) {
    return (best_bid(t) + best_ask(t)) / 2.0;
}

// ---------------------------------------------------------------------------
// Position sizing
// quantity_a = (risk_per_pair * portfolio_value) / (sigma_spread * price_a)
// quantity_b is the beta-hedge: round(quantity_a * beta)
// ---------------------------------------------------------------------------

int ArbEngine::size_quantity(double sigma_spread,
                              double price_a,
                              double risk_per_pair,
                              double portfolio_value) const {
    if (sigma_spread < 1e-8 || price_a < 1.0) return 1;
    int qty = static_cast<int>((risk_per_pair * portfolio_value) / (sigma_spread * price_a));
    return std::max(qty, 1);
}

// ---------------------------------------------------------------------------
// Entry logic
// ---------------------------------------------------------------------------

TradingSignal ArbEngine::check_entry(const PairState& state,
                                      const kiteconnect::tick& tick_a,
                                      const kiteconnect::tick& tick_b) const {
    TradingSignal sig;
    sig.z_score = state.spread.z_score;
    sig.bid_a   = best_bid(tick_a);
    sig.ask_a   = best_ask(tick_a);
    sig.bid_b   = best_bid(tick_b);
    sig.ask_b   = best_ask(tick_b);

    if (state.spread.wf_count < state.spread.window) {
        // Still warming up
        return sig;
    }

    const double z = state.spread.z_score;

    if (z < -cfg_.z_entry) {
        // Spread is below mean → expect reversion upward
        // Buy A (at ask), Sell B (at bid)
        // Minimum spread check: profit potential = bid_b - ask_a (positive when B > A).
        // Using ask_a - bid_b would be negative when A is cheap (LONG_A case), always blocking.
        double spread_rupees = sig.bid_b - sig.ask_a;
        if (spread_rupees < cfg_.min_spread_rupees) return sig;

        int qty_a = size_quantity(state.spread.sigma, sig.ask_a,
                                   cfg_.risk_per_pair, cfg_.portfolio_value);
        int qty_b = std::max(1, static_cast<int>(std::round(qty_a * state.cfg.beta)));

        sig.action     = TradingSignal::Action::OPEN_LONG_A;
        sig.quantity_a = qty_a;
        sig.quantity_b = qty_b;

        // Build log message outside any lock — string concat is expensive
        log_info("arb_engine", state.cfg.symbol_a + "/" + state.cfg.symbol_b +
                 " LONG_A z=" + std::to_string(z) +
                 " qty_a=" + std::to_string(qty_a) +
                 " ask_a=" + std::to_string(sig.ask_a) +
                 " bid_b=" + std::to_string(sig.bid_b));

    } else if (z > cfg_.z_entry) {
        // Spread is above mean → expect reversion downward
        // Sell A (at bid), Buy B (at ask)
        // Profit potential = bid_a - ask_b (positive when A > B).
        double spread_rupees = sig.bid_a - sig.ask_b;
        if (spread_rupees < cfg_.min_spread_rupees) return sig;

        int qty_a = size_quantity(state.spread.sigma, sig.bid_a,
                                   cfg_.risk_per_pair, cfg_.portfolio_value);
        int qty_b = std::max(1, static_cast<int>(std::round(qty_a * state.cfg.beta)));

        sig.action     = TradingSignal::Action::OPEN_SHORT_A;
        sig.quantity_a = qty_a;
        sig.quantity_b = qty_b;

        log_info("arb_engine", state.cfg.symbol_a + "/" + state.cfg.symbol_b +
                 " SHORT_A z=" + std::to_string(z) +
                 " qty_a=" + std::to_string(qty_a) +
                 " bid_a=" + std::to_string(sig.bid_a) +
                 " ask_b=" + std::to_string(sig.ask_b));
    }

    return sig;
}

// ---------------------------------------------------------------------------
// Exit logic
// ---------------------------------------------------------------------------

TradingSignal ArbEngine::check_exit(const PairState& state,
                                     const kiteconnect::tick& tick_a,
                                     const kiteconnect::tick& tick_b) const {
    TradingSignal sig;
    sig.z_score    = state.spread.z_score;
    sig.bid_a      = best_bid(tick_a);
    sig.ask_a      = best_ask(tick_a);
    sig.bid_b      = best_bid(tick_b);
    sig.ask_b      = best_ask(tick_b);
    sig.quantity_a = state.quantity_a;
    sig.quantity_b = state.quantity_b;

    const double z = state.spread.z_score;
    const bool max_hold = (state.spread.bars_held >= cfg_.max_holding_bars);

    bool should_exit = false;
    const char* reason = "";

    if (state.position == PairPosition::LONG_A_SHORT_B) {
        // Entered at z < -z_entry. Mean reversion: z rises back toward 0.
        // Exit when z crosses above -z_exit (profit taken near mean).
        // Stoploss when z falls further below -z_stoploss (spread diverged, A keeps cheap).
        if (z > -cfg_.z_exit)    { should_exit = true; reason = "z_exit"; }
        if (z < -cfg_.z_stoploss) { should_exit = true; reason = "stoploss"; }
    } else if (state.position == PairPosition::SHORT_A_LONG_B) {
        // Entered at z > +z_entry. Mean reversion: z falls back toward 0.
        // Exit when z crosses below +z_exit (profit taken near mean).
        // Stoploss when z rises further above +z_stoploss (spread diverged, A keeps expensive).
        if (z <  cfg_.z_exit)    { should_exit = true; reason = "z_exit"; }
        if (z >  cfg_.z_stoploss) { should_exit = true; reason = "stoploss"; }
    }

    if (max_hold) { should_exit = true; reason = "max_hold"; }

    if (should_exit) {
        sig.action = TradingSignal::Action::CLOSE;
        log_info("arb_engine", state.cfg.symbol_a + "/" + state.cfg.symbol_b +
                 " CLOSE reason=" + reason + " z=" + std::to_string(z));
    }

    return sig;
}

// ---------------------------------------------------------------------------
// Main entry point
// ---------------------------------------------------------------------------

TradingSignal ArbEngine::on_tick(PairState& state,
                                  const kiteconnect::tick& tick_a,
                                  const kiteconnect::tick& tick_b) const {
    if (state.broken) return {};

    // Update spread using mid-prices
    SpreadCalc::update(state.spread, mid(tick_a), mid(tick_b), state.cfg.beta);

    if (state.position != PairPosition::FLAT) {
        // Increment bars_held only when a new 5-minute bar boundary is crossed.
        // Without this guard, bars_held increments on every WebSocket tick (every
        // ~200ms), hitting max_holding_bars=120 in ~24 seconds instead of ~10 hours.
        const int now_epoch5 = static_cast<int>(
            std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::system_clock::now().time_since_epoch()).count() / 300);
        if (now_epoch5 != state.spread.last_bar_epoch5) {
            state.spread.last_bar_epoch5 = now_epoch5;
            ++state.spread.bars_held;
        }
        return check_exit(state, tick_a, tick_b);
    }

    return check_entry(state, tick_a, tick_b);
}

} // namespace statarb
