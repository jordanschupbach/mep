#include "c_format_line_runtime.h"

#include "base/map.h"
#include "base/mem.h"
#include "c_format_line_layout.h"
#include "c_format_line_search.h"

typedef struct LineFormatter {
    CFmtContinuation continuation;
    StrMap penalties;
} LineFormatter;

typedef struct SearchState {
    CFmtContinuationState continuation;
    struct SearchState *left, *right;
    unsigned height;
} SearchState;

typedef struct SearchContext {
    LineFormatter *formatter;
    Arena arena;
    ARRAY(SearchState *) states;
    SearchState *visited;
} SearchContext;

static unsigned format_lines(LineFormatter *formatter, const CFmtLayoutLines *lines, bool dry_run, int additional_indent);
static unsigned format_line(LineFormatter *formatter, const CFmtAnnotatedLineFields *line, unsigned indent,
                            bool search, bool dry_run);

static CFmtJoinLine describe_line(const void *opaque, size_t index) {
    const CFmtAnnotatedLineFields *line = ((const CFmtLayoutLines *)opaque)->items[index];
    return (CFmtJoinLine){line->First, line->Last, line->Type, line->Level,
                         line->InPPDirective, line->InMacroBody, line->IsContinuation};
}

static CFmtJoinToken describe_token(const void *opaque) {
    const CFmtTokenFields *token = opaque;
    return (CFmtJoinToken){
        token->Next, token->Previous, token->Kind, token->Type, (CFmtBraceKind)token->BlockKind, token->TokenText,
        token->TotalLength, token->SpacesRequiredBefore, token->MustBreakBefore, token->HasUnescapedNewline,
        token->IsFirst, token->OriginalColumn, token->NewlinesBefore, token->Newlines,
        token->HasIdentifierInfo ? token->PPKind : CFMT_PP_none,
    };
}

static void finalize(void *opaque) {
    ((CFmtTokenFields *)opaque)->Finalized = true;
}

static void empty_block(void *opaque, unsigned spaces) {
    CFmtTokenFields *token = opaque;
    token->SpacesRequiredBefore = spaces;
    token->CanBreakBefore = true;
}

static void link_tokens(void *left, void *right) {
    CFmtTokenFields *a = left, *b = right;
    a->Next = b;
    b->Previous = a;
    b->CanBreakBefore = true;
}

static void set_total(void *opaque, unsigned total) {
    ((CFmtTokenFields *)opaque)->TotalLength = total;
}

static void set_last(const void *opaque, size_t index, void *last) {
    ((const CFmtLayoutLines *)opaque)->items[index]->Last = last;
}

static CFmtJoinRules join_rules(const CFmtStyle *style, const CFmtLayoutLines *lines) {
    return (CFmtJoinRules){
        lines, lines->len, describe_line, describe_token, empty_block, link_tokens, set_total, set_last,
        style->ColumnLimit, style->AllowShortFunctionsOnASingleLine == CFMT_SHORT_FUNCTION_ALL,
        style->AllowShortFunctionsOnASingleLine >= CFMT_SHORT_FUNCTION_EMPTY,
        style->AllowShortBlocksOnASingleLine != CFMT_SHORT_BLOCK_NEVER,
        style->AllowShortBlocksOnASingleLine == CFMT_SHORT_BLOCK_ALWAYS,
        style->AllowShortIfStatementsOnASingleLine, style->AllowShortLoopsOnASingleLine,
        style->AllowShortCaseLabelsOnASingleLine, style->AllowShortEnumsOnASingleLine,
        style->BraceWrappingSplitEmptyRecord, style->BraceWrappingSplitEmptyFunction, style->BraceWrappingAfterFunction,
    };
}

static bool format_children(LineFormatter *formatter, CFmtContinuationState *state, bool newline,
                            bool search, bool dry_run, unsigned *penalty) {
    const CFmtTokenFields *previous = state->next->Previous;
    const CFmtTokenFields *brace = previous;
    while (brace && brace->Kind == CFMT_TOK_comment) brace = brace->Previous;
    if (!previous->Children.len || !brace || brace->Kind != CFMT_TOK_l_brace || brace->BlockKind != CFMT_BRACE_BLOCK)
        return true;
    const CFmtAnnotatedLineFields *child = previous->Children.items[0];
    const CFmtTokenFields *last = child->Last;
    bool trailing = last->Kind == CFMT_TOK_comment &&
                    (last->Type == CFMT_TT_LineComment || !last->Next || last->Next->NewlinesBefore > 0);
    const CFmtStyle *style = formatter->continuation.style;
    CFmtChildEdit edit = cfmt_line_child_edit((CFmtChildLayout){
        state->fields.Column, style->ColumnLimit, last->TotalLength, child->Level,
        newline ? array_last(&state->stack).Indent : 0, style->IndentWidth, previous->Children.len,
        newline, child->First->MustBreakBefore, previous->Kind == CFMT_TOK_comment, trailing,
    });
    if (edit.action == CFMT_CHILD_BLOCK) {
        *penalty += format_lines(formatter, &previous->Children, dry_run, edit.additional_indent);
        return true;
    }
    if (edit.action == CFMT_CHILD_REJECT) return false;
    if (!dry_run)
        cfmt_whitespace_replace(formatter->continuation.whitespace, child->First, 0, 1, state->fields.Column,
                                false, state->line->InPPDirective);
    *penalty += format_line(formatter, child, edit.inline_indent, search, dry_run);
    if (!dry_run) cfmt_line_finalize(describe_token, finalize, child->First);
    state->fields.Column = edit.inline_indent + child->Last->TotalLength;
    return true;
}

static int state_compare(const CFmtContinuationState *left, const CFmtContinuationState *right) {
    if (left->next != right->next) return (uintptr_t)left->next < (uintptr_t)right->next ? -1 : 1;
    if (cfmt_indent_state_less(&left->fields, &right->fields, &left->stack, &right->stack)) return -1;
    if (cfmt_indent_state_less(&right->fields, &left->fields, &right->stack, &left->stack)) return 1;
    return 0;
}

static unsigned height(const SearchState *node) {
    return node ? node->height : 0;
}

static void fix_height(SearchState *node) {
    unsigned left = height(node->left), right = height(node->right);
    node->height = 1 + (left > right ? left : right);
}

static SearchState *rotate_left(SearchState *node) {
    SearchState *root = node->right;
    node->right = root->left;
    root->left = node;
    fix_height(node);
    fix_height(root);
    return root;
}

static SearchState *rotate_right(SearchState *node) {
    SearchState *root = node->left;
    node->left = root->right;
    root->right = node;
    fix_height(node);
    fix_height(root);
    return root;
}

static SearchState *insert_state(SearchState *root, SearchState *node, bool *inserted) {
    if (!root) {
        *inserted = true;
        node->height = 1;
        return node;
    }
    int order = state_compare(&node->continuation, &root->continuation);
    if (!order) return root;
    if (order < 0) root->left = insert_state(root->left, node, inserted);
    else root->right = insert_state(root->right, node, inserted);
    if (!*inserted) return root;

    fix_height(root);
    unsigned left = height(root->left), right = height(root->right);
    if (left > right + 1) {
        if (height(root->left->right) > height(root->left->left)) root->left = rotate_left(root->left);
        return rotate_right(root);
    }
    if (right > left + 1) {
        if (height(root->right->left) > height(root->right->right)) root->right = rotate_right(root->right);
        return rotate_left(root);
    }
    return root;
}

static void *clone(void *opaque, const void *state) {
    SearchContext *context = opaque;
    SearchState *clone = arena_calloc(&context->arena, 1, sizeof *clone);
    cfmt_continuation_copy(&clone->continuation, state);
    array_push(&context->states, clone);
    return &clone->continuation;
}

static CFmtSearchDecision decision(const void *opaque) {
    const CFmtContinuationState *state = opaque;
    if (!state->next) return CFMT_SEARCH_DONE;
    if (state->next->Decision == CFMT_TOKEN_CONTINUE) return CFMT_SEARCH_CONTINUE;
    if (state->next->Decision == CFMT_TOKEN_BREAK) return CFMT_SEARCH_BREAK;
    return CFMT_SEARCH_EITHER;
}

static bool visit(void *opaque, void *candidate, bool ignore_stack) {
    SearchContext *context = opaque;
    // Search states are the first member of arena-allocated tree nodes.
    SearchState *node = candidate;
    if (ignore_stack) node->continuation.fields.IgnoreStackForComparison = true;
    // Once stack comparison is disabled, matching scalar keys form one
    // contiguous group. A new stack-agnostic key is inserted only for an empty group.
    bool inserted = false;
    context->visited = insert_state(context->visited, node, &inserted);
    return inserted;
}

static bool can_move(void *opaque, const void *candidate, bool newline) {
    const SearchContext *context = opaque;
    return newline ? cfmt_continuation_can_break(candidate)
                   : !cfmt_continuation_must_break(&context->formatter->continuation, candidate);
}

static bool advance(void *opaque, void *candidate, bool newline, bool trial, unsigned *penalty) {
    SearchContext *context = opaque;
    LineFormatter *formatter = context->formatter;
    if (!format_children(formatter, candidate, newline, true, trial, penalty) && trial) return false;
    *penalty += cfmt_continuation_add(&formatter->continuation, candidate, newline, trial, 0);
    return true;
}

static unsigned format_line(LineFormatter *formatter, const CFmtAnnotatedLineFields *line, unsigned indent,
                            bool search, bool dry_run) {
    CFmtContinuationState state = cfmt_continuation_initial(&formatter->continuation, indent, 0, line, dry_run);
    unsigned penalty = 0;
    if (search) {
        if (line->Type == CFMT_LINE_OBJC_METHOD) array_last(&state.stack).BreakBeforeParameter = true;
        SearchContext context = {.formatter = formatter};
        arena_init(&context.arena);
        const CFmtLineSearch options = {&context, clone, decision, visit, can_move, advance};
        penalty = cfmt_search_line(&options, &state, dry_run);
        for (size_t i = 0; i < context.states.len; ++i)
            cfmt_continuation_free(&context.states.items[i]->continuation);
        array_free(&context.states);
        arena_free(&context.arena);
    } else {
        while (state.next) {
            format_children(formatter, &state, false, false, dry_run, &penalty);
            cfmt_continuation_add(&formatter->continuation, &state, state.next->MustBreakBefore, dry_run, 0);
        }
    }
    cfmt_continuation_free(&state);
    return penalty;
}

static void edit_first(void *opaque, void *value, CFmtFirstTokenEdit edit) {
    LineFormatter *formatter = opaque;
    CFmtTokenFields *token = value;
    token->Newlines = edit.cached_newlines;
    cfmt_whitespace_replace(formatter->continuation.whitespace, token, edit.newlines, edit.indent, edit.indent,
                            false, edit.continues_directive);
}

static void preserve(void *opaque, void *token, bool directive) {
    LineFormatter *formatter = opaque;
    cfmt_whitespace_preserve(formatter->continuation.whitespace, token, directive);
}

static unsigned format_index(void *opaque, const void *lines, size_t index, unsigned indent,
                             bool search, bool dry_run) {
    return format_line(opaque, ((const CFmtLayoutLines *)lines)->items[index], indent, search, dry_run);
}

static unsigned format_lines(LineFormatter *formatter, const CFmtLayoutLines *lines, bool dry_run, int additional_indent) {
    uintptr_t key[] = {(uintptr_t)lines, (uintptr_t)(intptr_t)additional_indent};
    StrView bytes = {(const char *)key, sizeof key};
    if (dry_run) {
        const unsigned *cached = strmap_get(&formatter->penalties, bytes);
        if (cached) return *cached;
    }
    const CFmtStyle *style = formatter->continuation.style;
    const CFmtJoinRules rules = join_rules(style, lines);
    const CFmtLinePass pass = {
        formatter, &rules, style->IndentWidth, style->ContinuationIndentWidth, style->MaxEmptyLinesToKeep,
        style->KeepEmptyLinesAtStartOfBlock, edit_first, preserve, finalize, format_index,
    };
    unsigned penalty = cfmt_format_line_pass(&pass, dry_run, additional_indent);
    *(unsigned *)strmap_put(&formatter->penalties, bytes, NULL) = penalty;
    return penalty;
}

unsigned cfmt_format_layout_lines(const CFmtLayoutLines *lines, StrView source, const CFmtStyle *style,
                                  CFmtWhitespaceRuntime *whitespace) {
    LineFormatter formatter = {.continuation = {source, style, whitespace}};
    strmap_init(&formatter.penalties, sizeof(unsigned));
    unsigned penalty = format_lines(&formatter, lines, false, 0);
    strmap_free(&formatter.penalties);
    return penalty;
}
