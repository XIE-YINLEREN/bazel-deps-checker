#pragma once

#include "runtime/BazelAnalyzerSDK.h"
#include "runtime/AnalysisTaskExecutor.h"
#include "cli/CommandLine.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

class WebServer {
public:
    explicit WebServer(CommandLineArgs base_args);
    ~WebServer();

    int Run();
    void Shutdown();

    static std::string BuildUiPage();

    struct HttpRequest {
        std::string method;
        std::string path;
        std::string route_path;
        std::string body;
        std::map<std::string, std::string> query_params;
        std::map<std::string, std::string> headers;
    };

    struct HttpResponse {
        int status_code{200};
        std::string content_type{"text/plain; charset=utf-8"};
        std::string body;
        bool upgrade_websocket{false};
    };

    struct CachedAnalyzeResponse {
        std::string response_body;
        std::string response_body_cache_hit;
    };

    struct AnalysisTask {
        std::string id;
        std::string status;
        std::string message;
        std::string response_body;
        std::string result_file_path;
        std::string mode;
        std::string workspace_path;
        std::string bazel_binary;
        std::string target_scope;
        bool include_tests{false};
        bool cache_hit{false};
        double total_ms{0.0};
        std::int64_t created_at_ms{0};
        std::int64_t updated_at_ms{0};
        std::string status_lower;
        std::string mode_lower;
        std::string searchable_text_lower;
    };

    // Structured request log entry
    struct RequestLogEntry {
        std::int64_t timestamp_ms{0};
        std::string method;
        std::string path;
        int status_code{0};
        double duration_ms{0.0};
    };

    // Metrics counters
    struct Metrics {
        std::atomic<std::uint64_t> tasks_completed{0};
        std::atomic<std::uint64_t> tasks_failed{0};
        std::atomic<std::uint64_t> tasks_running{0};
        std::atomic<std::uint64_t> cache_hits{0};
        std::atomic<std::uint64_t> cache_misses{0};
        std::atomic<std::uint64_t> total_requests{0};
        // Analysis durations for quantile estimation (ring buffer)
        static constexpr size_t kMaxDurationSamples = 1000;
        std::mutex duration_mutex;
        std::vector<double> duration_samples;
        size_t duration_write_index{0};
        bool duration_filled{false};
    };

private:
    CommandLineArgs base_args_;
    mutable std::mutex cache_mutex_;
    mutable std::unordered_map<std::string, CachedAnalyzeResponse> analyze_cache_;
    mutable std::mutex tasks_mutex_;
    mutable std::unordered_map<std::string, AnalysisTask> tasks_;
    mutable std::atomic<unsigned long long> next_task_id_{1};

    // Bounded background analysis execution.
    mutable AnalysisTaskExecutor analysis_executor_;

    // Rate limiting: per-IP sliding window
    mutable std::mutex rate_limit_mutex_;
    mutable std::unordered_map<std::string, std::deque<std::int64_t>> rate_limit_windows_;

    // Graceful shutdown
    std::atomic<bool> shutdown_requested_{false};
    std::atomic<int> listen_fd_{-1};
    mutable std::atomic<int> active_requests_{0};
    mutable std::mutex clients_mutex_;
    mutable std::condition_variable clients_drained_;
    mutable std::set<int> client_fds_;
    std::mutex shutdown_mutex_;
    bool shutdown_complete_{false};

    // Server start time for uptime tracking
    std::chrono::steady_clock::time_point start_time_{};

    // Metrics
    Metrics metrics_;

    // Request log (ring buffer)
    mutable std::mutex request_log_mutex_;
    static constexpr size_t kMaxRequestLogEntries = 500;
    std::deque<RequestLogEntry> request_log_;

    // WebSocket clients for /ws/progress
    mutable std::mutex ws_clients_mutex_;
    std::set<int> ws_client_fds_;

    int CreateListenSocket() const;
    void HandleClient(int client_fd, const std::string& client_ip) const;
    HttpRequest ParseRequest(const std::string& raw_request) const;
    HttpResponse RouteRequest(const HttpRequest& request) const;
    HttpResponse HandleAnalyzeRequest(const std::string& body) const;
    HttpResponse HandlePreflightRequest(const std::string& body) const;
    HttpResponse HandleWatchStateRequest(const std::string& body) const;
    HttpResponse HandleTaskStatusRequest(const HttpRequest& request, const std::string& task_id) const;
    HttpResponse HandleTaskListRequest(const HttpRequest& request) const;
    HttpResponse HandleEnvironmentRequest() const;
    HttpResponse HandleCacheStatusRequest() const;
    HttpResponse HandleCacheClearRequest() const;
    HttpResponse HandleStatusRequest() const;
    HttpResponse HandleConfigRequest() const;
    HttpResponse HandleHealthRequest() const;
    HttpResponse HandleMetricsRequest() const;
    HttpResponse HandleBatchRequest(const std::string& body) const;
    void HandleWebSocketClient(int client_fd, const std::string& raw_request) const;
    void SendResponse(int client_fd, const HttpResponse& response) const;
    void SendRaw(int client_fd, const std::string& data) const;
    std::string BuildCacheKey(const CommandLineArgs& args) const;
    std::string BuildAnalyzeResponseBody(
        const CommandLineArgs& args,
        const std::pair<std::string, std::string>& reports,
        bool cache_hit,
        const BazelAnalyzerSDK::PerformanceInfo& performance) const;
    std::string CreateTask(const CommandLineArgs& request_args) const;
    void UpdateTaskStatus(
        const std::string& task_id,
        const std::string& status,
        const std::string& message,
        const std::string& response_body = "") const;
    void RunAnalyzeTask(
        const std::string& task_id,
        CommandLineArgs request_args,
        std::string cache_key) const;
    void RunAnalyzeTaskWithProgress(
        const std::string& task_id,
        CommandLineArgs request_args,
        std::string cache_key) const;
    void ReleaseClient(int client_fd) const;
    void LoadTaskHistory();
    void PersistTaskHistoryLocked() const;
    void TrimTasksLocked() const;
    std::filesystem::path GetTaskHistoryPath() const;
    std::filesystem::path GetTaskResultsDirectory() const;
    std::string LoadTaskResultBodyLocked(const AnalysisTask& task) const;
    void SaveTaskResultBodyLocked(AnalysisTask& task, const std::string& response_body) const;
    void DeleteTaskResultFileLocked(const AnalysisTask& task) const;

    // Rate limiting helpers
    bool CheckRateLimit(const std::string& client_ip) const;
    void CleanupRateLimitWindow(const std::string& client_ip, std::int64_t now_ms) const;

    // CORS helpers
    HttpResponse BuildOptionsResponse() const;

    // Metrics helpers
    void RecordRequestLog(const std::string& method, const std::string& path,
                          int status_code, double duration_ms) const;
    void RecordAnalysisDuration(double seconds) const;
    std::vector<double> GetDurationSamples() const;
    double EstimateQuantile(const std::vector<double>& sorted, double q) const;

    // WebSocket helpers
    void BroadcastWebSocketMessage(const std::string& message) const;
    std::string EncodeWebSocketFrame(const std::string& payload) const;
    std::string DecodeWebSocketFrame(const std::string& data, bool& is_close) const;
    std::string ComputeWebSocketAcceptKey(const std::string& client_key) const;
    void RemoveWebSocketClient(int fd) const;

    static void SignalHandler(int signal);
    static std::string BuildStatusText(int status_code);
};
