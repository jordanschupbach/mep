#include "vb_lsp_complete.h"

#include <ctype.h>
#include <stdlib.h>

#include "vb_lsp_xml.h"

enum {
    TEXT = 1, METHOD = 2, CONSTRUCTOR = 4, FIELD = 5, VARIABLE = 6, CLASS = 7, INTERFACE = 8,
    MODULE = 9, PROPERTY = 10, ENUM = 13, KEYWORD = 14, ENUM_MEMBER = 20, CONSTANT = 21,
    STRUCT = 22, EVENT = 23
};
static const char *const kKeywords[] = {
    "AddHandler", "AddressOf", "AndAlso", "As", "Boolean", "ByRef", "ByVal", "Byte", "Case", "Catch", "Char",
    "Class", "Const", "Continue", "CType", "Date", "Decimal", "Declare", "Delegate", "Dim", "DirectCast", "Do",
    "Double", "Each", "Else", "ElseIf", "End", "Enum", "Event", "Exit", "False", "Finally", "For", "Friend",
    "Function", "Get", "GetType", "Handles", "If", "Implements", "Imports", "In", "Inherits", "Integer",
    "Interface", "Is", "IsNot", "Like", "Long", "Loop", "Me", "Mod", "Module", "MustInherit", "MustOverride",
    "MyBase", "NameOf", "Namespace", "New", "Next", "Not", "Nothing", "NotInheritable", "Object", "Of",
    "Optional", "OrElse", "Overloads", "Overridable", "Overrides", "ParamArray", "Partial", "Private",
    "Property", "Protected", "Public", "RaiseEvent", "ReadOnly", "ReDim", "Return", "Select", "Set", "Shadows",
    "Shared", "Short", "Single", "Static", "Step", "String", "Structure", "Sub", "SyncLock", "Then", "Throw",
    "To", "True", "Try", "TryCast", "TypeOf", "Using", "When", "While", "With", "WithEvents", "WriteOnly",
    "Async", "Await", "Iterator", "Yield", "From", "Where", "Order", "By", "Group", "Into", "Aggregate",
};

typedef struct CompletionList {
    VbNativeCompletions items;
    StrMap seen;
    StrView prefix;
    int start, end;
} CompletionList;

static bool starts_with_i(StrView text, StrView prefix) {
    return vb_lex_iequals(sv_sub(text, 0, prefix.len), prefix);
}

static bool ident_char(unsigned char c) {
    return isalnum(c) || c == '_' || c >= 0x80;
}

static bool completion_kind_is_type(VbDeclKind kind) {
    return kind == VB_DECL_CLASS || kind == VB_DECL_STRUCTURE || kind == VB_DECL_MODULE ||
           kind == VB_DECL_INTERFACE || kind == VB_DECL_ENUM || kind == VB_DECL_DELEGATE;
}

static int completion_kind(VbDeclKind kind) {
    static const int kinds[] = {
        [VB_DECL_NAMESPACE] = MODULE, [VB_DECL_CLASS] = CLASS, [VB_DECL_STRUCTURE] = STRUCT,
        [VB_DECL_MODULE] = MODULE, [VB_DECL_INTERFACE] = INTERFACE, [VB_DECL_ENUM] = ENUM,
        [VB_DECL_ENUM_MEMBER] = ENUM_MEMBER, [VB_DECL_SUB] = METHOD, [VB_DECL_FUNCTION] = METHOD,
        [VB_DECL_DECLARE] = METHOD, [VB_DECL_OPERATOR] = METHOD, [VB_DECL_CONSTRUCTOR] = CONSTRUCTOR,
        [VB_DECL_PROPERTY] = PROPERTY, [VB_DECL_FIELD] = FIELD, [VB_DECL_CONST] = CONSTANT,
        [VB_DECL_EVENT] = EVENT, [VB_DECL_DELEGATE] = CLASS
    };
    return (size_t)kind < sizeof(kinds) / sizeof(kinds[0]) ? kinds[kind] : TEXT;
}

static void add(CompletionList *list, StrView label, int kind, StrView detail, StrView xml) {
    if (!label.len || !starts_with_i(label, list->prefix)) return;
    Str key = str_from(label);
    for (size_t i = 0; i < key.len; i++) key.ptr[i] = (char)tolower((unsigned char)key.ptr[i]);
    bool added;
    strmap_put(&list->seen, str_view(&key), &added);
    str_free(&key);
    if (!added) return;
    VbNativeCompletion item = {str_from(label), str_from(detail), vb_lsp_doc_render(xml),
                               kind, list->start, list->end};
    array_push(&list->items, item);
}

static void add_decl(CompletionList *out, const VbDeclaration *decl) {
    if (decl->kind == VB_DECL_CONSTRUCTOR || decl->kind == VB_DECL_OPERATOR) return;
    add(out, str_view(&decl->name), completion_kind(decl->kind), str_view(&decl->signature), str_view(&decl->doc));
}

static const VbDeclaration *decl_at(const VbResolveContext *ctx, VbLookupRef ref) {
    return &ctx->files[ref.file]->declarations.items[ref.index];
}

static void add_members(const VbResolveContext *ctx, VbLookupRef type, bool shared_only, CompletionList *out) {
    VbLookupRefs members = vb_lookup_members(ctx->files, ctx->count, type);
    for (size_t i = 0; i < members.len; i++) {
        const VbDeclaration *member = decl_at(ctx, members.items[i]);
        if (!shared_only || member->shared) add_decl(out, member);
    }
    array_free(&members);
}

static void add_namespace_part(CompletionList *out, StrView name) {
    add(out, sv_sub(name, 0, sv_find_char(name, '.', 0)), MODULE, SV_LIT("Namespace"), SV_LIT(""));
}

static void add_namespace(const VbResolveContext *ctx, StrView ns, CompletionList *out) {
    for (size_t i = 0; i < ctx->count; i++) {
        const VbLookupFile *file = ctx->files[i];
        const VbDeclIndices *matches = vb_decl_index_find(&file->index, true, ns);
        for (size_t j = 0; j < matches->len; j++) add_decl(out, &file->declarations.items[matches->items[j]]);
    }
    for (size_t i = 0; i < ctx->count; i++) {
        const VbDeclarations *decls = &ctx->files[i]->declarations;
        for (size_t j = 0; j < decls->len; j++) {
            const VbDeclaration *decl = &decls->items[j];
            if (decl->kind != VB_DECL_NAMESPACE) continue;
            StrView name = str_view(&decl->qualified);
            if (!ns.len) add_namespace_part(out, name);
            else if (name.len > ns.len && name.ptr[ns.len] == '.' && starts_with_i(name, ns))
                add_namespace_part(out, sv_tail(name, ns.len + 1));
        }
    }
}

static bool op(const VbLexToken *token, const char *text) {
    return token->kind == VB_LEX_OPERATOR && sv_eq_cstr(token->text, text);
}

static int receiver_end(const VbLexTokens *tokens, bool *call) {
    if (!tokens->len) return -1;
    int end = (int)tokens->len - 1;
    *call = op(&tokens->items[end], ")");
    if (!*call) return end;
    int depth = 0;
    for (int i = end; i > 0; i--) {
        if (op(&tokens->items[i], ")")) depth++;
        if (op(&tokens->items[i], "(") && --depth == 0) return i - 1;
    }
    return -1;
}

static void complete_receiver(const VbResolveContext *ctx, int line, StrView text, CompletionList *out) {
    VbLexTokens tokens = ARRAY_INIT;
    vb_lex(text, &tokens);
    size_t count = 0;
    for (size_t i = 0; i < tokens.len; i++) {
        if (tokens.items[i].kind != VB_LEX_NEWLINE) tokens.items[count++] = tokens.items[i];
    }
    tokens.len = count;
    bool call = false;
    int end = receiver_end(&tokens, &call);
    VbChain chain = vb_chain_backward(tokens.items, tokens.len, end);
    if (chain.len) {
        chain.items[chain.len - 1].call = call;
        VbResolution r = vb_resolve_chain(ctx, line, &chain);
        if (r.type.index >= 0) {
            add_members(ctx, r.type, r.is_static && decl_at(ctx, r.type)->kind != VB_DECL_MODULE, out);
        } else if (r.is_ns) {
            add_namespace(ctx, str_view(&r.namespace_name), out);
        }
        vb_resolution_free(&r);
    }
    vb_chain_free(&chain);
    array_free(&tokens);
}

static void add_locals(const VbResolveContext *ctx, int line, CompletionList *out) {
    VbLookupRef ref = vb_resolve_enclosing(ctx, line, true);
    if (ref.index < 0) return;
    const VbDeclaration *member = decl_at(ctx, ref);
    for (size_t i = 0; i < member->params.len; i++) {
        const VbDeclParam *param = &member->params.items[i];
        add(out, str_view(&param->name), VARIABLE, str_view(&param->text), SV_LIT(""));
    }
    for (int row = line; row > member->range.line; row--) {
        const VbLexTokens *tokens = vb_lsp_source_tokens(ctx->source, (size_t)row);
        VbLocalDecls locals = vb_local_declarations(tokens->items, tokens->len);
        for (size_t i = 0; i < locals.len; i++) {
            const VbLocalDecl *local = &locals.items[i];
            if (row == line && local->col <= out->end && out->end <= local->col + (int)local->name.len) continue;
            Str detail = str_from_cstr("Dim ");
            str_append(&detail, local->name);
            if (local->type.len) {
                str_append_cstr(&detail, " As ");
                str_append(&detail, str_view(&local->type));
            }
            add(out, local->name, VARIABLE, str_view(&detail), SV_LIT(""));
            str_free(&detail);
        }
        vb_local_declarations_free(&locals);
    }
}

static void complete_unqualified(const VbResolveContext *ctx, int line, CompletionList *out) {
    add_locals(ctx, line, out);
    add_members(ctx, vb_resolve_enclosing(ctx, line, false), false, out);
    for (size_t i = 0; i < ctx->count; i++) {
        const VbDeclarations *decls = &ctx->files[i]->declarations;
        for (size_t j = 0; j < decls->len; j++) {
            const VbDeclaration *d = &decls->items[j];
            if (completion_kind_is_type(d->kind) || d->container_kind == VB_DECL_MODULE) add_decl(out, d);
            if (d->kind == VB_DECL_NAMESPACE) add_namespace_part(out, str_view(&d->qualified));
        }
        if (out->items.len > 2000) break;
    }
    if (!out->prefix.len) return;
    for (size_t i = 0; i < sizeof(kKeywords) / sizeof(kKeywords[0]); i++)
        add(out, sv_from_cstr(kKeywords[i]), KEYWORD, SV_LIT("keyword"), SV_LIT(""));
    int count = (int)vb_lsp_source_line_count(ctx->source);
    for (int row = line > 3000 ? line - 3000 : 0; row < count && row - line <= 3000 && out->items.len < 3000; row++) {
        const VbLexTokens *tokens = vb_lsp_source_tokens(ctx->source, (size_t)row);
        for (size_t i = 0; i < tokens->len; i++) {
            const VbLexToken *token = &tokens->items[i];
            if (token->kind != VB_LEX_IDENTIFIER || (row == line && token->col == out->start)) continue;
            add(out, vb_lsp_token_name(token), TEXT, SV_LIT(""), SV_LIT(""));
        }
    }
}

VbNativeCompletions vb_lsp_complete(const VbResolveContext *ctx, int line, int col) {
    CompletionList out = {0};
    if (!ctx->count || line < 0 || (size_t)line >= vb_lsp_source_line_count(ctx->source)) return out.items;
    StrView text = vb_lsp_source_line(ctx->source, (size_t)line);
    if (col < 0) col = 0;
    if ((size_t)col > text.len) col = (int)text.len;
    const VbLexTokens *tokens = vb_lsp_source_tokens(ctx->source, (size_t)line);
    for (size_t i = 0; i < tokens->len; i++) {
        const VbLexToken *token = &tokens->items[i];
        if (token->col < col && (token->kind == VB_LEX_COMMENT ||
            (token->kind == VB_LEX_STRING && col < token->col + (int)token->text.len))) return out.items;
    }
    int start = col;
    while (start > 0 && ident_char((unsigned char)text.ptr[start - 1])) start--;
    out.start = start;
    out.end = col;
    out.prefix = sv_sub(text, (size_t)start, (size_t)(col - start));
    strmap_init(&out.seen, 1);
    if (start > 0 && (text.ptr[start - 1] == '.' || text.ptr[start - 1] == '!'))
        complete_receiver(ctx, line, sv_sub(text, 0, (size_t)(start - 1)), &out);
    else
        complete_unqualified(ctx, line, &out);
    strmap_free(&out.seen);
    return out.items;
}

void vb_lsp_completions_free(VbNativeCompletions *items) {
    for (size_t i = 0; i < items->len; i++) {
        str_free(&items->items[i].label);
        str_free(&items->items[i].detail);
        str_free(&items->items[i].documentation);
    }
    array_free(items);
}
