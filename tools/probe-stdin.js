// probe-stdin.js - what does the child of bridge.exe actually receive?
//
// Run it under the bridge (tools/probe-stdin.sh) and it records, to a log file:
//   * whether it sees a TTY and what size,
//   * every resize event,
//   * every chunk arriving on stdin, as hex.
//
// That log is the ground truth for "did this byte reach the application".
//
//   PROBE_LOG=... node probe-stdin.js
const fs = require("fs");
const LOG = process.env.PROBE_LOG || "probe-stdin.log";
const SECONDS = Number(process.env.PROBE_SECONDS || 15);

const log = (...parts) => fs.appendFileSync(LOG, parts.join(" ") + "\n");
try {
	fs.unlinkSync(LOG);
} catch {}

log("isTTY stdout=" + process.stdout.isTTY + " stdin=" + process.stdin.isTTY);
log("size=" + process.stdout.columns + "x" + process.stdout.rows);
process.stdout.on("resize", () => log("RESIZE " + process.stdout.columns + "x" + process.stdout.rows));

process.stdin.setRawMode(true);
process.stdin.on("data", (d) => log("data hex=" + d.toString("hex")));
process.stdin.resume();

// Terminal queries, as a TUI would issue them: the answers are what the filters in
// bridge.c decide to drop or forward.
process.stdout.write("\x1b[c"); // DA1
process.stdout.write("\x1b]11;?\x07"); // background colour
process.stdout.write("\x1b]10;?\x07"); // foreground colour

setTimeout(() => process.exit(0), SECONDS * 1000);
