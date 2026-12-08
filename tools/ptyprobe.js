// ptyprobe.js - record what a native child of bridge.exe sees when the terminal is
// a real mintty pty (as opposed to a pipe fed by tools/probe-stdin.sh).
//
//   PROBE_LOG=... node ptyprobe.js
const fs = require("fs");
const LOG = process.env.PROBE_LOG || "ptyprobe.log";
const SECONDS = Number(process.env.PROBE_SECONDS || 20);

const log = (...parts) => fs.appendFileSync(LOG, parts.join(" ") + "\n");
try { fs.unlinkSync(LOG); } catch {}

log("isTTY stdout=" + process.stdout.isTTY + " stdin=" + process.stdin.isTTY);
log("size=" + process.stdout.columns + "x" + process.stdout.rows);
process.stdout.on("resize", () => log("RESIZE " + process.stdout.columns + "x" + process.stdout.rows));

process.stdin.setRawMode(true);
process.stdin.on("data", (d) => log("data hex=" + d.toString("hex") + " (" + JSON.stringify(d.toString("latin1")) + ")"));
process.stdin.resume();

// Terminal queries, as a TUI would issue them: the answers must never reach us.
setTimeout(() => {
	log("query: DA1 + OSC 11 + OSC 10");
	process.stdout.write("\x1b[c");
	process.stdout.write("\x1b]11;?\x07");
	process.stdout.write("\x1b]10;?\x07");
}, 1000);

log("ready");
setTimeout(() => { log("exit"); process.exit(0); }, SECONDS * 1000);
