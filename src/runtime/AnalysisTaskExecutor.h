#pragma once

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

class AnalysisTaskExecutor {
public:
    explicit AnalysisTaskExecutor(std::size_t worker_count = 2,
                                  std::size_t queue_capacity = 32);
    ~AnalysisTaskExecutor();

    AnalysisTaskExecutor(const AnalysisTaskExecutor&) = delete;
    AnalysisTaskExecutor& operator=(const AnalysisTaskExecutor&) = delete;

    bool TryEnqueue(std::function<void()> task);
    void ShutdownAndJoin();

private:
    void WorkerLoop();

    std::mutex mutex_;
    std::condition_variable work_available_;
    std::deque<std::function<void()>> queue_;
    const std::size_t queue_capacity_;
    bool stopping_{false};

    std::mutex shutdown_mutex_;
    std::vector<std::thread> workers_;
};
