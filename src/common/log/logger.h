#pragma once

#include <iostream>
#include <fstream>
#include <string>
#include <memory>
#include <mutex>
#include <sstream>
#include <iomanip>
#include <chrono>
#include <ctime>
#include <atomic>
#include <thread>
#include <condition_variable>
#include <queue>
#include <unordered_map>


enum class LogLevel {
    TRACE = 0,
    DEBUG = 1,
    INFO = 2,
    WARN = 3,
    ERROR = 4,
    FATAL = 5,
    OFF = 6
};

class Logger {
public:
    // 获取单例实例
    static Logger& getInstance();

    // 删除拷贝构造和赋值
    Logger(const Logger&) = delete;
    Logger& operator=(const Logger&) = delete;

    // 配置方法
    void setLogLevel(LogLevel level);
    void setLogFile(const std::string& filename);
    void enableConsoleOutput(bool enable);
    void enableFileOutput(bool enable);
    [[nodiscard]] bool shouldLog(LogLevel level) const;

    // 日志输出方法
    void log(LogLevel level, const std::string& message,
             const char* file = "", int line = 0, const char* function = "");

    // 便捷宏使用的内部方法
    void logWithStream(LogLevel level, const std::string& message,
                      const char* file, int line, const char* function);

    // 刷新所有输出缓冲
    void flush();

    // 每输出通道独立日志级别
    void setConsoleLogLevel(LogLevel level);
    void setFileLogLevel(LogLevel level);

    // 日志轮转
    void setLogRotation(size_t max_size_bytes, int max_files);

    // 获取当前日志文件大小（字节）
    [[nodiscard]] size_t getCurrentLogSize() const;

    // 异步/缓冲日志模式
    void enableAsyncMode(bool enable, size_t buffer_size = 4096);
    void flushAsync();

    // 结构化日志（JSON 格式）
    void logStructured(LogLevel level, const std::string& key, const std::string& value, ...);

    // 日志消息速率限制
    void setRateLimit(int max_messages_per_second);

    // 日志上下文（持久键值对，附加到每条日志）
    void setContext(const std::string& key, const std::string& value);
    void clearContext(const std::string& key);

private:
    Logger();
    ~Logger();

    [[nodiscard]] std::string getCurrentTime();
    [[nodiscard]] std::string getCurrentTimeISO8601();
    [[nodiscard]] std::string levelToString(LogLevel level);
    [[nodiscard]] std::string levelToJsonString(LogLevel level);
    [[nodiscard]] std::string getColorCode(LogLevel level);
    [[nodiscard]] std::string resetColor();

    void RotateLogFileIfNeeded();

    // 异步日志后台线程
    void asyncWorker();
    void enqueueLog(const std::string& console_line, const std::string& file_line,
                    bool to_console, bool to_file);

    // 速率限制检查
    [[nodiscard]] bool checkRateLimit();

    // 构建上下文字符串
    [[nodiscard]] std::string buildContextString();

    // 直接同步写出（内部使用，由 log() 和异步线程调用）
    void writeSync(const std::string& console_line, const std::string& file_line,
                   bool to_console, bool to_file);

    std::atomic<LogLevel> currentLevel_;
    std::atomic<LogLevel> consoleLevel_;
    std::atomic<LogLevel> fileLevel_;
    std::ofstream fileStream_;
    std::string filename_;
    bool consoleOutput_;
    bool fileOutput_;
    std::mutex mutex_;

    // 日志轮转
    size_t max_log_size_{0};
    int max_log_files_{0};

    // 控制台颜色支持
    bool colorSupport_;

    // --- 异步日志 ---
    struct AsyncEntry {
        std::string console_line;
        std::string file_line;
        bool to_console;
        bool to_file;
    };
    std::atomic<bool> asyncEnabled_{false};
    std::thread asyncThread_;
    std::queue<AsyncEntry> asyncQueue_;
    std::mutex asyncMutex_;
    std::condition_variable asyncCv_;
    std::condition_variable asyncFlushCv_;
    std::atomic<bool> asyncRunning_{false};
    size_t asyncBufferLimit_{4096};

    // --- 速率限制 ---
    std::atomic<int> rateLimit_{0};  // 0 = no limit
    std::atomic<int> rateCount_{0};
    std::atomic<std::chrono::steady_clock::rep> rateWindowStart_{0};

    // --- 日志上下文 ---
    std::unordered_map<std::string, std::string> contextMap_;
};


// 便捷日志宏
#define LOG_TRACE(message)                                                           \
    do {                                                                             \
        if (Logger::getInstance().shouldLog(LogLevel::TRACE)) {                      \
            Logger::getInstance().logWithStream(                                     \
                LogLevel::TRACE, message, __FILE__, __LINE__, __FUNCTION__);         \
        }                                                                            \
    } while (0)

#define LOG_DEBUG(message)                                                           \
    do {                                                                             \
        if (Logger::getInstance().shouldLog(LogLevel::DEBUG)) {                      \
            Logger::getInstance().logWithStream(                                     \
                LogLevel::DEBUG, message, __FILE__, __LINE__, __FUNCTION__);         \
        }                                                                            \
    } while (0)

#define LOG_INFO(message)                                                            \
    do {                                                                             \
        if (Logger::getInstance().shouldLog(LogLevel::INFO)) {                       \
            Logger::getInstance().logWithStream(                                     \
                LogLevel::INFO, message, __FILE__, __LINE__, __FUNCTION__);          \
        }                                                                            \
    } while (0)

#define LOG_WARN(message)                                                            \
    do {                                                                             \
        if (Logger::getInstance().shouldLog(LogLevel::WARN)) {                       \
            Logger::getInstance().logWithStream(                                     \
                LogLevel::WARN, message, __FILE__, __LINE__, __FUNCTION__);          \
        }                                                                            \
    } while (0)

#define LOG_ERROR(message)                                                           \
    do {                                                                             \
        if (Logger::getInstance().shouldLog(LogLevel::ERROR)) {                      \
            Logger::getInstance().logWithStream(                                     \
                LogLevel::ERROR, message, __FILE__, __LINE__, __FUNCTION__);         \
        }                                                                            \
    } while (0)

#define LOG_FATAL(message)                                                           \
    do {                                                                             \
        if (Logger::getInstance().shouldLog(LogLevel::FATAL)) {                      \
            Logger::getInstance().logWithStream(                                     \
                LogLevel::FATAL, message, __FILE__, __LINE__, __FUNCTION__);         \
        }                                                                            \
    } while (0)

// RAII 计时器宏：作用域结束时自动记录耗时
#define LOG_TIMER(name)                                                              \
    auto _log_timer_##name =                                                         \
        ::LogTimer(__FILE__, __LINE__, __FUNCTION__, #name)

// 自动作用域计时器（使用函数名作为标签）
#define LOG_SCOPE_TIMER()                                                            \
    auto _log_scope_timer_ =                                                         \
        ::LogTimer(__FILE__, __LINE__, __FUNCTION__, __FUNCTION__)

// RAII 计时器辅助类
class LogTimer {
public:
    LogTimer(const char* file, int line, const char* func, const char* name)
        : file_(file), line_(line), func_(func), name_(name)
        , start_(std::chrono::steady_clock::now()) {}

    ~LogTimer() {
        const auto end = std::chrono::steady_clock::now();
        const auto elapsed_ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(end - start_).count();
        Logger::getInstance().logWithStream(
            LogLevel::INFO,
            std::string("[TIMER] ") + name_ + " took " + std::to_string(elapsed_ms) + " ms",
            file_, line_, func_);
    }

    LogTimer(const LogTimer&) = delete;
    LogTimer& operator=(const LogTimer&) = delete;

private:
    const char* file_;
    int line_;
    const char* func_;
    const char* name_;
    std::chrono::steady_clock::time_point start_;
};



