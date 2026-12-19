#!/usr/bin/env bash
# Automated tests for the software RAID-5 array.
# Runs on 3-, 4- and 5-disk arrays: normal I/O, every single-disk failure,
# degraded reads and writes, rebuild, scrub detect/repair, and file put/get.
# Usage:  make test     (or: bash tests/test.sh from the project root)

cd "$(dirname "$0")/.." || exit 1
RAID=./raid
PASS=0; FAIL=0
TMP=$(mktemp -d)
trap 'rm -rf "$TMP" raid_disks' EXIT

ok()   { PASS=$((PASS+1)); }
bad()  { FAIL=$((FAIL+1)); echo "  FAIL: $1"; }
check() { if [ "$2" = "$3" ]; then ok; else bad "$1 (expected '$3', got '$2')"; fi; }

read_text() { $RAID read "$1" | sed -n '2p' | sed 's/^"//; s/"$//'; }

verify_all() {          # $1 = label; compares every block with EXPECTED[]
    local errs=0
    for ((b=0; b<CAP; b++)); do
        [ "$(read_text $b)" = "${EXPECTED[$b]}" ] || errs=$((errs+1))
    done
    check "$1: all $CAP blocks correct" "$errs" "0"
}

for N in 3 4 5; do
    echo "== $N-disk array =="
    $RAID create $N 64 8 >/dev/null
    CAP=$(( (N-1) * 8 ))
    declare -a EXPECTED=()

    # 1. fill every block, read it back, parity must be clean
    for ((b=0; b<CAP; b++)); do
        EXPECTED[$b]="n${N}-block${b}-$RANDOM"
        $RAID write $b "${EXPECTED[$b]}" >/dev/null
    done
    verify_all "healthy read"
    $RAID scrub >/dev/null; check "scrub clean after writes" "$?" "0"

    # 2. fail each disk in turn
    for ((d=0; d<N; d++)); do
        $RAID fail $d >/dev/null; check "fail disk$d" "$?" "0"
        $RAID status | grep -q DEGRADED; check "status shows DEGRADED (disk$d)" "$?" "0"
        verify_all "degraded read, disk$d failed"

        # a second failure must be refused
        other=$(( (d+1) % N ))
        $RAID fail $other >/dev/null 2>&1; check "second failure refused" "$?" "1"

        # degraded writes: hit blocks on the failed disk and on the parity disk
        for b in 0 1 2 3 $((CAP-1)); do
            EXPECTED[$b]="deg-d${d}-b${b}-$RANDOM"
            $RAID write $b "${EXPECTED[$b]}" >/dev/null
        done
        verify_all "read after degraded writes (disk$d)"

        $RAID rebuild $d >/dev/null; check "rebuild disk$d" "$?" "0"
        $RAID scrub >/dev/null;      check "scrub clean after rebuild disk$d" "$?" "0"
        verify_all "read after rebuild disk$d"
    done

    # 3. silent corruption: scrub must detect, repair, then be clean
    $RAID corrupt 1 2 >/dev/null
    $RAID scrub >/dev/null;          check "scrub detects corruption" "$?" "2"
    $RAID scrub --repair >/dev/null; check "scrub --repair" "$?" "0"
    $RAID scrub >/dev/null;          check "scrub clean after repair" "$?" "0"

    # 4. whole binary file, healthy and degraded
    SIZE=$(( CAP * 64 - 37 ))
    head -c $SIZE /dev/urandom > "$TMP/in.bin"
    $RAID put "$TMP/in.bin" >/dev/null
    $RAID get "$TMP/out.bin" >/dev/null
    cmp -s "$TMP/in.bin" "$TMP/out.bin"; check "put/get binary file" "$?" "0"
    $RAID fail $((N-1)) >/dev/null
    $RAID get "$TMP/out2.bin" >/dev/null
    cmp -s "$TMP/in.bin" "$TMP/out2.bin"; check "get file with disk$((N-1)) failed" "$?" "0"
    $RAID rebuild $((N-1)) >/dev/null
    $RAID get "$TMP/out3.bin" >/dev/null
    cmp -s "$TMP/in.bin" "$TMP/out3.bin"; check "get file after rebuild" "$?" "0"

    # 5. bad input is rejected
    $RAID read $CAP >/dev/null 2>&1;  check "out-of-range read rejected" "$?" "1"
    $RAID write -1 x >/dev/null 2>&1; check "negative block rejected" "$?" "1"
    $RAID fail 9 >/dev/null 2>&1;     check "bad disk number rejected" "$?" "1"
    unset EXPECTED
done

$RAID create 2 >/dev/null 2>&1; check "2-disk array rejected" "$?" "1"
$RAID create 9 >/dev/null 2>&1; check "9-disk array rejected" "$?" "1"

echo
echo "passed: $PASS   failed: $FAIL"
[ $FAIL -eq 0 ]
