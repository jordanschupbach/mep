// Fish formatter. The forgiving parser retains comments and unfinished blocks.
#include "fish_format.h"

#include "fish_format_indent.h"
#include "fish_format_words.h"
#include "fish_parse_tree.h"
#include "fish_tokenizer.h"

typedef FishCheckRange SRange;
typedef ARRAY(SRange) RangeList;
typedef ARRAY(size_t) OffsetList;

typedef struct GapFlags {
    bool allow_escaped_newlines, skip_space;
} GapFlags;

typedef struct FishPrinter {
    FishCheckText source;
    const FishParseTree *tree;
    size_t width, current_indent;
    int *indents;
    bool mask_newline;
    FishUnescaped out, bare_word;
    RangeList gaps;
    OffsetList multi_brace, preferred_semis;
} FishPrinter;

#define U32_LITERAL(s) ((FishCheckText){(s), sizeof(s) / sizeof(char32_t) - 1})

static size_t min_size(size_t a, size_t b) { return a < b ? a : b; }
static size_t range_end(SRange r) { return r.start + r.len; }

static FishCheckText slice(FishCheckText text, size_t start, size_t len) {
    if (start >= text.len) return (FishCheckText){U"", 0};
    return (FishCheckText){text.data + start, min_size(len, text.len - start)};
}

static bool is_char(FishCheckText text, char32_t c) { return text.len == 1 && text.data[0] == c; }

static size_t find_char(FishCheckText text, char32_t c) {
    for (size_t i = 0; i < text.len; i++) if (text.data[i] == c) return i;
    return SIZE_MAX;
}

static size_t find_escape(FishCheckText text) {
    for (size_t i = 0; i + 1 < text.len; i++)
        if (text.data[i] == U'\\' && text.data[i + 1] == U'\n') return i;
    return SIZE_MAX;
}

static void append_text(FishUnescaped *out, FishCheckText text) {
    if (!text.len) return;
    array_reserve(out, out->len + text.len);
    memcpy(out->items + out->len, text.data, text.len * sizeof *text.data);
    out->len += text.len;
}

static void push_range(RangeList *list, size_t start, size_t len) {
    SRange range = {start, len};
    array_push(list, range);
}

static int compare_offsets(const void *a, const void *b) {
    size_t left = *(const size_t *)a, right = *(const size_t *)b;
    return (left > right) - (left < right);
}

static void sort_offsets(OffsetList *list) {
    if (list->len > 1) qsort(list->items, list->len, sizeof *list->items, compare_offsets);
}

static bool has_offset(const OffsetList *list, size_t offset) {
    return list->len && bsearch(&offset, list->items, list->len, sizeof *list->items, compare_offsets);
}

static int field(FishPrinter *p, int node, FishCheckRole role) {
    return fish_parse_tree_field(p->tree, node, role);
}

// fish's source_range(): the span of a node's sourced leaves, or (0, 0) if any is unsourced.
static SRange node_range(FishPrinter *p, int n) {
    FishCheckRange r;
    fish_parse_tree_range(p->tree, n, &r);
    return r;
}
static FishCheckText sub(FishPrinter *p, SRange r) { return slice(p->source, r.start, r.len); }
static size_t indent(FishPrinter *p, size_t i) {
    if (!p->source.len) return 0;
    const int v = p->indents[min_size(i, p->source.len - 1)];
    return v > 0 ? (size_t)v : 0;
}

static void leaves(FishPrinter *p, int n, RangeList *out) {
    const FishParseNode *node = &p->tree->nodes.items[n];
    if (fish_parse_is_leaf(node->kind)) {
        if (node->sourced && node->len > 0) push_range(out, node->start, node->len);
        return;
    }
    for (size_t i = 0; i < node->kids.len; i++) leaves(p, node->kids.items[i], out);
}

static void compute_gaps(FishPrinter *p) {
    RangeList toks = ARRAY_INIT;
    leaves(p, 0, &toks);
    push_range(&toks, p->source.len, 0);
    size_t prev_end = 0;
    for (size_t i = 0; i < toks.len; i++) {
        FishCheckRange t = toks.items[i];
        if (t.start >= prev_end) push_range(&p->gaps, prev_end, t.start - prev_end);
        prev_end = t.start + t.len;
    }
    array_free(&toks);
}

static void compute_multi_line_braces(FishPrinter *p) {
    for (size_t n = 0; n < p->tree->nodes.len; n++) {
        if (p->tree->nodes.items[(int)n].kind != FISH_KIND_BraceStatement) continue;
        const SRange r = node_range(p, (int)n);
        if (find_char(sub(p, r), U'\n') != SIZE_MAX) array_push(&p->multi_brace, r.start);
    }
    sort_offsets(&p->multi_brace);
}

static bool is_semi(FishPrinter *p, int semi_nl) {
    if (semi_nl < 0 || !p->tree->nodes.items[semi_nl].sourced) return false;
    return is_char(slice(p->source, p->tree->nodes.items[semi_nl].start, p->tree->nodes.items[semi_nl].len), U';');
}
static void mark_semi(FishPrinter *p, int semi_nl) {
    if (is_semi(p, semi_nl)) array_push(&p->preferred_semis, p->tree->nodes.items[semi_nl].start);
}

static void compute_preferred_semis(FishPrinter *p) {
    for (size_t i = 0; i < p->tree->nodes.len; i++) {
        const int n = (int)i;
        const FishCheckKind k = p->tree->nodes.items[n].kind;
        if (k != FISH_KIND_IfClause && k != FISH_KIND_WhileHeader) continue;
        const int cond = field(p, n, FISH_ROLE_Condition);
        const int andors = field(p, n, FISH_ROLE_AndorTail);
        const FishParseNode *tail = &p->tree->nodes.items[andors];
        if (!tail->kids.len) continue;
        mark_semi(p, field(p, cond, FISH_ROLE_SemiNl));
        for (size_t j = 0; j + 1 < tail->kids.len; j++)
            mark_semi(p, field(p, field(p, tail->kids.items[j], FISH_ROLE_Job), FISH_ROLE_SemiNl));
    }
    for (size_t i = 0; i < p->tree->nodes.len; i++) {
        const int n = (int)i;
        if (p->tree->nodes.items[n].kind != FISH_KIND_BraceStatement) continue;
        if (has_offset(&p->multi_brace, node_range(p, n).start)) continue;
        const FishParseNode *jobs = &p->tree->nodes.items[field(p, n, FISH_ROLE_Jobs)];
        for (size_t j = 0; j < jobs->kids.len; j++) mark_semi(p, field(p, jobs->kids.items[j], FISH_ROLE_SemiNl));
    }
    for (size_t i = 0; i < p->tree->nodes.len; i++) {
        const int n = (int)i;
        if (p->tree->nodes.items[n].kind != FISH_KIND_JobList) continue;
        int prev = -1;
        for (size_t j = 0; j < p->tree->nodes.items[n].kids.len; j++) {
            int job = p->tree->nodes.items[n].kids.items[j];
            const int previous = prev;
            prev = field(p, job, FISH_ROLE_SemiNl);
            const int deco = field(p, job, FISH_ROLE_Decorator);
            if (deco < 0 || previous < 0 || !is_semi(p, previous)) continue;
            const size_t ps = p->tree->nodes.items[previous].start;
            const SRange dr = node_range(p, deco);
            if (range_end(dr) < ps) continue;
            if (find_char(slice(p->source, ps, range_end(dr) - ps), U'\n') == SIZE_MAX) array_push(&p->preferred_semis, ps);
        }
    }
    sort_offsets(&p->preferred_semis);
}

static GapFlags flags_before(FishPrinter *p, int n) {
    GapFlags f = {0};
    const FishParseNode *node = &p->tree->nodes.items[n];
    switch (node->kind) {
    case FISH_KIND_Argument: case FISH_KIND_Redirection: case FISH_KIND_VariableAssignment:
        f.allow_escaped_newlines = true;
        break;
    case FISH_KIND_Token:
        if (node->tok == FISH_PTOK_AndAnd || node->tok == FISH_PTOK_OrOr || node->tok == FISH_PTOK_Pipe) {
            f.allow_escaped_newlines = true;
        } else if (node->tok == FISH_PTOK_String) {
            int parent = node->parent;
            if (p->tree->nodes.items[parent].kind != FISH_KIND_DecoratedStatement) return f;
            parent = p->tree->nodes.items[p->tree->nodes.items[parent].parent].parent;  // past the Statement
            if (parent < 0) return f;
            const FishCheckKind pk = p->tree->nodes.items[parent].kind;
            if (pk == FISH_KIND_JobPipeline || pk == FISH_KIND_JobContinuation || pk == FISH_KIND_NotStatement) {
                const int vars = field(p, parent, FISH_ROLE_Variables);
                if (vars >= 0 && p->tree->nodes.items[vars].kids.len != 0) f.allow_escaped_newlines = true;
            }
        }
        break;
    default: break;
    }
    return f;
}

static bool at_line_start(FishPrinter *p) { return !p->out.len || array_last(&p->out) == '\n'; }

static size_t backslashes_before(FishCheckText text, size_t idx) {
    size_t n = 0;
    idx = min_size(idx, text.len);
    while (idx > 0 && text.data[idx - 1] == '\\') idx--, n++;
    return n;
}

static bool has_preceding_space(FishPrinter *p) {
    long idx = (long)p->out.len - 1;
    while (idx >= 0 && p->out.items[(size_t)idx] == '\n') {
        // (fish counts these backslashes in the source text, at the output's index)
        const size_t bs = backslashes_before(p->source, (size_t)idx);
        if (bs % 2 == 0) return false;
        idx -= 1 + (long)bs;
    }
    if (idx < 0) return false;
    const size_t i = (size_t)idx;
    return p->out.items[i] == ' ' && backslashes_before(((FishCheckText){p->out.items, p->out.len}), i) % 2 == 0;
}

static void emit_space_or_indent(FishPrinter *p, GapFlags flags) {
    if (at_line_start(p)) {
        for (size_t i = 0; i < p->width * p->current_indent; i++) array_push(&p->out, U' ');
    } else if (!flags.skip_space && !has_preceding_space(p)) {
        array_push(&p->out, ' ');
    }
}

static bool emit_gap_text(FishPrinter *p, SRange range, GapFlags flags) {
    const FishCheckText gap = sub(p, range);
    size_t first = 0;
    while (first < gap.len && gap.data[first] == U' ') first++;
    if (first == gap.len) return false;
    const size_t esc = find_escape(gap);
    if (esc != SIZE_MAX) {
        const size_t comment = find_char(gap, U'#');
        if (flags.allow_escaped_newlines || (comment != SIZE_MAX && esc < comment)) {
            if (!at_line_start(p) && !has_preceding_space(p)) array_push(&p->out, ' ');
            append_text(&p->out, U32_LITERAL(U"\\\n"));
            p->current_indent = indent(p, range.start + esc + 1);
            emit_space_or_indent(p, (GapFlags){0});
        }
    }
    bool needs_nl = false;
    FishTokenizer tokenizer = fish_tokenizer(gap.data, gap.len, FISH_TOK_SHOW_COMMENTS | FISH_TOK_SHOW_BLANK_LINES);
    const FishTokenizerOps ops = {0};
    FishToken t;
    while (fish_tokenizer_next(&tokenizer, &ops, &t)) {
        const FishCheckText text = slice(gap, t.offset, t.length);
        if (needs_nl) {
            array_push(&p->out, '\n');
            needs_nl = false;
            p->mask_newline = false;
            if (is_char(text, U'\n')) continue;
        } else if (p->mask_newline) {
            if (t.type == FISH_TOKEN_End) continue;
            p->mask_newline = false;
        }
        if (t.type == FISH_TOKEN_Comment) {
            emit_space_or_indent(p, (GapFlags){0});
            append_text(&p->out, text);
            needs_nl = true;
        } else if (t.type == FISH_TOKEN_End) {
            if (is_char(text, U'\n')) {
                array_push(&p->out, '\n');
                p->mask_newline = true;
            }
        } else {
            emit_space_or_indent(p, (GapFlags){0});
            append_text(&p->out, text);
        }
    }
    if (needs_nl) array_push(&p->out, '\n');
    return needs_nl;
}

static SRange gap_text_to(FishPrinter *p, size_t end) {
    size_t low = 0, high = p->gaps.len;
    while (low < high) {
        size_t mid = low + (high - low) / 2;
        if (range_end(p->gaps.items[mid]) < end) low = mid + 1;
        else high = mid;
    }
    if (low < p->gaps.len && range_end(p->gaps.items[low]) == end) return p->gaps.items[low];
    return (FishCheckRange){0};
}

static bool range_contained_error(FishPrinter *p, SRange r) {
    const FishParseRanges *errors = &p->tree->errors;
    for (size_t i = 1; i < errors->len; i++)
        if (range_end(errors->items[i - 1]) > errors->items[i].start) return false;
    for (size_t i = 0; i < errors->len; i++)
        if (range_end(errors->items[i]) >= r.start) return true;
    return false;
}

static bool emit_gap_text_before(FishPrinter *p, SRange r, GapFlags flags) {
    bool added = false;
    const SRange range = gap_text_to(p, r.start);
    if (range.len > 0) {
        if (range.start < p->source.len) p->current_indent = indent(p, range.start);
        if (range_contained_error(p, range)) append_text(&p->out, sub(p, range));
        else added = emit_gap_text(p, range, flags);
    }
    p->mask_newline = false;
    return added;
}

static void emit_text(FishPrinter *p, SRange r, GapFlags flags) {
    emit_gap_text_before(p, r, flags);
    p->current_indent = indent(p, r.start);
    if (r.len > 0) {
        emit_space_or_indent(p, flags);
        const FishCheckText input = sub(p, r);
        if (fish_format_bare_word(input.data, input.len, &p->bare_word))
            append_text(&p->out, (FishCheckText){p->bare_word.items, p->bare_word.len});
        else
            append_text(&p->out, input);
    }
}

static void emit_node_text(FishPrinter *p, int n) {
    SRange r = node_range(p, n);
    const FishCheckText s = sub(p, r);
    const bool esc_nl = s.len >= 2 && s.data[s.len - 2] == '\\' && s.data[s.len - 1] == '\n';
    if (esc_nl) r.len -= 2;
    emit_text(p, r, flags_before(p, n));
    if (esc_nl) {
        append_text(&p->out, U32_LITERAL(U" \\\n"));
        p->current_indent += 1;
        emit_space_or_indent(p, (GapFlags){0});
        p->current_indent -= 1;
    }
}

static void visit_semi_nl(FishPrinter *p, int n) {
    const SRange r = node_range(p, n);
    const bool prefer_semi =
        r.len > 0 && has_offset(&p->preferred_semis, r.start);
    emit_gap_text_before(p, r, flags_before(p, n));
    if (!at_line_start(p)) array_push(&p->out, prefer_semi ? ';' : '\n');
}

static bool is_multi_line_brace(FishPrinter *p, int n) {
    const int parent = p->tree->nodes.items[n].parent;
    if (p->tree->nodes.items[parent].kind != FISH_KIND_BraceStatement) return false;
    return has_offset(&p->multi_brace, node_range(p, parent).start);
}

static bool brace_is_continuation(FishPrinter *p, int n) {
    const int brace = p->tree->nodes.items[n].parent;
    if (p->tree->nodes.items[brace].kind != FISH_KIND_BraceStatement) return false;
    const int st = p->tree->nodes.items[brace].parent;
    if (st < 0 || p->tree->nodes.items[st].kind != FISH_KIND_Statement) return false;
    const int parent = p->tree->nodes.items[st].parent;
    if (p->tree->nodes.items[parent].kind == FISH_KIND_NotStatement) return true;
    if (p->tree->nodes.items[parent].kind != FISH_KIND_JobPipeline) return false;
    if (field(p, parent, FISH_ROLE_Time) >= 0) return true;
    const int conj = p->tree->nodes.items[parent].parent;
    if (p->tree->nodes.items[conj].kind != FISH_KIND_JobConjunction) return false;
    if (field(p, conj, FISH_ROLE_Decorator) >= 0) return true;
    const FishCheckKind ck = p->tree->nodes.items[p->tree->nodes.items[conj].parent].kind;
    return ck == FISH_KIND_IfClause || ck == FISH_KIND_WhileHeader;
}

static void visit_left_brace(FishPrinter *p, int n) {
    const SRange r = node_range(p, n);
    const GapFlags flags = flags_before(p, n);
    emit_gap_text_before(p, r, flags);
    if (is_multi_line_brace(p, n) && !at_line_start(p) && !brace_is_continuation(p, n)) array_push(&p->out, '\n');
    p->current_indent = indent(p, r.start);
    emit_space_or_indent(p, flags);
    array_push(&p->out, '{');
}

static void visit_right_brace(FishPrinter *p, int n) {
    const SRange r = node_range(p, n);
    const GapFlags flags = flags_before(p, n);
    emit_gap_text_before(p, r, flags);
    if (is_multi_line_brace(p, n)) {
        p->current_indent = indent(p, r.start);
        if (!at_line_start(p)) array_push(&p->out, '\n');
        emit_space_or_indent(p, flags);
        array_push(&p->out, '}');
    } else {
        emit_node_text(p, n);
    }
}

static void visit_redirection(FishPrinter *p, int n) {
    const int oper = field(p, n, FISH_ROLE_Oper);
    if (oper < 0 || !p->tree->nodes.items[oper].sourced) return;
    emit_text(p, (SRange){p->tree->nodes.items[oper].start, p->tree->nodes.items[oper].len}, (GapFlags){0});
    const int target = field(p, n, FISH_ROLE_Target);
    if (target < 0 || !p->tree->nodes.items[target].sourced) return;
    GapFlags f = {0};
    f.skip_space = true;
    emit_text(p, (SRange){p->tree->nodes.items[target].start, p->tree->nodes.items[target].len}, f);
}

static void visit_maybe_newlines(FishPrinter *p, int n) {
    const FishParseNode *node = &p->tree->nodes.items[n];
    if (!node->sourced || node->len == 0) return;
    const SRange r = {node->start, node->len};
    const GapFlags flags = flags_before(p, n);
    p->current_indent = indent(p, r.start);
    const bool added = emit_gap_text_before(p, r, flags);
    SRange g = r;
    if (added && g.len > 0 && p->source.data[g.start] == '\n') g.start += 1;
    if (range_end(g) > p->source.len) g.len = p->source.len - min_size(g.start, p->source.len);
    emit_gap_text(p, g, flags);
}

static void visit_begin_header(FishPrinter *p, int n) {
    emit_node_text(p, field(p, n, FISH_ROLE_Kw));
    const int semi = field(p, n, FISH_ROLE_SemiNl);
    if (semi >= 0) visit_semi_nl(p, semi);
    if (!at_line_start(p)) array_push(&p->out, '\n');
}

static void traverse(FishPrinter *p, int n) {
    const FishParseNode *node = &p->tree->nodes.items[n];
    switch (node->kind) {
    case FISH_KIND_Keyword: emit_node_text(p, n); return;
    case FISH_KIND_Token:
        if (node->tok == FISH_PTOK_End) visit_semi_nl(p, n);
        else if (node->tok == FISH_PTOK_LeftBrace) visit_left_brace(p, n);
        else if (node->tok == FISH_PTOK_RightBrace) visit_right_brace(p, n);
        else emit_node_text(p, n);
        return;
    case FISH_KIND_Argument: case FISH_KIND_VariableAssignment: emit_node_text(p, n); return;
    case FISH_KIND_Redirection: visit_redirection(p, n); return;
    case FISH_KIND_MaybeNewlines: visit_maybe_newlines(p, n); return;
    case FISH_KIND_BeginHeader: visit_begin_header(p, n); return;
    default: break;
    }
    for (size_t i = 0; i < node->kids.len; i++) traverse(p, node->kids.items[i]);
}

static void decode_codepoint(void *ctx, char32_t cp, size_t byte) {
    (void)byte;
    FishUnescaped *text = ctx;
    array_push(text, cp);
}

FishFormatResult fish_format(StrView input, int indent_width) {
    FishFormatResult result = {0};
    FishUnescaped source = ARRAY_INIT;
    fish_decode_utf8(input, decode_codepoint, &source);
    FishParseTree tree = {0};
    const FishParseFlags flags = {
        .continue_after_error = true, .include_comments = true, .leave_unterminated = true,
    };
    fish_parse(source.items, source.len, flags, &tree);
    if (tree.nodes.len == 1 && tree.parse_errors.len && tree.parse_errors.items[0].start == 0 &&
        strstr(str_cstr(&tree.parse_errors.items[0].text), "too deep")) {
        result.error = str_from(str_view(&tree.parse_errors.items[0].text));
    } else {
        ARRAY(int) indents = ARRAY_INIT;
        if (source.len) array_reserve(&indents, source.len);
        fish_format_indents(source.items, source.len, indents.items);
        FishPrinter printer = {
            .source = {source.items, source.len}, .tree = &tree, .indents = indents.items,
            .width = indent_width > 0 ? (size_t)indent_width : 4, .mask_newline = true,
        };
        compute_gaps(&printer);
        compute_multi_line_braces(&printer);
        compute_preferred_semis(&printer);
        traverse(&printer, 0);
        emit_gap_text_before(&printer, (SRange){source.len, 0}, (GapFlags){0});
        while (printer.out.len && at_line_start(&printer)) printer.out.len--;
        array_push(&printer.out, U'\n');

        result.ok = fish_format_same_words(source.items, source.len, printer.out.items,
                                           printer.out.len, &result.error_line);
        if (result.ok) result.text = fish_validation_encode(printer.out.items, printer.out.len);
        else result.error = str_from_cstr("formatting would change the meaning of the code here; left as it is");
        array_free(&indents);
        array_free(&printer.gaps);
        array_free(&printer.multi_brace);
        array_free(&printer.preferred_semis);
        fish_unescaped_free(&printer.out);
        fish_unescaped_free(&printer.bare_word);
    }
    if (!result.ok) result.text = str_from(input);
    fish_parse_tree_free(&tree);
    fish_unescaped_free(&source);
    return result;
}

void fish_format_result_free(FishFormatResult *result) {
    str_free(&result->text);
    str_free(&result->error);
}
