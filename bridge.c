/*
 * bridge.c - spawn a child with pipe stdio, inject spoof.dll, and copy bytes
 *            between the child's pipes and this process's own stdio.
 *
 * Run under mintty via:
 *   sh -c 'stty raw -echo; exec bridge.exe node app.js'
 * mintty renders the child's ANSI output natively and delivers keyboard input as
 * raw bytes, which is exactly what a TUI needs. spoof.dll makes the child's pipes
 * look like a console so it runs in its TUI mode.
 *
 * The window size is published to spoof.dll through a small shared mapping; it is
 * refreshed by asking the pty itself (`stty size`) rather than by querying the
 * terminal, because a query/reply round trip is fragile here: the reply can be
 * swallowed by whichever component happens to be parsing, or echoed into the pane.
 * Reading the pty's termios needs no cooperation from the terminal, and works from
 * a native process (it only reads, never writes, termios).
 *
 * Because the bridge no longer asks the terminal anything, every byte arriving on
 * stdin belongs to the child: terminal replies to the *child's* own queries (cursor
 * position, device attributes, colours) now reach it instead of being dropped.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <stdio.h>
#include <wchar.h>
#include <ctype.h>
#include <stdarg.h>
#include <string.h>

static wchar_t g_dll[MAX_PATH];

/* Opt-in diagnostics; never written to stderr, which is the terminal itself. */
static void dbg(const char *fmt, ...)
{
    char path[MAX_PATH];
    char dir[MAX_PATH];
    FILE *f;
    va_list ap;

    if (!getenv("VTTY_DEBUG")) return;
    if (!GetTempPathA(MAX_PATH, dir)) return;
    _snprintf(path, sizeof(path), "%sbridge-debug.log", dir);
    f = fopen(path, "a");
    if (!f) return;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}

static int dll_next_to_me(wchar_t *path, DWORD cap)
{
    DWORD n = GetModuleFileNameW(NULL, path, cap);
    DWORD i;
    if (n == 0 || n >= cap) return 0;
    for (i = n; i > 0; i--)
        if (path[i - 1] == L'\\' || path[i - 1] == L'/') { path[i] = 0; break; }
    wcsncat(path, L"spoof.dll", cap - wcslen(path) - 1);
    return 1;
}

static void build_cmdline(wchar_t *out, size_t cap, int argc, wchar_t **argv, int start)
{
    size_t n = 0;
    int i;
    out[0] = 0;
    for (i = start; i < argc; i++) {
        const wchar_t *s = argv[i];
        int need_quote = (s[0] == 0) || wcspbrk(s, L" \t\"") != NULL;
        if (i > start && n + 1 < cap) out[n++] = L' ';
        if (!need_quote) {
            while (*s && n + 1 < cap) out[n++] = *s++;
        } else {
            if (n + 1 < cap) out[n++] = L'"';
            while (*s && n + 2 < cap) {
                if (*s == L'"') out[n++] = L'\\';
                if (n + 1 < cap) out[n++] = *s++;
            }
            if (n + 1 < cap) out[n++] = L'"';
        }
    }
    if (n < cap) out[n] = 0;
}

static int inject(DWORD pid, const wchar_t *dll)
{
    size_t bytes = (wcslen(dll) + 1) * sizeof(wchar_t);
    HANDLE hp, th;
    void *remote;
    FARPROC load_lib = GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW");
    DWORD rc = 0;

    hp = OpenProcess(PROCESS_CREATE_THREAD | PROCESS_VM_OPERATION | PROCESS_VM_WRITE |
                     PROCESS_VM_READ, FALSE, pid);
    if (!hp) return 0;
    remote = VirtualAllocEx(hp, NULL, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!remote) { CloseHandle(hp); return 0; }
    if (!WriteProcessMemory(hp, remote, dll, bytes, NULL)) {
        VirtualFreeEx(hp, remote, 0, MEM_RELEASE); CloseHandle(hp); return 0;
    }
    th = CreateRemoteThread(hp, NULL, 0, (LPTHREAD_START_ROUTINE)load_lib, remote, 0, NULL);
    if (!th) { CloseHandle(hp); return 0; }
    WaitForSingleObject(th, 10000);
    GetExitCodeThread(th, &rc);
    CloseHandle(th);
    CloseHandle(hp);
    return rc != 0;
}

typedef struct { HANDLE in; HANDLE out; } CopyArgs;

/* ---- terminal size --------------------------------------------------------- */

static HANDLE g_size_map;
static int *g_size;                 /* [0]=cols [1]=rows, shared with spoof.dll */

/* `stty.exe` from the MSYS installation this shell came from. VTTY_STTY overrides. */
static int find_stty(wchar_t *out, DWORD cap)
{
    static const wchar_t *vars[] = { L"EXEPATH", L"MINGW_PREFIX", L"MSYSTEM_PREFIX" };
    const wchar_t *configured = _wgetenv(L"VTTY_STTY");
    int i;

    if (configured && configured[0] &&
        GetFileAttributesW(configured) != INVALID_FILE_ATTRIBUTES) {
        wcsncpy(out, configured, cap - 1);
        out[cap - 1] = 0;
        return 1;
    }
    /* EXEPATH is <git>\bin and MINGW_PREFIX is <git>/mingw64: both sit one level
       below the root that holds usr\bin\stty.exe. */
    for (i = 0; i < (int)(sizeof(vars) / sizeof(vars[0])); i++) {
        const wchar_t *prefix = _wgetenv(vars[i]);
        wchar_t root[MAX_PATH];
        wchar_t *slash;
        if (!prefix || !prefix[0]) continue;
        wcsncpy(root, prefix, MAX_PATH - 1);
        root[MAX_PATH - 1] = 0;
        slash = wcsrchr(root, L'\\');
        if (!slash) slash = wcsrchr(root, L'/');
        if (!slash) continue;
        *slash = 0;
        _snwprintf(out, cap, L"%ls\\usr\\bin\\stty.exe", root);
        out[cap - 1] = 0;
        if (GetFileAttributesW(out) != INVALID_FILE_ATTRIBUTES) return 1;
    }
    return 0;
}

/* Ask the pty for its size: `stty size` prints "rows cols". The child inherits our
   stdin (the pty) and nothing else - the handle list keeps our own pipes in. */
static int read_pty_size(int *cols, int *rows)
{
    wchar_t stty[MAX_PATH];
    wchar_t cmdline[MAX_PATH + 16];
    SECURITY_ATTRIBUTES sa;
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    HANDLE read_end = NULL, write_end = NULL;
    char buf[64];
    DWORD got = 0;
    int ok = 0;

    if (!find_stty(stty, MAX_PATH)) return 0;
    _snwprintf(cmdline, MAX_PATH + 16, L"\"%ls\" size", stty);
    cmdline[MAX_PATH + 15] = 0;

    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = NULL;
    sa.bInheritHandle = TRUE;
    if (!CreatePipe(&read_end, &write_end, &sa, 0)) return 0;
    SetHandleInformation(read_end, HANDLE_FLAG_INHERIT, 0);

    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    /* Our stdin is the pty: the child needs it to answer with the window size, and
       that is the only thing it should touch. */
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = write_end;
    si.hStdError = write_end;

    ZeroMemory(&pi, sizeof(pi));
    if (CreateProcessW(NULL, cmdline, NULL, NULL, TRUE,
                       CREATE_UNICODE_ENVIRONMENT, NULL, NULL, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(write_end);
        write_end = NULL;
        if (ReadFile(read_end, buf, sizeof(buf) - 1, &got, NULL) && got > 0) {
            int r = 0, c = 0;
            buf[got] = 0;
            if (sscanf(buf, "%d %d", &r, &c) == 2 && r > 0 && c > 0) {
                *rows = r;
                *cols = c;
                ok = 1;
            } else {
                dbg("stty size: unexpected output %s", buf);
            }
        }
        WaitForSingleObject(pi.hProcess, 2000);
        CloseHandle(pi.hProcess);
    } else {
        dbg("stty: CreateProcess failed %lu", GetLastError());
    }
    if (write_end) CloseHandle(write_end);
    CloseHandle(read_end);
    return ok;
}

/* Publish the size to spoof.dll (which reports it through the faked console API and
   turns a change into a WINDOW_BUFFER_SIZE_EVENT, i.e. the application's resize). The
   size file is still written for launchers that poll it. */
static void publish_size(int cols, int rows)
{
    const char *size_file;

    if (g_size) {
        g_size[0] = cols;
        g_size[1] = rows;
    }
    /* spoof.dll reads COLUMNS/LINES from the environment at load time, and the child
       inherits this process's environment, so keep it in step with the pty. */
    {
        char value[16];
        _snprintf(value, sizeof(value), "%d", cols);
        SetEnvironmentVariableA("COLUMNS", value);
        _snprintf(value, sizeof(value), "%d", rows);
        SetEnvironmentVariableA("LINES", value);
    }
    size_file = getenv("VTTY_SIZE_FILE");
    if (size_file) {
        FILE *f = fopen(size_file, "w");
        if (f) {
            fprintf(f, "%d %d\n", cols, rows);
            fclose(f);
        }
    }
    dbg("size: %dx%d", cols, rows);
}

/* COLUMNS/LINES from the shell give the starting value; the poller keeps it current. */
static void size_setup(DWORD pid)
{
    char name[64];
    int cols = 0, rows = 0;
    char *c = NULL, *r = NULL;
    char buf[64];

    _snprintf(name, sizeof(name), "Local\\vtty-size-%lu", (unsigned long)pid);
    g_size_map = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, 16, name);
    if (!g_size_map) return;
    g_size = (int *)MapViewOfFile(g_size_map, FILE_MAP_ALL_ACCESS, 0, 0, 16);

    if (!read_pty_size(&cols, &rows)) {
        /* No stty to ask: fall back to what the shell exported. */
        DWORD n = GetEnvironmentVariableA("COLUMNS", buf, sizeof(buf));
        if (n > 0 && n < sizeof(buf)) { buf[n] = 0; c = buf; cols = atoi(c); }
        n = GetEnvironmentVariableA("LINES", buf, sizeof(buf));
        if (n > 0 && n < sizeof(buf)) { buf[n] = 0; r = buf; rows = atoi(r); }
        (void)c;
        (void)r;
    }
    if (cols <= 0) cols = 80;
    if (rows <= 0) rows = 24;
    publish_size(cols, rows);
    dbg("size_setup: map=%p view=%p map_now=%dx%d published=%dx%d",
        (void *)g_size_map, (void *)g_size,
        g_size ? g_size[0] : -1, g_size ? g_size[1] : -1, cols, rows);
}

static DWORD WINAPI size_thread(LPVOID p)
{
    (void)p;
    for (;;) {
        int cols = 0, rows = 0;
        Sleep(500);
        if (!read_pty_size(&cols, &rows)) continue;
        if (g_size && g_size[0] == cols && g_size[1] == rows) continue;
        publish_size(cols, rows);
    }
    return 0;
}

/* ---- terminal replies on the way in --------------------------------------- */
/*
 * Some terminals answer queries the application makes (cursor position, device
 * attributes, XTVERSION ...). Those bytes reach the application as console input,
 * which a TUI renders as text when it is not expecting them, so CSI ... R / CSI ... c
 * replies and DCS strings are dropped here. Everything else, keyboard and mouse
 * included, passes through untouched. VTTY_KEEP_REPLIES=1 disables the filter for
 * applications that do handle their own replies.
 */
static int rp_state, rp_len;
static char rp_buf[256];
static int drop_motion = 1;      /* VTTY_KEEP_MOTION=1 keeps pointer-motion reports */
/* How long a partial sequence may sit before it is handed over (see filter_flush). */
#define FILTER_IDLE_FLUSH_MS 30

static int filter_replies(const char *in, int n, char *out)
{
    int i, o = 0;
    for (i = 0; i < n; i++) {
        char c = in[i];
        switch (rp_state) {
        case 0:
            if (c == 27) rp_state = 1;
            else out[o++] = c;
            break;
        case 1:                                   /* after ESC */
            if (c == '[') { rp_state = 2; rp_len = 0; }
            else if (c == 'P') { rp_state = 3; }  /* DCS: drop until ST */
            else if (c == ']') { rp_state = 5; }  /* OSC: drop until BEL or ST */
            else { out[o++] = 27; out[o++] = c; rp_state = 0; }
            break;
        case 2:                                   /* inside CSI */
            if (c >= 0x40 && c <= 0x7e) {
                int keep = (c != 'R' && c != 'c');   /* R = DSR, c = DA: replies */
                if (keep && drop_motion && rp_len > 1 && rp_buf[0] == '<') {
                    /* SGR mouse report: ESC [ < b ; x ; y M/m. The motion bit (32) is set
                       for pointer movement without a button, which a terminal sends in a
                       constant stream once ?1003h is on. Line-oriented prompts (readline
                       and friends) do not parse those and print them as text, and the
                       stream buries the ESC that cancels them, so movement is dropped
                       while clicks, releases and wheel events still get through. */
                    int button = atoi(rp_buf + 1);
                    /* Motion with no button held (code 3: hover) is the constant stream;
                       dragging (32..34, a button plus motion) stays a normal event. */
                    if ((button & 32) && (button & 3) == 3) {
                        keep = 0;
                        dbg("dropped hover report (button %d)", button);
                    }
                }
                if (keep) {
                    out[o++] = 27; out[o++] = '[';
                    for (int k = 0; k < rp_len; k++) out[o++] = rp_buf[k];
                    out[o++] = c;
                } else {
                    dbg("dropped CSI reply (final '%c', %d params)", c, rp_len);
                }
                rp_state = 0;
            } else if (rp_len < (int)sizeof(rp_buf)) {
                rp_buf[rp_len++] = c;
            } else {
                rp_state = 0;
            }
            break;
        case 3:                                   /* inside DCS: swallow everything */
            if (c == 27) rp_state = 4;
            break;
        case 5:                                   /* inside OSC */
            if (c == 7) { dbg("dropped OSC reply (BEL)"); rp_state = 0; rp_len = 0; }
            else if (c == 27) rp_state = 6;
            else if (rp_len < (int)sizeof(rp_buf)) rp_buf[rp_len++] = c;
            break;
        case 6:                                   /* OSC saw ESC: ST? */
            if (c == '\\') { dbg("dropped OSC reply (ST)"); rp_state = 0; rp_len = 0; }
            else rp_state = 5;
            break;
        default:                                  /* DCS saw ESC; look for backslash */
            rp_state = (c == '\\') ? 0 : 3;
            break;
        }
    }
    return o;
}

/* Emit whatever the filter is holding on to. A reply always starts ESC plus at least one
   more byte, so a lone ESC can only be the Escape key - but the filter waits for that
   second byte, and a keypress never sends one. Called on a short idle timeout. */
static int filter_flush(char *out)
{
    int o = 0;

    /* Only a bare ESC is settled by silence: nothing else can follow it, so it must be
       the Escape key. A partially received reply is *not* abandoned - its terminator may
       simply be a few milliseconds late, and dropping the header here would let the rest
       of the payload through as if it were typed text (that is exactly how OSC colour
       replies ended up in the editor). */
    if (rp_state == 1) {
        out[o++] = 27;
        rp_state = 0;
    }
    return o;
}

/* ---- byte pump ------------------------------------------------------------- */

static DWORD WINAPI copy_thread(LPVOID p)
{
    CopyArgs *a = (CopyArgs *)p;
    char buf[8192], out[sizeof(buf) * 2];
    DWORD n = 0, w = 0;
    int from_stdin = (a->in == GetStdHandle(STD_INPUT_HANDLE));
    int filter = from_stdin && !getenv("VTTY_KEEP_REPLIES");
    if (getenv("VTTY_KEEP_MOTION")) drop_motion = 0;

    if (from_stdin && filter) {
        /* Poll rather than block: a pending partial sequence has to be flushed once the
           input goes quiet, otherwise a bare ESC (the Escape key) is never handed over.
           WaitForSingleObject/HANDLE waitability is no help here - a pipe handle reports
           itself signaled even when there is nothing to read. */
        DWORD last_activity = GetTickCount();
        for (;;) {
            DWORD avail = 0, got = 0, kept;
            if (!PeekNamedPipe(a->in, NULL, 0, NULL, &avail, NULL)) {
                /* not a pipe (a real console): plain blocking read, no flushing */
                if (!ReadFile(a->in, buf, sizeof(buf), &n, NULL) || n == 0) break;
                kept = (DWORD)filter_replies(buf, (int)n, out);
                if (kept > 0 && !WriteFile(a->out, out, kept, &w, NULL)) break;
                continue;
            }
            if (avail > 0) {
                if (!ReadFile(a->in, buf, sizeof(buf), &got, NULL) || got == 0) break;
                last_activity = GetTickCount();
                {
                    static int in_logged;
                    if (in_logged < 40) {
                        int k;
                        char hex[3 * 48 + 4];
                        int at = 0;
                        for (k = 0; k < (int)got && k < 44; k++)
                            at += _snprintf(hex + at, sizeof(hex) - at, "%02x ", (unsigned char)buf[k]);
                        dbg("input %lu bytes: %s (state %d)", (unsigned long)got, hex, rp_state);
                        in_logged++;
                    }
                }
                kept = (DWORD)filter_replies(buf, (int)got, out);
                if (kept > 0) {
                    static int logged;
                    if (logged < 40) {
                        int k;
                        char hex[3 * 64 + 4];
                        int at = 0;
                        for (k = 0; k < (int)kept && k < 48; k++)
                            at += _snprintf(hex + at, sizeof(hex) - at, "%02x ", (unsigned char)out[k]);
                        dbg("deliver %lu bytes: %s", (unsigned long)kept, hex);
                        logged++;
                    }
                    if (!WriteFile(a->out, out, kept, &w, NULL)) break;
                }
                continue;
            }
            if (GetTickCount() - last_activity >= FILTER_IDLE_FLUSH_MS) {
                int flushed = filter_flush(out);
                if (flushed > 0) {
                    dbg("idle flush: %d bytes", flushed);
                    if (!WriteFile(a->out, out, (DWORD)flushed, &w, NULL)) break;
                    last_activity = GetTickCount();
                    continue;
                }
            }
            Sleep(2);
        }
    } else {
        while (ReadFile(a->in, buf, sizeof(buf), &n, NULL) && n > 0) {
            if (!WriteFile(a->out, buf, n, &w, NULL)) break;
        }
    }
    if (a->out != GetStdHandle(STD_OUTPUT_HANDLE)) CloseHandle(a->out);
    return 0;
}

int main(void)
{
    int argc = 0;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    wchar_t cmdline[32768];
    SECURITY_ATTRIBUTES sa;
    HANDLE in_r = NULL, in_w = NULL, out_r = NULL, out_w = NULL;
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    CopyArgs *a1, *a2;
    HANDLE t1, t2;

    if (argc < 2) {
        fwprintf(stderr, L"usage: bridge <command> [args...]\n");
        return 2;
    }
    if (!dll_next_to_me(g_dll, MAX_PATH) || GetFileAttributesW(g_dll) == INVALID_FILE_ATTRIBUTES) {
        fwprintf(stderr, L"bridge: spoof.dll not found next to the exe\n");
        return 2;
    }

    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = NULL;
    sa.bInheritHandle = TRUE;
    if (!CreatePipe(&in_r, &in_w, &sa, 128 * 1024)) return 2;
    if (!CreatePipe(&out_r, &out_w, &sa, 128 * 1024)) return 2;
    SetHandleInformation(in_w, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);

    /* Put the terminal into a known input state and throw away anything it still has
       queued: a previous program can leave mouse tracking on, and replies to queries it
       made can still be sitting in the pty. Those bytes belong to nobody - the child
       has not asked for them - and a TUI would just render them as text. */
    {
        static const char reset[] =
            "\x1b[?1000l\x1b[?1002l\x1b[?1003l\x1b[?1005l\x1b[?1006l\x1b[?1015l"
            "\x1b[?1004l\x1b[?2004l";
        DWORD w = 0;
        WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), reset, sizeof(reset) - 1, &w, NULL);
    }
    {
        HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
        char junk[512];
        int drained = 0, rounds;
        for (rounds = 0; rounds < 64; rounds++) {
            DWORD avail = 0, got = 0;
            if (!PeekNamedPipe(in, NULL, 0, NULL, &avail, NULL) || avail == 0) break;
            if (!ReadFile(in, junk, sizeof(junk), &got, NULL) || got == 0) break;
            drained += (int)got;
        }
        dbg("startup: discarded %d stale input bytes", drained);
    }

    build_cmdline(cmdline, 32768, argc, argv, 1);

    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = in_r;
    si.hStdOutput = out_w;
    si.hStdError = out_w;

    if (!CreateProcessW(NULL, cmdline, NULL, NULL, TRUE,
                        CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT, NULL, NULL, &si, &pi)) {
        fwprintf(stderr, L"bridge: CreateProcess failed (%lu)\n", (unsigned long)GetLastError());
        return 2;
    }
    size_setup(pi.dwProcessId);
    if (!inject(pi.dwProcessId, g_dll))
        fwprintf(stderr, L"bridge: injecting spoof.dll failed\n");
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    CloseHandle(in_r);
    CloseHandle(out_w);

    a1 = (CopyArgs *)malloc(sizeof(*a1));
    a2 = (CopyArgs *)malloc(sizeof(*a2));
    a1->in = GetStdHandle(STD_INPUT_HANDLE); a1->out = in_w;
    a2->in = out_r;                          a2->out = GetStdHandle(STD_OUTPUT_HANDLE);
    t1 = CreateThread(NULL, 0, copy_thread, a1, 0, NULL);
    t2 = CreateThread(NULL, 0, copy_thread, a2, 0, NULL);
    CloseHandle(CreateThread(NULL, 0, size_thread, NULL, 0, NULL));

    WaitForSingleObject(pi.hProcess, INFINITE);
    { DWORD code = 0; GetExitCodeProcess(pi.hProcess, &code); }
    TerminateThread(t1, 0);
    TerminateThread(t2, 0);
    CloseHandle(pi.hProcess);
    return 0;
}
