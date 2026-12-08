# vtty

A pipe-based pseudo-terminal bridge for Windows 7, built to run TUI programs
(Claude Code) inside mintty without winpty.

## Why

Windows 7 has no ConPTY. The usual workaround is `winpty`, but winpty converts the
pty byte stream into Windows console **key events**. Any multi-byte escape sequence
that arrives on stdin (bracketed-paste markers, cursor-position replies) is split
into separate key presses, so:

- pasting multi-line text submits on the first newline,
- terminal replies like `ESC[1;1R` and `XTVERSION` show up as typed text,
- resize handling depends on winpty's hidden console.

`vtty` removes winpty from the path entirely and speaks raw bytes both ways.

## Architecture

```
mintty (pty)  <-->  bridge.exe  <-->  pipes  <-->  node (+ spoof.dll)
```

- **bridge.exe** creates two pipes for the child, injects `spoof.dll` into it, and
  copies bytes: pty stdin -> child stdin, child stdout -> pty stdout. mintty renders
  the child's ANSI output itself, so no screen emulation is needed.
- **spoof.dll** is injected into the child and makes the pipes look like a Windows
  console (a TTY): `GetFileType`, `GetConsoleMode`, `SetConsoleMode`,
  `GetConsoleScreenBufferInfo`, `GetConsoleCursorInfo`, `GetNumberOfConsoleInputEvents`,
  `CreateFileW("CONOUT$"/"CONIN$")`, `DuplicateHandle`, `WriteConsoleW`/`A`,
  `ReadConsoleW`/`A` and `ReadConsoleInputW`.
- Input is emulated asynchronously because that is how libuv expects a console:
  `RegisterWaitForSingleObject` is redirected to an event, a reader thread fills a
  buffer and signals it, and `ReadConsoleInputW` only ever returns buffered bytes
  (one key-down record per byte, never blocking the event loop).
- The bridge puts the terminal into a known input state at startup (mouse and focus
  reporting off) and discards whatever is still queued in the pty there: those bytes
  belong to a previous program, and a TUI would render them as text.
- Replies to terminal queries (`CSI ... R`, `CSI ... c`, DCS and OSC strings) are still
  dropped on the way in - a TUI renders them as text when it is not expecting them, and
  the bridge no longer needs any of them. `VTTY_KEEP_REPLIES=1` forwards them instead,
  for applications that do handle their own replies.

  This is not just tidiness. A bundled colour query is answered with a DA1 (`CSI ? ... c`)
  sentinel *last*, and pi - for one - throws its pending query away the moment DA1
  arrives, so a colour reply that lands after the sentinel is treated as typed text and
  printed in the editor (`11;rgb:0000/0000/0000`). mintty answers DA1 first, because it
  is local and instant, while its colour replies travel the slower path - exactly the
  wrong order. Dropping replies keeps the application on its fallback path (default
  colours) and nothing leaks.
- Pointer *hover* reports (`ESC [ < 35 ; x ; y M`, sent in a constant stream once a
  program enables `?1003h`) are dropped too: a line-oriented prompt (Node's readline,
  e.g. a "rename session" dialog) prints them as text and the stream buries the ESC
  that would cancel it. Clicks, drags and wheel events are kept;
  `VTTY_KEEP_MOTION=1` disables the filter.

## Layout

| Path | Purpose |
|---|---|
| `spoof.c`, `spoof.dll` | injected DLL: TTY spoofing + console-API emulation over pipes |
| `bridge.c`, `bridge.exe` | launcher: pipes the child, injects the DLL, copies bytes |
| `tools/key.c` | test aid: focus a window by title and send Enter / paste / Shift+Insert |
| `tools/archive/*.js` | older probe scripts, kept for reference |

## Build

MinGW-w64 (`gcc`) on Windows:

```bash
./build.sh
```

## Run

Inside mintty, through a small shell wrapper (kept in the foreground on purpose, so
the pty stays in raw mode):

```sh
stty raw -echo
exec_but_keep_shell /d/git2/codebuddy/vtty/bridge.exe \
    "$(cygpath -w /c/node-win7/node.exe)" \
    "$(cygpath -w /path/to/app.js)" --your --args
```

The window size is read from the pty with `stty size` (a native process may read
termios even though it cannot write it) and reported through the faked console API; it
is re-read every 500 ms, so a window resize reaches the application as a console resize
event.

## Status

Works: output rendering, keyboard input, multi-line paste with bracketed-paste
markers, and live resize.

Live resize needs no cooperation from the terminal: the bridge polls `stty size` for the
pty's window size, publishes it to `spoof.dll`, and the DLL turns a change into the
console resize event libuv waits for - the one behind `process.stdout.on('resize')`.
Earlier versions asked the terminal with `CSI 18t` and ferried the answer to Node
through a size file and a preloaded module; that round trip is fragile inside nested
multiplexers and has been removed (`docs/resize.md` keeps the background on why a native
process gets no resize notification of its own).
