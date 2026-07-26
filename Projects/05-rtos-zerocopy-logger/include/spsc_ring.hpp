// ============================================================================
//  spsc_ring.hpp  --  Lock-free Single-Producer/Single-Consumer ring buffer.
//
//  This is the heart of the zero-copy logger. Exactly ONE producer thread (the
//  telemetry collector) and exactly ONE consumer thread (the storage writer)
//  share this ring. Under that SPSC restriction we can be completely lock-free
//  using just two atomic indices and acquire/release ordering -- no mutex, no
//  disabled interrupts, and therefore no way for the high-priority telemetry
//  thread to be blocked by the writer (that is what prevents priority
//  inversion in an RTOS).
//
//  WHY SPSC MATTERS
//  ----------------
//  A general MPMC queue needs CAS loops and can spin. An SPSC queue needs
//  neither: the producer owns `head_`, the consumer owns `tail_`, and each only
//  *reads* the other's index. That single-owner-per-index property is what makes
//  the fast path wait-free (bounded, no retries) -- ideal for a real-time
//  telemetry path that must never stall.
//
//  ZERO-COPY DESIGN
//  ----------------
//  The classic queue API is push(value)/pop(&value), which copies the element
//  twice. Instead we expose a *slot-reservation* API:
//
//      producer:  T* s = ring.acquire_write();   // borrow the next slot
//                 fill *s in place;              // write telemetry directly
//                 ring.commit_write();           // publish it
//
//      consumer:  const T* s = ring.acquire_read();
//                 DMA from *s directly to storage;
//                 ring.commit_read();            // free the slot
//
//  The data is written once (by the sensor) and read once (by the DMA engine).
//  Nothing is copied into or out of the queue itself -- that is the "zero-copy"
//  in the project title.
// ============================================================================
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <new>

namespace rtlog {

// Capacity MUST be a power of two so index wrapping is a cheap bit-mask. One
// slot is always left empty to disambiguate "full" from "empty", the standard
// single-empty-slot ring convention.
template <typename T, std::size_t Capacity>
class SpscRing {
    static_assert((Capacity & (Capacity - 1)) == 0,
                  "Capacity must be a power of two");
    static_assert(Capacity >= 2, "Capacity must be at least 2");

public:
    SpscRing() : head_(0), tail_(0) {}

    SpscRing(const SpscRing&)            = delete;
    SpscRing& operator=(const SpscRing&) = delete;

    // ---- Producer side (telemetry thread) --------------------------------

    // Reserve the next write slot, or nullptr if the ring is full. The producer
    // fills the returned slot in place, then calls commit_write().
    T* acquire_write() {
        const std::size_t head = head_.load(std::memory_order_relaxed);
        const std::size_t next = (head + 1) & kMask;
        // Full test: reading the consumer's tail with 'acquire' so that once we
        // see a slot freed, we also see the consumer's completed read of it.
        if (next == tail_.load(std::memory_order_acquire)) {
            return nullptr;   // no space -> caller decides drop vs. overwrite
        }
        return &buffer_[head];
    }

    // Publish the slot returned by acquire_write(). The 'release' store makes
    // the just-written data visible to the consumer *before* it sees the new
    // head -- this is the crucial ordering that makes the queue correct.
    void commit_write() {
        const std::size_t head = head_.load(std::memory_order_relaxed);
        head_.store((head + 1) & kMask, std::memory_order_release);
    }

    // ---- Consumer side (storage writer thread) ---------------------------

    // Get the oldest unread slot, or nullptr if the ring is empty. The consumer
    // reads the slot (e.g. DMAs it out), then calls commit_read().
    const T* acquire_read() {
        const std::size_t tail = tail_.load(std::memory_order_relaxed);
        // Empty test: 'acquire' on head pairs with the producer's release store,
        // so seeing a new head also makes the slot's data visible to us.
        if (tail == head_.load(std::memory_order_acquire)) {
            return nullptr;   // nothing to do
        }
        return &buffer_[tail];
    }

    // Free the slot returned by acquire_read().
    void commit_read() {
        const std::size_t tail = tail_.load(std::memory_order_relaxed);
        tail_.store((tail + 1) & kMask, std::memory_order_release);
    }

    // ---- Observability (approximate; safe to call from either side) ------

    // Number of elements currently queued. Approximate because the other index
    // may move concurrently; useful for high-water-mark telemetry, not control.
    std::size_t size_approx() const {
        const std::size_t head = head_.load(std::memory_order_acquire);
        const std::size_t tail = tail_.load(std::memory_order_acquire);
        return (head - tail) & kMask;
    }

    static constexpr std::size_t capacity() { return Capacity - 1; }

private:
    static constexpr std::size_t kMask = Capacity - 1;

    // Cache-line padding so the producer's head_ and the consumer's tail_ live
    // on different cache lines. Without this, every producer store would
    // invalidate the consumer's cache line (false sharing) and cripple
    // throughput -- a subtle but decisive real-time performance detail.
    static constexpr std::size_t kCacheLine = 64;

    alignas(kCacheLine) std::atomic<std::size_t> head_;  // written by producer
    alignas(kCacheLine) std::atomic<std::size_t> tail_;  // written by consumer
    alignas(kCacheLine) T buffer_[Capacity];             // the storage itself
};

} // namespace rtlog
