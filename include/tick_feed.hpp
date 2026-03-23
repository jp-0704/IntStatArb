#pragma once

#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "kitepp.hpp"
#include "config.hpp"
#include "log.hpp"

namespace statarb {

// Thread-safe multi-token WebSocket tick feed.
// Subscribes to all pair tokens in "full" mode (market depth required).
// Fans incoming ticks out to a registered callback.
class TickFeed {
  public:
    using TickCallback = std::function<void(const kiteconnect::tick&)>;

    explicit TickFeed(const Config& cfg);
    ~TickFeed();

    // Register callback invoked for every incoming tick (from background thread).
    // Must be called before start().
    void set_callback(TickCallback cb) { cb_ = std::move(cb); }

    // Start WebSocket on a background thread (non-blocking).
    void start();

    // Signal shutdown and join the background thread.
    void stop();

  private:
    void run_loop();

    const Config&   cfg_;
    TickCallback    cb_;

    std::atomic<bool> running_{false};
    std::thread       thread_;

    // Protect access to ticker_ptr_ so stop() can interrupt ws.run()
    std::mutex              ticker_mu_;
    kiteconnect::ticker*    ticker_ptr_ = nullptr;
};

} // namespace statarb
