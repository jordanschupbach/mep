#include "editor_git.h"

#include "base/array.h"
#include "base/fs.h"
#include "base/mem.h"
#include "editor_state.h"
#include "git/git.h"
#include "git/git_job.h"

#include <limits.h>
#include <stdlib.h>

int editor_git_hunk_anchor(const TextDiffHunk *hunk) {
    if (hunk->new_count) return hunk->new_start;
    return hunk->new_start > 1 ? hunk->new_start - 1 : 1;
}

const TextDiffHunk *editor_git_hunk_at(const TextDiffHunk *hunks, size_t count, int row) {
    for (size_t i = 0; i < count; ++i) {
        const TextDiffHunk *hunk = &hunks[i];
        if (hunk->new_count) {
            if (row >= hunk->new_start && (int64_t)row - hunk->new_start < hunk->new_count) return hunk;
        } else if (row == editor_git_hunk_anchor(hunk)) {
            return hunk;
        }
    }
    return NULL;
}

int editor_git_jump_hunk(const TextDiffHunk *hunks, size_t count, int row, bool forward) {
    if (!count) return 0;
    for (size_t i = 0; i < count; ++i) {
        int target = editor_git_hunk_anchor(&hunks[forward ? i : count - i - 1]);
        if (forward ? target > row : target < row) return target;
    }
    return editor_git_hunk_anchor(&hunks[forward ? 0 : count - 1]);
}

static void append_count(Str *out, char marker, size_t count) {
    if (!count) return;
    if (out->len) str_push(out, ' ');
    str_appendf(out, "%c%zu", marker, count);
}

Str editor_git_hunk_summary(const TextDiffHunk *hunks, size_t count) {
    size_t added = 0, changed = 0, removed = 0;
    for (size_t i = 0; i < count; ++i) {
        const TextDiffHunk *hunk = &hunks[i];
        if (!hunk->old_count) added += (size_t)hunk->new_count;
        else if (!hunk->new_count) removed += (size_t)hunk->old_count;
        else {
            changed += (size_t)hunk->new_count;
            if (hunk->old_count > hunk->new_count) removed += (size_t)(hunk->old_count - hunk->new_count);
        }
    }
    Str out = {0};
    append_count(&out, '+', added);
    append_count(&out, '~', changed);
    append_count(&out, '-', removed);
    return out;
}

static void preview_line(Str *out, char marker, StrView text) {
    if (out->len) str_push(out, '\n');
    str_push(out, marker);
    str_append(out, text);
}

Str editor_git_hunk_preview(const TextDiffHunk *hunk, const StrList *base, const StrList *current) {
    Str out = {0};
    for (int i = 0; i < hunk->old_count; ++i) {
        int64_t index = (int64_t)hunk->old_start - 1 + i;
        preview_line(&out, '-', index >= 0 && (uint64_t)index < base->len ? str_view(&base->items[index]) : (StrView){0});
    }
    for (int i = 0; i < hunk->new_count; ++i) {
        int64_t index = (int64_t)hunk->new_start - 1 + i;
        preview_line(&out, '+', index >= 0 && (uint64_t)index < current->len ?
                     str_view(&current->items[index]) : (StrView){0});
    }
    if (!out.len) str_append_cstr(&out, "(empty hunk)");
    return out;
}

void editor_git_hunk_reset_lines(const TextDiffHunk *hunk, const StrList *base, StrList *out) {
    for (int i = 0; i < hunk->old_count; ++i) {
        int64_t index = (int64_t)hunk->old_start - 1 + i;
        if (index >= 0 && (uint64_t)index < base->len) strlist_push(out, str_view(&base->items[index]));
    }
}

static Str stage_splice(StrView content, long start, long count, const StrView *added, size_t added_count) {
    GitLines lines = {0};
    git_split_lines(content, &lines);
    const long length = lines.len > LONG_MAX ? LONG_MAX : (long)lines.len;
    start = start < 0 ? 0 : start > length ? length : start;
    count = count < 0 ? 0 : count > length - start ? length - start : count;
    StrView eol = lines.len && sv_ends_with(lines.items[0], SV_LIT("\r\n")) ? SV_LIT("\r\n") : SV_LIT("\n");
    bool preserve_eof = count > 0 && start + count == length && content.len &&
                        content.ptr[content.len - 1] != '\n';
    Str out = {0};
    for (long i = 0; i < start; ++i) str_append(&out, lines.items[i]);
    for (size_t i = 0; i < added_count; ++i) {
        str_append(&out, added[i]);
        if (!preserve_eof || i + 1 < added_count) str_append(&out, eol);
    }
    for (size_t i = (size_t)(start + count); i < lines.len; ++i) str_append(&out, lines.items[i]);
    array_free(&lines);
    return out;
}

bool editor_git_stage_lines(const char *path, long start, long count, const StrView *added, size_t added_count,
                            Str *error) {
    Str input = str_from_cstr(path);
    if (!path_is_absolute(str_view(&input))) {
        Str cwd = {0};
        if (!fs_cwd(&cwd)) {
            str_free(&input);
            return false;
        }
        Str joined = path_join(str_view(&cwd), str_view(&input));
        str_free(&cwd);
        str_free(&input);
        input = joined;
    }
    Str absolute = {0};
    bool canonical = fs_weakly_canonical(str_cstr(&input), &absolute);
    str_free(&input);
    if (!canonical) {
        str_free(&absolute);
        return false;
    }
    GitRepo *repo = git_repo_discover(path_dirname(str_view(&absolute)), error);
    bool ok = false;
    if (!repo || git_repo_is_bare(repo)) goto done;

    StrView top = str_view(&repo->work_tree);
    StrView abs = str_view(&absolute);
    if (abs.len <= top.len || !sv_starts_with(abs, top) || abs.ptr[top.len] != '/') {
        if (error) {
            str_set(error, abs);
            str_append_cstr(error, " is outside the repository");
        }
        goto done;
    }
    StrView relative = sv_tail(abs, top.len + 1);
    GitIndex index;
    git_index_init(&index);
    Str index_file = git_repo_index_file(repo);
    Str content = {0};
    if (git_index_load(&index, str_cstr(&index_file), error)) {
        long entry = git_index_find(&index, relative, 0);
        if (entry < 0 || git_repo_read_blob(repo, &index.items[entry].oid, &content)) {
            Str staged = stage_splice(str_view(&content), start, count, added, added_count);
            ok = git_stage_content(repo, relative, str_view(&staged), error);
            str_free(&staged);
        } else if (error) {
            str_set(error, SV_LIT("cannot read the index copy of "));
            str_append(error, relative);
        }
    }
    str_free(&content);
    str_free(&index_file);
    git_index_free(&index);
done:
    git_repo_free(repo);
    str_free(&absolute);
    return ok;
}

static void free_signs(EditorGitSigns *state) {
    array_free(&state->hunks);
    strlist_free(&state->base_lines);
    str_free(&state->base);
    str_free(&state->filename);
}

uint64_t editor_git_gutter_begin(EditorState *editor, int id, StrView filename, StrView base) {
    IntMap *map = &editor->git_signs_;
    if (!map->core.value_size) intmap_init(map, sizeof(EditorGitSigns));
    bool added;
    EditorGitSigns *state = intmap_put(map, (uint64_t)id, &added);
    if (added) *state = (EditorGitSigns){0};
    str_set(&state->base, base);
    str_set(&state->filename, filename);
    state->change_epoch = editor->change_epoch_;
    state->line_hl = editor->git_gutter_line_hl_;
    state->last_run = editor->now_;
    state->pending = true;
    return state->request = ++editor->git_gutter_request_;
}

bool editor_git_path_is_new(StrView error) {
    return sv_find(error, SV_LIT("does not exist in"), 0) != SV_NPOS ||
           sv_find(error, SV_LIT("exists on disk, but not in"), 0) != SV_NPOS;
}

static void git_mark(BufferCore *buffer, int ns, int row, const char *shape, const char *highlight, bool line_hl) {
    if (!buffer->lines.len) return;
    Decoration mark;
    editor_decoration_init(&mark);
    const int last = (int)buffer->lines.len - 1;
    mark.row = row < 0 ? 0 : row > last ? last : row;
    str_set(&mark.sign_shape, sv_from_cstr(shape));
    str_set(&mark.sign_hl, sv_from_cstr(highlight));
    if (line_hl) {
        mark.whole_line = true;
        str_set(&mark.hl_group, sv_from_cstr(highlight));
    }
    editor_buffer_add_decoration(buffer, ns, &mark);
}

static void git_mark_hunks(BufferCore *buffer, int ns, const EditorGitSigns *state) {
    for (size_t i = 0; i < state->hunks.len; ++i) {
        const TextDiffHunk *h = &state->hunks.items[i];
        if (!h->new_count) {
            git_mark(buffer, ns, editor_git_hunk_anchor(h) - 1,
                     h->new_start <= 1 ? "topdelete" : "delete", "Delete", state->line_hl);
            continue;
        }
        for (int j = 0; j < h->new_count; ++j) {
            const bool shrank = h->old_count > h->new_count && j == h->new_count - 1;
            git_mark(buffer, ns, h->new_start - 1 + j, shrank ? "changedelete" : "bar",
                     h->old_count ? "Change" : "Add", state->line_hl);
        }
    }
}

static StrView *diff_views(const StrList *lines) {
    StrView *views = lines->len ? xcalloc(lines->len, sizeof(*views)) : NULL;
    for (size_t i = 0; i < lines->len; ++i) views[i] = str_view(&lines->items[i]);
    return views;
}

void editor_git_gutter_complete(EditorState *editor, BufferCore *buffer, int id, int ns, uint64_t request,
                                const StrList *lines, StrView error, int code) {
    EditorGitSigns *state = intmap_get(&editor->git_signs_, (uint64_t)id);
    if (!state || state->request != request) return;
    if (!buffer || buffer->deleted || !sv_eq(str_view(&buffer->filename), str_view(&state->filename))) {
        free_signs(state);
        intmap_remove(&editor->git_signs_, (uint64_t)id, NULL);
        return;
    }
    state->pending = false;
    editor_decorations_remove(&buffer->decorations, ns);
    state->hunks.len = 0;
    strlist_free(&state->base_lines);
    state->valid = code == 0 || editor_git_path_is_new(error);
    if (!state->valid) return;

    if (code == 0) {
        for (size_t i = 0; i < lines->len; ++i) strlist_push(&state->base_lines, str_view(&lines->items[i]));
    }
    StrView *old = diff_views(&state->base_lines);
    StrView *current = diff_views(&buffer->lines);
    text_diff_myers(old, state->base_lines.len, current, buffer->lines.len, &state->hunks);
    free(current);
    free(old);
    git_mark_hunks(buffer, ns, state);
}

bool editor_git_gutter_due(EditorState *editor, int id, StrView filename, StrView base, bool line_hl) {
    if (line_hl != editor->git_gutter_line_hl_) {
        editor->git_gutter_line_hl_ = line_hl;
        editor_git_gutter_invalidate(editor, -1);
    }
    const EditorGitSigns *state = intmap_get(&editor->git_signs_, (uint64_t)id);
    if (!state) return true;
    if (state->pending) return false;
    if (state->change_epoch == editor->change_epoch_ && state->line_hl == line_hl &&
        sv_eq(str_view(&state->base), base) && sv_eq(str_view(&state->filename), filename)) return false;
    const double interval = state->valid ? 0.4 : 5.0;
    return editor->now_ - state->last_run >= interval;
}

void editor_git_gutter_invalidate(EditorState *editor, int id) {
    IntMap *map = &editor->git_signs_;
    if (id >= 0) {
        EditorGitSigns *state = intmap_get(map, (uint64_t)id);
        if (state) state->change_epoch = -1;
        return;
    }
    for (size_t i = 0; i < intmap_len(map); ++i) {
        EditorGitSigns *state = intmap_value_at(map, i);
        state->change_epoch = -1;
    }
}

void editor_git_gutter_free(EditorState *editor) {
    IntMap *map = &editor->git_signs_;
    for (size_t i = 0; i < intmap_len(map); ++i) free_signs(intmap_value_at(map, i));
    intmap_free(map);
}

const EditorGitSigns *editor_git_gutter_signs(const EditorState *editor, int id) {
    const EditorGitSigns *state = intmap_get(&editor->git_signs_, (uint64_t)id);
    return state && state->valid ? state : NULL;
}

typedef struct EditorGitShowJob {
    EditorState *editor;
    Str filename, error;
    StrList lines;
    uint64_t request;
    int buffer_id, ns, row;
} EditorGitShowJob;

static void git_show_free(void *context) {
    EditorGitShowJob *job = context;
    str_free(&job->filename);
    str_free(&job->error);
    strlist_free(&job->lines);
    free(job);
}

static void git_show_stdout(void *context, StrView line) {
    EditorGitShowJob *job = context;
    strlist_push(&job->lines, line);
}

static void git_show_stderr(void *context, StrView line) {
    EditorGitShowJob *job = context;
    if (job->error.len < 4096) str_append(&job->error, line);
}

static void spawn_show(EditorGitShowJob *job, StrView base, void (*on_exit)(void *, int)) {
    StrView filename = str_view(&job->filename);
    size_t slash = sv_rfind_char(filename, '/');
    Str dir = str_from(slash == SV_NPOS ? SV_LIT(".") : sv_sub(filename, 0, slash));
    Str spec = str_from(base);
    str_append_cstr(&spec, ":./");
    str_append(&spec, slash == SV_NPOS ? filename : sv_tail(filename, slash + 1));
    const StrView argv[] = {SV_LIT("git"), SV_LIT("show"), str_view(&spec)};
    const JobCallbacks callbacks = {
        .ctx = job, .ctx_free = git_show_free, .on_stdout = git_show_stdout,
        .on_stderr = git_show_stderr, .on_exit = on_exit
    };
    git_spawn(argv, sizeof(argv) / sizeof(*argv), str_cstr(&dir), &callbacks);
    str_free(&dir);
    str_free(&spec);
}

static void gutter_show_exit(void *context, int code) {
    EditorGitShowJob *job = context;
    BufferCore *buffer = editor_git_buffer(job->editor, job->buffer_id);
    editor_git_gutter_complete(job->editor, buffer, job->buffer_id, job->ns, job->request,
                               &job->lines, str_view(&job->error), code);
}

void editor_git_gutter_refresh(EditorState *editor, int id, int ns, StrView base) {
    BufferCore *buffer = editor_git_buffer(editor, id);
    if (!buffer || !buffer->filename.len || !editor_git_text_buffer(editor, id)) return;
    EditorGitShowJob *job = xcalloc(1, sizeof(*job));
    job->editor = editor;
    job->buffer_id = id;
    job->ns = ns;
    job->filename = str_from(str_view(&buffer->filename));
    job->request = editor_git_gutter_begin(editor, id, str_view(&job->filename), base);
    spawn_show(job, base, gutter_show_exit);
}

void editor_git_gutter_clear(EditorState *editor, int ns) {
    for (size_t i = 0; i < intmap_len(&editor->git_signs_); ++i) {
        int id = (int)intmap_key_at(&editor->git_signs_, i);
        BufferCore *buffer = editor_git_buffer(editor, id);
        if (buffer) editor_decorations_remove(&buffer->decorations, ns);
    }
    editor_git_gutter_free(editor);
}

typedef struct EditorGitStageJob {
    Str filename;
    StrList lines;
    long start, count;
} EditorGitStageJob;

static void stage_job_free(void *context) {
    EditorGitStageJob *job = context;
    str_free(&job->filename);
    strlist_free(&job->lines);
    free(job);
}

static int stage_job_run(void *context, Str *out, Str *error, const GitCancel *cancel) {
    (void)out;
    (void)cancel;
    EditorGitStageJob *job = context;
    StrView *lines = diff_views(&job->lines);
    bool ok = editor_git_stage_lines(str_cstr(&job->filename), job->start, job->count, lines, job->lines.len, error);
    free(lines);
    return ok ? 0 : 1;
}

static void git_notice(EditorState *editor, StrView message, EditorNotifyLevel level) {
    editor_notify_push(editor, message, level, (StrView){0}, NULL, 0, 0, 0, false);
}

static void stage_job_exit(void *context, int code) {
    EditorState *editor = context;
    if (code == 0) {
        git_notice(editor, SV_LIT("Staged hunk"), EDITOR_NOTIFY_INFO);
        editor_git_gutter_invalidate(editor, -1);
    } else {
        git_notice(editor, SV_LIT("Staging the hunk failed"), EDITOR_NOTIFY_ERROR);
    }
}

static void stage_show_exit(void *context, int code) {
    EditorGitShowJob *show = context;
    EditorState *editor = show->editor;
    if (code != 0 && !editor_git_path_is_new(str_view(&show->error))) {
        git_notice(editor, SV_LIT("Can't stage: no git index here"), EDITOR_NOTIFY_ERROR);
        return;
    }
    BufferCore *buffer = editor_git_buffer(editor, show->buffer_id);
    if (!buffer || buffer->deleted || !sv_eq(str_view(&buffer->filename), str_view(&show->filename))) return;
    StrView *old = code == 0 ? diff_views(&show->lines) : NULL;
    StrView *current = diff_views(&buffer->lines);
    TextDiffHunks hunks = {0};
    text_diff_myers(old, code == 0 ? show->lines.len : 0, current, buffer->lines.len, &hunks);
    free(old);
    const TextDiffHunk *hunk = editor_git_hunk_at(hunks.items, hunks.len, show->row);
    if (hunk) {
        EditorGitStageJob *job = xcalloc(1, sizeof(*job));
        job->filename = str_from(str_view(&show->filename));
        job->start = hunk->old_start > 0 ? hunk->old_start - 1 : 0;
        job->count = hunk->old_count;
        for (int i = 0; i < hunk->new_count; ++i) {
            int64_t line = (int64_t)hunk->new_start - 1 + i;
            strlist_push(&job->lines, line >= 0 && (uint64_t)line < buffer->lines.len ? current[line] : (StrView){0});
        }
        const GitTask task = {.ctx = job, .run = stage_job_run, .free = stage_job_free};
        const JobCallbacks callbacks = {.ctx = editor, .on_exit = stage_job_exit};
        git_spawn_task(task, &callbacks, "git stage hunk (in-house)");
    } else {
        git_notice(editor, SV_LIT("No unstaged hunk under cursor"), EDITOR_NOTIFY_WARN);
    }
    array_free(&hunks);
    free(current);
}

void editor_git_stage_hunk(EditorState *editor, int id, int row) {
    BufferCore *buffer = editor_git_buffer(editor, id);
    if (!buffer || !buffer->filename.len) {
        git_notice(editor, SV_LIT("No hunk under cursor"), EDITOR_NOTIFY_WARN);
        return;
    }
    EditorGitShowJob *job = xcalloc(1, sizeof(*job));
    job->editor = editor;
    job->buffer_id = id;
    job->row = row;
    job->filename = str_from(str_view(&buffer->filename));
    spawn_show(job, (StrView){0}, stage_show_exit);
}

void editor_git_gutter_tick(EditorState *editor, int id, StrView base, bool line_hl) {
    BufferCore *buffer = editor_git_buffer(editor, id);
    StrView filename = buffer ? str_view(&buffer->filename) : (StrView){0};
    if (editor_git_gutter_due(editor, id, filename, base, line_hl) && filename.len &&
        editor_git_text_buffer(editor, id))
        editor_git_gutter_refresh(editor, id, editor_git_namespace(editor), base);
}

Str editor_git_gutter_summary(const EditorState *editor, int id) {
    const EditorGitSigns *state = editor_git_gutter_signs(editor, id);
    return state ? editor_git_hunk_summary(state->hunks.items, state->hunks.len) : (Str){0};
}

int editor_git_gutter_jump(const EditorState *editor, int id, int row, bool forward) {
    const EditorGitSigns *state = editor_git_gutter_signs(editor, id);
    return state ? editor_git_jump_hunk(state->hunks.items, state->hunks.len, row, forward) : 0;
}

bool editor_git_gutter_preview(EditorState *editor, int id, int row, Str *preview) {
    const EditorGitSigns *state = editor_git_gutter_signs(editor, id);
    if (!state) return false;
    const TextDiffHunk *hunk = editor_git_hunk_at(state->hunks.items, state->hunks.len, row);
    BufferCore *buffer = editor_git_buffer(editor, id);
    if (!hunk || !buffer) return false;
    *preview = editor_git_hunk_preview(hunk, &state->base_lines, &buffer->lines);
    return true;
}

void editor_git_gutter_reset(EditorState *editor, int id, int row, StrView base) {
    const EditorGitSigns *state = editor_git_gutter_signs(editor, id);
    const TextDiffHunk *hunk = state ? editor_git_hunk_at(state->hunks.items, state->hunks.len, row) : NULL;
    if (!hunk) {
        git_notice(editor, SV_LIT("No hunk under cursor"), EDITOR_NOTIFY_WARN);
        return;
    }
    StrList replacement = {0};
    editor_git_hunk_reset_lines(hunk, &state->base_lines, &replacement);
    int start = hunk->new_start - 1;
    editor_git_replace_lines(editor, start, start + hunk->new_count, &replacement);
    strlist_free(&replacement);
    editor_git_gutter_refresh(editor, id, editor_git_namespace(editor), base);
}
