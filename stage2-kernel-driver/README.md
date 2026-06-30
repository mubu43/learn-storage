# Stage 2 — A Minimal Linux Block Device Driver (OS & Driver Layer)

> **Goal:** Understand how an operating system communicates with storage by
> writing a real Linux **block device driver** in kernel C.

This stage takes the Stage 1 RAM-disk concept and pushes it *into the Linux
kernel*. After loading the module you get a genuine block device,
`/dev/ramblock0`, that the OS can partition, format with `mkfs`, and mount —
just like a real disk.

> ⚠️ **Run everything in a throwaway VM (QEMU/KVM).** A bug in kernel space can
> panic or corrupt the whole machine. See *Running safely in QEMU* below.

---

## What the driver does

`ramblock.c` registers a multi-queue (**blk-mq**) block device backed by a
`vmalloc`'d region of kernel RAM. Key pieces, mapped to the concepts in the
project guide:

| Concept | Where in the code |
| --- | --- |
| Register a block device | `register_blkdev`, `blk_mq_alloc_disk`, `add_disk` |
| Kernel memory allocation | `kzalloc` (struct), `vmalloc`/`vfree` (data store) |
| Request queue handling | `struct blk_mq_tag_set`, `ramblock_queue_rq` |
| Servicing I/O | `rq_for_each_segment` + `kmap_local_page` + `memcpy` |
| `open` / `release` | `ramblock_open`, `ramblock_release` |
| `ioctl` | `ramblock_ioctl` → custom `RAMBLOCK_GET_CAPACITY` |
| Disk geometry | `ramblock_getgeo` |

### The request path, end to end
1. A process reads/writes `/dev/ramblock0` (or a filesystem mounted on it).
2. The kernel block layer batches sectors into a `struct request`.
3. blk-mq calls our `ramblock_queue_rq()`.
4. We iterate each memory segment of the request, map its page, and `memcpy`
   to/from our RAM store at the right sector offset.
5. We call `blk_mq_end_request()` to signal completion.

A user-space helper, `test_ioctl.c`, demonstrates the **user↔kernel boundary**:
it issues the custom `ioctl` to read the capacity and does a raw block-aligned
write/read round-trip.

---

## What you learn
Kernel-space paradigms, kernel memory allocation, navigating core kernel data
structures (`gendisk`, `request`, `bio_vec`, `blk_mq_tag_set`), the `ioctl`
interface, and how the OS storage stack passes commands down to a driver.

---

## Build & run

### Prerequisites
```bash
# Debian/Ubuntu — install headers for your running kernel + build tools
sudo apt-get install build-essential linux-headers-$(uname -r)
```

### Build the module
```bash
make                 # produces ramblock.ko
make test_ioctl      # builds the user-space test program
```

### Load, test, unload (scripted)
```bash
sudo ./test_driver.sh
```
This loads the module, prints kernel log lines, runs the ioctl/I-O test,
creates an ext4 filesystem on the device, mounts it, writes a file, then
unloads everything.

### Or do it manually
```bash
sudo insmod ramblock.ko capacity_mb=32
dmesg | tail
sudo ./test_ioctl /dev/ramblock0
sudo mkfs.ext4 /dev/ramblock0
sudo mount /dev/ramblock0 /mnt
# ... use it like a real disk ...
sudo umount /mnt
sudo rmmod ramblock
```

---

## Running safely in QEMU
Build a tiny VM image (or use a cloud image), share this folder, and load the
module *inside* the guest:
```bash
# Example with a prebuilt cloud image + virtfs share:
qemu-system-x86_64 -enable-kvm -m 2G \
    -kernel /boot/vmlinuz-$(uname -r) \
    -append "console=ttyS0 root=/dev/sda rw" \
    -drive file=disk.img,format=raw \
    -virtfs local,path=$PWD,mount_tag=share,security_model=none \
    -nographic
# inside the guest: mount -t 9p -o trans=virtio share /mnt && cd /mnt && make
```

---

## API/version note
The kernel's internal block API changes frequently. This module targets the
**blk-mq** API found in Linux **5.15 – 6.x** (`blk_mq_alloc_disk`,
`blk_mode_t`, `kmap_local_page`). On older kernels you may need
`blk_alloc_disk` + `fmode_t`, and on much older ones the legacy
`blk_init_queue` request function. If compilation fails, compare the prototypes
in your `linux/blk-mq.h` and `linux/blkdev.h`.

## Files
```
stage2-kernel-driver/
├── ramblock.c       # the kernel module (block driver)
├── test_ioctl.c     # user-space ioctl + I/O test program
├── test_driver.sh   # end-to-end load/test/unload script (run as root in a VM)
├── Makefile         # kbuild out-of-tree module Makefile
└── README.md
```

## Where this leads
In **Stage 3** we drop below the generic block layer and emulate an actual
storage **protocol controller** (NVMe) with doorbells, submission/completion
queues and DMA — the mechanism real hardware uses to talk to this very stack.
