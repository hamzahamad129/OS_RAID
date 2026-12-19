#!/usr/bin/env bash
# Viva demo: store data, lose a disk, still read it, rebuild, then scrub.
# Press Enter between steps.   Usage: make demo
cd "$(dirname "$0")/.." || exit 1
step() { echo; echo "\$ ./raid $*"; ./raid "$@"; read -rp "  [Enter] "; }

step create 4
step layout
step write 0 "Operating Systems CS311"
step write 5 "RAID-5 keeps data safe"
step -v write 7 "parity rotates per stripe"
step fail 2
step status
step read 5
step read 7
step rebuild 2
step scrub
step corrupt 1 3
step scrub
step scrub --repair
step scrub
echo "demo finished"
