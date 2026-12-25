// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

enum { diagMiB = 1024 * 1024, diagBlocks = 64 };

static inline double diagElapsed(struct timespec start, struct timespec end) {
    return (end.tv_sec - start.tv_sec) + (end.tv_nsec - start.tv_nsec) / 1e9;
}

static inline int diagWriteAll(int fd, const uint8_t *buf, size_t len) {
    size_t done = 0;
    while (done < len) {
        ssize_t n = write(fd, buf + done, len - done);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        done += (size_t)n;
    }
    return 0;
}

static inline int diagReadAll(int fd, uint8_t *buf, size_t len) {
    size_t done = 0;
    while (done < len) {
        ssize_t n = read(fd, buf + done, len - done);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        done += (size_t)n;
    }
    return 0;
}

// The panel and "all tests" can run concurrently. Each call owns a private,
// unlinked file, even if the test is interrupted before the read pass.
static inline const char *diagBenchmark(char *pattern, double *writeSec, double *readSec) {
    int fd = mkstemp(pattern);
    if (fd < 0) return "无法创建临时文件";
    const char *error = NULL;
    uint8_t *block = NULL;
    struct timespec start, written, end;
    if (unlink(pattern) < 0) { error = "无法移除临时文件"; goto done; }
    if (fcntl(fd, F_NOCACHE, 1) < 0) { error = "无法关闭文件缓存"; goto done; }
    block = malloc(diagMiB);
    if (!block) { error = "内存不足"; goto done; }
    for (size_t i = 0; i < diagMiB; ++i) block[i] = (uint8_t)(i * 31u + 7u);
    if (clock_gettime(CLOCK_MONOTONIC, &start)) { error = "计时失败"; goto done; }
    for (int i = 0; i < diagBlocks; ++i) {
        if (diagWriteAll(fd, block, diagMiB) != 0) { error = "写入失败"; goto done; }
    }
    if (fsync(fd)) { error = "同步写入失败"; goto done; }
    if (lseek(fd, 0, SEEK_SET) != 0) { error = "定位文件失败"; goto done; }
    if (clock_gettime(CLOCK_MONOTONIC, &written)) { error = "计时失败"; goto done; }
    for (int i = 0; i < diagBlocks; ++i) {
        if (diagReadAll(fd, block, diagMiB) != 0) { error = "读取失败"; goto done; }
    }
    if (clock_gettime(CLOCK_MONOTONIC, &end)) { error = "计时失败"; goto done; }
    *writeSec = diagElapsed(start, written);
    *readSec = diagElapsed(written, end);
    if (*writeSec <= 0 || *readSec <= 0) error = "计时无效";
done:
    free(block);
    if (close(fd) < 0 && !error) error = "关闭测试文件失败";
    return error;
}
