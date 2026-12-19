/*
 * raid.c - RAID-5 logic: address mapping, parity, degraded read/write,
 *          rebuild, and the parity scrub (our unique function).
 *
 * Layout: left-asymmetric RAID-5. For an array of N disks, each stripe holds
 * N-1 data blocks and 1 parity block. The parity block of stripe s sits on
 * disk  P(s) = (N-1) - (s mod N), so it moves one disk to the left per stripe.
 * Data blocks fill the remaining disks from left to right.
 *
 *            disk0  disk1  disk2  disk3        (N = 4)
 *  stripe 0   D0     D1     D2     P
 *  stripe 1   D3     D4     P      D5
 *  stripe 2   D6     P      D7     D8
 *  stripe 3   P      D9     D10    D11
 *
 * Parity rule: P = D0 xor D1 xor ... xor D(N-2). Because x xor x = 0, any ONE
 * missing block of a stripe equals the XOR of all the other blocks.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "raid.h"

static void xor_into(uint8_t *dst, const uint8_t *src, int n)
{
    for (int i = 0; i < n; i++) dst[i] ^= src[i];
}

int raid_capacity(const raid_t *r)
{
    return (r->ndisks - 1) * r->blocks_per_disk;
}

/* Logical block number -> (stripe, data disk, parity disk, byte offset) */
map_t raid_map(const raid_t *r, int lblock)
{
    map_t m;
    int data_per_stripe = r->ndisks - 1;
    int d = lblock % data_per_stripe;         /* position among data blocks */
    m.stripe      = lblock / data_per_stripe;
    m.parity_disk = (r->ndisks - 1) - (m.stripe % r->ndisks);
    m.disk        = (d < m.parity_disk) ? d : d + 1;  /* skip parity disk  */
    m.offset      = (long)m.stripe * r->block_size;
    return m;
}

/* Read one physical block (disk, stripe) */
static int read_block(raid_t *r, int disk, int stripe, uint8_t *buf)
{
    return disk_read(r->fds[disk], disk, (long)stripe * r->block_size,
                     buf, r->block_size);
}

static int write_block(raid_t *r, int disk, int stripe, const uint8_t *buf)
{
    return disk_write(r->fds[disk], disk, (long)stripe * r->block_size,
                      buf, r->block_size);
}

/* XOR of every block in `stripe` except the one on disk `skip`.
 * This is how a missing block (data or parity) is reconstructed. */
static int xor_others(raid_t *r, int stripe, int skip, uint8_t *out)
{
    uint8_t *tmp = malloc(r->block_size);
    memset(out, 0, r->block_size);
    for (int i = 0; i < r->ndisks; i++) {
        if (i == skip) continue;
        if (read_block(r, i, stripe, tmp) < 0) { free(tmp); return -1; }
        xor_into(out, tmp, r->block_size);
    }
    free(tmp);
    return 0;
}

/* ------------------------------------------------------------------------- */

int raid_create(int ndisks, int block_size, int blocks_per_disk)
{
    if (ndisks < MIN_DISKS || ndisks > MAX_DISKS) {
        fprintf(stderr, "error: RAID-5 needs %d to %d disks\n", MIN_DISKS, MAX_DISKS);
        return -1;
    }
    if (block_size < 16 || block_size > MAX_BLOCK_SIZE || blocks_per_disk < 1) {
        fprintf(stderr, "error: bad block size or disk size\n");
        return -1;
    }
    if (disk_mkdir() < 0) return -1;
    for (int i = 0; i < ndisks; i++)
        if (disk_create(i, (long)block_size * blocks_per_disk) < 0) return -1;
    for (int i = ndisks; i < MAX_DISKS; i++) disk_remove(i);  /* old leftovers */

    raid_t r = { .ndisks = ndisks, .block_size = block_size,
                 .blocks_per_disk = blocks_per_disk, .failed = -1, .file_size = 0 };
    /* all-zero disks already have correct parity (0 xor 0 = 0) */
    return meta_save(&r);
}

/* Load metadata, take the lock, open every disk that is present */
int raid_open(raid_t *r)
{
    memset(r, 0, sizeof *r);
    r->lock_fd = -1;
    for (int i = 0; i < MAX_DISKS; i++) r->fds[i] = -1;
    if (meta_load(r) < 0) return -1;
    r->lock_fd = meta_lock();

    long want = (long)r->block_size * r->blocks_per_disk;
    for (int i = 0; i < r->ndisks; i++) {
        if (i == r->failed) continue;
        r->fds[i] = disk_open(i);
        if (r->fds[i] < 0 || disk_size(r->fds[i], i) != want) {
            /* a disk vanished without "fail": treat it as failed */
            if (r->failed >= 0 && r->failed != i) {
                fprintf(stderr, "error: disk%d and disk%d are both unavailable; "
                                "RAID-5 survives only one failure\n", r->failed, i);
                return -1;
            }
            fprintf(stderr, "warning: disk%d missing or wrong size, marking it failed\n", i);
            if (r->fds[i] >= 0) disk_close(r->fds[i], i);
            r->fds[i] = -1;
            r->failed = i;
            meta_save(r);
        }
    }
    return 0;
}

void raid_close(raid_t *r)
{
    for (int i = 0; i < r->ndisks; i++)
        if (r->fds[i] >= 0) { disk_close(r->fds[i], i); r->fds[i] = -1; }
    if (r->lock_fd >= 0) { close(r->lock_fd); r->lock_fd = -1; }
}

/* Returns 0 on a normal read, 1 if the block was rebuilt from parity, -1 on error */
int raid_read(raid_t *r, int lblock, uint8_t *out)
{
    if (lblock < 0 || lblock >= raid_capacity(r)) {
        fprintf(stderr, "error: block %d out of range (0..%d)\n", lblock, raid_capacity(r) - 1);
        return -1;
    }
    map_t m = raid_map(r, lblock);
    if (m.disk != r->failed)
        return read_block(r, m.disk, m.stripe, out);      /* normal path   */
    if (xor_others(r, m.stripe, m.disk, out) < 0)          /* degraded path */
        return -1;
    return 1;
}

int raid_write(raid_t *r, int lblock, const uint8_t *data)
{
    if (lblock < 0 || lblock >= raid_capacity(r)) {
        fprintf(stderr, "error: block %d out of range (0..%d)\n", lblock, raid_capacity(r) - 1);
        return -1;
    }
    map_t m = raid_map(r, lblock);
    int bs = r->block_size, rc = 0;
    uint8_t *old_d = malloc(bs), *par = malloc(bs);

    if (m.disk == r->failed) {
        /* Degraded: the data disk is dead. Compute parity from the other data
         * blocks plus the new data, and store only the parity. A later read
         * (or rebuild) recovers the new data from it. */
        memcpy(par, data, bs);
        for (int i = 0; i < r->ndisks && rc == 0; i++) {
            if (i == m.disk || i == m.parity_disk) continue;
            rc = read_block(r, i, m.stripe, old_d);
            xor_into(par, old_d, bs);
        }
        if (rc == 0) rc = write_block(r, m.parity_disk, m.stripe, par);
        if (rc == 0) rc = disk_sync(r->fds[m.parity_disk], m.parity_disk);
    } else if (m.parity_disk == r->failed) {
        /* Degraded: parity disk is dead, just write the data */
        rc = write_block(r, m.disk, m.stripe, data);
        if (rc == 0) rc = disk_sync(r->fds[m.disk], m.disk);
    } else {
        /* Normal read-modify-write:  P_new = P_old xor D_old xor D_new */
        rc = read_block(r, m.disk, m.stripe, old_d);
        if (rc == 0) rc = read_block(r, m.parity_disk, m.stripe, par);
        if (rc == 0) {
            xor_into(par, old_d, bs);
            xor_into(par, data, bs);
            rc = write_block(r, m.disk, m.stripe, data);
        }
        if (rc == 0) rc = write_block(r, m.parity_disk, m.stripe, par);
        if (rc == 0) rc = disk_sync(r->fds[m.disk], m.disk);
        if (rc == 0) rc = disk_sync(r->fds[m.parity_disk], m.parity_disk);
    }
    free(old_d);
    free(par);
    return rc;
}

/* Simulate a drive failure: close it and delete its image file */
int raid_fail(raid_t *r, int disk)
{
    if (disk < 0 || disk >= r->ndisks) { fprintf(stderr, "error: no disk%d\n", disk); return -1; }
    if (r->failed == disk) { fprintf(stderr, "disk%d has already failed\n", disk); return -1; }
    if (r->failed >= 0) {
        fprintf(stderr, "error: disk%d has already failed. Failing a second disk would "
                        "lose data (RAID-5 survives one failure). Rebuild first.\n", r->failed);
        return -1;
    }
    disk_close(r->fds[disk], disk);
    r->fds[disk] = -1;
    disk_remove(disk);
    r->failed = disk;
    return meta_save(r);
}

/* Replace the failed disk with a blank one and recompute every block on it */
int raid_rebuild(raid_t *r, int disk)
{
    if (r->failed < 0) { fprintf(stderr, "array is healthy, nothing to rebuild\n"); return -1; }
    if (disk != r->failed) {
        fprintf(stderr, "error: the failed disk is disk%d, not disk%d\n", r->failed, disk);
        return -1;
    }
    if (disk_create(disk, (long)r->block_size * r->blocks_per_disk) < 0) return -1;
    r->fds[disk] = disk_open(disk);
    if (r->fds[disk] < 0) return -1;

    uint8_t *buf = malloc(r->block_size);
    for (int s = 0; s < r->blocks_per_disk; s++) {
        if (xor_others(r, s, disk, buf) < 0 || write_block(r, disk, s, buf) < 0) {
            free(buf);
            return -1;
        }
        if (isatty(STDOUT_FILENO) || s + 1 == r->blocks_per_disk) {
            printf("\r  rebuilding disk%d: stripe %d/%d", disk, s + 1, r->blocks_per_disk);
            fflush(stdout);
        }
    }
    printf("\n");
    free(buf);
    disk_sync(r->fds[disk], disk);
    r->failed = -1;
    return meta_save(r);
}

/*
 * UNIQUE FUNCTION - parity scrub with live progress bar.
 * Reads every stripe, XORs all N blocks together and checks the result is
 * zero (which is true exactly when the parity matches the data). Reports each
 * bad stripe. With repair=1 it recomputes and rewrites the parity block.
 * Returns 0 if clean (or repaired), 1 if mismatches were found and left, -1 on error.
 */
int raid_scrub(raid_t *r, int repair, int *mismatches)
{
    if (r->failed >= 0) {
        fprintf(stderr, "error: disk%d has failed; rebuild before scrubbing "
                        "(a degraded array has no redundancy to check)\n", r->failed);
        return -1;
    }
    int bs = r->block_size, bad = 0, width = 30;
    uint8_t *acc = malloc(bs), *tmp = malloc(bs);
    int tty = isatty(STDOUT_FILENO);

    for (int s = 0; s < r->blocks_per_disk; s++) {
        memset(acc, 0, bs);
        for (int i = 0; i < r->ndisks; i++) {
            if (read_block(r, i, s, tmp) < 0) { free(acc); free(tmp); return -1; }
            xor_into(acc, tmp, bs);
        }
        int ok = 1;
        for (int k = 0; k < bs; k++) if (acc[k]) { ok = 0; break; }

        if (!ok) {
            bad++;
            int pd = (r->ndisks - 1) - (s % r->ndisks);
            printf("%s  stripe %-4d PARITY MISMATCH (parity on disk%d)", tty ? "\r" : "", s, pd);
            if (repair) {
                /* new parity = XOR of the data blocks only */
                if (xor_others(r, s, pd, tmp) < 0 || write_block(r, pd, s, tmp) < 0) {
                    free(acc); free(tmp); return -1;
                }
                disk_sync(r->fds[pd], pd);
                printf("  -> repaired");
            }
            printf("%*s\n", 10, "");
        }

        /* progress bar (redrawn in place on a terminal, printed once otherwise) */
        if (!tty && s + 1 < r->blocks_per_disk) continue;
        int done = (s + 1) * width / r->blocks_per_disk;
        printf("\r  scrub [");
        for (int k = 0; k < width; k++) putchar(k < done ? '#' : '.');
        printf("] %3d%%  stripe %d/%d  mismatches: %d",
               (s + 1) * 100 / r->blocks_per_disk, s + 1, r->blocks_per_disk, bad);
        fflush(stdout);
        if (tty) usleep(20000);          /* slow down so the bar is visible */
    }
    printf("\n");
    free(acc);
    free(tmp);
    *mismatches = bad;
    if (bad == 0) return 0;
    return repair ? 0 : 1;
}

/* Testing aid: flip the bytes of one physical block to fake silent corruption */
int raid_corrupt(raid_t *r, int disk, int stripe)
{
    if (disk < 0 || disk >= r->ndisks || disk == r->failed) {
        fprintf(stderr, "error: disk%d not available\n", disk); return -1;
    }
    if (stripe < 0 || stripe >= r->blocks_per_disk) {
        fprintf(stderr, "error: stripe %d out of range\n", stripe); return -1;
    }
    uint8_t *buf = malloc(r->block_size);
    int rc = read_block(r, disk, stripe, buf);
    if (rc == 0) {
        for (int k = 0; k < 8 && k < r->block_size; k++) buf[k] ^= 0xFF;
        rc = write_block(r, disk, stripe, buf);
    }
    free(buf);
    return rc;
}
