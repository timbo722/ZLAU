// The few file calls the Wii U's C library lacks or does differently.
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#pragma once
#include <stdint.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <unistd.h>

// Callers hold a lock (the services' own): seek, then read or write.
static inline long file_read_at(int fd, void *dst, size_t n, uint64_t at) {
    return lseek(fd, (off_t)at, SEEK_SET) < 0 ? -1 : (long)read(fd, dst, n);
}
static inline long file_write_at(int fd, const void *src, size_t n, uint64_t at) {
    struct stat st;
    static const char zeros[512];
    if (fstat(fd, &st) != 0) return -1;
    if ((uint64_t)st.st_size < at) {                                   // a gap reads as zeros
        if (lseek(fd, 0, SEEK_END) < 0) return -1;
        for (uint64_t k = (uint64_t)st.st_size; k < at;) {
            size_t m = at - k < sizeof zeros ? (size_t)(at - k) : sizeof zeros;
            if (write(fd, zeros, m) != (ssize_t)m) return -1;
            k += m;
        }
    }
    return lseek(fd, (off_t)at, SEEK_SET) < 0 ? -1 : (long)write(fd, src, n);
}
static inline int file_set_size(int fd, uint64_t size) {
    struct stat st;
    if (fstat(fd, &st) != 0) return -1;
    if ((uint64_t)st.st_size == size) return 0;
    if ((uint64_t)st.st_size < size) return file_write_at(fd, "", 0, size) == 0 ? 0 : -1;
    return ftruncate(fd, (off_t)size);
}
