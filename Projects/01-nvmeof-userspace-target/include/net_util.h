// =============================================================================
//  net_util.h  -  Tiny blocking-socket helpers shared by target & initiator
// -----------------------------------------------------------------------------
//  TCP is a *byte stream*, not a message stream: a single read() may return
//  fewer bytes than asked, and a single write() may accept fewer than offered.
//  These helpers loop until the whole buffer has moved, which is what every
//  PDU-framed protocol needs. Keeping them in one header avoids duplicating the
//  logic in both programs.
// =============================================================================
#ifndef NVMEOF_NET_UTIL_H
#define NVMEOF_NET_UTIL_H

#include <stddef.h>
#include <errno.h>
#include <unistd.h>

// Read exactly `len` bytes into `buf`. Returns 0 on success, -1 on error/EOF.
static inline int read_full(int fd, void *buf, size_t len) {
    unsigned char *p = (unsigned char *)buf;
    size_t done = 0;
    while (done < len) {
        ssize_t n = read(fd, p + done, len - done);
        if (n == 0) return -1;                       // peer closed the stream
        if (n < 0) { if (errno == EINTR) continue; return -1; }
        done += (size_t)n;
    }
    return 0;
}

// Write exactly `len` bytes from `buf`. Returns 0 on success, -1 on error.
static inline int write_full(int fd, const void *buf, size_t len) {
    const unsigned char *p = (const unsigned char *)buf;
    size_t done = 0;
    while (done < len) {
        ssize_t n = write(fd, p + done, len - done);
        if (n < 0) { if (errno == EINTR) continue; return -1; }
        done += (size_t)n;
    }
    return 0;
}

#endif  // NVMEOF_NET_UTIL_H
