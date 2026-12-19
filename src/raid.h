/*
 * raid.h - Software RAID-5 storage system (CS311 Operating Systems Project)
 *
 * The array is a set of N "virtual disks". Each virtual disk is an ordinary
 * file (raid_disks/diskK.img) that is accessed ONLY through Linux system
 * calls (open, pread, pwrite, fsync, ftruncate, fstat, unlink, flock ...).
 * Data is striped across the disks block by block, and every stripe has one
 * XOR parity block whose position rotates from stripe to stripe (RAID-5).
 */
#ifndef RAID_H
#define RAID_H

#include <stddef.h>
#include <stdint.h>

#define MIN_DISKS               3
#define MAX_DISKS               8
#define DEFAULT_BLOCK_SIZE      64      /* bytes per block (small for demos)  */
#define DEFAULT_BLOCKS_PER_DISK 32      /* = number of stripes in the array  */
#define MAX_BLOCK_SIZE          4096
#define ARRAY_DIR               "raid_disks"
#define META_FILE               ARRAY_DIR "/raid.meta"

extern int g_verbose;                   /* -v flag: print every system call  */

/* In-memory view of the array, loaded from raid.meta */
typedef struct {
    int  ndisks;            /* number of virtual disks (3..8)              */
    int  block_size;        /* bytes per block                            */
    int  blocks_per_disk;   /* blocks on each disk = number of stripes    */
    int  failed;            /* index of failed disk, -1 if array healthy  */
    long file_size;         /* bytes stored by "put" (0 if none)          */
    int  fds[MAX_DISKS];    /* open file descriptors, -1 if disk missing  */
    int  lock_fd;           /* fd holding the flock() on the metadata     */
} raid_t;

/* Where a logical block lives */
typedef struct {
    int stripe;             /* stripe (row) number                        */
    int disk;               /* disk holding the data block                */
    int parity_disk;        /* disk holding this stripe's parity          */
    long offset;            /* byte offset inside each disk image         */
} map_t;

/* ---------------- disk.c : the ONLY layer that makes system calls -------- */
void sys_trace(const char *fmt, ...);
void disk_path(int idx, char *out, size_t n);
int  disk_mkdir(void);
int  disk_create(int idx, long size);
int  disk_open(int idx);
int  disk_close(int fd, int idx);
int  disk_read(int fd, int idx, long off, void *buf, size_t n);
int  disk_write(int fd, int idx, long off, const void *buf, size_t n);
int  disk_sync(int fd, int idx);
long disk_size(int fd, int idx);
int  disk_remove(int idx);
int  meta_save(const raid_t *r);
int  meta_load(raid_t *r);
int  meta_lock(void);
long file_load(const char *path, uint8_t **buf);
int  file_store(const char *path, const uint8_t *buf, long n);

/* ---------------- raid.c : RAID-5 logic ---------------------------------- */
map_t raid_map(const raid_t *r, int lblock);
int   raid_capacity(const raid_t *r);           /* logical blocks          */
int   raid_create(int ndisks, int block_size, int blocks_per_disk);
int   raid_open(raid_t *r);
void  raid_close(raid_t *r);
int   raid_read(raid_t *r, int lblock, uint8_t *out);   /* 1 = rebuilt via parity */
int   raid_write(raid_t *r, int lblock, const uint8_t *data);
int   raid_fail(raid_t *r, int disk);
int   raid_rebuild(raid_t *r, int disk);
int   raid_scrub(raid_t *r, int repair, int *mismatches);  /* unique function */
int   raid_corrupt(raid_t *r, int disk, int stripe);

#endif
