/* key.c - focus the mintty window by title and send a key (test aid)
 *   key enter        send Enter
 *   key paste        send Ctrl+Shift+V
 *   key shiftins     send Shift+Insert
 *   key resize W H   resize the window (pixels)
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static void press(WORD vk) { INPUT in; memset(&in,0,sizeof(in)); in.type=INPUT_KEYBOARD;
    in.ki.wVk=vk; SendInput(1,&in,sizeof(in)); in.ki.dwFlags=KEYEVENTF_KEYUP;
    SendInput(1,&in,sizeof(in)); Sleep(80); }

static int focus(HWND h)
{
    DWORD fg = GetWindowThreadProcessId(GetForegroundWindow(), NULL);
    DWORD self = GetCurrentThreadId();
    AttachThreadInput(fg, self, TRUE);
    BringWindowToTop(h);
    SetForegroundWindow(h);
    SetFocus(h);
    AttachThreadInput(fg, self, FALSE);
    Sleep(400);
    return GetForegroundWindow() == h;
}

int main(int argc, char **argv)
{
    HWND h = FindWindowW(NULL, L"Claude Code");
    int ok;
    if (!h) { printf("window not found\n"); return 1; }
    ok = focus(h);
    printf("focus=%d hwnd=%p\n", ok, (void *)h);
    if (!ok) return 2;

    if (argc > 3 && !strcmp(argv[1], "resize")) {
        MoveWindow(h, 100, 60, atoi(argv[2]), atoi(argv[3]), TRUE);
        printf("resized to %sx%s\n", argv[2], argv[3]);
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1], "paste")) {
        INPUT in; memset(&in,0,sizeof(in)); in.type=INPUT_KEYBOARD;
        in.ki.wVk=VK_CONTROL; SendInput(1,&in,sizeof(in));
        in.ki.wVk=VK_SHIFT;   SendInput(1,&in,sizeof(in));
        in.ki.wVk='V';        SendInput(1,&in,sizeof(in));
        in.ki.dwFlags=KEYEVENTF_KEYUP; in.ki.wVk='V'; SendInput(1,&in,sizeof(in));
        in.ki.wVk=VK_SHIFT;   SendInput(1,&in,sizeof(in));
        in.ki.wVk=VK_CONTROL; SendInput(1,&in,sizeof(in));
        printf("sent Ctrl+Shift+V\n");
    } else if (argc > 1 && !strcmp(argv[1], "shiftins")) {
        INPUT in; memset(&in,0,sizeof(in)); in.type=INPUT_KEYBOARD;
        in.ki.wVk=VK_SHIFT; SendInput(1,&in,sizeof(in));
        in.ki.wVk=VK_INSERT; SendInput(1,&in,sizeof(in));
        in.ki.dwFlags=KEYEVENTF_KEYUP; in.ki.wVk=VK_INSERT; SendInput(1,&in,sizeof(in));
        in.ki.wVk=VK_SHIFT; SendInput(1,&in,sizeof(in));
        printf("sent Shift+Insert\n");
    } else {
        press(VK_RETURN);
        printf("sent Enter\n");
    }
    return 0;
}
