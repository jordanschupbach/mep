#include "vb_lsp_refs.h"

#include <ctype.h>
#include <stdlib.h>

static VbDeclRange token_range(int line, const VbLexToken *token) {
    return (VbDeclRange){line, token->col, line, token->col + (int)token->text.len};
}

static uint64_t position_key(int line, int col) {
    return ((uint64_t)(uint32_t)line << 32) | (uint32_t)col;
}

VbNativeReferences vb_lsp_references(const VbResolveContext *ctx, int line, int col) {
    VbNativeReferences out = ARRAY_INIT;
    const VbLexTokens *tokens = vb_lsp_source_tokens(ctx->source, (size_t)line);
    int selected = vb_lsp_token_at(tokens, col);
    if (selected < 0 || tokens->items[selected].kind != VB_LEX_IDENTIFIER || !ctx->count) return out;
    StrView name = vb_lsp_token_name(&tokens->items[selected]);
    const VbLookupFile *file = ctx->files[0];
    const VbDeclIndices *defs = vb_decl_index_find(&file->index, false, name);
    IntMap positions;
    intmap_init(&positions, 1);
    for (size_t i = 0; i < defs->len; i++) {
        VbDeclRange sel = file->declarations.items[defs->items[i]].selection;
        intmap_put(&positions, position_key(sel.line, sel.col), NULL);
    }
    int lo = 0, hi = (int)vb_lsp_source_line_count(ctx->source) - 1;
    VbResolvedLocal local = {0};
    if (!selected || !vb_lsp_token_is_dot(&tokens->items[selected - 1]))
        local = vb_resolve_local(ctx, line, name);
    if (local.found) {
        intmap_put(&positions, position_key(local.line, local.col), NULL);
        VbLookupRef member = vb_resolve_enclosing(ctx, line, true);
        if (member.index >= 0) {
            VbDeclRange range = file->declarations.items[member.index].range;
            lo = range.line;
            hi = range.end_line;
        }
    }
    for (int row = lo; row <= hi; row++) {
        const VbLexTokens *line_tokens = vb_lsp_source_tokens(ctx->source, (size_t)row);
        if (!line_tokens) continue;
        for (size_t i = 0; i < line_tokens->len; i++) {
            const VbLexToken *token = &line_tokens->items[i];
            if (token->kind != VB_LEX_IDENTIFIER || !vb_lex_iequals(vb_lsp_token_name(token), name)) continue;
            if (local.found && i && vb_lsp_token_is_dot(&line_tokens->items[i - 1])) continue;
            VbNativeReference ref = {token_range(row, token), intmap_has(&positions, position_key(row, token->col)),
                                     token->text.len && token->text.ptr[0] == '['};
            array_push(&out, ref);
        }
    }
    intmap_free(&positions);
    vb_resolved_local_free(&local);
    return out;
}

VbNativeRenameTarget vb_lsp_prepare_rename(VbLspSource *source, int line, int col) {
    const VbLexTokens *tokens = vb_lsp_source_tokens(source, (size_t)line);
    int i = vb_lsp_token_at(tokens, col);
    if (i < 0 || tokens->items[i].kind != VB_LEX_IDENTIFIER) return (VbNativeRenameTarget){0};
    const VbLexToken *token = &tokens->items[i];
    return (VbNativeRenameTarget){token_range(line, token), vb_lsp_token_name(token), true};
}

bool vb_lsp_validate_rename(StrView name, Str *error) {
    bool valid = name.len && (isalpha((unsigned char)name.ptr[0]) || name.ptr[0] == '_');
    for (size_t i = 0; valid && i < name.len; i++) {
        unsigned char c = (unsigned char)name.ptr[i];
        valid = isalnum(c) || c == '_' || c >= 0x80;
    }
    if (!valid) {
        str_set(error, SV_LIT("not a Visual Basic identifier: "));
        str_append(error, name);
        return false;
    }
    if (vb_lex_reserved(name)) {
        str_set(error, name);
        str_append_cstr(error, " is a reserved keyword (write [");
        str_append(error, name);
        str_append_cstr(error, "] to use it as a name)");
        return false;
    }
    return true;
}

Str vb_lsp_rename_text(StrView name, bool escaped) {
    if (!escaped) return str_from(name);
    Str text = str_from_cstr("[");
    str_append(&text, name);
    str_push(&text, ']');
    return text;
}
