/*
 * main.c - Command-line interface for the software RAID-5 array.
 *
 *   ./raid [-v] <command> [args]      (-v prints every system call)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "raid.h"

static void usage(void)
{
    printf(
"Software RAID-5 storage system (CS311 OS Project)\n\n"
"usage: ./raid [-v] <command> [args]\n\n"
"  create <ndisks> [block_size] [blocks_per_disk]  make a new array (3-8 disks)\n"
"  status                       array health and disk sizes\n"
"  layout [all]                 map of data (Dn) and parity (P) blocks per disk\n"
"  write <block> \"<text>\"       store text in one logical block\n"
"  read  <block> [--hex]        read one logical block\n"
"  put   <file>                 store a whole file from block 0\n"
"  get   <file>                 read the stored file back into <file>\n"
"  fail  <disk>                 simulate a disk failure (deletes its image)\n"
"  rebuild <disk>               rebuild the failed disk from parity\n"
"  scrub [--repair]             UNIQUE: verify all parity with a progress bar\n"
"  corrupt <disk> <stripe>      damage one block (to demo scrub)\n\n"
"  -v   verbose: print every system call (open, pread, pwrite, fsync ...)\n");
}

static int to_int(const char *s, int *out)
{
    char *end;
    long v = strtol(s, &end, 10);
    if (*s == '\0' || *end != '\0') {
        fprintf(stderr, "error: '%s' is not a number\n", s);
        return -1;
    }
    *out = (int)v;
    return 0;
}

static void cmd_status(raid_t *r)
{
    printf("RAID-5 array: %d disks, block size %d B, %d stripes\n",
           r->ndisks, r->block_size, r->blocks_per_disk);
    printf("capacity    : %d logical blocks (%d bytes usable, %d%% efficiency)\n",
           raid_capacity(r), raid_capacity(r) * r->block_size,
           (r->ndisks - 1) * 100 / r->ndisks);
    printf("state       : %s\n", r->failed < 0 ? "HEALTHY" : "DEGRADED");
    if (r->file_size) printf("stored file : %ld bytes\n", r->file_size);
    for (int i = 0; i < r->ndisks; i++) {
        if (r->fds[i] < 0)
            printf("  disk%d  FAILED  (image missing)\n", i);
        else
            printf("  disk%d  ok      %ld bytes\n", i, disk_size(r->fds[i], i));
    }
}

static void cmd_layout(raid_t *r, int all)
{
    int rows = all ? r->blocks_per_disk : (r->blocks_per_disk < 8 ? r->blocks_per_disk : 8);
    printf("stripe ");
    for (int i = 0; i < r->ndisks; i++)
        printf("  disk%d%s", i, i == r->failed ? "X" : " ");
    printf("\n");
    for (int s = 0; s < rows; s++) {
        printf("%5d  ", s);
        int pd = (r->ndisks - 1) - (s % r->ndisks);
        for (int i = 0; i < r->ndisks; i++) {
            char cell[16];
            if (i == pd) snprintf(cell, sizeof cell, "P");
            else         snprintf(cell, sizeof cell, "D%d",
                                  s * (r->ndisks - 1) + (i < pd ? i : i - 1));
            printf("  %-6s", cell);
        }
        printf("\n");
    }
    if (rows < r->blocks_per_disk)
        printf("  ... %d more stripes (use: layout all)\n", r->blocks_per_disk - rows);
    printf("P = parity on disk (N-1) - (stripe mod N)%s\n",
           r->failed >= 0 ? ",  X = failed disk" : "");
}

static int cmd_read(raid_t *r, int lb, int hex)
{
    uint8_t *buf = malloc(r->block_size);
    int rc = raid_read(r, lb, buf);
    if (rc < 0) { free(buf); return 1; }
    map_t m = raid_map(r, lb);
    printf("block %d (stripe %d, disk%d, parity on disk%d)%s\n", lb, m.stripe, m.disk,
           m.parity_disk, rc == 1 ? "  [disk failed: RECONSTRUCTED FROM PARITY]" : "");
    if (hex) {
        for (int i = 0; i < r->block_size; i++)
            printf("%02x%s", buf[i], (i % 16 == 15) ? "\n" : " ");
    } else {
        printf("\"");
        for (int i = 0; i < r->block_size && buf[i]; i++)
            putchar(buf[i] >= 32 && buf[i] < 127 ? buf[i] : '.');
        printf("\"\n");
    }
    free(buf);
    return 0;
}

static int cmd_write(raid_t *r, int lb, const char *text)
{
    uint8_t *buf = calloc(1, r->block_size);
    size_t n = strlen(text);
    if (n > (size_t)r->block_size) {
        printf("note: text truncated to %d bytes (block size)\n", r->block_size);
        n = r->block_size;
    }
    memcpy(buf, text, n);
    int rc = raid_write(r, lb, buf);
    if (rc == 0) {
        map_t m = raid_map(r, lb);
        printf("wrote block %d -> stripe %d, disk%d (parity updated on disk%d)%s\n",
               lb, m.stripe, m.disk, m.parity_disk,
               m.disk == r->failed ? "  [degraded: data kept in parity only]" : "");
    }
    free(buf);
    return rc == 0 ? 0 : 1;
}

static int cmd_put(raid_t *r, const char *path)
{
    uint8_t *data;
    long n = file_load(path, &data);
    if (n < 0) return 1;
    long cap = (long)raid_capacity(r) * r->block_size;
    if (n > cap) {
        fprintf(stderr, "error: file is %ld bytes, array holds %ld\n", n, cap);
        free(data);
        return 1;
    }
    int bs = r->block_size, blocks = (int)((n + bs - 1) / bs);
    uint8_t *buf = malloc(bs);
    for (int b = 0; b < blocks; b++) {
        memset(buf, 0, bs);
        long len = (n - (long)b * bs < bs) ? n - (long)b * bs : bs;
        memcpy(buf, data + (long)b * bs, len);
        if (raid_write(r, b, buf) < 0) { free(buf); free(data); return 1; }
    }
    r->file_size = n;
    meta_save(r);
    printf("stored %s: %ld bytes in %d blocks across %d disks\n", path, n, blocks, r->ndisks);
    free(buf);
    free(data);
    return 0;
}

static int cmd_get(raid_t *r, const char *path)
{
    if (r->file_size == 0) { fprintf(stderr, "error: no file stored (use put)\n"); return 1; }
    int bs = r->block_size, blocks = (int)((r->file_size + bs - 1) / bs), rebuilt = 0;
    uint8_t *data = malloc((long)blocks * bs);
    for (int b = 0; b < blocks; b++) {
        int rc = raid_read(r, b, data + (long)b * bs);
        if (rc < 0) { free(data); return 1; }
        rebuilt += rc;
    }
    int rc = file_store(path, data, r->file_size);
    if (rc == 0)
        printf("wrote %s: %ld bytes (%d of %d blocks reconstructed from parity)\n",
               path, r->file_size, rebuilt, blocks);
    free(data);
    return rc == 0 ? 0 : 1;
}

int main(int argc, char **argv)
{
    int a = 1;
    if (a < argc && strcmp(argv[a], "-v") == 0) { g_verbose = 1; a++; }
    if (a >= argc || !strcmp(argv[a], "help") || !strcmp(argv[a], "-h")) {
        usage();
        return a >= argc ? 1 : 0;
    }
    const char *cmd = argv[a++];
    int nargs = argc - a;

    if (!strcmp(cmd, "create")) {
        int n, bs = DEFAULT_BLOCK_SIZE, bpd = DEFAULT_BLOCKS_PER_DISK;
        if (nargs < 1 || to_int(argv[a], &n) < 0) { usage(); return 1; }
        if (nargs >= 2 && to_int(argv[a + 1], &bs) < 0) return 1;
        if (nargs >= 3 && to_int(argv[a + 2], &bpd) < 0) return 1;
        if (raid_create(n, bs, bpd) < 0) return 1;
        printf("created RAID-5 array: %d disks x %d blocks x %d bytes in %s/\n",
               n, bpd, bs, ARRAY_DIR);
        printf("usable capacity: %d blocks (%d bytes); one disk's worth is parity\n",
               (n - 1) * bpd, (n - 1) * bpd * bs);
        return 0;
    }

    raid_t r;
    if (raid_open(&r) < 0) return 1;
    int rc = 0, x, y, bad = 0;

    if (!strcmp(cmd, "status")) {
        cmd_status(&r);
    } else if (!strcmp(cmd, "layout")) {
        cmd_layout(&r, nargs >= 1 && !strcmp(argv[a], "all"));
    } else if (!strcmp(cmd, "write") && nargs == 2 && to_int(argv[a], &x) == 0) {
        rc = cmd_write(&r, x, argv[a + 1]);
    } else if (!strcmp(cmd, "read") && nargs >= 1 && to_int(argv[a], &x) == 0) {
        rc = cmd_read(&r, x, nargs >= 2 && !strcmp(argv[a + 1], "--hex"));
    } else if (!strcmp(cmd, "put") && nargs == 1) {
        rc = cmd_put(&r, argv[a]);
    } else if (!strcmp(cmd, "get") && nargs == 1) {
        rc = cmd_get(&r, argv[a]);
    } else if (!strcmp(cmd, "fail") && nargs == 1 && to_int(argv[a], &x) == 0) {
        rc = raid_fail(&r, x) < 0;
        if (!rc) printf("disk%d FAILED (image deleted). Array is DEGRADED but all data "
                        "is still readable.\n", x);
    } else if (!strcmp(cmd, "rebuild") && nargs == 1 && to_int(argv[a], &x) == 0) {
        rc = raid_rebuild(&r, x) < 0;
        if (!rc) printf("disk%d rebuilt from parity. Array is HEALTHY.\n", x);
    } else if (!strcmp(cmd, "scrub")) {
        int repair = nargs >= 1 && !strcmp(argv[a], "--repair");
        int s = raid_scrub(&r, repair, &bad);
        if (s < 0) rc = 1;
        else if (bad == 0) printf("scrub OK: all %d stripes have correct parity\n", r.blocks_per_disk);
        else if (repair) printf("scrub: %d bad stripe(s) found and repaired\n", bad);
        else { printf("scrub: %d bad stripe(s) found. Run: ./raid scrub --repair\n", bad); rc = 2; }
    } else if (!strcmp(cmd, "corrupt") && nargs == 2 &&
               to_int(argv[a], &x) == 0 && to_int(argv[a + 1], &y) == 0) {
        rc = raid_corrupt(&r, x, y) < 0;
        if (!rc) printf("corrupted disk%d stripe %d (8 bytes flipped)\n", x, y);
    } else {
        usage();
        rc = 1;
    }
    raid_close(&r);
    return rc;
}
