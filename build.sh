#!/bin/sh
exec python3 "$(dirname "$0")/recomp/build.py" "$@"
