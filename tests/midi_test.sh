#!/bin/zsh
# Build native/pc_midi.c with a stand-in runtime and run it against a virtual keyboard (about 2 s).
# --asan adds the address and undefined-behaviour sanitizers.
set -euo pipefail
here=${0:A:h}
root=${here:h}
work=${RSPLUS_WORK:-$(sed -n 's/^RSPLUS_WORK=//p' "$root/local.env")}
runtime=$work/runtime
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
san=()
[[ ${1:-} == --asan ]] && san=(-fsanitize=address,undefined)
clang -arch arm64 -O1 -g -std=gnu11 -Wall -Wno-unused-function -DPC_APP -DPC_GAME=1 $san -I"$root/native" -I"$runtime" -I"$work/gen" "$here/midi_test.c" "$root/native/pc_midi.c" \
    -framework CoreMIDI -framework CoreFoundation -o "$tmp/midi_test"
"$tmp/midi_test"
