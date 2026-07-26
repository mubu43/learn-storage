# Project 4 — Bare-Metal Multicore Bootloader for ARMv8-A

> **Goal:** Write a bare-metal bootloader for a multi-core ARM64 platform (the
> QEMU `virt` machine, 4× Cortex-A53) that handles the **reset vector**, steps
> the CPU **down the Exception Levels (EL3/EL2 → EL1)**, sets up a stack and a
> vector table, **loads a payload from simulated eMMC block storage**, and
> **brings up the secondary cores (SMP boot) via PSCI `CPU_ON`** — synchronizing
> them through a shared memory barrier.

This is the project from [`../../Projects.md`](../../Projects.md) §2 —
*"Bare-Metal Multicore Bootloader for ARMv8-A"*. It runs entirely under QEMU, no
hardware required, and every step maps directly onto what a real first/second
stage bootloader (or an OS's CPU-online path) does.

---

## 1. What it is

A tiny, freestanding ARM64 image (`bootloader.bin`) that QEMU loads with
`-kernel`. It has no libc, no OS, and starts life with nothing configured. It
demonstrates the four pillars of ARMv8 boot:

| Pillar | What we do |
| --- | --- |
| **Reset & CPU identity** | Read `MPIDR_EL1`, park secondaries, boot only core 0. |
| **Exception-Level descent** | Detect current EL and `ERET` down to EL1 with correct `SCR_EL3`/`HCR_EL2`. |
| **C environment** | Vector table (`VBAR_EL1`), stack, `.bss` zeroing, jump to `main()`. |
| **SMP bring-up** | Load a payload from block storage, then `PSCI CPU_ON` each secondary and barrier-sync. |

---

## 2. Architecture

```
   Reset (all 4 cores enter _start)
        │
        ├── core != 0 ──▶ secondary_park:  WFE loop  ◀─────────────┐
        │                                                          │ released later
        └── core == 0 (primary)                                    │ by PSCI CPU_ON
              │                                                     │
              ▼                                                     │
        detect EL ──▶ from_el3 / from_el2 ──ERET──▶ at_el1          │
              │                                                     │
              ▼                                                     │
        VBAR_EL1, SP, zero .bss ──▶ main()  (boot.c)                │
              │                                                     │
              ├─ uart_init()                                        │
              ├─ load_payload()  ◀── emmc_sim.c (block 0 header)    │
              └─ for cpu in 1..3:                                   │
                     psci_cpu_on(cpu, _secondary_entry) ───SMC───▶ EL3/QEMU PSCI
                            │                                        │
                            ▼                                        │
                     _secondary_entry (start.S) ── per-core SP ──▶ secondary_main()
                            │                                        │
                            └─ g_cores_online++ ; wait g_release ────┘
              │
              ▼
        release all ; SEV ; psci_system_off()
```

### Modules

| File | Responsibility |
| --- | --- |
| [src/start.S](src/start.S) | Reset vector, CPU identity, EL3/EL2→EL1 descent, vector table, primary + secondary C-environment setup. |
| [src/boot.c](src/boot.c) | `main()`: console, payload load, PSCI SMP bring-up, the SMP barrier, and `secondary_main()`. |
| [src/uart.c](src/uart.c) / [include/uart.h](include/uart.h) | Raw MMIO PL011 UART driver (console before any OS). |
| [src/psci.c](src/psci.c) / [include/psci.h](include/psci.h) | PSCI `CPU_ON`/`SYSTEM_OFF` via the `SMC` instruction. |
| [src/emmc_sim.c](src/emmc_sim.c) / [include/emmc_sim.h](include/emmc_sim.h) | Simulated eMMC block device with a boot-image header in block 0. |
| [linker.ld](linker.ld) | Places the image at `0x40080000`, orders `.text.boot` first, carves stacks + `.bss` bounds. |
| [Makefile](Makefile) | Cross-compile → link → objcopy to a raw image; `make run` launches QEMU. |

---

## 3. The one hard idea: Exception Levels

ARMv8-A has four privilege levels. Boot firmware starts high and hands control
downward:

```
  EL3  Secure Monitor / firmware   ← PSCI lives here; SMC traps to it
  EL2  Hypervisor
  EL1  OS kernel                   ← our bootloader runs here after descent
  EL0  Applications
```

The tricky part is that **before** you `ERET` from EL3→EL2 or EL2→EL1 you must
configure the level below:

* `SCR_EL3.RW = 1` → the next level runs in AArch64 (not AArch32).
* `SCR_EL3.NS = 1` → the next level is Non-secure.
* `HCR_EL2.RW = 1` → EL1 runs in AArch64.
* `SPSR_ELx` → the target mode (`EL1h`, DAIF masked) the `ERET` restores.
* `ELR_ELx` → the address `ERET` jumps to (`at_el1`).

Getting these wrong is the classic ARMv8 boot failure: the CPU either faults
immediately or silently drops into AArch32. `start.S` detects the entry EL with
`CurrentEL` and only performs the transitions it actually needs.

---

## 4. How it works end-to-end

1. **Reset.** All four cores begin at `_start`. Each reads `MPIDR_EL1`; cores 1–3
   immediately enter a `WFE` park loop. Only core 0 continues.
2. **EL descent.** Core 0 reads `CurrentEL`. If at EL3 it programs `SCR_EL3` and
   `ERET`s down; if at EL2 it programs `HCR_EL2` and `ERET`s. Either way it lands
   at `at_el1`.
3. **C environment.** It installs the vector table (`VBAR_EL1`), sets a sane
   `SCTLR_EL1` (MMU/caches off for simplicity), points `SP` at `__stack_top`,
   zeroes `.bss`, and calls `main()`.
4. **Console + payload.** `main()` brings up the PL011 UART, then reads block 0
   of the simulated eMMC, validates the `BOOT` magic, and reads the payload
   length from the header — the real "second-stage loads next stage" flow.
5. **SMP bring-up.** For each secondary core it issues `PSCI CPU_ON(cpu,
   _secondary_entry, ctx)`. This is an `SMC` that traps to QEMU's PSCI
   implementation, which physically releases the target core at
   `_secondary_entry`.
6. **Secondary check-in.** Each woken core sets up its own per-core stack (in
   `start.S`), runs `secondary_main()`, prints its id, increments the shared
   `g_cores_online` counter behind a `dmb`, and waits on its release flag. The
   primary uses a **barrier** — it won't start core N+1 until core N has checked
   in — giving deterministic, readable bring-up ordering.
7. **Handoff & shutdown.** Once all cores are online the primary sets every
   release flag, issues `SEV` to wake the parked secondaries, prints "handoff
   complete", and calls `PSCI SYSTEM_OFF` to end the QEMU run cleanly.

### SMP bring-up (sequence)

```mermaid
sequenceDiagram
    participant P as Primary (core 0)
    participant F as EL3 / QEMU PSCI
    participant S as Secondary (core N)
    P->>F: SMC PSCI_CPU_ON(N, _secondary_entry, ctx)
    F->>S: release core N at _secondary_entry
    S->>S: set per-core stack, VBAR_EL1
    S->>S: g_cores_online++ (dmb)
    P->>P: wait until g_cores_online == N+1
    Note over P,S: repeat for each secondary (barrier ordering)
    P->>S: g_release[*]=1 ; SEV
    P->>F: SMC PSCI_SYSTEM_OFF
```

---

## 5. Important design decisions

* **Detect the entry EL instead of assuming EL3.** QEMU can start the image at
  EL3, EL2, or EL1 depending on flags (`-machine virt,secure=on`, `virtualization=on`,
  etc.). Reading `CurrentEL` and only performing the needed `ERET`s makes the
  loader robust to how it is launched — a real portability concern.
* **Park secondaries at the reset vector, release via PSCI.** Rather than a
  hard-coded spin-table, we use the ARM-standard PSCI interface. This is exactly
  how modern ARM64 Linux onlines CPUs, so the pattern is directly transferable —
  and it keeps SoC-specific power sequencing behind the `SMC`.
* **PSCI over an SMC, arguments pinned to registers.** `psci.c` uses inline asm
  with `register ... __asm__("xN")` so the SMC Calling Convention (id in x0,
  args in x1–x3, result in x0) is honored exactly. This is the same ABI real
  secure firmware expects.
* **A deterministic bring-up barrier.** The primary brings cores up **one at a
  time** and waits for each to increment `g_cores_online`. This trades a little
  parallelism for reproducible logs and an obvious mental model — invaluable
  when debugging SMP, where nondeterministic races are the norm.
* **Explicit memory barriers (`dmb`/`sev`/`wfe`).** Cross-core flags are updated
  with a `dmb sy` on the writer and consumed with `wfe`/`sev` wakeups. With the
  MMU off, memory is trivially coherent, but the barriers document *where*
  ordering matters so the code ports correctly once caches are enabled.
* **`.text.boot` first in the link map.** Execution starts at the image's first
  byte, so the linker script `KEEP`s `.text.boot` (containing `_start`) at the
  very front and pins the base to QEMU's `-kernel` load address `0x40080000`.
* **Freestanding build, raw binary.** `-ffreestanding -nostdlib -nostartfiles`
  plus an `objcopy -O binary` yields an image with no ELF loader assumptions —
  what a boot ROM actually consumes.

### Security / robustness notes

* The simulated eMMC read **bounds-checks** `lba + count` against the device size
  before copying, and the loader **validates the `BOOT` magic** before trusting
  the payload length — the same "verify the header before you act on it" rule
  that prevents malicious/corrupt boot images from steering execution.
* Secondary cores set up their **own** stacks at distinct addresses
  (`__sec_stack_top - coreid*4096`), so they cannot corrupt each other's or the
  primary's stack — a common SMP-boot bug.
* Failure paths (`payload error`, `PSCI CPU_ON` failure) log and halt/skip rather
  than continuing into undefined state.

---

## 6. How the modules interact

```
start.S ──(ERET, stack, bss)──▶ boot.c:main()
start.S ──exports _secondary_entry──▶ used by boot.c as the PSCI entry point
boot.c  ──calls──▶ uart.c    (console output at every step)
boot.c  ──calls──▶ psci.c    (CPU_ON / SYSTEM_OFF via SMC)
boot.c  ──calls──▶ emmc_sim.c(read + validate the payload header)
linker.ld ──defines──▶ __stack_top, __sec_stack_top, __bss_start/end (used by start.S)
```

* `start.S` and `boot.c` share the SMP handoff: `start.S` provides the raw
  entry + per-core stack; `boot.c` provides the C-level `secondary_main()` and
  the barrier.
* `psci.c` is the only place the `SMC` instruction appears — the single boundary
  between our EL1 code and the secure firmware.

---

## 7. Build & run

Requires an AArch64 bare-metal GCC and QEMU.

```bash
cd 04-armv8-multicore-bootloader

# Build (adjust CROSS= to your toolchain prefix if needed)
make CROSS=aarch64-none-elf-      # -> build/bootloader.bin

# Run: 4 cores, PSCI provided by QEMU, serial on stdio
make run
# (equivalently)
qemu-system-aarch64 -machine virt,gic-version=2 -cpu cortex-a53 \
    -smp 4 -m 256M -nographic -kernel build/bootloader.bin
```

Expected serial output:

```
=== ARMv8-A multicore bootloader ===
[boot] primary core at EL1, console up.
[boot] reading payload header from eMMC block 0...
[boot] payload header OK, length=0x0000000000000020 bytes
[boot] bringing up secondary cores via PSCI CPU_ON...
[core 0x0000000000000001] online (context=0x00000000c0de0001)
[core 0x0000000000000002] online (context=0x00000000c0de0002)
[core 0x0000000000000003] online (context=0x00000000c0de0003)
[boot] all cores online: count=0x0000000000000004
[boot] handoff complete. System would now jump to the OS.
[boot] powering off.
```

> Not compiled in this environment (bare WSL, no cross toolchain). The commands
> above are the exact build/run steps.

---

## 8. Build it from the ground up

Order that keeps you able to *see something* at every step (crucial in bare
metal, where a mistake is usually a silent hang):

1. **A UART "hello" at reset.** Write the *minimum* `start.S` that sets a stack
   and calls a C function, plus `uart.c`, and print one line. If you can't get a
   character out, nothing else can be debugged. Do this before any EL work.
2. **The linker script.** Pin the base to `0x40080000`, put `.text.boot` first,
   define `__stack_top` and `.bss` bounds. Confirm the image still prints.
3. **Exception-Level descent.** Add the `CurrentEL` detect and the EL3/EL2→EL1
   `ERET` sequences. Print the EL before and after to prove you landed at EL1.
4. **Vector table + `.bss` zeroing.** Install `VBAR_EL1` and zero `.bss`. Now C
   globals and traps behave correctly. This is a stable base to build on.
5. **Simulated block storage.** Add `emmc_sim.c` and the payload header
   validation. You now have the "load next stage" half of a bootloader.
6. **One secondary core.** Add `psci.c` (`CPU_ON`) and `_secondary_entry` with a
   per-core stack, and bring up **just core 1**. Getting one secondary to print
   its id is the single hardest milestone — do it before scaling out.
7. **All cores + the barrier.** Loop `CPU_ON` over cores 1–3 with the
   `g_cores_online` barrier and per-core release flags. Add the `dmb`/`sev`/`wfe`
   handshake.
8. **Clean shutdown & hardening.** Add `PSCI SYSTEM_OFF`, failure paths, and
   only *then* consider enabling the MMU/caches (a large, separate step). Turning
   the MMU on before SMP works is how people lose days to inscrutable hangs.

---

## 9. Glossary

| Term | Meaning |
| --- | --- |
| **Reset vector** | The address the CPU begins executing at after reset (`_start`). |
| **Exception Level (EL0–EL3)** | ARMv8 privilege levels; firmware descends EL3→EL1. |
| **`ERET`** | Exception return — restores `SPSR`/`ELR` and drops to a lower EL. |
| **MPIDR_EL1** | Multiprocessor Affinity Register — identifies which core you are. |
| **VBAR_EL1** | Vector Base Address Register — where the CPU jumps on exceptions. |
| **PSCI** | Power State Coordination Interface — ARM-standard CPU power control. |
| **SMC** | Secure Monitor Call — traps to EL3 firmware (carries PSCI calls). |
| **SMP** | Symmetric Multiprocessing — bringing up and running multiple cores. |
| **WFE / SEV / DMB** | Wait-For-Event / Send-Event / Data-Memory-Barrier — the SMP handoff primitives. |
| **PL011** | ARM PrimeCell UART; QEMU `virt` maps it at `0x0900_0000`. |
