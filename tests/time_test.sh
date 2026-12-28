#!/bin/zsh
# Build native/pc_time.c with a stand-in runtime and check it against the Mac's own calendar (about 2 s).
# --asan adds the address and undefined-behaviour sanitizers.
set -euo pipefail
here=${0:A:h}
root=${here:h}
work=${RSPLUS_WORK:-$(sed -n 's/^RSPLUS_WORK=//p' "$root/local.env")}
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
san=()
[[ ${1:-} == --asan ]] && san=(-fsanitize=address,undefined)
clang -arch arm64 -O1 -g -std=gnu11 -Wall -Wno-unused-function -DPC_APP -DPC_GAME=1 $san -I"$root/native" -I"$work/runtime" -I"$work/gen" "$here/time_test.c" "$root/native/pc_time.c" -o "$tmp/time_test"
"$tmp/time_test"
