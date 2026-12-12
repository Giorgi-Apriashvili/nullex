#include "core/thread_pool.hpp"

#include <algorithm>

namespace nullex::core {

ThreadPool::ThreadPool(std::size_t worker_count) {
    if (worker_count == 0) {
        const unsigned hw = std::thread::hardware_concurrency();
        worker_count = std::clamp<std::size_t>(hw == 0 ? 4 : hw, 2, 16);
    }
    workers_.reserve(worker_count);
    for (std::size_t i = 0; i < worker_count; ++i) {
        workers_.emplace_back([this](std::stop_token st) { worker_loop(st); });
    }
}

ThreadPool::~ThreadPool() { stop(); }

void ThreadPool::post(std::move_only_function<void()> task, TaskPriority priority) {
    if (!task) return;
    {
        std::scoped_lock lock(mutex_);
        if (stopping_) return;
        const auto idx = static_cast<std::size_t>(priority);
        queues_[idx < 3 ? idx : 1].push_back(std::move(task));
    }
    cv_.notify_one();
}

void ThreadPool::wait_idle() {
    std::unique_lock lock(mutex_);
    idle_cv_.wait(lock, [this] {
        return in_flight_ == 0 && queues_[0].empty() && queues_[1].empty() && queues_[2].empty();
    });
}

void ThreadPool::stop() {
    {
        std::scoped_lock lock(mutex_);
        if (stopping_) return;
        stopping_ = true;
    }
    for (auto& w : workers_) w.request_stop();
    cv_.notify_all();
    workers_.clear();
}

std::size_t ThreadPool::pending_tasks() const {
    std::scoped_lock lock(mutex_);
    return queues_[0].size() + queues_[1].size() + queues_[2].size();
}

bool ThreadPool::pop_next(std::move_only_function<void()>& out) {
    for (auto& q : queues_) {
        if (!q.empty()) {
            out = std::move(q.front());
            q.pop_front();
            return true;
        }
    }
    return false;
}

void ThreadPool::worker_loop(std::stop_token st) {
    for (;;) {
        std::move_only_function<void()> task;
        {
            std::unique_lock lock(mutex_);
            cv_.wait(lock, st, [this] {
                return stopping_ || !queues_[0].empty() || !queues_[1].empty() || !queues_[2].empty();
            });
            if (!pop_next(task)) {
                if (stopping_ || st.stop_requested()) return;
                continue;
            }
            ++in_flight_;
        }

        try {
            task();
        } catch (...) {
            // Tasks submitted via submit() capture exceptions inside packaged_task.
            // Raw fire-and-forget post() exceptions must not terminate worker threads.
        }

        {
            std::scoped_lock lock(mutex_);
            --in_flight_;
            if (in_flight_ == 0 && queues_[0].empty() && queues_[1].empty() && queues_[2].empty()) {
                idle_cv_.notify_all();
            }
        }
    }
}

} // namespace nullex::core
