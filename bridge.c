/*
 * bridge.c - spawn a child with the terminal's stdio inherited, inject spoof.dll,
 *            and keep the child's idea of the window size up to date.
 *
 * Run under mintty via:
 *   sh -c 'stty raw -echo; exec bridge.exe node app.js'
 * mintty renders the child's ANSI output natively and delivers keyboard input as
 * raw bytes, which is exactly what a TUI needs. spoof.dll makes the inherited
 * handles look like a Windows console so the child runs in its TUI mode, and it
 * does the input-side work itself: UTF-8 decoding, key events, and dropping the
 * terminal's own replies (which a TUI would otherwise render as text).
 *
 * The bridge is deliberately dumb: it starts the process suspended so the DLL is in
 * place before the runtime looks at its stdio, publishes the pty size into a shared
 * mapping for the DLL, and waits. No pipes, no byte pumps - the child talks to the
 * pty directly, which is one less copy and one less state machine in the path.
 *
 * The window size is read from the pty itself (`stty size`) rather than by querying
 * the terminal, because a query/reply round trip is fragile here: the reply can be
 * swallowed by whichever component happens to be parsing, or echoed into the pane.
 * Reading the pty's termios needs no cooperation from the terminal, and works from
 * a native process (it only reads, never writes, termios).
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <stdio.h>
#include <wchar.h>
#include <stdarg.h>
#include <stdlib.h>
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

/* ---- standard handles ------------------------------------------------------ */

/* The child gets the pty itself; ours are only duplicates. Cygwin's handles are not
   necessarily inheritable, so the copies are made inheritable explicitly and the
   originals are left alone. */
static int dup_inherit(HANDLE src, HANDLE *dst)
{
    if (!src || src == INVALID_HANDLE_VALUE) return 0;
    return DuplicateHandle(GetCurrentProcess(), src, GetCurrentProcess(), dst,
                           0, TRUE, DUPLICATE_SAME_ACCESS) != 0;
}

static int inherit_std_handles(HANDLE *in, HANDLE *out, HANDLE *err)
{
    if (!dup_inherit(GetStdHandle(STD_INPUT_HANDLE), in) ||
        !dup_inherit(GetStdHandle(STD_OUTPUT_HANDLE), out)) {
        dbg("duplicating std handles failed: %lu", (unsigned long)GetLastError());
        return 0;
    }
    /* a child with no stderr of its own should not lose its diagnostics */
    if (!dup_inherit(GetStdHandle(STD_ERROR_HANDLE), err)) *err = *out;
    return 1;
}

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
   stdin (the pty) and nothing else. */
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
    char buf[64];

    _snprintf(name, sizeof(name), "Local\\vtty-size-%lu", (unsigned long)pid);
    g_size_map = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, 16, name);
    if (!g_size_map) return;
    g_size = (int *)MapViewOfFile(g_size_map, FILE_MAP_ALL_ACCESS, 0, 0, 16);

    if (!read_pty_size(&cols, &rows)) {
        /* No stty to ask: fall back to what the shell exported. */
        DWORD n = GetEnvironmentVariableA("COLUMNS", buf, sizeof(buf));
        if (n > 0 && n < sizeof(buf)) { buf[n] = 0; cols = atoi(buf); }
        n = GetEnvironmentVariableA("LINES", buf, sizeof(buf));
        if (n > 0 && n < sizeof(buf)) { buf[n] = 0; rows = atoi(buf); }
    }
    if (cols <= 0) cols = 80;
    if (rows <= 0) rows = 24;
    publish_size(cols, rows);
    dbg("size_setup: map=%p view=%p published=%dx%d",
        (void *)g_size_map, (void *)g_size, cols, rows);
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

int main(void)
{
    int argc = 0;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    wchar_t cmdline[32768];
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    HANDLE in_h = NULL, out_h = NULL, err_h = NULL;
    DWORD code = 0;

    if (argc < 2) {
        fwprintf(stderr, L"usage: bridge <command> [args...]\n");
        return 2;
    }
    if (!dll_next_to_me(g_dll, MAX_PATH) || GetFileAttributesW(g_dll) == INVALID_FILE_ATTRIBUTES) {
        fwprintf(stderr, L"bridge: spoof.dll not found next to the exe\n");
        return 2;
    }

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

    if (!inherit_std_handles(&in_h, &out_h, &err_h)) {
        fwprintf(stderr, L"bridge: cannot hand the terminal to the child (%lu)\n",
                 (unsigned long)GetLastError());
        return 2;
    }

    build_cmdline(cmdline, 32768, argc, argv, 1);

    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = in_h;
    si.hStdOutput = out_h;
    si.hStdError = err_h;

    if (!CreateProcessW(NULL, cmdline, NULL, NULL, TRUE,
                        CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT, NULL, NULL, &si, &pi)) {
        fwprintf(stderr, L"bridge: CreateProcess failed (%lu)\n", (unsigned long)GetLastError());
        return 2;
    }
    size_setup(pi.dwProcessId);
    if (!inject(pi.dwProcessId, g_dll)) {
        fwprintf(stderr, L"bridge: injecting spoof.dll failed\n");
    } else {
        dbg("injected %ls into pid %lu", g_dll, (unsigned long)pi.dwProcessId);
    }
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    CloseHandle(in_h);
    CloseHandle(out_h);
    if (err_h != out_h) CloseHandle(err_h);
    CloseHandle(CreateThread(NULL, 0, size_thread, NULL, 0, NULL));

    WaitForSingleObject(pi.hProcess, INFINITE);
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    dbg("child exited with %lu", (unsigned long)code);
    return (int)code;
}
