#!/bin/zsh
# Build native/pc_audio.c with a stand-in runtime and run it against this Mac's devices (about 10 s, silent).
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
clang -arch arm64 -O1 -g -std=gnu11 -Wall -Wno-unused-function $san -I"$root/native" -I"$runtime" "$here/audio_test.c" "$root/native/pc_audio.c" \
    -framework CoreAudio -framework AudioToolbox -framework CoreFoundation -o "$tmp/audio_test"
"$tmp/audio_test"
