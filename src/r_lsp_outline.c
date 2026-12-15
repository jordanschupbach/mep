#include "r_lsp_outline.h"

#include "base/sort.h"

#include <ctype.h>

enum { SYMBOL_NAMESPACE = 3, SYMBOL_CLASS = 5, SYMBOL_METHOD = 6, SYMBOL_FUNCTION = 12, SYMBOL_VARIABLE = 13 };

typedef struct {
    int level;
    StrView title;
    RLexRange range;
} Section;

typedef struct {
    ROutlineSymbol symbol;
    int section_level, id, parent_id;
} PendingSymbol;

typedef ARRAY(PendingSymbol) PendingSymbols;

static const RAstNode *node_at(const RAst *ast, int index) {
    static const RAstNode empty = {0};
    return index >= 0 && (size_t)index < ast->nodes.len ? &ast->nodes.items[index] : &empty;
}

static StrView trim(StrView text) {
    size_t start = 0;
    while (start < text.len && isspace((unsigned char)text.ptr[start])) ++start;
    while (text.len > start && isspace((unsigned char)text.ptr[text.len - 1])) --text.len;
    return sv_tail(text, start);
}

static bool section_comment(const RLexComment *comment, Section *section) {
    if (comment->roxygen) return false;
    StrView text = str_view(&comment->text);
    size_t level = 0;
    while (level < text.len && text.ptr[level] == '#') ++level;
    StrView body = trim(sv_tail(text, level));
    size_t end = body.len;
    while (end && (body.ptr[end - 1] == '-' || body.ptr[end - 1] == '=' || body.ptr[end - 1] == '#')) --end;
    if (body.len - end < 4) return false;
    StrView title = trim(sv_sub(body, 0, end));
    if (!title.len) return false;
    *section = (Section){(int)level, title, comment->range};
    return true;
}

static bool assignment(const RAstNode *node, bool nested) {
    StrView op = str_view(&node->text);
    return node->kind == R_AST_BINARY && node->kids.len == 2 &&
           (sv_eq_cstr(op, "<-") || sv_eq_cstr(op, "=") || sv_eq_cstr(op, ":=") ||
            (!nested && sv_eq_cstr(op, "<<-")));
}

static Str first_line_detail(const StrView *lines, size_t count, RLexRange range) {
    if (range.line < 0 || (size_t)range.line >= count) return (Str){0};
    StrView line = lines[range.line];
    size_t from = (size_t)range.col < line.len ? (size_t)range.col : line.len;
    size_t to = range.end_line == range.line && (size_t)range.end_col < line.len ? (size_t)range.end_col : line.len;
    StrView text = trim(sv_sub(line, from, to - from));
    if (text.len <= 40) return str_from(text);
    Str short_text = str_from(sv_sub(text, 0, 37));
    str_append(&short_text, SV_LIT("..."));
    return short_text;
}

static Str formals_detail(const RAstNode *fn) {
    Str detail = str_from(SV_LIT("("));
    for (size_t i = 0; i < fn->args.len; ++i) {
        if (i) str_append(&detail, SV_LIT(", "));
        str_append(&detail, str_view(&fn->args.items[i].name));
    }
    str_push(&detail, ')');
    return detail;
}

typedef struct {
    const RAst *ast;
    const StrView *lines;
    size_t count;
    PendingSymbols pending;
} Outline;

static void collect_symbol(Outline *outline, int index, int parent);

static void collect_nested(Outline *outline, int index, int parent) {
    if (index < 0) return;
    const RAstNode *node = node_at(outline->ast, index);
    if (assignment(node, true) &&
        node_at(outline->ast, node->kids.items[0])->kind == R_AST_IDENT &&
        node_at(outline->ast, node->kids.items[1])->kind == R_AST_FUNCTION) {
        collect_symbol(outline, index, parent);
        return;
    }
    for (size_t i = 0; i < node->kids.len; ++i) collect_nested(outline, node->kids.items[i], parent);
    for (size_t i = 0; i < node->args.len; ++i) collect_nested(outline, node->args.items[i].value, parent);
}

static StrView s4_name(const RAst *ast, const RAstNode *call, size_t arg) {
    if (call->args.len <= arg) return (StrView){0};
    const RAstNode *node = node_at(ast, call->args.items[arg].value);
    return node->kind == R_AST_STR ? str_view(&node->text) : (StrView){0};
}

static void collect_s4(Outline *outline, const RAstNode *call, int parent) {
    const RAstNode *callee = node_at(outline->ast, call->kids.items[0]);
    if (callee->kind != R_AST_IDENT) return;
    StrView name = str_view(&callee->text);
    StrView declared = s4_name(outline->ast, call, 0);
    StrView signature = {0};
    const char *detail;
    int kind;
    if (sv_eq_cstr(name, "setClass")) {
        detail = "S4 class";
        kind = SYMBOL_CLASS;
    } else if (sv_eq_cstr(name, "setGeneric")) {
        detail = "S4 generic";
        kind = SYMBOL_FUNCTION;
    } else if (sv_eq_cstr(name, "setMethod")) {
        detail = "S4 method";
        kind = SYMBOL_METHOD;
        signature = s4_name(outline->ast, call, 1);
    } else if (sv_eq_cstr(name, "setValidity")) {
        detail = "S4 validity";
        kind = SYMBOL_METHOD;
    } else {
        return;
    }
    if (!declared.len && !signature.len) return;
    PendingSymbol item = {.symbol = {str_from(declared), str_from_cstr(detail), call->range, callee->range, kind, parent}};
    if (signature.len) {
        str_push(&item.symbol.name, ',');
        str_append(&item.symbol.name, signature);
    }
    array_push(&outline->pending, item);
}

static void collect_symbol(Outline *outline, int index, int parent) {
    const RAstNode *node = node_at(outline->ast, index);
    if (!assignment(node, false)) {
        if (node->kind == R_AST_CALL && node->kids.len) collect_s4(outline, node, parent);
        return;
    }
    const RAstNode *target = node_at(outline->ast, node->kids.items[0]);
    const RAstNode *value = node_at(outline->ast, node->kids.items[1]);
    if (target->kind != R_AST_IDENT) return;
    PendingSymbol item = {
        .symbol = {.name = str_from(str_view(&target->text)), .range = node->range, .selection = target->range,
                   .kind = SYMBOL_VARIABLE, .parent = parent},
    };
    if (value->kind == R_AST_FUNCTION) {
        item.symbol.kind = SYMBOL_FUNCTION;
        item.symbol.detail = formals_detail(value);
        int self = (int)outline->pending.len;
        array_push(&outline->pending, item);
        for (size_t i = 0; i < value->kids.len; ++i) collect_nested(outline, value->kids.items[i], self);
        return;
    }
    if (value->kind == R_AST_CALL && value->kids.len) {
        const RAstNode *callee = node_at(outline->ast, value->kids.items[0]);
        StrView name = str_view(&callee->text);
        if (callee->kind == R_AST_IDENT &&
            (sv_eq_cstr(name, "R6Class") || sv_eq_cstr(name, "setRefClass") || sv_eq_cstr(name, "setClass"))) {
            item.symbol.kind = SYMBOL_CLASS;
            item.symbol.detail = str_from(name);
            str_append(&item.symbol.detail, SV_LIT("()"));
        }
    }
    if (item.symbol.kind == SYMBOL_VARIABLE) {
        item.symbol.detail = first_line_detail(outline->lines, outline->count, value->range);
    }
    array_push(&outline->pending, item);
}

static int symbol_order(const void *left, const void *right, void *context) {
    (void)context;
    const PendingSymbol *a = left, *b = right;
    if (a->symbol.range.line != b->symbol.range.line) return a->symbol.range.line < b->symbol.range.line ? -1 : 1;
    return (a->symbol.range.col > b->symbol.range.col) - (a->symbol.range.col < b->symbol.range.col);
}

ROutlineSymbols r_lsp_symbols(const RAst *ast, const StrView *lines, size_t count) {
    Outline outline = {.ast = ast, .lines = lines, .count = count};
    PendingSymbols *pending = &outline.pending;
    for (size_t i = 0; i < ast->comments.len; ++i) {
        Section header;
        if (!section_comment(&ast->comments.items[i], &header)) continue;
        PendingSymbol item = {
            .symbol = {str_from(header.title), str_from(SV_LIT("section")), header.range, header.range,
                       SYMBOL_NAMESPACE, -1},
            .section_level = header.level,
        };
        array_push(pending, item);
    }
    for (size_t i = 0; i < ast->roots.len; ++i) collect_symbol(&outline, ast->roots.items[i], -1);
    for (size_t i = 0; i < pending->len; ++i) {
        pending->items[i].id = (int)i;
        pending->items[i].parent_id = pending->items[i].symbol.parent;
    }
    sort_stable(pending->items, pending->len, sizeof(*pending->items), symbol_order, NULL);

    RAstIndices positions = {0}, open = {0};
    array_resize(&positions, pending->len);
    for (size_t i = 0; i < pending->len; ++i) positions.items[pending->items[i].id] = (int)i;
    int last_line = count ? (int)(count - 1) : 0;
    int last_col = count ? (int)lines[count - 1].len : 0;
    for (size_t i = 0; i < pending->len; ++i) {
        PendingSymbol *item = &pending->items[i];
        if (item->section_level > 0) {
            while (open.len) {
                PendingSymbol *section = &pending->items[open.items[open.len - 1]];
                if (section->section_level < item->section_level) break;
                section->symbol.range.end_line = item->symbol.range.line - 1;
                --open.len;
            }
            item->symbol.parent = open.len ? open.items[open.len - 1] : -1;
            item->symbol.range.end_line = last_line;
            item->symbol.range.end_col = last_col;
            array_push(&open, (int)i);
        } else if (item->parent_id >= 0) {
            item->symbol.parent = positions.items[item->parent_id];
        } else {
            item->symbol.parent = open.len ? open.items[open.len - 1] : -1;
        }
    }

    ROutlineSymbols result = {0};
    array_reserve(&result, pending->len);
    for (size_t i = 0; i < pending->len; ++i) array_push(&result, pending->items[i].symbol);
    array_free(&positions);
    array_free(&open);
    array_free(pending);
    return result;
}

void r_lsp_symbols_free(ROutlineSymbols *symbols) {
    for (size_t i = 0; i < symbols->len; ++i) {
        str_free(&symbols->items[i].name);
        str_free(&symbols->items[i].detail);
    }
    array_free(symbols);
}

static void add_fold(ROutlineFolds *folds, int start, int end, const char *kind) {
    if (end <= start) return;
    for (size_t i = 0; i < folds->len; ++i) {
        const ROutlineFold *fold = &folds->items[i];
        if (fold->start_line == start && fold->end_line == end) return;
    }
    ROutlineFold fold = {start, end, kind};
    array_push(folds, fold);
}

static void collect_folds(ROutlineFolds *folds, const RAst *ast, int index) {
    if (index < 0) return;
    const RAstNode *node = node_at(ast, index);
    switch (node->kind) {
    case R_AST_BLOCK:
    case R_AST_CALL:
    case R_AST_FUNCTION:
    case R_AST_IF:
    case R_AST_FOR:
    case R_AST_WHILE:
    case R_AST_INDEX:
        add_fold(folds, node->range.line, node->range.end_line - 1, "");
        break;
    default: break;
    }
    for (size_t i = 0; i < node->kids.len; ++i) collect_folds(folds, ast, node->kids.items[i]);
    for (size_t i = 0; i < node->args.len; ++i) collect_folds(folds, ast, node->args.items[i].value);
}

static int fold_order(const void *left, const void *right, void *context) {
    (void)context;
    const ROutlineFold *a = left, *b = right;
    if (a->start_line != b->start_line) return a->start_line < b->start_line ? -1 : 1;
    return (a->end_line < b->end_line) - (a->end_line > b->end_line);
}

ROutlineFolds r_lsp_folds(const RAst *ast, const StrView *lines, size_t count) {
    ROutlineFolds result = {0};
    for (size_t i = 0; i < ast->roots.len; ++i) collect_folds(&result, ast, ast->roots.items[i]);
    ARRAY(Section) sections = {0};
    int start = -1, end = -1;
    for (size_t i = 0; i < ast->comments.len; ++i) {
        const RLexComment *comment = &ast->comments.items[i];
        Section header;
        if (section_comment(comment, &header)) {
            array_push(&sections, header);
            continue;
        }
        int line = comment->range.line;
        if (line < 0 || (size_t)line >= count ||
            trim(sv_sub(lines[line], 0, (size_t)comment->range.col)).len) continue;
        if (start >= 0 && line == end + 1) {
            end = line;
            continue;
        }
        add_fold(&result, start, end, "comment");
        start = end = line;
    }
    add_fold(&result, start, end, "comment");

    for (size_t i = 0; i < sections.len; ++i) {
        int finish = count ? (int)(count - 1) : 0;
        for (size_t j = i + 1; j < sections.len; ++j) {
            if (sections.items[j].level > sections.items[i].level) continue;
            finish = sections.items[j].range.line - 1;
            break;
        }
        add_fold(&result, sections.items[i].range.line, finish, "");
    }
    array_free(&sections);
    sort_stable(result.items, result.len, sizeof(*result.items), fold_order, NULL);
    return result;
}

void r_lsp_folds_free(ROutlineFolds *folds) {
    array_free(folds);
}
