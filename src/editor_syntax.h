#ifndef MEP_EDITOR_SYNTAX_H
#define MEP_EDITOR_SYNTAX_H

#include "editor_buffer_core.h"

#ifdef __cplusplus
extern "C" {
#endif

void editor_syntax_highlight_csv(BufferCore *buffer, int ns);
void editor_syntax_highlight_fallback(BufferCore *buffer, int ns, const StrMap *keywords, StrView comment_prefix);

typedef struct EditorTodoMatch {
    int row, col_start, col_end;
    const char *keyword;
} EditorTodoMatch;

typedef ARRAY(EditorTodoMatch) EditorTodoMatches;

void editor_syntax_todo_matches(const BufferCore *buffer, EditorTodoMatches *out);
const Str *editor_syntax_capture_group(const StrMap *groups, StrView capture);
void editor_syntax_add_capture(BufferCore *buffer, int ns, int row, int col_start, int col_end,
                               int priority, const Str *group);
void editor_syntax_highlight_text(BufferCore *buffer, int ns, StrView filetype, StrView text, StrView key,
                                  int row_offset, const StrMap *groups);

typedef struct EditorSyntaxSpan {
    int col_start, col_end;
    StrView group;
} EditorSyntaxSpan;

struct EditorState;

int editor_syntax_reconcile(BufferCore *buffer, int ns, const EditorSyntaxSpan *spans,
                            const uint32_t *row_start, size_t rows);
void editor_syntax_highlight_buffer(struct EditorState *editor, BufferCore *buffer, int buffer_id,
                                    int ns, StrView filetype, StrView cache_key, const StrMap *groups);
typedef void EditorSyntaxResolveLanguage(void *context, StrView language, Str *filetype);
void editor_syntax_highlight_mepml(struct EditorState *editor, BufferCore *buffer, int buffer_id, int ns,
                                   const StrMap *document_groups, const StrMap *code_groups,
                                   EditorSyntaxResolveLanguage *resolve_language, void *context);
void editor_syntax_cache_free(struct EditorState *editor);

#ifdef __cplusplus
}
#endif

#endif
