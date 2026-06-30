#!/usr/bin/env bash
# =============================================================================
#  test_driver.sh  -  load, exercise and unload the ramblock driver
# -----------------------------------------------------------------------------
#  ALWAYS run this inside a disposable VM (see README "Running safely in QEMU").
#  A faulty kernel module can panic or corrupt the whole machine.
#
#  Usage:  sudo ./test_driver.sh
# =============================================================================
set -euo pipefail

MODULE=ramblock
KO=./${MODULE}.ko
DEV=/dev/${MODULE}0
CAP_MB=32

if [[ $EUID -ne 0 ]]; then
	echo "This script must be run as root (sudo)." >&2
	exit 1
fi

echo "==> Building module + test helper"
make
make test_ioctl

echo "==> Inserting module (capacity_mb=${CAP_MB})"
insmod "${KO}" capacity_mb=${CAP_MB}

echo "==> Kernel log (last lines):"
dmesg | tail -n 5

echo "==> Device node:"
ls -l "${DEV}"

echo "==> Running user-space ioctl + I/O test"
./test_ioctl "${DEV}"

echo "==> Creating a filesystem on the RAM disk and mounting it"
mkfs.ext4 -q "${DEV}"
MNT="$(mktemp -d)"
mount "${DEV}" "${MNT}"
echo "storage roadmap stage 2" > "${MNT}/hello.txt"
sync
cat "${MNT}/hello.txt"
umount "${MNT}"
rmdir "${MNT}"

echo "==> Removing module"
rmmod "${MODULE}"
dmesg | tail -n 3

echo "==> Done."
