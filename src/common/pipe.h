#pragma once

#include <memory>
#include <string>
#include <vector>
#include <deque>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <future>
#include <functional>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <atomic>
#include <chrono>
#include <sys/wait.h>
#include <unistd.h>
#include <signal.h>
#include <fcntl.h>

class PipeCommandExecutor {
private:
    // Internal task wrapper with priority support
    struct TaskEntry {
        int priority; // lower value = higher priority
        std::function<void()> task;
    };

    struct TaskComparator {
        bool operator()(const TaskEntry& a, const TaskEntry& b) const {
            return a.priority > b.priority; // min-heap: lower priority value runs first
        }
    };

    // Thread pool state
    std::vector<std::thread> workers_;
    std::priority_queue<TaskEntry, std::deque<TaskEntry>, TaskComparator> tasks_;
    mutable std::mutex queue_mutex_;
    std::condition_variable task_available_cv_;
    std::condition_variable task_finished_cv_;
    std::atomic<bool> stop_;

    // Pool statistics (atomic for lock-free reads)
    std::atomic<size_t> active_count_{0};
    std::atomic<size_t> total_executed_{0};
    std::atomic<size_t> pending_count_{0};

    // Private constructor
    PipeCommandExecutor(size_t num_threads = std::thread::hardware_concurrency())
        : stop_(false) {
        if (num_threads == 0) {
            num_threads = 4;
        }
        spawnWorkers(num_threads);
    }

    // Spawn worker threads (called with queue_mutex_ NOT held)
    void spawnWorkers(size_t count) {
        for (size_t i = 0; i < count; ++i) {
            workers_.emplace_back([this] {
                this->workerThread();
            });
        }
    }

    // Worker thread main loop
    void workerThread() {
        while (true) {
            std::function<void()> task;
            {
                std::unique_lock<std::mutex> lock(queue_mutex_);
                task_available_cv_.wait(lock, [this] {
                    return stop_.load(std::memory_order_acquire) || !tasks_.empty();
                });
                if (stop_.load(std::memory_order_acquire) && tasks_.empty()) {
                    return;
                }
                task = std::move(tasks_.top().task);
                tasks_.pop();
                pending_count_.fetch_sub(1, std::memory_order_relaxed);
            }

            active_count_.fetch_add(1, std::memory_order_relaxed);
            try {
                task();
            } catch (const std::exception& e) {
                std::cerr << "Error in worker thread: " << e.what() << std::endl;
            } catch (...) {
                std::cerr << "Unknown error in worker thread" << std::endl;
            }
            active_count_.fetch_sub(1, std::memory_order_relaxed);
            total_executed_.fetch_add(1, std::memory_order_relaxed);

            // Notify anyone waiting for task completion
            task_finished_cv_.notify_all();
        }
    }

    // Execute a command via pipe and return its output
    std::string executeCommandImpl(const std::string& command) {
        FILE* pipe = nullptr;
        std::string result;

        try {
            pipe = popen(command.c_str(), "r");
            if (!pipe) {
                throw std::runtime_error("Failed to open pipe for command: " + command);
            }

            char buffer[4096];
            while (fgets(buffer, sizeof(buffer), pipe) != nullptr) {
                result += buffer;
            }

            int status = pclose(pipe);
            pipe = nullptr;

            if (WIFEXITED(status)) {
                int exit_code = WEXITSTATUS(status);
                if (exit_code != 0) {
                    result += "\n[Exit code: " + std::to_string(exit_code) + "]";
                }
            } else if (WIFSIGNALED(status)) {
                result += "\n[Process terminated by signal: " +
                         std::to_string(WTERMSIG(status)) + "]";
            }
        } catch (...) {
            if (pipe) {
                pclose(pipe);
            }
            throw;
        }

        return result;
    }

    // Execute a command and return output + exit status
    std::pair<std::string, int> executeCommandWithStatusImpl(const std::string& command) {
        FILE* pipe = popen(command.c_str(), "r");
        if (!pipe) {
            throw std::runtime_error("Failed to open pipe for command: " + command);
        }

        std::string result;
        char buffer[4096];

        while (fgets(buffer, sizeof(buffer), pipe) != nullptr) {
            result += buffer;
        }

        int status = pclose(pipe);

        if (WIFEXITED(status)) {
            return {result, WEXITSTATUS(status)};
        } else {
            return {result, -1};
        }
    }

    // Execute a command with a timeout using fork/exec/waitpid
    static std::string executeCommandWithTimeoutImpl(
            const std::string& command, std::chrono::milliseconds timeout) {
        // Use pipe to capture output from child
        int pipefd[2];
        if (pipe(pipefd) == -1) {
            throw std::runtime_error("Failed to create pipe for timeout command: " + command);
        }

        pid_t pid = fork();
        if (pid == -1) {
            close(pipefd[0]);
            close(pipefd[1]);
            throw std::runtime_error("Failed to fork for timeout command: " + command);
        }

        if (pid == 0) {
            // Child process
            close(pipefd[0]);  // close read end
            dup2(pipefd[1], STDOUT_FILENO);
            dup2(pipefd[1], STDERR_FILENO);
            close(pipefd[1]);

            // Use sh -c to execute the command (same as popen)
            execl("/bin/sh", "sh", "-c", command.c_str(), nullptr);
            _exit(127);
        }

        // Parent process
        close(pipefd[1]);  // close write end

        // Read child output
        std::string result;
        char buffer[4096];
        ssize_t nbytes;
        while ((nbytes = read(pipefd[0], buffer, sizeof(buffer))) > 0) {
            result.append(buffer, static_cast<size_t>(nbytes));
        }
        close(pipefd[0]);

        // Wait for child with timeout using a monitoring thread approach
        // We use waitpid with WNOHANG in a loop since there's no portable
        // way to combine waitpid with a timeout directly.
        auto deadline = std::chrono::steady_clock::now() + timeout;
        bool timed_out = false;
        int status = 0;

        while (true) {
            pid_t ret = waitpid(pid, &status, WNOHANG);
            if (ret == pid) {
                // Child exited
                break;
            }
            if (ret == -1) {
                // Error (e.g. child already reaped)
                break;
            }
            // ret == 0: child still running
            if (std::chrono::steady_clock::now() >= deadline) {
                timed_out = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }

        if (timed_out) {
            // Kill the child process group
            kill(pid, SIGTERM);
            // Give it a grace period, then SIGKILL
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            int kill_status;
            pid_t ret = waitpid(pid, &kill_status, WNOHANG);
            if (ret == 0) {
                kill(pid, SIGKILL);
                waitpid(pid, &kill_status, 0);
            }
            throw std::runtime_error(
                "Command timed out after " + std::to_string(timeout.count()) +
                "ms: " + command);
        }

        if (WIFEXITED(status)) {
            int exit_code = WEXITSTATUS(status);
            if (exit_code != 0) {
                result += "\n[Exit code: " + std::to_string(exit_code) + "]";
            }
        } else if (WIFSIGNALED(status)) {
            result += "\n[Process terminated by signal: " +
                     std::to_string(WTERMSIG(status)) + "]";
        }

        return result;
    }

    // Internal enqueue helper with priority support
    // R is the task result type, e.g. std::string.
    // priority 0 = highest (default), higher numbers = lower priority
    template<typename R, typename F>
    static std::future<R> enqueueTask(F&& func, int priority = 1) {
        auto& executor = getInstance();

        auto task = std::make_shared<std::packaged_task<R()>>(std::forward<F>(func));
        std::future<R> result = task->get_future();

        {
            std::unique_lock<std::mutex> lock(executor.queue_mutex_);
            if (executor.stop_.load(std::memory_order_acquire)) {
                throw std::runtime_error("PipeCommandExecutor is shutting down");
            }
            executor.tasks_.push(TaskEntry{priority, [task]() { (*task)(); }});
            executor.pending_count_.fetch_add(1, std::memory_order_relaxed);
        }

        executor.task_available_cv_.notify_one();
        return result;
    }

public:
    // Non-copyable, non-movable
    PipeCommandExecutor(const PipeCommandExecutor&) = delete;
    PipeCommandExecutor& operator=(const PipeCommandExecutor&) = delete;
    PipeCommandExecutor(PipeCommandExecutor&&) = delete;
    PipeCommandExecutor& operator=(PipeCommandExecutor&&) = delete;

    ~PipeCommandExecutor() {
        {
            std::unique_lock<std::mutex> lock(queue_mutex_);
            stop_.store(true, std::memory_order_release);
        }
        task_available_cv_.notify_all();
        for (std::thread& worker : workers_) {
            if (worker.joinable()) {
                worker.join();
            }
        }
    }

    // Singleton accessor
    static PipeCommandExecutor& getInstance() {
        static PipeCommandExecutor instance;
        return instance;
    }

    // Execute a command asynchronously (default priority)
    static std::future<std::string> executeAsync(const std::string& command) {
        auto& executor = getInstance();
        std::string cmd = command;
        return enqueueTask<std::string>([&executor, cmd]() -> std::string {
            return executor.executeCommandImpl(cmd);
        });
    }

    // Execute a command asynchronously with exit status (default priority)
    static std::future<std::pair<std::string, int>> executeAsyncWithStatus(
            const std::string& command) {
        auto& executor = getInstance();
        std::string cmd = command;
        return enqueueTask<std::pair<std::string, int>>(
            [&executor, cmd]() -> std::pair<std::string, int> {
                return executor.executeCommandWithStatusImpl(cmd);
            });
    }

    // Execute a command asynchronously with a timeout.
    // If the command does not complete within the timeout, the child process
    // is killed and a std::runtime_error is thrown when the future is consumed.
    static std::future<std::string> executeAsyncWithTimeout(
            const std::string& command, std::chrono::milliseconds timeout) {
        std::string cmd = command;
        return enqueueTask<std::string>([cmd, timeout]() -> std::string {
            return executeCommandWithTimeoutImpl(cmd, timeout);
        });
    }

    // Synchronous execute
    static std::string execute(const std::string& command) {
        return executeAsync(setCommand(command)).get();
    }

    // Synchronous execute with exit status
    static std::pair<std::string, int> executeWithStatus(const std::string& command) {
        return executeAsyncWithStatus(setCommand(command)).get();
    }

    // Batch execute commands
    static std::vector<std::future<std::string>> executeBatch(
            const std::vector<std::string>& commands) {
        std::vector<std::future<std::string>> futures;
        futures.reserve(commands.size());
        for (const auto& cmd : commands) {
            futures.push_back(executeAsync(setCommand(cmd)));
        }
        return futures;
    }

    // Append stderr redirect
    static std::string setCommand(const std::string& command) {
        return command + " 2>&1";
    }

    // Resize the thread pool. Safely drains existing threads before spawning
    // new ones. All outstanding tasks are discarded -- callers should wait for
    // completion before resizing if that is undesirable.
    static void setThreadPoolSize(size_t num_threads) {
        auto& executor = getInstance();

        // Phase 1: Signal stop and drain existing workers
        {
            std::unique_lock<std::mutex> lock(executor.queue_mutex_);
            executor.stop_.store(true, std::memory_order_release);
        }
        executor.task_available_cv_.notify_all();

        for (std::thread& worker : executor.workers_) {
            if (worker.joinable()) {
                worker.join();
            }
        }

        // Phase 2: Clear stale state under the lock
        {
            std::unique_lock<std::mutex> lock(executor.queue_mutex_);
            // Re-clear any leftover tasks (workers may have drained most)
            while (!executor.tasks_.empty()) {
                executor.tasks_.pop();
            }
            executor.pending_count_.store(0, std::memory_order_relaxed);
            executor.workers_.clear();
            executor.stop_.store(false, std::memory_order_release);
        }

        // Phase 3: Spawn new workers (safe -- stop_ is false, no old threads exist)
        executor.spawnWorkers(num_threads);
    }

    // Shut down the thread pool
    static void shutdown() {
        auto& executor = getInstance();

        {
            std::unique_lock<std::mutex> lock(executor.queue_mutex_);
            executor.stop_.store(true, std::memory_order_release);
        }
        executor.task_available_cv_.notify_all();

        for (std::thread& worker : executor.workers_) {
            if (worker.joinable()) {
                worker.join();
            }
        }

        {
            std::unique_lock<std::mutex> lock(executor.queue_mutex_);
            while (!executor.tasks_.empty()) {
                executor.tasks_.pop();
            }
            executor.pending_count_.store(0, std::memory_order_relaxed);
        }
    }

    // Wait for all queued tasks to complete. Uses a condition_variable
    // instead of a polling loop -- worker threads notify on every completion.
    static void waitForCompletion() {
        auto& executor = getInstance();
        std::unique_lock<std::mutex> lock(executor.queue_mutex_);
        executor.task_finished_cv_.wait(lock, [&executor] {
            return executor.tasks_.empty() &&
                   executor.active_count_.load(std::memory_order_acquire) == 0;
        });
    }

    // --- Thread pool statistics ---

    // Number of tasks waiting in the queue
    static size_t pendingTaskCount() {
        auto& executor = getInstance();
        std::unique_lock<std::mutex> lock(executor.queue_mutex_);
        return executor.tasks_.size();
    }

    // Number of threads currently executing a task
    static size_t activeThreadCount() {
        auto& executor = getInstance();
        return executor.active_count_.load(std::memory_order_acquire);
    }

    // Total number of tasks that have finished execution (monotonically
    // increasing counter, reset only by pool recreation).
    static size_t totalExecutedCount() {
        auto& executor = getInstance();
        return executor.total_executed_.load(std::memory_order_acquire);
    }
};
