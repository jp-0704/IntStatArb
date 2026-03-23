/*
 * auth — Kite Connect OAuth login tool for IndiStatArb
 *
 * Prints the login URL, waits for you to paste the request_token,
 * exchanges it for an access token, and writes it to .env.
 *
 * Usage (run once each morning before market open):
 *   cd /home/jp/projects/Algo/stat_bot2
 *   ./build/auth
 *
 * Requires in .env:
 *   KITE_API_KEY=xxxx
 *   KITE_API_SECRET=xxxx
 */

#include <fstream>
#include <iostream>
#include <string>

#include "config.hpp"
#include "kitepp.hpp"

namespace kc = kiteconnect;

// Update or insert a key=value line in a .env file
static void write_token_to_env(const std::string& path, const std::string& token) {
    // Read existing lines
    std::vector<std::string> lines;
    bool found = false;
    {
        std::ifstream in(path);
        std::string line;
        while (std::getline(in, line)) {
            if (line.rfind("KITE_ACCESS_TOKEN=", 0) == 0) {
                lines.push_back("KITE_ACCESS_TOKEN=" + token);
                found = true;
            } else {
                lines.push_back(line);
            }
        }
    }
    if (!found) lines.push_back("KITE_ACCESS_TOKEN=" + token);

    std::ofstream out(path);
    for (const auto& l : lines) out << l << "\n";
}

int main() {
    statarb::Config cfg;
    try {
        cfg = statarb::load_config();
    } catch (const std::exception& e) {
        std::cerr << "config error: " << e.what() << "\n";
        return 1;
    }

    if (cfg.api_secret.empty()) {
        std::cerr << "error: KITE_API_SECRET not set in .env\n";
        return 1;
    }

    try {
        kc::kite kite(cfg.api_key);

        std::cerr << "\n=== IndiStatArb — Kite Connect Login ===\n\n";
        std::cerr << "1. Open this URL in your browser:\n\n";
        std::cerr << "   " << kite.loginURL() << "\n\n";
        std::cerr << "2. Log in with your Zerodha credentials.\n";
        std::cerr << "   You will be redirected to your redirect URL.\n";
        std::cerr << "   Copy the 'request_token' value from the URL.\n\n";
        std::cerr << "Enter request_token: ";

        std::string req_token;
        std::cin >> req_token;
        if (req_token.empty()) {
            std::cerr << "error: empty request_token\n";
            return 1;
        }

        std::string access_token =
            kite.generateSession(req_token, cfg.api_secret).tokens.accessToken;
        kite.setAccessToken(access_token);

        // Verify with a profile call
        kc::userProfile profile = kite.profile();
        std::cerr << "\nLogged in as: " << profile.userName
                  << " (" << profile.email << ")\n";

        // Write token to .env
        write_token_to_env(".env", access_token);
        std::cerr << "\nKITE_ACCESS_TOKEN written to .env\n";
        std::cerr << "Token is valid until midnight today.\n\n";
        std::cerr << "Now run:  ./build/statarb\n\n";

    } catch (kc::kiteppException& e) {
        std::cerr << "kite error " << e.code() << ": " << e.message() << "\n";
        return 1;
    } catch (kc::libException& e) {
        std::cerr << "lib error: " << e.what() << "\n";
        return 1;
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << "\n";
        return 1;
    }

    return 0;
}
