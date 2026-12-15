#include "prolog_lsp_outline.h"

#include "base/sort.h"

typedef struct {
    size_t index;
    int line;
    bool directive;
} Entry;
typedef ARRAY(Entry) Entries;

static int compare_lines(const void *left, const void *right, void *context) {
    (void)context;
    const Entry *a = left, *b = right;
    return (a->line > b->line) - (a->line < b->line);
}

static Entries declaration_order(const PrologDeclarations *file) {
    Entries entries = ARRAY_INIT;
    array_reserve(&entries, file->directives.len + file->predicates.len);
    for (size_t i = 0; i < file->directives.len; ++i)
        array_push(&entries, ((Entry){i, file->directives.items[i].line, true}));
    for (size_t i = 0; i < file->predicates.len; ++i)
        array_push(&entries, ((Entry){i, file->predicates.items[i].line, false}));
    sort_stable(entries.items, entries.len, sizeof(Entry), compare_lines, NULL);
    return entries;
}

static bool import_kind(StrView kind) {
    return sv_eq_cstr(kind, "use_module") || sv_eq_cstr(kind, "ensure_loaded") || sv_eq_cstr(kind, "consult") ||
           sv_eq_cstr(kind, "include") || sv_eq_cstr(kind, "reexport") || sv_eq_cstr(kind, "autoload");
}

static StrView directive_body(const PrologDirectiveRow *row) {
    return sv_sub(str_view(&row->text), 3, row->text.len - 4);
}

static Str predicate_indicator(const PrologPredicate *predicate) {
    Str indicator = prolog_lsp_indicator(str_view(&predicate->name), predicate->arity, predicate->dcg);
    if (predicate->qualifier.len) {
        Str name = prolog_lsp_quote_atom(str_view(&predicate->qualifier));
        str_push(&name, ':');
        str_append(&name, str_view(&indicator));
        str_free(&indicator);
        return name;
    }
    return indicator;
}

PrologOutline prolog_lsp_outline(const PrologDeclarations *file) {
    Entries order = declaration_order(file);
    PrologOutline rows = ARRAY_INIT;
    array_reserve(&rows, order.len);
    for (size_t i = 0; i < order.len; ++i) {
        const Entry entry = order.items[i];
        PrologOutlineRow row = {.line = entry.line};
        if (entry.directive) {
            const PrologDirectiveRow *directive = &file->directives.items[entry.index];
            const StrView kind = str_view(&directive->kind);
            const bool module = sv_eq_cstr(kind, "module");
            row.kind = module ? "module" : import_kind(kind) ? "import" : "directive";
            row.name = str_from(module ? str_view(&file->module) : directive_body(directive));
            row.signature = str_from(str_view(&directive->text));
            if (module) row.summary = str_from(str_view(&file->module_title));
        } else {
            const PrologPredicate *predicate = &file->predicates.items[entry.index];
            const PrologPredicateDoc doc = prolog_lsp_predicate_doc(file, predicate);
            row.kind = predicate->dcg ? "dcg" : "predicate";
            row.name = predicate_indicator(predicate);
            row.signature = prolog_lsp_predicate_signature(&doc);
            if (doc.block) row.summary = prolog_lsp_doc_summary(str_view(&doc.block->body));
        }
        array_push(&rows, row);
    }
    array_free(&order);
    return rows;
}

void prolog_lsp_outline_free(PrologOutline *outline) {
    for (size_t i = 0; i < outline->len; ++i) {
        PrologOutlineRow *row = &outline->items[i];
        str_free(&row->name);
        str_free(&row->signature);
        str_free(&row->summary);
    }
    array_free(outline);
}

enum { SYMBOL_MODULE = 2, SYMBOL_PACKAGE = 4, SYMBOL_METHOD = 6, SYMBOL_PROPERTY = 7,
       SYMBOL_FUNCTION = 12, SYMBOL_EVENT = 24 };

static PrologRange line_range(const PrologSource *source, int first, int last) {
    return (PrologRange){first, 0, last, (int)prolog_lsp_source_line(source, (size_t)last).len};
}

static void directive_symbol(PrologSymbols *out, const PrologDeclarations *file, const PrologSource *source,
                             const PrologDirectiveRow *row) {
    const StrView kind = str_view(&row->kind);
    const bool module = sv_eq_cstr(kind, "module");
    PrologSymbol symbol = {
        .name = str_from(module ? str_view(&file->module) : directive_body(row)),
        .kind = module ? SYMBOL_MODULE : import_kind(kind) ? SYMBOL_PACKAGE :
                prolog_lsp_declaration_name(kind) ? SYMBOL_PROPERTY : SYMBOL_EVENT,
        .parent = -1,
        .range = line_range(source, row->line, row->end_line), .selection = line_range(source, row->line, row->line),
    };
    if (module) symbol.detail = str_printf("%zu exports", file->exports.len);
    array_push(out, symbol);
}

static void predicate_symbols(PrologSymbols *out, const PrologDeclarations *file, const PrologSource *source,
                              const PrologPredicate *p) {
    const PrologPredicateDoc doc = prolog_lsp_predicate_doc(file, p);
    const int first = p->spans.len ? p->spans.items[0].first : p->line;
    const PrologSymbol symbol = {
        .name = predicate_indicator(p), .detail = prolog_lsp_predicate_signature(&doc),
        .kind = p->dcg ? SYMBOL_METHOD : SYMBOL_FUNCTION, .parent = -1,
        .range = line_range(source, first, p->end_line), .selection = {p->line, p->col, p->line, p->end_col},
    };
    const int parent = (int)out->len;
    array_push(out, symbol);
    if (p->spans.len <= 1) return;
    for (size_t i = 0; i < p->spans.len; ++i) {
        const PrologClauseSpan span = p->spans.items[i];
        const StrView line = sv_trim(prolog_lsp_source_line(source, (size_t)span.first));
        PrologSymbol clause = {
            .name = str_printf("clause %zu", i + 1), .detail = str_from(sv_sub(line, 0, 80)),
            .kind = SYMBOL_FUNCTION, .parent = parent,
            .range = line_range(source, span.first, span.last), .selection = line_range(source, span.first, span.first),
        };
        if (line.len > 80) str_append_cstr(&clause.detail, "…");
        array_push(out, clause);
    }
}

PrologSymbols prolog_lsp_symbols(const PrologDeclarations *file, const PrologSource *source) {
    Entries order = declaration_order(file);
    PrologSymbols symbols = ARRAY_INIT;
    for (size_t i = 0; i < order.len; ++i) {
        const Entry entry = order.items[i];
        if (entry.directive) directive_symbol(&symbols, file, source, &file->directives.items[entry.index]);
        else predicate_symbols(&symbols, file, source, &file->predicates.items[entry.index]);
    }
    array_free(&order);
    return symbols;
}

void prolog_lsp_symbols_free(PrologSymbols *symbols) {
    for (size_t i = 0; i < symbols->len; ++i) {
        str_free(&symbols->items[i].name);
        str_free(&symbols->items[i].detail);
    }
    array_free(symbols);
}
