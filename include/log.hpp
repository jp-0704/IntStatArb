#pragma once

#include <cstdio>
#include <mutex>
#include <string>

namespace statarb {

enum class LogLevel { DEBUG, INFO, WARN, ERROR };

class Logger {
  public:
    static Logger& instance() {
        static Logger inst;
        return inst;
    }

    void set_level(LogLevel level) { min_level_ = level; }

    void log(LogLevel level, const std::string& tag, const std::string& msg);

  private:
    Logger() = default;
    std::mutex mu_;
    LogLevel min_level_ = LogLevel::INFO;

    const char* level_str(LogLevel l) const {
        switch (l) {
            case LogLevel::DEBUG: return "DEBUG";
            case LogLevel::INFO:  return "INFO ";
            case LogLevel::WARN:  return "WARN ";
            case LogLevel::ERROR: return "ERROR";
        }
        return "?????";
    }
};

inline void log_debug(const std::string& tag, const std::string& msg) {
    Logger::instance().log(LogLevel::DEBUG, tag, msg);
}
inline void log_info(const std::string& tag, const std::string& msg) {
    Logger::instance().log(LogLevel::INFO, tag, msg);
}
inline void log_warn(const std::string& tag, const std::string& msg) {
    Logger::instance().log(LogLevel::WARN, tag, msg);
}
inline void log_error(const std::string& tag, const std::string& msg) {
    Logger::instance().log(LogLevel::ERROR, tag, msg);
}

} // namespace statarb
