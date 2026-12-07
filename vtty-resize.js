// vtty-resize.js - preloaded with `node -r`.
//
// Windows never delivers the resize notification that Node's tty layer waits for, and
// libuv caches the console geometry it was started with. The bridge already knows the
// real size (it polls mintty with CSI 18t) and writes it to VTTY_SIZE_FILE, so poll
// that file and synthesize the 'resize' event the application reacts to.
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
    if (c !== cols || r !== rows) {
      cols = c;
      rows = r;
      out.columns = c;
      out.rows = r;
      out.emit('resize');
    }
  }, 250).unref();
}
