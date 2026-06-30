// =============================================================================
//  io_queue.hpp  -  Synchronous + asynchronous block I/O queues
// -----------------------------------------------------------------------------
//  Stage 1 - User-Space Storage Simulation
//
//  Real storage stacks never call the device directly from the application
//  thread. Instead, requests are placed on a QUEUE and serviced by the device
//  (or, here, by worker threads). This is the user-space analogue of the
//  kernel's block request queue and of NVMe submission/completion queues you
//  will build in Stage 3.
//
//  This module demonstrates:
//    * A thread-safe request queue guarded by a mutex + condition_variable.
//    * Worker threads (std::jthread) that pull requests and execute them
//      against the FTL.
//    * Asynchronous submission that returns a std::future, plus a synchronous
//      convenience wrapper built on top of it.
//
//  Concurrency note: the FTL itself is not internally synchronized, so this
//  queue serializes all device access through the worker(s) and a single
//  device mutex. That keeps the teaching example correct and easy to reason
//  about while still exercising real multithreading primitives.
// =============================================================================
#pragma once

#include <condition_variable>
#include <cstdint>
#include <future>
#include <mutex>
#include <queue>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

#include "block_device.hpp"
#include "ftl.hpp"

namespace storage {

enum class IoType { kRead, kWrite };

// The result of a completed I/O. For reads, `data` holds the block contents.
struct IoResult {
    bool ok = false;
    std::string error;
    std::vector<std::uint8_t> data;  // populated for reads.
};

class IoScheduler {
public:
    // `ftl` is the translation layer requests are issued against.
    // `worker_count` controls how many concurrent service threads run. With
    // one worker the queue behaves like a strict in-order device; with several
    // it models a device with multiple parallel queues.
    explicit IoScheduler(FlashTranslationLayer& ftl, unsigned worker_count = 2);
    ~IoScheduler();

    IoScheduler(const IoScheduler&) = delete;
    IoScheduler& operator=(const IoScheduler&) = delete;

    // ASYNCHRONOUS API: enqueue the request and immediately return a future
    // that will hold the result once a worker completes it.
    std::future<IoResult> SubmitRead(Lba logical);
    std::future<IoResult> SubmitWrite(Lba logical,
                                      std::vector<std::uint8_t> data);

    // SYNCHRONOUS API: submit and block until the operation completes. Built
    // on top of the async API to show they are the same machinery underneath.
    IoResult Read(Lba logical);
    IoResult Write(Lba logical, std::vector<std::uint8_t> data);

    // Number of requests still waiting in the queue (for demos/metrics).
    std::size_t pending() const;

private:
    struct Request {
        IoType type;
        Lba lba;
        std::vector<std::uint8_t> data;          // input for writes.
        std::promise<IoResult> completion;       // fulfilled by the worker.
    };

    // The function each worker thread runs: pull a request, execute it, signal.
    void WorkerLoop(std::stop_token stop);

    FlashTranslationLayer& ftl_;

    // The request queue and its synchronization.
    mutable std::mutex mtx_;
    std::condition_variable cv_;
    std::queue<Request> queue_;
    bool stopping_ = false;

    // Serializes actual device/FTL access across workers.
    std::mutex device_mtx_;

    std::vector<std::jthread> workers_;
};

}  // namespace storage
