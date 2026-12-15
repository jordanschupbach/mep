#include "cobol_lsp_report.h"

#include <ctype.h>

#include "base/mem.h"
#include "base/sort.h"

CobolLspReports cobol_lsp_diagnostics(const CobolLspSourceDocument *doc) {
    CobolLspReports out = {0};
    const CobolLspParsedUnit *unit = &doc->own.parsed;
    Str dirs = STR_INIT;
    const char *context = " not found (searched the file's directory, $COBCPY and includeDirs: ";
    for (size_t i = 0; i < unit->copies.len; i++) {
        if (doc->resolved.items[i].len) continue;
        if (!out.len) dirs = strlist_join(&doc->dirs, SV_LIT(":"));
        const CobolLspUnitCopy *copy = &unit->copies.items[i];
        CobolLspReport report = {
            .range = {copy->line, copy->col, copy->line, copy->end_col},
            .severity = COBOL_LSP_WARNING,
            .code = SV_LIT("copy-not-found"),
            .message = str_from_cstr("copybook '"),
        };
        str_append(&report.message, copy->name);
        str_push(&report.message, '\'');
        str_append_cstr(&report.message, context);
        str_append(&report.message, str_view(&dirs));
        str_push(&report.message, ')');
        array_push(&out, report);
    }
    str_free(&dirs);
    return out;
}

Str cobol_lsp_format_diagnostic(StrView path, CobolLspSpan range, CobolLspDiagnosticLevel severity,
                                StrView message, StrView code) {
    const char *label = "hint";
    if (severity == COBOL_LSP_ERROR) label = "error";
    else if (severity == COBOL_LSP_WARNING) label = "warning";
    else if (severity == COBOL_LSP_INFORMATION) label = "info";
    Str out = str_from(path);
    str_appendf(&out, ":%d:%d: %s: ", range.line + 1, range.col + 1, label);
    str_append(&out, message);
    str_append_cstr(&out, " [");
    str_append(&out, code);
    str_push(&out, ']');
    return out;
}

bool cobol_lsp_diagnostic_fails(CobolLspDiagnosticLevel severity) {
    return severity == COBOL_LSP_ERROR || severity == COBOL_LSP_WARNING;
}

void cobol_lsp_reports_free(CobolLspReports *reports) {
    for (size_t i = 0; i < reports->len; i++) str_free(&reports->items[i].message);
    array_free(reports);
}

// Parents precede children in the parsed unit. Propagate the raw maximum
// before applying paragraph and section boundaries to the reported range.
static int *end_lines(const CobolLspParsedUnit *unit) {
    int *end = xcalloc(unit->items.len, sizeof(*end));
    for (size_t i = 0; i < unit->items.len; i++) end[i] = unit->items.items[i].end_line;
    for (size_t i = unit->items.len; i-- > 0;) {
        const int parent = unit->items.items[i].parent;
        if (parent >= 0 && end[i] > end[parent]) end[parent] = end[i];
    }
    for (size_t i = 0; i < unit->items.len; i++) {
        const CobolLspUnitItem *item = &unit->items.items[i];
        if (item->level == 0 || item->level == -1) end[i] = item->end_line;
        if (end[i] < item->line) end[i] = item->line;
    }
    return end;
}

static CobolLspOutlineKind outline_kind(const CobolLspUnitItem *item) {
    switch (item->level) {
        case 1: return item->children.len ? COBOL_LSP_OUTLINE_STRUCT : COBOL_LSP_OUTLINE_VARIABLE;
        case 78:
        case 88: return COBOL_LSP_OUTLINE_CONSTANT;
        case 0: return COBOL_LSP_OUTLINE_FUNCTION;
        case -1: return COBOL_LSP_OUTLINE_MODULE;
        case -2: return COBOL_LSP_OUTLINE_FILE;
        default: return COBOL_LSP_OUTLINE_FIELD;
    }
}

CobolLspOutline cobol_lsp_symbols(const CobolLspSourceDocument *doc) {
    CobolLspOutline out = {0};
    const CobolLspSourceUnit *source = &doc->own;
    const CobolLspParsedUnit *unit = &source->parsed;
    int *end = end_lines(unit);
    int *index = xcalloc(unit->items.len, sizeof(*index));
    for (size_t i = 0; i < unit->items.len; i++) {
        const CobolLspUnitItem *item = &unit->items.items[i];
        index[i] = -1;
        if (!item->key.len) continue;
        const int last = end[i] < (int)source->lines.len ? end[i] : (int)source->lines.len - 1;
        CobolLspOutlineItem symbol = {
            .name = item->name,
            .kind = outline_kind(item),
            .selection = {item->line, item->col, item->line, item->end_col},
            .range = {item->line, 0, last, (int)source->lines.items[last].len},
            .parent = item->parent >= 0 ? index[item->parent] : -1,
        };
        if (item->level > 0) {
            str_appendf(&symbol.detail, "%d", item->level);
            if (item->clauses.len) {
                str_push(&symbol.detail, ' ');
                str_append(&symbol.detail, str_view(&item->clauses));
            }
        }
        index[i] = (int)out.len;
        array_push(&out, symbol);
    }
    free(index);
    free(end);
    return out;
}

void cobol_lsp_outline_free(CobolLspOutline *outline) {
    for (size_t i = 0; i < outline->len; i++) str_free(&outline->items[i].detail);
    array_free(outline);
}

static bool blank_line(const Str *line) {
    for (size_t i = 0; i < line->len; i++) {
        if (!isspace((unsigned char)line->ptr[i])) return false;
    }
    return true;
}

static int compare_folds(const void *a, const void *b, void *context) {
    (void)context;
    const CobolLspFoldRange *first = a, *second = b;
    if (first->start_line != second->start_line) return first->start_line < second->start_line ? -1 : 1;
    if (first->end_line != second->end_line) return first->end_line > second->end_line ? -1 : 1;
    return 0;
}

CobolLspFoldRanges cobol_lsp_folds(const CobolLspSourceDocument *doc) {
    CobolLspFoldRanges out = {0};
    const CobolLspSourceUnit *source = &doc->own;
    const CobolLspParsedUnit *unit = &source->parsed;
    for (size_t i = 0; i < unit->divisions.len; i++) {
        const int start = unit->divisions.items[i];
        int end = i + 1 < unit->divisions.len ? unit->divisions.items[i + 1] - 1 : unit->last_code_line;
        while (end > start && blank_line(&source->lines.items[end])) end--;
        if (end > start) array_push(&out, ((CobolLspFoldRange){start, end, false}));
    }
    int *end = end_lines(unit);
    for (size_t i = 0; i < unit->items.len; i++) {
        const CobolLspUnitItem *item = &unit->items.items[i];
        if (item->level <= 1 && end[i] > item->line) {
            array_push(&out, ((CobolLspFoldRange){item->line, end[i], false}));
        }
    }
    free(end);
    for (size_t i = 0; i < unit->doc_blocks.len; i++) {
        const CobolLspDocSpan block = unit->doc_blocks.items[i];
        if (block.last > block.first) array_push(&out, ((CobolLspFoldRange){block.first, block.last, true}));
    }
    sort_like_std(out.items, out.len, sizeof(*out.items), compare_folds, NULL);
    return out;
}
