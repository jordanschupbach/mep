#include "job_win_test_child.h"

#include "base/fs.h"
#include "base/str.h"

#include <fcntl.h>
#include <io.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

static void flood(size_t length, bool lines) {
    char data[8192];
    memset(data, 'x', length);
    for (;;) {
        fwrite(data, 1, length, stdout);
        if (lines) fputc('\n', stdout);
        fflush(stdout);
    }
}

static int pipe_child(bool flooding) {
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    if (flooding) flood(8192, false);
    fputs("separate stderr\nlast stderr", stderr);
    char data[4096];
    int count;
    while ((count = _read(_fileno(stdin), data, sizeof(data))) > 0) {
        fwrite(data, 1, (size_t)count, stdout);
        fflush(stdout);
    }
    return 9;
}

static void spawn_grandchild(void) {
    char image[MAX_PATH];
    DWORD length = GetModuleFileNameA(NULL, image, MAX_PATH);
    if (!length || length >= MAX_PATH) return;
    Str command = STR_INIT;
    str_appendf(&command, "\"%s\" --child", image);
    STARTUPINFOA startup = {.cb = sizeof(startup)};
    PROCESS_INFORMATION process = {0};
    if (CreateProcessA(NULL, command.ptr, NULL, NULL, FALSE, 0, NULL, NULL, &startup, &process)) {
        printf("GRANDCHILD=%lu\n", (unsigned long)process.dwProcessId);
        fflush(stdout);
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
    }
    str_free(&command);
}

static int console_child(int argc, char **argv, bool flooding) {
    SetConsoleOutputCP(CP_UTF8);
    DWORD mode = 0;
    const HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!GetConsoleMode(output, &mode)) return 90;
    SetConsoleMode(output, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
    if (flooding) flood(2048, true);
    puts("\x1b[32mREADY\x1b[0m");
    const char *env = getenv("MEP_PTY_TEST");
    if (env) printf("ENV=%s\n", env);
    Str cwd = STR_INIT;
    if (fs_cwd(&cwd)) {
        const StrView name = path_basename(str_view(&cwd));
        fputs("CWD=", stdout);
        if (name.len) fwrite(name.ptr, 1, name.len, stdout);
        fputc('\n', stdout);
    }
    str_free(&cwd);
    for (int i = 2; i < argc; ++i) printf("ARG%d=%s!\n", i, argv[i]);
    fflush(stdout);
    Str line = STR_INIT;
    int result = 0;
    int ch;
    while ((ch = fgetc(stdin)) != EOF || line.len) {
        if (ch != EOF && ch != '\n') {
            str_push(&line, (char)ch);
            continue;
        }
        const StrView text = str_view(&line);
        if (sv_eq(text, SV_LIT("size"))) {
            CONSOLE_SCREEN_BUFFER_INFO info = {0};
            GetConsoleScreenBufferInfo(output, &info);
            printf("SIZE=%dx%d\n", info.dwSize.X, info.dwSize.Y);
        } else if (sv_eq(text, SV_LIT("grandchild"))) {
            spawn_grandchild();
        } else if (sv_eq(text, SV_LIT("quit"))) {
            puts("FINAL_OUTPUT");
            result = 7;
            break;
        } else {
            fputs("INPUT=", stdout);
            if (line.len) fwrite(line.ptr, 1, line.len, stdout);
            fputc('\n', stdout);
        }
        fflush(stdout);
        str_clear(&line);
    }
    str_free(&line);
    return result;
}

int job_win_test_child(int argc, char **argv) {
    if (argc < 2) return -1;
    const bool flooding = argc > 2 && strcmp(argv[2], "--flood") == 0;
    if (strcmp(argv[1], "--pipe-child") == 0) return pipe_child(flooding);
    if (strcmp(argv[1], "--child") == 0) return console_child(argc, argv, flooding);
    return -1;
}
