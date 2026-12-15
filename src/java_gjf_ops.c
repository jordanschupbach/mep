// Operation assembly from google-java-format 1.36.1.
// Copyright 2015 Google Inc. Licensed under the Apache License, Version 2.0.

#include "java_gjf_ops.h"

#include <limits.h>

static void cursor_init(JavaGjfCursor *cursor) {
    *cursor = (JavaGjfCursor){.partial_boundary = SIZE_MAX, .position = INT_MIN};
}

static int cursor_line(const JavaGjfCursor *cursor, const JavaGjfInput *input) {
    return cursor->position < 0 ? 0 : java_gjf_input_line_number(input, cursor->position);
}

static bool cursor_check(const JavaGjfCursor *cursor, const JavaGjfInput *input,
                           int previous, JavaGjfDiagnostic *diagnostic) {
    if (cursor->depth == previous) return true;
    diagnostic->message = str_printf("saw %d unclosed ops", cursor->depth);
    diagnostic->line = cursor_line(cursor, input);
    return false;
}

static const JavaGjfInputToken *group_token(const JavaGjfInput *input, size_t group) {
    return &input->tokens.items[input->groups.items[group].token];
}

static bool cursor_sync(JavaGjfCursor *cursor, const JavaGjfInput *input,
                          int position, JavaGjfDiagnostic *diagnostic) {
    if (position <= cursor->position) return true;
    cursor->position = position;
    if (cursor->group >= input->groups.len) return true;
    const JavaGjfInputToken *token = group_token(input, cursor->group);
    if (position <= token->position) return true;
    ++cursor->group;
    str_append_cstr(&diagnostic->message, "did not generate token \"");
    str_append(&diagnostic->message, token->text);
    str_push(&diagnostic->message, '"');
    diagnostic->line = cursor_line(cursor, input);
    return false;
}

static JavaGjfRange cursor_drain(JavaGjfCursor *cursor, const JavaGjfInput *input) {
    size_t first = cursor->group;
    int position = (int)input->source.len + 1;
    if (position > cursor->position) {
        while (cursor->group < input->groups.len && position > group_token(input, cursor->group)->position)
            ++cursor->group;
    }
    cursor->position = position;
    return (JavaGjfRange){(int)first, (int)cursor->group};
}

static size_t cursor_peek(const JavaGjfCursor *cursor, const JavaGjfInput *input, int skip) {
    size_t group = cursor->group + (size_t)skip;
    return group < input->groups.len ? group : SIZE_MAX;
}

static size_t cursor_token(JavaGjfCursor *cursor, const JavaGjfInput *input, StrView generated,
                             bool required, JavaGjfDiagnostic *diagnostic) {
    size_t group = cursor_peek(cursor, input, 0);
    StrView expected = group == SIZE_MAX ? SV_LIT("null") : group_token(input, group)->original;
    if (group != SIZE_MAX && sv_eq(expected, generated)) return cursor->group++;
    if (required) {
        str_append_cstr(&diagnostic->message, "expected token: '");
        str_append(&diagnostic->message, expected);
        str_append_cstr(&diagnostic->message, "'; generated ");
        str_append(&diagnostic->message, generated);
        str_append_cstr(&diagnostic->message, " instead");
        diagnostic->line = cursor_line(cursor, input);
    }
    return SIZE_MAX;
}

static bool cursor_mark(JavaGjfCursor *cursor, const JavaGjfInput *input, JavaGjfRange *range) {
    size_t first = cursor->partial_boundary;
    cursor->partial_boundary = cursor->group;
    if (first == SIZE_MAX || first == cursor->group) return false;
    size_t start = input->groups.items[first].start;
    size_t end = input->groups.items[cursor->group - 1].end;
    *range = (JavaGjfRange){input->tokens.items[start].index, input->tokens.items[end].index};
    return true;
}

static int cursor_blank_token(const JavaGjfCursor *cursor, const JavaGjfInput *input) {
    size_t group = cursor_peek(cursor, input, 0);
    return group == SIZE_MAX ? -1 : input->tokens.items[input->groups.items[group].start].index;
}

static JavaGjfDoc *make_doc(JavaGjfOpsBuilder *builder, JavaGjfDocKind kind) {
    JavaGjfDoc *doc = arena_calloc(&builder->arena, 1, sizeof(*doc));
    doc->kind = kind;
    array_push(&builder->docs, doc);
    return doc;
}

static JavaGjfDoc *token_doc(JavaGjfOpsBuilder *builder, JavaGjfDocKind kind, const JavaGjfInputToken *token) {
    JavaGjfDoc *doc = make_doc(builder, kind);
    doc->original = token->original;
    doc->value = token->text;
    doc->index = token->index;
    doc->length16 = token->len16;
    return doc;
}

const JavaGjfIndent *java_gjf_ops_const(JavaGjfOpsBuilder *builder, int value) {
    bool added;
    const JavaGjfIndent **slot = intmap_put(&builder->const_indents, (uint64_t)value, &added);
    if (added) {
        JavaGjfIndent *indent = arena_calloc(&builder->arena, 1, sizeof(*indent));
        indent->n = value;
        *slot = indent;
    }
    return *slot;
}

const JavaGjfIndent *java_gjf_ops_if(JavaGjfOpsBuilder *builder, const JavaGjfBreakTag *cond,
                                    const JavaGjfIndent *when_true, const JavaGjfIndent *when_false) {
    JavaGjfIndent *indent = arena_calloc(&builder->arena, 1, sizeof(*indent));
    indent->cond = cond;
    indent->then_indent = when_true;
    indent->else_indent = when_false;
    return indent;
}

JavaGjfBreakTag *java_gjf_ops_tag(JavaGjfOpsBuilder *builder) {
    return arena_calloc(&builder->arena, 1, sizeof(JavaGjfBreakTag));
}

void java_gjf_ops_init(JavaGjfOpsBuilder *builder, const JavaGjfInput *input, JavaGjfOutput *output) {
    *builder = (JavaGjfOpsBuilder){.input = input, .output = output};
    cursor_init(&builder->cursor);
    arena_init(&builder->arena);
    intmap_init(&builder->const_indents, sizeof(const JavaGjfIndent *));
    builder->zero = java_gjf_ops_const(builder, 0);
    builder->space = make_doc(builder, JAVA_GJF_SPACE);
}

void java_gjf_ops_destroy(JavaGjfOpsBuilder *builder) {
    for (size_t i = 0; i < builder->docs.len; ++i) java_gjf_doc_free(builder->docs.items[i]);
    array_free(&builder->docs);
    java_gjf_ops_free(&builder->ops);
    intmap_free(&builder->const_indents);
    arena_free(&builder->arena);
}

bool java_gjf_ops_check(const JavaGjfOpsBuilder *builder, int previous, JavaGjfDiagnostic *diagnostic) {
    return cursor_check(&builder->cursor, builder->input, previous, diagnostic);
}

bool java_gjf_ops_sync(JavaGjfOpsBuilder *builder, int position, JavaGjfDiagnostic *diagnostic) {
    return cursor_sync(&builder->cursor, builder->input, position, diagnostic);
}

static void add_token(JavaGjfOpsBuilder *builder, size_t group, bool real,
                      const JavaGjfIndent *indent, const JavaGjfIndent *trailing_indent) {
    JavaGjfDoc *doc = token_doc(builder, JAVA_GJF_TOKEN, group_token(builder->input, group));
    JavaGjfOp op = {.kind = JAVA_GJF_OP_TOKEN, .doc = doc, .indent = indent,
                     .trailing_indent = trailing_indent, .group = group, .real = real};
    array_push(&builder->ops, op);
}

bool java_gjf_ops_drain(JavaGjfOpsBuilder *builder, JavaGjfDiagnostic *diagnostic) {
    JavaGjfRange groups = cursor_drain(&builder->cursor, builder->input);
    for (int i = groups.lo; i < groups.hi; ++i)
        add_token(builder, (size_t)i, false, builder->zero, NULL);
    return java_gjf_ops_check(builder, 0, diagnostic);
}

void java_gjf_ops_open(JavaGjfOpsBuilder *builder, const JavaGjfIndent *indent) {
    ++builder->cursor.depth;
    JavaGjfOp op = {.kind = JAVA_GJF_OP_OPEN, .indent = indent};
    array_push(&builder->ops, op);
}

bool java_gjf_ops_close(JavaGjfOpsBuilder *builder, JavaGjfDiagnostic *diagnostic) {
    if (--builder->cursor.depth < 0) {
        diagnostic->message = str_from_cstr("internal error: unbalanced close");
        diagnostic->line = cursor_line(&builder->cursor, builder->input);
        return false;
    }
    JavaGjfOp op = {.kind = JAVA_GJF_OP_CLOSE};
    array_push(&builder->ops, op);
    return true;
}

const JavaGjfInputToken *java_gjf_ops_peek(const JavaGjfOpsBuilder *builder, int skip) {
    size_t group = cursor_peek(&builder->cursor, builder->input, skip);
    return group == SIZE_MAX ? NULL : group_token(builder->input, group);
}

bool java_gjf_ops_token(JavaGjfOpsBuilder *builder, StrView text, bool required,
                       const JavaGjfIndent *indent, const JavaGjfIndent *trailing_indent,
                       JavaGjfDiagnostic *diagnostic) {
    size_t group = cursor_token(&builder->cursor, builder->input, text, required, diagnostic);
    if (group == SIZE_MAX) return !required;
    add_token(builder, group, true, indent, trailing_indent);
    return true;
}

bool java_gjf_ops_chars(JavaGjfOpsBuilder *builder, StrView text, JavaGjfDiagnostic *diagnostic) {
    for (size_t i = 0; i < text.len; ++i)
        if (!java_gjf_ops_token(builder, sv_sub(text, i, 1), true, builder->zero, NULL, diagnostic)) return false;
    return true;
}

void java_gjf_ops_mark(JavaGjfOpsBuilder *builder) {
    JavaGjfRange range;
    if (cursor_mark(&builder->cursor, builder->input, &range))
        java_gjf_output_mark(builder->output, range.lo, range.hi);
}

void java_gjf_ops_blank(JavaGjfOpsBuilder *builder, JavaGjfBlankKind kind,
                        const JavaGjfBreakTag *const *tags, size_t count) {
    int token = cursor_blank_token(&builder->cursor, builder->input);
    if (token >= 0) java_gjf_output_blank(builder->output, token, kind, tags, count);
}

static bool line_comment(StrView text) { return sv_starts_with(text, SV_LIT("//")); }
static bool block_comment(StrView text) { return sv_starts_with(text, SV_LIT("/*")); }
static bool javadoc(StrView text) {
    // GJF's reference JDK treats triple slash as a line comment.
    return sv_starts_with(text, SV_LIT("/**")) && !sv_starts_with(text, SV_LIT("/***")) &&
           java_gjf_utf16_length(text) > 4;
}

static void add_break(JavaGjfOpsBuilder *builder, JavaGjfOps *ops, JavaGjfFillMode mode,
                      StrView flat, const JavaGjfIndent *indent, JavaGjfBreakTag *tag) {
    JavaGjfDoc *doc = make_doc(builder, JAVA_GJF_BREAK);
    doc->mode = mode;
    doc->indent = indent;
    doc->tag = tag;
    if (flat.len) doc->original = sv_make(arena_strndup(&builder->arena, flat.ptr, flat.len), flat.len);
    JavaGjfOp op = {.kind = JAVA_GJF_OP_BREAK, .doc = doc};
    array_push(ops, op);
}

void java_gjf_ops_break(JavaGjfOpsBuilder *builder, JavaGjfFillMode mode, StrView flat,
                        const JavaGjfIndent *indent, JavaGjfBreakTag *tag) {
    add_break(builder, &builder->ops, mode, flat, indent, tag);
}

static void add_forced(JavaGjfOpsBuilder *builder, JavaGjfOps *ops, const JavaGjfIndent *indent) {
    add_break(builder, ops, JAVA_GJF_FORCED, (StrView){0}, indent, NULL);
}

static void add_space(JavaGjfOpsBuilder *builder, JavaGjfOps *ops) {
    JavaGjfOp op = {.kind = JAVA_GJF_OP_SPACE, .doc = builder->space};
    array_push(ops, op);
}

void java_gjf_ops_space(JavaGjfOpsBuilder *builder) { add_space(builder, &builder->ops); }

static void add_trivia(JavaGjfOpsBuilder *builder, JavaGjfOps *ops, const JavaGjfInputToken *trivia) {
    JavaGjfOp op = {.kind = JAVA_GJF_OP_TRIVIA, .doc = token_doc(builder, JAVA_GJF_TRIVIA, trivia)};
    array_push(ops, op);
}

static void add_comment(JavaGjfOpsBuilder *builder, JavaGjfOps *ops, const JavaGjfInputToken *comment) {
    add_trivia(builder, ops, comment);
    if (!block_comment(comment->text)) add_forced(builder, ops, builder->zero);
}

static bool emit_leading(JavaGjfOpsBuilder *builder, JavaGjfOps *dst, const JavaGjfOp *op) {
    const JavaGjfInputGroup *group = &builder->input->groups.items[op->group];
    const JavaGjfInputToken *tokens = builder->input->tokens.items;
    int newlines = 0;
    bool space = false, last_comment = false, allow_blank = false;
    for (size_t i = 0; i < group->before.len; ++i) {
        const JavaGjfInputToken *before = &tokens[group->before.items[i]];
        if (java_gjf_is_newline(before->text)) {
            ++newlines;
        } else if (line_comment(before->text) || block_comment(before->text)) {
            bool line = line_comment(before->text), doc = javadoc(before->text);
            add_break(builder, dst, line ? JAVA_GJF_FORCED : JAVA_GJF_UNIFIED,
                      (StrView){0}, op->indent, NULL);
            add_comment(builder, dst, before);
            space = block_comment(before->text);
            newlines = 0;
            last_comment = true;
            if (doc) add_forced(builder, dst, builder->zero);
            allow_blank = line || (space && !doc);
        }
    }
    if (last_comment && newlines > 0) add_forced(builder, dst, builder->zero);
    else if (space) add_space(builder, dst);
    return allow_blank && newlines > 1;
}

static void emit_trailing(JavaGjfOpsBuilder *builder, JavaGjfOps *dst, const JavaGjfOp *op) {
    const JavaGjfInputGroup *group = &builder->input->groups.items[op->group];
    const JavaGjfInputToken *tokens = builder->input->tokens.items;
    for (size_t i = 0; i < group->after.len; ++i) {
        const JavaGjfInputToken *after = &tokens[group->after.items[i]];
        bool block = block_comment(after->text);
        if (!block && !line_comment(after->text)) continue;
        bool breaks = javadoc(after->text) || (block && op->trailing_indent);
        if (breaks) {
            const JavaGjfIndent *indent = op->trailing_indent ? op->trailing_indent : builder->zero;
            add_forced(builder, dst, indent);
        } else {
            add_space(builder, dst);
        }
        add_comment(builder, dst, after);
        if (breaks) add_forced(builder, dst, builder->zero);
    }
}

static void emit_drained(JavaGjfOpsBuilder *builder, JavaGjfOps *before_ops, JavaGjfOps *after_ops,
                         const JavaGjfOp *op) {
    const JavaGjfInputGroup *group = &builder->input->groups.items[op->group];
    const JavaGjfInputToken *tokens = builder->input->tokens.items;
    int newlines = 0;
    bool last_comment = false;
    for (size_t i = 0; i < group->before.len; ++i) {
        const JavaGjfInputToken *before = &tokens[group->before.items[i]];
        if (java_gjf_is_newline(before->text)) {
            ++newlines;
        } else if (line_comment(before->text) || block_comment(before->text)) {
            newlines = 0;
            last_comment = true;
        }
        if (last_comment && newlines > 0) add_forced(builder, before_ops, builder->zero);
        add_trivia(builder, before_ops, before);
    }
    for (size_t i = 0; i < group->after.len; ++i)
        add_trivia(builder, after_ops, &tokens[group->after.items[i]]);
}

static bool forced(JavaGjfOp op) {
    return op.kind == JAVA_GJF_OP_BREAK && op.doc->mode == JAVA_GJF_FORCED;
}

JavaGjfOps java_gjf_ops_build(JavaGjfOpsBuilder *builder) {
    java_gjf_ops_mark(builder);
    const JavaGjfOp *ops = builder->ops.items;
    size_t count = builder->ops.len;
    JavaGjfOps *inserted = calloc(count + 1, sizeof(*inserted));
    if (!inserted) abort();
    for (size_t i = 0; i < count; ++i) {
        const JavaGjfOp *op = &ops[i];
        if (op->kind != JAVA_GJF_OP_TOKEN) continue;
        size_t before = i, after = i + 1;
        while (before > 0 && ops[before - 1].kind == JAVA_GJF_OP_OPEN) --before;
        while (after < count && ops[after].kind == JAVA_GJF_OP_CLOSE) ++after;
        if (op->real) {
            if (emit_leading(builder, &inserted[before], op))
                java_gjf_output_blank(builder->output, op->doc->index, JAVA_GJF_BLANK_YES, NULL, 0);
            emit_trailing(builder, &inserted[after], op);
        } else {
            emit_drained(builder, &inserted[before], &inserted[after], op);
        }
    }

    JavaGjfOps result = {0};
    bool after_forced = false;
    for (size_t i = 0; i <= count; ++i) {
        for (size_t j = 0; j < inserted[i].len; ++j) {
            JavaGjfOp op = inserted[i].items[j];
            if (after_forced && op.kind == JAVA_GJF_OP_SPACE) continue;
            array_push(&result, op);
            after_forced = forced(op);
        }
        array_free(&inserted[i]);
        if (i == count) break;

        JavaGjfOp op = ops[i];
        if (after_forced && (op.kind == JAVA_GJF_OP_SPACE ||
            (op.kind == JAVA_GJF_OP_BREAK && java_gjf_indent_value(op.doc->indent) == 0 &&
             sv_eq(op.doc->original, SV_LIT(" "))))) continue;
        array_push(&result, op);
        if (op.kind != JAVA_GJF_OP_OPEN) after_forced = forced(op);
    }
    free(inserted);
    return result;
}

void java_gjf_ops_free(JavaGjfOps *ops) { array_free(ops); }

JavaGjfDoc *java_gjf_ops_tree(JavaGjfOpsBuilder *builder, const JavaGjfOps *ops) {
    JavaGjfDoc *base = make_doc(builder, JAVA_GJF_LEVEL);
    base->indent = builder->zero;
    ARRAY(JavaGjfDoc *) stack = {0};
    array_push(&stack, base);
    JavaGjfDoc *append_level = base;
    for (size_t i = 0; i < ops->len; ++i) {
        const JavaGjfOp *op = &ops->items[i];
        switch (op->kind) {
        case JAVA_GJF_OP_OPEN: {
            JavaGjfDoc *level = make_doc(builder, JAVA_GJF_LEVEL);
            level->indent = op->indent;
            array_push(&stack, level);
            break;
        }
        case JAVA_GJF_OP_CLOSE: {
            JavaGjfDoc *level = stack.items[--stack.len];
            java_gjf_doc_add(stack.items[stack.len - 1], level);
            break;
        }
        default:
            if (op->kind == JAVA_GJF_OP_BREAK) append_level = stack.items[stack.len - 1];
            java_gjf_doc_add(append_level, op->doc);
            break;
        }
    }
    array_free(&stack);
    return base;
}
