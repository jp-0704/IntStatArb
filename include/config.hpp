#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "types.hpp"

namespace statarb {

struct Config {
    // Kite credentials
    std::string api_key;
    std::string api_secret;
    std::string access_token;

    // Pairs to trade
    std::string pairs_csv     = "pairs.csv";
    std::vector<PairConfig> pairs;

    // Signal thresholds
    double z_entry            = DEFAULT_Z_ENTRY;
    double z_exit             = DEFAULT_Z_EXIT;
    double z_stoploss         = DEFAULT_Z_STOPLOSS;
    int    spread_window      = 60;     // bars for rolling z-score

    // Portfolio / sizing
    double portfolio_value    = 500000.0;
    double risk_per_pair      = DEFAULT_RISK_PER_PAIR;
    int    max_active_pairs   = 10;

    // Risk
    double daily_loss_limit   = 0.02;   // 2% of portfolio
    double nifty_vol_threshold= 25.0;   // annualized % vol; disable new entries above this
    double min_spread_rupees  = MIN_SPREAD_RUPEES;
    int    max_holding_bars   = MAX_HOLDING_BARS;

    // Nifty 50 instrument token (for regime filter)
    uint32_t nifty_token      = 256265; // default NSE:NIFTY 50 index token
};

// Load from .env + pairs.csv. Throws std::runtime_error on missing required fields.
Config load_config();

} // namespace statarb
