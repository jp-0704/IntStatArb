#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "kitepp.hpp"
#include "arb_engine.hpp"
#include "config.hpp"
#include "order_manager.hpp"
#include "position_tracker.hpp"
#include "risk_manager.hpp"
#include "tick_feed.hpp"
#include "types.hpp"

namespace statarb {

// Top-level orchestrator.
// Owns TickFeed, ArbEngine, OrderManager, PositionTracker, RiskManager.
// Routes incoming ticks to the correct pairs and drives the trading loop.
//
// Threading model:
//   WebSocket thread  → on_tick() → updates spread, queues ExecItems, returns immediately
//   Execution thread  → execution_loop() → drains queue, places orders (no tick lock held)
//   Background thread → background_loop() → regime refresh, EOD halt
//
// tick_mtx_ is NEVER held during order placement.  This ensures tick processing
// latency is decoupled from network I/O latency to the Kite REST API.
class PortfolioManager {
  public:
    explicit PortfolioManager(Config cfg);
    ~PortfolioManager();

    PortfolioManager(const PortfolioManager&)            = delete;
    PortfolioManager& operator=(const PortfolioManager&) = delete;

    // Start tick feed, execution thread, and background regime/EOD thread. Non-blocking.
    void start();

    // Graceful shutdown: square off all positions, drain execution queue, stop threads.
    void shutdown();

  private:
    // ------------------------------------------------------------------
    // Tick routing (called from WebSocket thread)
    // ------------------------------------------------------------------
    void on_tick(const kiteconnect::tick& t);

    // ------------------------------------------------------------------
    // Execution thread: drains exec_queue_ and places orders
    // ------------------------------------------------------------------

    // A signal and its pair-state snapshot, queued by on_tick() for async execution.
    // Capturing the snapshot means the execution thread never reads pairs_[] without
    // holding tick_mtx_ except for the brief post-order state update.
    struct ExecItem {
        size_t        pair_idx;
        TradingSignal sig;
        PairState     snap;   // snapshot of pairs_[pair_idx] at signal time
    };

    void execution_loop();

    // Apply the result of a two-leg order to pairs_[idx] and pos_tracker_.
    // MUST be called with tick_mtx_ held.
    void apply_order_result(PairState& state,
                            const TradingSignal& sig,
                            const LegOrderResult& res,
                            const std::string& pid);

    // ------------------------------------------------------------------
    // Background thread: periodic regime refresh + EOD halt
    // ------------------------------------------------------------------
    void background_loop();

    // Unique ID for a pair (key in PositionTracker and log messages)
    static std::string pair_id(const PairConfig& cfg) {
        return cfg.exchange_a + ":" + cfg.symbol_a + "/" +
               cfg.exchange_b + ":" + cfg.symbol_b;
    }

    // ------------------------------------------------------------------
    // Members
    // ------------------------------------------------------------------
    Config            cfg_;
    TickFeed          tick_feed_;
    ArbEngine         arb_engine_;
    OrderManager      order_mgr_;
    PositionTracker   pos_tracker_;
    RiskManager       risk_mgr_;

    // Kite REST client for regime refresh (separate from OrderManager's)
    kiteconnect::kite kite_;

    // Pair states (indexed by order in cfg_.pairs).
    // Protected by tick_mtx_ for all reads/writes from tick or exec threads.
    std::vector<PairState>                             pairs_;

    // Map: instrument token → indices into pairs_
    std::unordered_map<uint32_t, std::vector<size_t>> token_to_pairs_;

    // Latest tick per token + wall-clock receive time (for staleness guard).
    // Both protected by tick_mtx_.
    mutable std::mutex                                 tick_mtx_;
    std::unordered_map<uint32_t, kiteconnect::tick>    latest_ticks_;
    std::unordered_map<uint32_t,
        std::chrono::steady_clock::time_point>         tick_times_;

    // Execution queue: signals produced by the tick thread, consumed by execution_loop.
    std::queue<ExecItem>     exec_queue_;
    std::mutex               exec_mu_;
    std::condition_variable  exec_cv_;
    std::thread              exec_thread_;

    std::atomic<bool> shutdown_called_{false};
    std::thread       background_thread_;

    // Maximum age of a tick before we consider it stale and skip the pair
    static constexpr auto TICK_MAX_AGE = std::chrono::seconds(5);
};

} // namespace statarb
