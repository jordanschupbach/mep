#include "fortran_parse_source.h"

#include "fortran_parse_pass.h"

typedef struct SourceRead {
    const StrList *lines;
    FortranReaderOptions options;
    FortranParsedSource *source;
    ARRAY(FortranStructureToken) structure_tokens;
    ARRAY(StrView) arrays;
} SourceRead;

static StrView read_line(void *ctx, size_t index) {
    return str_view(&((SourceRead *)ctx)->lines->items[index]);
}
static void directive(void *ctx, int line, StrView name, StrView text, bool active) {
    SourceRead *reader = ctx;
    FortranParsedDirective value = {line, str_from(name), str_from(text), active};
    array_push(&reader->source->directives, value);
}
static void include(void *ctx) { ((SourceRead *)ctx)->source->unresolved_include = true; }
static void inactive(void *ctx, int line) { array_push(&((SourceRead *)ctx)->source->inactive_lines, line); }
static void comment(void *ctx, int line, size_t column, StrView text) {
    SourceRead *reader = ctx;
    FortranParsedComment value = {{line, (int)column}, {line, (int)(column + text.len)}, str_from(text)};
    array_push(&reader->source->comments, value);
}
static void macro(void *ctx, StrView name, StrView body) {
    SourceRead *reader = ctx;
    FortranParsedMacro value = {str_from(name), str_from(body)};
    array_push(&reader->source->macros, value);
}
static void diagnostic(void *ctx, FortranSourcePos pos, FortranSourcePos end, StrView message,
                       const char *code, int severity) {
    SourceRead *reader = ctx;
    FortranParsedSource *source = reader->source;
    FortranParsedSourceDiag value = {pos, end, str_from(message), code, severity, source->diagnostics.len};
    array_push(&source->diagnostics, value);
}

static StrView copy_text(StrList *list, StrView text) {
    strlist_push(list, text);
    return str_view(&list->items[list->len - 1]);
}

static void read_statement(void *ctx, const FortranReaderStmt *input, FortranExprTokens tokens) {
    SourceRead *reader = ctx;
    FortranParsedSourceStmt statement = {
        .label = str_from(input->label), .label_pos = input->label_pos, .pos = input->pos, .end = input->end,
        .parsed = {.kind = FORTRAN_STMT_Unknown},
    };
    size_t count = input->token_end - input->token_start;
    if (count) array_reserve(&statement.parsed.tokens, count);
    for (size_t i = input->token_start; i < input->token_end; i++) {
        FortranExprToken token = tokens.get(tokens.context, i);
        token.text = copy_text(&statement.token_text, token.text);
        token.lower = copy_text(&statement.token_text, token.lower);
        array_push(&statement.parsed.tokens, token);
    }
    array_push(&reader->source->statements, statement);
}

static FortranParsedSourceStmt *statement_at(void *ctx, size_t index) {
    return &((SourceRead *)ctx)->source->statements.items[index];
}

static FortranStatementInput statement_input(void *ctx, size_t index) {
    const FortranParsedSourceStmt *st = statement_at(ctx, index);
    return (FortranStatementInput){st->parsed.tokens.len, str_view(&st->label), st->label_pos};
}

static FortranExprToken get_token(const void *ctx, size_t index) {
    return ((const FortranStatementTokens *)ctx)->items[index];
}

static bool parse_statement(void *ctx, size_t index, bool lenient, FortranStatementFailure *failure) {
    SourceRead *reader = ctx;
    FortranParsedSourceStmt *statement = statement_at(ctx, index);
    FortranStatementTokens original = statement->parsed.tokens;
    statement->parsed.tokens = (FortranStatementTokens)ARRAY_INIT;
    const FortranExprTokens input = {&original, original.len, get_token};
    bool ok = fortran_statement_read(input, 0, statement->end, reader->options.fixed, lenient, &statement->parsed);
    array_free(&original);
    if (!ok) {
        *failure = (FortranStatementFailure){statement->parsed.error, statement->parsed.error_pos, statement->parsed.kind};
        statement->parsed.error = (Str)STR_INIT;
    }
    return ok;
}

static void discard_statement(void *ctx, size_t index) {
    FortranParsedStatement *parsed = &statement_at(ctx, index)->parsed;
    parsed->kind = FORTRAN_STMT_Unknown;
    array_clear(&parsed->tokens);
}

static FortranStructureStmt structure_view(void *ctx, size_t index) {
    SourceRead *reader = ctx;
    const FortranParsedSourceStmt *st = statement_at(ctx, index);
    const FortranParsedStatement *p = &st->parsed;
    array_clear(&reader->structure_tokens);
    array_clear(&reader->arrays);
    if (p->kind == FORTRAN_STMT_Assignment) {
        for (size_t i = 0; i < p->tokens.len; i++) {
            const FortranExprToken *t = &p->tokens.items[i];
            FortranStructureToken token = {t->text, t->lower, t->kind == FORTRAN_TOKEN_NAME};
            array_push(&reader->structure_tokens, token);
        }
    }
    if (p->kind == FORTRAN_STMT_TypeDecl || p->kind == FORTRAN_STMT_Attribute || p->kind == FORTRAN_STMT_Common) {
        for (size_t i = 0; i < p->entities.len; i++) {
            const FortranParsedEntity *e = &p->entities.items[i];
            if (e->array || (p->attrs & FORTRAN_ATTR_DIMENSION)) array_push(&reader->arrays, str_view(&e->name));
        }
    }
    return (FortranStructureStmt){
        p->kind, st->pos, st->end, p->unit_pos, str_view(&p->unit_name), str_view(&p->construct),
        str_view(&st->label), str_view(&p->do_label), str_view(&p->end_of), reader->structure_tokens.items,
        p->tokens.len, p->first, reader->arrays.items, reader->arrays.len,
    };
}

static void structure_result(void *ctx, size_t index, FortranStmtKind kind, int construct) {
    FortranParsedSourceStmt *st = statement_at(ctx, index);
    FortranParsedStatement *p = &st->parsed;
    if (kind == FORTRAN_STMT_ModuleProcedureList && p->kind == FORTRAN_STMT_ModuleProcedureUnit) {
        FortranExprToken token = {
            FORTRAN_TOKEN_NAME, str_view(&p->unit_spelling), str_view(&p->unit_name), p->unit_pos, p->unit_end,
        };
        fortran_entities_add(&p->entities, token, false, false, false, (StrView){0});
    }
    p->kind = kind;
    st->construct = construct;
}

static void copy_constructs(void *ctx, const FortranConstruct *constructs, size_t count) {
    FortranParsedSource *source = ((SourceRead *)ctx)->source;
    for (size_t i = 0; i < count; i++) {
        FortranConstruct construct = constructs[i];
        construct.children = (FortranConstructIds)ARRAY_INIT;
        for (size_t j = 0; j < constructs[i].children.len; j++)
            array_push(&construct.children, constructs[i].children.items[j]);
        array_push(&source->constructs, construct);
    }
}

static void syntax_error(void *ctx, FortranSourcePos pos, FortranSourcePos end, StrView message) {
    diagnostic(ctx, pos, end, message, "syntax-error", 1);
}

static int compare_diagnostics(const void *left, const void *right) {
    const FortranParsedSourceDiag *a = left, *b = right;
    if (a->pos.line != b->pos.line) return (a->pos.line > b->pos.line) - (a->pos.line < b->pos.line);
    if (a->pos.col != b->pos.col) return (a->pos.col > b->pos.col) - (a->pos.col < b->pos.col);
    return (a->order > b->order) - (a->order < b->order);
}

void fortran_source_read(const StrList *lines, FortranReaderOptions options, FortranParsedSource *source) {
    SourceRead reader = {.lines = lines, .options = options, .source = source};
    static const FortranReaderOps reader_ops = {read_line, directive, include, inactive, comment, macro, diagnostic,
                                                read_statement};
    static const FortranStatementPassOps statement_ops = {
        statement_input, parse_statement, discard_statement, structure_view, structure_result, copy_constructs, syntax_error,
    };
    fortran_reader_read(lines->len, options, &reader_ops, &reader);
    fortran_statement_pass(source->statements.len, source->unresolved_include, &statement_ops, &reader);
    if (source->diagnostics.len > 1)
        qsort(source->diagnostics.items, source->diagnostics.len, sizeof *source->diagnostics.items, compare_diagnostics);
    array_free(&reader.structure_tokens);
    array_free(&reader.arrays);
}

void fortran_source_free(FortranParsedSource *source) {
    for (size_t i = 0; i < source->statements.len; i++) {
        FortranParsedSourceStmt *st = &source->statements.items[i];
        fortran_statement_free(&st->parsed);
        strlist_free(&st->token_text);
        str_free(&st->label);
    }
    for (size_t i = 0; i < source->diagnostics.len; i++) str_free(&source->diagnostics.items[i].message);
    for (size_t i = 0; i < source->comments.len; i++) str_free(&source->comments.items[i].text);
    for (size_t i = 0; i < source->directives.len; i++) {
        str_free(&source->directives.items[i].name);
        str_free(&source->directives.items[i].text);
    }
    for (size_t i = 0; i < source->macros.len; i++) {
        str_free(&source->macros.items[i].name);
        str_free(&source->macros.items[i].body);
    }
    for (size_t i = 0; i < source->constructs.len; i++) array_free(&source->constructs.items[i].children);
    array_free(&source->statements);
    array_free(&source->diagnostics);
    array_free(&source->comments);
    array_free(&source->directives);
    array_free(&source->macros);
    array_free(&source->constructs);
    array_free(&source->inactive_lines);
}
