// ============================================================================
//  main.cpp  --  End-to-end demo that wires the simulated UFS driver to the
//                simulated UFS controller and exercises the full stack.
//
//  What this demonstrates, in order:
//    1. Construct a shared "physical memory" arena + an MMIO register file.
//    2. Power on the controller "hardware" (its own worker thread).
//    3. Run the driver's bring-up sequence (HCE, DME_LINKSTARTUP, UTRL start).
//    4. Enumerate the device (INQUIRY, READ CAPACITY).
//    5. Do a WRITE then READ and verify the data round-trips.
//
//  Everything the driver does reaches the controller ONLY through the shared
//  registers and shared memory -- never a direct function call -- exactly like
//  real DMA hardware.
// ============================================================================
#include "ufshci.hpp"
#include "host_memory.hpp"
#include "ufs_controller.hpp"
#include "ufs_driver.hpp"

#include <cstdio>
#include <cstring>
#include <vector>

int main() {
    using namespace ufs;

    // 16 MiB shared arena: plenty for descriptors, UPIUs, and data buffers.
    HostMemory      mem(16 * 1024 * 1024);
    UfsHciRegisters regs{};

    // The "silicon": 4096 blocks x 512 bytes = 2 MiB logical unit.
    UfsController controller(mem, regs, /*blocks=*/4096, /*block_size=*/512);
    controller.start();   // spins up the autonomous hardware thread

    UfsDriver driver(mem, regs);

    std::printf("[host] bringing up UFS host controller...\n");
    if (!driver.initialize()) {
        std::printf("[host] ERROR: controller bring-up failed\n");
        controller.stop();
        return 1;
    }
    std::printf("[host] link up, transfer list running.\n");

    // --- Enumerate ----------------------------------------------------------
    std::string vendor, product;
    if (driver.inquiry(vendor, product)) {
        std::printf("[host] INQUIRY: vendor='%s' product='%s'\n",
                    vendor.c_str(), product.c_str());
    }
    uint32_t last_lba = 0, bs = 0;
    if (driver.read_capacity(last_lba, bs)) {
        std::printf("[host] READ CAPACITY: last_lba=%u block_size=%u (%u KiB total)\n",
                    last_lba, bs, ((last_lba + 1) * bs) / 1024);
    }

    // --- Write then read back, verify round-trip ----------------------------
    const uint32_t lba = 100, blocks = 4;
    std::vector<uint8_t> out(blocks * bs), in(blocks * bs);
    for (std::size_t i = 0; i < out.size(); ++i)
        out[i] = static_cast<uint8_t>((i * 7 + 3) & 0xFF);   // deterministic pattern

    std::printf("[host] WRITE %u blocks @ LBA %u...\n", blocks, lba);
    if (!driver.write(lba, blocks, out.data())) {
        std::printf("[host] ERROR: write failed\n");
        controller.stop();
        return 1;
    }

    std::printf("[host] READ  %u blocks @ LBA %u...\n", blocks, lba);
    if (!driver.read(lba, blocks, in.data())) {
        std::printf("[host] ERROR: read failed\n");
        controller.stop();
        return 1;
    }

    if (std::memcmp(out.data(), in.data(), out.size()) == 0) {
        std::printf("[host] SUCCESS: data round-trip verified (%zu bytes).\n",
                    out.size());
    } else {
        std::printf("[host] FAILURE: data mismatch!\n");
        controller.stop();
        return 1;
    }

    controller.stop();  // power down the hardware thread cleanly
    std::printf("[host] controller stopped. done.\n");
    return 0;
}
