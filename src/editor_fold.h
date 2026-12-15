#ifndef MEP_EDITOR_FOLD_H
#define MEP_EDITOR_FOLD_H

#include "editor_buffer_core.h"

#ifdef __cplusplus
extern "C" {
#endif

struct EditorState;

void editor_fold_create(BufferCore *buffer, int start, int end, bool closed, StrView provider);
void editor_fold_clear_provider(BufferCore *buffer, StrView provider);
void editor_fold_recompute_org(BufferCore *buffer);
void editor_fold_recompute_marker(BufferCore *buffer);
void editor_fold_normalize(BufferCore *buffer);
void editor_fold_normalize_if_stale(BufferCore *buffer);
bool editor_fold_closed_at(const BufferCore *buffer, int row);
void editor_fold_toggle_at(BufferCore *buffer, int row);
void editor_fold_toggle_start(BufferCore *buffer, int row);
void editor_fold_set_at(BufferCore *buffer, int row, bool closed, bool recursive);
bool editor_fold_delete_at(BufferCore *buffer, int row, bool recursive);
void editor_fold_delete_all(BufferCore *buffer);
void editor_fold_reveal(BufferCore *buffer, int row);
int editor_fold_next_start(const BufferCore *buffer, int row);
int editor_fold_prev_end(const BufferCore *buffer, int row);
void editor_fold_enable(BufferCore *buffer, bool enabled);
int editor_fold_open_row(const BufferCore *buffer, int row, bool below);
void editor_fold_snap_panes(struct EditorState *editor, const BufferCore *buffer, int id);
int editor_fold_visible_step(const BufferCore *buffer, int row, int direction);
void editor_fold_set_all(BufferCore *buffer, bool closed);
void editor_fold_adjust_level(BufferCore *buffer, int delta);

#ifdef __cplusplus
}
#endif

#endif
