// mep's Ruby formatter. See ruby_format.h for the public API.
#include "ruby_format.h"
#include "ruby_format_tokens.h"

#include "base/array.h"
#include "base/mem.h"

#include <stdlib.h>
#include <string.h>

extern const TSLanguage *tree_sitter_ruby(void);

static bool eq(const char *a, const char *b) { return strcmp(a, b) == 0; }
static int max_indent(int a, int b) { return a > b ? a : b; }
static uint32_t max_row(uint32_t a, uint32_t b) { return a > b ? a : b; }

static bool is(TSNode n, const char *t) { return !ts_node_is_null(n) && strcmp(ts_node_type(n), t) == 0; }
static const char *type(TSNode n) { return ts_node_is_null(n) ? "" : ts_node_type(n); }
static uint32_t node_row(TSNode n) { return ts_node_start_point(n).row; }
static uint32_t end_row(TSNode n) { return ts_node_end_point(n).row; }

// The first syntax error's 1-based line (0 when none).
static int first_error_line(TSNode n) {
    if (ts_node_is_error(n) || ts_node_is_missing(n)) return (int)(node_row(n)) + 1;
    if (!ts_node_has_error(n)) return 0;
    const uint32_t k = ts_node_child_count(n);
    for (uint32_t i = 0; i < k; i++) {
        const int l = first_error_line(ts_node_child(n, i));
        if (l) return l;
    }
    return (int)(node_row(n)) + 1;
}

// --- pass 2: indentation and blank lines -----------------------------------------------

static bool keyword_container(const char *t) {
    return eq(t, "class") || eq(t, "module") || eq(t, "singleton_class") || eq(t, "method") || eq(t, "singleton_method") ||
           eq(t, "do_block") || eq(t, "block") || eq(t, "if") || eq(t, "unless") || eq(t, "while") || eq(t, "until") ||
           eq(t, "for") || eq(t, "case") || eq(t, "case_match") || eq(t, "begin") || eq(t, "begin_block") || eq(t, "end_block");
}
static bool alignable_keyword(const char *t) {
    return eq(t, "if") || eq(t, "unless") || eq(t, "while") || eq(t, "until") || eq(t, "for") || eq(t, "case") ||
           eq(t, "case_match") || eq(t, "begin");
}
static bool bracket_container(const char *t) {
    return eq(t, "array") || eq(t, "hash") || eq(t, "argument_list") || eq(t, "method_parameters") ||
           eq(t, "parenthesized_statements") || eq(t, "element_reference") || eq(t, "lambda_parameters") ||
           eq(t, "array_pattern") || eq(t, "hash_pattern") || eq(t, "parenthesized_pattern") || eq(t, "find_pattern") ||
           eq(t, "block_parameters");
}
static bool transparent(const char *t) {
    return eq(t, "body_statement") || eq(t, "block_body") || eq(t, "then") || eq(t, "else") || eq(t, "ensure") || eq(t, "do") ||
           eq(t, "begin_block") || eq(t, "end_block");
}
static bool middle(const char *t) {
    return eq(t, "else") || eq(t, "elsif") || eq(t, "when") || eq(t, "in_clause") || eq(t, "rescue") || eq(t, "ensure");
}


typedef struct {
    StrView text;
    uint32_t start;
    int orig_indent, new_indent;
    bool keep, keep_trailing, blank;
} LayoutRow;

typedef struct {
    StrView source;
    TSNode root;
    int indent;
    ARRAY(LayoutRow) rows;
} Layout;

static bool starts_at(const Layout *layout, size_t start, const char *text) {
    size_t length = strlen(text);
    return start <= layout->source.len && length <= layout->source.len - start &&
           memcmp(layout->source.ptr + start, text, length) == 0;
}

static void mark_protected(Layout *layout, TSNode n);
static uint32_t first_byte(Layout *layout, size_t row);
static bool opens_hanging(TSNode c);
static bool active(TSNode c, uint32_t row);
static int anchor(Layout *layout, TSNode c);
static int indent_for(Layout *layout, size_t row);
static Str run(Layout *layout);
static void body_blanks(Layout *layout, TSNode n, bool *drop);
static void def_spacing(Layout *layout, TSNode n, bool *blank_before, const bool *drop);

// Lines that begin inside a protected node are kept verbatim; lines whose newline is inside
// one keep their trailing blanks.
static void mark_protected(Layout *layout, TSNode n) {
    if (ruby_format_protected(n) || is(n, "heredoc_body")) {
        const uint32_t b = ts_node_start_byte(n), e = ts_node_end_byte(n);
        const bool whole_lines = is(n, "heredoc_body") || is(n, "uninterpreted");
        for (uint32_t row = node_row(n); row <= end_row(n) && row < layout->rows.len; row++) {
            const uint32_t ls = layout->rows.items[row].start;
            if ((whole_lines ? ls >= b : ls > b) && ls < e) layout->rows.items[row].keep = true;
            const uint32_t nl = ls + (uint32_t)(layout->rows.items[row].text.len);
            if (nl >= b && nl < e && !(whole_lines && nl == b)) layout->rows.items[row].keep_trailing = true;
        }
        // `=begin` must stay at the start of its line.
        if (is(n, "comment") && starts_at(layout, b, "=begin")) {
            for (uint32_t row = node_row(n); row <= end_row(n) && row < layout->rows.len; row++) layout->rows.items[row].keep = true;
        }
        if (is(n, "heredoc_body") || is(n, "uninterpreted")) return;
    }
    const uint32_t k = ts_node_child_count(n);
    for (uint32_t i = 0; i < k; i++) mark_protected(layout, ts_node_child(n, i));
}

static uint32_t first_byte(Layout *layout, size_t row) {
    uint32_t b = layout->rows.items[row].start;
    while (b < layout->source.len && (layout->source.ptr[b] == ' ' || layout->source.ptr[b] == '\t')) b++;
    return b;
}

// The token after the opener of bracket container @p c is on a later line.
static bool opens_hanging(TSNode c) {
    TSNode open = {0};
    const uint32_t k = ts_node_child_count(c);
    for (uint32_t i = 0; i < k; i++) {
        TSNode ch = ts_node_child(c, i);
        const char *t = type(ch);
        if (!ts_node_is_named(ch) && (eq(t, "(") || eq(t, "[") || eq(t, "{") || eq(t, "|"))) {
            open = ch;
            // The next non-comment sibling.
            for (uint32_t j = i + 1; j < k; j++) {
                TSNode nx = ts_node_child(c, j);
                if (is(nx, "comment")) continue;
                return node_row(nx) > node_row(open);
            }
            return false;
        }
        if (ts_node_is_named(ch) && !is(ch, "comment")) return false;  // no opener first
    }
    return false;
}

static bool active(TSNode c, uint32_t row) {
    if (node_row(c) >= row) return false;
    const char *t = type(c);
    if (keyword_container(t)) return true;
    if (bracket_container(t)) return opens_hanging(c);
    return false;
}

static int anchor(Layout *layout, TSNode c) {
    const uint32_t r = node_row(c);
    const int base = layout->rows.items[r].new_indent >= 0 ? layout->rows.items[r].new_indent : layout->rows.items[r].orig_indent;
    const char *t = type(c);
    if ((eq(t, "do_block") || eq(t, "block")) && end_row(c) != r) {
        // `foo(a,\n    b) do ... end`: when `end` lines up with the line the call starts on
        // rather than with the `do` line, the body is anchored there too.
        TSNode top = c;
        for (TSNode p = ts_node_parent(c); !ts_node_is_null(p) && !is(p, "program") && !transparent(type(p)) &&
                                           ts_node_end_byte(p) == ts_node_end_byte(c);
             p = ts_node_parent(p)) {
            top = p;
        }
        const uint32_t cr = node_row(top), er = end_row(c);
        const uint32_t efb = first_byte(layout, er);
        if (cr < r && er < layout->rows.len && (starts_at(layout, efb, "end") || layout->source.ptr[efb] == '}') &&
            layout->rows.items[er].orig_indent == layout->rows.items[cr].orig_indent && layout->rows.items[er].orig_indent != layout->rows.items[r].orig_indent) {
            return layout->rows.items[cr].new_indent >= 0 ? layout->rows.items[cr].new_indent : layout->rows.items[cr].orig_indent;
        }
    }
    if (alignable_keyword(t) && ts_node_start_byte(c) != first_byte(layout, r)) {
        // `x = if cond`: `end` under the keyword (rubocop's default) or under the line's start
        // (standardrb's), as the code already has it.
        const int col = (int)(ts_node_start_point(c).column);
        const int keyword_col = base + (col - layout->rows.items[r].orig_indent);
        const uint32_t er = end_row(c);
        if (er < layout->rows.len && er != r && layout->rows.items[er].orig_indent == col && starts_at(layout, first_byte(layout, er), "end")) {
            return keyword_col;
        }
        // ... or its first `when`/`in`/`else`/`elsif` lines up with the keyword (rubocop's
        // default for `case`), whatever the `end` does.
        const uint32_t k = ts_node_child_count(c);
        for (uint32_t i = 0; i < k; i++) {
            TSNode ch = ts_node_child(c, i);
            if (!middle(type(ch))) continue;
            const uint32_t mr = node_row(ch);
            if (mr != r && ts_node_start_byte(ch) == first_byte(layout, mr) && layout->rows.items[mr].orig_indent == col) return keyword_col;
            break;
        }
    }
    return base;
}

static int indent_for(Layout *layout, size_t row) {
    const uint32_t fb = first_byte(layout, row);
    TSNode leaf = ts_node_descendant_for_byte_range(layout->root, fb, fb);
    if (ts_node_is_null(leaf)) return layout->rows.items[row].orig_indent;
    // Walk up to the innermost active container.
    TSNode s = {0};
    TSNode r = {0};
    TSNode c = {0};
    for (TSNode n = leaf; !ts_node_is_null(n); n = ts_node_parent(n)) {
        if (!ts_node_eq(n, leaf) && active(n, (uint32_t)(row))) {
            c = n;
            break;
        }
        if (is(n, "program")) break;
        if (node_row(n) == row) s = n;
        if (!transparent(type(n))) r = n;
    }
    const bool top = ts_node_is_null(c);
    const int base_indent = top ? -layout->indent : anchor(layout, c);
    // The highest node below the container that starts on this line.
    if (ts_node_is_null(s)) return layout->rows.items[row].orig_indent;
    const char *st = type(s);
    TSNode sp = ts_node_parent(s);
    const bool closer = !ts_node_is_named(s) && (eq(st, "end") || eq(st, "}") || eq(st, "]") || eq(st, ")") || eq(st, "|")) &&
                        (ts_node_eq(sp, c) || (transparent(type(sp)) && ts_node_eq(ts_node_parent(sp), c)));
    if (!top && (middle(st) || closer)) {
        return max_indent(base_indent, 0);
    }
    // `when a, b` / `then x` split over two lines: `then` continues the clause.
    if (eq(st, "then") && starts_at(layout, fb, "then") && !ts_node_is_null(sp) && node_row(sp) < row) {
        const uint32_t pr = node_row(sp);
        const int base = layout->rows.items[pr].new_indent >= 0 ? layout->rows.items[pr].new_indent : layout->rows.items[pr].orig_indent;
        return max_indent(0, base + layout->rows.items[row].orig_indent - layout->rows.items[pr].orig_indent);
    }
    const bool fresh = (top && (is(sp, "program") || ts_node_is_null(sp))) || (!top && ts_node_eq(sp, c)) ||
                       (!ts_node_is_null(sp) && transparent(type(sp)) && !is(sp, "program"));
    if (fresh) return max_indent(base_indent + layout->indent, 0);
    // A continuation line: relative to the line its statement starts on.
    if (ts_node_is_null(r) || node_row(r) >= row) return layout->rows.items[row].orig_indent;
    const uint32_t rr = node_row(r);
    const int base = layout->rows.items[rr].new_indent >= 0 ? layout->rows.items[rr].new_indent : layout->rows.items[rr].orig_indent;
    return max_indent(0, base + layout->rows.items[row].orig_indent - layout->rows.items[rr].orig_indent);
}

static Str run(Layout *layout) {
    const size_t n = layout->rows.len;
    bool *comment = xcalloc(n, sizeof(*comment));
    for (size_t i = 0; i < n; i++) {
        if (layout->rows.items[i].keep || layout->rows.items[i].blank) continue;
        const uint32_t fb = first_byte(layout, i);
        comment[i] = layout->source.ptr[fb] == '#';
        layout->rows.items[i].new_indent = indent_for(layout, i);
    }
    // A comment that lined up with the next line of code keeps lining up with it.
    for (size_t i = n; i-- > 0;) {
        if (!comment[i]) continue;
        size_t j = i + 1;
        while (j < n && (layout->rows.items[j].blank || comment[j]) && !layout->rows.items[j].keep) j++;
        if (j < n && !layout->rows.items[j].keep && !layout->rows.items[j].blank && layout->rows.items[j].orig_indent == layout->rows.items[i].orig_indent) layout->rows.items[i].new_indent = layout->rows.items[j].new_indent;
    }
    // Blank lines to drop: runs, at the start/end of bodies, at the start/end of the file.
    bool *drop = xcalloc(n, sizeof(*drop));
    bool *blank_before = xcalloc(n, sizeof(*blank_before));
    for (size_t i = 0; i < n; i++) {
        if (!layout->rows.items[i].blank || layout->rows.items[i].keep) continue;
        if (i > 0 && layout->rows.items[i - 1].blank && !layout->rows.items[i - 1].keep) drop[i] = true;
    }
    size_t first = 0;
    while (first < n && layout->rows.items[first].blank && !layout->rows.items[first].keep) drop[first++] = true;
    size_t last = n;
    while (last > 0 && layout->rows.items[last - 1].blank && !layout->rows.items[last - 1].keep) drop[--last] = true;
    body_blanks(layout, layout->root, drop);
    def_spacing(layout, layout->root, blank_before, drop);
    Str out = {0};
    for (size_t i = 0; i < n; ++i) {
        if (drop[i]) continue;
        const LayoutRow *row = &layout->rows.items[i];
        if (blank_before[i]) str_push(&out, '\n');
        if (row->keep) {
            str_append(&out, row->text);
        } else if (!row->blank) {
            size_t start = first_byte(layout, i) - row->start;
            StrView text = sv_sub(row->text, start, row->text.len - start);
            if (!row->keep_trailing) {
                while (text.len && (text.ptr[text.len - 1] == ' ' || text.ptr[text.len - 1] == '\t')) --text.len;
            }
            for (int indent = 0; indent < row->new_indent; ++indent) str_push(&out, ' ');
            str_append(&out, text);
        }
        if (i + 1 < n) str_push(&out, '\n');
    }
    size_t end = out.len;
    if (!n || !layout->rows.items[n - 1].keep) {
        while (end && out.ptr[end - 1] == '\n') --end;
    }
    str_truncate(&out, end);
    if (out.len && out.ptr[out.len - 1] != '\n') str_push(&out, '\n');
    free(blank_before);
    free(drop);
    free(comment);
    return out;
}

// No blank lines right after `class X`/`def x`/`do |y|` or right before their `end`.
static void body_blanks(Layout *layout, TSNode n, bool *drop) {
    const char *t = type(n);
    if ((eq(t, "class") || eq(t, "module") || eq(t, "singleton_class") || eq(t, "method") || eq(t, "singleton_method") ||
         eq(t, "do_block") || eq(t, "block")) &&
        end_row(n) > node_row(n) + 1) {
        const uint32_t er = end_row(n);
        const uint32_t fb = first_byte(layout, er);
        const bool closer_line = starts_at(layout, fb, "end") || layout->source.ptr[fb] == '}';
        // The header may span lines (parameters); the body starts after it.
        uint32_t header_end = node_row(n);
        TSNode params = ts_node_child_by_field_name(n, "parameters", 10);
        if (!ts_node_is_null(params)) header_end = max_row(header_end, end_row(params));
        TSNode sup = ts_node_child_by_field_name(n, "superclass", 10);
        if (!ts_node_is_null(sup)) header_end = max_row(header_end, end_row(sup));
        for (uint32_t r = header_end + 1; r < er && layout->rows.items[r].blank && !layout->rows.items[r].keep; r++) drop[r] = true;
        if (closer_line) {
            for (uint32_t r = er; r-- > header_end + 1 && layout->rows.items[r].blank && !layout->rows.items[r].keep;) drop[r] = true;
        }
    }
    const uint32_t k = ts_node_named_child_count(n);
    for (uint32_t i = 0; i < k; i++) body_blanks(layout, ts_node_named_child(n, i), drop);
}

// One blank line between two method definitions (above the second's doc comment).
static void def_spacing(Layout *layout, TSNode n, bool *blank_before, const bool *drop) {
    const uint32_t k = ts_node_named_child_count(n);
    for (uint32_t i = 0; i < k; i++) {
        TSNode cur = ts_node_named_child(n, i);
        def_spacing(layout, cur, blank_before, drop);
        if (!(is(cur, "method") || is(cur, "singleton_method"))) continue;
        // Its doc comment: the comment siblings right above it.
        uint32_t top = node_row(cur);
        int j = (int)(i) - 1;
        while (j >= 0) {
            TSNode prev = ts_node_named_child(n, (uint32_t)(j));
            if (is(prev, "comment") && end_row(prev) + 1 == top && first_byte(layout, node_row(prev)) == ts_node_start_byte(prev)) {
                top = node_row(prev);
                j--;
                continue;
            }
            break;
        }
        if (j < 0) continue;
        TSNode prev = ts_node_named_child(n, (uint32_t)(j));
        if (!(is(prev, "method") || is(prev, "singleton_method"))) continue;
        if (end_row(prev) + 1 != top) continue;  // already separated (or on one line)
        if (end_row(prev) == node_row(prev) && end_row(cur) == node_row(cur)) continue;  // adjacent one-liners
        if (top < layout->rows.len && !drop[top]) blank_before[top] = true;
    }
}

static Str indent_source(StrView source, TSNode root, int indent) {
    Layout layout = {.source = source, .root = root, .indent = indent};
    size_t start = 0;
    for (size_t i = 0; i <= source.len; ++i) {
        if (i != source.len && source.ptr[i] != '\n') continue;
        StrView text = sv_sub(source, start, i - start);
        LayoutRow row = {.start = (uint32_t)start, .text = text, .new_indent = -1};
        size_t offset = 0;
        while (offset < text.len && (text.ptr[offset] == ' ' || text.ptr[offset] == '\t')) {
            row.orig_indent = text.ptr[offset] == '\t' ? (row.orig_indent / 8 + 1) * 8 : row.orig_indent + 1;
            ++offset;
        }
        row.blank = offset == text.len;
        array_push(&layout.rows, row);
        start = i + 1;
    }
    mark_protected(&layout, root);
    Str result = run(&layout);
    array_free(&layout.rows);
    return result;
}

static bool uses_crlf(StrView source) {
    for (size_t i = 0; i < source.len; ++i) {
        if (source.ptr[i] == '\n') return i > 0 && source.ptr[i - 1] == '\r';
    }
    return false;
}

static Str convert_newlines(StrView text, bool to_crlf) {
    Str result = {0};
    for (size_t i = 0; i < text.len; ++i) {
        char ch = text.ptr[i];
        if (!to_crlf && ch == '\r' && i + 1 < text.len && text.ptr[i + 1] == '\n') continue;
        if (to_crlf && ch == '\n') str_push(&result, '\r');
        str_push(&result, ch);
    }
    return result;
}

static TSTree *parse(TSParser *parser, StrView source) {
    if (source.len > UINT32_MAX) return NULL;
    return ts_parser_parse_string(parser, NULL, source.ptr ? source.ptr : "", (uint32_t)source.len);
}

RubyFormatResult ruby_format(StrView input, const RubyFormatOptions *options) {
    RubyFormatResult result = {0};
    int indent = options ? options->indent : 2;
    if (indent <= 0 || indent > 16) indent = 2;
    bool crlf = uses_crlf(input);
    Str normalized = crlf ? convert_newlines(input, false) : (Str){0};
    StrView source = crlf ? str_view(&normalized) : input;
    Str spaced = {0}, formatted = {0};
    TSTree *original_tree = NULL, *spaced_tree = NULL, *formatted_tree = NULL;
    const char *error = "syntax error; not formatted";
    TSParser *parser = ts_parser_new();

    if (!ts_parser_set_language(parser, tree_sitter_ruby())) goto cleanup;
    original_tree = parse(parser, source);
    if (!original_tree) goto cleanup;
    TSNode original_root = ts_tree_root_node(original_tree);
    if (ts_node_has_error(original_root)) {
        result.error_line = first_error_line(original_root);
        goto cleanup;
    }

    error = "internal error: spacing would change the program; not formatted";
    spaced = ruby_format_spacing(source, original_root);
    StrView spaced_view = str_view(&spaced);
    spaced_tree = parse(parser, spaced_view);
    if (!spaced_tree) goto cleanup;
    TSNode spaced_root = ts_tree_root_node(spaced_tree);
    if (ts_node_has_error(spaced_root) || !ruby_format_same_tree(spaced_root, spaced_view, original_root, source)) {
        goto cleanup;
    }

    error = "internal error: indentation would change the program; not formatted";
    formatted = indent_source(spaced_view, spaced_root, indent);
    StrView formatted_view = str_view(&formatted);
    formatted_tree = parse(parser, formatted_view);
    if (!formatted_tree) goto cleanup;
    TSNode formatted_root = ts_tree_root_node(formatted_tree);
    if (ts_node_has_error(formatted_root) ||
        !ruby_format_same_tree(formatted_root, formatted_view, original_root, source) ||
        !ruby_format_same_nonblank(formatted_view, source)) {
        goto cleanup;
    }
    result.ok = true;
    if (crlf) {
        result.text = convert_newlines(formatted_view, true);
    } else {
        result.text = formatted;
        formatted = (Str){0};
    }

cleanup:
    if (!result.ok) {
        result.text = str_from(input);
        result.error = str_from(sv_from_cstr(error));
    }
    if (formatted_tree) ts_tree_delete(formatted_tree);
    if (spaced_tree) ts_tree_delete(spaced_tree);
    if (original_tree) ts_tree_delete(original_tree);
    ts_parser_delete(parser);
    str_free(&formatted);
    str_free(&spaced);
    str_free(&normalized);
    return result;
}
