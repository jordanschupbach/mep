// Headless editor workloads driven through the normal commands and Lua
// line accessors. The driver adapts the editor's current C++ entry points.
#define _POSIX_C_SOURCE 200809L
#include "bench/register.h"
#include "editor_bridge.h"
#include "bench/fixtures.h"
#include "pure_c/editor.h"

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
    str_appendf(&path, "/big2_%zu.cpp", count);
    if (!fs_exists(str_cstr(&path))) {
        Str source_path = bench_repo_path(SV_LIT("src/bench/data/sample.c.txt"));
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

// A sum over the current buffer, to tell a command that did its work from one that matched nothing.
static uint64_t buffer_checksum(EditorState *editor) {
    uint64_t sum = UINT64_C(1469598103934665603);
    const int count = editor_buffer_line_count(editor);
    for (int row = 0; row < count; row++) {
        Str line = ed_get_line_for_lua(editor, row);
        for (size_t i = 0; i < line.len; i++) sum = (sum ^ (unsigned char)line.ptr[i]) * UINT64_C(1099511628211);
        sum = (sum ^ 10u) * UINT64_C(1099511628211);
        str_free(&line);
    }
    return sum;
}

static void global_delete(void *context) {
    const Str *path = context;
    EditorState *editor = editor_new();
    editor_buffer_load_file(editor, str_cstr(path));
    editor_command_run(editor, "g/return/d");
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

// Refuses to time a command that does not do what its name says.
static void measure_command(BenchSession *session, const char *scenario, long long n, CommandWork *work) {
    if (work->undo) {
        const uint64_t before = buffer_checksum(work->editor);
        editor_command_run(work->editor, work->command);
        const bool changed = buffer_checksum(work->editor) != before;
        editor_command_run(work->editor, "normal u");
        const bool restored = buffer_checksum(work->editor) == before;
        if (!changed || !restored) {
            fprintf(stderr, "editor: %s %s; not measured\n", scenario, changed ? "is not undone by one u" : "changes nothing");
            return;
        }
    }
    bench_measure(session, scenario, n, run_command, work);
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
    // The middle of the file, on the first line from there with text to act on.
    size_t row = lines / 2;
    while (editor_buffer_line_size(editor, (int)row) < 20) row++;
    snprintf(command, sizeof command, "normal %zuG", row + 1);
    editor_command_run(editor, command);
    const struct {
        const char *scenario, *command;
        bool undo;
    } commands[] = {
        {"normal_x_then_undo", "normal x", true},
        {"insert_word_session", "normal Ahello", true},
        {"open_line_below", "normal ofoo();", true},
        {"paste_1000_lines", "normal 1000yyP", true},
        {"substitute_global", "%s/return/RETURN/g", true},
        {"substitute_regex", "%s/[a-z]+->[a-z]+/x/g", true},
        {"delete_half_the_file", "normal dG", true},
        {"join_100_lines", "normal 100J", true},
        {"indent_1000_lines", "normal 1000>>", true},
        {"word_motion_x1000", "normal gg1000w", false},
        {"search_miss", "%s/ZzNoSuchIdentifierZz//", false},
        {"search_regex_miss", "%s/Zz[a-z]\\+Ident//", false},
    };
    for (size_t i = 0; i < sizeof commands / sizeof commands[0]; i++) {
        CommandWork work = {editor, commands[i].command, commands[i].undo};
        measure_command(session, commands[i].scenario, n, &work);
    }
    // `:g` is undone one line at a time, so each run starts from the file.
    bench_measure(session, "load_then_global_delete", n, global_delete, &path);
    bench_measure(session, "lua_get_all_lines", n, get_all_lines, editor);
    RewriteWork rewrite = {editor, (int)(lines / 3)};
    bench_measure(session, "lua_set_line_x100", 100, rewrite_lines, &rewrite);
    editor_command_run(editor, "normal gg");
    editor_free(editor);
    str_free(&path);
}

static void write_lines_file(const char *path, StrView line, size_t count) {
    Str text = STR_INIT;
    str_reserve(&text, (line.len + 1) * count);
    for (size_t i = 0; i < count; i++) {
        str_append(&text, line);
        str_push(&text, '\n');
    }
    if (!fs_write_file(path, str_view(&text))) {
        fprintf(stderr, "editor: could not write %s\n", path);
        exit(1);
    }
    str_free(&text);
}

typedef struct SaveWork {
    EditorState *editor;
    Str target;
    bool ok;
} SaveWork;

static void save_editor(void *context) {
    SaveWork *work = context;
    work->ok = ed_save_file(work->editor, str_view(&work->target), true);
}

static void bench_save(void *context) {
    Str path = cpp_file(60000);
    EditorState *editor = editor_new();
    editor_buffer_load_file(editor, str_cstr(&path));
    SaveWork work = {.editor = editor, .target = scratch_dir()};
    str_append(&work.target, SV_LIT("/saved.cpp"));
    save_editor(&work);
    uint64_t size = 0;
    if (work.ok && fs_file_size(str_cstr(&work.target), &size) && size > 60000)
        bench_measure(context, "cpp_60k", 60000, save_editor, &work);
    else fprintf(stderr, "editor/save: nothing was written; not measured\n");
    fs_remove(str_cstr(&work.target));
    str_free(&work.target);
    editor_free(editor);
    str_free(&path);
}

static void bench_million(void *context) {
    Str path = scratch_dir();
    str_append(&path, SV_LIT("/million.log"));
    write_lines_file(str_cstr(&path), SV_LIT("2026-12-27T00:00:00Z INFO worker[17]: request finished status=200 ms=12"), 1000000);
    bench_measure(context, "load_file", 1000000, load_editor, &path);
    EditorState *editor = editor_new();
    editor_buffer_load_file(editor, str_cstr(&path));
    editor_command_run(editor, "normal 500000G");
    CommandWork commands[] = {{editor, "normal x", true},
                              {editor, "normal ofoo();", true},
                              {editor, "%s/ZzNoSuchIdentifierZz//", false},
                              {editor, "%s/status=200/status=404/", true}};
    static const char *const names[] = {"normal_x_then_undo", "open_line_below", "search_miss", "substitute_global"};
    for (size_t i = 0; i < sizeof commands / sizeof commands[0]; i++)
        measure_command(context, names[i], 1000000, &commands[i]);
    editor_free(editor);
    fs_remove_all(str_cstr(&path));
    str_free(&path);
}

// One 1 MB line of multi-byte text: column and byte offsets differ everywhere.
static void bench_unicode_line(void *context) {
    Str path = scratch_dir();
    str_append(&path, SV_LIT("/unicode_line.txt"));
    Str line = STR_INIT;
    while (line.len < 1u << 20) str_append(&line, SV_LIT("na\xc3\xafve \xe6\x97\xa5\xe6\x9c\xac \xf0\x9f\x99\x82 words "));
    write_lines_file(str_cstr(&path), str_view(&line), 1);
    str_free(&line);
    EditorState *editor = editor_new();
    editor_buffer_load_file(editor, str_cstr(&path));
    CommandWork commands[] = {{editor, "normal $", false},
                              {editor, "normal 0x", true},
                              {editor, "normal $x", true},
                              {editor, "normal 0200w", false},
                              {editor, "normal Ahello", true}};
    static const char *const names[] = {"end_of_line", "x_at_start", "x_at_end", "word_motion_x200", "append_word"};
    for (size_t i = 0; i < sizeof commands / sizeof commands[0]; i++)
        measure_command(context, names[i], 1, &commands[i]);
    editor_free(editor);
    str_free(&path);
}

static void undo_redo_all(void *context) {
    for (int i = 0; i < 150; i++) editor_command_run(context, "normal u");
    for (int i = 0; i < 150; i++) editor_command_run(context, "normal \x12");
}

static void bench_undo(void *context) {
    Str path = cpp_file(60000);
    EditorState *editor = editor_new();
    editor_buffer_load_file(editor, str_cstr(&path));
    for (int i = 0; i < 150; i++) {
        char command[64];
        snprintf(command, sizeof command, "normal %dGofoo();", i * 390 + 1);
        editor_command_run(editor, command);
    }
    bench_measure(context, "undo_redo_x150_cpp_60k", 300, undo_redo_all, editor);
    editor_free(editor);
    str_free(&path);
}

typedef struct ManyBuffers {
    EditorState *editor;
    StrList paths;
} ManyBuffers;

static void switch_buffers(void *context) {
    ManyBuffers *many = context;
    for (size_t i = 0; i < many->paths.len; i++) editor_command_run(many->editor, "bnext");
}

static void bench_buffers(void *context) {
    ManyBuffers many = {.editor = editor_new()};
    for (int i = 0; i < 200; i++) {
        Str path = scratch_dir();
        str_appendf(&path, "/buffer_%d.txt", i);
        write_lines_file(str_cstr(&path), SV_LIT("a line of an ordinary file"), 500);
        Str command = str_from(SV_LIT("e "));
        str_append(&command, str_view(&path));
        editor_command_run(many.editor, str_cstr(&command));
        str_free(&command);
        array_push(&many.paths, path);
    }
    bench_measure(context, "bnext_x200", 200, switch_buffers, &many);
    editor_free(many.editor);
    strlist_free(&many.paths);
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
    bench_add(session, "editor/save", bench_save, session);
    bench_add(session, "editor/million_lines", bench_million, session);
    bench_add(session, "editor/unicode_1mb_line", bench_unicode_line, session);
    bench_add(session, "editor/undo", bench_undo, session);
    bench_add(session, "editor/buffers", bench_buffers, session);
}
