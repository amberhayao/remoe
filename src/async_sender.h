#pragma once

#include <array>
#include <condition_variable>
#include <cstddef>
#include <functional>
#include <mutex>
#include <thread>
#include <utility>

namespace remoe {

// One consumer per session queue. Producers can run under the DTLS read lock
// or inside WndProc. They never wait for network I/O or for queue space.
template<class T, std::size_t Capacity>
class AsyncSender {
    static_assert(Capacity > 0);
public:
    using Send = std::function<bool(const T&)>;
    using Replaces = bool (*)(const T&, const T&);

    explicit AsyncSender(Send send, Replaces replaces = nullptr)
        : send_(std::move(send)), replaces_(replaces), worker_([this] { run(); }) {}
    ~AsyncSender() { stop(); }

    bool post(const T& value) {
        std::lock_guard lock(mutex_);
        if (stopping_) return false;
        if (size_ && replaces_) {
            auto& last = queue_[(head_ + size_ - 1) % Capacity];
            if (replaces_(last, value)) {
                last = value;
                return true;
            }
        }
        if (size_ == Capacity) return false;
        queue_[(head_ + size_) % Capacity] = value;
        if (++size_ == 1) ready_.notify_one();
        return true;
    }

    // Owner only, outside all callback locks. Reject late posts before joining.
    void stop(bool drain = false) {
        if (!worker_.joinable()) return;
        {
            std::lock_guard lock(mutex_);
            stopping_ = true;
            if (!drain) size_ = 0;
        }
        ready_.notify_one();
        worker_.join();
    }

private:
    void run() {
        std::unique_lock lock(mutex_);
        for (;;) {
            ready_.wait(lock, [this] { return stopping_ || size_; });
            if (!size_) return;
            const T value = queue_[head_];
            head_ = (head_ + 1) % Capacity;
            --size_;
            lock.unlock();
            const bool ok = send_(value);
            lock.lock();
            if (!ok) {
                stopping_ = true;
                return;
            }
        }
    }

    Send send_;
    Replaces replaces_;
    std::mutex mutex_;
    std::condition_variable ready_;
    std::array<T, Capacity> queue_{};
    std::size_t head_ = 0, size_ = 0;
    bool stopping_ = false;
    std::thread worker_;
};

} // namespace remoe
