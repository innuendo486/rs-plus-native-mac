#!/bin/zsh
# Build native/pc_net.c with a stand-in runtime and try its log and its session with made-up data. No network.
# --asan adds the address and undefined-behaviour sanitizers.
set -euo pipefail
here=${0:A:h}
root=${here:h}
work=${RSPLUS_WORK:-$(sed -n 's/^RSPLUS_WORK=//p' "$root/local.env")}
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
san=()
[[ ${1:-} == --asan ]] && san=(-fsanitize=address,undefined)
clang -arch arm64 -O1 -g -std=gnu11 -w -Werror=implicit-function-declaration -DPC_APP -DPC_GAME=1 $san -I"$root/native" -I"$work/runtime" -I"$work/gen" "$here/net_test.c" -o "$tmp/net_test"
"$tmp/net_test"
