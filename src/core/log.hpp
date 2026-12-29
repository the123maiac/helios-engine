#pragma once

#include <cstddef>
#include <format>
#include <string>
#include <utility>
#include <vector>

namespace helios {

enum class LogLevel {
    Trace = 0,
    Info = 1,
    Warn = 2,
    Error = 3
};

struct LogEntry {
    LogLevel level = LogLevel::Info;
    std::string category{};
    std::string message{};
    double timestampSec = 0.0;
};

class Log {
public:
    static void write(LogLevel level, const std::string& category, const std::string& message);

    static void trace(const std::string& category, const std::string& message) {
        write(LogLevel::Trace, category, message);
    }
    static void info(const std::string& category, const std::string& message) {
        write(LogLevel::Info, category, message);
    }
    static void warn(const std::string& category, const std::string& message) {
        write(LogLevel::Warn, category, message);
    }
    static void error(const std::string& category, const std::string& message) {
        write(LogLevel::Error, category, message);
    }

    template <typename... Args>
    static void infof(const std::string& category, std::format_string<Args...> fmt, Args&&... args) {
        write(LogLevel::Info, category, std::format(fmt, std::forward<Args>(args)...));
    }

    template <typename... Args>
    static void warnf(const std::string& category, std::format_string<Args...> fmt, Args&&... args) {
        write(LogLevel::Warn, category, std::format(fmt, std::forward<Args>(args)...));
    }

    template <typename... Args>
    static void errorf(const std::string& category, std::format_string<Args...> fmt, Args&&... args) {
        write(LogLevel::Error, category, std::format(fmt, std::forward<Args>(args)...));
    }

    static std::vector<LogEntry> snapshot();
    static void clear();
    static size_t count();
    static void setConsoleToStderr(bool enable);
};

} // namespace helios

#define HELIOS_INFO(cat, ...)  ::helios::Log::infof((cat), __VA_ARGS__)
#define HELIOS_WARN(cat, ...)  ::helios::Log::warnf((cat), __VA_ARGS__)
#define HELIOS_ERROR(cat, ...) ::helios::Log::errorf((cat), __VA_ARGS__)
