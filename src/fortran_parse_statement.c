#include "fortran_parse_statement.h"

typedef struct FortranStatementParser {
    FortranParsedStatement *result;
    FortranSourcePos end;
    bool fixed, lenient;
    FortranStatementTokens saved_tokens;
    size_t saved_refs;
} FortranStatementParser;

static FortranExprToken token_at(const void *ctx, size_t index) {
    return ((const FortranParsedStatement *)ctx)->tokens.items[index];
}

static FortranExprTokens tokens_of(const FortranStatementParser *parser) {
    return (FortranExprTokens){parser->result, parser->result->tokens.len, token_at};
}

static void assign_text(Str *target, StrView text) {
    Str next = str_from(text);
    str_free(target);
    *target = next;
}

static bool fail(void *ctx, size_t index, const char *message) {
    FortranStatementParser *parser = ctx;
    FortranParsedStatement *result = parser->result;
    if (!result->error.len) {
        result->error = str_from_cstr(message);
        result->error_pos = index < result->tokens.len ? token_at(result, index).pos : parser->end;
    }
    return false;
}

static void depth_error(void *ctx, size_t index) { fail(ctx, index, "Expression nested too deeply at (1)"); }

static void set_kind(void *ctx, FortranStmtKind kind) {
    ((FortranStatementParser *)ctx)->result->kind = kind;
}
static void set_type(void *ctx, StrView type) {
    assign_text(&((FortranStatementParser *)ctx)->result->type, type);
}
static void add_attrs(void *ctx, uint32_t attrs) {
    ((FortranStatementParser *)ctx)->result->attrs |= attrs;
}
static void add_entity(void *ctx, size_t index, bool array, bool initialized) {
    FortranParsedStatement *res = ((FortranStatementParser *)ctx)->result;
    fortran_entities_add(&res->entities, token_at(res, index), array, initialized, false, (StrView){0});
}
static void add_reference(void *ctx, size_t index, FortranRefContext ref) {
    FortranParsedStatement *res = ((FortranStatementParser *)ctx)->result;
    FortranExprToken token = token_at(res, index);
    fortran_refs_add(&res->references, (FortranExprRef){token.lower, token.pos, token.end, ref, -1, false});
}
static bool scan(void *ctx, size_t from, size_t to, FortranRefContext ref) {
    FortranStatementParser *parser = ctx;
    return fortran_refs_scan(&parser->result->references, tokens_of(parser), from, to, ref,
                             FORTRAN_STATEMENT_EXPRESSION_LIMIT, depth_error, parser);
}

static void unit_name(void *ctx, StrView name, StrView spelling, FortranSourcePos pos, FortranSourcePos end) {
    FortranParsedStatement *res = ((FortranStatementParser *)ctx)->result;
    assign_text(&res->unit_name, name);
    if (spelling.ptr) assign_text(&res->unit_spelling, spelling);
    res->unit_pos = pos;
    res->unit_end = end;
}

static void unit_field(void *ctx, FortranUnitField field, StrView text) {
    FortranParsedStatement *res = ((FortranStatementParser *)ctx)->result;
    switch (field) {
    case FORTRAN_UNIT_PREFIX: assign_text(&res->unit_prefix, text); break;
    case FORTRAN_UNIT_TYPE: assign_text(&res->unit_type, text); break;
    case FORTRAN_UNIT_RESULT: assign_text(&res->unit_result, text); break;
    case FORTRAN_UNIT_END_OF: assign_text(&res->end_of, text); break;
    case FORTRAN_UNIT_PARENT: assign_text(&res->unit_parent, text); break;
    case FORTRAN_UNIT_GROUP: assign_text(&res->group, text); break;
    }
}

static void unit_flag(void *ctx, FortranUnitFlag flag, bool value) {
    FortranParsedStatement *res = ((FortranStatementParser *)ctx)->result;
    switch (flag) {
    case FORTRAN_UNIT_HAS_ARGS: res->has_args = value; break;
    case FORTRAN_UNIT_INTRINSIC: res->use_intrinsic = value; break;
    case FORTRAN_UNIT_ONLY: res->use_only = value; break;
    case FORTRAN_UNIT_ABSTRACT: res->abstract = value; break;
    case FORTRAN_UNIT_GENERIC: res->generic_spec = value; break;
    }
}
static void dummy(void *ctx, size_t index, bool alternate) {
    FortranParsedStatement *res = ((FortranStatementParser *)ctx)->result;
    fortran_entities_add(&res->dummies, token_at(res, index), false, false, alternate, (StrView){0});
}
static void use_entity(void *ctx, size_t index, StrView rename) {
    FortranParsedStatement *res = ((FortranStatementParser *)ctx)->result;
    fortran_entities_add(&res->entities, token_at(res, index), false, false, false, rename);
}

static void label(void *ctx, size_t index) {
    FortranParsedStatement *res = ((FortranStatementParser *)ctx)->result;
    fortran_refs_add_label(&res->references, token_at(res, index));
}
static void do_label(void *ctx, StrView value) {
    assign_text(&((FortranStatementParser *)ctx)->result->do_label, value);
}
static bool classify_action(void *ctx, size_t index, FortranStmtKind *kind);
static size_t ref_count(void *ctx) { return ((FortranStatementParser *)ctx)->result->references.refs.len; }
static FortranExprRef get_ref(void *ctx, size_t index) {
    return fortran_refs_get(&((FortranStatementParser *)ctx)->result->references, index);
}
static void ref_context(void *ctx, size_t index, FortranRefContext ref) {
    ((FortranStatementParser *)ctx)->result->references.refs.items[index].context = ref;
}

static bool failed(void *ctx) { return ((FortranStatementParser *)ctx)->result->error.len != 0; }
static void import_entities(void *ctx) {
    FortranParsedStatement *res = ((FortranStatementParser *)ctx)->result;
    fortran_entities_to_refs(&res->entities, &res->references);
}
static void dedup_entities(void *ctx) {
    fortran_entities_unique_positions(&((FortranStatementParser *)ctx)->result->entities);
}
static void implicit_none(void *ctx, bool external) {
    FortranParsedStatement *res = ((FortranStatementParser *)ctx)->result;
    res->implicit_none = true;
    res->implicit_none_external |= external;
}
static bool group_empty(void *ctx) { return !((FortranStatementParser *)ctx)->result->group.len; }

static StrView own_token_text(FortranParsedStatement *res, StrView text) {
    strlist_push(&res->token_text, text);
    return str_view(&res->token_text.items[res->token_text.len - 1]);
}

static void splice(FortranStatementTokens *tokens, size_t start, size_t end,
                   const FortranExprToken *insert, size_t count) {
    size_t len = tokens->len - (end - start) + count;
    if (len) array_reserve(tokens, len);
    if (end < tokens->len)
        memmove(tokens->items + start + count, tokens->items + end, (tokens->len - end) * sizeof *tokens->items);
    if (count) memcpy(tokens->items + start, insert, count * sizeof *tokens->items);
    tokens->len = len;
}

static FortranExprTokens replace_tokens(void *ctx, size_t start, size_t end,
                                        const FortranExprToken *parts, size_t count, bool reversible) {
    FortranStatementParser *parser = ctx;
    FortranParsedStatement *res = parser->result;
    if (reversible) {
        array_clear(&parser->saved_tokens);
        for (size_t i = start; i < end; i++) array_push(&parser->saved_tokens, res->tokens.items[i]);
        parser->saved_refs = res->references.refs.len;
    }
    FortranStatementTokens replacement = ARRAY_INIT;
    for (size_t i = 0; i < count; i++) {
        FortranExprToken token = parts[i];
        token.text = own_token_text(res, token.text);
        token.lower = own_token_text(res, token.lower);
        array_push(&replacement, token);
    }
    splice(&res->tokens, start, end, replacement.items, replacement.len);
    array_free(&replacement);
    res->tokens_changed = true;
    return tokens_of(parser);
}

static FortranExprTokens restore_tokens(void *ctx, size_t index) {
    FortranStatementParser *parser = ctx;
    FortranParsedStatement *res = parser->result;
    splice(&res->tokens, index, index + 1, parser->saved_tokens.items, parser->saved_tokens.len);
    array_clear(&parser->saved_tokens);
    fortran_refs_truncate(&res->references, parser->saved_refs);
    return tokens_of(parser);
}

static void construct_prefix(void *ctx, size_t index) {
    FortranParsedStatement *res = ((FortranStatementParser *)ctx)->result;
    FortranExprToken token = token_at(res, index);
    assign_text(&res->construct, token.lower);
    res->construct_pos = token.pos;
    res->has_construct = true;
    res->first = index + 2;
}

static FortranDispatchSink dispatch_sink(FortranStatementParser *parser) {
    const FortranDeclSink decl = {parser, set_kind, set_type, add_attrs, add_entity, add_reference, scan, fail};
    const FortranFlowSink flow = {decl, label, do_label, classify_action, ref_count, get_ref, ref_context};
    const FortranUnitSink unit = {decl, unit_name, unit_field, unit_flag, dummy, use_entity};
    return (FortranDispatchSink){flow, unit, failed, import_entities, dedup_entities, implicit_none, group_empty,
                                 replace_tokens, restore_tokens, construct_prefix};
}

static bool classify_action(void *ctx, size_t index, FortranStmtKind *kind) {
    FortranStatementParser *parser = ctx;
    const FortranDispatchSink sink = dispatch_sink(parser);
    bool ok = fortran_classify_statement(tokens_of(parser), index, parser->fixed, true, parser->lenient, &sink);
    *kind = parser->result->kind;
    return ok;
}

bool fortran_statement_read(FortranExprTokens tokens, size_t first, FortranSourcePos end,
                            bool fixed, bool lenient, FortranParsedStatement *result) {
    result->first = first;
    result->kind = FORTRAN_STMT_Unknown;
    if (tokens.count) array_reserve(&result->tokens, tokens.count);
    for (size_t i = 0; i < tokens.count; i++) array_push(&result->tokens, tokens.get(tokens.context, i));
    FortranStatementParser parser = {.result = result, .end = end, .fixed = fixed, .lenient = lenient};
    const FortranDispatchSink sink = dispatch_sink(&parser);
    bool ok = fortran_parse_statement(tokens_of(&parser), first, fixed, lenient, &sink);
    array_free(&parser.saved_tokens);
    return ok;
}

void fortran_statement_free(FortranParsedStatement *res) {
    array_free(&res->tokens);
    strlist_free(&res->token_text);
    fortran_entities_free(&res->entities);
    fortran_entities_free(&res->dummies);
    fortran_refs_free(&res->references);
    str_free(&res->type);
    str_free(&res->unit_name);
    str_free(&res->unit_spelling);
    str_free(&res->unit_prefix);
    str_free(&res->unit_type);
    str_free(&res->unit_result);
    str_free(&res->unit_parent);
    str_free(&res->end_of);
    str_free(&res->group);
    str_free(&res->do_label);
    str_free(&res->construct);
    str_free(&res->error);
}
