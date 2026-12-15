#include "gap_lsp_queries.h"
#include "gap_lsp_names.h"
#include "gap_lsp_source.h"

#include <stdlib.h>

typedef ARRAY(GapNativeFold) GapFoldList;

static bool foldable(GapNodeKind kind) {
    switch (kind) {
    case GAP_NODE_Function: case GAP_NODE_If: case GAP_NODE_For: case GAP_NODE_While:
    case GAP_NODE_Repeat: case GAP_NODE_Atomic: case GAP_NODE_Rec: case GAP_NODE_List:
    case GAP_NODE_Elif: case GAP_NODE_Else:
        return true;
    default:
        return false;
    }
}

static int compare_folds(const void *left, const void *right) {
    const GapNativeFold *a = left, *b = right;
    if (a->start != b->start) return a->start < b->start ? -1 : 1;
    return (a->end < b->end) - (a->end > b->end);
}

static bool comment_only(const GapScanner *scanner, const GapScanComment *comment) {
    if (comment->line < 0 || (size_t)comment->line >= scanner->line_starts.len || comment->col < 0) return false;
    size_t from = scanner->line_starts.items[comment->line];
    for (size_t i = from; i < comment->begin; i++) {
        char c = scanner->text.ptr[i];
        if (c != ' ' && c != '\t') return false;
    }
    return true;
}

static void fold_comments(const GapCursor *cursor, GapFoldList *folds) {
    int first = -1, previous = -2;
    for (size_t i = 0; i < cursor->comments.len; i++) {
        const GapScanComment *comment = &cursor->comments.items[i];
        if (!comment_only(&cursor->scanner, comment)) continue;
        if (comment->line != previous + 1) {
            if (first >= 0 && previous > first) {
                GapNativeFold fold = {first, previous, true};
                array_push(folds, fold);
            }
            first = comment->line;
        }
        previous = comment->line;
    }
    if (first >= 0 && previous > first) {
        GapNativeFold fold = {first, previous, true};
        array_push(folds, fold);
    }
}

void gap_lsp_folds(const GapNativeParse *parse, void (*emit)(void *ctx, GapNativeFold fold), void *ctx) {
    GapFoldList folds = ARRAY_INIT;
    const GapNode *nodes = parse->tree.nodes.items;
    const GapScanToken *tokens = parse->cursor.tokens.items;
    for (size_t i = 1; i < parse->tree.nodes.len; i++) {
        const GapNode *node = &nodes[i];
        if (!foldable(node->kind) || node->first < 0 || node->last < node->first ||
            (size_t)node->last >= parse->cursor.tokens.len) continue;
        int start = tokens[node->first].line;
        int end = tokens[node->last].line;
        if (node->kind == GAP_NODE_Elif || node->kind == GAP_NODE_Else) {
            size_t next = (size_t)node->last + 1;
            if (next < parse->cursor.tokens.len) end = tokens[next].line - 1;
        } else if (node->kind == GAP_NODE_If && node->split > 0 && (size_t)node->split < node->kids.len) {
            const GapNode *branch = &nodes[node->kids.items[node->split]];
            if (branch->first >= 0) end = tokens[branch->first].line - 1;
        }
        if (end > start) {
            GapNativeFold fold = {start, end, false};
            array_push(&folds, fold);
        }
    }
    fold_comments(&parse->cursor, &folds);
    if (folds.len > 1) qsort(folds.items, folds.len, sizeof(*folds.items), compare_folds);
    for (size_t i = 0; i < folds.len; i++) emit(ctx, folds.items[i]);
    array_free(&folds);
}

bool gap_lsp_call_site(const GapCursor *cursor, uint32_t offset, StrView *name, int *commas) {
    const GapScanToken *tokens = cursor->tokens.items;
    size_t i = cursor->tokens.len;
    while (i && (tokens[i - 1].kind == GAP_TOKEN_Eof || tokens[i - 1].begin >= offset)) i--;
    int depth = 0, count = 0;
    while (i) {
        GapTokenKind kind = tokens[--i].kind;
        switch (kind) {
        case GAP_TOKEN_RParen: case GAP_TOKEN_RBracket: case GAP_TOKEN_RBrace:
            depth++;
            break;
        case GAP_TOKEN_LParen: case GAP_TOKEN_LBracket: case GAP_TOKEN_LBrace: case GAP_TOKEN_BangBracket:
            if (depth == 0) {
                if (kind != GAP_TOKEN_LParen || !i || tokens[i - 1].kind != GAP_TOKEN_Ident) return false;
                *name = str_view(&tokens[i - 1].name);
                *commas = count;
                return true;
            }
            depth--;
            break;
        case GAP_TOKEN_Comma:
            if (depth == 0) count++;
            break;
        case GAP_TOKEN_Semi: case GAP_TOKEN_Then: case GAP_TOKEN_Do: case GAP_TOKEN_End:
        case GAP_TOKEN_Local: case GAP_TOKEN_Colon:
            if (!depth) return false;
            break;
        default:
            break;
        }
    }
    return false;
}

Str gap_lsp_param_list(const GapNativeParse *parse, int function) {
    const GapNode *nodes = parse->tree.nodes.items;
    const GapScanToken *tokens = parse->cursor.tokens.items;
    const GapNode *fn = &nodes[function];
    Str result = {0};
    if (!fn->kids.len || nodes[fn->kids.items[0]].kind != GAP_NODE_Params) return result;
    const GapNode *params = &nodes[fn->kids.items[0]];
    for (size_t i = 0; i < params->kids.len; i++) {
        const GapNode *param = &nodes[params->kids.items[i]];
        if (param->tok < 0) continue;
        if (result.len) str_append(&result, SV_LIT(", "));
        if (param->qualifier >= 0) {
            str_append(&result, str_view(&tokens[param->qualifier].name));
            str_push(&result, ' ');
        }
        StrView name = str_view(&tokens[param->tok].name);
        str_append(&result, name);
        if (param->variadic && !sv_eq(name, SV_LIT("arg"))) str_append(&result, SV_LIT("..."));
    }
    return result;
}

StrView gap_lsp_signature_args(const GapVocabEntry *const *forms, size_t count, int commas) {
    StrView best = {0};
    size_t arity = 0;
    for (size_t i = 0; i < count; i++) {
        StrView rest = sv_from_cstr(forms[i]->args), args;
        while (sv_split_next(&rest, '|', &args)) {
            size_t n = args.len ? 1 : 0;
            for (size_t c = 0; c < args.len; c++) {
                if (args.ptr[c] == ',') n++;
            }
            if (!best.ptr || (arity <= (size_t)commas && n > arity)) {
                best = args;
                arity = n;
            }
        }
    }
    return best;
}

GapNativeSignature gap_lsp_signature(StrView name, StrView args, int commas) {
    GapNativeSignature result = {.label = str_from(name)};
    str_append(&result.label, SV_LIT("( "));
    str_append(&result.label, args);
    str_append(&result.label, SV_LIT(" )"));
    size_t start = 0;
    for (size_t i = 0; i <= args.len; i++) {
        if (i < args.len && args.ptr[i] != ',' && args.ptr[i] != '[' && args.ptr[i] != ']') continue;
        size_t end = i;
        while (start < end && args.ptr[start] == ' ') start++;
        while (end > start && args.ptr[end - 1] == ' ') end--;
        if (end > start) strlist_push(&result.params, sv_sub(args, start, end - start));
        start = i + 1;
    }
    int max = result.params.len ? (int)(result.params.len - 1) : 0;
    result.active_param = commas < max ? commas : max;
    return result;
}

void gap_lsp_signature_free(GapNativeSignature *signature) {
    str_free(&signature->label);
    str_free(&signature->documentation);
    strlist_free(&signature->params);
    *signature = (GapNativeSignature){0};
}

typedef struct TokenScope {
    ARRAY(StrView) names;
    bool lambda;
    int depth;
} TokenScope;

typedef ARRAY(TokenScope) TokenScopes;

static void pop_scope(TokenScopes *scopes) {
    array_free(&array_last(scopes).names);
    scopes->len--;
}

static void pop_lambdas(TokenScopes *scopes, int depth, bool comma) {
    while (scopes->len) {
        const TokenScope *scope = &array_last(scopes);
        if (!scope->lambda || (scope->depth <= depth && (!comma || scope->depth != depth))) break;
        pop_scope(scopes);
    }
}

static size_t collect_identifiers(TokenScope *scope, const GapCursor *cursor, size_t start, GapTokenKind stop) {
    size_t i = start;
    for (; i < cursor->tokens.len; i++) {
        const GapScanToken *token = &cursor->tokens.items[i];
        if (token->kind == stop || token->kind == GAP_TOKEN_Eof) break;
        if (token->kind == GAP_TOKEN_Ident) array_push(&scope->names, str_view(&token->name));
    }
    return i;
}

StrList gap_lsp_names_in_scope(const GapCursor *cursor, uint32_t offset) {
    const GapScanToken *tokens = cursor->tokens.items;
    size_t count = cursor->tokens.len;
    TokenScopes scopes = ARRAY_INIT;
    int depth = 0;
    for (size_t i = 0; i < count && tokens[i].kind != GAP_TOKEN_Eof && tokens[i].end <= offset; i++) {
        switch (tokens[i].kind) {
        case GAP_TOKEN_Function: {
            TokenScope scope = {.depth = depth};
            size_t j = i + 1;
            if (j < count && tokens[j].kind == GAP_TOKEN_LParen)
                j = collect_identifiers(&scope, cursor, j + 1, GAP_TOKEN_RParen);
            if (j + 1 < count && tokens[j + 1].kind == GAP_TOKEN_Local)
                collect_identifiers(&scope, cursor, j + 2, GAP_TOKEN_Semi);
            array_push(&scopes, scope);
            break;
        }
        case GAP_TOKEN_End:
            while (scopes.len && array_last(&scopes).lambda) pop_scope(&scopes);
            if (scopes.len) pop_scope(&scopes);
            break;
        case GAP_TOKEN_Arrow: {
            TokenScope scope = {.lambda = true, .depth = depth};
            if (i > 0 && tokens[i - 1].kind == GAP_TOKEN_Ident) {
                array_push(&scope.names, str_view(&tokens[i - 1].name));
            } else if (i > 0 && tokens[i - 1].kind == GAP_TOKEN_RBrace) {
                for (size_t j = i - 1; j-- > 0 && tokens[j].kind != GAP_TOKEN_LBrace;) {
                    if (tokens[j].kind == GAP_TOKEN_Ident) array_push(&scope.names, str_view(&tokens[j].name));
                }
            }
            array_push(&scopes, scope);
            break;
        }
        case GAP_TOKEN_LParen: case GAP_TOKEN_LBracket: case GAP_TOKEN_LBrace: case GAP_TOKEN_BangBracket:
            depth++;
            break;
        case GAP_TOKEN_RParen: case GAP_TOKEN_RBracket: case GAP_TOKEN_RBrace:
            pop_lambdas(&scopes, --depth, false);
            break;
        case GAP_TOKEN_Comma:
            pop_lambdas(&scopes, depth, true);
            break;
        case GAP_TOKEN_Semi: case GAP_TOKEN_DualSemi:
            pop_lambdas(&scopes, -1, false);
            break;
        default:
            break;
        }
    }
    StrList names = {0};
    while (scopes.len) {
        const TokenScope *scope = &array_last(&scopes);
        for (size_t i = 0; i < scope->names.len; i++) strlist_push(&names, scope->names.items[i]);
        pop_scope(&scopes);
    }
    array_free(&scopes);
    if (count && tokens[0].kind == GAP_TOKEN_Local) {
        TokenScope file = {0};
        collect_identifiers(&file, cursor, 1, GAP_TOKEN_Semi);
        for (size_t i = 0; i < file.names.len; i++) strlist_push(&names, file.names.items[i]);
        array_free(&file.names);
    }
    return names;
}

typedef struct Outline {
    const GapNativeParse *parse;
    void (*emit)(void *ctx, GapNativeSymbol symbol);
    void *ctx;
} Outline;

static const GapNode *outline_node(const Outline *outline, int index) {
    return &outline->parse->tree.nodes.items[index];
}

static const GapScanToken *outline_token(const Outline *outline, int index) {
    return &outline->parse->cursor.tokens.items[index];
}

static GapNativeRange outline_range(const Outline *outline, int first, int last) {
    return gap_lsp_range(&outline->parse->cursor, outline_token(outline, first)->begin, outline_token(outline, last)->end);
}

static bool outline_string(const Outline *outline, int index, StrView *value) {
    const GapScanToken *token = outline_token(outline, index);
    StrView source = outline->parse->cursor.scanner.text;
    return gap_lsp_plain_string(sv_sub(source, token->begin, token->end - token->begin), value);
}

static void assignment_symbol(const Outline *outline, const GapNode *stmt) {
    const GapNode *name = outline_node(outline, stmt->kids.items[0]);
    int value_index = stmt->kids.items[1];
    const GapNode *value = outline_node(outline, value_index);
    GapNativeSymbol symbol = {
        .name = str_view(&outline_token(outline, name->tok)->name),
        .range = outline_range(outline, stmt->first, stmt->last),
        .selection = outline_range(outline, name->tok, name->tok),
    };
    Str detail = {0};
    switch (value->kind) {
    case GAP_NODE_Function: case GAP_NODE_Lambda: {
        symbol.kind = 12;
        Str params = gap_lsp_param_list(outline->parse, value_index);
        detail = str_from(SV_LIT("function( "));
        str_append(&detail, str_view(&params));
        str_append(&detail, SV_LIT(" )"));
        str_free(&params);
        break;
    }
    case GAP_NODE_Rec: symbol.kind = 19; break;
    case GAP_NODE_List: case GAP_NODE_Range: symbol.kind = 18; break;
    default: symbol.kind = 13; break;
    }
    symbol.detail = str_view(&detail);
    outline->emit(outline->ctx, symbol);
    str_free(&detail);
}

static void call_symbol(const Outline *outline, const GapNode *stmt, const GapNode *call) {
    if (call->kids.len < 2) return;
    const GapNode *callee = outline_node(outline, call->kids.items[0]);
    if (callee->kind != GAP_NODE_Ident) return;
    StrView name = str_view(&outline_token(outline, callee->tok)->name);
    const GapNode *arg = outline_node(outline, call->kids.items[1]);
    StrView value;
    if (arg->kind == GAP_NODE_String) {
        if (!outline_string(outline, arg->tok, &value)) return;
    } else if (arg->kind == GAP_NODE_Ident) {
        value = str_view(&outline_token(outline, arg->tok)->name);
    } else {
        return;
    }
    GapNativeSymbol symbol = {
        .name = value, .detail = name,
        .range = outline_range(outline, stmt->first, stmt->last),
        .selection = outline_range(outline, arg->tok, arg->tok),
    };
    const GapBinder *binder = gap_lsp_find_binder(name);
    if (binder) {
        if (arg->kind != GAP_NODE_String) return;
        symbol.kind = binder->symbol_kind;
    } else if (gap_lsp_installer(name)) {
        bool method = sv_find(name, SV_LIT("Method"), 0) != SV_NPOS;
        symbol.kind = method ? 6 : 12;
        if (method && call->kids.len > 2) {
            const GapNode *info = outline_node(outline, call->kids.items[2]);
            StrView detail;
            if (info->kind == GAP_NODE_String && outline_string(outline, info->tok, &detail)) symbol.detail = detail;
        }
    } else {
        return;
    }
    outline->emit(outline->ctx, symbol);
}

static void symbols_in(const Outline *outline, const GapNode *parent) {
    for (size_t i = 0; i < parent->kids.len; i++) {
        const GapNode *stmt = outline_node(outline, parent->kids.items[i]);
        if (stmt->first < 0 || stmt->last < stmt->first) continue;
        if (stmt->kind == GAP_NODE_Assign && stmt->kids.len == 2 &&
            outline_node(outline, stmt->kids.items[0])->kind == GAP_NODE_Ident) {
            assignment_symbol(outline, stmt);
        } else if ((stmt->kind == GAP_NODE_CallStat || stmt->kind == GAP_NODE_ExprStat) && stmt->kids.len &&
                   outline_node(outline, stmt->kids.items[0])->kind == GAP_NODE_Call) {
            call_symbol(outline, stmt, outline_node(outline, stmt->kids.items[0]));
        } else {
            switch (stmt->kind) {
            case GAP_NODE_If: case GAP_NODE_Elif: case GAP_NODE_Else:
            case GAP_NODE_For: case GAP_NODE_While: case GAP_NODE_Repeat:
                symbols_in(outline, stmt);
                break;
            default:
                break;
            }
        }
    }
}

void gap_lsp_symbols(const GapNativeParse *parse, void (*emit)(void *ctx, GapNativeSymbol symbol), void *ctx) {
    if (!parse->tree.nodes.len) return;
    Outline outline = {parse, emit, ctx};
    symbols_in(&outline, outline_node(&outline, 0));
}
