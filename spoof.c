/*
 * spoof.c - injected into node: make the inherited stdio look like a Windows
 *           console (a TTY) so libuv/Ink run the interactive TUI, and filter the
 *           terminal's own replies out of the input stream.
 *
 * The child inherits the pty handles directly (the bridge only spawns it, injects
 * this DLL and publishes the window size), so everything that looks at the input
 * stream happens here: the reader thread below decodes UTF-8 and drops the bytes a
 * terminal sends back when the application asked it a question.
 *
 * Size comes from COLUMNS/LINES in the environment (the bridge fills them in) and
 * then from the shared mapping the bridge keeps updated.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include <io.h>
#include <fcntl.h>
#include <stdlib.h>

static void dbg(const char *fmt, ...)
{
    char path[MAX_PATH];
    char dir[MAX_PATH];
    FILE *f;
    va_list ap;
    if (!getenv("SPOOF_DEBUG")) return;
    if (!GetTempPathA(MAX_PATH, dir)) return;
    _snprintf(path, sizeof(path), "%sspoof.log", dir);
    f = fopen(path, "a");
    if (!f) return;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}
#include <stdio.h>
#include <string.h>

typedef DWORD (WINAPI *PFN_GetFileType)(HANDLE);
typedef BOOL (WINAPI *PFN_GetConsoleMode)(HANDLE, LPDWORD);
typedef BOOL (WINAPI *PFN_SetConsoleMode)(HANDLE, DWORD);
typedef BOOL (WINAPI *PFN_GetConsoleScreenBufferInfo)(HANDLE, PCONSOLE_SCREEN_BUFFER_INFO);
typedef BOOL (WINAPI *PFN_GetConsoleCursorInfo)(HANDLE, PCONSOLE_CURSOR_INFO);
typedef BOOL (WINAPI *PFN_SetConsoleCursorInfo)(HANDLE, const CONSOLE_CURSOR_INFO *);
typedef BOOL (WINAPI *PFN_GetNumberOfConsoleInputEvents)(HANDLE, LPDWORD);

static PFN_GetFileType real_GetFileType;
static PFN_GetConsoleMode real_GetConsoleMode;
static PFN_SetConsoleMode real_SetConsoleMode;
static PFN_GetConsoleScreenBufferInfo real_GetConsoleScreenBufferInfo;
static PFN_GetConsoleCursorInfo real_GetConsoleCursorInfo;
static PFN_SetConsoleCursorInfo real_SetConsoleCursorInfo;
static PFN_GetNumberOfConsoleInputEvents real_GetNumberOfConsoleInputEvents;

#define VT_FLAG 0x0004

static int g_cols = 80, g_rows = 24;
static HANDLE g_size_map;
static int *g_size_view;               /* [0]=cols [1]=rows, written by bridge.exe */
static int g_last_cols, g_last_rows;   /* size already reported via the input stream */

static void size_attach(void)
{
    char name[64];
    if (g_size_view) return;
    _snprintf(name, sizeof(name), "Local\\vtty-size-%lu", (unsigned long)GetCurrentProcessId());
    g_size_map = OpenFileMappingA(FILE_MAP_READ, FALSE, name);
    if (g_size_map) g_size_view = (int *)MapViewOfFile(g_size_map, FILE_MAP_READ, 0, 0, 16);
    if (g_size_view) { g_last_cols = g_size_view[0]; g_last_rows = g_size_view[1]; }
}

typedef HANDLE (WINAPI *PFN_CreateFileW)(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES,
                                         DWORD, DWORD, HANDLE);
typedef HANDLE (WINAPI *PFN_CreateFileA)(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES,
                                         DWORD, DWORD, HANDLE);
typedef BOOL (WINAPI *PFN_RegisterWait)(PHANDLE, HANDLE, WAITORTIMERCALLBACK, PVOID, ULONG, ULONG);
static PFN_RegisterWait real_RegisterWaitForSingleObject;
typedef BOOL (WINAPI *PFN_DuplicateHandle)(HANDLE, HANDLE, HANDLE, LPHANDLE, DWORD, BOOL, DWORD);
static PFN_DuplicateHandle real_DuplicateHandle;
static PFN_CreateFileW real_CreateFileW;
static PFN_CreateFileA real_CreateFileA;

static int in_avail(void);

static struct { HANDLE h; int in; } g_fake[16];
static int g_fake_n;

static int is_ours(HANDLE h)
{
    int i;
    if (h && (h == GetStdHandle(STD_INPUT_HANDLE) ||
              h == GetStdHandle(STD_OUTPUT_HANDLE) ||
              h == GetStdHandle(STD_ERROR_HANDLE)))
        return 1;
    for (i = 0; i < g_fake_n; i++)
        if (h == g_fake[i].h) return 1;
    return 0;
}

static int is_stdin_handle(HANDLE h)
{
    int i;
    if (h == GetStdHandle(STD_INPUT_HANDLE)) return 1;
    for (i = 0; i < g_fake_n; i++)
        if (h == g_fake[i].h) return g_fake[i].in;
    return 0;
}

static void remember(HANDLE h, int in)
{
    if (g_fake_n < 16) { g_fake[g_fake_n].h = h; g_fake[g_fake_n].in = in; g_fake_n++; }
}

/* libuv opens CONOUT$/CONIN$ directly; hand back our pipe ends instead */
static HANDLE fake_open_console(const WCHAR *name)
{
    HANDLE base;
    HANDLE dup = INVALID_HANDLE_VALUE;
    if (!name) return INVALID_HANDLE_VALUE;
    if (!_wcsicmp(name, L"CONOUT$") || !_wcsicmp(name, L"CONOUT"))
        base = GetStdHandle(STD_OUTPUT_HANDLE);
    else if (!_wcsicmp(name, L"CONIN$") || !_wcsicmp(name, L"CONIN"))
        base = GetStdHandle(STD_INPUT_HANDLE);
    else
        return INVALID_HANDLE_VALUE;
    if (!base || base == INVALID_HANDLE_VALUE) return INVALID_HANDLE_VALUE;
    if (!DuplicateHandle(GetCurrentProcess(), base, GetCurrentProcess(), &dup,
                         0, FALSE, DUPLICATE_SAME_ACCESS))
        return INVALID_HANDLE_VALUE;
    remember(dup, base == GetStdHandle(STD_INPUT_HANDLE));
    return dup;
}

static HANDLE WINAPI fake_CreateFileW(LPCWSTR name, DWORD access, DWORD share,
                                      LPSECURITY_ATTRIBUTES sa, DWORD disp,
                                      DWORD flags, HANDLE tmpl)
{
    HANDLE h;
    if (disp == OPEN_EXISTING && access != 0 && name &&
        (!_wcsicmp(name, L"CONOUT$") || !_wcsicmp(name, L"CONIN$"))) {
        h = fake_open_console(name);
        dbg("CreateFileW %ls -> %p", name, (void*)h);
        if (h != INVALID_HANDLE_VALUE) return h;
    }
    return real_CreateFileW(name, access, share, sa, disp, flags, tmpl);
}

static HANDLE WINAPI fake_CreateFileA(LPCSTR name, DWORD access, DWORD share,
                                      LPSECURITY_ATTRIBUTES sa, DWORD disp,
                                      DWORD flags, HANDLE tmpl)
{
    WCHAR w[64];
    if (name && (!_stricmp(name, "CONOUT$") || !_stricmp(name, "CONIN$")) &&
        MultiByteToWideChar(CP_ACP, 0, name, -1, w, 64) > 0) {
        HANDLE h = fake_open_console(w);
        if (h != INVALID_HANDLE_VALUE) return h;
    }
    return real_CreateFileA(name, access, share, sa, disp, flags, tmpl);
}

static DWORD WINAPI fake_type(HANDLE h)
{
    if (is_ours(h)) return FILE_TYPE_CHAR;
    return real_GetFileType(h);
}

static BOOL WINAPI fake_mode(HANDLE h, LPDWORD m)
{
    if (is_ours(h)) { *m = ENABLE_PROCESSED_INPUT | ENABLE_LINE_INPUT |
                           ENABLE_ECHO_INPUT | VT_FLAG; dbg("mode h=%p", (void*)h); return TRUE; }
    return real_GetConsoleMode(h, m);
}

static BOOL WINAPI fake_set_mode(HANDLE h, DWORD m)
{
    if (is_ours(h)) { dbg("setmode h=%p m=%lu", (void*)h, (unsigned long)m); return TRUE; }
    return real_SetConsoleMode(h, m);
}

static BOOL WINAPI fake_sbi(HANDLE h, PCONSOLE_SCREEN_BUFFER_INFO bi)
{
    if (is_ours(h)) {
        int cols = g_cols, rows = g_rows;
        /* The bridge keeps the live size in a shared mapping; prefer it over the
           COLUMNS/LINES the process started with so a resize is visible here too. */
        size_attach();
        if (g_size_view) { cols = g_size_view[0]; rows = g_size_view[1]; }
        if (cols < 1) cols = 80;
        if (rows < 1) rows = 24;
        dbg("sbi h=%p %dx%d", (void*)h, cols, rows);
        memset(bi, 0, sizeof(*bi));
        bi->dwSize.X = (SHORT)cols;
        bi->dwSize.Y = (SHORT)rows;
        bi->dwCursorPosition.X = 0;
        bi->dwCursorPosition.Y = 0;
        bi->wAttributes = 0x07;
        bi->srWindow.Left = 0;
        bi->srWindow.Top = 0;
        bi->srWindow.Right = (SHORT)(cols - 1);
        bi->srWindow.Bottom = (SHORT)(rows - 1);
        bi->dwMaximumWindowSize.X = (SHORT)cols;
        bi->dwMaximumWindowSize.Y = (SHORT)rows;
        return TRUE;
    }
    return real_GetConsoleScreenBufferInfo(h, bi);
}

static BOOL WINAPI fake_ci(HANDLE h, PCONSOLE_CURSOR_INFO ci)
{
    if (is_ours(h)) { dbg("gci h=%p", (void*)h); ci->dwSize = 25; ci->bVisible = TRUE; return TRUE; }
    return real_GetConsoleCursorInfo(h, ci);
}

static BOOL WINAPI fake_set_ci(HANDLE h, const CONSOLE_CURSOR_INFO *ci)
{
    if (is_ours(h)) return TRUE;
    return real_SetConsoleCursorInfo(h, ci);
}

static BOOL WINAPI fake_nevents(HANDLE h, LPDWORD n)
{
    if (is_ours(h)) {
        if (is_stdin_handle(h)) { *n = 1; return TRUE; }
        return FALSE;
    }
    return real_GetNumberOfConsoleInputEvents(h, n);
}

/* ---- console I/O over the pipes ---- */

typedef BOOL (WINAPI *PFN_WriteConsoleW2)(HANDLE, const WCHAR *, DWORD, LPDWORD, LPVOID);
typedef BOOL (WINAPI *PFN_WriteConsoleA2)(HANDLE, const CHAR *, DWORD, LPDWORD, LPVOID);
typedef BOOL (WINAPI *PFN_ReadConsoleW2)(HANDLE, LPVOID, DWORD, LPDWORD, LPVOID);
typedef BOOL (WINAPI *PFN_ReadConsoleA2)(HANDLE, LPVOID, DWORD, LPDWORD, LPVOID);
typedef BOOL (WINAPI *PFN_ReadConsoleInputW2)(HANDLE, PINPUT_RECORD, DWORD, LPDWORD);
typedef BOOL (WINAPI *PFN_WriteConsoleInputW2)(HANDLE, const INPUT_RECORD *, DWORD, LPDWORD);

static PFN_WriteConsoleW2 real_WriteConsoleW;
static PFN_WriteConsoleA2 real_WriteConsoleA;
static PFN_ReadConsoleW2 real_ReadConsoleW;
static PFN_ReadConsoleA2 real_ReadConsoleA;
static PFN_ReadConsoleInputW2 real_ReadConsoleInputW;
static PFN_WriteConsoleInputW2 real_WriteConsoleInputW;

static BOOL WINAPI fake_write_w(HANDLE h, const WCHAR *buf, DWORD len, LPDWORD written, LPVOID rsv)
{
    DWORD n = 0;
    char *utf8;
    int bytes;
    if (!is_ours(h)) return real_WriteConsoleW(h, buf, len, written, rsv);
    utf8 = (char *)malloc((size_t)len * 4 + 4);
    if (!utf8) return FALSE;
    bytes = WideCharToMultiByte(CP_UTF8, 0, buf, (int)len, utf8, (int)len * 4 + 4, NULL, NULL);
    if (bytes > 0 && !WriteFile(h, utf8, (DWORD)bytes, &n, NULL)) n = 0;
    free(utf8);
    if (written) *written = (n ? len : 0);
    return n > 0;
}

static BOOL WINAPI fake_write_a(HANDLE h, const CHAR *buf, DWORD len, LPDWORD written, LPVOID rsv)
{
    DWORD n = 0;
    if (!is_ours(h)) return real_WriteConsoleA(h, buf, len, written, rsv);
    if (!WriteFile(h, buf, len, &n, NULL)) return FALSE;
    if (written) *written = n;
    return TRUE;
}

static BOOL WINAPI fake_read_w(HANDLE h, LPVOID buf, DWORD nchars, LPDWORD nread, LPVOID rsv)
{
    char tmp[4096];
    DWORD got = 0;
    int chars;
    if (!is_ours(h)) return real_ReadConsoleW(h, buf, nchars, nread, rsv);
    if (!ReadFile(h, tmp, sizeof(tmp), &got, NULL)) return FALSE;
    if (!got) { if (nread) *nread = 0; return TRUE; }
    chars = MultiByteToWideChar(CP_UTF8, 0, tmp, (int)got, (WCHAR *)buf, (int)nchars);
    if (chars <= 0) chars = MultiByteToWideChar(CP_ACP, 0, tmp, (int)got, (WCHAR *)buf, (int)nchars);
    if (nread) *nread = (chars > 0) ? (DWORD)chars : 0;
    return TRUE;
}

static BOOL WINAPI fake_read_a(HANDLE h, LPVOID buf, DWORD nchars, LPDWORD nread, LPVOID rsv)
{
    DWORD got = 0;
    if (!is_ours(h)) return real_ReadConsoleA(h, buf, nchars, nread, rsv);
    if (!ReadFile(h, buf, nchars, &got, NULL)) return FALSE;
    if (nread) *nread = got;
    return TRUE;
}

/* ---- console input emulation ----
 * libuv raw mode arms RegisterWaitForSingleObject on the tty handle, then calls
 * GetNumberOfConsoleInputEvents / ReadConsoleInputW on the loop thread. A pipe is not a
 * waitable object, and reading it blocks the loop. So the wait is redirected to an event
 * that a reader thread signals, and the fake console calls only touch this buffer.
 */
#define INBUF 16384
static HANDLE g_reader_pipe;
static HANDLE g_in_event;
static CRITICAL_SECTION g_in_lock;
static int g_in_lock_ok;
static wchar_t g_inbuf[INBUF];       /* decoded UTF-16 code units */
static int g_in_len, g_in_pos;

static unsigned int g_utf8_cp;
static int g_utf8_need;

static int in_avail(void) { return g_in_len - g_in_pos; }

static void in_push(wchar_t ch)
{
    if (g_in_len < INBUF) g_inbuf[g_in_len++] = ch;
}

static void in_push_cp(unsigned int cp)
{
    if (cp <= 0xFFFF) {
        in_push((wchar_t)cp);
    } else {
        cp -= 0x10000;
        in_push((wchar_t)(0xD800 + (cp >> 10)));
        in_push((wchar_t)(0xDC00 + (cp & 0x3FF)));
    }
}

/* Decode UTF-8 from the pipe into UTF-16: IMEs (pinyin) and pasted Unicode text send
   multi-byte sequences, which libuv converts back from the UnicodeChar fields. */
static void in_decode(const unsigned char *b, DWORD n)
{
    DWORD i;
    for (i = 0; i < n; i++) {
        unsigned char c = b[i];
        if (!g_utf8_need) {
            if (c < 0x80) in_push((wchar_t)c);
            else if ((c & 0xE0) == 0xC0) { g_utf8_cp = c & 0x1F; g_utf8_need = 1; }
            else if ((c & 0xF0) == 0xE0) { g_utf8_cp = c & 0x0F; g_utf8_need = 2; }
            else if ((c & 0xF8) == 0xF0) { g_utf8_cp = c & 0x07; g_utf8_need = 3; }
            else in_push(L'?');
        } else if ((c & 0xC0) == 0x80) {
            g_utf8_cp = (g_utf8_cp << 6) | (c & 0x3F);
            if (--g_utf8_need == 0) { in_push_cp(g_utf8_cp); g_utf8_cp = 0; }
        } else {
            g_utf8_need = 0;
            g_utf8_cp = 0;
            in_push(L'?');
        }
    }
}

/* ---- terminal replies on the way in ---------------------------------------
 * The terminal answers the application's queries (cursor position, device
 * attributes, colours, ...). Those bytes arrive on the same stream as the keyboard
 * and a TUI renders them as text when it is not expecting them, so they are dropped
 * here: CSI ... R / CSI ... c replies, DCS strings, OSC strings, and pointer *hover*
 * reports. Everything else - keyboard, clicks, drags, wheel, paste markers - passes
 * through byte for byte. This used to live in bridge.exe, which had to pump the
 * bytes to see them; now the child inherits the pty and this thread is the only
 * reader, so the filter works on the bytes it decodes anyway.
 *
 * VTTY_KEEP_REPLIES=1 disables the reply filter, VTTY_KEEP_MOTION=1 the hover one.
 */
static int rp_state, rp_len;
static char rp_buf[256];
static int g_filter = 1;
static int g_drop_motion = 1;
/* How long a partial sequence may sit before it is handed over (see filter_flush). */
#define FILTER_IDLE_FLUSH_MS 30

static int filter_replies(const unsigned char *in, int n, unsigned char *out)
{
    int i, o = 0;

    for (i = 0; i < n; i++) {
        unsigned char c = in[i];
        switch (rp_state) {
        case 0:                                   /* idle */
            if (c == 27) rp_state = 1;
            else out[o++] = c;
            break;
        case 1:                                   /* after a lone ESC */
            if (c == '[') { rp_state = 2; rp_len = 0; }        /* maybe CSI reply/mouse */
            else if (c == ']') { rp_state = 4; rp_len = 0; }   /* OSC reply: drop */
            else if (c == 'P') { rp_state = 5; rp_len = 0; }   /* DCS reply: drop */
            else { out[o++] = 27; out[o++] = c; rp_state = 0; } /* an Alt/ESC key combo */
            break;
        case 2:                                   /* inside CSI: ESC [ ... final */
            if (c >= 0x40 && c <= 0x7e) {
                int keep = (c != 'R' && c != 'c');   /* DSR / DA answers are replies too */
                if (keep && rp_len > 1 && rp_buf[0] == '<' && g_drop_motion) {
                    /* ESC [ < b ; x ; y M/m - motion bit plus button code 3 means the
                       pointer only moved, which a terminal streams once ?1003h is on
                       and any non-mouse-aware prompt would print as text. Clicks,
                       drags and wheel events keep their button code and pass. */
                    char params[16];
                    int k, button;
                    for (k = 0; k < rp_len && k < (int)sizeof(params) - 1; k++)
                        params[k] = rp_buf[k];
                    params[k] = 0;
                    button = atoi(params + 1);
                    if ((button & 32) && (button & 3) == 3) {
                        keep = 0;
                        dbg("dropped hover report (button %d)", button);
                    }
                }
                if (keep) {
                    int k;
                    out[o++] = 27;
                    out[o++] = '[';
                    for (k = 0; k < rp_len; k++) out[o++] = (unsigned char)rp_buf[k];
                    out[o++] = c;
                } else if (c == 'R' || c == 'c') {
                    dbg("dropped CSI reply (final '%c')", c);
                }
                rp_state = 0;
                rp_len = 0;
            } else if (rp_len < (int)sizeof(rp_buf)) {
                rp_buf[rp_len++] = (char)c;
            } else {
                rp_state = 0;
                rp_len = 0;
            }
            break;
        case 4:                                   /* inside OSC: drop until BEL or ST */
            if (c == 7) { dbg("dropped OSC reply"); rp_state = 0; }
            else if (c == 27) rp_state = 6;
            break;
        case 6:                                   /* OSC saw ESC: ST? */
            if (c == '\\') { dbg("dropped OSC reply"); rp_state = 0; }
            else rp_state = 4;
            break;
        case 5:                                   /* inside DCS: drop until ST */
            if (c == 27) rp_state = 7;
            break;
        default:                                  /* DCS saw ESC: ST? */
            rp_state = (c == '\\') ? 0 : 5;
            break;
        }
    }
    return o;
}

/* Emit whatever the filter is holding on to. A reply always starts ESC plus at least
   one more byte, so a lone ESC can only be the Escape key - but the filter waits for
   that second byte, and a keypress never sends one. Called on a short idle timeout. */
static int filter_flush(unsigned char *out)
{
    int o = 0;

    /* A bare ESC is settled by silence - nothing can follow it, so it is the Escape key.
       A CSI that has not seen its final byte is handed over as it arrived. An OSC/DCS is
       left alone: its terminator may just be a few milliseconds late, and dropping its
       state here would let the payload through as if it had been typed. */
    if (rp_state == 1) {
        out[o++] = 27;
        rp_state = 0;
    } else if (rp_state == 2) {
        int k;
        out[o++] = 27;
        out[o++] = '[';
        for (k = 0; k < rp_len; k++) out[o++] = (unsigned char)rp_buf[k];
        rp_state = 0;
        rp_len = 0;
    }
    return o;
}

/* A partial sequence whose meaning is settled by silence: only a lone ESC (the Escape
   key) and a CSI missing its final byte. OSC/DCS never time out. */
static int in_wants_timeout(void) { return rp_state == 1 || rp_state == 2; }

static void in_deliver(const unsigned char *b, DWORD n)
{
    if (n == 0) return;
    if (g_in_lock_ok) EnterCriticalSection(&g_in_lock);
    in_decode(b, n);
    SetEvent(g_in_event);
    if (g_in_lock_ok) LeaveCriticalSection(&g_in_lock);
}

/* Read stdin, filter it, decode it, wake the consumer.
 *
 * A blocking ReadFile is the cheap way to wait for input, but it cannot also time a
 * pending bare ESC out, so the loop only turns into a PeekNamedPipe poll while the
 * filter holds something that silence would settle - that is a few milliseconds per
 * Escape key, and no wakeups at all the rest of the time. */
static DWORD WINAPI reader_thread(LPVOID p)
{
    unsigned char tmp[4096];
    unsigned char out[sizeof(tmp) * 2];
    DWORD n = 0;
    DWORD last_activity = GetTickCount();
    int block = 1;
    (void)p;

    for (;;) {
        if (!block) {
            DWORD avail = 0;
            if (!PeekNamedPipe(g_reader_pipe, NULL, 0, NULL, &avail, NULL)) {
                block = 1;                    /* not a pipe: no idle timeouts */
                continue;
            }
            if (avail == 0) {
                if (GetTickCount() - last_activity >= FILTER_IDLE_FLUSH_MS) {
                    int flushed = filter_flush(out);
                    if (flushed > 0) {
                        dbg("idle flush: %d bytes", flushed);
                        in_deliver(out, (DWORD)flushed);
                        last_activity = GetTickCount();
                    }
                    block = !in_wants_timeout();
                } else {
                    Sleep(2);
                }
                continue;
            }
        }
        if (!ReadFile(g_reader_pipe, tmp, sizeof(tmp), &n, NULL) || n == 0) {
            dbg("reader stop n=%lu err=%lu", (unsigned long)n, (unsigned long)GetLastError());
            break;
        }
        last_activity = GetTickCount();
        {
            int kept = (int)n;
            static int in_logged, out_logged;
            if (g_filter) kept = filter_replies(tmp, (int)n, out);
            /* keep polling while the filter is holding something silence would settle */
            block = g_filter ? !in_wants_timeout() : 1;
            if (in_logged < 40) {
                int k, at = 0;
                char hex[3 * 48 + 4];
                for (k = 0; k < (int)n && k < 44; k++)
                    at += _snprintf(hex + at, sizeof(hex) - at, "%02x ", tmp[k]);
                dbg("input %lu bytes: %s (state %d)", (unsigned long)n, hex, rp_state);
                in_logged++;
            }
            if (kept > 0 && out_logged < 40) {
                int k, at = 0;
                char hex[3 * 64 + 4];
                for (k = 0; k < kept && k < 48; k++)
                    at += _snprintf(hex + at, sizeof(hex) - at, "%02x ", out[k]);
                dbg("deliver %d bytes: %s", kept, hex);
                out_logged++;
            }
            in_deliver(g_filter ? out : tmp, (DWORD)kept);
        }
    }
    return 0;
}

/* When nothing is typed, libuv sits in RegisterWaitForSingleObject and would never see
   a size change, so poll the shared block and wake the wait when it moves. */
static DWORD WINAPI size_watch_thread(LPVOID p)
{
    (void)p;
    for (;;) {
        Sleep(300);
        size_attach();
        { static int once; if (!once) { dbg("size view=%p cols=%d", (void*)g_size_view, g_size_view ? g_size_view[0] : -1); once = 1; } }
        if (g_size_view && (g_size_view[0] != g_last_cols || g_size_view[1] != g_last_rows)) {
            dbg("size watch: %dx%d -> wake", g_size_view[0], g_size_view[1]);
            SetEvent(g_in_event);
        }
    }
    return 0;
}

static void in_setup(void)
{
    HANDLE pipe = GetStdHandle(STD_INPUT_HANDLE);

    if (!pipe || pipe == INVALID_HANDLE_VALUE || g_reader_pipe) return;
    if (!DuplicateHandle(GetCurrentProcess(), pipe, GetCurrentProcess(), &g_reader_pipe,
                         0, FALSE, DUPLICATE_SAME_ACCESS))
        return;
    g_in_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!g_in_event) return;
    remember(g_in_event, 1);
    InitializeCriticalSection(&g_in_lock);
    g_in_lock_ok = 1;
    if (getenv("VTTY_KEEP_REPLIES")) g_filter = 0;
    if (getenv("VTTY_KEEP_MOTION")) g_drop_motion = 0;
    CloseHandle(CreateThread(NULL, 0, reader_thread, NULL, 0, NULL));
    CloseHandle(CreateThread(NULL, 0, size_watch_thread, NULL, 0, NULL));
    dbg("in_setup pipe=%p event=%p", (void *)g_reader_pipe, (void *)g_in_event);
}

static BOOL WINAPI fake_read_input_w(HANDLE h, PINPUT_RECORD buf, DWORD len, LPDWORD nread)
{
    DWORD n = 0;

    if (!is_ours(h) || !is_stdin_handle(h))
        return real_ReadConsoleInputW(h, buf, len, nread);

    if (g_in_lock_ok) EnterCriticalSection(&g_in_lock);

    /* libuv turns WINDOW_BUFFER_SIZE_EVENT into a Node "resize" event; without it the
       application never notices that the window changed size */
    size_attach();
    if (g_size_view && (g_size_view[0] != g_last_cols || g_size_view[1] != g_last_rows) &&
        n < len) {
        INPUT_RECORD *w = &buf[n];
        memset(w, 0, sizeof(*w));
        w->EventType = WINDOW_BUFFER_SIZE_EVENT;
        w->Event.WindowBufferSizeEvent.dwSize.X = (SHORT)g_size_view[0];
        w->Event.WindowBufferSizeEvent.dwSize.Y = (SHORT)g_size_view[1];
        g_last_cols = g_size_view[0];
        g_last_rows = g_size_view[1];
        dbg("emit WINDOW_BUFFER_SIZE_EVENT %dx%d", g_last_cols, g_last_rows);
        n++;
    }

    /* one record per decoded UTF-16 unit, key-down only: libuv ignores releases and
       may ask for a single record at a time */
    while (n < len && in_avail() > 0) {
        wchar_t c = g_inbuf[g_in_pos++];
        INPUT_RECORD *r = &buf[n];
        memset(r, 0, sizeof(*r));
        r->EventType = KEY_EVENT;
        r->Event.KeyEvent.bKeyDown = TRUE;
        r->Event.KeyEvent.wRepeatCount = 1;
        r->Event.KeyEvent.wVirtualKeyCode =
            (WORD)((c == L'\r' || c == L'\n') ? VK_RETURN
                  : (c < 0x80 ? (VkKeyScanW(c) & 0xff) : 0));
        r->Event.KeyEvent.uChar.UnicodeChar = c;
        n++;
    }
    if (in_avail() == 0) { g_in_pos = g_in_len = 0; ResetEvent(g_in_event); }
    if (g_in_lock_ok) LeaveCriticalSection(&g_in_lock);

    if (nread) *nread = n;
    return TRUE;
}

/* libuv arms RegisterWaitForSingleObject on the tty handle; a pipe is not waitable,
   so hand the wait our event instead */
static BOOL WINAPI fake_register_wait(PHANDLE ph, HANDLE h, WAITORTIMERCALLBACK cb,
                                      PVOID ctx, ULONG ms, ULONG flags)
{
    if (g_in_event && is_stdin_handle(h)) h = g_in_event;
    dbg("regwait h=%p -> %p", (void*)h, (void*)g_in_event);
    return real_RegisterWaitForSingleObject(ph, h, cb, ctx, ms, flags);
}

/* uv__tty_read_stop pushes a dummy event to wake the wait; honour it */
static BOOL WINAPI fake_write_input_w(HANDLE h, const INPUT_RECORD *rec, DWORD len,
                                      LPDWORD written)
{
    (void)h; (void)rec;
    if (g_in_event) SetEvent(g_in_event);
    if (written) *written = len;
    return TRUE;
}

/* libuv duplicates fd 0-2 handles; remember the copies as ours */
static BOOL WINAPI fake_dup(HANDLE sp, HANDLE src, HANDLE dp, LPHANDLE dst, DWORD access,
                            BOOL inherit, DWORD options)
{
    BOOL ok = real_DuplicateHandle(sp, src, dp, dst, access, inherit, options);
    if (ok && dst && is_ours(src)) remember(*dst, is_stdin_handle(src));
    return ok;
}

/* ---- IAT patching (same approach as vtcon) ---- */
static int g_patched;

static void patch_slot(PVOID *slot, PVOID target, PVOID repl)
{
    DWORD old;
    if (*slot != target) return;
    if (!VirtualProtect(slot, sizeof(PVOID), PAGE_READWRITE, &old)) return;
    *slot = repl;
    VirtualProtect(slot, sizeof(PVOID), old, &old);
    g_patched++;
}

static void patch_module(HMODULE mod)
{
    BYTE *base = (BYTE *)mod;
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)base;
    IMAGE_NT_HEADERS *nt;
    IMAGE_DATA_DIRECTORY dir;
    IMAGE_IMPORT_DESCRIPTOR *imp;

    if (!base || dos->e_magic != IMAGE_DOS_SIGNATURE) return;
    nt = (IMAGE_NT_HEADERS *)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return;
    dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress) return;

    for (imp = (IMAGE_IMPORT_DESCRIPTOR *)(base + dir.VirtualAddress); imp->Name; imp++) {
        IMAGE_THUNK_DATA *orig, *thunk;
        if (!imp->FirstThunk) continue;
        orig = (IMAGE_THUNK_DATA *)(base + (imp->OriginalFirstThunk ? imp->OriginalFirstThunk
                                                                    : imp->FirstThunk));
        thunk = (IMAGE_THUNK_DATA *)(base + imp->FirstThunk);
        for (; orig->u1.AddressOfData; orig++, thunk++) {
            IMAGE_IMPORT_BY_NAME *nm;
            const char *name;
            if (IMAGE_SNAP_BY_ORDINAL(orig->u1.Ordinal)) continue;
            nm = (IMAGE_IMPORT_BY_NAME *)(base + orig->u1.AddressOfData);
            name = (const char *)nm->Name;
            if (!strcmp(name, "GetFileType"))
                patch_slot((PVOID *)&thunk->u1.Function, (PVOID)real_GetFileType, (PVOID)fake_type);
            else if (!strcmp(name, "GetConsoleMode"))
                patch_slot((PVOID *)&thunk->u1.Function, (PVOID)real_GetConsoleMode, (PVOID)fake_mode);
            else if (!strcmp(name, "SetConsoleMode"))
                patch_slot((PVOID *)&thunk->u1.Function, (PVOID)real_SetConsoleMode, (PVOID)fake_set_mode);
            else if (!strcmp(name, "GetConsoleScreenBufferInfo"))
                patch_slot((PVOID *)&thunk->u1.Function, (PVOID)real_GetConsoleScreenBufferInfo, (PVOID)fake_sbi);
            else if (!strcmp(name, "GetConsoleCursorInfo"))
                patch_slot((PVOID *)&thunk->u1.Function, (PVOID)real_GetConsoleCursorInfo, (PVOID)fake_ci);
            else if (!strcmp(name, "SetConsoleCursorInfo"))
                patch_slot((PVOID *)&thunk->u1.Function, (PVOID)real_SetConsoleCursorInfo, (PVOID)fake_set_ci);
            else if (!strcmp(name, "GetNumberOfConsoleInputEvents"))
                patch_slot((PVOID *)&thunk->u1.Function, (PVOID)real_GetNumberOfConsoleInputEvents, (PVOID)fake_nevents);
            else if (!strcmp(name, "WriteConsoleW"))
                patch_slot((PVOID *)&thunk->u1.Function, (PVOID)real_WriteConsoleW, (PVOID)fake_write_w);
            else if (!strcmp(name, "WriteConsoleA"))
                patch_slot((PVOID *)&thunk->u1.Function, (PVOID)real_WriteConsoleA, (PVOID)fake_write_a);
            else if (!strcmp(name, "ReadConsoleW"))
                patch_slot((PVOID *)&thunk->u1.Function, (PVOID)real_ReadConsoleW, (PVOID)fake_read_w);
            else if (!strcmp(name, "ReadConsoleA"))
                patch_slot((PVOID *)&thunk->u1.Function, (PVOID)real_ReadConsoleA, (PVOID)fake_read_a);
            else if (!strcmp(name, "ReadConsoleInputW"))
                patch_slot((PVOID *)&thunk->u1.Function, (PVOID)real_ReadConsoleInputW, (PVOID)fake_read_input_w);
            else if (!strcmp(name, "WriteConsoleInputW"))
                patch_slot((PVOID *)&thunk->u1.Function, (PVOID)real_WriteConsoleInputW, (PVOID)fake_write_input_w);
            else if (!strcmp(name, "CreateFileW"))
                patch_slot((PVOID *)&thunk->u1.Function, (PVOID)real_CreateFileW, (PVOID)fake_CreateFileW);
            else if (!strcmp(name, "CreateFileA"))
                patch_slot((PVOID *)&thunk->u1.Function, (PVOID)real_CreateFileA, (PVOID)fake_CreateFileA);
            else if (!strcmp(name, "RegisterWaitForSingleObject"))
                patch_slot((PVOID *)&thunk->u1.Function, (PVOID)real_RegisterWaitForSingleObject,
                           (PVOID)fake_register_wait);
            else if (!strcmp(name, "DuplicateHandle"))
                patch_slot((PVOID *)&thunk->u1.Function, (PVOID)real_DuplicateHandle, (PVOID)fake_dup);
        }
    }
}

static void patch_all(void)
{
    HANDLE snap;
    MODULEENTRY32 me;
    snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
    if (snap == INVALID_HANDLE_VALUE) { patch_module(GetModuleHandleW(NULL)); return; }
    me.dwSize = sizeof(me);
    if (Module32First(snap, &me)) do { patch_module((HMODULE)me.modBaseAddr); } while (Module32Next(snap, &me));
    CloseHandle(snap);
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID rsv)
{
    (void)rsv;
    if (reason == DLL_PROCESS_ATTACH) {
        char *c;
        DisableThreadLibraryCalls(inst);
        c = getenv("COLUMNS"); if (c) g_cols = atoi(c);
        c = getenv("LINES");   if (c) g_rows = atoi(c);
        if (g_cols < 1) g_cols = 80;
        if (g_rows < 1) g_rows = 24;

        real_GetFileType = (PFN_GetFileType)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "GetFileType");
        real_GetConsoleMode = (PFN_GetConsoleMode)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "GetConsoleMode");
        real_SetConsoleMode = (PFN_SetConsoleMode)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "SetConsoleMode");
        real_GetConsoleScreenBufferInfo = (PFN_GetConsoleScreenBufferInfo)GetProcAddress(
            GetModuleHandleW(L"kernel32.dll"), "GetConsoleScreenBufferInfo");
        real_GetConsoleCursorInfo = (PFN_GetConsoleCursorInfo)GetProcAddress(
            GetModuleHandleW(L"kernel32.dll"), "GetConsoleCursorInfo");
        real_SetConsoleCursorInfo = (PFN_SetConsoleCursorInfo)GetProcAddress(
            GetModuleHandleW(L"kernel32.dll"), "SetConsoleCursorInfo");
        real_GetNumberOfConsoleInputEvents = (PFN_GetNumberOfConsoleInputEvents)GetProcAddress(
            GetModuleHandleW(L"kernel32.dll"), "GetNumberOfConsoleInputEvents");
        real_WriteConsoleW = (PFN_WriteConsoleW2)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "WriteConsoleW");
        real_WriteConsoleA = (PFN_WriteConsoleA2)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "WriteConsoleA");
        real_ReadConsoleW = (PFN_ReadConsoleW2)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "ReadConsoleW");
        real_ReadConsoleA = (PFN_ReadConsoleA2)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "ReadConsoleA");
        real_ReadConsoleInputW = (PFN_ReadConsoleInputW2)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "ReadConsoleInputW");
        real_WriteConsoleInputW = (PFN_WriteConsoleInputW2)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "WriteConsoleInputW");
        real_CreateFileW = (PFN_CreateFileW)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "CreateFileW");
        real_CreateFileA = (PFN_CreateFileA)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "CreateFileA");
        real_DuplicateHandle = (PFN_DuplicateHandle)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "DuplicateHandle");
        real_RegisterWaitForSingleObject = (PFN_RegisterWait)GetProcAddress(
            GetModuleHandleW(L"kernel32.dll"), "RegisterWaitForSingleObject");
        patch_all();
        in_setup();
        dbg("attach patched=%d cols=%d rows=%d", g_patched, g_cols, g_rows);
    }
    return TRUE;
}
