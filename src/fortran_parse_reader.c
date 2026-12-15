#include "fortran_parse_reader.h"
#include "fortran_parse_condition.h"
#include "fortran_parse_token_access.h"

typedef struct TokenPositioner {
    StrView text;
    const FortranSourcePositions *positions;
    FortranSourcePos macro_start, macro_end;
    FortranPositionedTokenSink emit;
    void *context;
    Str lower;
} TokenPositioner;

static void position_token(void *context, FortranTokenKind kind, size_t start, size_t end) {
    TokenPositioner *state = context;
    StrView text = sv_sub(state->text, start, end - start);
    FortranExprToken token = {kind, text, text, state->macro_start, state->macro_end};
    if (state->positions) {
        token.pos = state->positions->items[start];
        token.end = state->positions->items[end - 1];
        token.end.col++;
    }
    if (kind == FORTRAN_TOKEN_NAME || kind == FORTRAN_TOKEN_DOT_OP || kind == FORTRAN_TOKEN_LOGICAL) {
        str_clear(&state->lower);
        str_append(&state->lower, kind == FORTRAN_TOKEN_DOT_OP ? sv_sub(text, 1, text.len - 2) : text);
        str_ascii_lower(&state->lower);
        token.lower = str_view(&state->lower);
    }
    state->emit(state->context, &token);
}

void fortran_position_tokens(StrView text, const FortranSourcePositions *positions,
                             FortranSourcePos macro_start, FortranSourcePos macro_end,
                             FortranPositionedTokenSink emit, void *context) {
    TokenPositioner state = {text, positions, macro_start, macro_end, emit, context, STR_INIT};
    fortran_scan_tokens(text, position_token, &state);
    str_free(&state.lower);
}

static bool semicolon(FortranExprTokens tokens, size_t index) {
    return fortran_token_is_op(tokens, index, ";");
}

static void emit_statement(FortranExprTokens tokens, const FortranReaderOps *ops,
                           void *context, FortranReaderStmt statement) {
    size_t split = 0;
    while (split < tokens.count && !semicolon(tokens, split)) split++;
    if (split == tokens.count) {
        ops->statement(context, &statement, tokens);
        return;
    }
    // Semicolons introduced by macro expansion split the token list. Only
    // the first nonempty part inherits the statement label.
    size_t start = 0;
    for (size_t i = split; ; i++) {
        if (i != tokens.count && !semicolon(tokens, i)) continue;
        if (i > start) {
            statement.token_start = start;
            statement.token_end = i;
            statement.pos = fortran_token_at(tokens, start).pos;
            statement.end = fortran_token_at(tokens, i - 1).end;
            ops->statement(context, &statement, tokens);
            statement.label = SV_LIT("");
        }
        if (i == tokens.count) break;
        start = i + 1;
    }
}

typedef struct ReaderToken {
    Str text, lower;
    FortranTokenKind kind;
    FortranSourcePos pos, end;
} ReaderToken;

typedef ARRAY(ReaderToken) ReaderTokens;

static void copy_token(void *context, const FortranExprToken *token) {
    ReaderTokens *tokens = context;
    ReaderToken owned = {
        str_from(token->text), str_from(token->lower), token->kind, token->pos, token->end,
    };
    array_push(tokens, owned);
}

static void free_tokens(ReaderTokens *tokens) {
    for (size_t i = 0; i < tokens->len; i++) {
        str_free(&tokens->items[i].text);
        str_free(&tokens->items[i].lower);
    }
    array_free(tokens);
}

static FortranExprToken get_token(const void *context, size_t index) {
    const ReaderTokens *tokens = context;
    const ReaderToken *t = &tokens->items[index];
    return (FortranExprToken){t->kind, str_view(&t->text), str_view(&t->lower), t->pos, t->end};
}

typedef struct Expansion {
    const FortranMacros *macros;
    ReaderTokens *input;
    ReaderTokens output;
} Expansion;

static void expand_tokens(ReaderTokens *tokens, const FortranMacros *macros, int depth);

static FortranMacroToken macro_token(const void *context, size_t index) {
    const Expansion *expansion = context;
    FortranExprToken t = get_token(expansion->input, index);
    return (FortranMacroToken){t.text, t.pos.line, t.kind == FORTRAN_TOKEN_NAME};
}

static void retain_token(void *context, size_t index) {
    Expansion *expansion = context;
    FortranExprToken token = get_token(expansion->input, index);
    copy_token(&expansion->output, &token);
}

static void expand_body(void *context, size_t index, StrView body, int depth) {
    Expansion *expansion = context;
    const ReaderToken *token = &expansion->input->items[index];
    ReaderTokens expanded = ARRAY_INIT;
    fortran_position_tokens(body, NULL, token->pos, token->end, copy_token, &expanded);
    expand_tokens(&expanded, expansion->macros, depth);
    for (size_t i = 0; i < expanded.len; i++) array_push(&expansion->output, expanded.items[i]);
    array_free(&expanded);
}

static void expand_tokens(ReaderTokens *tokens, const FortranMacros *macros, int depth) {
    static const FortranExpansionOps ops = {macro_token, retain_token, expand_body};
    // The expansion engine can examine previously emitted input tokens.
    // Keep them intact until it returns.
    Expansion expansion = {.macros = macros, .input = tokens};
    if (fortran_macros_expand(macros, tokens->len, depth, &ops, &expansion)) {
        free_tokens(tokens);
        *tokens = expansion.output;
    }
}

typedef struct Reader {
    FortranReaderOptions options;
    const FortranReaderOps *ops;
    void *context;
    FortranPreprocessor preprocessor;
    FortranAssemblyState assembly;
} Reader;

static StrView read_line(const void *context, size_t index) {
    const Reader *reader = context;
    return reader->ops->line(reader->context, index);
}

static void comment(void *context, int line, size_t column, StrView text) {
    Reader *reader = context;
    reader->ops->comment(reader->context, line, column, text);
}

static void assembly_error(void *context, FortranAssemblyError error, int line, size_t start, size_t end) {
    Reader *reader = context;
    FortranSourcePos pos = {line, (int)start};
    FortranSourcePos stop = {line, (int)end};
    if (error == FORTRAN_TRUNCATED_LINE) {
        Str message = str_printf("Line truncated at column %zu", start);
        reader->ops->diagnostic(reader->context, pos, stop, str_view(&message), "line-truncated", 2);
        str_free(&message);
    } else {
        StrView message = error == FORTRAN_LONG_LABEL ? SV_LIT("Too many digits in statement label")
                                                     : SV_LIT("Non-numeric character in statement label");
        reader->ops->diagnostic(reader->context, pos, stop, message, "syntax-error", 1);
    }
}

static void assemble_line(void *context, StrView text, int line) {
    Reader *reader = context;
    static const FortranAssemblyOps ops = {comment, assembly_error};
    if (reader->options.fixed) {
        fortran_assemble_fixed_line(&reader->assembly, text, line, reader->options.fixed_line_length, &ops, reader);
    } else {
        fortran_assemble_free_line(&reader->assembly, text, line, reader->options.free_line_length, &ops, reader);
    }
}

static void include_line(void *context, int line, size_t column, StrView text) {
    Reader *reader = context;
    reader->ops->include(reader->context);
    if (text.len) comment(reader, line, column, text);
}

static void inactive_line(void *context, int line) {
    Reader *reader = context;
    reader->ops->inactive(reader->context, line);
}

static void directive_event(void *context, int line, StrView name, StrView text, bool active) {
    Reader *reader = context;
    reader->ops->directive(reader->context, line, name, text, active);
}

static void directive_include(void *context) {
    Reader *reader = context;
    reader->ops->include(reader->context);
}

static void directive_error(void *context, int line, int end_line, StrView message) {
    Reader *reader = context;
    reader->ops->diagnostic(reader->context, (FortranSourcePos){line, 0}, (FortranSourcePos){end_line, 0},
                            message, "preprocessor-error", 1);
}

static const FortranPreprocessorOps directive_ops = {directive_event, directive_include, directive_error};

static void read_directive(void *context, StrView text, int first, int last) {
    Reader *reader = context;
    fortran_preprocessor_directive(&reader->preprocessor, text, first, last, &directive_ops, reader);
}

static bool active(const void *context) {
    return fortran_preprocessor_active(&((const Reader *)context)->preprocessor);
}

static void read_statements(Reader *reader) {
    const FortranRawStatements *statements = &reader->assembly.statements;
    for (size_t i = 0; i < statements->len; i++) {
        const FortranRawStatement *raw = &statements->items[i];
        ReaderTokens owned = ARRAY_INIT;
        FortranSourcePos zero = {0};
        fortran_position_tokens(str_view(&raw->text), &raw->positions, zero, zero, copy_token, &owned);
        expand_tokens(&owned, &reader->preprocessor.macros, 0);
        FortranExprTokens tokens = {&owned, owned.len, get_token};
        FortranReaderStmt statement = {
            .label = str_view(&raw->label), .label_pos = raw->label_pos,
            .pos = raw->label_pos, .end = raw->label_pos, .token_end = tokens.count,
        };
        size_t count = raw->positions.len;
        if (count) {
            statement.pos = raw->positions.items[0];
            statement.end = raw->positions.items[count - 1];
            statement.end.col++;
        }
        if (raw->unterminated_string) {
            reader->ops->diagnostic(reader->context, raw->string_pos, count ? statement.end : raw->string_pos,
                                    SV_LIT("Unterminated character constant beginning at (1)"), "syntax-error", 1);
        }
        emit_statement(tokens, reader->ops, reader->context, statement);
        free_tokens(&owned);
    }
}

void fortran_reader_read(size_t line_count, FortranReaderOptions options, const FortranReaderOps *ops, void *ctx) {
    Reader reader = {.options = options, .ops = ops, .context = ctx};
    fortran_preprocessor_init(&reader.preprocessor);
    static const FortranSourceReadOps source_ops = {
        read_line, read_directive, active, inactive_line, include_line, assemble_line,
    };
    fortran_read_source_lines(line_count, options.fixed, &source_ops, &reader);
    fortran_assembly_end(&reader.assembly);
    fortran_preprocessor_finish(&reader.preprocessor, (int)line_count, &directive_ops, &reader);
    fortran_preprocessor_user_macros(&reader.preprocessor, ops->macro, ctx);
    read_statements(&reader);
    fortran_assembly_free(&reader.assembly);
    fortran_preprocessor_free(&reader.preprocessor);
}
