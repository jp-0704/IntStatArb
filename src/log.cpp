#include "log.hpp"

#include <chrono>
#include <cstdio>
#include <ctime>
#include <iomanip>
#include <sstream>

namespace statarb {

void Logger::log(LogLevel level, const std::string& tag, const std::string& msg) {
    if (level < min_level_) return;

    auto now = std::chrono::system_clock::now();
    auto ms  = std::chrono::duration_cast<std::chrono::milliseconds>(
                   now.time_since_epoch()) % 1000;
    std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm tm_utc{};
    gmtime_r(&t, &tm_utc);

    std::lock_guard<std::mutex> lk(mu_);
    std::fprintf(stderr,
        "[%04d-%02d-%02dT%02d:%02d:%02d.%03ldZ] [%s] [%s] %s\n",
        tm_utc.tm_year + 1900,
        tm_utc.tm_mon + 1,
        tm_utc.tm_mday,
        tm_utc.tm_hour,
        tm_utc.tm_min,
        tm_utc.tm_sec,
        static_cast<long>(ms.count()),
        level_str(level),
        tag.c_str(),
        msg.c_str());
}

} // namespace statarb
