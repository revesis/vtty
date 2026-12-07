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
- Terminal replies (`CSI ... R`, `CSI ... c`, DCS strings) are dropped on the input
  path in `bridge.exe`: the application asks the terminal for its capabilities, and
  the answers would otherwise be inserted into the editor as text.

## Layout

| Path | Purpose |
|---|---|
| `spoof.c`, `spoof.dll` | injected DLL: TTY spoofing + console-API emulation over pipes |
| `bridge.c`, `bridge.exe` | launcher: pipes the child, injects the DLL, copies bytes |
| `tools/key.c` | test aid: focus a window by title and send Enter / paste / Shift+Insert |
| `tools/*.js` | probe scripts that dump what the child receives on stdin |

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

The window size is read from `COLUMNS`/`LINES` at startup and reported through the
faked console API.

## Status

Works: output rendering, keyboard input, multi-line paste with bracketed-paste
markers, and filtering of terminal replies.

Live resize works through a size file: the bridge polls mintty with `CSI 18t` and
writes `cols rows` to `$VTTY_SIZE_FILE`; `vtty-resize.js` (preloaded with `node -r`)
polls that file and emits a `resize` event, which Windows itself never delivers.
See `docs/resize.md` for the underlying Node/libuv behaviour.
