#include "fish_format_indent.h"

#include "fish_parse_tree.h"
#include "fish_tokenizer.h"

typedef struct FishIndent {
    const FishParseTree *tree;
    const char32_t *text;
    size_t len;
    int *indents;
    size_t last_leaf_end;
    int last_indent, indent, depth;
    bool unclosed;
    ARRAY(size_t) continuations;
} FishIndent;

static void compute_indents(const char32_t *text, size_t len, int *indents, int initial, int depth);

static size_t find_char(const char32_t *text, size_t start, size_t end, char32_t value) {
    for (size_t i = start; i < end; i++) if (text[i] == value) return i;
    return SIZE_MAX;
}

static void fill(FishIndent *state, size_t first, size_t end, int indent) {
    for (size_t i = first; i < end && i < state->len; i++) state->indents[i] = indent;
}

static bool has_newline(const FishIndent *state, int index) {
    if (index < 0) return false;
    const FishParseNode *node = &state->tree->nodes.items[index];
    return node->sourced && find_char(state->text, node->start, node->start + node->len, U'\n') != SIZE_MAX;
}

static void record_continuations(FishIndent *state, size_t offset) {
    size_t start = state->last_leaf_end;
    if (offset <= start) return;

    size_t escape = start;
    while (escape + 1 < offset && !(state->text[escape] == U'\\' && state->text[escape + 1] == U'\n'))
        escape++;
    if (escape + 1 >= offset || find_char(state->text, start, escape, U'#') != SIZE_MAX) return;

    for (size_t newline = escape + 1; newline != SIZE_MAX;
         newline = find_char(state->text, newline + 1, offset, U'\n')) {
        array_push(&state->continuations, newline);
    }
}

typedef struct FishIndentQuote {
    FishIndent *state;
    size_t start, done;
    bool quoted;
} FishIndentQuote;

static void on_quote(void *ctx, size_t offset) {
    FishIndentQuote *quote = ctx;
    FishIndent *state = quote->state;
    if (!quote->quoted) {
        fill(state, quote->done, quote->start + offset + 1, state->indent);
        quote->done = quote->start + offset + 1;
    } else {
        size_t end = quote->start + offset;
        size_t newline = find_char(state->text, quote->start, end, U'\n');
        fill(state, quote->start, newline == SIZE_MAX ? end : newline, state->indent);
        quote->done = end;
    }
    quote->quoted = !quote->quoted;
}

static void indent_string_part(FishIndent *state, size_t start, size_t end, bool in_double_quote) {
    bool quoted = false;
    if (in_double_quote) {
        size_t close = fish_quote_end(state->text, state->len, start, U'"');
        if (close != SIZE_MAX) start = close + 1;
        else quoted = true;
    }

    FishIndentQuote quote = {state, start, start, quoted};
    if (!quoted && start <= end) {
        FishTokenizer tokenizer = fish_tokenizer(state->text + start, end - start, FISH_TOK_ACCEPT_UNFINISHED);
        const FishTokenizerOps ops = {.quote = on_quote, .ctx = &quote};
        FishToken token;
        while (fish_tokenizer_next(&tokenizer, &ops, &token)) {}
    }
    if (!quote.quoted) fill(state, quote.done, end, state->indent);
    else state->unclosed = true;
}

static void indent_leaf(FishIndent *state, size_t start, size_t len) {
    enum { MAX_SUBSTITUTION_DEPTH = 100 };
    const char32_t *text = state->text + start;
    if (find_char(text, 0, len, U'(') != SIZE_MAX && find_char(text, 0, len, U'\n') == SIZE_MAX) {
        fill(state, start, start + len, state->indent);
        return;
    }

    size_t done = start, cursor = 0;
    bool in_double_quote = false;
    bool was_in_double_quote;
    for (;;) {
        was_in_double_quote = in_double_quote;
        FishCmdsub sub;
        if (fish_locate_cmdsub(text, len, &cursor, true, &in_double_quote, NULL, &sub) != 1) break;
        size_t command_start = start + sub.start + 1;
        size_t command_end = start + sub.end - sub.num_closing;
        indent_string_part(state, done, command_start, was_in_double_quote);
        if (state->depth < MAX_SUBSTITUTION_DEPTH) {
            compute_indents(state->text + command_start, command_end - command_start,
                            state->indents + command_start, state->indent + 1, state->depth + 1);
        } else {
            fill(state, command_start, command_end, state->indent + 1);
        }
        done = command_end;
        if (!sub.num_closing) state->unclosed = true;
    }
    indent_string_part(state, done, start + len, was_in_double_quote);
}

static void visit(FishIndent *state, int index) {
    const FishParseNode *nodes = state->tree->nodes.items;
    const FishParseNode *node = &nodes[index];
    int inc = 0, dec = 0;
    switch (node->kind) {
    case FISH_KIND_JobList:
    case FISH_KIND_AndorJobList:
        inc = dec = 1;
        break;
    case FISH_KIND_JobConjunction: {
        FishCheckKind parent = nodes[node->parent].kind;
        if (parent == FISH_KIND_IfClause || parent == FISH_KIND_WhileHeader) inc = dec = 1;
        break;
    }
    case FISH_KIND_JobContinuation:
    case FISH_KIND_JobConjunctionContinuation:
        if (has_newline(state, fish_parse_tree_field(state->tree, index, FISH_ROLE_Newlines))) inc = dec = 1;
        break;
    case FISH_KIND_CaseItemList: {
        int end = fish_parse_tree_field(state->tree, node->parent, FISH_ROLE_End);
        inc = 1;
        dec = end >= 0 && nodes[end].sourced;
        break;
    }
    case FISH_KIND_Token:
        if (nodes[node->parent].kind == FISH_KIND_BeginHeader && node->tok == FISH_PTOK_End &&
            node->sourced && node->len == 1 && state->text[node->start] == U'\n')
            inc = dec = 1;
        break;
    default:
        break;
    }

    size_t len = fish_parse_is_leaf(node->kind) && node->sourced ? node->len : 0;
    if (len) {
        record_continuations(state, node->start);
        fill(state, state->last_leaf_end, node->start, state->last_indent);
    }
    state->indent += inc;
    if (inc) state->last_indent = state->indent;
    if (len) {
        size_t first = node->start;
        while (first && state->text[first - 1] == U' ') first--;
        fill(state, first, node->start, state->indent);
        indent_leaf(state, node->start, len);
        state->last_leaf_end = node->start + len;
        state->last_indent = state->indent;
    }
    for (size_t i = 0; i < node->kids.len; i++) visit(state, node->kids.items[i]);
    state->indent -= dec;
}

static void compute_indents(const char32_t *text, size_t len, int *indents, int initial, int depth) {
    if (len) memset(indents, 0, len * sizeof *indents);
    if (find_char(text, 0, len, U'\n') == SIZE_MAX) return;

    const FishParseFlags flags = {
        .continue_after_error = true, .include_comments = true,
        .accept_incomplete_tokens = true, .leave_unterminated = true,
    };
    FishParseTree tree = {0};
    fish_parse(text, len, flags, &tree);
    FishIndent state = {
        .tree = &tree, .text = text, .len = len, .indents = indents,
        .last_indent = initial - 1, .indent = initial - 1, .depth = depth,
    };
    visit(&state, 0);
    record_continuations(&state, len);
    fill(&state, state.last_leaf_end, len, state.last_indent);
    int next_indent = state.last_indent;
    for (size_t i = len; i != 0;) {
        i--;
        if (text[i] == U'\n') {
            bool empty_middle = i + 1 < len && text[i + 1] == U'\n';
            bool trailing_unclosed = i + 1 == len && state.unclosed;
            if (!empty_middle && !trailing_unclosed) indents[i] = next_indent;
        } else {
            next_indent = indents[i];
        }
    }
    for (size_t j = 0; j < state.continuations.len; j++) {
        size_t i = state.continuations.items[j];
        do { indents[i++]++; } while (i < len && text[i] != U'\n');
    }
    array_free(&state.continuations);
    fish_parse_tree_free(&tree);
}

void fish_format_indents(const char32_t *text, size_t len, int *indents) {
    compute_indents(text, len, indents, 0, 0);
}
