#include "vb_lsp_chain.h"

#include <stdlib.h>

static bool op(const VbLexToken *token, const char *text) {
    return token->kind == VB_LEX_OPERATOR && sv_eq_cstr(token->text, text);
}

static bool kw(const VbLexToken *token, const char *text) {
    return token->kind == VB_LEX_KEYWORD && vb_lex_iequals(token->text, sv_from_cstr(text));
}

bool vb_lsp_token_is_name(const VbLexToken *token) {
    return token->kind == VB_LEX_IDENTIFIER || kw(token, "Me") || kw(token, "MyBase") ||
           kw(token, "MyClass") || kw(token, "Global");
}

bool vb_lsp_token_is_dot(const VbLexToken *token) {
    return op(token, ".") || op(token, "?.") || op(token, "!");
}

StrView vb_lsp_token_name(const VbLexToken *token) {
    StrView name = token->text;
    if (name.len >= 2 && name.ptr[0] == '[' && name.ptr[name.len - 1] == ']')
        name = sv_sub(name, 1, name.len - 2);
    return name;
}

static int match_open(const VbLexToken *tokens, int close) {
    int depth = 0;
    for (int i = close; i >= 0; i--) {
        if (op(&tokens[i], ")")) depth++;
        if (op(&tokens[i], "(") && --depth == 0) return i;
    }
    return -1;
}

VbChain vb_chain_backward(const VbLexToken *tokens, size_t count, int end) {
    VbChain chain = ARRAY_INIT;
    if (end < 0 || (size_t)end >= count) return chain;
    bool call = false;
    for (int i = end; i >= 0 && vb_lsp_token_is_name(&tokens[i]);) {
        int previous = i - 1;
        bool is_new = previous >= 0 && kw(&tokens[previous], "New");
        VbChainSegment segment = {str_from(vb_lsp_token_name(&tokens[i])), call, is_new};
        array_push(&chain, segment);
        if (is_new || previous < 0 || !vb_lsp_token_is_dot(&tokens[previous])) break;
        previous--;
        call = previous >= 0 && op(&tokens[previous], ")");
        if (call) {
            int open = match_open(tokens, previous);
            if (open <= 0) break;
            previous = open - 1;
        }
        i = previous;
    }
    for (size_t i = 0; i < chain.len / 2; i++) {
        size_t j = chain.len - i - 1;
        VbChainSegment tmp = chain.items[i];
        chain.items[i] = chain.items[j];
        chain.items[j] = tmp;
    }
    if (chain.len > 1 && chain.items[0].is_new) {
        for (size_t i = 1; i < chain.len; i++) if (chain.items[i].call) return chain;
        VbChainSegment merged = {STR_INIT, chain.items[chain.len - 1].call, true};
        for (size_t i = 0; i < chain.len; i++) {
            if (i) str_push(&merged.name, '.');
            str_append(&merged.name, str_view(&chain.items[i].name));
            str_free(&chain.items[i].name);
        }
        chain.items[0] = merged;
        chain.len = 1;
    }
    return chain;
}

static size_t skip_parens(const VbLexToken *tokens, size_t count, size_t start) {
    int depth = 0;
    for (size_t i = start; i < count; i++) {
        if (op(&tokens[i], "(") || op(&tokens[i], "{")) depth++;
        if ((op(&tokens[i], ")") || op(&tokens[i], "}")) && --depth == 0) return i + 1;
    }
    return count;
}

static void read_cast(const VbLexToken *tokens, size_t end, Str *type) {
    int depth = 0;
    size_t comma = 0;
    for (size_t i = 1; i < end; i++) {
        if (op(&tokens[i], "(")) depth++;
        if (op(&tokens[i], ")")) depth--;
        if (depth == 1 && op(&tokens[i], ",")) comma = i;
    }
    if (!comma || !type) return;
    str_clear(type);
    for (size_t i = comma + 1; i + 1 < end; i++) {
        str_append(type, tokens[i].text);
        if (kw(&tokens[i], "Of")) str_push(type, ' ');
    }
}

VbChain vb_chain_forward(const VbLexToken *tokens, size_t count, Str *cast_type) {
    VbChain chain = ARRAY_INIT;
    if (!count) return chain;
    if (count > 1 && op(&tokens[1], "(") &&
        (kw(&tokens[0], "CType") || kw(&tokens[0], "DirectCast") || kw(&tokens[0], "TryCast"))) {
        read_cast(tokens, skip_parens(tokens, count, 1), cast_type);
        return chain;
    }
    size_t i = 0;
    if (kw(&tokens[0], "New")) {
        VbChainSegment segment = {STR_INIT, false, true};
        i = 1;
        while (i < count && (vb_lsp_token_is_name(&tokens[i]) || op(&tokens[i], "."))) {
            str_append(&segment.name, tokens[i].text);
            i++;
        }
        if (!segment.name.len) {
            str_free(&segment.name);
            return chain;
        }
        array_push(&chain, segment);
        while (i < count && op(&tokens[i], "(")) i = skip_parens(tokens, count, i);
        if (i >= count || kw(&tokens[i], "With")) return chain;
        if (tokens[i].kind == VB_LEX_IDENTIFIER &&
            (vb_lex_iequals(tokens[i].text, SV_LIT("From")) || vb_lex_iequals(tokens[i].text, SV_LIT("With"))))
            return chain;
        if (!vb_lsp_token_is_dot(&tokens[i])) {
            vb_chain_free(&chain);
            return chain;
        }
        i++;
    }
    while (i < count) {
        if (!vb_lsp_token_is_name(&tokens[i])) {
            vb_chain_free(&chain);
            break;
        }
        VbChainSegment segment = {str_from(vb_lsp_token_name(&tokens[i])), false, false};
        i++;
        if (i < count && op(&tokens[i], "(")) {
            segment.call = true;
            i = skip_parens(tokens, count, i);
        }
        array_push(&chain, segment);
        if (i >= count) break;
        if (!vb_lsp_token_is_dot(&tokens[i])) {
            vb_chain_free(&chain);
            break;
        }
        i++;
    }
    return chain;
}

void vb_chain_free(VbChain *chain) {
    for (size_t i = 0; i < chain->len; i++) str_free(&chain->items[i].name);
    array_free(chain);
}

static bool end_type(const VbLexToken *t) {
    return op(t, ",") || op(t, "=") || op(t, ":") || kw(t, "In") || kw(t, "To") || kw(t, "With") ||
           (t->kind == VB_LEX_IDENTIFIER && vb_lex_iequals(t->text, SV_LIT("From"))) ||
           t->kind == VB_LEX_COMMENT || t->kind == VB_LEX_CONTINUATION;
}

static int bracket_delta(const VbLexToken *t) {
    return (op(t, "(") || op(t, "{")) - (op(t, ")") || op(t, "}"));
}

static size_t read_local_type(const VbLexToken *tokens, size_t count, size_t i, Str *type) {
    if (i < count && kw(&tokens[i], "New")) i++;
    int depth = 0;
    for (; i < count; i++) {
        const VbLexToken *token = &tokens[i];
        if (!depth && end_type(token)) break;
        depth += bracket_delta(token);
        str_append(type, token->text);
        if (kw(token, "Of")) str_push(type, ' ');
    }
    if (type->len && type->ptr[type->len - 1] == ')') {
        StrView text = str_view(type);
        size_t paren = sv_find_char(text, '(', 0);
        if (paren != SV_NPOS && !vb_lex_iequals(sv_sub(text, paren, 4), SV_LIT("(of ")))
            str_truncate(type, paren);
    }
    return i;
}

static size_t skip_array_bounds(const VbLexToken *tokens, size_t count, size_t i) {
    int depth = 0;
    for (; i < count; i++) {
        if (op(&tokens[i], "(")) depth++;
        if (op(&tokens[i], ")") && --depth == 0) return i + 1;
    }
    return count;
}

static void local_statement(const VbLexToken *tokens, size_t count, size_t i, VbLocalDecls *out) {
    const VbLexToken *start = &tokens[i++];
    bool declaration = kw(start, "Dim") || kw(start, "Static") || kw(start, "Const") || kw(start, "Using");
    bool loop = kw(start, "For");
    if (!declaration && !loop && !kw(start, "Catch")) return;
    if (loop && i < count && kw(&tokens[i], "Each")) i++;
    while (i < count && vb_lsp_token_is_name(&tokens[i])) {
        const VbLexToken *name = &tokens[i++];
        if (i < count && op(&tokens[i], "(")) i = skip_array_bounds(tokens, count, i);
        if (i < count && op(&tokens[i], "?")) i++;
        VbLocalDecl local = {0};
        local.name = vb_lsp_token_name(name);
        local.col = name->col;
        if (i < count && kw(&tokens[i], "As")) i = read_local_type(tokens, count, i + 1, &local.type);
        if (i < count && op(&tokens[i], "=")) {
            size_t first = ++i;
            int depth = 0;
            for (; i < count; i++) {
                const VbLexToken *token = &tokens[i];
                if (!depth && (op(token, ",") || op(token, ":") || token->kind == VB_LEX_COMMENT ||
                               token->kind == VB_LEX_CONTINUATION || (loop && kw(token, "To"))))
                    break;
                depth += bracket_delta(token);
            }
            local.init = tokens + first;
            local.init_count = i - first;
        }
        array_push(out, local);
        if (!declaration || i == count || !op(&tokens[i], ",")) break;
        i++;
    }
}

VbLocalDecls vb_local_declarations(const VbLexToken *tokens, size_t count) {
    VbLocalDecls out = ARRAY_INIT;
    for (size_t i = 0; i < count; i++) {
        if (!i || op(&tokens[i - 1], ":")) local_statement(tokens, count, i, &out);
    }
    return out;
}

void vb_local_declarations_free(VbLocalDecls *decls) {
    for (size_t i = 0; i < decls->len; i++) str_free(&decls->items[i].type);
    array_free(decls);
}

int vb_lsp_token_at(const VbLexTokens *tokens, int col) {
    if (!tokens) return -1;
    for (size_t i = 0; i < tokens->len; i++) {
        const VbLexToken *token = &tokens->items[i];
        int end = token->col + (int)token->text.len;
        if (col < token->col || col > end) continue;
        if (col == end && i + 1 < tokens->len && tokens->items[i + 1].col == col &&
            vb_lsp_token_is_name(&tokens->items[i + 1])) return (int)(i + 1);
        if (col == end && !vb_lsp_token_is_name(token) && token->kind != VB_LEX_KEYWORD) continue;
        return (int)i;
    }
    return -1;
}
