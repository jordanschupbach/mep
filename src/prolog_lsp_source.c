#include "prolog_lsp_source.h"

#include <ctype.h>
#include <stdlib.h>

#include "base/mem.h"
#include "prolog_lsp_text.h"

const TSLanguage *tree_sitter_prolog(void);

TSTree *prolog_lsp_parse(StrView text) {
    TSParser *parser = ts_parser_new();
    ts_parser_set_language(parser, tree_sitter_prolog());
    TSTree *tree = ts_parser_parse_string(parser, NULL, text.ptr ? text.ptr : "", (uint32_t)text.len);
    ts_parser_delete(parser);
    return tree;
}

void prolog_lsp_source_init(PrologSource *source, const StrView *lines, size_t count) {
    *source = (PrologSource){0};
    source->line_count = count ? count : 1;
    source->line_starts = xcalloc(source->line_count, sizeof(*source->line_starts));
    for (size_t i = 0; i < count; ++i) {
        if (i) str_push(&source->text, '\n');
        source->line_starts[i] = source->text.len;
        str_append(&source->text, lines[i]);
    }
    source->tree = prolog_lsp_parse(str_view(&source->text));
}

void prolog_lsp_source_free(PrologSource *source) {
    if (source->tree) ts_tree_delete(source->tree);
    free(source->line_starts);
    str_free(&source->text);
    *source = (PrologSource){0};
}

size_t prolog_lsp_source_offset(const PrologSource *source, int line, int col) {
    if (line < 0) return 0;
    const size_t row = (size_t)line;
    if (row >= source->line_count) return source->text.len;
    const size_t start = source->line_starts[row];
    const size_t end = row + 1 < source->line_count ? source->line_starts[row + 1] - 1 : source->text.len;
    const size_t column = col < 0 ? 0 : (size_t)col;
    return column < end - start ? start + column : end;
}

typedef struct {
    char open;
    Str name;
    StrView qualifier;
    int commas;
} CallFrame;
typedef ARRAY(CallFrame) CallFrames;

static size_t call_start(const PrologSource *source, size_t line, size_t offset) {
    const TSNode item = prolog_top_level_at(source->tree, offset ? offset - 1 : 0);
    if (!ts_node_is_null(item) && ts_node_start_byte(item) <= offset) return ts_node_start_byte(item);
    size_t row = line;
    const StrView text = str_view(&source->text);
    while (row > 0) {
        const size_t start = source->line_starts[row - 1];
        const size_t stop = source->line_starts[row] - 1;
        const StrView previous = sv_trim(sv_sub(text, start, stop - start));
        if (!previous.len || previous.ptr[previous.len - 1] == '.') break;
        --row;
    }
    return source->line_starts[line - row > 200 ? line : row];
}

static bool name_char(unsigned char c) { return isalnum(c) || c == '_'; }

static size_t quote_end(StrView text, size_t start, size_t offset) {
    const char quote = text.ptr[start];
    for (size_t i = start + 1; i < offset; ++i) {
        if (text.ptr[i] == '\\') ++i;
        else if (text.ptr[i] == quote) {
            if (i + 1 < text.len && text.ptr[i + 1] == quote) ++i;
            else return i;
        }
    }
    return SV_NPOS;
}

static CallFrame call_frame(StrView text, size_t start, size_t open) {
    CallFrame frame = {.open = text.ptr[open]};
    if (frame.open != '(' || open <= start) return frame;
    size_t begin = open;
    if (text.ptr[open - 1] == '\'') {
        size_t quote = open - 1;
        while (quote > start && text.ptr[quote - 1] != '\'') --quote;
        if (quote > start) {
            begin = quote - 1;
            frame.name = prolog_lsp_unquote_atom(sv_sub(text, begin, open - begin));
        }
    } else {
        while (begin > start && name_char((unsigned char)text.ptr[begin - 1])) --begin;
        if (begin < open && islower((unsigned char)text.ptr[begin]))
            frame.name = str_from(sv_sub(text, begin, open - begin));
    }
    if (frame.name.len && begin > start + 1 && text.ptr[begin - 1] == ':' && text.ptr[begin - 2] != ':') {
        size_t module = begin - 1;
        while (module > start && name_char((unsigned char)text.ptr[module - 1])) --module;
        frame.qualifier = sv_sub(text, module, begin - 1 - module);
    }
    return frame;
}

static bool scan_call(CallFrames *stack, StrView text, size_t start, size_t offset) {
    for (size_t i = start; i < offset; ++i) {
        const char c = text.ptr[i];
        if (c == '%') {
            while (i < offset && text.ptr[i] != '\n') ++i;
        } else if (c == '/' && i + 1 < text.len && text.ptr[i + 1] == '*') {
            const size_t end = sv_find(text, SV_LIT("*/"), i + 2);
            if (end == SV_NPOS || end >= offset) return false;
            i = end + 1;
        } else if (c == '0' && i + 1 < text.len && text.ptr[i + 1] == '\'' &&
                   (!i || !(name_char((unsigned char)text.ptr[i - 1]) || (unsigned char)text.ptr[i - 1] >= 0x80))) {
            i += 2;
            if (i < text.len && text.ptr[i] == '\\') ++i;
        } else if (c == '\'' || c == '"' || c == '`') {
            i = quote_end(text, i, offset);
            if (i == SV_NPOS) return false;
        } else if (c == '(' || c == '[' || c == '{') {
            const CallFrame frame = call_frame(text, start, i);
            array_push(stack, frame);
        } else if (c == ')' || c == ']' || c == '}') {
            if (stack->len) str_free(&stack->items[--stack->len].name);
        } else if (c == ',' && stack->len) {
            ++stack->items[stack->len - 1].commas;
        }
    }
    return true;
}

PrologCall prolog_lsp_call_at(const PrologSource *source, int line, int col) {
    PrologCall call = {0};
    if (line < 0 || (size_t)line >= source->line_count) return call;
    const size_t offset = prolog_lsp_source_offset(source, line, col);
    const size_t start = call_start(source, (size_t)line, offset);
    CallFrames stack = ARRAY_INIT;
    if (scan_call(&stack, str_view(&source->text), start, offset)) {
        for (size_t i = stack.len; i-- > 0;) {
            CallFrame *frame = &stack.items[i];
            if (!frame->name.len) continue;
            call = (PrologCall){frame->name, frame->qualifier, frame->commas};
            frame->name = (Str){0};
            break;
        }
    }
    for (size_t i = 0; i < stack.len; ++i) str_free(&stack.items[i].name);
    array_free(&stack);
    return call;
}

static void select_occurrence(void *context, const PrologOccurrence *occurrence) {
    PrologFoundOccurrence *out = context;
    if (out->found || !ts_node_eq(out->node, occurrence->name_node)) return;
    out->name = str_from(occurrence->name);
    out->qualifier = str_from(occurrence->qualifier);
    out->arity = occurrence->arity;
    out->head = occurrence->head;
    out->indicator = occurrence->indicator;
    out->found = true;
}

bool prolog_lsp_occurrence_at(const PrologSource *source, TSNode node, PrologFoundOccurrence *out) {
    *out = (PrologFoundOccurrence){0};
    if (!prolog_node_is(node, "atom")) return false;
    const TSNode top = prolog_top_level_at(source->tree, ts_node_start_byte(node));
    if (ts_node_is_null(top)) return false;
    out->node = node;
    prolog_walk_occurrences(str_view(&source->text), top, select_occurrence, out);
    return out->found;
}

void prolog_lsp_occurrence_free(PrologFoundOccurrence *occurrence) {
    str_free(&occurrence->name);
    str_free(&occurrence->qualifier);
}

PrologNodes prolog_lsp_variable_occurrences(const PrologSource *source, TSNode variable) {
    const TSNode clause = prolog_top_level_at(source->tree, ts_node_start_byte(variable));
    const StrView text = str_view(&source->text);
    const StrView name = prolog_node_text(text, variable);
    PrologNodes nodes = prolog_node_variables(clause);
    size_t count = 0;
    for (size_t i = 0; i < nodes.len; ++i) {
        if (sv_eq(name, prolog_node_text(text, nodes.items[i]))) nodes.items[count++] = nodes.items[i];
    }
    nodes.len = count;
    return nodes;
}

typedef struct {
    PrologReferences refs;
    StrView name, qualifier, module;
    int arity;
} ReferenceWalk;

static void match_reference(void *context, const PrologOccurrence *occurrence) {
    ReferenceWalk *walk = context;
    if (occurrence->arity != walk->arity || !sv_eq(occurrence->name, walk->name)) return;
    const StrView qualifier = occurrence->qualifier;
    if (!sv_eq(qualifier, walk->qualifier) && !(!qualifier.len && sv_eq(walk->qualifier, walk->module)) &&
        !(!walk->qualifier.len && sv_eq(qualifier, walk->module))) return;
    array_push(&walk->refs, ((PrologReference){occurrence->name_node, occurrence->head}));
}

PrologReferences prolog_lsp_source_references(const PrologSource *source, TSNode node, StrView module) {
    if (prolog_node_is(node, "variable_term")) {
        PrologReferences refs = ARRAY_INIT;
        if (sv_eq_cstr(prolog_node_text(str_view(&source->text), node), "_")) return refs;
        PrologNodes vars = prolog_lsp_variable_occurrences(source, node);
        for (size_t i = 0; i < vars.len; ++i) array_push(&refs, ((PrologReference){vars.items[i], i == 0}));
        prolog_nodes_free(&vars);
        return refs;
    }
    PrologFoundOccurrence target;
    if (!prolog_lsp_occurrence_at(source, node, &target)) {
        prolog_lsp_occurrence_free(&target);
        return (PrologReferences){0};
    }
    ReferenceWalk walk = {
        .name = str_view(&target.name), .qualifier = str_view(&target.qualifier), .module = module, .arity = target.arity,
    };
    TSTreeCursor cursor = ts_tree_cursor_new(ts_tree_root_node(source->tree));
    if (ts_tree_cursor_goto_first_child(&cursor)) {
        do {
            prolog_walk_occurrences(str_view(&source->text), ts_tree_cursor_current_node(&cursor), match_reference, &walk);
        } while (ts_tree_cursor_goto_next_sibling(&cursor));
    }
    ts_tree_cursor_delete(&cursor);
    prolog_lsp_occurrence_free(&target);
    return walk.refs;
}

void prolog_lsp_references_free(PrologReferences *refs) { array_free(refs); }

static bool library_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '/';
}

bool prolog_lsp_completion_context(const PrologSource *source, int line, int col, PrologCompletionContext *out) {
    *out = (PrologCompletionContext){0};
    if (line < 0 || (size_t)line >= source->line_count) return false;
    const size_t line_start = source->line_starts[line];
    const size_t offset = prolog_lsp_source_offset(source, line, col);
    const StrView before_cursor = sv_sub(str_view(&source->text), line_start, offset - line_start);
    size_t start = before_cursor.len;
    while (start && name_char((unsigned char)before_cursor.ptr[start - 1])) --start;
    out->start = (int)start;
    out->end = (int)before_cursor.len;
    out->prefix = sv_tail(before_cursor, start);
    out->variable = out->prefix.len && (isupper((unsigned char)out->prefix.ptr[0]) || out->prefix.ptr[0] == '_');

    size_t lib = start;
    while (lib && library_char(before_cursor.ptr[lib - 1])) --lib;
    if (lib >= 8 && sv_eq_cstr(sv_sub(before_cursor, lib - 8, 8), "library(")) {
        out->library = true;
        out->library_path = sv_sub(before_cursor, lib, start - lib);
    }

    if (start >= 2 && before_cursor.ptr[start - 1] == ':' && before_cursor.ptr[start - 2] != ':') {
        size_t module = start - 1;
        while (module && name_char((unsigned char)before_cursor.ptr[module - 1])) --module;
        if (module < start - 1 && islower((unsigned char)before_cursor.ptr[module]))
            out->qualifier = sv_sub(before_cursor, module, start - 1 - module);
    }
    return true;
}

bool prolog_lsp_completion_matches(StrView name, StrView prefix) {
    if (name.len < prefix.len) return false;
    for (size_t i = 0; i < prefix.len; ++i) {
        if (tolower((unsigned char)name.ptr[i]) != tolower((unsigned char)prefix.ptr[i])) return false;
    }
    return true;
}

StrList prolog_lsp_completion_variables(const PrologSource *source, int line, const PrologCompletionContext *context) {
    StrList names = {0};
    const TSNode clause = prolog_top_level_at(source->tree, prolog_lsp_source_offset(source, line, context->end));
    PrologNodes variables = prolog_node_variables(clause);
    const StrView text = str_view(&source->text);
    for (size_t i = 0; i < variables.len; ++i) {
        const StrView name = prolog_node_text(text, variables.items[i]);
        if (!sv_eq_cstr(name, "_") && !sv_eq(name, context->prefix) && sv_starts_with(name, context->prefix))
            strlist_push(&names, name);
    }
    prolog_nodes_free(&variables);
    return names;
}

StrView prolog_lsp_source_line(const PrologSource *source, size_t row) {
    if (row >= source->line_count) row = source->line_count - 1;
    const size_t start = source->line_starts[row];
    const size_t end = row + 1 == source->line_count ? source->text.len : source->line_starts[row + 1] - 1;
    return sv_sub(str_view(&source->text), start, end - start);
}

PrologRange prolog_lsp_node_range(TSNode node) {
    const TSPoint start = ts_node_start_point(node), end = ts_node_end_point(node);
    return (PrologRange){(int)start.row, (int)start.column, (int)end.row, (int)end.column};
}
