// vtty-resize.js - preloaded with `node -r`.
//
// Windows never delivers the resize notification Node's tty layer waits for, and
// libuv caches the console geometry from startup. The bridge knows the real size (it
// polls mintty with CSI 18t) and writes it to VTTY_SIZE_FILE, so poll that file and
// synthesize the 'resize' event.
//
// Two details matter:
//   * Ink erases the previous frame by moving up the number of lines it last wrote.
//     A width change makes that count wrong, so the new frame would be appended
//     below the old one. Clear the screen before announcing the resize.
//   * While the window is being dragged the size changes many times; rendering on
//     every step stacks frames. Wait until the size has been stable for a moment.
'use strict';

const fs = require('fs');
const file = process.env.VTTY_SIZE_FILE;
const out = process.stdout;

if (file && out && out.isTTY) {
  let cols = out.columns;
  let rows = out.rows;
  let pending = null;
  let pendingSince = 0;

  setInterval(() => {
    let text;
    try { text = fs.readFileSync(file, 'utf8'); } catch { return; }
    const parts = text.trim().split(/\s+/);
    const c = Number(parts[0]);
    const r = Number(parts[1]);
    if (!(c > 0 && r > 0)) return;
    if (c === cols && r === rows) { pending = null; return; }

    if (!pending || pending[0] !== c || pending[1] !== r) {
      pending = [c, r];
      pendingSince = Date.now();
      return;
    }
    if (Date.now() - pendingSince < 350) return;   // still dragging

    cols = c;
    rows = r;
    pending = null;
    out.write('\x1b[2J\x1b[H');   // erase the stale frame, home the cursor
    out.columns = c;
    out.rows = r;
    out.emit('resize');
  }, 200).unref();
}
