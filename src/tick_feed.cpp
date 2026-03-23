#include "tick_feed.hpp"

#include <stdexcept>
#include <vector>

namespace statarb {

TickFeed::TickFeed(const Config& cfg) : cfg_(cfg) {}

TickFeed::~TickFeed() {
    stop();
}

void TickFeed::start() {
    if (running_.exchange(true)) return; // already running
    thread_ = std::thread(&TickFeed::run_loop, this);
}

void TickFeed::stop() {
    if (!running_.exchange(false)) return; // already stopped

    {
        std::lock_guard<std::mutex> lk(ticker_mu_);
        if (ticker_ptr_) ticker_ptr_->stop();
    }

    if (thread_.joinable()) thread_.join();
}

void TickFeed::run_loop() {
    log_info("tick_feed", "starting WebSocket ticker");

    // Build token list from all configured pairs
    std::vector<int> tokens;
    for (const auto& p : cfg_.pairs) {
        tokens.push_back(static_cast<int>(p.token_a));
        tokens.push_back(static_cast<int>(p.token_b));
    }
    // Deduplicate
    std::sort(tokens.begin(), tokens.end());
    tokens.erase(std::unique(tokens.begin(), tokens.end()), tokens.end());

    log_info("tick_feed", "subscribing " + std::to_string(tokens.size()) + " token(s)");

    // EnableReconnect=true, maxRetries=5, maxDelay=5s
    kiteconnect::ticker ws(cfg_.api_key, 5, true, 5);
    ws.setAccessToken(cfg_.access_token);

    {
        std::lock_guard<std::mutex> lk(ticker_mu_);
        ticker_ptr_ = &ws;
    }

    ws.onConnect = [this, &ws, &tokens](kiteconnect::ticker*) {
        log_info("tick_feed", "WebSocket connected");
        ws.setMode("full", tokens);  // implicitly subscribes; don't call subscribe() separately
        log_info("tick_feed", "subscribed all tokens in full mode");
    };

    ws.onTicks = [this](kiteconnect::ticker*,
                         const std::vector<kiteconnect::tick>& ticks) {
        if (!running_.load()) return;
        if (!cb_) return;
        for (const auto& t : ticks) cb_(t);
    };

    ws.onError = [](kiteconnect::ticker*, int code, const std::string& msg) {
        log_error("tick_feed", "WS error " + std::to_string(code) + ": " + msg);
    };

    ws.onConnectError = [](kiteconnect::ticker*) {
        log_warn("tick_feed", "WebSocket connection failed");
    };

    ws.onClose = [this](kiteconnect::ticker* ws_ptr, int code, const std::string& msg) {
        log_info("tick_feed", "WS closed code=" + std::to_string(code) + " " + msg);
        if (!running_.load()) ws_ptr->stop();
    };

    ws.connect();
    ws.run(); // blocks until stop() or exhausted retries

    {
        std::lock_guard<std::mutex> lk(ticker_mu_);
        ticker_ptr_ = nullptr;
    }

    log_info("tick_feed", "WebSocket event loop exited");
}

} // namespace statarb
