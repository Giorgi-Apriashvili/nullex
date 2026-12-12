#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <stop_token>
#include <thread>
#include <type_traits>
#include <vector>

namespace nullex::core {

enum class TaskPriority : unsigned { high = 0, normal = 1, low = 2 };

// Multi-worker parallel task executor with priority queues and cooperative jthread shutdown.
class ThreadPool {
public:
    explicit ThreadPool(std::size_t worker_count = 0);
    ~ThreadPool();

    ThreadPool(const ThreadPool&) = delete;
    ThreadPool& operator=(const ThreadPool&) = delete;

    void post(std::move_only_function<void()> task, TaskPriority priority = TaskPriority::normal);

    template <typename F, typename... Args>
    auto submit(TaskPriority priority, F&& fn, Args&&... args)
        -> std::future<std::invoke_result_t<F, Args...>> {
        using R = std::invoke_result_t<F, Args...>;
        auto pkg = std::make_shared<std::packaged_task<R()>>(
            [f = std::forward<F>(fn), ... a = std::forward<Args>(args)]() mutable -> R {
                return std::invoke(std::move(f), std::move(a)...);
            });
        std::future<R> fut = pkg->get_future();
        post([p = std::move(pkg)]() mutable { (*p)(); }, priority);
        return fut;
    }

    template <typename F, typename... Args>
    auto submit(F&& fn, Args&&... args) -> std::future<std::invoke_result_t<F, Args...>> {
        return submit(TaskPriority::normal, std::forward<F>(fn), std::forward<Args>(args)...);
    }

    void wait_idle();
    void stop();

    [[nodiscard]] std::size_t worker_count() const { return workers_.size(); }
    [[nodiscard]] std::size_t pending_tasks() const;

private:
    void worker_loop(std::stop_token st);
    bool pop_next(std::move_only_function<void()>& out);

    mutable std::mutex mutex_;
    std::condition_variable_any cv_;
    std::condition_variable idle_cv_;
    std::deque<std::move_only_function<void()>> queues_[3];
    std::size_t in_flight_ = 0;
    bool stopping_ = false;
    std::vector<std::jthread> workers_;
};

} // namespace nullex::core
