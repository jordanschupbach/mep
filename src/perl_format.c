// Native Perl formatting over the tree-sitter-perl grammar.
#include "perl_format.h"

#include <string.h>
#include <tree_sitter/api.h>

#include "base/array.h"
#include "base/sort.h"

extern const TSLanguage *tree_sitter_perl(void);

typedef enum Kind {
    OPEN,      // ( [ {
    CLOSE,     // ) ] }
    SEMI,      // ;
    COMMA,     // ,  (not `=>`: a value on the next line continues the item)
    COMMENT,   // # ...
    VERBATIM,  // POD, a heredoc body with its terminator, __END__ and its data, a format's picture lines
    ATOMIC,    // a string, regex, qw() list or other literal: may span lines, kept whole
    OTHER,
} Kind;

typedef struct Tok {
    uint32_t sb, eb;  // bytes
    uint32_t sr, sc, er, ec;
    Kind kind;
    bool block_open;  // a `{` opening a code block (not an anonymous hash or subscript)
    bool stmt_block;  // ... the block of a statement (sub, if, while, package), not of an expression (sub {}, map {})
} Tok;

typedef ARRAY(Tok) Tokens;

// Nodes kept whole: their insides are text, not code.
static bool is_atomic_type(const char *t) {
    static const char *const kAtomic[] = {
        "string_literal", "interpolated_string_literal", "quoted_word_list", "command_string", "quoted_regexp",
        "match_regexp", "substitution_regexp", "transliteration_expression", "readline_expression",
        "fileglob_expression", "heredoc_token", "command_heredoc_token", "unterminated_quote", "number", "version",
        "varname", "autoquoted_bareword", "bareword", "attribute_value", "prototype", "filename",
    };
    for (size_t i = 0; i < sizeof(kAtomic) / sizeof(kAtomic[0]); ++i) {
        if (strcmp(kAtomic[i], t) == 0) return true;
    }
    return false;
}

static bool is_verbatim_type(const char *t) {
    return strcmp(t, "pod") == 0 || strcmp(t, "heredoc_content") == 0 || strcmp(t, "data_section") == 0 ||
           strcmp(t, "eof_marker") == 0 || strcmp(t, "format_content") == 0;
}

static TSTree *parse(TSParser *parser, StrView source) {
    return ts_parser_parse_string(parser, NULL, source.ptr ? source.ptr : "", (uint32_t)source.len);
}

// The first ERROR or MISSING node's line (1-based), 0 when the tree is clean.
static int error_line(TSNode root) {
    if (!ts_node_has_error(root)) return 0;
    TSNode n = root;
    for (int guard = 0; guard < 100000; guard++) {
        if (ts_node_is_error(n) || ts_node_is_missing(n)) return (int)ts_node_start_point(n).row + 1;
        bool down = false;
        const uint32_t count = ts_node_child_count(n);
        for (uint32_t i = 0; i < count; i++) {
            TSNode c = ts_node_child(n, i);
            if (ts_node_has_error(c) || ts_node_is_error(c) || ts_node_is_missing(c)) {
                n = c;
                down = true;
                break;
            }
        }
        if (!down) return (int)ts_node_start_point(n).row + 1;
    }
    return 1;
}

static int token_order(const void *a, const void *b, void *context) {
    (void)context;
    const uint32_t left = ((const Tok *)a)->sb, right = ((const Tok *)b)->sb;
    return (left > right) - (left < right);
}

// The tokens of the file in source order: leaves, with atomic and verbatim nodes kept whole.
static Tokens collect_tokens(TSNode root, StrView src) {
    Tokens out = {0};
    TSTreeCursor cur = ts_tree_cursor_new(root);
    for (;;) {
        TSNode n = ts_tree_cursor_current_node(&cur);
        const char *type = ts_node_type(n);
        const bool verbatim = is_verbatim_type(type);
        const bool atomic = !verbatim && is_atomic_type(type);
        const uint32_t count = ts_node_child_count(n);
        if ((verbatim || atomic || count == 0) && ts_node_end_byte(n) > ts_node_start_byte(n)) {
            Tok t = {.kind = OTHER};
            t.sb = ts_node_start_byte(n);
            t.eb = ts_node_end_byte(n);
            const TSPoint a = ts_node_start_point(n), b = ts_node_end_point(n);
            t.sr = a.row;
            t.sc = a.column;
            t.er = b.row;
            t.ec = b.column;
            if (verbatim) {
                t.kind = VERBATIM;
            } else if (atomic) {
                t.kind = ATOMIC;
            } else if (strcmp(type, "comment") == 0) {
                t.kind = COMMENT;
            } else if (!ts_node_is_named(n)) {
                const StrView s = sv_sub(src, t.sb, t.eb - t.sb);
                if (sv_eq_cstr(s, "(") || sv_eq_cstr(s, "[") || sv_eq_cstr(s, "{")) {
                    t.kind = OPEN;
                    TSNode parent = ts_node_parent(n);
                    t.block_open = sv_eq_cstr(s, "{") && !ts_node_is_null(parent) && strcmp(ts_node_type(parent), "block") == 0;
                    if (t.block_open) {
                        TSNode owner = ts_node_parent(parent);
                        const char *ot = ts_node_is_null(owner) ? "source_file" : ts_node_type(owner);
                        const size_t ol = strlen(ot);
                        t.stmt_block = (ol > 10 && strcmp(ot + ol - 10, "_statement") == 0) ||
                                       strcmp(ot, "else") == 0 || strcmp(ot, "elsif") == 0 ||
                                       strcmp(ot, "source_file") == 0 || strcmp(ot, "block") == 0;
                    }
                } else if (sv_eq_cstr(s, ")") || sv_eq_cstr(s, "]") || sv_eq_cstr(s, "}")) {
                    t.kind = CLOSE;
                } else if (sv_eq_cstr(s, ";")) {
                    t.kind = SEMI;
                } else if (sv_eq_cstr(s, ",")) {
                    t.kind = COMMA;
                }
            }
            array_push(&out, t);
        }
        if (!verbatim && !atomic && count > 0 && ts_tree_cursor_goto_first_child(&cur)) continue;
        if (ts_tree_cursor_goto_next_sibling(&cur)) {
            continue;
        }
        bool done = true;
        while (ts_tree_cursor_goto_parent(&cur)) {
            if (ts_tree_cursor_goto_next_sibling(&cur)) {
                done = false;
                break;
            }
        }
        if (done) break;
    }
    ts_tree_cursor_delete(&cur);
    sort_stable(out.items, out.len, sizeof(*out.items), token_order, NULL);
    return out;
}


// Walk leaves in lockstep. Only trailing comment whitespace may change.
static bool next_leaf(TSTreeCursor *cursor, bool descend) {
    if (!descend) {
        while (!ts_tree_cursor_goto_next_sibling(cursor)) {
            if (!ts_tree_cursor_goto_parent(cursor)) return false;
        }
    }
    while (ts_tree_cursor_goto_first_child(cursor)) {}
    return true;
}

static StrView leaf_text(TSNode node, StrView source) {
    const uint32_t start = ts_node_start_byte(node);
    StrView text = sv_sub(source, start, ts_node_end_byte(node) - start);
    if (!strcmp(ts_node_type(node), "comment")) {
        while (text.len && strchr(" \t\r", text.ptr[text.len - 1]) && text.ptr[text.len - 1]) --text.len;
    }
    return text;
}

static bool same_leaves(TSNode before, StrView source, TSNode after, StrView formatted) {
    TSTreeCursor a = ts_tree_cursor_new(before), b = ts_tree_cursor_new(after);
    bool live_a = next_leaf(&a, true), live_b = next_leaf(&b, true);
    bool same = true;
    while (live_a && live_b) {
        const TSNode left = ts_tree_cursor_current_node(&a), right = ts_tree_cursor_current_node(&b);
        if (ts_node_symbol(left) != ts_node_symbol(right) ||
            !sv_eq(leaf_text(left, source), leaf_text(right, formatted))) {
            same = false;
            break;
        }
        live_a = next_leaf(&a, false);
        live_b = next_leaf(&b, false);
    }
    ts_tree_cursor_delete(&a);
    ts_tree_cursor_delete(&b);
    return same && live_a == live_b;
}

static int width(StrView line) {
    int columns = 0;
    for (size_t i = 0; i < line.len; ++i) {
        if (line.ptr[i] == ' ') ++columns;
        else if (line.ptr[i] == '\t') columns = (columns / 8 + 1) * 8;
        else break;
    }
    return columns;
}

static size_t indent_bytes(StrView line) {
    size_t i = 0;
    while (i < line.len && (line.ptr[i] == ' ' || line.ptr[i] == '\t')) ++i;
    return i;
}

typedef ARRAY(StrView) LineViews;

typedef struct Lines {
    LineViews text;
    bool crlf;
} Lines;

static Lines split_lines(StrView src) {
    Lines out = {0};
    size_t start = 0, cr = 0, lf = 0;
    for (size_t i = 0; i <= src.len; ++i) {
        if (i != src.len && src.ptr[i] != '\n') continue;
        StrView line = sv_sub(src, start, i - start);
        if (i < src.len) {
            ++lf;
            if (line.len && line.ptr[line.len - 1] == '\r') {
                --line.len;
                ++cr;
            }
        }
        array_push(&out.text, line);
        start = i + 1;
    }
    out.crlf = cr > lf / 2;
    return out;
}

typedef struct LineInfo {
    bool verbatim;
    bool keep_end;
    int first;  // First token starting on this line, or -1.
} LineInfo;

typedef ARRAY(LineInfo) LineInfos;

static LineInfos classify(const Tokens *tokens, size_t nlines) {
    LineInfos out = {0};
    array_resize(&out, nlines);
    LineInfo *info = out.items;
    for (size_t i = 0; i < nlines; ++i) info[i] = (LineInfo){.first = -1};
    for (size_t i = 0; i < tokens->len; ++i) {
        const Tok *t = &tokens->items[i];
        if (t->sr < nlines && info[t->sr].first < 0) info[t->sr].first = (int)i;
        if (t->kind == VERBATIM) {
            for (size_t r = t->sr; r <= t->er && r < nlines; ++r) {
                if (r == t->er && t->ec == 0 && r > t->sr) break;
                if (r != t->sr || t->sc == 0) info[r].verbatim = true;
                info[r].keep_end = true;
            }
        } else if (t->er > t->sr) {
            for (size_t r = t->sr; r <= t->er && r < nlines; ++r) {
                if (r > t->sr && (r < t->er || t->ec > 0)) info[r].verbatim = true;
                if (r < t->er) info[r].keep_end = true;
            }
        }
    }
    return out;
}

static bool code_follows(const Tokens *tokens, size_t i, size_t row) {
    while (i < tokens->len && tokens->items[i].sr == row && tokens->items[i].kind == COMMENT) ++i;
    return i < tokens->len && tokens->items[i].sr == row;
}

static int detect(const Tokens *tokens, const Lines *lines, const LineInfo *info) {
    size_t votes[9] = {0};
    const size_t n = lines->text.len;
    for (size_t i = 0; i + 1 < tokens->len; ++i) {
        const Tok *t = &tokens->items[i];
        if (t->kind != OPEN || code_follows(tokens, i + 1, t->sr) || t->sr >= n || info[t->sr].verbatim) continue;
        size_t r = (size_t)t->sr + 1;
        while (r < n && (info[r].verbatim || info[r].first < 0 || tokens->items[info[r].first].kind == COMMENT)) ++r;
        if (r >= n || tokens->items[info[r].first].kind == CLOSE) continue;
        const int d = width(lines->text.items[r]) - width(lines->text.items[t->sr]);
        if (d > 0 && d <= 8) ++votes[d];
    }
    int best = 0;
    for (int i = 1; i <= 8; ++i) {
        if (votes[i] > votes[best]) best = i;
    }
    return best;
}

typedef struct Frame {
    int base, line_delta;
    bool hanging, top, block, stmt_block;
    int item_new, item_delta;
} Frame;

typedef ARRAY(Frame) Frames;

static void indent_line(Str *out, StrView line, const LineInfo *info, int indent) {
    for (int i = 0; i < indent; ++i) str_push(out, ' ');
    StrView rest = sv_tail(line, indent_bytes(line));
    if (!info->keep_end) {
        while (rest.len && (rest.ptr[rest.len - 1] == ' ' || rest.ptr[rest.len - 1] == '\t')) --rest.len;
    }
    str_append(out, rest);
}

static Str render(StrView source, const Lines *lines, const Tokens *tokens, const LineInfo *info, int step) {
    Frames stack = {0};
    const Frame top = {.base = -step, .top = true};
    array_push(&stack, top);
    Kind prev = SEMI;
    bool prev_close_brace = false;
    Str out = STR_INIT;
    str_reserve(&out, source.len + source.len / 16);
    const StrView eol = lines->crlf ? SV_LIT("\r\n") : SV_LIT("\n");
    size_t emit = lines->text.len;
    if (emit && !lines->text.items[emit - 1].len) --emit;
    while (emit && !info[emit - 1].verbatim && !info[emit - 1].keep_end && info[emit - 1].first < 0 &&
           indent_bytes(lines->text.items[emit - 1]) == lines->text.items[emit - 1].len) --emit;
    size_t ti = 0;
    for (size_t r = 0; r < lines->text.len; ++r) {
        const StrView line = lines->text.items[r];
        const LineInfo *li = &info[r];
        const int original = width(line);
        int delta = 0, new_indent = original;
        if (r < emit) {
            if (li->verbatim || (li->first < 0 && li->keep_end)) {
                str_append(&out, line);
            } else if (li->first >= 0) {
                const Tok *first = &tokens->items[li->first];
                Frame *frame = &stack.items[stack.len - 1];
                if (first->kind == CLOSE && !frame->top) {
                    new_indent = frame->base;
                } else {
                    const bool start = prev == SEMI || prev == OPEN || (prev == CLOSE && prev_close_brace) ||
                                       (prev == COMMA && !frame->top && !frame->block);
                    if (start) {
                        new_indent = frame->hanging ? original + frame->line_delta : frame->base + step;
                        if (first->kind != COMMENT) {
                            frame->item_new = new_indent;
                            frame->item_delta = new_indent - original;
                        }
                    } else {
                        new_indent = original + frame->item_delta;
                    }
                }
                if (new_indent < 0) new_indent = 0;
                delta = new_indent - original;
                indent_line(&out, line, li, new_indent);
            }
            str_append(&out, eol);
        }
        bool first_on_line = true;
        for (; ti < tokens->len && tokens->items[ti].sr <= r; ++ti) {
            const Tok *token = &tokens->items[ti];
            if (token->sr < r) continue;
            switch (token->kind) {
            case OPEN: {
                const Frame *parent = &stack.items[stack.len - 1];
                const int base = token->stmt_block && !first_on_line ? parent->item_new : new_indent;
                const Frame frame = {
                    .base = base, .line_delta = delta, .hanging = code_follows(tokens, ti + 1, r),
                    .block = token->block_open, .stmt_block = token->stmt_block, .item_new = base, .item_delta = delta,
                };
                array_push(&stack, frame);
                prev = OPEN;
                break;
            }
            case CLOSE:
                prev_close_brace = stack.len > 1 && stack.items[stack.len - 1].stmt_block;
                if (stack.len > 1) --stack.len;
                prev = CLOSE;
                break;
            case SEMI:
            case COMMA:
            case ATOMIC:
            case OTHER:
                prev = token->kind == ATOMIC ? OTHER : token->kind;
                break;
            case VERBATIM:
            case COMMENT:
                break;
            }
            if (token->kind != COMMENT) first_on_line = false;
        }
    }
    array_free(&stack);
    if (!source.len) str_clear(&out);
    return out;
}

int perl_detect_indent(StrView source) {
    if (!source.ptr) source = SV_LIT("");
    TSParser *parser = ts_parser_new();
    ts_parser_set_language(parser, tree_sitter_perl());
    TSTree *tree = parse(parser, source);
    int indent = 0;
    if (tree) {
        Lines lines = split_lines(source);
        Tokens tokens = collect_tokens(ts_tree_root_node(tree), source);
        LineInfos info = classify(&tokens, lines.text.len);
        indent = detect(&tokens, &lines, info.items);
        array_free(&info);
        array_free(&tokens);
        array_free(&lines.text);
        ts_tree_delete(tree);
    }
    ts_parser_delete(parser);
    return indent;
}

void perl_format(StrView source, const PerlFormatOptions *options, PerlFormatResult *result) {
    if (!source.ptr) source = SV_LIT("");
    *result = (PerlFormatResult){0};
    TSParser *parser = ts_parser_new();
    ts_parser_set_language(parser, tree_sitter_perl());
    TSTree *tree = parse(parser, source);
    if (!tree) {
        result->error = str_from_cstr("tree-sitter-perl did not parse the file");
    } else {
        const TSNode root = ts_tree_root_node(tree);
        result->error_line = error_line(root);
        if (result->error_line) {
            result->error = str_from_cstr("syntax error: not formatted");
        } else {
            Lines lines = split_lines(source);
            Tokens tokens = collect_tokens(root, source);
            LineInfos info = classify(&tokens, lines.text.len);
            int step = options && options->indent > 0 ? options->indent : detect(&tokens, &lines, info.items);
            if (!step) step = 4;
            Str out = render(source, &lines, &tokens, info.items, step);
            array_free(&info);
            array_free(&tokens);
            array_free(&lines.text);
            TSTree *again = parse(parser, str_view(&out));
            if (!again || ts_node_has_error(ts_tree_root_node(again))) {
                result->error = str_from_cstr("internal error: the formatted text does not parse; not formatted");
            } else if (!same_leaves(root, source, ts_tree_root_node(again), str_view(&out))) {
                result->error = str_from_cstr("internal error: formatting would change the code; not formatted");
            } else {
                result->ok = true;
                result->text = out;
                out = (Str)STR_INIT;
            }
            if (again) ts_tree_delete(again);
            str_free(&out);
        }
        ts_tree_delete(tree);
    }
    ts_parser_delete(parser);
    if (!result->ok) result->text = str_from(source);
}

void perl_format_result_free(PerlFormatResult *result) {
    str_free(&result->text);
    str_free(&result->error);
}
