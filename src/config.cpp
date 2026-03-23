#include "config.hpp"
#include "log.hpp"

#include <cstdlib>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>

namespace statarb {

// ---------------------------------------------------------------------------
// Minimal .env loader (same pattern as Mult_Freq)
// ---------------------------------------------------------------------------
static void load_dotenv(const std::string& path) {
    std::ifstream f(path);
    if (!f.is_open()) return;

    std::string line;
    while (std::getline(f, line)) {
        size_t start = line.find_first_not_of(" \t\r\n");
        if (start == std::string::npos) continue;
        line = line.substr(start);
        if (line.empty() || line[0] == '#') continue;

        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;

        std::string key   = line.substr(0, eq);
        std::string value = line.substr(eq + 1);

        // Strip inline comments
        size_t comment = value.find(" #");
        if (comment != std::string::npos) value = value.substr(0, comment);

        // Strip quotes
        if (value.size() >= 2 &&
            ((value.front() == '"' && value.back() == '"') ||
             (value.front() == '\'' && value.back() == '\''))) {
            value = value.substr(1, value.size() - 2);
        }

        if (!value.empty() && std::getenv(key.c_str()) == nullptr) {
            ::setenv(key.c_str(), value.c_str(), 0);
        }
    }
}

static void try_load_dotenv() {
    static const std::string candidates[] = { ".env", "../.env", "../../.env" };
    for (const auto& p : candidates) {
        std::ifstream test(p);
        if (test.is_open()) { load_dotenv(p); return; }
    }
}

static std::string require_env(const char* name) {
    const char* val = std::getenv(name);
    if (!val || val[0] == '\0')
        throw std::runtime_error(
            std::string("Required env var not set: ") + name +
            "\n  Add it to .env or export it in your shell.");
    return val;
}

static std::string optional_env(const char* name, const char* def) {
    const char* val = std::getenv(name);
    return (val && val[0] != '\0') ? val : def;
}

static double optional_double(const char* name, double def) {
    const char* val = std::getenv(name);
    if (!val || val[0] == '\0') return def;
    try { return std::stod(val); }
    catch (...) { return def; }
}

static int optional_int(const char* name, int def) {
    const char* val = std::getenv(name);
    if (!val || val[0] == '\0') return def;
    try { return std::stoi(val); }
    catch (...) { return def; }
}

// ---------------------------------------------------------------------------
// pairs.csv loader
// Format: token_a,exchange_a,symbol_a,token_b,exchange_b,symbol_b,beta,half_life
// Lines starting with '#' are skipped. Header line is auto-detected.
// ---------------------------------------------------------------------------
static std::vector<PairConfig> load_pairs_csv(const std::string& path) {
    std::ifstream f(path);
    if (!f.is_open())
        throw std::runtime_error("Cannot open pairs file: " + path);

    std::vector<PairConfig> pairs;
    std::string line;
    int line_num = 0;

    while (std::getline(f, line)) {
        ++line_num;
        // Strip CR
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;

        std::istringstream ss(line);
        std::string tok;
        std::vector<std::string> fields;
        while (std::getline(ss, tok, ',')) fields.push_back(tok);

        if (fields.size() < 6) continue; // skip header or malformed

        // Skip any line whose first field is not a digit (header row)
        if (fields[0].empty() || !std::isdigit(static_cast<unsigned char>(fields[0][0])))
            continue;

        try {
            PairConfig p;
            p.token_a    = static_cast<uint32_t>(std::stoul(fields[0]));
            p.exchange_a = fields[1];
            p.symbol_a   = fields[2];
            p.token_b    = static_cast<uint32_t>(std::stoul(fields[3]));
            p.exchange_b = fields[4];
            p.symbol_b   = fields[5];
            p.beta       = (fields.size() > 6) ? std::stod(fields[6]) : 1.0;
            p.half_life  = (fields.size() > 7) ? std::stod(fields[7]) : 60.0;
            pairs.push_back(p);
        } catch (const std::exception& e) {
            log_warn("config", "Skipping malformed pairs.csv line " +
                     std::to_string(line_num) + ": " + e.what());
        }
    }
    return pairs;
}

// ---------------------------------------------------------------------------
// Public entry point
// ---------------------------------------------------------------------------
Config load_config() {
    try_load_dotenv();

    Config cfg;
    cfg.api_key       = require_env("KITE_API_KEY");
    cfg.api_secret    = optional_env("KITE_API_SECRET", "");
    cfg.access_token  = require_env("KITE_ACCESS_TOKEN"); // must be set — engine cannot trade without it
    cfg.pairs_csv     = optional_env("PAIRS_CSV", "pairs.csv");

    cfg.z_entry           = optional_double("Z_ENTRY",            DEFAULT_Z_ENTRY);
    cfg.z_exit            = optional_double("Z_EXIT",             DEFAULT_Z_EXIT);
    cfg.z_stoploss        = optional_double("Z_STOPLOSS",         DEFAULT_Z_STOPLOSS);
    cfg.spread_window     = optional_int   ("SPREAD_WINDOW",      60);
    cfg.portfolio_value   = optional_double("PORTFOLIO_VALUE",    500000.0);
    cfg.risk_per_pair     = optional_double("RISK_PER_PAIR",      DEFAULT_RISK_PER_PAIR);
    cfg.max_active_pairs  = optional_int   ("MAX_ACTIVE_PAIRS",   10);
    cfg.daily_loss_limit  = optional_double("DAILY_LOSS_LIMIT",   0.02);
    cfg.nifty_vol_threshold = optional_double("NIFTY_VOL_THRESHOLD", 25.0);
    cfg.min_spread_rupees = optional_double("MIN_SPREAD_RUPEES",  MIN_SPREAD_RUPEES);
    cfg.max_holding_bars  = optional_int   ("MAX_HOLDING_BARS",   MAX_HOLDING_BARS);

    const char* nt = std::getenv("NIFTY_TOKEN");
    if (nt && nt[0] != '\0') {
        try { cfg.nifty_token = static_cast<uint32_t>(std::stoul(nt)); }
        catch (...) {}
    }

    cfg.pairs = load_pairs_csv(cfg.pairs_csv);
    if (cfg.pairs.empty())
        throw std::runtime_error(
            "No valid pairs loaded from: " + cfg.pairs_csv +
            "\n  Check the file exists and has the correct format.");

    log_info("config", "Loaded " + std::to_string(cfg.pairs.size()) + " pair(s) from " + cfg.pairs_csv);
    return cfg;
}

} // namespace statarb
