#include "core/log.hpp"

#include <chrono>
#include <cstdio>
#include <deque>
#include <mutex>

namespace helios {
namespace {

constexpr size_t kMaxLogEntries = 2048;

struct LogState {
    std::mutex mutex;
    std::deque<LogEntry> entries;
    std::chrono::steady_clock::time_point startTime = std::chrono::steady_clock::now();
    bool consoleToStderr = false;
};

LogState& getState() {
    static LogState state;
    return state;
}

const char* levelLabel(LogLevel level) {
    switch (level) {
        case LogLevel::Trace: return "TRACE";
        case LogLevel::Info:  return "INFO ";
        case LogLevel::Warn:  return "WARN ";
        case LogLevel::Error: return "ERROR";
    }
    return "INFO ";
}

} // namespace

void Log::write(LogLevel level, const std::string& category, const std::string& message) {
    LogState& state = getState();
    double elapsed = 0.0;
    bool toStderr = false;
    {
        std::lock_guard<std::mutex> lock(state.mutex);
        const auto now = std::chrono::steady_clock::now();
        elapsed = std::chrono::duration<double>(now - state.startTime).count();
        if (state.entries.size() >= kMaxLogEntries) {
            state.entries.pop_front();
        }
        state.entries.push_back(LogEntry{level, category, message, elapsed});
        toStderr = state.consoleToStderr;
    }

    FILE* out = (toStderr || level == LogLevel::Error || level == LogLevel::Warn) ? stderr : stdout;
    std::fprintf(out, "[%7.3f] [%s] [%s] %s\n", elapsed, levelLabel(level), category.c_str(), message.c_str());
    std::fflush(out);
}

std::vector<LogEntry> Log::snapshot() {
    LogState& state = getState();
    std::lock_guard<std::mutex> lock(state.mutex);
    return {state.entries.begin(), state.entries.end()};
}

void Log::clear() {
    LogState& state = getState();
    std::lock_guard<std::mutex> lock(state.mutex);
    state.entries.clear();
}

size_t Log::count() {
    LogState& state = getState();
    std::lock_guard<std::mutex> lock(state.mutex);
    return state.entries.size();
}

void Log::setConsoleToStderr(bool enable) {
    LogState& state = getState();
    std::lock_guard<std::mutex> lock(state.mutex);
    state.consoleToStderr = enable;
}

} // namespace helios
