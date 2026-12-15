#include "tcl_format_internal.h"

static TclFormatPos position(const TclFormatLexer *lexer) {
    return lexer->kind == TCL_FMT_TOKEN_EOF ? lexer->cursor : lexer->position;
}

static TclFormatPos contents_position(const TclFormatNode *node) {
    switch (node->kind) {
    case TCL_FORMAT_BARE_WORD: return node->pos;
    case TCL_FORMAT_BRACED_WORD:
    case TCL_FORMAT_QUOTED_WORD: return (TclFormatPos){node->pos.line, node->pos.col + 1};
    default: return (TclFormatPos){1, 1};
    }
}

void tcl_format_contents_position(const TclFormatNode *node, TclFormatPos *at) {
    *at = contents_position(node);
}

static TclFormatNode *make(TclFormatParserState *state, TclFormatKind kind, TclFormatPos pos, TclFormatPos end) {
    TclFormatNode *node = tcl_format_node_new(&state->arena, kind);
    node->pos = pos;
    node->end = end;
    return node;
}

TclFormatNode *tcl_format_braced_word(TclFormatParserState *state, TclFormatLexer *lexer,
                                      TclFormatWordError *error) {
    const TclFormatPos start = position(lexer);
    ARRAY(TclFormatPos) braces = {0};
    Str value = STR_INIT;
    array_push(&braces, start);
    tcl_format_lexer_push(lexer);
    tcl_format_lexer_next(lexer);
    TclFormatNode *node = NULL;
    for (;;) {
        if (lexer->kind == TCL_FMT_TOKEN_EOF) {
            *error = (TclFormatWordError){TCL_FMT_EXPR_SYNTAX, array_last(&braces),
                                         "reached EOF without finding match for brace"};
            break;
        }
        if (lexer->kind == TCL_FMT_TOKEN_L_BRACE) {
            array_push(&braces, position(lexer));
        } else if (lexer->kind == TCL_FMT_TOKEN_R_BRACE && !--braces.len) {
            tcl_format_lexer_pop(lexer);
            tcl_format_lexer_next(lexer);
            node = make(state, TCL_FORMAT_BRACED_WORD, start, position(lexer));
            node->value = value;
            value = (Str)STR_INIT;
            break;
        }
        str_append(&value, lexer->value);
        tcl_format_lexer_next(lexer);
    }
    array_free(&braces);
    str_free(&value);
    return node;
}

static bool list_delimiter(TclFormatTokenKind kind) {
    return kind == TCL_FMT_TOKEN_WS || kind == TCL_FMT_TOKEN_BS_NL || kind == TCL_FMT_TOKEN_NEWLINE;
}

static TclFormatNode *list_word(TclFormatParserState *state, TclFormatLexer *lexer, TclFormatWordError *error) {
    if (lexer->kind == TCL_FMT_TOKEN_L_BRACE) return tcl_format_braced_word(state, lexer, error);
    const bool quoted = lexer->kind == TCL_FMT_TOKEN_QUOTE;
    const TclFormatPos quote = position(lexer);
    if (quoted) tcl_format_lexer_next(lexer);
    const TclFormatPos start = position(lexer);
    Str value = STR_INIT;
    while (lexer->kind != TCL_FMT_TOKEN_EOF &&
           (quoted ? lexer->kind != TCL_FMT_TOKEN_QUOTE : !list_delimiter(lexer->kind))) {
        str_append(&value, lexer->value);
        tcl_format_lexer_next(lexer);
    }
    TclFormatNode *word = make(state, TCL_FORMAT_BARE_WORD, start, position(lexer));
    word->value = value;
    if (!quoted) return word;
    const bool closed = lexer->kind == TCL_FMT_TOKEN_QUOTE;
    tcl_format_lexer_next(lexer);
    if (!closed) {
        *error = (TclFormatWordError){TCL_FMT_EXPR_SYNTAX, quote, "reached EOF without finding match for quote"};
        return NULL;
    }
    TclFormatNode *node = make(state, TCL_FORMAT_QUOTED_WORD, quote, position(lexer));
    tcl_format_children_append(&node->kids, &word, 1);
    return node;
}

TclFormatNode *tcl_format_list(TclFormatParserState *state, TclFormatNode *word, int depth_limit,
                               TclFormatWordError *error) {
    if (word->kind == TCL_FORMAT_LIST) return word;
    const Str *contents = tcl_format_node_contents(word);
    if (!contents) {
        error->status = TCL_FMT_EXPR_ARGUMENT;
        return NULL;
    }
    if (!tcl_format_depth_enter(&state->depth, depth_limit)) {
        error->status = TCL_FMT_EXPR_DEPTH;
        return NULL;
    }
    TclFormatLexer lexer;
    tcl_format_lexer_init(&lexer, str_view(contents), contents_position(word));
    TclFormatNode *list = make(state, TCL_FORMAT_LIST, word->pos, word->end);
    for (;;) {
        while (list_delimiter(lexer.kind)) tcl_format_lexer_next(&lexer);
        if (lexer.kind == TCL_FMT_TOKEN_EOF) break;
        TclFormatNode *item = list_word(state, &lexer, error);
        if (!item) {
            list = NULL;
            break;
        }
        tcl_format_children_append(&list->kids, &item, 1);
    }
    tcl_format_depth_leave(&state->depth);
    return list;
}

typedef struct WordParser {
    TclFormatParserState *state;
    TclFormatLexer *lexer;
    TclFormatExprWordFn command;
    void *context;
    TclFormatWordError *error;
} WordParser;

typedef struct Word {
    TclFormatChildren segments;
    Str text;
    TclFormatPos start;
    bool started;
} Word;

static TclFormatNode *variable(WordParser *parser);

bool tcl_format_word_delimiter(TclFormatTokenKind kind, bool command_sub) {
    return list_delimiter(kind) || kind == TCL_FMT_TOKEN_SEMI || kind == TCL_FMT_TOKEN_EOF ||
           (command_sub && kind == TCL_FMT_TOKEN_R_BRACKET);
}

static void add_token(Word *word, StrView value, TclFormatPos at) {
    if (!word->started) {
        word->started = true;
        word->start = at;
    }
    str_append(&word->text, value);
}

static void flush(WordParser *parser, Word *word, TclFormatPos end) {
    if (!word->text.len) return;
    TclFormatNode *literal = make(parser->state, TCL_FORMAT_BARE_WORD, word->start, end);
    literal->value = word->text;
    word->text = (Str)STR_INIT;
    word->started = false;
    tcl_format_children_append(&word->segments, &literal, 1);
}

static bool word_step(WordParser *parser, Word *word) {
    TclFormatLexer *lexer = parser->lexer;
    const TclFormatPos at = position(lexer);
    const StrView value = lexer->value;
    TclFormatNode *node = NULL;
    if (lexer->kind == TCL_FMT_TOKEN_DOLLAR) {
        node = variable(parser);
        if (parser->error->status != TCL_FMT_EXPR_OK) return false;
        if (!node) {
            add_token(word, value, at);
            return true;
        }
    } else if (lexer->kind == TCL_FMT_TOKEN_L_BRACKET) {
        if (!parser->command(parser->context, lexer->kind, &node)) {
            parser->error->status = TCL_FMT_EXPR_CALLBACK;
            return false;
        }
    } else {
        add_token(word, value, at);
        tcl_format_lexer_next(lexer);
        return true;
    }
    flush(parser, word, node->pos);
    tcl_format_children_append(&word->segments, &node, 1);
    return true;
}

static void free_word(Word *word) {
    str_free(&word->text);
    array_free(&word->segments);
}

static TclFormatNode *variable(WordParser *parser) {
    TclFormatLexer *lexer = parser->lexer;
    const TclFormatPos start = position(lexer);
    tcl_format_lexer_next(lexer);
    Str name = STR_INIT;
    if (lexer->kind == TCL_FMT_TOKEN_L_BRACE) {
        const TclFormatPos brace = position(lexer);
        tcl_format_lexer_next(lexer);
        while (lexer->kind != TCL_FMT_TOKEN_R_BRACE) {
            if (lexer->kind == TCL_FMT_TOKEN_EOF) {
                *parser->error = (TclFormatWordError){TCL_FMT_EXPR_SYNTAX, brace,
                                                     "reached EOF without finding match for brace"};
                str_free(&name);
                return NULL;
            }
            str_append(&name, lexer->value);
            tcl_format_lexer_next(lexer);
        }
        tcl_format_lexer_next(lexer);
        TclFormatNode *node = make(parser->state, TCL_FORMAT_VAR_SUB, start, position(lexer));
        node->value = name;
        node->braced = true;
        return node;
    }
    while (lexer->kind == TCL_FMT_TOKEN_ALPHA || lexer->kind == TCL_FMT_TOKEN_NUM ||
           lexer->kind == TCL_FMT_TOKEN_NS_SEP) {
        str_append(&name, lexer->value);
        tcl_format_lexer_next(lexer);
    }
    if (!name.len) {
        str_free(&name);
        return NULL;
    }
    const bool paren = lexer->kind == TCL_FMT_TOKEN_L_PAREN;
    Word index = {0};
    if (paren) {
        const TclFormatPos at = position(lexer);
        tcl_format_lexer_next(lexer);
        while (lexer->kind != TCL_FMT_TOKEN_R_PAREN) {
            if (lexer->kind == TCL_FMT_TOKEN_EOF) {
                *parser->error = (TclFormatWordError){TCL_FMT_EXPR_SYNTAX, at,
                                                     "reached EOF without finding match for paren"};
                break;
            }
            if (!word_step(parser, &index)) break;
        }
        if (parser->error->status != TCL_FMT_EXPR_OK) {
            free_word(&index);
            str_free(&name);
            return NULL;
        }
        flush(parser, &index, position(lexer));
        tcl_format_lexer_next(lexer);
    }
    TclFormatNode *node = make(parser->state, TCL_FORMAT_VAR_SUB, start, position(lexer));
    node->value = name;
    node->paren = paren;
    node->kids = index.segments;
    return node;
}

TclFormatNode *tcl_format_word(TclFormatParserState *state, TclFormatLexer *lexer, TclFormatWordMode mode,
                               bool in_sub, TclFormatExprWordFn command, void *context, TclFormatWordError *error) {
    WordParser parser = {state, lexer, command, context, error};
    if (mode == TCL_FMT_WORD_VARIABLE) return variable(&parser);
    const TclFormatPos start = position(lexer);
    const bool quoted = mode == TCL_FMT_WORD_QUOTED;
    if (quoted) tcl_format_lexer_next(lexer);
    Word word = {0};
    while (quoted ? lexer->kind != TCL_FMT_TOKEN_QUOTE && lexer->kind != TCL_FMT_TOKEN_EOF
                  : !tcl_format_word_delimiter(lexer->kind, in_sub)) {
        if (!word_step(&parser, &word)) {
            free_word(&word);
            return NULL;
        }
    }
    flush(&parser, &word, position(lexer));
    TclFormatNode *node = NULL;
    if (quoted) {
        const bool closed = lexer->kind == TCL_FMT_TOKEN_QUOTE;
        tcl_format_lexer_next(lexer);
        if (closed) node = make(state, TCL_FORMAT_QUOTED_WORD, start, position(lexer));
        else *error = (TclFormatWordError){TCL_FMT_EXPR_SYNTAX, start, "reached EOF without finding match for quote"};
    } else if (word.segments.len > 1) {
        node = make(state, TCL_FORMAT_COMPOUND, start, position(lexer));
    } else {
        TclFormatNode *single = word.segments.len ? word.segments.items[0] : NULL;
        free_word(&word);
        return single;
    }
    if (node) {
        node->kids = word.segments;
        word.segments = (TclFormatChildren){0};
    }
    free_word(&word);
    return node;
}
