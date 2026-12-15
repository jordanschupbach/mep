#ifndef MEP_EDITOR_GIT_H
#define MEP_EDITOR_GIT_H

#include "text_diff.h"

#ifdef __cplusplus
extern "C" {
#endif

struct EditorState;
struct BufferCore;

typedef struct EditorGitSigns {
    TextDiffHunks hunks;
    StrList base_lines;
    Str base, filename;
    uint64_t request;
    int change_epoch;
    bool line_hl, pending, valid;
    double last_run;
} EditorGitSigns;

struct BufferCore *editor_git_buffer(struct EditorState *editor, int id);
bool editor_git_text_buffer(const struct EditorState *editor, int id);
void editor_git_gutter_refresh(struct EditorState *editor, int id, int ns, StrView base);
void editor_git_gutter_clear(struct EditorState *editor, int ns);
void editor_git_stage_hunk(struct EditorState *editor, int id, int row);

int editor_git_current_buffer(const struct EditorState *editor);
int editor_git_current_row(const struct EditorState *editor);
int editor_git_namespace(struct EditorState *editor);
void editor_git_replace_lines(struct EditorState *editor, int first, int end, const StrList *lines);
void editor_git_gutter_tick(struct EditorState *editor, int id, StrView base, bool line_hl);
Str editor_git_gutter_summary(const struct EditorState *editor, int id);
int editor_git_gutter_jump(const struct EditorState *editor, int id, int row, bool forward);
bool editor_git_gutter_preview(struct EditorState *editor, int id, int row, Str *preview);
void editor_git_gutter_reset(struct EditorState *editor, int id, int row, StrView base);

uint64_t editor_git_gutter_begin(struct EditorState *editor, int id, StrView filename, StrView base);
void editor_git_gutter_complete(struct EditorState *editor, struct BufferCore *buffer, int id, int ns,
                                uint64_t request, const StrList *lines, StrView error, int code);
bool editor_git_gutter_due(struct EditorState *editor, int id, StrView filename, StrView base, bool line_hl);
void editor_git_gutter_invalidate(struct EditorState *editor, int id);
void editor_git_gutter_free(struct EditorState *editor);
const EditorGitSigns *editor_git_gutter_signs(const struct EditorState *editor, int id);
bool editor_git_path_is_new(StrView error);

int editor_git_hunk_anchor(const TextDiffHunk *hunk);
const TextDiffHunk *editor_git_hunk_at(const TextDiffHunk *hunks, size_t count, int row);
int editor_git_jump_hunk(const TextDiffHunk *hunks, size_t count, int row, bool forward);
Str editor_git_hunk_summary(const TextDiffHunk *hunks, size_t count);
Str editor_git_hunk_preview(const TextDiffHunk *hunk, const StrList *base, const StrList *current);
void editor_git_hunk_reset_lines(const TextDiffHunk *hunk, const StrList *base, StrList *out);

bool editor_git_stage_lines(const char *path, long start, long count, const StrView *added, size_t added_count,
                            Str *error);

#ifdef __cplusplus
}
#endif
#endif
