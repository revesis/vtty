> **Superseded (current behaviour).** The bridge now reads the pty's window size with
> `stty size` and republishes it to `spoof.dll`; the DLL turns a change into a
> `WINDOW_BUFFER_SIZE_EVENT`, which libuv delivers as the `resize` event. No terminal
> query, no size file and no `node -r` preload take part any more. The analysis below
> explains why a native process receives no resize notification of its own, and
> documents the CSI 18t scheme this replaced.

# Making terminal resize work on Windows 7 (patching Node/libuv)

Status: **not implemented**. This document records what blocks live resize in the
vtty stack and the concrete ways to change Node/libuv so a resize reaches the
application.

## Symptom

`claude` starts at the right size, but resizing the mintty window afterwards does not
re-layout the TUI. `process.stdout.columns` keeps the value captured at startup.

## Why it fails

Three layers, in order:

1. **Node caches the size.** `lib/tty.js`:

   ```js
   function WriteStream(fd) {
     ...
     const winSize = [0, 0];
     const err = this._handle.getWindowSize(winSize);
     if (!err) { this.columns = winSize[0]; this.rows = winSize[1]; }
   }
   ```

   `columns` / `rows` are plain properties. They are only updated by
   `WriteStream.prototype._refreshSize()`:

   ```js
   WriteStream.prototype._refreshSize = function() {
     ...
     if (oldCols !== newCols || oldRows !== newRows) {
       this.columns = newCols; this.rows = newRows; this.emit('resize');
     }
   };
   ```

2. **`_refreshSize()` is only called on SIGWINCH**, which POSIX terminals raise on
   resize. Windows has no such signal for a console, so nothing calls it.

3. **libuv knows about the resize but cannot deliver the signal.** libuv's raw console
   read loop does see `WINDOW_BUFFER_SIZE_EVENT` records:

   ```c
   if (handle->tty.rd.last_input_record.EventType == WINDOW_BUFFER_SIZE_EVENT) {
     uv__tty_console_signal_resize();
   }
   if (handle->tty.rd.last_input_record.EventType != KEY_EVENT) continue;
   ```

   and `uv__tty_console_signal_resize()` is supposed to turn that into SIGWINCH:

   ```c
   static void uv__tty_console_signal_resize(void) {
     CONSOLE_SCREEN_BUFFER_INFO sb_info;
     if (!GetConsoleScreenBufferInfo(uv__tty_console_handle_out, &sb_info)) return;
     width  = sb_info.dwSize.X;
     height = sb_info.srWindow.Bottom - sb_info.srWindow.Top + 1;
     ...
     if (width != uv__tty_console_width || height != uv__tty_console_height) {
       uv__tty_console_width = width; uv__tty_console_height = height;
       uv__signal_dispatch(SIGWINCH);
     }
   }
   ```

   With a **faked console** (vtty), `uv__tty_console_signal_resize()` compares against
   `uv__tty_console_width/height`, which libuv sampled **once** in `uv__console_init()`
   at startup. Depending on timing that snapshot can already equal the "new" size, and
   in any case `uv__signal_dispatch(SIGWINCH)` has no listener to deliver to on Windows
   unless Node installed one — verified: a probe listening to both `SIGWINCH` and
   `stdout.on('resize')` never fired.

Useful fact: `uv_tty_get_winsize()` **does** query the console live:

```c
int uv_tty_get_winsize(uv_tty_t* tty, int* width, int* height) {
  CONSOLE_SCREEN_BUFFER_INFO info;
  if (!GetConsoleScreenBufferInfo(tty->handle, &info)) ...
  uv__tty_update_virtual_window(&info);
  *width = uv_tty_virtual_width;
  *height = uv_tty_virtual_height;
  return 0;
}
```

So if anything calls `getWindowSize()` again, it gets the real size — the problem is
purely "nobody asks".

## Patch A - JS only, no native rebuild (recommended first)

Make something call `_refreshSize()` periodically. Two ways:

### A1. Preload module (`node -r`)

`vtty-resize.js`:

```js
'use strict';
const out = process.stdout;
if (out && out.isTTY && out._handle) {
  setInterval(() => {
    if (typeof out._refreshSize === 'function') {
      out._refreshSize();          // re-reads the console and emits 'resize'
    }
  }, 250).unref();
}
```

Launch:

```sh
bridge.exe node -r C:\3rd_part\bin\vtty-resize.js cli.js --settings ...
```

Caveat measured: this only helps if `getWindowSize()` returns the **new** size. In one
run it returned a constant 80x24, which means the DLL's `GetConsoleScreenBufferInfo`
was not returning the live size (the shared size block had not been picked up in that
process). Check that first — see "Debug checklist" below.

### A2. Patch `lib/tty.js` in the Node installation

Add the same polling inside `WriteStream`'s constructor (or call `_refreshSize()` from
`process.on('SIGWINCH')` and emit the signal yourself). This is a one-file change to
the Node distribution under `C:\node-win7\`, no compilation.

### A3. Application level

Claude Code (Ink) re-renders on `stdout.on('resize')`. A1/A2 therefore only need to
produce that event; nothing in the app has to change.

## Patch B - libuv (native rebuild)

Goal: make libuv notice and *report* the new size, without depending on a signal.

### B1. Refresh the cached console size on every event

In `src/win/tty.c`, `uv__tty_console_signal_resize()`: replace the cached comparison
with an unconditional refresh plus dispatch, so a stale snapshot cannot suppress it:

```c
 static void uv__tty_console_signal_resize(void) {
   CONSOLE_SCREEN_BUFFER_INFO sb_info;
-  int width, height;
   if (!GetConsoleScreenBufferInfo(uv__tty_console_handle_out, &sb_info))
     return;
-  width  = sb_info.dwSize.X;
-  height = sb_info.srWindow.Bottom - sb_info.srWindow.Top + 1;
   uv_mutex_lock(&uv__tty_console_resize_mutex);
-  if (width != uv__tty_console_width || height != uv__tty_console_height) {
-    uv__tty_console_width = width; uv__tty_console_height = height;
-    uv_mutex_unlock(&uv__tty_console_resize_mutex);
-    uv__signal_dispatch(SIGWINCH);
-  } else {
-    uv_mutex_unlock(&uv__tty_console_resize_mutex);
-  }
+  uv__tty_console_width  = sb_info.dwSize.X;
+  uv__tty_console_height = sb_info.srWindow.Bottom - sb_info.srWindow.Top + 1;
+  uv_mutex_unlock(&uv__tty_console_resize_mutex);
+  uv__signal_dispatch(SIGWINCH);
 }
```

### B2. Update the virtual window too

`uv__tty_console_signal_resize()` does not touch `uv_tty_virtual_width/height`, which
is what `uv_tty_get_winsize()` returns. Add after the lock:

```c
   uv_sem_wait(&uv_tty_output_lock);
   uv__tty_update_virtual_window(&sb_info);
   uv_sem_post(&uv_tty_output_lock);
```

### B3. Make `uv__signal_dispatch(SIGWINCH)` reachable

On Windows libuv signals only work if a signal loop is initialised
(`uv__signal_global_once_init`). Node does not set up SIGWINCH handling on Windows, so
B1/B2 alone may still be a no-op. If so, the cleanest variant is to **skip signals
entirely** and have libuv call the read callback with a marker the JS layer recognises
— but that changes the public ABI, so in practice prefer Patch A on top of B2:
`uv_tty_get_winsize()` then returns live values and a 250 ms JS poller does the rest.

### Building

```sh
# in the node source tree that produced C:\node-win7
vcbuild.bat            # or: configure && ninja -C out/Release
# then replace the headers/import lib used by any native addon, and node.exe
```

libuv is vendored at `deps/uv/`; apply the hunks there and rebuild node - there is no
separate libuv DLL to swap.

## Patch C - alternative: give the app a real resize source

Instead of patching Node, keep the size in vtty's shared block and expose it to JS
through a file the bridge rewrites on every `CSI 18t` reply, then let a preload read
that file (no dependency on libuv's cache at all):

```js
setInterval(() => {
  const [c, r] = require('fs').readFileSync(sizeFile, 'utf8').split(' ').map(Number);
  if (c > 0 && r > 0 && (c !== out.columns || r !== out.rows)) {
    out.columns = c; out.rows = r; out.emit('resize');
  }
}, 250).unref();
```

This is the least invasive route and does not depend on Node/libuv internals at all -
only on the application listening to `stdout` `resize`.

## Debug checklist for the vtty plumbing

Before blaming Node, confirm the size actually reaches the faked console:

1. `VTTY_DEBUG=1` on the bridge: stderr should show `size reply: <cols>x<rows>` after a
   window resize.
2. `SPOOF_DEBUG=1` in the child: `size view=<ptr> cols=<n>` proves the DLL opened the
   shared block `Local\vtty-size-<child pid>` (the name must match on both sides).
3. A probe that prints `out._handle.getWindowSize([0,0])` every 500 ms: values must
   change after the resize. If they stay constant, the DLL is not returning the new
   size and Patch A cannot work yet.

## Implemented: size-file poller (route C)

`vtty-resize.js` is preloaded with `node -r`; the bridge writes the `CSI 18t` answer to
`$VTTY_SIZE_FILE`. On a change the preload:

```js
out.write('[2J[H');   // Ink cannot erase a frame whose wrap changed
out.columns = cols; out.rows = rows;
out.emit('resize');
```

Without the clear, Ink moves the cursor up by the line count of the old frame, which no
longer matches after a width change, so every resize appends a full new frame below the
old one. Clearing first makes the redraw start from an empty screen.

## Summary of what to do

| Route | Effort | Touches |
|---|---|---|
| A1 preload poller | minutes | launcher only |
| A2 patched `lib/tty.js` | minutes | Node install |
| C size-file poller | ~1 h | bridge + preload |
| B1/B2 libuv + rebuild | hours | Node source tree |

Recommended order: fix the vtty size plumbing (checklist), then A1; only go to B if a
resize must also be delivered as a real SIGWINCH to other consumers.
