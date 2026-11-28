#ifndef CHAT_LOGGING_H
#define CHAT_LOGGING_H

#include "CommLogger.h"
#include <cstdarg>
#include <vector>

// Chat sources pass a trailing '\n' in every format string; strip it before
// handing the line to the project logger, which adds its own newline.
namespace chatlog {

inline void emit(int level, const char* fmt, va_list args)
{
    va_list probe;
    va_copy(probe, args);
    int n = vsnprintf(nullptr, 0, fmt, probe);
    va_end(probe);
    if (n <= 0) {
        return;
    }
    std::vector<char> buf((size_t)n + 1);
    vsnprintf(buf.data(), buf.size(), fmt, args);
    while (n > 0 && buf[(size_t)n - 1] == '\n') {
        buf[--n] = '\0';
    }
    switch (level) {
    case 0: LOG_INF("%s", buf.data()); break;
    case 1: LOG_WRN("%s", buf.data()); break;
    default: LOG_ERR("%s", buf.data()); break;
    }
}

inline void info(const char* fmt, ...) {
    va_list ap; va_start(ap, fmt); emit(0, fmt, ap); va_end(ap);
}
inline void warn(const char* fmt, ...) {
    va_list ap; va_start(ap, fmt); emit(1, fmt, ap); va_end(ap);
}
inline void error(const char* fmt, ...) {
    va_list ap; va_start(ap, fmt); emit(2, fmt, ap); va_end(ap);
}

} // namespace chatlog

#define LOGI(...) chatlog::info(__VA_ARGS__)
#define LOGW(...) chatlog::warn(__VA_ARGS__)
#define LOGE(...) chatlog::error(__VA_ARGS__)

#endif // CHAT_LOGGING_H
