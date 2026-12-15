#include "logger.h"
#include <iostream>
#include <cstdarg>
#include <cstring>

#ifdef _WIN32
    #include <windows.h>
#else
    #include <unistd.h>
#endif

// ---------------------------------------------------------------------------
// Construction / Destruction
// ---------------------------------------------------------------------------

Logger::Logger()
    : currentLevel_(LogLevel::WARN)
    , consoleLevel_(LogLevel::WARN)
    , fileLevel_(LogLevel::TRACE)
    , consoleOutput_(true)
    , fileOutput_(false)
    , colorSupport_(true) {

    // 检查是否支持颜色输出
#ifdef _WIN32
    HANDLE hConsole = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD mode;
    colorSupport_ = GetConsoleMode(hConsole, &mode) &&
                   SetConsoleMode(hConsole, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
#else
    colorSupport_ = isatty(fileno(stdout));
#endif
}

Logger::~Logger() {
    // 停止异步线程（如果正在运行）
    if (asyncEnabled_.load(std::memory_order_relaxed)) {
        enableAsyncMode(false);
    }

    std::lock_guard<std::mutex> lock(mutex_);
    if (fileStream_.is_open()) {
        fileStream_.close();
    }
}

// ---------------------------------------------------------------------------
// Singleton
// ---------------------------------------------------------------------------

Logger& Logger::getInstance() {
    static Logger instance;
    return instance;
}

// ---------------------------------------------------------------------------
// Basic configuration
// ---------------------------------------------------------------------------

void Logger::setLogLevel(LogLevel level) {
    currentLevel_.store(level, std::memory_order_relaxed);
}

void Logger::setLogFile(const std::string& filename) {
    std::lock_guard<std::mutex> lock(mutex_);
    filename_ = filename;
    if (fileStream_.is_open()) {
        fileStream_.close();
    }
    if (!filename.empty()) {
        fileStream_.open(filename, std::ios::app);
        fileOutput_ = fileStream_.is_open();
    }
}

void Logger::enableConsoleOutput(bool enable) {
    std::lock_guard<std::mutex> lock(mutex_);
    consoleOutput_ = enable;
}

void Logger::enableFileOutput(bool enable) {
    std::lock_guard<std::mutex> lock(mutex_);
    fileOutput_ = enable;
}

bool Logger::shouldLog(LogLevel level) const {
    return level != LogLevel::OFF && level >= currentLevel_.load(std::memory_order_relaxed);
}

void Logger::setConsoleLogLevel(LogLevel level) {
    consoleLevel_.store(level, std::memory_order_relaxed);
}

void Logger::setFileLogLevel(LogLevel level) {
    fileLevel_.store(level, std::memory_order_relaxed);
}

void Logger::setLogRotation(size_t max_size_bytes, int max_files) {
    std::lock_guard<std::mutex> lock(mutex_);
    max_log_size_ = max_size_bytes;
    max_log_files_ = max_files;
}

size_t Logger::getCurrentLogSize() const {
    if (filename_.empty()) {
        return 0;
    }
    std::ifstream in(filename_, std::ios::ate | std::ios::binary);
    if (!in.is_open()) {
        return 0;
    }
    return static_cast<size_t>(in.tellg());
}

// ---------------------------------------------------------------------------
// Time formatting
// ---------------------------------------------------------------------------

std::string Logger::getCurrentTime() {
    using namespace std::chrono;

    auto now = system_clock::now();
    auto time_t_val = system_clock::to_time_t(now);
    auto ms = duration_cast<milliseconds>(now.time_since_epoch()) % 1000;

    std::tm tm_buf;
#ifdef _WIN32
    localtime_s(&tm_buf, &time_t_val);
#else
    localtime_r(&time_t_val, &tm_buf);
#endif

    // Use a char buffer + strftime for better performance than ostringstream.
    char time_buf[32];
    std::strftime(time_buf, sizeof(time_buf), "%Y-%m-%d %H:%M:%S", &tm_buf);

    // Append milliseconds with fixed 3-digit width.
    char result[40];
    std::snprintf(result, sizeof(result), "%s.%03d", time_buf,
                  static_cast<int>(ms.count()));
    return std::string(result);
}

std::string Logger::getCurrentTimeISO8601() {
    using namespace std::chrono;

    auto now = system_clock::now();
    auto time_t_val = system_clock::to_time_t(now);
    auto ms = duration_cast<milliseconds>(now.time_since_epoch()) % 1000;

    std::tm tm_buf;
#ifdef _WIN32
    localtime_s(&tm_buf, &time_t_val);
#else
    localtime_r(&time_t_val, &tm_buf);
#endif

    char time_buf[32];
    std::strftime(time_buf, sizeof(time_buf), "%Y-%m-%dT%H:%M:%S", &tm_buf);

    char result[44];
    std::snprintf(result, sizeof(result), "%s.%03d", time_buf,
                  static_cast<int>(ms.count()));
    return std::string(result);
}

// ---------------------------------------------------------------------------
// Level / color helpers
// ---------------------------------------------------------------------------

std::string Logger::levelToString(LogLevel level) {
    switch (level) {
        case LogLevel::TRACE: return "TRACE";
        case LogLevel::DEBUG: return "DEBUG";
        case LogLevel::INFO:  return "INFO";
        case LogLevel::WARN:  return "WARN";
        case LogLevel::ERROR: return "ERROR";
        case LogLevel::FATAL: return "FATAL";
        default: return "UNKNOWN";
    }
}

std::string Logger::levelToJsonString(LogLevel level) {
    switch (level) {
        case LogLevel::TRACE: return "TRACE";
        case LogLevel::DEBUG: return "DEBUG";
        case LogLevel::INFO:  return "INFO";
        case LogLevel::WARN:  return "WARN";
        case LogLevel::ERROR: return "ERROR";
        case LogLevel::FATAL: return "FATAL";
        default: return "UNKNOWN";
    }
}

std::string Logger::getColorCode(LogLevel level) {
    if (!colorSupport_) return "";

    switch (level) {
        case LogLevel::TRACE: return "\033[37m";  // 白色
        case LogLevel::DEBUG: return "\033[36m";  // 青色
        case LogLevel::INFO:  return "\033[32m";  // 绿色
        case LogLevel::WARN:  return "\033[33m";  // 黄色
        case LogLevel::ERROR: return "\033[31m";  // 红色
        case LogLevel::FATAL: return "\033[35m";  // 洋红色
        default: return "";
    }
}

std::string Logger::resetColor() {
    return colorSupport_ ? "\033[0m" : "";
}

// ---------------------------------------------------------------------------
// Rate limiting
// ---------------------------------------------------------------------------

void Logger::setRateLimit(int max_messages_per_second) {
    rateLimit_.store(max_messages_per_second, std::memory_order_relaxed);
    rateCount_.store(0, std::memory_order_relaxed);
}

bool Logger::checkRateLimit() {
    int limit = rateLimit_.load(std::memory_order_relaxed);
    if (limit <= 0) return true;  // no limit

    using namespace std::chrono;
    auto now = steady_clock::now();
    auto now_rep = now.time_since_epoch().count();

    auto start_rep = rateWindowStart_.load(std::memory_order_relaxed);
    auto elapsed = now - steady_clock::time_point(steady_clock::duration(start_rep));

    // Reset counter every second.
    if (elapsed >= seconds(1)) {
        rateWindowStart_.store(now_rep, std::memory_order_relaxed);
        rateCount_.store(1, std::memory_order_relaxed);
        return true;
    }

    int count = rateCount_.fetch_add(1, std::memory_order_relaxed) + 1;
    return count <= limit;
}

// ---------------------------------------------------------------------------
// Context support
// ---------------------------------------------------------------------------

void Logger::setContext(const std::string& key, const std::string& value) {
    std::lock_guard<std::mutex> lock(mutex_);
    contextMap_[key] = value;
}

void Logger::clearContext(const std::string& key) {
    std::lock_guard<std::mutex> lock(mutex_);
    contextMap_.erase(key);
}

std::string Logger::buildContextString() {
    // Must be called under mutex_ or after acquiring context snapshot.
    if (contextMap_.empty()) return "";

    std::ostringstream oss;
    for (const auto& [k, v] : contextMap_) {
        oss << " [" << k << "=" << v << "]";
    }
    return oss.str();
}

// ---------------------------------------------------------------------------
// Synchronous write (internal)
// ---------------------------------------------------------------------------

void Logger::writeSync(const std::string& console_line, const std::string& file_line,
                       bool to_console, bool to_file) {
    // Must be called with mutex_ held.
    if (to_console) {
        std::cout << console_line << std::endl;
    }
    if (to_file && fileStream_.is_open()) {
        fileStream_ << file_line << std::endl;
        fileStream_.flush();
        RotateLogFileIfNeeded();
    }
}

// ---------------------------------------------------------------------------
// Core log method
// ---------------------------------------------------------------------------

void Logger::log(LogLevel level, const std::string& message,
                const char* file, int line, const char* function) {
    if (!shouldLog(level)) {
        return;
    }

    // Rate limiting check (done outside the lock for efficiency).
    if (!checkRateLimit()) {
        return;
    }

    // Prepare formatted lines under the lock so we can read the context map.
    std::string console_line;
    std::string file_line;
    bool to_console;
    bool to_file;

    {
        std::lock_guard<std::mutex> lock(mutex_);

        to_console = consoleOutput_ &&
                     level >= consoleLevel_.load(std::memory_order_relaxed);
        to_file = fileOutput_ && fileStream_.is_open() &&
                  level >= fileLevel_.load(std::memory_order_relaxed);

        if (!to_console && !to_file) return;

        std::string timeStr = getCurrentTime();
        std::string levelStr = levelToString(level);
        std::string contextStr = buildContextString();

        // Extract short filename.
        std::string filename(file);
        {
            size_t lastSlash = filename.find_last_of("/\\");
            if (lastSlash != std::string::npos) {
                filename = filename.substr(lastSlash + 1);
            }
        }

        // Build console line (with colors).
        if (to_console) {
            std::ostringstream oss;
            oss << getColorCode(level)
                << "[" << timeStr << "] "
                << "[" << levelStr << "] "
                << "[" << filename << ":" << line << ":" << function << "] "
                << message
                << contextStr
                << resetColor();
            console_line = oss.str();
        }

        // Build file line (no colors).
        if (to_file) {
            std::ostringstream oss;
            oss << "[" << timeStr << "] "
                << "[" << levelStr << "] "
                << "[" << filename << ":" << line << ":" << function << "] "
                << message
                << contextStr;
            file_line = oss.str();
        }
    }

    // Dispatch to async queue or write synchronously.
    if (asyncEnabled_.load(std::memory_order_relaxed)) {
        enqueueLog(console_line, file_line, to_console, to_file);
    } else {
        std::lock_guard<std::mutex> lock(mutex_);
        writeSync(console_line, file_line, to_console, to_file);
    }
}

void Logger::logWithStream(LogLevel level, const std::string& message,
                          const char* file, int line, const char* function) {
    log(level, message, file, line, function);
}

// ---------------------------------------------------------------------------
// Structured logging (JSON)
// ---------------------------------------------------------------------------

void Logger::logStructured(LogLevel level, const std::string& key,
                           const std::string& value, ...) {
    if (!shouldLog(level)) return;
    if (!checkRateLimit()) return;

    // Collect additional key-value pairs from variadic arguments.
    // The caller must pass key-value pairs as (const char*, const char*) and
    // terminate with a nullptr key.
    std::string json_body;

    {
        std::lock_guard<std::mutex> lock(mutex_);

        std::ostringstream oss;
        oss << "{\"ts\":\"" << getCurrentTimeISO8601() << "\""
            << ",\"level\":\"" << levelToJsonString(level) << "\"";

        // Persistent context.
        for (const auto& [ck, cv] : contextMap_) {
            oss << ",\"" << ck << "\":\"" << cv << "\"";
        }

        // Primary key-value.
        oss << ",\"" << key << "\":\"" << value << "\"";

        // Additional pairs.
        va_list ap;
        va_start(ap, value);
        while (true) {
            const char* k = va_arg(ap, const char*);
            if (k == nullptr) break;
            const char* v = va_arg(ap, const char*);
            oss << ",\"" << k << "\":\"" << (v ? v : "") << "\"";
        }
        va_end(ap);

        oss << "}";
        json_body = oss.str();
    }

    // Route through the normal path (async or sync) by using the console_line
    // for both console and file output.
    if (asyncEnabled_.load(std::memory_order_relaxed)) {
        enqueueLog(json_body, json_body, consoleOutput_, fileOutput_);
    } else {
        std::lock_guard<std::mutex> lock(mutex_);
        writeSync(json_body, json_body, consoleOutput_, fileOutput_);
    }
}

// ---------------------------------------------------------------------------
// Async logging
// ---------------------------------------------------------------------------

void Logger::enableAsyncMode(bool enable, size_t buffer_size) {
    bool wasEnabled = asyncEnabled_.exchange(enable, std::memory_order_acq_rel);

    if (enable && !wasEnabled) {
        // Start the background worker thread.
        asyncBufferLimit_ = buffer_size;
        asyncRunning_.store(true, std::memory_order_relaxed);
        asyncThread_ = std::thread(&Logger::asyncWorker, this);
    } else if (!enable && wasEnabled) {
        // Signal the worker to drain and exit.
        asyncRunning_.store(false, std::memory_order_relaxed);
        asyncCv_.notify_one();
        if (asyncThread_.joinable()) {
            asyncThread_.join();
        }
    }
}

void Logger::flushAsync() {
    if (!asyncEnabled_.load(std::memory_order_relaxed)) return;

    // Wait until the queue is drained.
    std::unique_lock<std::mutex> lock(asyncMutex_);
    asyncFlushCv_.wait(lock, [this]() {
        return asyncQueue_.empty();
    });
}

void Logger::enqueueLog(const std::string& console_line,
                        const std::string& file_line,
                        bool to_console, bool to_file) {
    {
        std::lock_guard<std::mutex> lock(asyncMutex_);
        // Drop the message if the buffer is full.
        if (asyncQueue_.size() >= asyncBufferLimit_) {
            return;
        }
        asyncQueue_.push({console_line, file_line, to_console, to_file});
    }
    asyncCv_.notify_one();
}

void Logger::asyncWorker() {
    while (true) {
        AsyncEntry entry;
        {
            std::unique_lock<std::mutex> lock(asyncMutex_);
            asyncCv_.wait(lock, [this]() {
                return !asyncQueue_.empty() ||
                       !asyncRunning_.load(std::memory_order_relaxed);
            });

            if (asyncQueue_.empty() &&
                !asyncRunning_.load(std::memory_order_relaxed)) {
                // Exiting — drain is complete.
                asyncFlushCv_.notify_all();
                return;
            }

            entry = std::move(asyncQueue_.front());
            asyncQueue_.pop();
        }

        // Write outside the async mutex; acquire the main mutex instead.
        {
            std::lock_guard<std::mutex> lock(mutex_);
            writeSync(entry.console_line, entry.file_line,
                      entry.to_console, entry.to_file);
        }

        // Notify flushAsync if the queue is now empty.
        {
            std::lock_guard<std::mutex> lock(asyncMutex_);
            if (asyncQueue_.empty()) {
                asyncFlushCv_.notify_all();
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Flush
// ---------------------------------------------------------------------------

void Logger::flush() {
    // Flush async queue first.
    if (asyncEnabled_.load(std::memory_order_relaxed)) {
        flushAsync();
    }

    std::lock_guard<std::mutex> lock(mutex_);
    if (consoleOutput_) {
        std::cout << std::flush;
    }
    if (fileOutput_ && fileStream_.is_open()) {
        fileStream_ << std::flush;
    }
}

// ---------------------------------------------------------------------------
// Log rotation
// ---------------------------------------------------------------------------

void Logger::RotateLogFileIfNeeded() {
    // Must be called with mutex_ held.
    if (max_log_size_ == 0 || filename_.empty() || !fileStream_.is_open()) {
        return;
    }

    auto pos = fileStream_.tellp();
    if (pos < 0 || static_cast<size_t>(pos) < max_log_size_) {
        return;
    }

    fileStream_.close();
    for (int i = max_log_files_ - 1; i >= 1; --i) {
        const std::string older = filename_ + "." + std::to_string(i);
        const std::string newer = (i == 1) ? filename_
                                            : (filename_ + "." + std::to_string(i - 1));
        std::remove(older.c_str());
        std::rename(newer.c_str(), older.c_str());
    }

    fileStream_.open(filename_, std::ios::app);
    fileOutput_ = fileStream_.is_open();
}
