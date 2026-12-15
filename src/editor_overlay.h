#ifndef MEP_EDITOR_OVERLAY_H
#define MEP_EDITOR_OVERLAY_H

#include "base/str.h"
#include "base/array.h"

#ifdef __cplusplus
extern "C" {
#endif

struct EditorState;

typedef enum OverlayDecision {
    OVERLAY_PENDING,
    OVERLAY_CANCEL,
    OVERLAY_ACCEPT,
    OVERLAY_HANDLED,
} OverlayDecision;

typedef struct OverlayPromptKeys {
    bool left, right, home, end, backspace, del, clear_to_start;
} OverlayPromptKeys;

typedef struct OverlaySelectKeys {
    bool escape, enter, ctrl_next, ctrl_previous, down, up;
} OverlaySelectKeys;

typedef struct OverlaySelectOps {
    size_t (*count)(void *context);
    int (*next_char)(void *context);
    bool (*key)(void *context, int reference, char key, int index);
} OverlaySelectOps;

void editor_overlay_restore(struct EditorState *state);
void editor_overlay_begin_prompt(struct EditorState *state, Str *input, StrView initial, int callback, bool masked);
void editor_overlay_begin_confirm(struct EditorState *state, int callback, bool default_yes, bool danger);
void editor_overlay_begin_select(struct EditorState *state, int callback, int key_callback);
OverlayDecision editor_overlay_decide(bool escape, bool enter);
void editor_overlay_prompt_edit(Str *text, size_t *cursor, OverlayPromptKeys keys, StrView clipboard);
void editor_overlay_prompt_type(Str *text, size_t *cursor, int codepoint);
OverlayDecision editor_overlay_confirm(bool escape, bool enter, bool default_yes, int codepoint);
OverlayDecision editor_overlay_select(struct EditorState *state, OverlaySelectKeys keys,
                                      const OverlaySelectOps *ops, void *context);

Str editor_overlay_normalize_sequence(StrView sequence);
Str editor_overlay_display_sequence(StrView sequence);

typedef struct OverlayRoamOps {
    int (*next_char)(void *context);
    int (*count)(void *context);
} OverlayRoamOps;

void editor_overlay_roam_edit(Str *query, int *selected, bool backspace, bool next, bool previous,
                              const OverlayRoamOps *ops, void *context);

typedef StrView (*OverlaySequenceAt)(const void *context, size_t index);

size_t editor_overlay_match_sequence(StrView prefix, size_t count, OverlaySequenceAt sequence_at,
                                     const void *context, bool *has_prefix);

typedef struct OverlayJumpPane {
    const StrList *lines;
    int pane_id, first_row, visible_lines, cursor_row, cursor_col;
} OverlayJumpPane;

typedef struct OverlayJumpMatch {
    int pane_id, row, col;
    char label[3];
} OverlayJumpMatch;

typedef ARRAY(OverlayJumpMatch) OverlayJumpMatches;

void editor_overlay_hint_matches(OverlayJumpPane pane, char target, OverlayJumpMatches *out);
void editor_overlay_quick_matches(const OverlayJumpPane *panes, size_t count, StrView query, OverlayJumpMatches *out);
void editor_overlay_jump_matches_free(OverlayJumpMatches *matches);

typedef struct OverlayHoverKeys {
    bool escape, down, up, left, right;
} OverlayHoverKeys;

typedef struct OverlayHoverOps {
    int (*next_char)(void *context);
    void (*yank)(void *context, StrView text, bool linewise);
    void (*leave)(void *context, bool close);
} OverlayHoverOps;

void editor_overlay_hover_enter(struct EditorState *state);
void editor_overlay_hover_input(struct EditorState *state, StrView text, OverlayHoverKeys keys,
                                const OverlayHoverOps *ops, void *context);

typedef enum OverlayPreviewAction {
    OVERLAY_PREVIEW_KEEP, OVERLAY_PREVIEW_DISMISS, OVERLAY_PREVIEW_ACTION, OVERLAY_PREVIEW_LEADER,
} OverlayPreviewAction;

OverlayPreviewAction editor_overlay_preview(const struct EditorState *state, bool dismiss, bool has_leader,
                                            int (*next_char)(void *), void *context);

typedef enum OverlaySettingKind {
    OVERLAY_SETTING_CHOICE, OVERLAY_SETTING_NUMBER, OVERLAY_SETTING_TEXT, OVERLAY_SETTING_SWITCH,
} OverlaySettingKind;

typedef struct OverlaySettingRow {
    OverlaySettingKind kind;
    bool wide, allow_custom;
} OverlaySettingRow;

typedef struct OverlaySettingsKeys {
    OverlayPromptKeys edit;
    bool escape, enter, down, up, ctrl_next, ctrl_previous;
} OverlaySettingsKeys;

typedef enum OverlaySettingsAction {
    OVERLAY_SETTINGS_CLOSE, OVERLAY_SETTINGS_SELECT, OVERLAY_SETTINGS_CLEAR, OVERLAY_SETTINGS_COMMIT,
    OVERLAY_SETTINGS_LIST_CLOSE, OVERLAY_SETTINGS_LIST_CLAMP, OVERLAY_SETTINGS_LIST_STEP,
    OVERLAY_SETTINGS_STAGE, OVERLAY_SETTINGS_APPLY,
} OverlaySettingsAction;

typedef struct OverlaySettingsOps {
    int (*count)(void *context);
    void (*row)(void *context, int index, OverlaySettingRow *row);
    int (*next_char)(void *context);
    void (*action)(void *context, OverlaySettingsAction action, int argument);
    size_t (*wide_count)(void *context);
    void (*wide_span)(void *context, size_t index, size_t *start, size_t *len);
} OverlaySettingsOps;

void editor_overlay_settings(struct EditorState *state, Str *pending, Str *filter, OverlaySettingsKeys keys,
                             const OverlaySettingsOps *ops, void *context);
int editor_overlay_choice_step(int current, int count, int direction);
int editor_overlay_visible_choice(const int *matches, size_t count, int current, int direction);

#ifdef __cplusplus
}
#endif

#endif
