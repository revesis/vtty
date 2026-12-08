#!/usr/bin/env bash
# Build vtty: the injected DLL, the injector, and the test helpers.
set -e
cd "$(dirname "$0")"

CC=${CC:-gcc}
CFLAGS="-O2 -Wall -Wextra -Wno-unused-parameter"

echo "[1/5] spoof.dll"
$CC $CFLAGS -shared -o spoof.dll spoof.c -Wl,--kill-at -static-libgcc

echo "[2/5] bridge.exe"
$CC $CFLAGS -o bridge.exe bridge.c -lshell32 -static-libgcc

echo "[3/5] tools/key.exe"
$CC $CFLAGS -o tools/key.exe tools/key.c

echo "[4/5] tools/send.exe"
$CC $CFLAGS -o tools/send.exe tools/send.c

echo "[5/5] tools/shot.exe"
$CC $CFLAGS -o tools/shot.exe tools/shot.c -lgdi32

echo "done: spoof.dll / bridge.exe / tools/{key,send,shot}.exe"
