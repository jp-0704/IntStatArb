// =============================================================================
// SpreadCalc unit tests
//
// Focus areas (quant-critical):
//  1. Warmup gate — z_score MUST be 0 until ring is full
//  2. Ring-buffer eviction — oldest value must be removed, not random element
//  3. Welford accuracy — mean/sigma must match brute-force reference
//  4. Z-score direction — sign must be correct (long signal needs z < -entry)
//  5. Edge cases — zero prices, constant spread (sigma floor), window=1
// =============================================================================

#include <cmath>
#include <numeric>
#include <vector>

#include <gtest/gtest.h>

#include "spread_calc.hpp"
#include "types.hpp"

namespace statarb {
namespace {

// Build a fresh SpreadState with the given window size.
SpreadState make_state(int window) {
    SpreadState s;
    s.window = window;
    return s;
}

// Push a raw spread value and return the resulting z_score.
double push_and_get_z(SpreadState& s, double spread_val) {
    // Use prices that produce the desired spread: spread = log(pa) - log(pb).
    // Simplest: fix pb = e (so log(pb)=1) and set pa = exp(spread_val + 1).
    const double pb   = std::exp(1.0);
    const double pa   = std::exp(spread_val + 1.0);
    SpreadCalc::update(s, pa, pb, /*beta=*/1.0);
    return s.z_score;
}

// Brute-force mean and sample-std of a vector of doubles.
std::pair<double, double> brute_stats(const std::vector<double>& v) {
    if (v.size() < 2) return {v.empty() ? 0.0 : v[0], 1.0};
    double mean = std::accumulate(v.begin(), v.end(), 0.0) / v.size();
    double sq   = 0.0;
    for (double x : v) sq += (x - mean) * (x - mean);
    return {mean, std::sqrt(sq / (v.size() - 1))};
}

// ─────────────────────────────────────────────────────────────────────────────
// 1. Warmup gate
// ─────────────────────────────────────────────────────────────────────────────

TEST(SpreadCalc, ZScoreIsZeroDuringWarmup) {
    SpreadState s = make_state(5);
    for (int i = 0; i < 4; ++i) {  // one short of window
        double z = push_and_get_z(s, 0.01 * i);
        EXPECT_DOUBLE_EQ(z, 0.0)
            << "Expected z=0 during warmup at tick " << i;
    }
    EXPECT_EQ(s.wf_count, 4);
}

TEST(SpreadCalc, ZScoreActiveAfterWindowFull) {
    SpreadState s = make_state(3);
    // Push exactly 3 spread values with variation
    push_and_get_z(s, 0.01);
    push_and_get_z(s, -0.01);
    double z = push_and_get_z(s, 0.0);
    // z may be anything but NOT 0 (unless spread == mu by coincidence)
    // Just check it is now "active" (wf_count == window)
    EXPECT_EQ(s.wf_count, 3);
}

// ─────────────────────────────────────────────────────────────────────────────
// 2. Ring-buffer eviction — correctness of rolling window
// ─────────────────────────────────────────────────────────────────────────────

TEST(SpreadCalc, RingEvictsOldestElement) {
    // Window = 3. Push 4 values [A, B, C, D].
    // After 4th push, ring should contain [B, C, D] (A evicted).
    SpreadState s = make_state(3);

    const double A = 0.10, B = 0.20, C = 0.30, D = 0.40;
    push_and_get_z(s, A);
    push_and_get_z(s, B);
    push_and_get_z(s, C);
    push_and_get_z(s, D);  // evicts A

    ASSERT_EQ(s.wf_count, 3);

    // Brute-force expected mean and sigma for [B, C, D]
    auto [exp_mu, exp_sigma] = brute_stats({B, C, D});
    EXPECT_NEAR(s.mu,    exp_mu,    1e-9)
        << "Mean should be for [B,C,D] after A is evicted";
    EXPECT_NEAR(s.sigma, exp_sigma, 1e-9)
        << "Sigma should be for [B,C,D] after A is evicted";
}

TEST(SpreadCalc, RingEvictsCorrectlyOverMultipleCycles) {
    // Window = 3. Push 7 values and check mean matches brute-force
    // at every step after warmup.
    SpreadState s = make_state(3);
    std::vector<double> vals = {0.1, -0.1, 0.2, -0.2, 0.3, -0.3, 0.4};

    for (size_t i = 0; i < vals.size(); ++i) {
        push_and_get_z(s, vals[i]);

        if (i >= 2) {  // ring full from step 2
            std::vector<double> window_vals(
                vals.begin() + static_cast<int>(i) - 2,
                vals.begin() + static_cast<int>(i) + 1);
            auto [exp_mu, exp_sigma] = brute_stats(window_vals);
            EXPECT_NEAR(s.mu,    exp_mu,    1e-9) << "Step " << i;
            EXPECT_NEAR(s.sigma, exp_sigma, 1e-9) << "Step " << i;
        }
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// 3. Welford accuracy
// ─────────────────────────────────────────────────────────────────────────────

TEST(SpreadCalc, WelfordMeanMatchesBruteForce) {
    SpreadState s = make_state(10);
    std::vector<double> pushed;
    for (int i = 0; i < 10; ++i) {
        double v = (i % 3 == 0) ? 0.05 : -0.03;
        push_and_get_z(s, v);
        pushed.push_back(v);
    }
    auto [exp_mu, exp_sigma] = brute_stats(pushed);
    EXPECT_NEAR(s.mu,    exp_mu,    1e-9);
    EXPECT_NEAR(s.sigma, exp_sigma, 1e-9);
}

TEST(SpreadCalc, WelfordMeanAfterEviction) {
    // Window = 5. Push 8 values; verify rolling mean matches brute force
    // on the last 5 at each step.
    SpreadState s = make_state(5);
    std::vector<double> vals = {1.0, -1.0, 2.0, -2.0, 3.0, -3.0, 4.0, -4.0};

    for (size_t i = 0; i < vals.size(); ++i) {
        push_and_get_z(s, vals[i]);
        if (i >= 4) {
            int start = static_cast<int>(i) - 4;
            std::vector<double> win(vals.begin() + start,
                                    vals.begin() + static_cast<int>(i) + 1);
            auto [exp_mu, _] = brute_stats(win);
            EXPECT_NEAR(s.mu, exp_mu, 1e-8) << "After step " << i;
        }
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// 4. Z-score direction and magnitude
// ─────────────────────────────────────────────────────────────────────────────

TEST(SpreadCalc, ZScoreSignIsCorrect) {
    // After warmup with spread ≈ 0, a large positive spread → positive z.
    // A large negative spread → negative z.
    SpreadState s = make_state(3);
    push_and_get_z(s, 0.0);
    push_and_get_z(s, 0.0);
    push_and_get_z(s, 0.0);  // warmup complete, mu=0, sigma=floor

    // Push a strongly positive spread → z > 0.
    // Note: with window=3 and a single outlier in a constant-zero ring the
    // maximum achievable z is (N-1)/√N = 2/√3 ≈ 1.15, so we only verify sign.
    double z_pos = push_and_get_z(s, 1.0);
    EXPECT_GT(z_pos, 0.0)
        << "Positive deviation from mean-zero spread must give positive z";

    // Reset and test negative direction
    SpreadState s2 = make_state(3);
    push_and_get_z(s2, 0.0);
    push_and_get_z(s2, 0.0);
    push_and_get_z(s2, 0.0);
    double z_neg = push_and_get_z(s2, -1.0);
    EXPECT_LT(z_neg, 0.0)
        << "Negative deviation from mean-zero spread must give negative z";
}

TEST(SpreadCalc, ZScoreNormalisedBySigma) {
    // Construct a scenario with known mean=0, sigma=0.1.
    // Window = 4: push [0.1, -0.1, 0.1, -0.1] → mean=0, sigma=0.1155...
    // Then push 0.3: new window = [-0.1, 0.1, -0.1, 0.3]
    // Expected z = (0.3 - new_mean) / new_sigma — verify independently.
    SpreadState s = make_state(4);
    std::vector<double> warmup = {0.1, -0.1, 0.1, -0.1};
    for (double v : warmup) push_and_get_z(s, v);

    double z = push_and_get_z(s, 0.3);

    // Brute-force expected: window is now [-0.1, 0.1, -0.1, 0.3]
    std::vector<double> win = {-0.1, 0.1, -0.1, 0.3};
    auto [exp_mu, exp_sigma] = brute_stats(win);
    double exp_z = (0.3 - exp_mu) / exp_sigma;

    EXPECT_NEAR(z, exp_z, 1e-8);
}

// ─────────────────────────────────────────────────────────────────────────────
// 5. Edge cases
// ─────────────────────────────────────────────────────────────────────────────

TEST(SpreadCalc, ZeroPriceIsIgnored) {
    SpreadState s = make_state(3);
    push_and_get_z(s, 0.0);
    push_and_get_z(s, 0.0);
    push_and_get_z(s, 0.0);
    int count_before = s.wf_count;

    // Feed a zero price — should be a no-op
    SpreadCalc::update(s, 0.0, 1000.0, 1.0);
    SpreadCalc::update(s, 1000.0, 0.0, 1.0);

    EXPECT_EQ(s.wf_count, count_before)
        << "Zero price must not change wf_count";
    EXPECT_DOUBLE_EQ(s.z_score, 0.0)
        << "Zero price must not change z_score";
}

TEST(SpreadCalc, NegativePriceIsIgnored) {
    SpreadState s = make_state(3);
    push_and_get_z(s, 0.0);
    push_and_get_z(s, 0.0);
    push_and_get_z(s, 0.0);
    int count_before = s.wf_count;

    SpreadCalc::update(s, -100.0, 1000.0, 1.0);
    EXPECT_EQ(s.wf_count, count_before);
}

TEST(SpreadCalc, ConstantSpreadSigmaIsFloored) {
    // All spread values identical → variance = 0.  sigma must be 1e-8 (not 0).
    SpreadState s = make_state(5);
    for (int i = 0; i < 10; ++i) push_and_get_z(s, 1.0);

    EXPECT_GE(s.sigma, 1e-9)
        << "Sigma must not be exactly 0 (would cause division-by-zero)";
    EXPECT_NEAR(s.mu, 1.0, 1e-9);
}

TEST(SpreadCalc, WindowOfOneDoesNotCrash) {
    SpreadState s = make_state(1);
    // First push fills the window → warmup complete
    push_and_get_z(s, 0.05);
    EXPECT_EQ(s.wf_count, 1);
    // Subsequent pushes should evict-and-insert without crashing
    push_and_get_z(s, -0.05);
    EXPECT_EQ(s.wf_count, 1);
    EXPECT_NEAR(s.mu, -0.05, 1e-9);
}

TEST(SpreadCalc, SpreadFormulaUsesLogRatio) {
    // spread = log(pa) - beta * log(pb)
    // With pa=1100, pb=1000, beta=1: spread = log(1.1) ≈ 0.09531
    SpreadState s = make_state(1);
    SpreadCalc::update(s, 1100.0, 1000.0, 1.0);
    EXPECT_NEAR(s.spread, std::log(1100.0 / 1000.0), 1e-10);
}

TEST(SpreadCalc, BetaScalesPbCorrectly) {
    // spread = log(pa) - beta * log(pb), beta = 0.5
    SpreadState s = make_state(1);
    SpreadCalc::update(s, 1000.0, 100.0, 0.5);
    double expected = std::log(1000.0) - 0.5 * std::log(100.0);
    EXPECT_NEAR(s.spread, expected, 1e-10);
}

TEST(SpreadCalc, LazyRingInitDoesNotReallocate) {
    // Calling update multiple times must not change ring_buf.data() after init.
    SpreadState s = make_state(5);
    push_and_get_z(s, 0.0);  // triggers first alloc
    const double* ptr = s.ring_buf.data();
    for (int i = 1; i < 20; ++i)
        push_and_get_z(s, 0.01 * i);
    EXPECT_EQ(s.ring_buf.data(), ptr)
        << "ring_buf must not reallocate after initial resize";
}

} // namespace
} // namespace statarb
