#include "tcl_format_internal.h"

typedef struct ScriptParser {
    TclFormatParserState *state;
    TclFormatLexer *lexer;
    int limit;
    TclFormatExprError *error;
} ScriptParser;

static TclFormatNode *script(ScriptParser *parser, bool in_sub);
static TclFormatNode *word(ScriptParser *parser, bool in_sub);

static TclFormatPos position(const ScriptParser *parser) {
    return parser->lexer->kind == TCL_FMT_TOKEN_EOF ? parser->lexer->cursor : parser->lexer->position;
}

static void next(ScriptParser *parser) {
    tcl_format_lexer_next(parser->lexer);
}

static bool good(const ScriptParser *parser) {
    return parser->error->status == TCL_FMT_EXPR_OK;
}

static TclFormatNode *syntax(ScriptParser *parser, TclFormatPos at, const char *message, StrView suffix) {
    parser->error->status = TCL_FMT_EXPR_SYNTAX;
    parser->error->position = at;
    str_append_cstr(&parser->error->message, message);
    str_append(&parser->error->message, suffix);
    return NULL;
}

static TclFormatNode *make(ScriptParser *parser, TclFormatKind kind, TclFormatPos pos, TclFormatPos end) {
    TclFormatNode *node = tcl_format_node_new(&parser->state->arena, kind);
    node->pos = pos;
    node->end = end;
    return node;
}

static void append_child(TclFormatNode *parent, TclFormatNode *child) {
    tcl_format_children_append(&parent->kids, &child, 1);
}

static bool command_space(TclFormatTokenKind kind) {
    return kind == TCL_FMT_TOKEN_WS || kind == TCL_FMT_TOKEN_BS_NL;
}

static bool command_sub(void *context, TclFormatTokenKind kind, TclFormatNode **out) {
    (void)kind;
    ScriptParser *parser = context;
    const TclFormatPos start = position(parser);
    next(parser);
    TclFormatNode *node = script(parser, true);
    if (!node) return false;
    next(parser);
    node->pos = start;
    node->end = position(parser);
    *out = node;
    return true;
}

static TclFormatNode *word(ScriptParser *parser, bool in_sub) {
    TclFormatLexer *lexer = parser->lexer;
    const TclFormatPos start = position(parser);
    if (lexer->kind == TCL_FMT_TOKEN_ARG_EXP) {
        next(parser);
        if (tcl_format_word_delimiter(lexer->kind, in_sub)) {
            TclFormatNode *literal = make(parser, TCL_FORMAT_BRACED_WORD, start, position(parser));
            str_push(&literal->value, '*');
            return literal;
        }
        TclFormatNode *inside = word(parser, in_sub);
        if (!good(parser)) return NULL;
        if (!inside) return syntax(parser, start, "unexpected end of word after {*}", SV_LIT(""));
        TclFormatNode *node = make(parser, TCL_FORMAT_ARG_EXPANSION, start, position(parser));
        append_child(node, inside);
        return node;
    }

    TclFormatWordError error = {0};
    TclFormatNode *node;
    if (lexer->kind == TCL_FMT_TOKEN_L_BRACE) {
        node = tcl_format_braced_word(parser->state, lexer, &error);
    } else {
        const TclFormatWordMode mode = lexer->kind == TCL_FMT_TOKEN_QUOTE ? TCL_FMT_WORD_QUOTED : TCL_FMT_WORD_BARE;
        node = tcl_format_word(parser->state, lexer, mode, in_sub, command_sub, parser, &error);
    }
    if (error.status == TCL_FMT_EXPR_SYNTAX) return syntax(parser, error.position, error.message, SV_LIT(""));
    if (error.status != TCL_FMT_EXPR_OK && good(parser)) parser->error->status = error.status;
    return node;
}

static void trim_comment(Str *text) {
    static const char *const unicode_spaces[] = {
        "\xC2\x85", "\xC2\xA0", "\xE1\x9A\x80", "\xE2\x80\x80", "\xE2\x80\x81",
        "\xE2\x80\x82", "\xE2\x80\x83", "\xE2\x80\x84", "\xE2\x80\x85", "\xE2\x80\x86",
        "\xE2\x80\x87", "\xE2\x80\x88", "\xE2\x80\x89", "\xE2\x80\x8A", "\xE2\x80\xA8",
        "\xE2\x80\xA9", "\xE2\x80\xAF", "\xE2\x81\x9F", "\xE3\x80\x80",
    };
    while (text->len) {
        const unsigned char last = (unsigned char)text->ptr[text->len - 1];
        if (last == ' ' || (last >= 0x09 && last <= 0x0D) || (last >= 0x1C && last <= 0x1F)) {
            str_truncate(text, text->len - 1);
            continue;
        }
        size_t drop = 0;
        for (size_t i = 0; i < sizeof(unicode_spaces) / sizeof(unicode_spaces[0]); ++i) {
            const StrView suffix = sv_from_cstr(unicode_spaces[i]);
            if (sv_ends_with(str_view(text), suffix)) {
                drop = suffix.len;
                break;
            }
        }
        if (!drop) return;
        str_truncate(text, text->len - drop);
    }
}

static TclFormatNode *comment(ScriptParser *parser) {
    const TclFormatPos start = position(parser);
    next(parser);
    Str value = STR_INIT;
    while (parser->lexer->kind != TCL_FMT_TOKEN_NEWLINE && parser->lexer->kind != TCL_FMT_TOKEN_EOF) {
        str_append(&value, parser->lexer->value);
        next(parser);
    }
    trim_comment(&value);
    TclFormatNode *node = make(parser, TCL_FORMAT_COMMENT, start, position(parser));
    node->value = value;
    return node;
}

static void word_error(ScriptParser *parser, TclFormatWordError error) {
    if (!good(parser)) return;
    if (error.status == TCL_FMT_EXPR_SYNTAX) syntax(parser, error.position, error.message, SV_LIT(""));
    else parser->error->status = error.status;
}

static bool expression_word(void *context, TclFormatTokenKind kind, TclFormatNode **out) {
    ScriptParser *parser = context;
    if (kind == TCL_FMT_TOKEN_L_BRACKET) return command_sub(context, kind, out);
    TclFormatWordError error = {0};
    if (kind == TCL_FMT_TOKEN_L_BRACE) {
        *out = tcl_format_braced_word(parser->state, parser->lexer, &error);
    } else {
        const TclFormatWordMode mode = kind == TCL_FMT_TOKEN_DOLLAR ? TCL_FMT_WORD_VARIABLE : TCL_FMT_WORD_QUOTED;
        *out = tcl_format_word(parser->state, parser->lexer, mode, false, command_sub, parser, &error);
    }
    word_error(parser, error);
    return good(parser);
}

static TclFormatNode *rewrite_arg(void *context, TclFormatNode *node, TclFormatArgumentKind kind) {
    ScriptParser *parser = context;
    if (kind == TCL_FMT_ARGUMENT_LIST) {
        TclFormatWordError error = {0};
        TclFormatNode *result = tcl_format_list(parser->state, node, parser->limit, &error);
        word_error(parser, error);
        return result;
    }
    const Str *contents = tcl_format_node_contents(node);
    if (!contents) return NULL;
    TclFormatPos start;
    tcl_format_contents_position(node, &start);
    TclFormatLexer lexer;
    tcl_format_lexer_init(&lexer, str_view(contents), start);
    ScriptParser nested = *parser;
    nested.lexer = &lexer;
    if (kind == TCL_FMT_ARGUMENT_SCRIPT) {
        TclFormatNode *result = script(&nested, false);
        if (result) {
            result->pos = node->pos;
            result->end = node->end;
        }
        return result;
    }
    TclFormatNode *expr = tcl_format_expression(parser->state, &lexer, 1000, expression_word, &nested, parser->error);
    if (!good(parser)) return NULL;
    const TclFormatPos at = position(&nested);
    const TclFormatTokenKind token = lexer.kind;
    const StrView value = lexer.value;
    next(&nested);
    if (token != TCL_FMT_TOKEN_EOF) return syntax(parser, at, "expected end of expression, got ", value);
    if (!expr) return NULL;
    const TclFormatKind expression_kind =
        node->kind == TCL_FORMAT_BRACED_WORD ? TCL_FORMAT_BRACED_EXPRESSION : TCL_FORMAT_EXPRESSION;
    TclFormatNode *result = make(parser, expression_kind, node->pos, node->end);
    append_child(result, expr);
    return result;
}

static TclFormatNode *command(ScriptParser *parser, bool in_sub) {
    const TclFormatPos start = position(parser);
    TclFormatNode *routine = word(parser, in_sub);
    if (!routine || !good(parser)) return NULL;
    TclFormatChildren args = {0};
    while (command_space(parser->lexer->kind)) {
        do next(parser); while (command_space(parser->lexer->kind));
        TclFormatNode *arg = word(parser, in_sub);
        if (!arg || !good(parser)) break;
        tcl_format_children_append(&args, &arg, 1);
    }
    const Str *name = tcl_format_node_contents(routine);
    if (good(parser) && name) {
        TclFormatExprError rewrite_error = {0};
        TclFormatWordError word_failure = {0};
        ScriptParser rewrite = *parser;
        rewrite.error = &rewrite_error;
        tcl_format_rewrite_builtin(parser->state, str_view(name), &args, parser->limit, rewrite_arg, &rewrite,
                                   &word_failure);
        if (rewrite_error.status == TCL_FMT_EXPR_OK) word_error(&rewrite, word_failure);
        if (rewrite_error.status != TCL_FMT_EXPR_OK && rewrite_error.status != TCL_FMT_EXPR_ARGUMENT) {
            parser->error->status = rewrite_error.status;
            parser->error->position = rewrite_error.position;
            str_append(&parser->error->message, str_view(&rewrite_error.message));
        }
        str_free(&rewrite_error.message);
    }
    TclFormatNode *result = NULL;
    if (good(parser)) {
        result = make(parser, TCL_FORMAT_COMMAND, start, args.len ? array_last(&args)->end : routine->end);
        append_child(result, routine);
        tcl_format_children_append(&result->kids, args.items, args.len);
    }
    array_free(&args);
    return result;
}

static TclFormatNode *script_inner(ScriptParser *parser, bool in_sub) {
    TclFormatLexer *lexer = parser->lexer;
    const TclFormatPos start = position(parser);
    TclFormatNode *node = make(parser, in_sub ? TCL_FORMAT_COMMAND_SUB : TCL_FORMAT_SCRIPT, start, start);
    while (lexer->kind != TCL_FMT_TOKEN_EOF) {
        if (command_space(lexer->kind)) {
            next(parser);
            continue;
        }
        TclFormatNode *child = lexer->kind == TCL_FMT_TOKEN_HASH ? comment(parser) : command(parser, in_sub);
        if (!good(parser)) return NULL;
        if (child) append_child(node, child);
        if (in_sub && lexer->kind == TCL_FMT_TOKEN_R_BRACKET) return node;
        const TclFormatPos at = position(parser);
        const TclFormatTokenKind kind = lexer->kind;
        const StrView value = lexer->value;
        next(parser);
        if (kind != TCL_FMT_TOKEN_EOF && kind != TCL_FMT_TOKEN_NEWLINE && kind != TCL_FMT_TOKEN_SEMI)
            return syntax(parser, at, "expected newline or semicolon, got ", value);
    }
    if (in_sub) return syntax(parser, start, "reached EOF without finding end of command substitution", SV_LIT(""));
    node->end = position(parser);
    return node;
}

static TclFormatNode *script(ScriptParser *parser, bool in_sub) {
    if (!tcl_format_depth_enter(&parser->state->depth, parser->limit)) {
        parser->error->status = TCL_FMT_EXPR_DEPTH;
        return NULL;
    }
    TclFormatNode *result = script_inner(parser, in_sub);
    tcl_format_depth_leave(&parser->state->depth);
    return result;
}

TclFormatParseStatus tcl_format_parse_source(TclFormatParserState *state, StrView text, TclFormatNode **tree,
                                             Str *message, int *line) {
    TclFormatLexer lexer;
    tcl_format_lexer_init(&lexer, text, (TclFormatPos){1, 1});
    TclFormatExprError error = {0};
    ScriptParser parser = {state, &lexer, 200, &error};
    *tree = script(&parser, false);
    TclFormatParseStatus status;
    switch (error.status) {
    case TCL_FMT_EXPR_OK: status = TCL_FORMAT_PARSE_OK; break;
    case TCL_FMT_EXPR_SYNTAX:
        *line = error.position.line;
        str_append(message, str_view(&error.message));
        status = TCL_FORMAT_PARSE_SYNTAX;
        break;
    case TCL_FMT_EXPR_DEPTH: status = TCL_FORMAT_PARSE_DEPTH; break;
    default: status = TCL_FORMAT_PARSE_STOP; break;
    }
    str_free(&error.message);
    return status;
}
