/*
 * disk.c - Virtual disk layer.
 *
 * Every access to storage in the project goes through this file, and every
 * function here is a thin wrapper around one Linux system call. With the -v
 * flag each call is printed, so the demo shows exactly which system calls
 * the RAID logic triggers.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "raid.h"

int g_verbose = 0;

void sys_trace(const char *fmt, ...)
{
    if (!g_verbose) return;
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "    [syscall] ");
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
}

void disk_path(int idx, char *out, size_t n)
{
    snprintf(out, n, "%s/disk%d.img", ARRAY_DIR, idx);
}

int disk_mkdir(void)
{
    int rc = mkdir(ARRAY_DIR, 0755);
    sys_trace("mkdir(\"%s\") = %d", ARRAY_DIR, rc);
    if (rc < 0 && errno != EEXIST) { perror("mkdir"); return -1; }
    return 0;
}

/* Create an empty, zero-filled disk image of `size` bytes */
int disk_create(int idx, long size)
{
    char p[256];
    disk_path(idx, p, sizeof p);
    int fd = open(p, O_RDWR | O_CREAT | O_TRUNC, 0644);
    sys_trace("open(\"%s\", O_RDWR|O_CREAT|O_TRUNC) = %d", p, fd);
    if (fd < 0) { perror("open"); return -1; }
    int rc = ftruncate(fd, size);
    sys_trace("ftruncate(fd=%d, %ld) = %d", fd, size, rc);
    if (rc < 0) { perror("ftruncate"); close(fd); return -1; }
    fsync(fd);
    sys_trace("fsync(fd=%d)", fd);
    close(fd);
    sys_trace("close(fd=%d)", fd);
    return 0;
}

int disk_open(int idx)
{
    char p[256];
    disk_path(idx, p, sizeof p);
    int fd = open(p, O_RDWR);
    sys_trace("open(\"%s\", O_RDWR) = %d", p, fd);
    return fd;                       /* -1 means the disk is missing */
}

int disk_close(int fd, int idx)
{
    int rc = close(fd);
    sys_trace("close(fd=%d disk%d) = %d", fd, idx, rc);
    return rc;
}

/* Read exactly n bytes at offset off (pread does not move the file offset) */
int disk_read(int fd, int idx, long off, void *buf, size_t n)
{
    ssize_t got = pread(fd, buf, n, off);
    sys_trace("pread(fd=%d disk%d, off=%ld, n=%zu) = %zd", fd, idx, off, n, got);
    if (got != (ssize_t)n) {
        fprintf(stderr, "error: short read on disk%d\n", idx);
        return -1;
    }
    return 0;
}

int disk_write(int fd, int idx, long off, const void *buf, size_t n)
{
    ssize_t put = pwrite(fd, buf, n, off);
    sys_trace("pwrite(fd=%d disk%d, off=%ld, n=%zu) = %zd", fd, idx, off, n, put);
    if (put != (ssize_t)n) {
        fprintf(stderr, "error: short write on disk%d\n", idx);
        return -1;
    }
    return 0;
}

int disk_sync(int fd, int idx)
{
    int rc = fsync(fd);
    sys_trace("fsync(fd=%d disk%d) = %d", fd, idx, rc);
    return rc;
}

long disk_size(int fd, int idx)
{
    struct stat st;
    int rc = fstat(fd, &st);
    sys_trace("fstat(fd=%d disk%d) = %d", fd, idx, rc);
    return rc < 0 ? -1 : (long)st.st_size;
}

/* Simulate a dead drive: the image file disappears */
int disk_remove(int idx)
{
    char p[256];
    disk_path(idx, p, sizeof p);
    int rc = unlink(p);
    sys_trace("unlink(\"%s\") = %d", p, rc);
    return rc;
}

/* ---------------- metadata (raid_disks/raid.meta) ------------------------ */

int meta_save(const raid_t *r)
{
    char text[256];
    int len = snprintf(text, sizeof text,
        "ndisks=%d\nblock_size=%d\nblocks_per_disk=%d\nfailed=%d\nfile_size=%ld\n",
        r->ndisks, r->block_size, r->blocks_per_disk, r->failed, r->file_size);
    int fd = open(META_FILE ".tmp", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    sys_trace("open(\"%s.tmp\", O_WRONLY|O_CREAT|O_TRUNC) = %d", META_FILE, fd);
    if (fd < 0) { perror("open meta"); return -1; }
    ssize_t w = write(fd, text, len);
    sys_trace("write(fd=%d, meta, %d) = %zd", fd, len, w);
    fsync(fd);
    sys_trace("fsync(fd=%d)", fd);
    close(fd);
    sys_trace("close(fd=%d)", fd);
    /* rename() is atomic: the metadata is never half-written */
    int rc = rename(META_FILE ".tmp", META_FILE);
    sys_trace("rename(\"%s.tmp\", \"%s\") = %d", META_FILE, META_FILE, rc);
    return (w == len && rc == 0) ? 0 : -1;
}

int meta_load(raid_t *r)
{
    char text[512];
    int fd = open(META_FILE, O_RDONLY);
    sys_trace("open(\"%s\", O_RDONLY) = %d", META_FILE, fd);
    if (fd < 0) {
        fprintf(stderr, "error: no array found. Run: ./raid create <ndisks>\n");
        return -1;
    }
    ssize_t n = read(fd, text, sizeof text - 1);
    sys_trace("read(fd=%d, meta) = %zd", fd, n);
    close(fd);
    sys_trace("close(fd=%d)", fd);
    if (n <= 0) return -1;
    text[n] = '\0';
    if (sscanf(text, "ndisks=%d\nblock_size=%d\nblocks_per_disk=%d\nfailed=%d\nfile_size=%ld",
               &r->ndisks, &r->block_size, &r->blocks_per_disk,
               &r->failed, &r->file_size) != 5) {
        fprintf(stderr, "error: corrupt metadata file\n");
        return -1;
    }
    return 0;
}

/* Exclusive lock so two ./raid processes never modify the array at once */
int meta_lock(void)
{
    /* a separate lock file, because meta_save() replaces raid.meta */
    int fd = open(ARRAY_DIR "/raid.lock", O_RDONLY | O_CREAT, 0644);
    sys_trace("open(\"%s/raid.lock\", O_RDONLY|O_CREAT) = %d", ARRAY_DIR, fd);
    if (fd < 0) return -1;
    int rc = flock(fd, LOCK_EX);
    sys_trace("flock(fd=%d, LOCK_EX) = %d", fd, rc);
    return fd;
}

/* ---------------- whole-file helpers for put / get ----------------------- */

long file_load(const char *path, uint8_t **buf)
{
    int fd = open(path, O_RDONLY);
    sys_trace("open(\"%s\", O_RDONLY) = %d", path, fd);
    if (fd < 0) { perror(path); return -1; }
    struct stat st;
    fstat(fd, &st);
    sys_trace("fstat(fd=%d) size=%ld", fd, (long)st.st_size);
    *buf = malloc(st.st_size ? st.st_size : 1);
    long total = 0;
    while (total < st.st_size) {
        ssize_t n = read(fd, *buf + total, st.st_size - total);
        sys_trace("read(fd=%d, %ld) = %zd", fd, (long)(st.st_size - total), n);
        if (n <= 0) break;
        total += n;
    }
    close(fd);
    sys_trace("close(fd=%d)", fd);
    return total;
}

int file_store(const char *path, const uint8_t *buf, long n)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    sys_trace("open(\"%s\", O_WRONLY|O_CREAT|O_TRUNC) = %d", path, fd);
    if (fd < 0) { perror(path); return -1; }
    long total = 0;
    while (total < n) {
        ssize_t w = write(fd, buf + total, n - total);
        sys_trace("write(fd=%d, %ld) = %zd", fd, n - total, w);
        if (w <= 0) break;
        total += w;
    }
    close(fd);
    sys_trace("close(fd=%d)", fd);
    return total == n ? 0 : -1;
}
