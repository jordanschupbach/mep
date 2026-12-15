#include "apl_lsp_analysis.h"

#include <ctype.h>

#include "apl_lsp_control.h"
#include "apl_lsp_header.h"
#include "apl_lsp_walk.h"
#include "base/mem.h"
#include "base/sort.h"

typedef struct Analyzer {
    AplAnalysis *doc;
    int tradfn;
    bool file_function;
    size_t tradfn_base;
    AplControlStack control;
    AplBracketStack brackets;
} Analyzer;

static AplAnalysisRange token_range(int line, const AplToken *token) {
    return (AplAnalysisRange){line, token->col, line, token->end};
}

static StrView trim(StrView text) {
    size_t first = 0, end = text.len;
    while (first < end && isspace((unsigned char)text.ptr[first])) first++;
    while (end > first && isspace((unsigned char)text.ptr[end - 1])) end--;
    return sv_sub(text, first, end - first);
}

static void diagnostic(Analyzer *a, AplAnalysisRange range, AplDiagnosticSeverity severity,
                       const char *code, Str message) {
    array_push(&a->doc->diagnostics, ((AplAnalysisDiagnostic){range, severity, code, message}));
}

static void walk_diagnostic(void *context, int line, int col, int end, AplDiagnosticSeverity severity,
                            const char *code, StrView message) {
    diagnostic(context, (AplAnalysisRange){line, col, line, end}, severity, code, str_from(message));
}

static Str qualify(const Analyzer *a, StrView name, int parent) {
    Str out = STR_INIT;
    if (parent >= 0) {
        str_append(&out, str_view(&a->doc->definitions.items[parent].qualified));
        str_push(&out, '.');
    }
    str_append(&out, name);
    return out;
}

static void header_issues(Analyzer *a, int line, const AplToken *code, size_t count, const AplTradfnHeader *header) {
    for (size_t i = 0; i < header->issues.len; i++) {
        const AplHeaderIssue *issue = &header->issues.items[i];
        const AplToken empty = {0};
        const AplToken *token = count ? &code[issue->token_index] : &empty;
        const AplAnalysisRange range = token_range(line, token);
        switch (issue->kind) {
        case APL_HEADER_MALFORMED:
            diagnostic(a, range, APL_DIAGNOSTIC_ERROR, "syntax-error", str_from_cstr("malformed function header"));
            break;
        case APL_HEADER_EXPECTED_LOCAL:
            diagnostic(a, range, APL_DIAGNOSTIC_ERROR, "syntax-error", str_from_cstr("expected a name after ';' in the header"));
            break;
        case APL_HEADER_UNEXPECTED_TOKEN: {
            Str message = str_from(SV_LIT("unexpected '"));
            str_append(&message, token->text);
            str_append(&message, SV_LIT("' in the header"));
            diagnostic(a, range, APL_DIAGNOSTIC_ERROR, "syntax-error", message);
            break;
        }
        case APL_HEADER_SYSTEM_LOCAL: {
            AplTokenIssues issues = apl_lsp_token_issues(token, NULL, false, false, false);
            for (size_t j = 0; j < issues.count; j++) {
                const AplTokenIssue *entry = &issues.items[j];
                walk_diagnostic(a, line, token->col, entry->end_col, entry->severity, entry->code, str_view(&entry->message));
            }
            apl_lsp_token_issues_free(&issues);
            break;
        }
        }
    }
}

static bool open_tradfn(Analyzer *a, int line, size_t count, size_t from) {
    const AplToken *code = a->doc->tokens[line].items;
    const StrView source = str_view(&a->doc->lines.items[line]);
    AplTradfnHeader header = apl_lsp_parse_tradfn_header(code, count, from);
    const bool found = header.name_token != NULL;
    header_issues(a, line, code, count, &header);
    AplAnalysisDefinition def = {0};
    def.kind = header.is_operator ? APL_DEF_TRADOP : APL_DEF_TRADFN;
    def.name = str_from(header.name);
    def.result = header.result;
    header.result = (Str){0};
    def.left = str_from(header.left);
    def.right = str_from(header.right);
    def.left_operand = str_from(header.left_operand);
    def.right_operand = str_from(header.right_operand);
    def.left_optional = header.left_optional;
    def.shy_result = header.shy_result;
    def.locals = header.locals;
    header.locals = (StrList){0};
    if (from < count)
        def.header = str_from(trim(sv_sub(source, (size_t)code[from].col, (size_t)(code[count - 1].end - code[from].col))));
    def.parent = apl_lsp_control_namespace(&a->control);
    def.owner = -1;
    def.qualified = qualify(a, header.name, def.parent);
    def.doc = apl_lsp_comment_doc(a->doc->tokens, a->doc->lines.len, (size_t)line, false);
    def.range = (AplAnalysisRange){line, count ? code[0].col : 0, line, (int)source.len};
    def.selection = found ? token_range(line, header.name_token) : def.range;
    a->tradfn = (int)a->doc->definitions.len;
    a->tradfn_base = a->control.len;
    array_push(&a->doc->definitions, def);
    apl_lsp_tradfn_header_free(&header);
    return found;
}

static void walk_open_tradfn(void *context, int line, size_t count, size_t from) {
    open_tradfn(context, line, count, from);
}

static int start_file_function(Analyzer *a) {
    for (size_t i = 0; i < a->doc->lines.len; i++) {
        const AplTokens *tokens = &a->doc->tokens[i];
        const size_t count = apl_lsp_code_count(tokens);
        if (!count) continue;
        if (tokens->items[0].kind == APL_TOK_DEL) return 0;
        for (size_t j = 0; j < count; j++) {
            if (tokens->items[j].kind == APL_TOK_LBRACE) return 0;
        }
        if (!open_tradfn(a, (int)i, count, 0)) return 0;
        a->file_function = true;
        return (int)i + 1;
    }
    return 0;
}

static void unclosed_control(Analyzer *a, size_t base, StrView where) {
    AplControlFrame frame;
    while (apl_lsp_control_pop_to(&a->control, base, &frame))
        diagnostic(a, token_range(frame.line, frame.token), APL_DIAGNOSTIC_ERROR, "control-structure",
                   apl_lsp_unclosed_control(frame.pair, frame.token->text, where));
}

static void unclosed_brackets(Analyzer *a, StrView where) {
    for (size_t i = 0; i < a->brackets.len; i++) {
        const AplOpenBracket *open = &a->brackets.items[i];
        diagnostic(a, token_range(open->line, open->token), APL_DIAGNOSTIC_ERROR, "unbalanced",
                   apl_lsp_bracket_unclosed(open, where));
    }
    apl_lsp_brackets_clear(&a->brackets);
}

static void walk_unclosed_brackets(void *context) {
    unclosed_brackets(context, SV_LIT("the function starts"));
}

static void fold(Analyzer *a, int first, int last, bool comment) {
    if (last > first) array_push(&a->doc->folds, ((AplAnalysisFold){first, last, comment}));
}

static void walk_close_tradfn(void *context, int line, size_t delimiter) {
    Analyzer *a = context;
    AplAnalysisDefinition *def = &a->doc->definitions.items[a->tradfn];
    def->range.end_line = line;
    def->range.end_col = a->doc->tokens[line].items[delimiter].end;
    unclosed_control(a, a->tradfn_base, SV_LIT("the function ends"));
    unclosed_brackets(a, SV_LIT("the function ends"));
    fold(a, def->range.line, line, false);
    a->tradfn = -1;
}

static void walk_keyword(void *context, int line, size_t count, size_t index) {
    Analyzer *a = context;
    const AplToken *token = &a->doc->tokens[line].items[index];
    AplControlStep step = apl_lsp_control_step(&a->control, token, line, a->brackets.brace_count > 0,
                                               a->tradfn >= 0, a->tradfn_base);
    if (step.message.len) diagnostic(a, token_range(line, token), step.severity, step.code, step.message);
    else str_free(&step.message);
    if (step.opens_scope) {
        const StrView source = str_view(&a->doc->lines.items[line]);
        const AplScopeHeader header = apl_lsp_scope_header(token, index + 1 < count ? token + 1 : NULL,
                                                          source, str_view(&a->doc->path));
        AplAnalysisDefinition def = {0};
        def.kind = step.scope_kind;
        def.parent = apl_lsp_control_namespace(&a->control);
        def.owner = -1;
        def.name = str_from(header.name);
        def.qualified = qualify(a, header.name, def.parent);
        def.header = str_from(header.header);
        def.doc = apl_lsp_comment_doc(a->doc->tokens, a->doc->lines.len, (size_t)line, false);
        def.selection = token_range(line, header.selection);
        def.range = (AplAnalysisRange){line, token->col, line, (int)source.len};
        apl_lsp_control_set_definition(&a->control, (int)a->doc->definitions.len);
        array_push(&a->doc->definitions, def);
    }
    if (step.closes) {
        fold(a, step.closed.line, line, false);
        if (step.closed.definition >= 0) {
            AplAnalysisDefinition *def = &a->doc->definitions.items[step.closed.definition];
            def->range.end_line = line;
            def->range.end_col = token->end;
        }
    }
}

static bool binding_exists(StrView name, const void *context) {
    const AplAnalysis *doc = context;
    for (size_t i = 0; i < doc->definitions.len; i++) {
        if (sv_eq(str_view(&doc->definitions.items[i].qualified), name)) return true;
    }
    return false;
}

static int walk_assignment(void *context, int line, size_t index) {
    Analyzer *a = context;
    const AplToken *token = &a->doc->tokens[line].items[index];
    const int parent = apl_lsp_control_namespace(&a->control);
    const StrView ns = parent >= 0 ? str_view(&a->doc->definitions.items[parent].qualified) : (StrView){0};
    const StrView source = str_view(&a->doc->lines.items[line]);
    AplAssignment binding = apl_lsp_assignment(a->doc->tokens, a->doc->lines.len, (size_t)line, source, index, ns,
        a->tradfn >= 0 || a->brackets.brace_count > 0, binding_exists, a->doc);
    if (!binding.defines) {
        apl_lsp_assignment_free(&binding);
        return -1;
    }
    AplAnalysisDefinition def = {0};
    def.kind = binding.kind;
    def.name = str_from(binding.name);
    def.qualified = binding.qualified;
    def.header = str_from(binding.header);
    def.doc = binding.doc;
    def.selection = token_range(line, token);
    def.range = (AplAnalysisRange){line, token->col, line, (int)source.len};
    def.parent = parent;
    def.owner = -1;
    const int dfn = def.kind == APL_DEF_DFN ? (int)a->doc->definitions.len : -1;
    array_push(&a->doc->definitions, def);
    return dfn;
}

static void walk_label(void *context, int line, size_t index) {
    Analyzer *a = context;
    const AplToken *token = &a->doc->tokens[line].items[index];
    AplAnalysisDefinition *function = &a->doc->definitions.items[a->tradfn];
    AplAnalysisDefinition def = {0};
    def.kind = APL_DEF_LABEL;
    def.name = str_from(token->text);
    def.qualified = str_from(token->text);
    def.header = str_from(token->text);
    str_push(&def.header, ':');
    def.range = def.selection = token_range(line, token);
    def.parent = function->parent;
    def.owner = a->tradfn;
    strlist_push(&function->labels, token->text);
    array_push(&a->doc->definitions, def);
}

static void walk_dfn_use(void *context, AplDfnUse use, StrView spelling) {
    Analyzer *a = context;
    AplAnalysisDefinition *def = &a->doc->definitions.items[use.definition];
    switch (use.kind) {
    case APL_DFN_USE_LEFT: str_set(&def->left, spelling); break;
    case APL_DFN_USE_DEFAULT_LEFT: def->left_optional = true; break;
    case APL_DFN_USE_LEFT_OPERAND:
        def->kind = APL_DEF_DOP;
        str_set(&def->left_operand, spelling);
        break;
    case APL_DFN_USE_RIGHT_OPERAND:
        def->kind = APL_DEF_DOP;
        str_set(&def->right_operand, spelling);
        break;
    case APL_DFN_USE_NONE: break;
    }
}

static void walk_close_dfn(void *context, const AplOpenBracket *opening, int line, int end) {
    Analyzer *a = context;
    const AplAnalysisRange span = {opening->line, opening->token->col, line, end};
    array_push(&a->doc->dfns, ((AplAnalysisDfn){span, opening->dfn_def}));
    fold(a, opening->line, line, false);
    if (opening->dfn_def >= 0) {
        AplAnalysisDefinition *def = &a->doc->definitions.items[opening->dfn_def];
        def->range.end_line = line;
        def->range.end_col = end;
    }
}

static void finish(Analyzer *a) {
    const StrView where = SV_LIT("the end of the file");
    if (a->tradfn >= 0) {
        AplAnalysisDefinition *def = &a->doc->definitions.items[a->tradfn];
        if (a->file_function) {
            const int last = (int)a->doc->lines.len - 1;
            def->range.end_line = last;
            def->range.end_col = (int)a->doc->lines.items[last].len;
            fold(a, def->range.line, last, false);
        } else {
            Str message = str_from(SV_LIT("function "));
            str_append(&message, str_view(&def->name));
            str_append(&message, SV_LIT(" is not closed with ∇"));
            diagnostic(a, def->selection, APL_DIAGNOSTIC_ERROR, "unbalanced", message);
        }
        unclosed_control(a, a->tradfn_base, where);
    }
    unclosed_brackets(a, where);
    unclosed_control(a, 0, where);
}

static void comment_fold(size_t first, size_t last, void *context) {
    fold(context, (int)first, (int)last, true);
}

static int compare_folds(const void *left, const void *right, void *context) {
    (void)context;
    const AplAnalysisFold *a = left, *b = right;
    if (a->first != b->first) return a->first < b->first ? -1 : 1;
    return (b->last > a->last) - (b->last < a->last);
}

static int compare_diagnostics(const void *left, const void *right, void *context) {
    (void)context;
    const AplAnalysisDiagnostic *a = left, *b = right;
    if (a->range.line != b->range.line) return a->range.line < b->range.line ? -1 : 1;
    return (a->range.col > b->range.col) - (a->range.col < b->range.col);
}

AplAnalysis *apl_lsp_analyze(const StrView *lines, size_t count, StrView path) {
    AplAnalysis *doc = xcalloc(1, sizeof(*doc));
    doc->references = 1;
    doc->path = str_from(path);
    if (count) doc->tokens = xcalloc(count, sizeof(*doc->tokens));
    for (size_t i = 0; i < count; i++) {
        strlist_push(&doc->lines, lines[i]);
        doc->tokens[i] = apl_lex_line(str_view(&doc->lines.items[i]));
    }
    Analyzer a = {.doc = doc, .tradfn = -1};
    const AplWalkSink sink = {&a, walk_diagnostic, walk_open_tradfn, walk_close_tradfn, walk_unclosed_brackets,
                             walk_keyword, walk_label, walk_assignment, walk_dfn_use, walk_close_dfn};
    size_t basename = path.len;
    while (basename && path.ptr[basename - 1] != '/' && path.ptr[basename - 1] != '\\') basename--;
    const StrView name = sv_tail(path, basename);
    const size_t dot = sv_rfind_char(name, '.');
    const StrView ext = dot == SV_NPOS ? (StrView){0} : sv_tail(name, dot + 1);
    int first = 0;
    if (sv_eq_ignore_ascii_case(ext, SV_LIT("aplf")) || sv_eq_ignore_ascii_case(ext, SV_LIT("aplo")))
        first = start_file_function(&a);
    for (int line = first; line < (int)count; line++)
        apl_lsp_walk_line(&doc->tokens[line], line, a.tradfn >= 0, a.file_function, &a.brackets, &sink);
    finish(&a);
    sort_stable(doc->diagnostics.items, doc->diagnostics.len, sizeof(*doc->diagnostics.items), compare_diagnostics, NULL);
    apl_lsp_visit_comment_folds(doc->tokens, count, comment_fold, &a);
    sort_stable(doc->folds.items, doc->folds.len, sizeof(*doc->folds.items), compare_folds, NULL);
    array_reserve(&doc->resolve_definitions, doc->definitions.len);
    for (size_t i = 0; i < doc->definitions.len; i++) {
        const AplAnalysisDefinition *def = &doc->definitions.items[i];
        const AplAnalysisRange range = def->range;
        AplResolveDefinition resolved = {def->kind, str_view(&def->name), str_view(&def->qualified),
            str_view(&def->header), range.line, range.col, range.end_line, range.end_col, def->parent};
        array_push(&doc->resolve_definitions, resolved);
    }
    doc->resolve_view = (AplResolveDocument){doc->resolve_definitions.items, doc->resolve_definitions.len,
                                           str_view(&doc->path), doc};
    apl_lsp_control_free(&a.control);
    apl_lsp_brackets_free(&a.brackets);
    return doc;
}

AplAnalysis *apl_lsp_analysis_retain(AplAnalysis *doc) {
    if (doc) doc->references++;
    return doc;
}

void apl_lsp_analysis_free(AplAnalysis *doc) {
    if (!doc || --doc->references) return;
    for (size_t i = 0; i < doc->lines.len; i++) apl_tokens_free(&doc->tokens[i]);
    free(doc->tokens);
    strlist_free(&doc->lines);
    str_free(&doc->path);
    for (size_t i = 0; i < doc->definitions.len; i++) {
        AplAnalysisDefinition *def = &doc->definitions.items[i];
        str_free(&def->name);
        str_free(&def->qualified);
        str_free(&def->header);
        str_free(&def->result);
        str_free(&def->left);
        str_free(&def->right);
        str_free(&def->left_operand);
        str_free(&def->right_operand);
        str_free(&def->doc);
        strlist_free(&def->locals);
        strlist_free(&def->labels);
    }
    for (size_t i = 0; i < doc->diagnostics.len; i++) str_free(&doc->diagnostics.items[i].message);
    array_free(&doc->resolve_definitions);
    array_free(&doc->definitions);
    array_free(&doc->diagnostics);
    array_free(&doc->folds);
    array_free(&doc->dfns);
    free(doc);
}
