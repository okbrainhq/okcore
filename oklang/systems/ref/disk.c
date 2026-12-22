#define _POSIX_C_SOURCE 200809L
#define _FILE_OFFSET_BITS 64

#include <errno.h>
#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <unistd.h>

static int64_t read_at_once(int fd, uint8_t *buf, int64_t offset, int64_t count) {
    if (offset < 0 || count < 0 || (uint64_t)count > (uint64_t)SSIZE_MAX) {
        return -1;
    }
    if ((int64_t)(off_t)offset != offset) {
        return -1;
    }
    ssize_t n;
    do {
        n = pread(fd, buf, (size_t)count, (off_t)offset);
    } while (n < 0 && errno == EINTR);
    return n < 0 ? -1 : (int64_t)n;
}

static int64_t write_at_once(int fd, const uint8_t *buf, int64_t offset, int64_t count) {
    if (offset < 0 || count < 0 || (uint64_t)count > (uint64_t)SSIZE_MAX) {
        return -1;
    }
    if ((int64_t)(off_t)offset != offset) {
        return -1;
    }
    ssize_t n;
    do {
        n = pwrite(fd, buf, (size_t)count, (off_t)offset);
    } while (n < 0 && errno == EINTR);
    return n < 0 ? -1 : (int64_t)n;
}

static int sync_fd(int fd) {
    int rc;
    do {
        rc = fsync(fd);
    } while (rc < 0 && errno == EINTR);
    return rc < 0 ? -1 : 0;
}

int c_fn_copy(int input, int output,
              uint8_t *scratch, int64_t scratch_len,
              int64_t start, int64_t count,
              int64_t *out) {
    if (!out || scratch_len < 0) {
        return 1;
    }
    if (start < 0 || count < 0 || scratch_len == 0 || count > INT64_MAX - start) {
        *out = -1;
        return 0;
    }
    if (!scratch) {
        return 1;
    }

    int64_t copied = 0;
    while (copied < count) {
        int64_t remaining = count - copied;
        int64_t want = remaining < scratch_len ? remaining : scratch_len;

        int64_t nread = read_at_once(input, scratch, start + copied, want);
        if (nread != want) {
            *out = -2;
            return 0;
        }

        int64_t nwritten = write_at_once(output, scratch, copied, want);
        if (nwritten != want) {
            *out = -2;
            return 0;
        }

        copied += want;
    }

    if (sync_fd(output) != 0) {
        *out = -3;
        return 0;
    }

    *out = count;
    return 0;
}
