#include "runtime/AnalysisTaskExecutor.h"

#include <stdexcept>
#include <utility>

AnalysisTaskExecutor::AnalysisTaskExecutor(std::size_t worker_count,
                                           std::size_t queue_capacity)
    : queue_capacity_(queue_capacity) {
    if (worker_count == 0 || queue_capacity == 0) {
        throw std::invalid_argument("Worker count and queue capacity must be positive");
    }

    try {
        workers_.reserve(worker_count);
        for (std::size_t index = 0; index < worker_count; ++index) {
            workers_.emplace_back([this] { WorkerLoop(); });
        }
    } catch (...) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
        }
        work_available_.notify_all();
        for (auto& worker : workers_) {
            if (worker.joinable()) {
                worker.join();
            }
        }
        throw;
    }
}

AnalysisTaskExecutor::~AnalysisTaskExecutor() {
    ShutdownAndJoin();
}

bool AnalysisTaskExecutor::TryEnqueue(std::function<void()> task) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_ || queue_.size() >= queue_capacity_) {
            return false;
        }
        queue_.push_back(std::move(task));
    }
    work_available_.notify_one();
    return true;
}

void AnalysisTaskExecutor::ShutdownAndJoin() {
    std::lock_guard<std::mutex> shutdown_lock(shutdown_mutex_);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
    }
    work_available_.notify_all();

    for (auto& worker : workers_) {
        if (worker.joinable()) {
            worker.join();
        }
    }
}

void AnalysisTaskExecutor::WorkerLoop() {
    while (true) {
        std::function<void()> task;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            work_available_.wait(lock, [&] { return stopping_ || !queue_.empty(); });
            if (queue_.empty()) {
                if (stopping_) {
                    return;
                }
                continue;
            }
            task = std::move(queue_.front());
            queue_.pop_front();
        }

        try {
            task();
        } catch (...) {
            // A failed analysis must not terminate its worker or skip queued work.
        }
    }
}
