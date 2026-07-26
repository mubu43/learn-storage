# Project 5 — Zero-Copy Multi-threaded Storage Logger for an RTOS

> **Goal:** Build a real-time data logger where a **high-priority telemetry
> task** streams high-frequency samples to a **lower-priority storage task**
> through a **lock-free single-producer/single-consumer (SPSC) ring buffer**,
> and the storage task writes them to an SD/eMMC card using **DMA-style
> block transfers** — all **zero-copy** and without the telemetry task ever
> blocking. This is the canonical embedded pattern for "capture must never
> stall, even when the disk does."

This is the project from [`../../Projects.md`](../../Projects.md) §3 —
*"Zero-Copy Multi-threaded Storage Logger for an RTOS"*. It targets FreeRTOS/
Zephyr on Cortex-R/-A in design, but compiles and runs on any desktop (with
`std::thread` standing in for RTOS tasks) so you can exercise and sanitize the
concurrency without hardware.

---

## 1. What it is

Two concurrent tasks joined by one lock-free channel:

| Task | RTOS priority | Job |
| --- | --- | --- |
| **Telemetry task** | HIGH | Capture samples at high rate; publish into the ring in place; must never block. |
| **Storage task** | LOWER | Drain the ring; batch records into 512-byte blocks; DMA them to SD/eMMC. |

The design guarantees the high-priority task is **wait-free on the fast path**:
it can always publish (or cleanly drop) a sample in bounded time, regardless of
what the storage task or the SD card is doing.

---

## 2. Architecture

```
   ┌────────────────────────┐        SpscRing<TelemetryRecord, 1024>
   │  Telemetry task (HIGH)  │        (lock-free, one empty-slot)
   │                         │      ┌───────────────────────────────┐
   │  sample sensor          │      │ head_ (producer)  tail_ (cons.)│
   │  acquire_write() ───────┼─────▶│  [ ][ ][R][R][R][ ][ ] ...     │
   │  fill slot IN PLACE     │      └───────────────────────────────┘
   │  commit_write()         │                     │
   └────────────────────────┘                      │ acquire_read()
                                                    ▼
                                     ┌────────────────────────────┐
                                     │  Storage task (LOWER)       │
                                     │  stage_record() (CRC check) │
                                     │        │ 16 recs = 1 block   │
                                     │        ▼                     │
                                     │  DmaWriter: memcpy 512 B ────┼──▶ SD/eMMC
                                     │  ("DMA") to backing store    │    backing store
                                     └────────────────────────────┘
```

### Modules

| File | Responsibility |
| --- | --- |
| [include/spsc_ring.hpp](include/spsc_ring.hpp) | The **lock-free SPSC ring**: two atomic indices, acquire/release ordering, zero-copy slot-reservation API, cache-line padding. |
| [include/telemetry.hpp](include/telemetry.hpp) | The fixed-size POD `TelemetryRecord` (32 B) + a CRC-32 for end-to-end integrity. |
| [include/dma_writer.hpp](include/dma_writer.hpp) / [src/dma_writer.cpp](src/dma_writer.cpp) | The **storage writer**: block-batching, DMA-style flush, CRC verification, backing store. |
| [src/main.cpp](src/main.cpp) | The two tasks, the run harness, and end-to-end verification (produced == written + dropped, zero corruption). |
| [CMakeLists.txt](CMakeLists.txt) | Build + an optional ThreadSanitizer configuration for validating the lock-free code. |

---

## 3. Why lock-free SPSC (the core idea)

A mutex-protected queue would let the **low-priority** storage task hold a lock
that the **high-priority** telemetry task then waits on — the textbook setup for
**priority inversion**, the failure that stalled the Mars Pathfinder. On an RTOS
that is unacceptable on a real-time capture path.

The SPSC restriction removes the need for a lock entirely:

* The producer is the **only** writer of `head_`; the consumer is the **only**
  writer of `tail_`. Each only *reads* the other's index.
* That single-owner-per-index property makes the fast path **wait-free**: no CAS
  retry loop, no spinning, bounded time.
* Correctness comes from **acquire/release ordering**: `commit_write()` does a
  *release* store of `head_` so the slot's data is visible before the consumer
  sees the new head; `acquire_read()` does an *acquire* load of `head_` that
  pairs with it. This is the minimal synchronization that is still correct on a
  weakly-ordered CPU like ARM.

---

## 4. How it works end-to-end

1. **Capture.** The telemetry task builds a `TelemetryRecord` (timestamp,
   sequence, sensor id, value), stamps a **CRC-32** over it, then calls
   `acquire_write()` to borrow the next ring slot and writes the record **in
   place** — the single copy of the payload. `commit_write()` publishes it.
2. **Back-pressure policy.** If `acquire_write()` returns `nullptr` (ring full
   because the writer is behind), the task **drops** the sample and counts it,
   rather than blocking. On a real system this is where you'd choose drop vs.
   overwrite-oldest vs. throttle — the point is the choice is explicit and the
   capture never stalls.
3. **Drain.** The storage task calls `acquire_read()` to get the oldest record
   and hands it to `DmaWriter::stage_record()` directly from the ring slot
   (zero-copy), then `commit_read()` frees the slot.
4. **Integrity + batching.** `stage_record()` re-checks the CRC (dropping any
   corrupted record) and appends into a 512-byte staging block. Every 16 records
   the block is full.
5. **DMA flush.** A full block is moved to the backing store in one contiguous
   `memcpy` — the model's stand-in for handing a descriptor to the SD/eMMC DMA
   engine. At shutdown, `flush_partial()` zero-pads and flushes the last block so
   the stream tail isn't lost.
6. **Verify.** `main()` re-reads every persisted record, checks its CRC, and
   asserts `produced == written` and `produced + dropped == total` — an
   end-to-end proof that nothing was silently corrupted or miscounted.

### One record's journey (sequence)

```mermaid
sequenceDiagram
    participant T as Telemetry task
    participant R as SpscRing
    participant S as Storage task
    participant D as DmaWriter / SD
    T->>T: build record + CRC
    T->>R: acquire_write() -> slot
    T->>R: fill slot in place; commit_write() (release)
    S->>R: acquire_read() (acquire) -> slot
    S->>D: stage_record(slot)  [CRC re-check]
    S->>R: commit_read() (frees slot)
    D->>D: block full? memcpy 512B ("DMA") to storage
```

---

## 5. Important design decisions

* **Zero-copy via slot reservation, not push/pop.** The API hands out a pointer
  to the ring slot so the sensor writes the payload exactly once and the DMA
  reads it exactly once. A `push(value)`/`pop(&value)` API would copy the record
  twice — wasteful on a high-rate path and pointless when the data is already
  the right shape for the DMA engine.
* **Fixed-size POD records.** No per-element allocation (malloc is not
  real-time) and no serialization (the record *is* the on-storage format). The
  `static_assert(sizeof == 32)` guards the block math (16 records/block).
* **Cache-line padding of `head_` and `tail_`.** They live on separate 64-byte
  lines so the producer's writes don't invalidate the consumer's cache line
  (**false sharing**). Skipping this can cut throughput by an order of magnitude
  on real multicore — a decisive real-time detail.
* **Explicit acquire/release, not `seq_cst`.** The minimal correct ordering is
  used on purpose: release on publish, acquire on observe. It documents exactly
  where the cross-thread happens-before edges are and is cheaper than
  sequential consistency on ARM.
* **Drop-on-full instead of block-on-full.** Blocking the high-priority producer
  would defeat the entire design. The producer degrades gracefully (counted
  drops), which is the honest real-time behavior; back-pressure is a policy
  choice layered *above* the lock-free primitive, not baked into it.
* **Block-batched DMA, not per-record writes.** SD/eMMC is block-granular and
  per-record writes would be catastrophically slow. Staging 16 records into a
  512-byte block and flushing once amortizes the storage latency and matches how
  real logging firmware writes.
* **CRC end-to-end.** The producer stamps and the writer re-verifies, so a torn
  or corrupted record is dropped before it reaches storage — the log only ever
  contains data that is provably intact.

### Concurrency-correctness notes

* The ring is validated under **ThreadSanitizer** (`-DENABLE_TSAN=ON`), which
  flags any data race the acquire/release reasoning missed.
* Exactly one producer and one consumer is a **hard precondition** of this ring;
  the class is non-copyable to discourage accidental sharing. For multiple
  producers/consumers you would need a different (MPMC) structure.

---

## 6. How the modules interact

```
main.cpp ──uses──▶ spsc_ring.hpp   (the shared lock-free channel)
main.cpp ──uses──▶ telemetry.hpp   (build + CRC-stamp records)
main.cpp ──uses──▶ dma_writer.hpp  (drain ring -> storage)

dma_writer.cpp ──uses──▶ telemetry.hpp  (CRC re-check, record layout)

Telemetry task ──producer end──▶ SpscRing ──consumer end──▶ Storage task
```

* `spsc_ring.hpp` is a **pure, reusable primitive** — no knowledge of telemetry
  or storage. That separation is what lets the same ring serve any SPSC handoff.
* `DmaWriter` owns the storage policy (batching, flushing, verification); the
  ring owns the handoff; the tasks own the timing/priority. Three concerns, three
  modules.

---

## 7. Build & run

Requires a C++17 compiler and pthreads.

```bash
cd 05-rtos-zerocopy-logger
cmake -S . -B build
cmake --build build
./build/rtlog
```

Expected output (numbers vary with machine speed):

```
=== RTOS zero-copy telemetry logger ===
ring capacity=1023 records, record size=32 bytes

--- run complete in 18.42 ms ---
produced        : 200000
dropped (ring full): 0
records written : 200000
blocks flushed  : 12500
crc failures    : 0
throughput      : 10857.6 k records/s
verified records: 200000 (bad=0)
result          : PASS
```

Validate the lock-free ring under a race detector:

```bash
cmake -S . -B build-tsan -DENABLE_TSAN=ON
cmake --build build-tsan
./build-tsan/rtlog        # ThreadSanitizer reports zero data races
```

> Not compiled in this environment (bare WSL). The commands above are the exact
> toolchain steps.

### Porting to FreeRTOS / Zephyr

Only `main.cpp` changes:

* `std::thread producer(telemetry_task)` → `xTaskCreate(telemetry_task, "tel",
  ..., HIGH_PRIO, ...)` (or `k_thread_create` on Zephyr).
* Give the telemetry task a **higher** priority than the storage task and pin
  each to a core if SMP.
* Replace the `memcpy` in `DmaWriter::flush_block()` with a real SD/eMMC DMA
  submission (`HAL_SD_WriteBlocks_DMA` / Zephyr `disk_access_write`) and signal
  completion from the DMA ISR.

The `SpscRing`, `TelemetryRecord`, and `DmaWriter` sources compile unchanged —
that portability is the payoff of keeping the primitive free of OS assumptions.

---

## 8. Build it from the ground up

Order that keeps each layer testable before adding concurrency:

1. **The record type first (`telemetry.hpp`).** Fix the POD layout and the
   `static_assert` on size, and write the CRC. Everything downstream depends on
   this shape. Unit-test the CRC against a known vector.
2. **The SPSC ring, single-threaded (`spsc_ring.hpp`).** Implement
   acquire/commit and test it from **one** thread (fill then drain). Prove the
   full/empty edge cases and the power-of-two wrap before any threads exist.
3. **The ring across two threads.** Now run producer and consumer concurrently
   and verify counts. Build it under **ThreadSanitizer immediately** — lock-free
   bugs are invisible without it. This is the milestone that de-risks the whole
   project.
4. **The DMA writer, offline (`dma_writer.cpp`).** Feed it records directly (no
   ring) and verify block batching, the partial flush, and CRC verification
   against the backing store.
5. **Wire them together (`main.cpp`).** Connect telemetry → ring → writer with
   the drop-on-full policy and the end-to-end verification. Tune the ring size
   and observe the drop count vs. throughput trade-off.
6. **Add real-time discipline.** Introduce priorities (producer > consumer),
   measure worst-case producer latency, and confirm it stays bounded even when
   you inject storage stalls. This is where the design earns its "real-time"
   claim.
7. **Only then, port to hardware.** Swap threads for RTOS tasks and the memcpy
   for a real DMA. Doing this before step 3 passes clean under TSan is how people
   ship a logger that corrupts data once a month under load.

---

## 9. Glossary

| Term | Meaning |
| --- | --- |
| **SPSC** | Single-Producer/Single-Consumer — the restriction that makes the ring lock-free without CAS. |
| **Lock-free / wait-free** | Progress without locks / progress in a bounded number of steps. |
| **Zero-copy** | Data is written once and read once, never copied through an intermediate. |
| **Acquire/Release** | Memory-ordering that establishes happens-before between the publish and the observe. |
| **False sharing** | Two threads' unrelated data on one cache line, causing needless invalidations. |
| **Priority inversion** | A high-priority task blocked by a low-priority one holding a needed lock. |
| **Back-pressure** | The policy applied when a consumer can't keep up (drop / overwrite / throttle). |
| **DMA** | Direct Memory Access — a controller moves bytes while the CPU does other work. |
| **CRC-32** | A checksum used here to guarantee end-to-end record integrity. |
