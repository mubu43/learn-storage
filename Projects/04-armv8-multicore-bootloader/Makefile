# ============================================================================
#  Makefile - build the bare-metal ARMv8-A multicore bootloader.
#
#  Produces a raw binary (bootloader.bin) that QEMU loads with -kernel. There is
#  no libc and no OS: we compile freestanding, link with our own linker.ld, and
#  objcopy the ELF into a flat image whose first byte is the reset vector.
# ============================================================================

# Cross toolchain. Any AArch64 bare-metal GCC works; adjust the prefix to match
# what is installed (aarch64-none-elf-, aarch64-linux-gnu-, ...).
CROSS   ?= aarch64-none-elf-
CC       = $(CROSS)gcc
LD       = $(CROSS)ld
OBJCOPY  = $(CROSS)objcopy

# Freestanding, no stdlib, no PIC, hard-fault on anything we forgot to provide.
CFLAGS  = -ffreestanding -nostdlib -nostartfiles -mgeneral-regs-only \
          -Wall -Wextra -O2 -Iinclude
LDFLAGS = -T linker.ld -nostdlib

BUILD   = build
OBJS    = $(BUILD)/start.o $(BUILD)/boot.o $(BUILD)/uart.o \
          $(BUILD)/psci.o  $(BUILD)/emmc_sim.o

.PHONY: all clean run

all: $(BUILD)/bootloader.bin

$(BUILD):
	mkdir -p $(BUILD)

# Assemble the reset vector / EL-transition / SMP-entry code.
$(BUILD)/start.o: src/start.S | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

# Compile the C sources.
$(BUILD)/%.o: src/%.c | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

# Link into an ELF, then flatten to a raw image for -kernel.
$(BUILD)/bootloader.elf: $(OBJS)
	$(LD) $(LDFLAGS) $(OBJS) -o $@

$(BUILD)/bootloader.bin: $(BUILD)/bootloader.elf
	$(OBJCOPY) -O binary $< $@

# Run under QEMU: 4 Cortex-A53 cores, PSCI provided by QEMU, serial to stdio.
run: all
	qemu-system-aarch64 \
	  -machine virt,gic-version=2 \
	  -cpu cortex-a53 -smp 4 -m 256M \
	  -nographic \
	  -kernel $(BUILD)/bootloader.bin

clean:
	rm -rf $(BUILD)
