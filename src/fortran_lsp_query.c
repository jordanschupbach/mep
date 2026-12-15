#include "fortran_lsp_query.h"
#include "fortran_lsp_call.h"
#include "fortran_lsp_complete.h"
#include "fortran_lsp_doc.h"
#include "fortran_lsp_render.h"
#include "fortran_lsp_text.h"
#include "fortran_lsp_vocab.h"

static const FortranModelScope *scope_at(const void *data, int index) {
    return &((const FortranLspDocument *)data)->scopes.records.items[index];
}

static const FortranModelSymbol *symbol_at(const void *data, int index) {
    return &((const FortranLspDocument *)data)->syms.items[index];
}

static size_t scope_count(const void *data) { return ((const FortranLspDocument *)data)->scopes.records.len; }

static FortranLookupScope lookup_scope(const void *data, int index) {
    const FortranLspDocument *doc = data;
    const FortranModelScope *scope = scope_at(data, index);
    StrView parent = {0};
    if (scope->kind == FORTRAN_STMT_Submodule && scope->construct > 0) {
        int open = doc->src.constructs.items[scope->construct].open;
        parent = str_view(&doc->src.statements.items[open].parsed.unit_parent);
    }
    return (FortranLookupScope){scope->parent, parent, scope->uses.len, scope->default_private};
}

static FortranLookupSymbol lookup_symbol(const void *data, int index) {
    const FortranModelSymbol *symbol = symbol_at(data, index);
    return (FortranLookupSymbol){symbol->scope, symbol->attrs, str_view(&symbol->name), str_view(&symbol->from),
                                 symbol->kind == FORTRAN_SYMBOL_USE, symbol->placeholder};
}

static int lookup_name(const void *data, int scope, StrView name) {
    return fortran_name_index_get(&scope_at(data, scope)->names, name);
}

static void lookup_names(const void *data, int scope, FortranLookupName visit, void *ctx) {
    const FortranNameIndex *names = &scope_at(data, scope)->names;
    for (size_t i = 0; i < strmap_len(&names->entries); i++) {
        int id;
        StrView name = fortran_name_index_at(names, i, &id);
        visit(ctx, name, id);
    }
}

static int lookup_module(const void *data, StrView name) {
    return fortran_name_index_get(&((const FortranLspDocument *)data)->scopes.modules, name);
}

static const void *lookup_import(const void *data, StrView name) { return fortran_lsp_import(data, name); }

static FortranLookupUse lookup_use(const void *data, int scope, size_t index) {
    const FortranUseEntry *use = &scope_at(data, scope)->uses.items[index];
    return (FortranLookupUse){str_view(&use->module), &use->renamed, use->only};
}

static bool hidden_name(const void *hidden, StrView name) { return strmap_has(hidden, name); }

const FortranLookupOps fortran_document_lookup_ops = {
    scope_count, lookup_scope, lookup_symbol, lookup_name, lookup_names, lookup_module, lookup_import, lookup_use, hidden_name,
};

static FortranMemberSymbol member_symbol(const void *data, int index) {
    const FortranModelSymbol *s = symbol_at(data, index);
    return (FortranMemberSymbol){s->kind, str_view(&s->name), str_view(&s->type), str_view(&s->extends),
                                  str_view(&s->result), s->scope, s->owner, s->unit};
}

static int local_type(const void *data, StrView name) {
    return fortran_name_index_get(&((const FortranLspDocument *)data)->scopes.types, name);
}

static FortranLookupTarget imported_type(const void *data, StrView name) {
    const FortranLspDocument *owner = data;
    for (size_t i = 0; i < strmap_len(&owner->imports); i++) {
        StrView module;
        const FortranLspDocument *doc = fortran_lsp_import_at(owner, i, &module)->document;
        int id = local_type(doc, name);
        if (id >= 0) return (FortranLookupTarget){doc, id};
    }
    return (FortranLookupTarget){NULL, -1};
}

static FortranResolveComponents components(const void *data, int index) {
    return fortran_lsp_components(&((const FortranLspDocument *)data)->indexes, index);
}

const FortranMembersOps fortran_document_members_ops = {
    &fortran_document_lookup_ops, member_symbol, local_type, imported_type, components,
};

static FortranReferenceView reference_view(const void *ctx, size_t index) {
    const FortranLintRef *r = &((const FortranLspDocument *)ctx)->indexes.references.items[index];
    return (FortranReferenceView){{r->line, r->col, r->end_col}, r->symbol, r->name,
                                   r->context == FORTRAN_REF_CONSTRUCT, r->context == FORTRAN_REF_MODULE};
}

static FortranSymbolView symbol_view(const void *ctx, size_t index) {
    const FortranModelSymbol *s = symbol_at(ctx, (int)index);
    return (FortranSymbolView){{s->line, s->col, s->end_col}, s->scope, str_view(&s->name),
                               s->unit >= 0 || s->kind == FORTRAN_SYMBOL_TYPE, s->kind == FORTRAN_SYMBOL_USE};
}

static FortranRefSource references_of(const FortranLspDocument *doc) {
    return (FortranRefSource){doc, doc->indexes.references.len, doc->syms.len, reference_view, symbol_view, lookup_name};
}

static FortranScopeBounds bounds(const void *ctx, size_t index) {
    const FortranModelScope *scope = scope_at(ctx, (int)index);
    return (FortranScopeBounds){scope->first_line, scope->last_line};
}

int fortran_document_scope_at(const FortranLspDocument *doc, int line) {
    return fortran_scope_at_line(doc, scope_count(doc), line, bounds);
}

FortranLookupTarget fortran_document_target_at(const FortranLspDocument *doc, int line, int col, FortranRefSpan *span) {
    if (line < 0 || (size_t)line >= doc->lines.len) return (FortranLookupTarget){NULL, -1};
    FortranRefSource refs = references_of(doc);
    FortranRefSpan range;
    FortranLookupTarget target = fortran_target_at(&fortran_document_members_ops, &refs,
        fortran_document_scope_at(doc, line), str_view(&doc->lines.items[line]), line, col, &range);
    if (span && target.doc && target.symbol >= 0) *span = range;
    return target;
}

FortranNativeLocation fortran_document_definition(const FortranLspDocument *doc, int line, int col) {
    FortranLookupTarget target = fortran_document_target_at(doc, line, col, NULL);
    if (!target.doc || target.symbol < 0) return (FortranNativeLocation){0};
    const FortranModelSymbol *symbol = symbol_at(target.doc, target.symbol);
    StrView path = target.doc == doc ? SV_LIT("") : fortran_lsp_document_path(target.doc);
    return (FortranNativeLocation){true, {symbol->line, symbol->col, symbol->end_col}, path};
}

void fortran_document_references(const FortranLspDocument *doc, int line, int col, FortranRefEmit emit, void *ctx) {
    FortranRefSource source = references_of(doc);
    fortran_references(&source, line, col, emit, ctx);
}

FortranNativeRenameTarget fortran_document_prepare_rename(const FortranLspDocument *doc, int line, int col) {
    FortranRefSource source = references_of(doc);
    FortranRefSpan span;
    if (!fortran_prepare_rename(&source, line, col, &span)) return (FortranNativeRenameTarget){0};
    StrView placeholder = sv_sub(str_view(&doc->lines.items[span.line]), (size_t)span.start, (size_t)(span.end - span.start));
    return (FortranNativeRenameTarget){true, span, placeholder};
}

bool fortran_document_rename(const FortranLspDocument *doc, int line, int col, StrView name,
                             FortranRefEmit emit, void *ctx, Str *error) {
    FortranRefSource source = references_of(doc);
    return fortran_rename(&source, line, col, name, emit, ctx, error);
}

static FortranOutlineConstruct outline_construct(const void *data, size_t index) {
    const FortranLspDocument *doc = data;
    const FortranConstruct *c = &doc->src.constructs.items[index];
    return (FortranOutlineConstruct){c->kind, c->open, c->close, c->parent};
}

static FortranOutlineStmt outline_statement(const void *data, int index) {
    const FortranLspDocument *doc = data;
    const FortranParsedSourceStmt *s = &doc->src.statements.items[index];
    return (FortranOutlineStmt){
        str_view(&s->parsed.unit_name), str_view(&s->parsed.unit_spelling), s->pos, s->end,
        s->parsed.unit_pos, s->parsed.unit_end,
    };
}

static FortranOutlineEntity outline_entity(const void *data, int index) {
    const FortranModelSymbol *s = symbol_at(data, index);
    FortranOutlineEntityKind kind = FORTRAN_OUTLINE_OTHER_ENTITY;
    switch (s->kind) {
    case FORTRAN_SYMBOL_VARIABLE: kind = FORTRAN_OUTLINE_VARIABLE_ENTITY; break;
    case FORTRAN_SYMBOL_PARAMETER: kind = FORTRAN_OUTLINE_PARAMETER_ENTITY; break;
    case FORTRAN_SYMBOL_BINDING: kind = FORTRAN_OUTLINE_BINDING_ENTITY; break;
    default: break;
    }
    return (FortranOutlineEntity){
        kind, str_view(&s->spelling), str_view(&s->type), {s->line, s->col}, {s->line, s->end_col}, s->scope,
    };
}

static FortranOutlineScope outline_scope(const void *data, int index) {
    const FortranModelScope *scope = scope_at(data, index);
    return (FortranOutlineScope){scope->kind, scope->construct};
}

static int outline_comment_line(const void *data, size_t index) {
    const FortranLspDocument *doc = data;
    return doc->src.comments.items[index].pos.line;
}

static FortranOutlineSource outline_source(const FortranLspDocument *doc) {
    return (FortranOutlineSource){
        doc, doc->src.constructs.len, doc->syms.len, doc->src.comments.len, (int)doc->lines.len,
        outline_construct, outline_statement, outline_entity, outline_scope, outline_comment_line,
    };
}

void fortran_document_outline(const FortranLspDocument *doc,
                              void (*emit)(void *ctx, const FortranOutlineSymbol *symbol), void *ctx) {
    FortranOutlineSource source = outline_source(doc);
    fortran_lsp_outline(&source, doc->indexes.groups.items, doc->indexes.groups.len, emit, ctx);
}

void fortran_document_folds(const FortranLspDocument *doc,
                            void (*emit)(void *ctx, int start, int end, bool comment), void *ctx) {
    FortranOutlineSource source = outline_source(doc);
    fortran_lsp_folds(&source, emit, ctx);
}

static StrView document_line(const void *data, int row) {
    const FortranLspDocument *doc = data;
    return str_view(&doc->lines.items[row]);
}

static bool trailing_doc(const void *data, int row, StrView *text) {
    const FortranLspDocument *doc = data;
    return fortran_lsp_get_trailing_doc(&doc->indexes, row, text);
}

FortranDoc fortran_document_symbol_doc(FortranLookupTarget target) {
    const FortranLspDocument *doc = target.doc;
    const FortranModelSymbol *symbol = symbol_at(doc, target.symbol);
    if (symbol->stmt < 0 || (size_t)symbol->stmt >= doc->src.statements.len) return (FortranDoc){0};
    const FortranParsedSourceStmt *st = &doc->src.statements.items[symbol->stmt];
    int first = st->pos.line;
    if (st->label.len && st->label_pos.line < first) first = st->label_pos.line;
    int last = st->end.line > first ? st->end.line : first;
    FortranDocSource source = {doc, (int)doc->lines.len, document_line, trailing_doc};
    return fortran_doc_read(&source, first, last, symbol->decl_line >= 0 ? symbol->decl_line : symbol->line);
}

static StrView dummy_name(const void *data, size_t index) {
    const FortranModelSymbol *symbol = data;
    return str_view(&symbol->lists.dummies.items[index]);
}

static StrView specific_name(const void *data, size_t index) {
    const FortranModelSymbol *symbol = data;
    return str_view(&symbol->lists.specifics.items[index]);
}

static FortranRenderTarget render_target(FortranLookupTarget target) {
    const FortranLspDocument *doc = target.doc;
    const FortranModelSymbol *s = symbol_at(doc, target.symbol);
    int row = s->decl_line >= 0 ? s->decl_line : s->line;
    int end = s->decl_line >= 0 ? s->decl_end : s->end_col;
    StrView line = row >= 0 && (size_t)row < doc->lines.len ? document_line(doc, row) : SV_LIT("");
    FortranRenderSymbol symbol = {
        s->kind, str_view(&s->name), str_view(&s->spelling), str_view(&s->type), str_view(&s->prefix),
        str_view(&s->detail), str_view(&s->from), str_view(&s->result), str_view(&s->pass), str_view(&s->target),
        s->attrs, s->array, s, s->lists.dummies.len, s->lists.specifics.len, dummy_name, specific_name,
    };
    return (FortranRenderTarget){symbol, line, str_view(&s->extends), end > 0 ? (size_t)end : 0, s->unit, s->declared};
}

const FortranRenderOps fortran_document_render_ops = {&fortran_document_members_ops, render_target};

static FortranLookupTarget dummy_of(FortranLookupTarget proc, StrView name) {
    const FortranModelSymbol *s = symbol_at(proc.doc, proc.symbol);
    int id = -1;
    if (s->unit >= 0) {
        Str lower = str_from(name);
        str_ascii_lower(&lower);
        id = lookup_name(proc.doc, s->unit, str_view(&lower));
        str_free(&lower);
    }
    return (FortranLookupTarget){id >= 0 ? proc.doc : NULL, id};
}

typedef struct ArgumentContext {
    FortranLookupTarget proc;
    const FortranDoc *doc;
} ArgumentContext;

static StrView argument_name(const void *data, size_t index) {
    const ArgumentContext *ctx = data;
    return dummy_name(symbol_at(ctx->proc.doc, ctx->proc.symbol), index);
}

static void argument_doc(const void *data, StrView name, Str *description, bool *optional) {
    const ArgumentContext *ctx = data;
    for (size_t i = 0; i < ctx->doc->params.len; i++) {
        const FortranDocParam *param = &ctx->doc->params.items[i];
        if (sv_eq_ignore_ascii_case(str_view(&param->name), name)) str_set(description, str_view(&param->text));
    }
    FortranLookupTarget dummy = dummy_of(ctx->proc, name);
    *optional = dummy.doc && (symbol_at(dummy.doc, dummy.symbol)->attrs & FORTRAN_ATTR_OPTIONAL);
    if (!description->len && dummy.doc) {
        FortranDoc doc = fortran_document_symbol_doc(dummy);
        str_set(description, str_view(&doc.body));
        fortran_doc_free(&doc);
    }
}

static FortranDocSymbol doc_symbol(FortranLookupTarget target) {
    const FortranModelSymbol *s = symbol_at(target.doc, target.symbol);
    return (FortranDocSymbol){s->kind, str_view(&s->name), str_view(&s->spelling), str_view(&s->target),
                              s->owner, &s->lists.specifics, &s->lists.dummies,
                              sv_eq(str_view(&s->detail), SV_LIT("generic binding"))};
}

static Str doc_body(FortranLookupTarget target, bool *has_params) {
    FortranDoc doc = fortran_document_symbol_doc(target);
    if (has_params) *has_params = doc.params.len || doc.returns.len;
    Str body = doc.body;
    doc.body = (Str){0};
    fortran_doc_free(&doc);
    return body;
}

static Str passed_dummy(FortranLookupTarget proc, FortranLookupTarget binding) {
    if (!binding.doc || binding.symbol < 0) return (Str){0};
    const FortranModelSymbol *s = symbol_at(proc.doc, proc.symbol);
    StrView pass = str_view(&symbol_at(binding.doc, binding.symbol)->pass);
    return fortran_signature_passed_dummy(pass, s->lists.dummies.len ? dummy_name(s, 0) : SV_LIT(""));
}

static Str argument_docs(FortranLookupTarget proc, const FortranDoc *doc, StrView skip) {
    const FortranModelSymbol *s = symbol_at(proc.doc, proc.symbol);
    Str derived_returns = {0};
    StrView returns = str_view(&doc->returns);
    if (!returns.len && s->kind == FORTRAN_SYMBOL_FUNCTION) {
        FortranLookupTarget result = dummy_of(proc, str_view(s->result.len ? &s->result : &s->name));
        if (result.doc && result.symbol != proc.symbol) {
            FortranDoc result_doc = fortran_document_symbol_doc(result);
            derived_returns = fortran_lsp_doc_summary(str_view(&result_doc.body));
            returns = str_view(&derived_returns);
            fortran_doc_free(&result_doc);
        }
    }
    ArgumentContext ctx = {proc, doc};
    FortranArgumentDocs args = {&ctx, s->lists.dummies.len, argument_name, argument_doc};
    Str result = fortran_signature_argument_docs(&args, skip, returns);
    str_free(&derived_returns);
    return result;
}

static Str doc_arguments(FortranLookupTarget proc, FortranLookupTarget binding, bool use_binding_docs) {
    FortranDoc doc = fortran_document_symbol_doc(use_binding_docs ? binding : proc);
    Str skip = passed_dummy(proc, binding);
    Str result = argument_docs(proc, &doc, str_view(&skip));
    str_free(&skip);
    fortran_doc_free(&doc);
    return result;
}

static Str dummy_fallback(FortranLookupTarget target) {
    const FortranModelSymbol *s = symbol_at(target.doc, target.symbol);
    if (s->scope <= 0) return (Str){0};
    const FortranModelScope *scope = scope_at(target.doc, s->scope);
    if (scope->parent < 0) return (Str){0};
    int id = lookup_name(target.doc, scope->parent, str_view(&scope->name));
    if (id < 0) return (Str){0};
    FortranDoc doc = fortran_document_symbol_doc((FortranLookupTarget){target.doc, id});
    Str result = {0};
    for (size_t i = 0; i < doc.params.len; i++) {
        const FortranDocParam *param = &doc.params.items[i];
        if (sv_eq(str_view(&param->name), str_view(&s->name))) {
            result = str_from(str_view(&param->text));
            break;
        }
    }
    fortran_doc_free(&doc);
    return result;
}

Str fortran_document_target_docs(FortranLookupTarget target, bool list_specifics) {
    const FortranTargetDocOps ops = {
        &fortran_document_members_ops, doc_symbol, doc_body, doc_arguments, dummy_fallback,
    };
    return fortran_target_docs(&ops, target, list_specifics);
}

static void append_origin(Str *text, FortranLookupTarget target, const FortranLspDocument *from) {
    const FortranLspDocument *doc = target.doc;
    const FortranModelSymbol *s = symbol_at(doc, target.symbol);
    const char *kind = fortran_symbol_kind_word(s->kind);
    StrView detail = str_view(&s->detail);
    if (s->kind == FORTRAN_SYMBOL_FUNCTION && sv_eq(detail, SV_LIT("statement function"))) kind = "statement function";
    if (s->kind == FORTRAN_SYMBOL_BINDING && sv_eq(detail, SV_LIT("generic binding"))) kind = "generic type-bound procedure";
    str_append_cstr(text, kind);
    if (doc == from) {
        str_appendf(text, ", declared on line %d", s->line + 1);
        return;
    }
    for (int sc = fortran_member_scope(&fortran_document_members_ops, target); sc > 0; sc = scope_at(doc, sc)->parent) {
        const FortranModelScope *scope = scope_at(doc, sc);
        if (scope->kind != FORTRAN_STMT_Module && scope->kind != FORTRAN_STMT_Submodule) continue;
        if (scope->name.len && s->kind != FORTRAN_SYMBOL_MODULE) {
            str_append(text, SV_LIT(" from module `"));
            str_append(text, str_view(&scope->name));
            str_append(text, SV_LIT("`"));
        }
        break;
    }
    StrView path = str_view(&doc->path);
    size_t start = path.len;
    while (start && path.ptr[start - 1] != '/') start--;
    str_append(text, SV_LIT(", "));
    str_append(text, sv_sub(path, start, path.len - start));
    str_appendf(text, ":%d", s->line + 1);
}

FortranNativeHover fortran_document_hover(const FortranLspDocument *doc, int line, int col) {
    if (line < 0 || (size_t)line >= doc->lines.len) return (FortranNativeHover){0};
    FortranRefSpan span = {line, 0, 0};
    FortranLookupTarget target = fortran_document_target_at(doc, line, col, &span);
    if (!target.doc || target.symbol < 0) {
        StrView word = fortran_lsp_word_at(document_line(doc, line), col, &span.start, &span.end);
        return (FortranNativeHover){span, fortran_render_intrinsic_hover(word)};
    }
    Str text = str_from(SV_LIT("```fortran\n"));
    Str declaration = fortran_render_target(&fortran_document_render_ops, target, false);
    Str docs = fortran_document_target_docs(target, true);
    str_append(&text, str_view(&declaration));
    str_append(&text, SV_LIT("\n```\n"));
    if (docs.len) {
        str_append(&text, str_view(&docs));
        str_append(&text, SV_LIT("\n\n"));
    }
    append_origin(&text, target, doc);
    str_free(&docs);
    str_free(&declaration);
    return (FortranNativeHover){span, text};
}

typedef struct CompletionOutput {
    void (*emit)(void *ctx, FortranNativeCompletion item);
    void *ctx;
} CompletionOutput;

static StrView completion_module(const void *data, size_t index) {
    const FortranLspDocument *doc = data;
    return str_view(&doc->known_modules.items[index]);
}

static StrView completion_spelling(FortranLookupTarget target) {
    return str_view(&symbol_at(target.doc, target.symbol)->spelling);
}

static void complete_target(void *data, StrView label, FortranLookupTarget target,
                            FortranCompletionPresentation presentation, FortranCompletionKind fallback,
                            int start, int end) {
    CompletionOutput *out = data;
    int kind = (int)fallback;
    Str detail;
    if (presentation == FORTRAN_COMPLETION_TARGET) {
        kind = fortran_render_completion_kind(symbol_at(target.doc, target.symbol)->kind);
        detail = fortran_render_target(&fortran_document_render_ops, target, true);
    } else {
        FortranRenderTarget record = render_target(target);
        detail = fortran_render_symbol(&record.symbol);
    }
    Str docs = {0};
    if (presentation != FORTRAN_COMPLETION_DETAIL_ONLY) docs = fortran_document_target_docs(target, false);
    out->emit(out->ctx, (FortranNativeCompletion){label, str_view(&detail), str_view(&docs), kind, start, end});
    str_free(&docs);
    str_free(&detail);
}

static void complete_item(void *data, StrView label, FortranCompletionKind kind, StrView detail, StrView docs,
                          int start, int end) {
    CompletionOutput *out = data;
    out->emit(out->ctx, (FortranNativeCompletion){label, detail, docs, (int)kind, start, end});
}

void fortran_document_complete(const FortranLspDocument *doc, int line, int column,
                               void (*emit)(void *ctx, FortranNativeCompletion item), void *ctx) {
    if (line < 0 || (size_t)line >= doc->lines.len) return;
    CompletionOutput out = {emit, ctx};
    FortranCompletionLookup lookup = {
        &fortran_document_members_ops, doc, &doc->scopes.modules, doc->known_modules.len,
        completion_module, completion_spelling, &out, complete_target, complete_item,
    };
    fortran_completion_lookup_run(document_line(doc, line), column, fortran_document_scope_at(doc, line), &lookup);
}

static void append_paragraph(Str *out, StrView text) {
    if (!text.len) return;
    if (out->len) str_append(out, SV_LIT("\n\n"));
    str_append(out, text);
}

static Str declaration_code(FortranLookupTarget target) {
    FortranRenderTarget record = render_target(target);
    Str declaration = fortran_render_declaration(&record.symbol, record.line, record.end_column);
    Str text = str_from(SV_LIT("`"));
    str_append(&text, str_view(&declaration));
    str_append(&text, SV_LIT("`"));
    str_free(&declaration);
    return text;
}

static Str signature_param_doc(FortranLookupTarget proc, const FortranDoc *doc, StrView name) {
    FortranLookupTarget dummy = dummy_of(proc, name);
    Str text = {0};
    if (dummy.doc && symbol_at(dummy.doc, dummy.symbol)->declared) text = declaration_code(dummy);
    Str lower = str_from(name);
    str_ascii_lower(&lower);
    StrView description = {0};
    for (size_t i = 0; i < doc->params.len; i++) {
        const FortranDocParam *param = &doc->params.items[i];
        if (sv_eq(str_view(&param->name), str_view(&lower))) description = str_view(&param->text);
    }
    str_free(&lower);
    if (!description.len && dummy.doc) {
        FortranDoc dummy_doc = fortran_document_symbol_doc(dummy);
        append_paragraph(&text, str_view(&dummy_doc.body));
        fortran_doc_free(&dummy_doc);
    } else {
        append_paragraph(&text, description);
    }
    return text;
}

typedef struct SignatureOutput {
    FortranNativeSignatureHelp *help;
    FortranLookupTarget target;
    Str summary;
    bool summarized;
} SignatureOutput;

static FortranCallableSymbol callable_symbol(FortranLookupTarget target) {
    const FortranModelSymbol *s = symbol_at(target.doc, target.symbol);
    return (FortranCallableSymbol){str_view(&s->spelling), str_view(&s->target), &s->lists.specifics,
                                   sv_eq(str_view(&s->detail), SV_LIT("generic binding"))};
}

static void procedure_signature(void *data, FortranLookupTarget proc, FortranLookupTarget binding, StrView name,
                                FortranOverloadNote note, bool summarize) {
    SignatureOutput *out = data;
    if (summarize && !out->summarized) {
        FortranDoc doc = fortran_document_symbol_doc(out->target);
        out->summary = fortran_lsp_doc_summary(str_view(&doc.body));
        out->summarized = true;
        fortran_doc_free(&doc);
    }
    bool has_binding = binding.doc && binding.symbol >= 0;
    const FortranModelSymbol *s = symbol_at(proc.doc, proc.symbol);
    Str docs = {0};
    if (note == FORTRAN_OVERLOAD_SPECIFIC) {
        docs = fortran_signature_note(str_view(&out->summary), SV_LIT("specific procedure"), str_view(&s->spelling));
    } else if (note == FORTRAN_OVERLOAD_BINDING) {
        docs = fortran_signature_note(str_view(&out->summary), SV_LIT("binding"), completion_spelling(binding));
    }
    FortranDoc doc = has_binding ? fortran_document_symbol_doc(binding) : (FortranDoc){0};
    if (!doc.body.len && !doc.params.len && !doc.returns.len) {
        fortran_doc_free(&doc);
        doc = fortran_document_symbol_doc(proc);
    }
    Str skip = passed_dummy(proc, binding);
    FortranSignatureLabel label = fortran_signature_label(name, str_view(&skip), true,
                                                           s->lists.dummies.len, dummy_name, s);
    FortranNativeSignature signature = {.label = label.text, .params = label.params};
    for (size_t i = 0; i < signature.params.len; i++) {
        Str param = signature_param_doc(proc, &doc, str_view(&signature.params.items[i]));
        strlist_push(&signature.param_docs, str_view(&param));
        str_free(&param);
    }
    Str arguments = argument_docs(proc, &doc, str_view(&skip));
    if (doc.body.len || arguments.len) {
        append_paragraph(&docs, str_view(&doc.body));
        append_paragraph(&docs, str_view(&arguments));
    } else {
        append_paragraph(&docs, sv_from_cstr(fortran_symbol_kind_word(s->kind)));
    }
    signature.documentation = docs;
    array_push(&out->help->signatures, signature);
    str_free(&arguments);
    str_free(&skip);
    fortran_doc_free(&doc);
}

typedef ARRAY(FortranLookupTarget) ConstructorMembers;

static void append_component(void *data, FortranLookupTarget member) {
    ConstructorMembers *members = data;
    array_push(members, member);
}

static StrView component_name(const void *data, size_t index) {
    const ConstructorMembers *members = data;
    return completion_spelling(members->items[index]);
}

static void constructor_signature(void *data, FortranLookupTarget type, StrView name) {
    SignatureOutput *out = data;
    ConstructorMembers members = ARRAY_INIT;
    fortran_constructor_members(&fortran_document_members_ops, type, append_component, &members);
    FortranSignatureLabel label = fortran_signature_label(name, SV_LIT(""), false, members.len, component_name, &members);
    FortranNativeSignature signature = {.label = label.text, .params = label.params};
    for (size_t i = 0; i < members.len; i++) {
        FortranLookupTarget member = members.items[i];
        Str text = declaration_code(member);
        FortranDoc doc = fortran_document_symbol_doc(member);
        append_paragraph(&text, str_view(&doc.body));
        strlist_push(&signature.param_docs, str_view(&text));
        fortran_doc_free(&doc);
        str_free(&text);
    }
    array_free(&members);
    FortranDoc doc = fortran_document_symbol_doc(type);
    signature.documentation = str_from(SV_LIT("*structure constructor*"));
    append_paragraph(&signature.documentation, str_view(&doc.body));
    fortran_doc_free(&doc);
    array_push(&out->help->signatures, signature);
}

static size_t signature_param_count(const void *data, size_t index) {
    const FortranNativeSignatureHelp *help = data;
    return help->signatures.items[index].params.len;
}

static StrView signature_param(const void *data, size_t index, size_t param) {
    const FortranNativeSignatureHelp *help = data;
    return str_view(&help->signatures.items[index].params.items[param]);
}

FortranNativeSignatureHelp fortran_document_signature(const FortranLspDocument *doc, int line, int col) {
    FortranNativeSignatureHelp help = {0};
    if (line < 0 || (size_t)line >= doc->lines.len) return help;
    StrView text = document_line(doc, line);
    FortranCallSite site;
    if (!fortran_call_site(text, col, &site)) return help;

    Str name = str_from(site.name);
    str_ascii_lower(&name);
    int scope = fortran_document_scope_at(doc, line);
    FortranLookupTarget via = {NULL, -1};
    FortranLookupTarget target;
    if (site.member_percent >= 0) {
        StrList chain = fortran_lsp_member_chain(text, site.member_percent);
        FortranLookupTarget base = fortran_resolve_member_chain(&fortran_document_members_ops, doc, scope, &chain);
        strlist_free(&chain);
        via = fortran_type_of(&fortran_document_members_ops, base);
        target = fortran_member_of(&fortran_document_members_ops, via, str_view(&name));
    } else {
        target = fortran_lookup_in(&fortran_document_lookup_ops, doc, scope, str_view(&name), 0);
    }
    const FortranOverloadOps ops = {callable_symbol, procedure_signature, constructor_signature};
    SignatureOutput out = {.help = &help, .target = target};
    fortran_overloads(&fortran_document_members_ops, &ops, target, via, site.name, &out);
    str_free(&out.summary);
    if (help.signatures.len) {
        FortranSignatureView view = {&help, help.signatures.len, signature_param_count, signature_param};
        FortranSignatureSelection selected = fortran_signature_select(&view, &site);
        help.active_signature = selected.signature;
        help.active_param = selected.parameter;
    } else {
        const FortranVocabEntry *entry = FortranVocabFind(str_cstr(&name), name.len);
        if (entry && *entry->signature) {
            StrView label = fortran_signature_first_line(sv_from_cstr(entry->signature));
            FortranNativeSignature signature = {
                .label = str_from(label), .params = fortran_signature_intrinsic_params(label),
                .documentation = str_from(sv_from_cstr(entry->summary)),
            };
            help.active_param = fortran_signature_parameter(site.commas, signature.params.len);
            array_push(&help.signatures, signature);
        }
    }
    str_free(&name);
    return help;
}

void fortran_document_signature_free(FortranNativeSignatureHelp *help) {
    for (size_t i = 0; i < help->signatures.len; i++) {
        FortranNativeSignature *signature = &help->signatures.items[i];
        str_free(&signature->label);
        str_free(&signature->documentation);
        strlist_free(&signature->params);
        strlist_free(&signature->param_docs);
    }
    array_free(&help->signatures);
}
