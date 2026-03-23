#include "order_manager.hpp"
#include "log.hpp"

#include <stdexcept>
#include <string>

namespace statarb {

OrderManager::OrderManager(const Config& cfg)
    : kite_(cfg.api_key), cfg_(cfg) {
    kite_.setAccessToken(cfg.access_token);
}

std::string OrderManager::place_limit(const std::string& exchange,
                                       const std::string& symbol,
                                       const std::string& tx_type,
                                       int quantity,
                                       double price) {
    log_info("order_manager",
        tx_type + " " + std::to_string(quantity) + " " +
        exchange + ":" + symbol + " LIMIT @ " + std::to_string(price));

    auto params = kiteconnect::placeOrderParams()
        .Variety("regular")
        .Exchange(exchange)
        .Symbol(symbol)
        .TransactionType(tx_type)
        .Quantity(quantity)
        .Product("MIS")
        .OrderType("LIMIT")
        .Price(price)
        .Validity("DAY");

    return kite_.placeOrder(params);
}

// ---------------------------------------------------------------------------
// Two-leg helpers — place leg A then leg B as fast as the network allows.
// No artificial sleep: any rate-limit enforcement is the server's responsibility.
// On leg B failure, cancel leg A to keep position flat.
// ---------------------------------------------------------------------------

LegOrderResult OrderManager::open_long_a(const PairState& state,
                                          const TradingSignal& sig) {
    LegOrderResult res;
    std::lock_guard<std::mutex> lk(mtx_);
    try {
        res.order_id_a = place_limit(
            state.cfg.exchange_a, state.cfg.symbol_a,
            "BUY", sig.quantity_a, sig.ask_a);
        try {
            res.order_id_b = place_limit(
                state.cfg.exchange_b, state.cfg.symbol_b,
                "SELL", sig.quantity_b, sig.bid_b);
            res.success = true;
        } catch (const std::exception& e) {
            res.error = std::string("leg B failed: ") + e.what();
            log_error("order_manager", res.error + " — cancelling leg A " + res.order_id_a);
            try { kite_.cancelOrder("regular", res.order_id_a); } catch (...) {}
        }
    } catch (const std::exception& e) {
        res.error = std::string("leg A failed: ") + e.what();
        log_error("order_manager", res.error);
    }
    return res;
}

LegOrderResult OrderManager::open_short_a(const PairState& state,
                                           const TradingSignal& sig) {
    LegOrderResult res;
    std::lock_guard<std::mutex> lk(mtx_);
    try {
        res.order_id_a = place_limit(
            state.cfg.exchange_a, state.cfg.symbol_a,
            "SELL", sig.quantity_a, sig.bid_a);
        try {
            res.order_id_b = place_limit(
                state.cfg.exchange_b, state.cfg.symbol_b,
                "BUY", sig.quantity_b, sig.ask_b);
            res.success = true;
        } catch (const std::exception& e) {
            res.error = std::string("leg B failed: ") + e.what();
            log_error("order_manager", res.error + " — cancelling leg A " + res.order_id_a);
            try { kite_.cancelOrder("regular", res.order_id_a); } catch (...) {}
        }
    } catch (const std::exception& e) {
        res.error = std::string("leg A failed: ") + e.what();
        log_error("order_manager", res.error);
    }
    return res;
}

LegOrderResult OrderManager::close_long_a(const PairState& state,
                                           const TradingSignal& sig) {
    LegOrderResult res;
    std::lock_guard<std::mutex> lk(mtx_);
    try {
        res.order_id_a = place_limit(
            state.cfg.exchange_a, state.cfg.symbol_a,
            "SELL", sig.quantity_a, sig.bid_a);
        try {
            res.order_id_b = place_limit(
                state.cfg.exchange_b, state.cfg.symbol_b,
                "BUY", sig.quantity_b, sig.ask_b);
            res.success = true;
        } catch (const std::exception& e) {
            res.error = std::string("close leg B failed: ") + e.what();
            log_error("order_manager", res.error);
            // Don't cancel leg A close — safer to be partially flat than fully long
        }
    } catch (const std::exception& e) {
        res.error = std::string("close leg A failed: ") + e.what();
        log_error("order_manager", res.error);
    }
    return res;
}

LegOrderResult OrderManager::close_short_a(const PairState& state,
                                            const TradingSignal& sig) {
    LegOrderResult res;
    std::lock_guard<std::mutex> lk(mtx_);
    try {
        res.order_id_a = place_limit(
            state.cfg.exchange_a, state.cfg.symbol_a,
            "BUY", sig.quantity_a, sig.ask_a);
        try {
            res.order_id_b = place_limit(
                state.cfg.exchange_b, state.cfg.symbol_b,
                "SELL", sig.quantity_b, sig.bid_b);
            res.success = true;
        } catch (const std::exception& e) {
            res.error = std::string("close leg B failed: ") + e.what();
            log_error("order_manager", res.error);
        }
    } catch (const std::exception& e) {
        res.error = std::string("close leg A failed: ") + e.what();
        log_error("order_manager", res.error);
    }
    return res;
}

void OrderManager::cancel(const std::string& order_id) {
    if (order_id.empty()) return;
    std::lock_guard<std::mutex> lk(mtx_);
    try {
        kite_.cancelOrder("regular", order_id);
        log_info("order_manager", "cancelled order " + order_id);
    } catch (const std::exception& e) {
        log_warn("order_manager", "cancel failed for " + order_id + ": " + e.what());
    }
}

void OrderManager::square_off_all(const std::vector<PairState>& pairs) {
    log_info("order_manager", "squaring off all open positions (EOD)");
    std::lock_guard<std::mutex> lk(mtx_);
    for (const auto& p : pairs) {
        if (p.position == PairPosition::FLAT) continue;
        try {
            if (p.position == PairPosition::LONG_A_SHORT_B) {
                auto pa = kiteconnect::placeOrderParams()
                    .Variety("regular").Exchange(p.cfg.exchange_a)
                    .Symbol(p.cfg.symbol_a).TransactionType("SELL")
                    .Quantity(p.quantity_a).Product("MIS").OrderType("MARKET");
                kite_.placeOrder(pa);

                auto pb = kiteconnect::placeOrderParams()
                    .Variety("regular").Exchange(p.cfg.exchange_b)
                    .Symbol(p.cfg.symbol_b).TransactionType("BUY")
                    .Quantity(p.quantity_b).Product("MIS").OrderType("MARKET");
                kite_.placeOrder(pb);

            } else { // SHORT_A_LONG_B
                auto pa = kiteconnect::placeOrderParams()
                    .Variety("regular").Exchange(p.cfg.exchange_a)
                    .Symbol(p.cfg.symbol_a).TransactionType("BUY")
                    .Quantity(p.quantity_a).Product("MIS").OrderType("MARKET");
                kite_.placeOrder(pa);

                auto pb = kiteconnect::placeOrderParams()
                    .Variety("regular").Exchange(p.cfg.exchange_b)
                    .Symbol(p.cfg.symbol_b).TransactionType("SELL")
                    .Quantity(p.quantity_b).Product("MIS").OrderType("MARKET");
                kite_.placeOrder(pb);
            }
            log_info("order_manager", "squared off " +
                     p.cfg.symbol_a + "/" + p.cfg.symbol_b);
        } catch (const std::exception& e) {
            log_error("order_manager",
                std::string("square-off failed for ") +
                p.cfg.symbol_a + "/" + p.cfg.symbol_b + ": " + e.what());
        }
    }
}

} // namespace statarb
