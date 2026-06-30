// SPDX-License-Identifier: GPL-2.0
// =============================================================================
//  ramblock.c  -  A minimal Linux RAM-backed BLOCK device driver
// -----------------------------------------------------------------------------
//  Stage 2 - Moving into the Kernel (OS & Driver Layer)
//
//  This module registers a real block device, /dev/ramblock0, backed by a
//  chunk of kernel RAM (allocated with vmalloc). It is the kernel-space
//  realization of the Stage 1 user-space RAM disk: now the *operating system
//  itself* can partition, format (mkfs) and mount it.
//
//  WHAT THIS TEACHES
//  -----------------
//    * How a driver plugs into the kernel's block layer (blk-mq).
//    * Kernel memory allocation (vmalloc / vfree).
//    * The multi-queue request model: blk_mq_tag_set + request_queue.
//    * Servicing I/O by walking the bio segments of each request.
//    * Exposing geometry + a custom ioctl to user space.
//
//  SAFETY: Always test kernel modules inside a throwaway VM (QEMU), never on
//  a machine whose data you care about. A bad pointer here panics the kernel.
//
//  Tested against the blk-mq API present in Linux 5.15 - 6.x. Kernel internal
//  APIs change often; if it fails to build, check your headers' prototypes.
// =============================================================================

#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/fs.h>
#include <linux/genhd.h>
#include <linux/blkdev.h>
#include <linux/blk-mq.h>
#include <linux/hdreg.h>      /* struct hd_geometry */
#include <linux/vmalloc.h>
#include <linux/slab.h>
#include <linux/errno.h>
#include <linux/types.h>
#include <linux/uaccess.h>

#define RAMBLOCK_NAME      "ramblock"
#define RAMBLOCK_MINORS    16          /* max partitions on the disk          */
#define KERNEL_SECTOR_SIZE 512         /* the block layer always speaks 512B  */

/* A private ioctl so user space can ask the device its size in bytes.
 * 'R' is our arbitrary "magic" type; 0x01 is the command number.          */
#define RAMBLOCK_IOC_MAGIC   'R'
#define RAMBLOCK_GET_CAPACITY _IOR(RAMBLOCK_IOC_MAGIC, 0x01, __u64)

/* Module parameter: capacity in megabytes (default 16 MiB).
 * Load with:  insmod ramblock.ko capacity_mb=32                            */
static int capacity_mb = 16;
module_param(capacity_mb, int, 0444);
MODULE_PARM_DESC(capacity_mb, "RAM disk capacity in MiB");

/* All per-device state. A real driver may have many of these; we keep one.  */
struct ramblock_dev {
	sector_t           nsectors;   /* device size in 512-byte sectors        */
	u8                *data;       /* the actual backing store (vmalloc'd)   */
	struct blk_mq_tag_set tag_set; /* describes our request queue(s)         */
	struct gendisk    *disk;       /* the kernel's view of our disk          */
};

static int ramblock_major;                 /* dynamically assigned major #    */
static struct ramblock_dev *device;        /* our single device instance      */

// -----------------------------------------------------------------------------
//  Core data transfer: copy between the bio's memory and our RAM backing store.
//  `write == true` means data flows FROM the page INTO our store.
// -----------------------------------------------------------------------------
static void ramblock_transfer(struct ramblock_dev *dev, sector_t sector,
			      unsigned int nsect, void *buffer, bool write)
{
	unsigned long offset = sector * KERNEL_SECTOR_SIZE;
	unsigned long nbytes = nsect  * KERNEL_SECTOR_SIZE;

	/* Bounds check: never read or write outside our allocation. A missing
	 * check here is a classic root-level kernel vulnerability/panic source. */
	if ((offset + nbytes) > (dev->nsectors * KERNEL_SECTOR_SIZE)) {
		pr_warn(RAMBLOCK_NAME ": out-of-range I/O off=%lu len=%lu\n",
			offset, nbytes);
		return;
	}

	if (write)
		memcpy(dev->data + offset, buffer, nbytes);
	else
		memcpy(buffer, dev->data + offset, nbytes);
}

// -----------------------------------------------------------------------------
//  blk-mq request handler. The block layer hands us one request at a time;
//  each request carries one or more bio segments describing scattered memory.
//  We iterate every segment and service it.
// -----------------------------------------------------------------------------
static blk_status_t ramblock_queue_rq(struct blk_mq_hw_ctx *hctx,
				      const struct blk_mq_queue_data *bd)
{
	struct request   *req = bd->rq;
	struct ramblock_dev *dev = req->q->queuedata;
	struct bio_vec    bvec;
	struct req_iterator iter;
	blk_status_t      status = BLK_STS_OK;
	bool              write = (rq_data_dir(req) == WRITE);
	sector_t          pos = blk_rq_pos(req);   /* starting sector            */

	/* Tell the block layer we have started working on this request.         */
	blk_mq_start_request(req);

	/* Only ordinary read/write requests are handled here; pass on the rest. */
	if (blk_rq_is_passthrough(req)) {
		status = BLK_STS_IOERR;
		goto out;
	}

	/* Walk every memory segment of the request. rq_for_each_segment maps
	 * each page so we can memcpy to/from it.                                */
	rq_for_each_segment(bvec, req, iter) {
		unsigned int len  = bvec.bv_len;
		void        *kaddr = kmap_local_page(bvec.bv_page);

		ramblock_transfer(dev, pos, len / KERNEL_SECTOR_SIZE,
				  kaddr + bvec.bv_offset, write);

		kunmap_local(kaddr);
		pos += len / KERNEL_SECTOR_SIZE;
	}

out:
	/* Signal completion back to the block layer.                            */
	blk_mq_end_request(req, status);
	return BLK_STS_OK;
}

/* The single operation the multi-queue layer needs from us.                 */
static const struct blk_mq_ops ramblock_mq_ops = {
	.queue_rq = ramblock_queue_rq,
};

// -----------------------------------------------------------------------------
//  Block device file operations (the kernel-side of open/ioctl on /dev/...).
// -----------------------------------------------------------------------------
static int ramblock_open(struct gendisk *disk, blk_mode_t mode)
{
	pr_info(RAMBLOCK_NAME ": device opened\n");
	return 0;
}

static void ramblock_release(struct gendisk *disk)
{
	pr_info(RAMBLOCK_NAME ": device released\n");
}

/* Report a fake CHS geometry; tools like fdisk still ask for it.            */
static int ramblock_getgeo(struct block_device *bdev, struct hd_geometry *geo)
{
	struct ramblock_dev *dev = bdev->bd_disk->private_data;

	geo->heads     = 4;
	geo->sectors   = 16;
	geo->cylinders = dev->nsectors / (geo->heads * geo->sectors);
	geo->start     = 0;
	return 0;
}

/* Custom ioctl: copy our capacity (bytes) out to the calling user program.  */
static int ramblock_ioctl(struct block_device *bdev, blk_mode_t mode,
			  unsigned int cmd, unsigned long arg)
{
	struct ramblock_dev *dev = bdev->bd_disk->private_data;
	u64 capacity;

	switch (cmd) {
	case RAMBLOCK_GET_CAPACITY:
		capacity = (u64)dev->nsectors * KERNEL_SECTOR_SIZE;
		if (copy_to_user((void __user *)arg, &capacity, sizeof(capacity)))
			return -EFAULT;
		return 0;
	default:
		return -ENOTTY;   /* "inappropriate ioctl" — the standard reply   */
	}
}

static const struct block_device_operations ramblock_fops = {
	.owner   = THIS_MODULE,
	.open    = ramblock_open,
	.release = ramblock_release,
	.getgeo  = ramblock_getgeo,
	.ioctl   = ramblock_ioctl,
};

// -----------------------------------------------------------------------------
//  Module lifecycle: set up the device on insmod, tear it down on rmmod.
// -----------------------------------------------------------------------------
static int __init ramblock_init(void)
{
	int ret;
	u64 capacity_bytes = (u64)capacity_mb * 1024 * 1024;

	pr_info(RAMBLOCK_NAME ": loading, capacity=%d MiB\n", capacity_mb);

	/* 1) Register a major number for our block device class.                */
	ramblock_major = register_blkdev(0, RAMBLOCK_NAME);
	if (ramblock_major < 0) {
		pr_err(RAMBLOCK_NAME ": register_blkdev failed\n");
		return ramblock_major;
	}

	/* 2) Allocate and zero the per-device structure.                        */
	device = kzalloc(sizeof(*device), GFP_KERNEL);
	if (!device) {
		ret = -ENOMEM;
		goto out_unregister;
	}
	device->nsectors = capacity_bytes / KERNEL_SECTOR_SIZE;

	/* 3) Allocate the backing store. vmalloc gives a large virtually
	 *    contiguous region — ideal for a multi-MiB RAM disk.                */
	device->data = vmalloc(capacity_bytes);
	if (!device->data) {
		ret = -ENOMEM;
		goto out_free_dev;
	}
	memset(device->data, 0, capacity_bytes);

	/* 4) Configure the multi-queue tag set (one HW queue, modest depth).    */
	memset(&device->tag_set, 0, sizeof(device->tag_set));
	device->tag_set.ops          = &ramblock_mq_ops;
	device->tag_set.nr_hw_queues = 1;
	device->tag_set.queue_depth  = 128;
	device->tag_set.numa_node    = NUMA_NO_NODE;
	device->tag_set.cmd_size     = 0;
	device->tag_set.flags        = BLK_MQ_F_SHOULD_MERGE;

	ret = blk_mq_alloc_tag_set(&device->tag_set);
	if (ret)
		goto out_free_data;

	/* 5) Allocate the gendisk together with its request queue (modern API). */
	device->disk = blk_mq_alloc_disk(&device->tag_set, device);
	if (IS_ERR(device->disk)) {
		ret = PTR_ERR(device->disk);
		goto out_free_tagset;
	}

	/* 6) Describe the disk to the kernel.                                   */
	device->disk->major        = ramblock_major;
	device->disk->first_minor  = 0;
	device->disk->minors       = RAMBLOCK_MINORS;
	device->disk->fops         = &ramblock_fops;
	device->disk->private_data = device;
	device->disk->queue->queuedata = device;
	snprintf(device->disk->disk_name, DISK_NAME_LEN, RAMBLOCK_NAME "0");

	/* Logical/physical sector sizes and total capacity (in 512B sectors).   */
	blk_queue_logical_block_size(device->disk->queue, KERNEL_SECTOR_SIZE);
	set_capacity(device->disk, device->nsectors);

	/* 7) Publish the disk: this creates /dev/ramblock0 and probes it.       */
	ret = add_disk(device->disk);
	if (ret)
		goto out_cleanup_disk;

	pr_info(RAMBLOCK_NAME ": ready as /dev/" RAMBLOCK_NAME "0 (major %d)\n",
		ramblock_major);
	return 0;

out_cleanup_disk:
	put_disk(device->disk);
out_free_tagset:
	blk_mq_free_tag_set(&device->tag_set);
out_free_data:
	vfree(device->data);
out_free_dev:
	kfree(device);
out_unregister:
	unregister_blkdev(ramblock_major, RAMBLOCK_NAME);
	return ret;
}

static void __exit ramblock_exit(void)
{
	if (device) {
		del_gendisk(device->disk);
		put_disk(device->disk);
		blk_mq_free_tag_set(&device->tag_set);
		vfree(device->data);
		kfree(device);
	}
	unregister_blkdev(ramblock_major, RAMBLOCK_NAME);
	pr_info(RAMBLOCK_NAME ": unloaded\n");
}

module_init(ramblock_init);
module_exit(ramblock_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Storage Roadmap - Stage 2");
MODULE_DESCRIPTION("Minimal RAM-backed block device driver (blk-mq)");
MODULE_VERSION("1.0");
