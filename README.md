# OS_Project_RAID5: Software RAID-5 Storage System


A user-space RAID-5 array written in C. Each "disk" is a file (`raid_disks/diskN.img`).
The program reaches the files **only through Linux system calls**: `open`, `pread`,
`pwrite`, `fsync`, `ftruncate`, `fstat`, `unlink`, `rename`, `flock`, `mkdir`, `close`.
Data is striped block by block across the disks, with rotating XOR parity. The array
survives any single disk failure.

**Unique function:** `scrub` checks the parity of every stripe and shows a live progress
bar. It reports bad stripes, and `scrub --repair` fixes them.

## Build and run (Linux / Ubuntu VM)

```bash
make            # builds ./raid
make test       # automated tests on 3-, 4- and 5-disk arrays
make demo       # step-by-step demo for the viva (press Enter between steps)
make clean
```

## Commands

| Command | What it does |
|---|---|
| `./raid create <n> [block_size] [blocks_per_disk]` | New array of n disks (3 to 8). Defaults: 64-byte blocks, 32 per disk |
| `./raid status` | Health (HEALTHY or DEGRADED) and the size of each disk |
| `./raid layout [all]` | Map of the data blocks (Dn) and the parity (P) on each disk |
| `./raid write <block> "<text>"` | Write text to one logical block |
| `./raid read <block> [--hex]` | Read one logical block |
| `./raid put <file>` / `./raid get <file>` | Store a whole file, or read it back |
| `./raid fail <disk>` | Simulate a disk failure (the image file is deleted) |
| `./raid rebuild <disk>` | Rebuild the failed disk from parity |
| `./raid scrub [--repair]` | **Unique:** verify (and fix) all parity, with a progress bar |
| `./raid corrupt <disk> <stripe>` | Flip bytes in one block, to demo scrub |
| `./raid -v <command>` | Print every system call the command makes |

## Example session

```bash
./raid create 4
./raid write 5 "hello raid"
./raid fail 2               # disk2 is gone
./raid read 5               # still readable: rebuilt by XOR
./raid rebuild 2
./raid scrub                # all stripes OK
./raid corrupt 1 3
./raid scrub --repair
./raid -v read 5            # show the system calls
```

## Files

```
src/raid.h    shared structs and prototypes
src/disk.c    virtual-disk layer: the ONLY file that makes system calls
src/raid.c    RAID-5 logic: mapping, parity, degraded I/O, rebuild, scrub
src/main.c    command-line interface
tests/test.sh automated test suite
tests/demo.sh viva demo script
report/       report.pdf and the script that generates it
```

## How RAID-5 works here

With N disks, each stripe holds N-1 data blocks and 1 parity block.
`parity = D0 xor D1 xor ... xor D(N-2)`. The parity of stripe s sits on disk
`(N-1) - (s mod N)`, so it rotates (the left-asymmetric layout). If one disk is lost,
each of its blocks equals the XOR of the remaining blocks in that stripe.

A write uses read-modify-write: `P_new = P_old xor D_old xor D_new` (2 reads and 2 writes).
