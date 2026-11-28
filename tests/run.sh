#!/bin/sh
# Host-side tests for rdbcore.c: builds synthetic RDB disk images in Python
# (independent of the C code), patches them with the C core, and re-checks
# every block's checksum and the new priorities.
set -e
cd "$(dirname "$0")"
cc -Wall -Wextra -O2 -I.. -o host host.c ../rdbcore.c
for BS in 512 1024; do
  python3 mkimg.py img$BS.bin $BS
  ./host img$BS.bin $BS DH1 2 DH0 -5 WORK 127
  python3 check.py img$BS.bin $BS
done
rm -f host img*.bin
