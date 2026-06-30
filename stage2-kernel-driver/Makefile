# =============================================================================
#  Makefile  -  Stage 2 Linux kernel block driver
# -----------------------------------------------------------------------------
#  This is a standard "kbuild" out-of-tree module Makefile. It asks the kernel
#  build system (located at KDIR) to compile ramblock.c into ramblock.ko using
#  the headers of the currently running (or specified) kernel.
# =============================================================================

# The kernel object our module is built from.
obj-m += ramblock.o

# Kernel build directory. Override for cross/VM builds, e.g.:
#   make KDIR=~/linux-6.6
KDIR ?= /lib/modules/$(shell uname -r)/build
PWD  := $(shell pwd)

# Default target: build the .ko kernel module.
all:
	$(MAKE) -C $(KDIR) M=$(PWD) modules

# Build the small user-space ioctl test helper (ordinary gcc, not kbuild).
test_ioctl: test_ioctl.c
	$(CC) -Wall -Wextra -o test_ioctl test_ioctl.c

clean:
	$(MAKE) -C $(KDIR) M=$(PWD) clean
	rm -f test_ioctl

.PHONY: all clean
