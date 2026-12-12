// file_dialog.h everywhere but macOS (file_dialog_macos.m): the Windows
// common dialog, and no dialog at all on Linux and the web build.

#include "file_dialog.h"

#if defined(_WIN32)
#include <windows.h>
#include <commdlg.h>
#include <stdlib.h>

#include "base/mem.h"

bool file_dialog_available(void) { return true; }

bool file_dialog_open(StrView start_dir, Str *out) {
    str_clear(out);
    enum { kBufChars = 32768 };
    wchar_t *buf = (wchar_t *)xcalloc(kBufChars, sizeof *buf);
    wchar_t *dir = NULL;
    if (start_dir.len > 0) {
        const int n = MultiByteToWideChar(CP_UTF8, 0, start_dir.ptr, (int)start_dir.len, NULL, 0);
        dir = (wchar_t *)xcalloc((size_t)n + 1, sizeof *dir);
        MultiByteToWideChar(CP_UTF8, 0, start_dir.ptr, (int)start_dir.len, dir, n);
    }
    OPENFILENAMEW ofn;
    ZeroMemory(&ofn, sizeof ofn);
    ofn.lStructSize = sizeof ofn;
    ofn.hwndOwner = GetActiveWindow();
    ofn.lpstrFile = buf;
    ofn.nMaxFile = kBufChars;
    ofn.lpstrFilter = L"All files\0*.*\0";
    ofn.lpstrInitialDir = dir;
    ofn.lpstrTitle = L"Open File";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER;
    bool ok = GetOpenFileNameW(&ofn) != 0;
    if (ok) {
        const int n = WideCharToMultiByte(CP_UTF8, 0, buf, -1, NULL, 0, NULL, NULL);
        if (n > 1) {
            str_reserve(out, (size_t)n);
            WideCharToMultiByte(CP_UTF8, 0, buf, -1, out->ptr, n, NULL, NULL);
            out->len = (size_t)n - 1;
        } else {
            ok = false;
        }
    }
    free(dir);
    free(buf);
    return ok;
}

#else

bool file_dialog_available(void) { return false; }

bool file_dialog_open(StrView start_dir, Str *out) {
    (void)start_dir;
    str_clear(out);
    return false;
}

#endif
