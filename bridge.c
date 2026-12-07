/*
 * bridge.c - spawn a child with pipe stdio, inject spoof.dll, and copy bytes
 *            between the child's pipes and this process's own stdio.
 *
 * Run under mintty via:
 *   sh -c 'stty raw -echo; exec bridge.exe node app.js'
 * mintty renders the child's ANSI output natively and delivers keyboard input as
 * raw bytes, which is exactly what a TUI needs.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <stdio.h>
#include <wchar.h>
#include <ctype.h>
#include <string.h>

static wchar_t g_dll[MAX_PATH];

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

/* Terminals answer the app's capability queries (cursor position, device attributes,
   XTVERSION ...) and Ink does not consume those replies reliably, so they end up in the
   editor as "[1;1R" or "mintty 3.7.6". Drop reply sequences on the way in: CSI ... R
   (DSR), CSI ... c (DA) and DCS strings (XTVERSION/DECRQSS). Everything else, including
   all keyboard input, passes through untouched. */
static int rp_state, rp_len;
static char rp_buf[256];

static void rp_emit(char *out, int *o, char c) { out[(*o)++] = c; }

static int filter_dsr(const char *in, int n, char *out)
{
    int i, o = 0;
    for (i = 0; i < n; i++) {
        char c = in[i];
        switch (rp_state) {
        case 0:
            if (c == 27) rp_state = 1;
            else rp_emit(out, &o, c);
            break;
        case 1:                                   /* after ESC */
            if (c == '[') { rp_state = 2; rp_len = 0; }
            else if (c == 'P') { rp_state = 3; }  /* DCS: drop until ST */
            else { rp_emit(out, &o, 27); rp_emit(out, &o, c); rp_state = 0; }
            break;
        case 2:                                   /* inside CSI */
            if (c >= 0x40 && c <= 0x7e) {
                if (c != 'R' && c != 'c') {
                    rp_emit(out, &o, 27); rp_emit(out, &o, '[');
                    for (int k = 0; k < rp_len; k++) rp_emit(out, &o, rp_buf[k]);
                    rp_emit(out, &o, c);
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
        default:                                  /* DCS saw ESC; look for backslash */
            rp_state = (c == '\\') ? 0 : 3;
            break;
        }
    }
    return o;
}

static DWORD WINAPI copy_thread(LPVOID p)
{
    CopyArgs *a = (CopyArgs *)p;
    char buf[8192], out[sizeof(buf) * 2];
    DWORD n = 0, w = 0;
    int from_stdin = (a->in == GetStdHandle(STD_INPUT_HANDLE));

    while (ReadFile(a->in, buf, sizeof(buf), &n, NULL) && n > 0) {
        if (from_stdin) {
            int m = filter_dsr(buf, (int)n, out);
            if (m <= 0) continue;
            if (!WriteFile(a->out, out, (DWORD)m, &w, NULL)) break;
        } else {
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
    { int ok = inject(pi.dwProcessId, g_dll);
      fwprintf(stderr, L"bridge: pid=%lu inject=%d\n", (unsigned long)pi.dwProcessId, ok); }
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

    WaitForSingleObject(pi.hProcess, INFINITE);
    { DWORD code = 0; GetExitCodeProcess(pi.hProcess, &code);
      fwprintf(stderr, L"bridge: child exit=%lu\n", (unsigned long)code); }
    TerminateThread(t1, 0);
    TerminateThread(t2, 0);
    CloseHandle(pi.hProcess);
    return 0;
}
