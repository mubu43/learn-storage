// =============================================================================
//  io_queue.cpp  -  implementation of the asynchronous I/O scheduler.
// =============================================================================
#include "io_queue.hpp"

#include <utility>

namespace storage {

IoScheduler::IoScheduler(FlashTranslationLayer& ftl, unsigned worker_count)
    : ftl_(ftl) {
    if (worker_count == 0) worker_count = 1;

    // std::jthread automatically joins on destruction and provides a
    // std::stop_token, so we get clean shutdown without manual join bookkeeping.
    workers_.reserve(worker_count);
    for (unsigned i = 0; i < worker_count; ++i) {
        workers_.emplace_back([this](std::stop_token st) { WorkerLoop(st); });
    }
}

IoScheduler::~IoScheduler() {
    // Ask workers to stop and wake everyone so they observe the flag.
    {
        std::lock_guard<std::mutex> lk(mtx_);
        stopping_ = true;
    }
    for (auto& w : workers_) w.request_stop();
    cv_.notify_all();
    // jthread destructors join here.
}

void IoScheduler::WorkerLoop(std::stop_token stop) {
    while (true) {
        Request req;
        {
            std::unique_lock<std::mutex> lk(mtx_);
            // Sleep until there is work OR we are asked to stop. The predicate
            // protects against spurious wakeups -- the textbook condition
            // variable pattern.
            cv_.wait(lk, [this, &stop] {
                return stopping_ || stop.stop_requested() || !queue_.empty();
            });

            if ((stopping_ || stop.stop_requested()) && queue_.empty()) {
                return;  // drain finished, exit the worker.
            }

            req = std::move(queue_.front());
            queue_.pop();
        }

        // Execute the request. Device/FTL access is serialized because the FTL
        // maintains shared mapping tables that are not themselves thread-safe.
        IoResult result;
        try {
            std::lock_guard<std::mutex> dlk(device_mtx_);
            if (req.type == IoType::kRead) {
                std::vector<std::uint8_t> buf(ftl_.block_size());
                ftl_.Read(req.lba, buf.data());
                result.data = std::move(buf);
            } else {
                ftl_.Write(req.lba, req.data.data());
            }
            result.ok = true;
        } catch (const std::exception& e) {
            result.ok = false;
            result.error = e.what();
        }

        req.completion.set_value(std::move(result));
    }
}

std::future<IoResult> IoScheduler::SubmitRead(Lba logical) {
    Request req;
    req.type = IoType::kRead;
    req.lba = logical;
    std::future<IoResult> fut = req.completion.get_future();
    {
        std::lock_guard<std::mutex> lk(mtx_);
        queue_.push(std::move(req));
    }
    cv_.notify_one();
    return fut;
}

std::future<IoResult> IoScheduler::SubmitWrite(Lba logical,
                                               std::vector<std::uint8_t> data) {
    Request req;
    req.type = IoType::kWrite;
    req.lba = logical;
    req.data = std::move(data);
    std::future<IoResult> fut = req.completion.get_future();
    {
        std::lock_guard<std::mutex> lk(mtx_);
        queue_.push(std::move(req));
    }
    cv_.notify_one();
    return fut;
}

IoResult IoScheduler::Read(Lba logical) {
    return SubmitRead(logical).get();  // block until a worker finishes it.
}

IoResult IoScheduler::Write(Lba logical, std::vector<std::uint8_t> data) {
    return SubmitWrite(logical, std::move(data)).get();
}

std::size_t IoScheduler::pending() const {
    std::lock_guard<std::mutex> lk(mtx_);
    return queue_.size();
}

}  // namespace storage
