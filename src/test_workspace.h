#ifndef MEP_TEST_WORKSPACE_H
#define MEP_TEST_WORKSPACE_H

// Private temporary workspace for tests.
#include "base/fs.h"
#include <stdio.h>
#include <stdlib.h>
#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

static Str test_workspace(void) {
    Str tmp = {0};
    fs_temp_dir(&tmp);
#ifdef _WIN32
    int pid = _getpid();
#else
    int pid = (int)getpid();
#endif
    for (int i = 0; i < 100; i++) {
        char name[80];
        snprintf(name, sizeof name, "mep-test-%d-%d", pid, i);
        Str path = path_join(str_view(&tmp), sv_from_cstr(name));
        if (fs_mkdir(str_cstr(&path))) {
            str_free(&tmp);
            return path;
        }
        str_free(&path);
    }
    perror("create test workspace");
    abort();
    return (Str){0};
}
static void test_write_file(Str root, const char *relative, const char *text) {
    Str path = path_join(str_view(&root), sv_from_cstr(relative));
    Str dir = str_from(path_dirname(str_view(&path)));
    if (!fs_mkdir_p(str_cstr(&dir)) || !fs_write_file(str_cstr(&path), sv_from_cstr(text))) {
        perror(str_cstr(&path));
        abort();
    }
    str_free(&dir);
    str_free(&path);
}
static void test_workspace_free(Str *root) {
    if (!fs_remove_all(str_cstr(root))) {
        perror(str_cstr(root));
        abort();
    }
    str_free(root);
}
#endif
