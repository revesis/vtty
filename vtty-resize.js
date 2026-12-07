// vtty-resize.js - preloaded with `node -r`.
//
// Windows never delivers the resize notification Node's tty layer waits for, and the
// console the DLL fakes keeps reporting the geometry libuv cached at startup (verified:
// getWindowSize() still returns the old size after a resize). The bridge knows the real
// size - it polls mintty with CSI 18t - and writes it to VTTY_SIZE_FILE, so this module
// owns the size instead:
//
//   * _refreshSize() is neutralised, otherwise any call to it resets columns/rows to the
//     stale console value and the app renders frames at alternating widths.
//   * on a stable change (700 ms, longer than the bridge poll), clear screen and scrollback (Ink cannot erase a frame whose line count
//     changed with the width), publish the new size and emit 'resize'.
'use strict';

const fs = require('fs');
const file = process.env.VTTY_SIZE_FILE;
const out = process.stdout;

if (file && out && out.isTTY) {
  const W = out.write.bind(out);
  out._refreshSize = function () {};   // we are the only source of truth for the size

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
    if (Date.now() - pendingSince < 700) return;   // window still being dragged (bridge polls 18t every 500 ms)

    cols = c;
    rows = r;
    pending = null;
    W('\x1b[2J\x1b[3J\x1b[H');   // erase screen + scrollback, home the cursor
    out.columns = c;
    out.rows = r;
    out.emit('resize');
  }, 200).unref();
}
