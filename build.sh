#!/usr/bin/env bash
# Build vtty: the injected DLL, the pipe bridge, and the test key helper.
set -e
cd "$(dirname "$0")"

CC=${CC:-gcc}
CFLAGS="-O2 -Wall -Wextra -Wno-unused-parameter"

echo "[1/3] spoof.dll"
$CC $CFLAGS -shared -o spoof.dll spoof.c -Wl,--kill-at -static-libgcc

echo "[2/3] bridge.exe"
$CC $CFLAGS -o bridge.exe bridge.c -lshell32 -static-libgcc

echo "[3/3] tools/key.exe"
$CC $CFLAGS -o tools/key.exe tools/key.c

echo "done: spoof.dll / bridge.exe / tools/key.exe"
