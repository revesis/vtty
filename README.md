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
mintty (pty)  <-->  node (+ spoof.dll)      bridge.exe: spawn + inject + size
```

The child inherits the pty handles directly; nothing sits between it and the terminal.

- **bridge.exe** is only an injector: it resets the terminal's input modes, drops
  whatever is still queued in the pty, starts the child suspended with the inherited
  stdio, injects `spoof.dll`, publishes the pty size into a shared mapping, and waits
  for the child to exit (returning its exit code). No pipes, no byte pumps.
- **spoof.dll** is injected into the child and makes the inherited handles look like a
  Windows console (a TTY): `GetFileType`, `GetConsoleMode`, `SetConsoleMode`,
  `GetConsoleScreenBufferInfo`, `GetConsoleCursorInfo`, `GetNumberOfConsoleInputEvents`,
  `CreateFileW("CONOUT$"/"CONIN$")`, `DuplicateHandle`, `WriteConsoleW`/`A`,
  `ReadConsoleW`/`A` and `ReadConsoleInputW`.
- Input is emulated asynchronously because that is how libuv expects a console:
  `RegisterWaitForSingleObject` is redirected to an event, a reader thread reads the
  pty, decodes UTF-8 and signals it, and `ReadConsoleInputW` only ever returns buffered
  bytes (one key-down record per byte, never blocking the event loop).
- Replies to terminal queries (`CSI ... R`, `CSI ... c`, DCS and OSC strings) are
  dropped in that reader thread - a TUI renders them as text when it is not expecting
  them, and nothing needs them. `VTTY_KEEP_REPLIES=1` forwards them instead, for
  applications that do handle their own replies.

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
| `spoof.c`, `spoof.dll` | injected DLL: TTY spoofing + console-API emulation over the inherited handles + input filtering |
| `bridge.c`, `bridge.exe` | injector: spawns the child on the pty, injects the DLL, publishes the window size |
| `tools/key.c` | test aid: focus a window by title and send Enter / paste / Shift+Insert |
| `tools/send.c` | test aid: type text, press keys, click/drag/hover, resize a window by title or `#pid` |
| `tools/shot.c` | test aid: save a window's pixels (PrintWindow, so occlusion does not matter) |
| `tools/probe-stdin.sh`, `tools/probe-stdin.js` | scripted input through the bridge, records what the child actually got |
| `tools/ptyprobe.js` | the same child-side recorder for real-pty tests (`docs/HANDOFF.md` §10) |
| `tools/archive/*.js` | older probe scripts, kept for reference |

## Build

MinGW-w64 (`gcc`) on Windows:

```bash
./build.sh                 # spoof.dll, bridge.exe, tools/{key,send,shot}.exe
```

Debugging switches: `VTTY_DEBUG=1` logs what the injector does to `%TEMP%\bridge-debug.log`,
`SPOOF_DEBUG=1` logs the input decisions (dropped replies, idle flushes, delivered bytes)
to `%TEMP%\spoof.log`.

## Run

Inside mintty, through a small shell wrapper kept in the foreground on purpose (let
cygwin hand the pty to a native binary and you lose raw mode):

```sh
stty raw -echo
VTTY_STTY=$(cygpath -w /usr/bin/stty.exe) \
  /d/git2/codebuddy/vtty/bridge.exe \
    "$(cygpath -w /c/node-win7/node.exe)" \
    "$(cygpath -w /path/to/app.js)" --your --args
```

`C:\3rd_part\bin\pi` is the deployed example: it sets `VTTY_STTY`, `PI_TUI_ESC_TIMEOUT`,
runs `stty raw -echo`, runs the bridge, then restores the terminal (`stty sane`) and
shows the cursor again.

The window size is read from the pty with `stty size` (a native process may read
termios even though it cannot write it) and reported through the faked console API; it
is re-read every 500 ms, so a window resize reaches the application as a console resize
event.

## Status

Works: output rendering, keyboard input (including multi-byte UTF-8), multi-line paste
with bracketed-paste markers, mouse click/drag, and live resize.

Since the input filtering moved into `spoof.dll`, bridge.exe no longer copies bytes: it
spawns the child on the pty, injects the DLL and keeps the window size up to date. That
removes a copy and a byte-level state machine from the path - the DLL is the only reader
of the input stream, so it can filter, decode and deliver from one place.

Live resize needs no cooperation from the terminal: the bridge polls `stty size` for the
pty's window size, publishes it to `spoof.dll`, and the DLL turns a change into the
console resize event libuv waits for - the one behind `process.stdout.on('resize')`.
Earlier versions asked the terminal with `CSI 18t` and ferried the answer to Node
through a size file and a preloaded module; that round trip is fragile inside nested
multiplexers and has been removed (`docs/resize.md` keeps the background on why a native
process gets no resize notification of its own).
