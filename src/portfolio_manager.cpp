#include "portfolio_manager.hpp"
#include "log.hpp"

#include <algorithm>
#include <chrono>
#include <ctime>
#include <string>
#include <thread>

namespace statarb {

PortfolioManager::PortfolioManager(Config cfg)
    : cfg_(std::move(cfg))
    , tick_feed_(cfg_)
    , arb_engine_(cfg_)
    , order_mgr_(cfg_)
    , pos_tracker_()
    , risk_mgr_(cfg_)
    , kite_(cfg_.api_key) {

    kite_.setAccessToken(cfg_.access_token);

    // Build pair states and token→pair index
    pairs_.reserve(cfg_.pairs.size());
    for (size_t i = 0; i < cfg_.pairs.size(); ++i) {
        PairState ps;
        ps.cfg           = cfg_.pairs[i];
        ps.spread.window = cfg_.spread_window;
        pairs_.push_back(std::move(ps));

        token_to_pairs_[cfg_.pairs[i].token_a].push_back(i);
        token_to_pairs_[cfg_.pairs[i].token_b].push_back(i);
    }

    log_info("portfolio_manager",
        "initialized " + std::to_string(pairs_.size()) + " pair(s)");
}

PortfolioManager::~PortfolioManager() {
    shutdown();
}

void PortfolioManager::start() {
    // Initial regime check
    risk_mgr_.refresh_regime(kite_);

    // Wire tick callback — on_tick() MUST return in microseconds
    tick_feed_.set_callback([this](const kiteconnect::tick& t) { on_tick(t); });
    tick_feed_.start();

    // Execution thread: drains exec_queue_, places orders without holding tick_mtx_
    exec_thread_ = std::thread(&PortfolioManager::execution_loop, this);

    // Background thread: regime refresh every 60 min + EOD halt
    background_thread_ = std::thread(&PortfolioManager::background_loop, this);

    log_info("portfolio_manager", "started — watching " +
             std::to_string(pairs_.size()) + " pair(s)");
}

void PortfolioManager::shutdown() {
    if (shutdown_called_.exchange(true)) return;

    log_info("portfolio_manager", "shutting down");
    risk_mgr_.set_halted(true);

    // Wake execution thread so it can drain and exit
    exec_cv_.notify_all();
    if (exec_thread_.joinable()) exec_thread_.join();

    // Square off open positions (snapshot under lock; order placement outside)
    {
        std::vector<PairState> snapshot;
        {
            std::lock_guard<std::mutex> lk(tick_mtx_);
            snapshot = pairs_;
        }
        order_mgr_.square_off_all(snapshot);
    }

    tick_feed_.stop();

    if (background_thread_.joinable()) background_thread_.join();

    log_info("portfolio_manager",
        "shutdown complete. Final P&L=" +
        std::to_string(pos_tracker_.total_pnl()));
}

// ---------------------------------------------------------------------------
// Tick routing — called on the WebSocket thread.
//
// DESIGN GOAL: return in O(microseconds).  No I/O, no sleeping, no blocking.
//
// tick_mtx_ is held only while:
//   1. Updating latest_ticks_ and tick_times_
//   2. Running arb_engine (pure math — ~1–5μs per pair)
//   3. Marking exec_in_flight and copying the state snapshot
//
// Order placement happens in execution_loop() on a dedicated thread.
// tick_mtx_ is NEVER held while waiting for a network response.
// ---------------------------------------------------------------------------

void PortfolioManager::on_tick(const kiteconnect::tick& t) {
    const uint32_t token = static_cast<uint32_t>(t.instrumentToken);
    const auto now       = std::chrono::steady_clock::now();

    std::vector<ExecItem> pending;

    {
        std::lock_guard<std::mutex> lk(tick_mtx_);

        latest_ticks_[token] = t;
        tick_times_[token]   = now;

        auto it = token_to_pairs_.find(token);
        if (it == token_to_pairs_.end()) return;

        for (size_t idx : it->second) {
            PairState& state = pairs_[idx];

            // Mark which leg arrived
            if (token == state.cfg.token_a) state.has_tick_a = true;
            if (token == state.cfg.token_b) state.has_tick_b = true;

            // Need at least one tick from each leg
            if (!state.has_tick_a || !state.has_tick_b) continue;

            auto it_a = latest_ticks_.find(state.cfg.token_a);
            auto it_b = latest_ticks_.find(state.cfg.token_b);
            if (it_a == latest_ticks_.end() || it_b == latest_ticks_.end()) continue;

            // Staleness guard: skip if either leg's tick is > 5s old
            {
                auto ta = tick_times_.find(state.cfg.token_a);
                auto tb = tick_times_.find(state.cfg.token_b);
                if (ta == tick_times_.end() || tb == tick_times_.end()) continue;
                if (now - ta->second > TICK_MAX_AGE) continue;
                if (now - tb->second > TICK_MAX_AGE) continue;
            }

            TradingSignal sig = arb_engine_.on_tick(state, it_a->second, it_b->second);

            // Update unrealized P&L (fast path — no I/O)
            if (state.position != PairPosition::FLAT) {
                pos_tracker_.update_prices(
                    pair_id(state.cfg),
                    it_a->second.lastPrice,
                    it_b->second.lastPrice,
                    state.cfg.beta);
            }

            // Queue for async execution if actionable and not already in flight
            if (sig.action != TradingSignal::Action::NONE && !state.exec_in_flight) {
                state.exec_in_flight = true;
                pending.push_back({idx, sig, state});
            }
        }
    } // tick_mtx_ released — on_tick returns in microseconds from here

    if (!pending.empty()) {
        {
            std::lock_guard<std::mutex> lk(exec_mu_);
            for (auto& item : pending)
                exec_queue_.push(std::move(item));
        }
        exec_cv_.notify_one();
    }
}

// ---------------------------------------------------------------------------
// Execution loop — dedicated thread.
//
// Drains exec_queue_.  For each item:
//   1. Risk check (fast, no tick_mtx_)
//   2. Order placement (slow network I/O — NO lock held)
//   3. State update under tick_mtx_ (fast)
//
// tick_mtx_ is held only in step 3, so tick processing is never stalled.
// ---------------------------------------------------------------------------

void PortfolioManager::execution_loop() {
    while (true) {
        ExecItem item;
        {
            std::unique_lock<std::mutex> lk(exec_mu_);
            exec_cv_.wait(lk, [this] {
                return !exec_queue_.empty() || shutdown_called_.load();
            });

            if (shutdown_called_.load() && exec_queue_.empty()) break;
            if (exec_queue_.empty()) continue;

            item = std::move(exec_queue_.front());
            exec_queue_.pop();
        }

        // --- Step 1: pre-trade risk check (no shared lock needed) ---
        if (!risk_mgr_.pre_trade_ok(item.snap, item.sig, pos_tracker_)) {
            std::lock_guard<std::mutex> lk(tick_mtx_);
            pairs_[item.pair_idx].exec_in_flight = false;
            continue;
        }

        // --- Step 2: place order — NO lock held (network I/O here) ---
        const std::string pid = pair_id(item.snap.cfg);
        LegOrderResult    res;
        using Action = TradingSignal::Action;

        if (item.sig.action == Action::OPEN_LONG_A) {
            res = order_mgr_.open_long_a(item.snap, item.sig);

        } else if (item.sig.action == Action::OPEN_SHORT_A) {
            res = order_mgr_.open_short_a(item.snap, item.sig);

        } else if (item.sig.action == Action::CLOSE) {
            if (item.snap.position == PairPosition::LONG_A_SHORT_B)
                res = order_mgr_.close_long_a(item.snap, item.sig);
            else if (item.snap.position == PairPosition::SHORT_A_LONG_B)
                res = order_mgr_.close_short_a(item.snap, item.sig);
            else {
                // position changed between signal and execution — skip
                std::lock_guard<std::mutex> lk(tick_mtx_);
                pairs_[item.pair_idx].exec_in_flight = false;
                continue;
            }
        }

        // --- Step 3: apply result (brief tick_mtx_ for state mutation) ---
        {
            std::lock_guard<std::mutex> lk(tick_mtx_);
            PairState& state = pairs_[item.pair_idx];
            apply_order_result(state, item.sig, res, pid);
            state.exec_in_flight = false;
        }
    }
}

// ---------------------------------------------------------------------------
// apply_order_result — called with tick_mtx_ held.
// Updates PairState and PositionTracker based on a completed order attempt.
// ---------------------------------------------------------------------------

void PortfolioManager::apply_order_result(PairState& state,
                                           const TradingSignal& sig,
                                           const LegOrderResult& res,
                                           const std::string& pid) {
    using Action = TradingSignal::Action;

    if (sig.action == Action::OPEN_LONG_A) {
        if (res.success) {
            state.position       = PairPosition::LONG_A_SHORT_B;
            state.order_id_a     = res.order_id_a;
            state.order_id_b     = res.order_id_b;
            state.quantity_a     = sig.quantity_a;
            state.quantity_b     = sig.quantity_b;
            state.entry_spread   = state.spread.spread;
            state.entry_price_a  = sig.ask_a;   // bought A at ask
            state.entry_price_b  = sig.bid_b;   // sold B at bid
            state.spread.bars_held = 0;
            pos_tracker_.open(pid, PairPosition::LONG_A_SHORT_B,
                              sig.ask_a, sig.bid_b, sig.quantity_a, sig.quantity_b);
        } else {
            log_error("portfolio_manager", pid + " open_long_a failed: " + res.error);
        }

    } else if (sig.action == Action::OPEN_SHORT_A) {
        if (res.success) {
            state.position       = PairPosition::SHORT_A_LONG_B;
            state.order_id_a     = res.order_id_a;
            state.order_id_b     = res.order_id_b;
            state.quantity_a     = sig.quantity_a;
            state.quantity_b     = sig.quantity_b;
            state.entry_spread   = state.spread.spread;
            state.entry_price_a  = sig.bid_a;   // sold A at bid
            state.entry_price_b  = sig.ask_b;   // bought B at ask
            state.spread.bars_held = 0;
            pos_tracker_.open(pid, PairPosition::SHORT_A_LONG_B,
                              sig.bid_a, sig.ask_b, sig.quantity_a, sig.quantity_b);
        } else {
            log_error("portfolio_manager", pid + " open_short_a failed: " + res.error);
        }

    } else if (sig.action == Action::CLOSE) {
        // Correct close prices depend on direction:
        //   LONG_A_SHORT_B:  SELL A at bid_a, BUY  B at ask_b
        //   SHORT_A_LONG_B:  BUY  A at ask_a, SELL B at bid_b
        double close_a, close_b;
        if (state.position == PairPosition::LONG_A_SHORT_B) {
            close_a = sig.bid_a;
            close_b = sig.ask_b;
        } else {
            close_a = sig.ask_a;
            close_b = sig.bid_b;
        }
        pos_tracker_.close(pid, close_a, close_b);

        state.position  = PairPosition::FLAT;
        state.order_id_a.clear();
        state.order_id_b.clear();
        state.quantity_a        = 0;
        state.quantity_b        = 0;
        state.spread.bars_held  = 0;

        // Mark broken if stop-loss triggered (|z| > z_stoploss)
        if (std::abs(sig.z_score) > cfg_.z_stoploss) {
            state.broken = true;
            log_warn("portfolio_manager", pid + " marked broken after stop-loss");
        }

        if (!res.success && !res.error.empty())
            log_error("portfolio_manager", pid + " close failed: " + res.error);
    }
}

// ---------------------------------------------------------------------------
// Background thread: regime refresh + EOD halt
// ---------------------------------------------------------------------------

void PortfolioManager::background_loop() {
    auto last_regime = std::chrono::steady_clock::now() - std::chrono::hours(2);

    while (!shutdown_called_.load()) {
        std::this_thread::sleep_for(std::chrono::seconds(30));
        if (shutdown_called_.load()) break;

        // Regime refresh every 60 minutes
        auto now = std::chrono::steady_clock::now();
        if (now - last_regime >= std::chrono::hours(1)) {
            risk_mgr_.refresh_regime(kite_);
            last_regime = now;
        }

        // Halt new entries at 15:05 IST
        if (!risk_mgr_.is_halted()) {
            std::time_t t = std::chrono::system_clock::to_time_t(
                std::chrono::system_clock::now());
            t += 330 * 60; // UTC → IST (+5h30m)
            std::tm tm{};
            gmtime_r(&t, &tm);
            int total = tm.tm_hour * 60 + tm.tm_min;
            if (total >= 15 * 60 + 5) {
                log_info("portfolio_manager", "15:05 IST reached — halting new entries");
                risk_mgr_.set_halted(true);
            }
        }

        // Periodic status log
        log_info("portfolio_manager",
            "status: active_pairs=" + std::to_string(pos_tracker_.active_count()) +
            " realized_pnl=" + std::to_string(pos_tracker_.realized_pnl()) +
            " unrealized_pnl=" + std::to_string(pos_tracker_.unrealized_pnl()));
    }
}

} // namespace statarb
