#include "spread_calc.hpp"

#include <cmath>

namespace statarb {

// ---------------------------------------------------------------------------
// Welford online algorithm helpers
// ---------------------------------------------------------------------------

static void welford_add(SpreadState& s, double x) {
    ++s.wf_count;
    double delta  = x - s.wf_mean;
    s.wf_mean    += delta / s.wf_count;
    double delta2 = x - s.wf_mean;
    s.wf_m2      += delta * delta2;
}

static void welford_remove(SpreadState& s, double x) {
    if (s.wf_count <= 1) { s.wf_count = 0; s.wf_mean = 0.0; s.wf_m2 = 0.0; return; }
    // Compute new mean before updating M2 (both factors differ: one uses old, one new mean)
    double new_mean = (s.wf_mean * s.wf_count - x) / (s.wf_count - 1);
    s.wf_m2  -= (x - s.wf_mean) * (x - new_mean);
    if (s.wf_m2 < 0.0) s.wf_m2 = 0.0; // guard floating-point drift
    s.wf_mean = new_mean;
    --s.wf_count;
}

// ---------------------------------------------------------------------------
// push() — O(1) ring buffer insert with Welford update.
// No heap allocations after the first call (ring_buf is preallocated once).
//
// Ring layout: rb_head points to the oldest element.
// When the ring is full, the oldest element is evicted before the new one
// is inserted at the same slot (overwrite-in-place after advancing rb_head).
// When not yet full: rb_head stays 0 and new elements append at wf_count.
// ---------------------------------------------------------------------------
void SpreadCalc::push(SpreadState& state, double new_spread) {
    // Lazy one-time allocation (window is known by first tick)
    if (state.ring_buf.empty())
        state.ring_buf.assign(state.window, 0.0);

    const bool full = (state.wf_count == state.window);

    int insert_pos;
    if (full) {
        // Evict oldest: remove from Welford, advance head
        welford_remove(state, state.ring_buf[state.rb_head]);
        insert_pos   = state.rb_head;
        state.rb_head = (state.rb_head + 1) % state.window;
    } else {
        // Still filling up: rb_head == 0, elements occupy [0, wf_count-1]
        insert_pos = state.wf_count;
    }

    state.ring_buf[insert_pos] = new_spread;
    welford_add(state, new_spread);

    state.mu    = state.wf_mean;
    state.sigma = (state.wf_count > 1)
                    ? std::sqrt(state.wf_m2 / (state.wf_count - 1))
                    : 1.0;
    if (state.sigma < 1e-8) state.sigma = 1e-8; // guard division by zero
}

SpreadState& SpreadCalc::update(SpreadState& state,
                                 double price_a,
                                 double price_b,
                                 double beta) {
    // Stale/zero ticks during auction or circuit-breaker periods
    if (price_a <= 0.0 || price_b <= 0.0) return state;

    // Spread: log(P_a) - beta * log(P_b)
    state.spread = std::log(price_a) - beta * std::log(price_b);
    push(state, state.spread);

    // Report z-score only after warm-up period is complete
    state.z_score = (state.wf_count >= state.window)
                    ? (state.spread - state.mu) / state.sigma
                    : 0.0;

    return state;
}

} // namespace statarb
