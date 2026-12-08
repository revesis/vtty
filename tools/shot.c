/* shot.c - save a window's pixels to a BMP (test aid)
 *
 *   shot <title|#pid> <file.bmp>
 *
 * Uses PrintWindow, so it also works when the window is covered by another one (a
 * plain screen copy would grab whatever is on top). BMP keeps this dependency-free;
 * PNG/BMP both open fine in an image viewer.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static HWND g_win;

static BOOL CALLBACK by_pid(HWND h, LPARAM pid)
{
    DWORD owner = 0;
    if (!GetWindowThreadProcessId(h, &owner) || owner != (DWORD)pid) return TRUE;
    if (!IsWindowVisible(h) || GetWindow(h, GW_OWNER) != NULL) return TRUE;
    if (GetWindowTextLengthW(h) == 0) return TRUE;
    g_win = h;
    return FALSE;
}

static int save_bmp(HBITMAP bmp, HDC dc, const char *path)
{
    BITMAP bm;
    BITMAPFILEHEADER fh;
    BITMAPINFOHEADER ih;
    DWORD stride, size, written = 0;
    unsigned char *bits;
    FILE *f;

    if (!GetObject(bmp, sizeof(bm), &bm)) return 0;
    stride = ((bm.bmWidth * 32 + 31) / 32) * 4;
    size = stride * bm.bmHeight;
    bits = (unsigned char *)calloc(1, size);
    if (!bits) return 0;
    ih.biSize = sizeof(ih);
    ih.biWidth = bm.bmWidth;
    ih.biHeight = bm.bmHeight;
    ih.biPlanes = 1;
    ih.biBitCount = 32;
    ih.biCompression = BI_RGB;
    ih.biSizeImage = size;
    if (!GetDIBits(dc, bmp, 0, (UINT)bm.bmHeight, bits, (BITMAPINFO *)&ih, DIB_RGB_COLORS)) {
        free(bits);
        return 0;
    }
    fh.bfType = 0x4D42;
    fh.bfOffBits = sizeof(fh) + sizeof(ih);
    fh.bfSize = fh.bfOffBits + size;
    fh.bfReserved1 = fh.bfReserved2 = 0;
    f = fopen(path, "wb");
    if (!f) { free(bits); return 0; }
    fwrite(&fh, sizeof(fh), 1, f);
    fwrite(&ih, sizeof(ih), 1, f);
    written = (DWORD)fwrite(bits, 1, size, f);
    fclose(f);
    free(bits);
    return written == size;
}

int main(int argc, char **argv)
{
    RECT r;
    HDC wdc, mdc;
    HBITMAP bmp;
    HGDIOBJ old;
    wchar_t title[256];
    int ok;

    if (argc < 3) {
        printf("usage: shot <title|#pid> <file.bmp>\n");
        return 2;
    }
    if (argv[1][0] == '#') {
        EnumWindows(by_pid, (LPARAM)atoi(argv[1] + 1));
    } else if (MultiByteToWideChar(CP_UTF8, 0, argv[1], -1, title, 256) > 0) {
        g_win = FindWindowW(NULL, title);
    }
    if (!g_win) { printf("window not found\n"); return 1; }
    if (!GetClientRect(g_win, &r)) return 1;
    wdc = GetWindowDC(g_win);
    mdc = CreateCompatibleDC(wdc);
    bmp = CreateCompatibleBitmap(wdc, r.right, r.bottom);
    old = SelectObject(mdc, bmp);
    ok = PrintWindow(g_win, mdc, 0);
    if (!ok) ok = PrintWindow(g_win, mdc, 2);   /* PW_RENDERFULLCONTENT */
    SelectObject(mdc, old);
    DeleteDC(mdc);
    ReleaseDC(g_win, wdc);
    if (!ok) { printf("PrintWindow failed\n"); DeleteObject(bmp); return 1; }
    if (!save_bmp(bmp, GetDC(NULL), argv[2])) { printf("save failed\n"); DeleteObject(bmp); return 1; }
    DeleteObject(bmp);
    printf("%s %ldx%ld\n", argv[2], (long)r.right, (long)r.bottom);
    return 0;
}
