#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <thread>

#include "config.hpp"
#include "log.hpp"
#include "portfolio_manager.hpp"

namespace {
    std::atomic<bool> g_stop{false};
}

static void signal_handler(int /*sig*/) {
    g_stop.store(true);
}

int main() {
    std::signal(SIGINT,  signal_handler);
    std::signal(SIGTERM, signal_handler);

    try {
        statarb::Config cfg = statarb::load_config();
        statarb::PortfolioManager pm(std::move(cfg));

        pm.start();

        std::cerr << "[INFO ] IndiStatArb running. Press Ctrl+C to stop.\n";

        while (!g_stop.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        }

        std::cerr << "\n[INFO ] Shutdown signal received.\n";
        pm.shutdown();

    } catch (const std::exception& e) {
        std::cerr << "[ERROR] Fatal: " << e.what() << "\n";
        return EXIT_FAILURE;
    }

    return EXIT_SUCCESS;
}
