#!/bin/zsh
# Build native/pc_audio.c with a stand-in runtime and run it against this Mac's devices (about 10 s, silent).
# --loopback only listens to a Loopback device named like the Rocksmith cable while cable_play.c plays into it (2 s).
# --latency [RATE] times clicks with no game (10 s). PC_AUDIO_BUFFER sets the device period, PC_AUDIO_BLOCK the simulated game block.
# --drift [N] [SECONDS] makes the input's clock N millionths fast (300) and counts what is lost in the second half (50 s).
# --sustain [SECONDS] checks for gaps with repeated synthetic plucks and no quiet periods.
# --backlog suspends reads for 12 blocks under continuous input on one 48 kHz device.
# --asan adds the address and undefined-behaviour sanitizers.
set -euo pipefail
here=${0:A:h}
root=${here:h}
work=${RSPLUS_WORK:-$(sed -n 's/^RSPLUS_WORK=//p' "$root/local.env")}
runtime=$work/runtime
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
san=()
if [[ ${1:-} == --asan ]]; then
    san=(-fsanitize=address,undefined)
    shift
fi
clang -arch arm64 -O1 -g -std=gnu11 -Wall -DPC_APP -DPC_GAME=1 $san -I"$root/native" -I"$runtime" -I"$work/gen" "$here/audio_engine_test.c" -o "$tmp/audio_engine_test"
"$tmp/audio_engine_test"
clang -O1 -Wall "$here/cable_play.c" -framework AudioToolbox -framework CoreAudio -framework CoreFoundation -o "$tmp/cable_play"
clang -arch arm64 -O1 -g -std=gnu11 -Wall -Wno-unused-function -DPC_APP -DPC_GAME=1 $san -I"$root/native" -I"$runtime" -I"$work/gen" "$here/audio_test.c" "$root/native/pc_audio.c" \
    -framework CoreAudio -framework AudioToolbox -framework CoreFoundation -o "$tmp/audio_test"
if [[ ${1:-} == --loopback ]]; then
    "$tmp/cable_play" 28:4000 & player=$!
    sleep 0.5
    "$tmp/audio_test" loopback; wait $player
elif [[ ${1:-} == --latency ]]; then
    "$tmp/audio_test" latency ${2:-}
elif [[ ${1:-} == --drift ]]; then
    PC_AUDIO_METER=1 PC_AUDIO_DRIFT=${2-300} "$tmp/audio_test" drift ${3:-}
elif [[ ${1:-} == --sustain ]]; then
    PC_AUDIO_METER=1 "$tmp/audio_test" sustain ${2:-50}
elif [[ ${1:-} == --backlog ]]; then
    PC_AUDIO_METER=1 PC_AUDIO_BLOCK=64 "$tmp/audio_test" backlog
else
    "$tmp/audio_test"
fi
