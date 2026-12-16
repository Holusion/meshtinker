#include "parallel.hpp"

#include "meshtinker/image/image.hpp"

#include <algorithm>
#include <atomic>
#include <exception>
#include <mutex>
#include <thread>
#include <vector>

namespace meshtinker::rebake {
namespace {

// Runs `body(t)` on `threads` threads, t in [0, threads), and rethrows the
// first exception any of them threw.
void onThreads(std::size_t threads, const std::function<void(std::size_t)>& body, std::atomic<bool>* failed) {
    if (threads <= 1) {
        body(0);
        return;
    }
    std::vector<std::thread> pool;
    pool.reserve(threads);
    std::exception_ptr failure;
    std::mutex failure_mutex;
    for (std::size_t t = 0; t < threads; ++t) {
        pool.emplace_back([&, t] {
            try {
                body(t);
            } catch (...) {
                const std::lock_guard<std::mutex> lock(failure_mutex);
                if (!failure) {
                    failure = std::current_exception();
                }
                if (failed != nullptr) {
                    failed->store(true);
                }
            }
        });
    }
    for (std::thread& thread : pool) {
        thread.join();
    }
    if (failure) {
        std::rethrow_exception(failure);
    }
}

} // namespace

void parallelFor(std::size_t count, const std::function<void(std::size_t, std::size_t)>& work) {
    const std::size_t threads = std::max<std::size_t>(1, std::min<std::size_t>(image::threadCount(), count / 1024 + 1));
    onThreads(
        threads, [&](std::size_t t) { work(count * t / threads, count * (t + 1) / threads); }, nullptr);
}

void parallelEach(std::size_t count, const std::function<void(std::size_t)>& work) {
    const std::size_t threads = std::min<std::size_t>(image::threadCount(), count);
    std::atomic<std::size_t> next{0};
    std::atomic<bool> failed{false};
    onThreads(
        threads,
        [&](std::size_t) {
            for (std::size_t i = next++; i < count && !failed.load(); i = next++) {
                work(i);
            }
        },
        &failed);
}

} // namespace meshtinker::rebake
