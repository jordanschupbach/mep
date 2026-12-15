#ifndef MEP_JAVA_GJF_LAYOUT_H
#define MEP_JAVA_GJF_LAYOUT_H

#include "java_gjf_output.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum JavaGjfDocKind {
    JAVA_GJF_LEVEL, JAVA_GJF_TOKEN, JAVA_GJF_SPACE, JAVA_GJF_BREAK, JAVA_GJF_TRIVIA,
} JavaGjfDocKind;

typedef enum JavaGjfFillMode {
    JAVA_GJF_UNIFIED, JAVA_GJF_INDEPENDENT, JAVA_GJF_FORCED,
} JavaGjfFillMode;

typedef struct JavaGjfLayoutState {
    int last_indent, indent, column;
    bool must_break;
} JavaGjfLayoutState;

typedef struct JavaGjfIndent {
    int n;
    const JavaGjfBreakTag *cond;
    const struct JavaGjfIndent *then_indent, *else_indent;
} JavaGjfIndent;

int java_gjf_indent_value(const JavaGjfIndent *indent);
void java_gjf_record_break(JavaGjfBreakTag *tag, bool broken);

typedef struct JavaGjfDoc {
    JavaGjfDocKind kind;
    ARRAY(struct JavaGjfDoc *) children;
    const JavaGjfIndent *indent;
    JavaGjfBreakTag *tag;
    JavaGjfFillMode mode;
    StrView original, value;
    int index, length16;
    bool width_ready, flat_ready, range_ready, one_line, broken;
    int width, new_indent;
    Str flat, rewritten;
    JavaGjfRange range;
} JavaGjfDoc;

typedef struct JavaGjfLayout {
    StrView separator;
    bool format_javadoc;
} JavaGjfLayout;

void java_gjf_doc_free(JavaGjfDoc *doc);
void java_gjf_doc_add(JavaGjfDoc *parent, JavaGjfDoc *child);
int java_gjf_doc_width(JavaGjfDoc *doc);
StrView java_gjf_doc_flat(JavaGjfDoc *doc);
JavaGjfRange java_gjf_doc_range(JavaGjfDoc *doc);
JavaGjfLayoutState java_gjf_doc_breaks(JavaGjfDoc *doc, const JavaGjfLayout *layout,
                                      int max_width, JavaGjfLayoutState state);
JavaGjfLayoutState java_gjf_break_at(JavaGjfDoc *doc,
                                    JavaGjfLayoutState state, int last_indent, bool broken);
void java_gjf_doc_write(JavaGjfDoc *doc, JavaGjfOutput *out, const JavaGjfInput *input);

#ifdef __cplusplus
}
#endif
#endif
