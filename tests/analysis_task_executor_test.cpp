#include <gtest/gtest.h>

#include <atomic>
#include <future>
#include <stdexcept>
#include <thread>

#include "runtime/AnalysisTaskExecutor.h"

TEST(AnalysisTaskExecutorTest, BoundedQueueRejectsWorkWhenFull) {
    AnalysisTaskExecutor executor(1, 1);
    std::promise<void> worker_started;
    std::promise<void> release_worker;
    std::shared_future<void> release = release_worker.get_future().share();
    std::atomic<int> completed{0};

    ASSERT_TRUE(executor.TryEnqueue([&] {
        worker_started.set_value();
        release.wait();
        ++completed;
    }));
    worker_started.get_future().wait();

    ASSERT_TRUE(executor.TryEnqueue([&] { ++completed; }));
    EXPECT_FALSE(executor.TryEnqueue([&] { ++completed; }));

    release_worker.set_value();
    executor.ShutdownAndJoin();
    EXPECT_EQ(completed.load(), 2);
}

TEST(AnalysisTaskExecutorTest, ShutdownIsIdempotentRejectsNewWorkAndDrainsAcceptedWorkExactlyOnce) {
    AnalysisTaskExecutor executor(1, 8);
    std::promise<void> worker_started;
    std::promise<void> release_worker;
    std::shared_future<void> release = release_worker.get_future().share();
    std::atomic<int> accepted{0};
    std::atomic<int> executed{0};

    ASSERT_TRUE(executor.TryEnqueue([&] {
        ++executed;
        worker_started.set_value();
        release.wait();
    }));
    ++accepted;
    worker_started.get_future().wait();

    for (int index = 0; index < 4; ++index) {
        ASSERT_TRUE(executor.TryEnqueue([&] { ++executed; }));
        ++accepted;
    }

    auto shutdown = std::async(std::launch::async, [&] { executor.ShutdownAndJoin(); });
    while (executor.TryEnqueue([&] { ++executed; })) {
        ++accepted;
        std::this_thread::yield();
    }
    EXPECT_FALSE(executor.TryEnqueue([&] { ++executed; }));

    release_worker.set_value();
    shutdown.get();
    executor.ShutdownAndJoin();

    EXPECT_EQ(executed.load(), accepted.load());
}

TEST(AnalysisTaskExecutorTest, TaskExceptionDoesNotPreventLaterTasksFromRunning) {
    AnalysisTaskExecutor executor(1, 2);
    std::atomic<int> executed{0};

    ASSERT_TRUE(executor.TryEnqueue([] { throw std::runtime_error("expected task failure"); }));
    ASSERT_TRUE(executor.TryEnqueue([&] { ++executed; }));

    executor.ShutdownAndJoin();
    EXPECT_EQ(executed.load(), 1);
}
