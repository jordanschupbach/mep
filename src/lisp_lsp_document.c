#include "lisp_lsp_document.h"

#include "base/map.h"
#include "lisp_format.h"
#include "lisp_lsp_features.h"
#include "lisp_reader.h"

static const LispReaderNode *node_at(const LispReaderTree *tree, int index) {
    static const LispReaderNode empty;
    return index >= 0 && (size_t)index < tree->nodes.len ? &tree->nodes.items[index] : &empty;
}

static int child(const LispReaderNode *node, size_t index) {
    return index < node->kids.len ? node->kids.items[index] : -1;
}

static LispAnalysisNode feature_node_at(const void *tree, int index) {
    const LispReaderNode *node = node_at(tree, index);
    return (LispAnalysisNode){node->kind, str_view(&node->name), node->kids.items, node->kids.len, node->dotted};
}

typedef struct Outline {
    const StrView *lines;
    size_t count;
    const LispReaderTree *tree;
    LispDocumentSymbols symbols;
} Outline;

Str lisp_lsp_source_text(const StrView *lines, size_t count, LispReaderRange range) {
    Str text = {0};
    if (range.line < 0 || (size_t)range.line >= count) return text;
    for (int line = range.line; line <= range.end_line && (size_t)line < count; ++line) {
        StrView part = lines[line];
        if (line == range.end_line) part = sv_sub(part, 0, (size_t)range.end_col);
        if (line == range.line) part = sv_tail(part, (size_t)range.col);
        else {
            str_push(&text, ' ');
            while (part.len && (part.ptr[0] == ' ' || part.ptr[0] == '\t')) part = sv_tail(part, 1);
        }
        str_append(&text, part);
    }
    return text;
}

static Str node_text(const Outline *outline, int index) {
    const LispReaderNode *node = node_at(outline->tree, index);
    if (node->kind == LISP_READER_SYMBOL) return str_from(str_view(&node->text));
    return lisp_lsp_source_text(outline->lines, outline->count, node->range);
}

static void append_node_text(Str *text, const Outline *outline, int index) {
    Str part = node_text(outline, index);
    str_append(text, str_view(&part));
    str_free(&part);
}

static void add_symbol(Outline *outline, int name, Str detail, LispDocumentSymbolKind kind,
                       LispReaderRange range, int parent) {
    LispDocumentSymbol symbol = {
        node_text(outline, name), detail, kind, range, node_at(outline->tree, name)->range, parent,
    };
    array_push(&outline->symbols, symbol);
}

static Str lower(StrView name) {
    Str result = str_from(name);
    str_ascii_lower(&result);
    return result;
}

static bool is_one_of(StrView name, const char *const *options, size_t count) {
    for (size_t i = 0; i < count; ++i)
        if (sv_eq_cstr(name, options[i])) return true;
    return false;
}

static Str method_detail(const Outline *outline, const LispReaderNode *form) {
    Str detail = {0};
    size_t i = 2;
    for (; i < form->kids.len && node_at(outline->tree, child(form, i))->kind != LISP_READER_LIST; ++i) {
        append_node_text(&detail, outline, child(form, i));
        str_push(&detail, ' ');
    }
    if (i >= form->kids.len) return detail;

    const LispReaderNode *params = node_at(outline->tree, child(form, i));
    Str specs = {0};
    for (size_t j = 0; j < params->kids.len; ++j) {
        const LispReaderNode *param = node_at(outline->tree, child(params, j));
        StrView name = str_view(&param->name);
        if (param->kind == LISP_READER_SYMBOL && name.len && name.ptr[0] == '&') break;
        if (specs.len) str_push(&specs, ' ');
        if (param->kind == LISP_READER_LIST && param->kids.len >= 2)
            append_node_text(&specs, outline, child(param, 1));
        else
            str_push(&specs, 't');
    }
    str_push(&detail, '(');
    str_append(&detail, str_view(&specs));
    str_push(&detail, ')');
    str_free(&specs);
    return detail;
}

static void add_slots(Outline *outline, const LispReaderNode *list, size_t start, int parent) {
    for (size_t i = start; i < list->kids.len; ++i) {
        int index = child(list, i);
        const LispReaderNode *slot = node_at(outline->tree, index);
        int name = slot->kind == LISP_READER_LIST && slot->kids.len ? child(slot, 0) : index;
        if (node_at(outline->tree, name)->kind == LISP_READER_SYMBOL)
            add_symbol(outline, name, str_from_cstr("slot"), LISP_DOCUMENT_FIELD, slot->range, parent);
    }
}

static void outline_form(Outline *outline, int index) {
    const LispReaderNode *form = node_at(outline->tree, index);
    if (form->kind == LISP_READER_FEATURE) {
        if (form->kids.len >= 2 &&
            lisp_lsp_feature_state(outline->tree, feature_node_at, child(form, 0),
                                   sv_eq_cstr(str_view(&form->text), "#-")) != LISP_FEATURE_DEAD)
            outline_form(outline, child(form, 1));
        return;
    }
    if (form->kind != LISP_READER_LIST || !form->kids.len) return;
    const LispReaderNode *head = node_at(outline->tree, child(form, 0));
    StrView pkg = str_view(&head->package);
    if (head->kind != LISP_READER_SYMBOL ||
        (pkg.len && !sv_eq_cstr(pkg, "CL") && !sv_eq_cstr(pkg, "COMMON-LISP"))) return;

    StrView op = str_view(&head->name);
    static const char *const wrappers[] = {
        "EVAL-WHEN", "LET", "LET*", "FLET", "LABELS", "MACROLET", "SYMBOL-MACROLET",
    };
    size_t body = 0;
    if (sv_eq_cstr(op, "PROGN") || sv_eq_cstr(op, "LOCALLY")) body = 1;
    else if (is_one_of(op, wrappers, sizeof(wrappers) / sizeof(*wrappers))) body = 2;
    if (body) {
        for (size_t i = body; i < form->kids.len; ++i) outline_form(outline, child(form, i));
        return;
    }
    int name = child(form, 1);
    if (name < 0) return;
    const LispReaderNode *label = node_at(outline->tree, name);

    static const char *const functions[] = {
        "DEFUN", "DEFMACRO", "DEFGENERIC", "DEFINE-COMPILER-MACRO",
        "DEFSETF", "DEFINE-MODIFY-MACRO", "DEFINE-SETF-EXPANDER",
    };
    if (is_one_of(op, functions, sizeof(functions) / sizeof(*functions))) {
        Str detail = {0};
        if (!sv_eq_cstr(op, "DEFUN")) detail = lower(op);
        int params = child(form, 2);
        if (node_at(outline->tree, params)->kind == LISP_READER_LIST) {
            Str text = node_text(outline, params);
            if (text.len && detail.len) str_push(&detail, ' ');
            str_append(&detail, str_view(&text));
            str_free(&text);
        }
        LispDocumentSymbolKind kind = sv_eq_cstr(op, "DEFGENERIC") ? LISP_DOCUMENT_INTERFACE : LISP_DOCUMENT_FUNCTION;
        add_symbol(outline, name, detail, kind, form->range, -1);
    } else if (sv_eq_cstr(op, "DEFMETHOD")) {
        add_symbol(outline, name, method_detail(outline, form), LISP_DOCUMENT_METHOD, form->range, -1);
    } else if (sv_eq_cstr(op, "DEFVAR") || sv_eq_cstr(op, "DEFPARAMETER") || sv_eq_cstr(op, "DEFINE-SYMBOL-MACRO")) {
        add_symbol(outline, name, lower(op), LISP_DOCUMENT_VARIABLE, form->range, -1);
    } else if (sv_eq_cstr(op, "DEFCONSTANT")) {
        add_symbol(outline, name, lower(op), LISP_DOCUMENT_CONSTANT, form->range, -1);
    } else if (sv_eq_cstr(op, "DEFTYPE")) {
        add_symbol(outline, name, lower(op), LISP_DOCUMENT_TYPE_PARAMETER, form->range, -1);
    } else if (sv_eq_cstr(op, "DEFPACKAGE") || sv_eq_cstr(op, "IN-PACKAGE")) {
        add_symbol(outline, name, lower(op), LISP_DOCUMENT_PACKAGE, form->range, -1);
    } else if (sv_eq_cstr(op, "DEFCLASS") || sv_eq_cstr(op, "DEFINE-CONDITION")) {
        bool condition = sv_eq_cstr(op, "DEFINE-CONDITION");
        Str detail = condition ? str_from_cstr("condition ") : (Str){0};
        int supers = child(form, 2);
        if (condition || supers >= 0) append_node_text(&detail, outline, supers);
        int parent = (int)outline->symbols.len;
        add_symbol(outline, name, detail, LISP_DOCUMENT_CLASS, form->range, -1);
        const LispReaderNode *slots = node_at(outline->tree, child(form, 3));
        if (slots->kind == LISP_READER_LIST) add_slots(outline, slots, 0, parent);
    } else if (sv_eq_cstr(op, "DEFSTRUCT")) {
        int structure = label->kind == LISP_READER_LIST && label->kids.len ? child(label, 0) : name;
        if (node_at(outline->tree, structure)->kind != LISP_READER_SYMBOL) return;
        int parent = (int)outline->symbols.len;
        add_symbol(outline, structure, lower(op), LISP_DOCUMENT_STRUCT, form->range, -1);
        add_slots(outline, form, 2, parent);
    }
}

static bool heading_space(char ch) { return ch == ' ' || ch == '\t'; }

static Str section_title(StrView comment, bool *rule) {
    size_t semis = 0;
    while (semis < comment.len && comment.ptr[semis] == ';') ++semis;
    if (semis < 3) return (Str){0};

    Str collapsed = {0};
    size_t run = 0;
    *rule = false;
    for (size_t i = semis; i < comment.len; ++i) {
        char ch = comment.ptr[i];
        if (ch == '-' || ch == '=' || ch == '*' || ch == '_' || ch == '~') {
            if (++run >= 3) *rule = true;
            continue;
        }
        if (run && run < 3) str_append(&collapsed, sv_sub(SV_LIT("--"), 0, run));
        run = 0;
        str_push(&collapsed, ch);
    }
    StrView title = str_view(&collapsed);
    while (title.len && heading_space(title.ptr[0])) title = sv_tail(title, 1);
    while (title.len && heading_space(title.ptr[title.len - 1])) --title.len;
    Str result = {0};
    if ((semis > 3 || *rule) && sv_find(title, SV_LIT("-*-"), 0) == SV_NPOS)
        result = str_from(sv_sub(title, 0, 80));
    str_free(&collapsed);
    return result;
}

static LispDocumentSymbols collect_sections(const LispReaderTree *tree, size_t line_count) {
    LispDocumentSymbols sections = {0};
    int last_line = -10;
    for (size_t i = 0; i < tree->comments.len; ++i) {
        const LispReaderComment *comment = &tree->comments.items[i];
        if (comment->block || comment->range.col != 0) continue;
        bool rule = false;
        Str title = section_title(str_view(&comment->text), &rule);
        if (!title.len || (sections.len && comment->range.line == last_line + 1 && !rule)) {
            if (title.len) last_line = comment->range.line;
            str_free(&title);
            continue;
        }

        last_line = comment->range.line;
        LispDocumentSymbol section = {
            title, str_from_cstr("section"), LISP_DOCUMENT_NAMESPACE, comment->range, comment->range, -1,
        };
        array_push(&sections, section);
    }
    for (size_t i = 0; i < sections.len; ++i) {
        int end = i + 1 < sections.len ? sections.items[i + 1].range.line - 1 : (int)line_count - 1;
        LispReaderRange *range = &sections.items[i].range;
        if (end > range->end_line) range->end_line = end;
        range->end_col = 0;
    }
    return sections;
}

static bool starts_before(LispReaderRange a, LispReaderRange b) {
    return a.line < b.line || (a.line == b.line && a.col < b.col);
}

LispDocumentSymbols lisp_lsp_document_symbols(const StrView *lines, size_t count) {
    LispReaderTree tree = lisp_reader_read(lines, count);
    Outline outline = {.lines = lines, .count = count, .tree = &tree};
    for (size_t i = 0; i < tree.top.len; ++i) outline_form(&outline, tree.top.items[i]);
    LispDocumentSymbols sections = collect_sections(&tree, count);
    LispDocumentSymbols merged = {0};
    array_reserve(&merged, outline.symbols.len + sections.len);

    // Maps an outline parent to its position after headings have been inserted.
    LispReaderIndices positions = {0};
    array_reserve(&positions, outline.symbols.len);
    size_t section = 0;
    int current = -1;
    for (size_t i = 0; i < outline.symbols.len; ++i) {
        LispDocumentSymbol symbol = outline.symbols.items[i];
        if (symbol.parent < 0) {
            while (section < sections.len && starts_before(sections.items[section].selection, symbol.range)) {
                current = (int)merged.len;
                array_push(&merged, sections.items[section++]);
            }
            symbol.parent = current;
        } else {
            symbol.parent = positions.items[symbol.parent];
        }
        array_push(&positions, (int)merged.len);
        array_push(&merged, symbol);
    }
    while (section < sections.len) array_push(&merged, sections.items[section++]);

    array_free(&positions);
    array_free(&sections);
    array_free(&outline.symbols);
    lisp_reader_tree_free(&tree);
    return merged;
}

void lisp_lsp_document_symbols_free(LispDocumentSymbols *symbols) {
    for (size_t i = 0; i < symbols->len; ++i) {
        str_free(&symbols->items[i].name);
        str_free(&symbols->items[i].detail);
    }
    array_free(symbols);
}

static int compare_folds(const void *a, const void *b) {
    const LispDocumentFold *left = a, *right = b;
    if (left->start_line != right->start_line) return left->start_line < right->start_line ? -1 : 1;
    return (left->end_line < right->end_line) - (left->end_line > right->end_line);
}

static void add_fold(LispDocumentFolds *folds, IntMap *starts, LispDocumentFold fold) {
    if (fold.end_line <= fold.start_line) return;
    bool added;
    intmap_put(starts, (uint64_t)fold.start_line, &added);
    if (added) array_push(folds, fold);
}

static bool whole_line_comment(const StrView *lines, size_t count, LispReaderRange range) {
    if (range.line < 0 || (size_t)range.line >= count || range.col < 0) return false;
    StrView line = lines[range.line];
    size_t first = 0;
    while (first < line.len && heading_space(line.ptr[first])) ++first;
    return first < line.len && first == (size_t)range.col;
}

LispDocumentFolds lisp_lsp_document_folds(const StrView *lines, size_t count) {
    LispReaderTree tree = lisp_reader_read(lines, count);
    LispDocumentFolds forms = {0}, folds = {0};
    for (size_t i = 0; i < tree.nodes.len; ++i) {
        const LispReaderNode *node = &tree.nodes.items[i];
        if ((node->kind == LISP_READER_LIST || node->kind == LISP_READER_VECTOR) &&
            node->range.end_line > node->range.line) {
            LispDocumentFold fold = {node->range.line, node->range.end_line, false};
            array_push(&forms, fold);
        }
    }
    // Largest form wins when several start on one line.
    if (forms.len > 1) qsort(forms.items, forms.len, sizeof(*forms.items), compare_folds);
    IntMap starts;
    intmap_init(&starts, 1);
    for (size_t i = 0; i < forms.len; ++i) add_fold(&folds, &starts, forms.items[i]);
    array_free(&forms);

    LispDocumentFold run = {-1, -1, true};
    for (size_t i = 0; i < tree.comments.len; ++i) {
        const LispReaderComment *comment = &tree.comments.items[i];
        LispReaderRange range = comment->range;
        if (comment->block) {
            add_fold(&folds, &starts, (LispDocumentFold){range.line, range.end_line, true});
        } else if (whole_line_comment(lines, count, range)) {
            if (run.start_line >= 0 && range.line == run.end_line + 1) {
                run.end_line = range.line;
            } else {
                add_fold(&folds, &starts, run);
                run.start_line = run.end_line = range.line;
            }
        }
    }
    add_fold(&folds, &starts, run);
    intmap_free(&starts);
    lisp_reader_tree_free(&tree);
    if (folds.len > 1) qsort(folds.items, folds.len, sizeof(*folds.items), compare_folds);
    return folds;
}

LispDocumentEdit lisp_lsp_document_format(const StrView *lines, size_t count) {
    Str source = {0};
    for (size_t i = 0; i < count; ++i) {
        str_append(&source, lines[i]);
        str_push(&source, '\n');
    }
    LispFormatResult formatted = lisp_format(str_view(&source), NULL, 0);
    LispDocumentEdit edit = {0};
    if (formatted.ok && !sv_eq(str_view(&source), str_view(&formatted.text))) {
        ARRAY(StrView) result = {0};
        StrView remaining = str_view(&formatted.text), line;
        while (remaining.len && sv_split_next(&remaining, '\n', &line)) array_push(&result, line);

        size_t head = 0;
        while (head < count && head < result.len && sv_eq(lines[head], result.items[head])) ++head;
        size_t tail = 0;
        while (tail < count - head && tail < result.len - head &&
               sv_eq(lines[count - 1 - tail], result.items[result.len - 1 - tail])) ++tail;
        edit.changed = true;
        edit.range = (LispReaderRange){(int)head, 0, (int)(count - tail), 0};
        for (size_t i = head; i < result.len - tail; ++i) {
            str_append(&edit.text, result.items[i]);
            str_push(&edit.text, '\n');
        }
        array_free(&result);
    }
    lisp_format_free(&formatted);
    str_free(&source);
    return edit;
}
