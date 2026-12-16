// Headless editor workloads driven through the normal commands and Lua
// line accessors. The driver adapts the editor's current C++ entry points.
#define _POSIX_C_SOURCE 200809L
#include "bench/register.h"
#include "editor_bridge.h"
#include "bench/fixtures.h"

#include "base/fs.h"

#include <stdio.h>

static Str scratch_dir(void) {
    Str temp = STR_INIT;
    fs_temp_dir(&temp);
    Str dir = path_join(str_view(&temp), SV_LIT("mep-bench-editor"));
    Str share = path_join(str_view(&dir), SV_LIT("share"));
    fs_mkdir_p(str_cstr(&share));
    if (setenv("XDG_DATA_HOME", str_cstr(&share), 1) != 0) {
        fprintf(stderr, "editor: could not set XDG_DATA_HOME\n");
        exit(1);
    }
    str_free(&share);
    str_free(&temp);
    return dir;
}

typedef ARRAY(StrView) LineViews;

static LineViews line_views(const StrList *lines) {
    LineViews views = ARRAY_INIT;
    array_reserve(&views, lines->len);
    for (size_t i = 0; i < lines->len; i++) array_push(&views, str_view(&lines->items[i]));
    return views;
}

static Str cpp_file(size_t count) {
    Str path = scratch_dir();
    str_appendf(&path, "/big_%zu.cpp", count);
    if (!fs_exists(str_cstr(&path))) {
        Str source_path = bench_repo_path(SV_LIT("examples/language/cpp_example.cpp"));
        Str source = bench_read_file_or_empty(str_cstr(&source_path));
        StrList split = bench_split_lines(str_view(&source));
        LineViews initial = line_views(&split);
        StrList grown = bench_grow_lines(initial.items, initial.len, count);
        LineViews views = line_views(&grown);
        Str text = bench_join_lines(views.items, views.len);
        if (!fs_write_file(str_cstr(&path), str_view(&text))) {
            fprintf(stderr, "editor: could not write %s\n", str_cstr(&path));
            exit(1);
        }
        str_free(&text);
        array_free(&views);
        strlist_free(&grown);
        array_free(&initial);
        strlist_free(&split);
        str_free(&source);
        str_free(&source_path);
    }
    return path;
}

static void construct_editor(void *context) {
    (void)context;
    EditorState *editor = editor_new();
    volatile int lines = editor_buffer_line_count(editor);
    (void)lines;
    editor_free(editor);
}

static void load_editor(void *context) {
    const Str *path = context;
    EditorState *editor = editor_new();
    editor_buffer_load_file(editor, str_cstr(path));
    volatile int lines = editor_buffer_line_count(editor);
    (void)lines;
    editor_free(editor);
}

typedef struct CommandWork {
    EditorState *editor;
    const char *command;
    bool undo;
} CommandWork;

static void run_command(void *context) {
    const CommandWork *work = context;
    editor_command_run(work->editor, work->command);
    if (work->undo) editor_command_run(work->editor, "normal u");
}

static void get_all_lines(void *context) {
    EditorState *editor = context;
    size_t total = 0;
    int count = editor_buffer_line_count(editor);
    for (int row = 0; row < count; row++) total += editor_buffer_line_size(editor, row);
    volatile size_t bytes = total;
    (void)bytes;
}

typedef struct RewriteWork {
    EditorState *editor;
    int first;
} RewriteWork;

static void rewrite_lines(void *context) {
    const RewriteWork *work = context;
    for (int row = work->first; row < work->first + 100; row++) editor_buffer_rewrite_line(work->editor, row);
}

static void bench_file(BenchSession *session, size_t lines) {
    Str path = cpp_file(lines);
    long long n = (long long)lines;
    bench_measure(session, "load_file", n, load_editor, &path);

    EditorState *editor = editor_new();
    editor_buffer_load_file(editor, str_cstr(&path));
    char command[64];
    snprintf(command, sizeof command, "normal %zuG", lines / 2);
    editor_command_run(editor, command);
    const struct {
        const char *scenario, *command;
        bool undo;
    } commands[] = {
        {"normal_x_then_undo", "normal x", true},
        {"insert_word_session", "normal Ahello", true},
        {"open_line_below", "normal ofoo();", true},
        {"paste_1000_lines", "normal 1000yyP", true},
        {"substitute_global", "%s/Buf()/BUF()/g", true},
        {"global_delete", "g/status_message_/d", true},
        {"search_miss", "%s/ZzNoSuchIdentifierZz//", false},
        {"search_regex_miss", "%s/Zz[a-z]\\+Ident//", false},
    };
    for (size_t i = 0; i < sizeof commands / sizeof commands[0]; i++) {
        CommandWork work = {editor, commands[i].command, commands[i].undo};
        bench_measure(session, commands[i].scenario, n, run_command, &work);
    }
    bench_measure(session, "lua_get_all_lines", n, get_all_lines, editor);
    RewriteWork rewrite = {editor, (int)(lines / 3)};
    bench_measure(session, "lua_set_line_x100", 100, rewrite_lines, &rewrite);
    editor_command_run(editor, "normal gg");
    editor_free(editor);
    str_free(&path);
}

static void bench_construct(void *context) {
    Str dir = scratch_dir();
    str_free(&dir);
    bench_measure(context, "new_editor", 1, construct_editor, NULL);
}

static void bench_10k(void *context) { bench_file(context, 10000); }
static void bench_60k(void *context) { bench_file(context, 60000); }

void bench_register_editor(BenchSession *session) {
    bench_add(session, "editor/construct", bench_construct, session);
    bench_add(session, "editor/cpp_10k", bench_10k, session);
    bench_add(session, "editor/cpp_60k", bench_60k, session);
}
