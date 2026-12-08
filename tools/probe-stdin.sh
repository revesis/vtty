#!/bin/sh
# probe-stdin.sh - feed scripted bytes into bridge.exe and report what the child got.
#
#   ./tools/probe-stdin.sh [path/to/bridge.exe]
#
# This is the fastest way to check an input-path change without a TUI: it drives the
# bridge with a known byte script (gaps of 300-400 ms, so idle behaviour is exercised
# too) and records, via tools/probe-stdin.js, exactly which bytes reached the child.
#
# The script covers, in order:
#   lone ESC                -> must arrive (it is the Escape key)
#   OSC 11 reply, split     -> must be dropped whole
#   DA1 reply               -> dropped (see docs/HANDOFF.md: the DA1 sentinel)
#   pointer hover           -> dropped
#   click                   -> arrives
#   arrow up                -> arrives
#
# The filtering itself lives in spoof.dll (it owns the input stream), so the decisions
# are logged to spoof.log rather than bridge-debug.log.
set -e
here=$(cd "$(dirname "$0")" && pwd)
bridge=${1:-/c/3rd_part/bin/bridge.exe}
node=${NODE:-/c/node-win7/node.exe}
tmp=${TMPDIR:-/tmp}
log="$here/../.build/probe-stdin.log"
mkdir -p "$(dirname "$log")"
logwin=$(cygpath -w "$log" 2>/dev/null || echo "$log")
scriptwin=$(cygpath -w "$here/probe-stdin.js" 2>/dev/null || echo "$here/probe-stdin.js")

# exported for the whole pipeline: the child needs PROBE_LOG, bridge/spoof the switches
PROBE_LOG="$logwin"
PROBE_SECONDS=12
VTTY_DEBUG=1
SPOOF_DEBUG=1
export PROBE_LOG PROBE_SECONDS VTTY_DEBUG SPOOF_DEBUG

rm -f "$tmp/bridge-debug.log" "$tmp/spoof.log"

{
    sleep 2;  printf "\x1b";                  sleep 0.4
              printf "\x1b]11";               sleep 0.35
              printf ";rgb:bfbf/bfbf/bfbf\007"; sleep 0.3
              printf "\x1b[?64;1;2;4;6;9;1c";    sleep 0.3
              printf "\x1b[<35;9;9M";         sleep 0.3
              printf "\x1b[<0;9;9M";          sleep 0.3
              printf "\x1b[A";                sleep 0.4
} | "$bridge" "$node" "$scriptwin" > /dev/null 2>&1

echo "--- what the child received ($log):"
cat "$log"
echo
echo "expected: one 1b (lone ESC), then 1b[<0;9;9M (click), then 1b[A (arrow up) - nothing else"
echo "--- what spoof.dll did with the input (dropped / idle flush / delivered):"
grep -E "dropped|idle flush|deliver" "$tmp/spoof.log" 2>/dev/null | tail -20 || true
echo "--- bridge's view:"
grep -E "startup|^size" "$tmp/bridge-debug.log" 2>/dev/null | tail -5 || true
