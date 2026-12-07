// vtty-resize.js - preloaded with `node -r`.
//
// Windows never delivers the resize notification Node's tty layer waits for, and
// libuv caches the console geometry from startup. The bridge knows the real size (it
// polls mintty with CSI 18t) and writes it to VTTY_SIZE_FILE, so poll that file and
// synthesize the 'resize' event.
//
// Ink erases the previous frame by moving up the number of lines it last wrote. A
// width change also changes how many physical lines that frame occupies, so the erase
// comes up short and the new frame is appended below the old one. Clear the screen
// first, then announce the resize: the redraw starts from a clean slate.
'use strict';

const fs = require('fs');
const file = process.env.VTTY_SIZE_FILE;
const out = process.stdout;

if (file && out && out.isTTY) {
  let cols = out.columns;
  let rows = out.rows;
  setInterval(() => {
    let text;
    try { text = fs.readFileSync(file, 'utf8'); } catch { return; }
    const parts = text.trim().split(/\s+/);
    const c = Number(parts[0]);
    const r = Number(parts[1]);
    if (!(c > 0 && r > 0)) return;
    if (c === cols && r === rows) return;

    cols = c;
    rows = r;
    out.write('\x1b[2J\x1b[H');   // erase the stale frame, home the cursor
    out.columns = c;
    out.rows = r;
    out.emit('resize');
  }, 250).unref();
}
