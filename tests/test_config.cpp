// =============================================================================
// Config unit tests
//
// Covers:
//   1. load_dotenv  — blank lines, comments, quotes, inline comments,
//                     do-not-overwrite-existing-env semantics
//   2. require_env  — throws on missing / empty
//   3. optional_*   — correct defaults, correct parsing, bad-value fallback
//   4. load_pairs_csv — happy path, header skip, comments, malformed lines,
//                       beta / half_life defaults, missing file throws
//   5. load_config  — end-to-end with temp CSV; missing required var throws
//
// Strategy: the static helpers are exercised through load_config().
// Env vars are saved on entry and restored on exit so tests don't pollute each
// other or the host environment.
// =============================================================================

#include <cstdlib>
#include <fstream>
#include <string>
#include <unistd.h>  // getpid, unlink, getcwd
#include <unordered_map>
#include <vector>

#include <gtest/gtest.h>

#include "config.hpp"

namespace statarb {
namespace {

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

static std::string tmp_path(const std::string& suffix) {
    return "/tmp/statarb_test_" + std::to_string(::getpid()) + "_" + suffix;
}

static void write_file(const std::string& path, const std::string& content) {
    std::ofstream f(path);
    ASSERT_TRUE(f.is_open()) << "Cannot create " << path;
    f << content;
}

static void rm_file(const std::string& path) { ::unlink(path.c_str()); }

// Minimal valid pairs CSV for tests that just need load_config() to succeed.
static const char* kMinimalCsv =
    "# comment\n"
    "token_a,exchange_a,symbol_a,token_b,exchange_b,symbol_b,beta,half_life\n"
    "1001,NSE,AAA,1002,NSE,BBB,1.5,30.0\n";

// ---------------------------------------------------------------------------
// Fixture: saves / restores every env var touched by load_config()
// ---------------------------------------------------------------------------
static const std::vector<const char*> kVars = {
    "KITE_API_KEY", "KITE_ACCESS_TOKEN", "KITE_API_SECRET",
    "PAIRS_CSV",
    "Z_ENTRY", "Z_EXIT", "Z_STOPLOSS", "SPREAD_WINDOW",
    "PORTFOLIO_VALUE", "RISK_PER_PAIR", "MAX_ACTIVE_PAIRS",
    "DAILY_LOSS_LIMIT", "NIFTY_VOL_THRESHOLD", "MIN_SPREAD_RUPEES",
    "MAX_HOLDING_BARS", "NIFTY_TOKEN",
};

class ConfigTest : public ::testing::Test {
protected:
    std::string csv_path_;
    std::unordered_map<std::string, std::string> saved_env_;

    void SetUp() override {
        // Save and clear every var load_config() might read
        for (const char* v : kVars) {
            const char* cur = std::getenv(v);
            if (cur) saved_env_[v] = cur;
            ::unsetenv(v);
        }
        // Create a minimal valid pairs CSV
        csv_path_ = tmp_path("pairs.csv");
        write_file(csv_path_, kMinimalCsv);
        ::setenv("PAIRS_CSV", csv_path_.c_str(), 1);
    }

    void TearDown() override {
        rm_file(csv_path_);
        ::unlink(".env");  // ensure dotenv fixture files never leak across tests
        // Clear anything the test may have set
        for (const char* v : kVars) ::unsetenv(v);
        // Restore original values
        for (const auto& [k, v] : saved_env_)
            ::setenv(k.c_str(), v.c_str(), 1);
    }

    void set_required() {
        ::setenv("KITE_API_KEY",      "test_api_key",   1);
        ::setenv("KITE_ACCESS_TOKEN", "test_token",     1);
    }
};

// ─── 1. Missing required vars throw ──────────────────────────────────────────

TEST_F(ConfigTest, MissingApiKeyThrows) {
    ::setenv("KITE_ACCESS_TOKEN", "token", 1);
    EXPECT_THROW(load_config(), std::runtime_error)
        << "load_config must throw when KITE_API_KEY is absent";
}

TEST_F(ConfigTest, MissingAccessTokenThrows) {
    ::setenv("KITE_API_KEY", "key", 1);
    EXPECT_THROW(load_config(), std::runtime_error)
        << "load_config must throw when KITE_ACCESS_TOKEN is absent";
}

TEST_F(ConfigTest, EmptyApiKeyThrows) {
    ::setenv("KITE_API_KEY",      "",      1);
    ::setenv("KITE_ACCESS_TOKEN", "token", 1);
    EXPECT_THROW(load_config(), std::runtime_error);
}

// ─── 2. Happy-path defaults ───────────────────────────────────────────────────

TEST_F(ConfigTest, DefaultsLoadedWhenOptionalVarsAbsent) {
    set_required();
    Config cfg = load_config();

    EXPECT_EQ(cfg.api_key,     "test_api_key");
    EXPECT_EQ(cfg.access_token,"test_token");
    EXPECT_DOUBLE_EQ(cfg.z_entry,          DEFAULT_Z_ENTRY);
    EXPECT_DOUBLE_EQ(cfg.z_exit,           DEFAULT_Z_EXIT);
    EXPECT_DOUBLE_EQ(cfg.z_stoploss,       DEFAULT_Z_STOPLOSS);
    EXPECT_EQ(cfg.spread_window,           60);
    EXPECT_DOUBLE_EQ(cfg.portfolio_value,  500000.0);
    EXPECT_DOUBLE_EQ(cfg.daily_loss_limit, 0.02);
    EXPECT_EQ(cfg.max_active_pairs,        10);
    EXPECT_EQ(cfg.nifty_token,             256265u);
}

// ─── 3. Optional vars parsed correctly ───────────────────────────────────────

TEST_F(ConfigTest, OptionalDoubleVarsOverrideDefaults) {
    set_required();
    ::setenv("Z_ENTRY",        "3.0",    1);
    ::setenv("Z_EXIT",         "0.8",    1);
    ::setenv("Z_STOPLOSS",     "5.0",    1);
    ::setenv("PORTFOLIO_VALUE","750000", 1);
    ::setenv("RISK_PER_PAIR",  "0.03",   1);
    ::setenv("DAILY_LOSS_LIMIT","0.03",  1);

    Config cfg = load_config();
    EXPECT_DOUBLE_EQ(cfg.z_entry,          3.0);
    EXPECT_DOUBLE_EQ(cfg.z_exit,           0.8);
    EXPECT_DOUBLE_EQ(cfg.z_stoploss,       5.0);
    EXPECT_DOUBLE_EQ(cfg.portfolio_value,  750000.0);
    EXPECT_DOUBLE_EQ(cfg.risk_per_pair,    0.03);
    EXPECT_DOUBLE_EQ(cfg.daily_loss_limit, 0.03);
}

TEST_F(ConfigTest, OptionalIntVarsOverrideDefaults) {
    set_required();
    ::setenv("SPREAD_WINDOW",    "120", 1);
    ::setenv("MAX_ACTIVE_PAIRS", "5",   1);
    ::setenv("MAX_HOLDING_BARS", "60",  1);

    Config cfg = load_config();
    EXPECT_EQ(cfg.spread_window,    120);
    EXPECT_EQ(cfg.max_active_pairs, 5);
    EXPECT_EQ(cfg.max_holding_bars, 60);
}

TEST_F(ConfigTest, BadDoubleEnvUsesDefault) {
    set_required();
    ::setenv("Z_ENTRY", "not_a_number", 1);

    Config cfg = load_config();
    EXPECT_DOUBLE_EQ(cfg.z_entry, DEFAULT_Z_ENTRY)
        << "Unparseable double must fall back to compile-time default";
}

TEST_F(ConfigTest, BadIntEnvUsesDefault) {
    set_required();
    ::setenv("SPREAD_WINDOW", "bad", 1);

    Config cfg = load_config();
    EXPECT_EQ(cfg.spread_window, 60)
        << "Unparseable int must fall back to compile-time default";
}

TEST_F(ConfigTest, NiftyTokenParsedCorrectly) {
    set_required();
    ::setenv("NIFTY_TOKEN", "12345", 1);

    Config cfg = load_config();
    EXPECT_EQ(cfg.nifty_token, 12345u);
}

TEST_F(ConfigTest, BadNiftyTokenSilentlyUsesDefault) {
    set_required();
    ::setenv("NIFTY_TOKEN", "not_a_uint", 1);

    // Should not throw; default 256265 is retained
    Config cfg;
    EXPECT_NO_THROW(cfg = load_config());
    EXPECT_EQ(cfg.nifty_token, 256265u);
}

// ─── 4. pairs CSV parsing ─────────────────────────────────────────────────────

TEST_F(ConfigTest, CsvHappyPath) {
    set_required();
    Config cfg = load_config();

    ASSERT_EQ(cfg.pairs.size(), 1u);
    EXPECT_EQ(cfg.pairs[0].token_a,    1001u);
    EXPECT_EQ(cfg.pairs[0].symbol_a,   "AAA");
    EXPECT_EQ(cfg.pairs[0].token_b,    1002u);
    EXPECT_EQ(cfg.pairs[0].symbol_b,   "BBB");
    EXPECT_DOUBLE_EQ(cfg.pairs[0].beta,      1.5);
    EXPECT_DOUBLE_EQ(cfg.pairs[0].half_life, 30.0);
}

TEST_F(ConfigTest, CsvHeaderAndCommentsSkipped) {
    // CSV with multiple comment lines and a header — only one data row
    write_file(csv_path_,
        "# file-level comment\n"
        "token_a,exchange_a,symbol_a,token_b,exchange_b,symbol_b,beta,half_life\n"
        "# another comment\n"
        "\n"                // blank line
        "2001,NSE,XYZ,2002,NSE,ABC,1.0,60.0\n");

    set_required();
    Config cfg = load_config();

    ASSERT_EQ(cfg.pairs.size(), 1u);
    EXPECT_EQ(cfg.pairs[0].token_a, 2001u);
}

TEST_F(ConfigTest, CsvBetaDefaultsToOneWhenOmitted) {
    write_file(csv_path_,
        "3001,NSE,P,3002,NSE,Q\n");  // only 6 fields — no beta / half_life

    set_required();
    Config cfg = load_config();

    ASSERT_EQ(cfg.pairs.size(), 1u);
    EXPECT_DOUBLE_EQ(cfg.pairs[0].beta,      1.0);
    EXPECT_DOUBLE_EQ(cfg.pairs[0].half_life, 60.0);
}

TEST_F(ConfigTest, CsvMalformedLinesSkipped) {
    write_file(csv_path_,
        "bad_line\n"                     // too few fields
        "also,bad\n"                     // too few fields
        "4001,NSE,A,4002,NSE,B,1.0\n"); // valid

    set_required();
    Config cfg = load_config();

    ASSERT_EQ(cfg.pairs.size(), 1u)
        << "Malformed lines must be silently skipped";
    EXPECT_EQ(cfg.pairs[0].token_a, 4001u);
}

TEST_F(ConfigTest, CsvMultiplePairsLoaded) {
    write_file(csv_path_,
        "1001,NSE,A,1002,NSE,B,1.0,60.0\n"
        "2001,NSE,C,2002,NSE,D,2.0,45.0\n"
        "3001,NSE,E,3002,NSE,F,0.5,90.0\n");

    set_required();
    Config cfg = load_config();

    EXPECT_EQ(cfg.pairs.size(), 3u);
    EXPECT_EQ(cfg.pairs[1].token_a,  2001u);
    EXPECT_DOUBLE_EQ(cfg.pairs[2].beta, 0.5);
}

TEST_F(ConfigTest, MissingCsvFileThrows) {
    rm_file(csv_path_);
    // PAIRS_CSV still points to the (now deleted) file
    set_required();

    EXPECT_THROW(load_config(), std::runtime_error)
        << "Missing pairs CSV must throw";
}

TEST_F(ConfigTest, EmptyCsvThrows) {
    write_file(csv_path_, "# only a comment\n");

    set_required();
    EXPECT_THROW(load_config(), std::runtime_error)
        << "Zero valid pairs must throw";
}

// ─── 5. dotenv loading ───────────────────────────────────────────────────────

TEST_F(ConfigTest, DotenvSetsVarsFromFile) {
    // Write a .env in the current working directory so try_load_dotenv() picks it up.
    // Unlink it in cleanup below even if the test fails.
    write_file(".env",
        "# dotenv comment\n"
        "KITE_API_KEY=dotenv_key\n"
        "KITE_ACCESS_TOKEN=dotenv_token\n"
        "\n"                                    // blank line — must not crash
        "SPREAD_WINDOW=99\n");

    // Env vars are NOT set (SetUp unset them), so dotenv values will be used.
    Config cfg;
    std::runtime_error err("");
    bool threw = false;
    try {
        cfg = load_config();
    } catch (const std::runtime_error& e) {
        threw = true;
        err = e;
    }

    ::unlink(".env");
    // Also clear what dotenv injected so later tests aren't affected
    ::unsetenv("KITE_API_KEY");
    ::unsetenv("KITE_ACCESS_TOKEN");
    ::unsetenv("SPREAD_WINDOW");

    ASSERT_FALSE(threw) << "load_config threw: " << err.what();
    EXPECT_EQ(cfg.api_key,      "dotenv_key");
    EXPECT_EQ(cfg.access_token, "dotenv_token");
    EXPECT_EQ(cfg.spread_window, 99);
}

TEST_F(ConfigTest, DotenvDoesNotOverwriteExistingEnvVar) {
    // Set the var BEFORE writing .env.
    // dotenv must not overwrite an existing env var (setenv with overwrite=0).
    ::setenv("KITE_API_KEY", "shell_key", 1);

    write_file(".env",
        "KITE_API_KEY=dotenv_key\n"
        "KITE_ACCESS_TOKEN=dotenv_token\n");

    Config cfg;
    try { cfg = load_config(); } catch (...) {}

    ::unlink(".env");
    ::unsetenv("KITE_ACCESS_TOKEN");

    EXPECT_EQ(cfg.api_key, "shell_key")
        << "dotenv must not overwrite a variable that was already in the environment";
}

TEST_F(ConfigTest, DotenvStripsDoubleQuotes) {
    write_file(".env",
        "KITE_API_KEY=\"quoted_key\"\n"
        "KITE_ACCESS_TOKEN=\"quoted_token\"\n");

    Config cfg;
    try { cfg = load_config(); } catch (...) {}
    ::unlink(".env");
    ::unsetenv("KITE_API_KEY");
    ::unsetenv("KITE_ACCESS_TOKEN");

    EXPECT_EQ(cfg.api_key,      "quoted_key");
    EXPECT_EQ(cfg.access_token, "quoted_token");
}

TEST_F(ConfigTest, DotenvStripsSingleQuotes) {
    write_file(".env",
        "KITE_API_KEY='sq_key'\n"
        "KITE_ACCESS_TOKEN='sq_token'\n");

    Config cfg;
    try { cfg = load_config(); } catch (...) {}
    ::unlink(".env");
    ::unsetenv("KITE_API_KEY");
    ::unsetenv("KITE_ACCESS_TOKEN");

    EXPECT_EQ(cfg.api_key, "sq_key");
}

TEST_F(ConfigTest, DotenvStripsInlineComment) {
    write_file(".env",
        "KITE_API_KEY=inline_key #trailing comment\n"
        "KITE_ACCESS_TOKEN=inline_token\n");

    Config cfg;
    try { cfg = load_config(); } catch (...) {}
    ::unlink(".env");
    ::unsetenv("KITE_API_KEY");
    ::unsetenv("KITE_ACCESS_TOKEN");

    EXPECT_EQ(cfg.api_key, "inline_key");
}

} // namespace
} // namespace statarb
