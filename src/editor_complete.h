#ifndef MEP_EDITOR_COMPLETE_H
#define MEP_EDITOR_COMPLETE_H

#include "editor_buffer_core.h"

#ifdef __cplusplus
extern "C" {
#endif

struct EditorState;

typedef struct CompletionQuery {
    Str last_prefix, dismissed_prefix;
    bool last_valid;
} CompletionQuery;

typedef struct SnippetParsedField {
    int number;
    CursorPos start, end;
    StrList choices;
    size_t order;
} SnippetParsedField;

typedef struct SnippetParsedMirror {
    int number;
    CursorPos start, end;
} SnippetParsedMirror;

typedef ARRAY(SnippetParsedField) SnippetParsedFields;
typedef ARRAY(SnippetParsedMirror) SnippetParsedMirrors;

typedef struct SnippetParseResult {
    StrList lines;
    SnippetParsedFields fields;
    SnippetParsedMirrors mirrors;
} SnippetParseResult;

void editor_snippet_parse(const StrView *body, size_t count, SnippetParseResult *out);
void editor_snippet_parse_free(SnippetParseResult *result);

typedef struct SnippetBufferEdit {
    CursorPos start, old_end, new_end;
} SnippetBufferEdit;

void editor_snippet_snapshot(StrList *snapshot, const StrList *lines);
bool editor_snippet_diff(const StrList *before, const StrList *after, const CursorPos *cursor_hint,
                         SnippetBufferEdit *edit);
void editor_snippet_map_position(CursorPos *position, const SnippetBufferEdit *edit, bool right_gravity);
bool editor_snippet_crosses_region(const SnippetBufferEdit *edit, CursorPos start, CursorPos end);
void editor_snippet_replace(BufferCore *buffer, CursorPos start, CursorPos end, StrView text, SnippetBufferEdit *edit);

typedef struct SnippetPosition {
#ifdef __cplusplus
    int row = 0, col = 0;
    bool operator==(const SnippetPosition &other) const { return row == other.row && col == other.col; }
    bool operator<(const SnippetPosition &other) const {
        return row < other.row || (row == other.row && col < other.col);
    }
    bool operator<=(const SnippetPosition &other) const { return !(other < *this); }
#else
    int row, col;
#endif
} SnippetPosition;

typedef struct SnippetSessionStop {
    int num;
    SnippetPosition s, e;
#ifdef __cplusplus
    mep_cxx::StrListField choices;
#else
    StrList choices;
#endif
    int choice;
} SnippetSessionStop;

typedef struct SnippetSessionMirror {
    int num;
    SnippetPosition s, e;
} SnippetSessionMirror;

typedef struct SnippetSession {
    int buffer_id;
#ifdef __cplusplus
    mep_cxx::ListField<SnippetSessionStop> stops;
    mep_cxx::ListField<SnippetSessionMirror> mirrors;
#else
    ARRAY(SnippetSessionStop) stops;
    ARRAY(SnippetSessionMirror) mirrors;
#endif
    int index;
    SnippetPosition region_s, region_e;
} SnippetSession;

#ifdef __cplusplus
typedef mep_cxx::ListField<SnippetSession> SnippetSessions;
#else
typedef ARRAY(SnippetSession) SnippetSessions;
#endif

void editor_snippet_session_push(SnippetSessions *sessions, SnippetParseResult *parsed, int buffer_id, int row,
                                int first_indent, int continuation_indent, const SnippetBufferEdit *edit);
void editor_snippet_sessions_truncate(SnippetSessions *sessions, size_t count);
void editor_snippet_sessions_free(SnippetSessions *sessions);
void editor_snippet_sessions_apply(SnippetSessions *sessions, const SnippetBufferEdit *edit);
void editor_snippet_choose(SnippetSessionStop *stop, int direction);

StrView editor_completion_first_word(StrView line);
void editor_completion_query_free(CompletionQuery *query);
void editor_completion_reset_query(CompletionQuery *query);
void editor_completion_invalidate(struct EditorState *state, CompletionQuery *query);
bool editor_completion_prepare(struct EditorState *state, CompletionQuery *query, StrView line,
                               CursorPos cursor, bool note, bool keyword, double now, StrView *prefix, int *start);
void editor_completion_select(struct EditorState *state, size_t count, bool next);
void editor_completion_publish(struct EditorState *state, int start);
void editor_completion_dismiss(struct EditorState *state, CompletionQuery *query, StrView line, CursorPos cursor);
void editor_completion_force(struct EditorState *state, CompletionQuery *query, StrView line, CursorPos cursor);
bool editor_completion_can_accept(struct EditorState *state, size_t count);
void editor_completion_replace(struct EditorState *state, BufferCore *buffer, CursorPos *cursor, StrView word);

#ifdef __cplusplus
}
#endif

#endif
