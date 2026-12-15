#ifndef MEP_JAVA_GJF_OPS_H
#define MEP_JAVA_GJF_OPS_H

#include "java_gjf_layout.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum JavaGjfOpKind {
    JAVA_GJF_OP_DOC, JAVA_GJF_OP_TOKEN, JAVA_GJF_OP_SPACE, JAVA_GJF_OP_BREAK,
    JAVA_GJF_OP_TRIVIA, JAVA_GJF_OP_OPEN, JAVA_GJF_OP_CLOSE,
} JavaGjfOpKind;

typedef struct JavaGjfOp {
    JavaGjfOpKind kind;
    JavaGjfDoc *doc;
    const JavaGjfIndent *indent, *trailing_indent;
    size_t group;
    bool real;
} JavaGjfOp;

typedef ARRAY(JavaGjfOp) JavaGjfOps;

typedef struct JavaGjfCursor {
    size_t group, partial_boundary;
    int position, depth;
} JavaGjfCursor;

typedef struct JavaGjfDiagnostic {
    Str message;
    int line;
} JavaGjfDiagnostic;

typedef struct JavaGjfOpsBuilder {
    const JavaGjfInput *input;
    JavaGjfOutput *output;
    JavaGjfCursor cursor;
    JavaGjfOps ops;
    Arena arena;
    ARRAY(JavaGjfDoc *) docs;
    IntMap const_indents;
    const JavaGjfIndent *zero;
    JavaGjfDoc *space;
} JavaGjfOpsBuilder;

void java_gjf_ops_init(JavaGjfOpsBuilder *builder, const JavaGjfInput *input, JavaGjfOutput *output);
void java_gjf_ops_destroy(JavaGjfOpsBuilder *builder);
const JavaGjfIndent *java_gjf_ops_const(JavaGjfOpsBuilder *builder, int value);
const JavaGjfIndent *java_gjf_ops_if(JavaGjfOpsBuilder *builder, const JavaGjfBreakTag *cond,
                                    const JavaGjfIndent *when_true, const JavaGjfIndent *when_false);
JavaGjfBreakTag *java_gjf_ops_tag(JavaGjfOpsBuilder *builder);
bool java_gjf_ops_check(const JavaGjfOpsBuilder *builder, int previous, JavaGjfDiagnostic *diagnostic);
bool java_gjf_ops_sync(JavaGjfOpsBuilder *builder, int position, JavaGjfDiagnostic *diagnostic);
bool java_gjf_ops_drain(JavaGjfOpsBuilder *builder, JavaGjfDiagnostic *diagnostic);
void java_gjf_ops_open(JavaGjfOpsBuilder *builder, const JavaGjfIndent *indent);
bool java_gjf_ops_close(JavaGjfOpsBuilder *builder, JavaGjfDiagnostic *diagnostic);
const JavaGjfInputToken *java_gjf_ops_peek(const JavaGjfOpsBuilder *builder, int skip);
bool java_gjf_ops_token(JavaGjfOpsBuilder *builder, StrView text, bool required,
                       const JavaGjfIndent *indent, const JavaGjfIndent *trailing_indent,
                       JavaGjfDiagnostic *diagnostic);
bool java_gjf_ops_chars(JavaGjfOpsBuilder *builder, StrView text, JavaGjfDiagnostic *diagnostic);
void java_gjf_ops_space(JavaGjfOpsBuilder *builder);
void java_gjf_ops_break(JavaGjfOpsBuilder *builder, JavaGjfFillMode mode, StrView flat,
                        const JavaGjfIndent *indent, JavaGjfBreakTag *tag);
void java_gjf_ops_mark(JavaGjfOpsBuilder *builder);
void java_gjf_ops_blank(JavaGjfOpsBuilder *builder, JavaGjfBlankKind kind,
                        const JavaGjfBreakTag *const *tags, size_t count);
JavaGjfOps java_gjf_ops_build(JavaGjfOpsBuilder *builder);
void java_gjf_ops_free(JavaGjfOps *ops);

/** @brief Builds a tree from a balanced operation stream. The builder owns the nodes. */
JavaGjfDoc *java_gjf_ops_tree(JavaGjfOpsBuilder *builder, const JavaGjfOps *ops);

#ifdef __cplusplus
}
#endif
#endif
