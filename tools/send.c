/* send.c - drive another window with synthetic input (test aid)
 *
 *   send <target> text <string>       type a string (Unicode SendInput)
 *   send <target> vk <hex>            press a virtual key, e.g. 1b = Escape, 0d = Enter
 *   send <target> click <x> <y>       left click at client coords
 *   send <target> drag <x1> <y1> <x2> <y2>   left drag
 *   send <target> hover <x1> <y1> <x2> <y2>  move the pointer (no buttons) in steps
 *   send <target> move <x> <y>        move the pointer to client coords
 *   send <target> ctrl <hex>          press Ctrl+<key>, e.g. ctrl 44 = Ctrl+D
 *   send <target> resize <w> <h>      resize the window (pixels)
 *
 * <target> is a window title, or "#<pid>" for that process's main window. Titles can
 * be awkward (the application may set its own), so the pid form is usually easier.
 *
 * Focusing follows the same AttachThreadInput dance as tools/key.c. Note that sending
 * keys to mintty only works when the window is really in the foreground on the
 * interactive desktop; a pty in canonical mode will hold the bytes until Enter, which
 * looks like "input did not arrive" (run `stty raw -echo` first).
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

static HWND g_win;

static BOOL CALLBACK by_pid(HWND h, LPARAM pid)
{
    DWORD owner = 0;
    if ((DWORD)pid != 0 && GetWindowThreadProcessId(h, &owner) == 0) return TRUE;
    if (owner != (DWORD)pid) return TRUE;
    if (!IsWindowVisible(h) || GetWindow(h, GW_OWNER) != NULL) return TRUE;
    if (GetWindowTextLengthW(h) == 0) return TRUE;
    g_win = h;
    return FALSE;
}

static int focus(HWND h)
{
    DWORD fg = GetWindowThreadProcessId(GetForegroundWindow(), NULL);
    DWORD self = GetCurrentThreadId();
    AttachThreadInput(fg, self, TRUE);
    BringWindowToTop(h);
    SetForegroundWindow(h);
    SetFocus(h);
    AttachThreadInput(fg, self, FALSE);
    Sleep(300);
    return GetForegroundWindow() == h;
}

static void type_text(const wchar_t *s)
{
    INPUT in[2];
    for (; *s; s++) {
        memset(in, 0, sizeof(in));
        in[0].type = INPUT_KEYBOARD;
        in[0].ki.wScan = *s;
        in[0].ki.dwFlags = KEYEVENTF_UNICODE;
        in[1] = in[0];
        in[1].ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
        SendInput(2, in, sizeof(INPUT));
        Sleep(25);
    }
}

static void send_vk(WORD vk)
{
    INPUT in[2];
    memset(in, 0, sizeof(in));
    in[0].type = INPUT_KEYBOARD;
    in[0].ki.wVk = vk;
    in[1] = in[0];
    in[1].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(2, in, sizeof(INPUT));
}

static void pointer_to(HWND h, const char *xs, const char *ys)
{
    POINT p;
    p.x = atoi(xs);
    p.y = atoi(ys);
    ClientToScreen(h, &p);
    SetCursorPos(p.x, p.y);
    Sleep(30);
}

int main(int argc, char **argv)
{
    wchar_t title[256];
    const char *cmd;
    int n;

    if (argc < 4) {
        printf("usage: send <title|#pid> text|vk|click|drag|hover|move|resize ...\n");
        return 2;
    }
    if (argv[1][0] == '#') {
        g_win = NULL;
        EnumWindows(by_pid, (LPARAM)atoi(argv[1] + 1));
        if (!g_win) { printf("no window for pid %s\n", argv[1] + 1); return 1; }
    } else {
        n = MultiByteToWideChar(CP_UTF8, 0, argv[1], -1, title, 256);
        if (n <= 0) return 2;
        g_win = FindWindowW(NULL, title);
        if (!g_win) { printf("window not found: %s\n", argv[1]); return 1; }
    }
    cmd = argv[2];
    printf("focus=%d hwnd=%p\n", focus(g_win), (void *)g_win);

    if (!strcmp(cmd, "text") && argc > 3) {
        wchar_t text[1024];
        if (MultiByteToWideChar(CP_UTF8, 0, argv[3], -1, text, 1024) <= 0) return 2;
        type_text(text);
        printf("typed %s\n", argv[3]);
    } else if (!strcmp(cmd, "vk") && argc > 3) {
        send_vk((WORD)strtoul(argv[3], NULL, 16));
        printf("sent vk %s\n", argv[3]);
    } else if (!strcmp(cmd, "ctrl") && argc > 3) {
        INPUT in[4];
        memset(in, 0, sizeof(in));
        in[0].type = INPUT_KEYBOARD; in[0].ki.wVk = VK_CONTROL;
        in[1].type = INPUT_KEYBOARD; in[1].ki.wVk = (WORD)strtoul(argv[3], NULL, 16);
        in[2] = in[1]; in[2].ki.dwFlags = KEYEVENTF_KEYUP;
        in[3] = in[0]; in[3].ki.dwFlags = KEYEVENTF_KEYUP;
        SendInput(4, in, sizeof(INPUT));
        printf("sent ctrl+%s\n", argv[3]);
    } else if (!strcmp(cmd, "move") && argc > 4) {
        pointer_to(g_win, argv[3], argv[4]);
        printf("pointer %s,%s\n", argv[3], argv[4]);
    } else if (!strcmp(cmd, "click") && argc > 4) {
        pointer_to(g_win, argv[3], argv[4]);
        mouse_event(MOUSEEVENTF_LEFTDOWN, 0, 0, 0, 0);
        Sleep(40);
        mouse_event(MOUSEEVENTF_LEFTUP, 0, 0, 0, 0);
        printf("clicked %s,%s\n", argv[3], argv[4]);
    } else if (!strcmp(cmd, "drag") && argc > 6) {
        int i;
        pointer_to(g_win, argv[3], argv[4]);
        mouse_event(MOUSEEVENTF_LEFTDOWN, 0, 0, 0, 0);
        Sleep(80);
        for (i = 1; i <= 10; i++) {
            char bx[16], by[16];
            _snprintf(bx, sizeof(bx), "%d", atoi(argv[3]) + (atoi(argv[5]) - atoi(argv[3])) * i / 10);
            _snprintf(by, sizeof(by), "%d", atoi(argv[4]) + (atoi(argv[6]) - atoi(argv[4])) * i / 10);
            pointer_to(g_win, bx, by);
        }
        mouse_event(MOUSEEVENTF_LEFTUP, 0, 0, 0, 0);
        printf("dragged %s,%s -> %s,%s\n", argv[3], argv[4], argv[5], argv[6]);
    } else if (!strcmp(cmd, "hover") && argc > 6) {
        int i;
        for (i = 0; i <= 40; i++) {
            char bx[16], by[16];
            _snprintf(bx, sizeof(bx), "%d", atoi(argv[3]) + (atoi(argv[5]) - atoi(argv[3])) * i / 40);
            _snprintf(by, sizeof(by), "%d", atoi(argv[4]) + (atoi(argv[6]) - atoi(argv[4])) * i / 40);
            pointer_to(g_win, bx, by);
            Sleep(30);
        }
        printf("hovered\n");
    } else if (!strcmp(cmd, "resize") && argc > 4) {
        MoveWindow(g_win, 60, 60, atoi(argv[3]), atoi(argv[4]), TRUE);
        printf("resized to %sx%s\n", argv[3], argv[4]);
    } else {
        printf("unknown command\n");
        return 2;
    }
    return 0;
}
