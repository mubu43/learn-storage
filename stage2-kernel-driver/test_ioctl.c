// SPDX-License-Identifier: GPL-2.0
// =============================================================================
//  test_ioctl.c  -  user-space program that talks to /dev/ramblock0
// -----------------------------------------------------------------------------
//  Demonstrates the user<->kernel boundary: it opens the block device, issues
//  the driver's custom RAMBLOCK_GET_CAPACITY ioctl, and also does a raw
//  block-aligned write/read round-trip to prove data persistence.
//
//  Build:  make test_ioctl     (or: cc -o test_ioctl test_ioctl.c)
//  Run:    sudo ./test_ioctl /dev/ramblock0
// =============================================================================
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/ioctl.h>

/* These two definitions MUST match ramblock.c exactly. */
#define RAMBLOCK_IOC_MAGIC    'R'
#define RAMBLOCK_GET_CAPACITY _IOR(RAMBLOCK_IOC_MAGIC, 0x01, uint64_t)

#define SECTOR 512

int main(int argc, char **argv)
{
	const char *path = (argc > 1) ? argv[1] : "/dev/ramblock0";

	int fd = open(path, O_RDWR);
	if (fd < 0) {
		perror("open");
		fprintf(stderr, "hint: load the module and run as root\n");
		return 1;
	}

	/* 1) Custom ioctl: ask the driver for the device capacity. */
	uint64_t capacity = 0;
	if (ioctl(fd, RAMBLOCK_GET_CAPACITY, &capacity) != 0) {
		perror("ioctl RAMBLOCK_GET_CAPACITY");
		close(fd);
		return 1;
	}
	printf("Device %s capacity: %llu bytes (%.1f MiB)\n", path,
	       (unsigned long long)capacity, capacity / (1024.0 * 1024.0));

	/* 2) Block-aligned write then read-back at byte offset 0. */
	char wbuf[SECTOR];
	char rbuf[SECTOR];
	memset(wbuf, 0, sizeof(wbuf));
	snprintf(wbuf, sizeof(wbuf), "Hello from user space via the block layer!");

	if (pwrite(fd, wbuf, SECTOR, 0) != SECTOR) {
		perror("pwrite");
		close(fd);
		return 1;
	}

	/* Drop page cache effects by syncing before reading back. */
	fsync(fd);

	if (pread(fd, rbuf, SECTOR, 0) != SECTOR) {
		perror("pread");
		close(fd);
		return 1;
	}

	printf("Read back: \"%s\"\n", rbuf);
	printf("Integrity: %s\n",
	       memcmp(wbuf, rbuf, SECTOR) == 0 ? "OK" : "MISMATCH");

	close(fd);
	return 0;
}
