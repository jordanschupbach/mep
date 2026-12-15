#include "vb_lsp_resolve.h"
#include "vb_lsp_xml.h"
#include "vb_lsp_presentation.h"

#include <stdlib.h>

static const VbLookupRef missing = {0, -1};

static const VbDeclaration *declaration(const VbResolveContext *ctx, VbLookupRef ref) {
    return &ctx->files[ref.file]->declarations.items[ref.index];
}

static bool is_type(VbDeclKind k) {
    return k == VB_DECL_CLASS || k == VB_DECL_STRUCTURE || k == VB_DECL_MODULE || k == VB_DECL_INTERFACE ||
           k == VB_DECL_ENUM || k == VB_DECL_DELEGATE;
}

static bool enclosing_kind(VbDeclKind k, bool method) {
    if (method)
        return k == VB_DECL_SUB || k == VB_DECL_FUNCTION || k == VB_DECL_CONSTRUCTOR || k == VB_DECL_PROPERTY ||
               k == VB_DECL_OPERATOR || k == VB_DECL_EVENT;
    return k == VB_DECL_CLASS || k == VB_DECL_STRUCTURE || k == VB_DECL_MODULE || k == VB_DECL_INTERFACE;
}

VbLookupRef vb_resolve_enclosing(const VbResolveContext *ctx, int line, bool method) {
    VbLookupRef best = missing;
    const VbDeclarations *decls = &ctx->files[0]->declarations;
    for (size_t i = 0; i < decls->len; i++) {
        const VbDeclaration *d = &decls->items[i];
        if (line < d->range.line || line > d->range.end_line || !enclosing_kind(d->kind, method)) continue;
        if (best.index < 0 || d->range.line >= declaration(ctx, best)->range.line) best.index = (int)i;
    }
    return best;
}

void vb_resolved_local_free(VbResolvedLocal *local) {
    str_free(&local->name);
    str_free(&local->type);
    str_free(&local->param_text);
    *local = (VbResolvedLocal){0};
}

VbResolvedLocal vb_resolve_local(const VbResolveContext *ctx, int line, StrView name) {
    VbResolvedLocal best = {0};
    VbLookupRef ref = vb_resolve_enclosing(ctx, line, true);
    const VbDeclaration *member = ref.index >= 0 ? declaration(ctx, ref) : NULL;
    int from = member ? member->range.line + 1 : (line > 2000 ? line - 2000 : 0);
    for (int row = line; row >= from && !best.found; row--) {
        const VbLexTokens *tokens = vb_lsp_source_tokens(ctx->source, (size_t)row);
        if (!tokens) continue;
        VbLocalDecls locals = vb_local_declarations(tokens->items, tokens->len);
        for (size_t i = 0; i < locals.len; i++) {
            const VbLocalDecl *local = &locals.items[i];
            if (!vb_lex_iequals(local->name, name)) continue;
            best.found = true;
            str_set(&best.name, local->name);
            str_set(&best.type, str_view(&local->type));
            best.init = local->init;
            best.init_count = local->init_count;
            best.line = row;
            best.col = local->col;
        }
        vb_local_declarations_free(&locals);
    }
    if (best.found || !member) return best;
    for (size_t i = 0; i < member->params.len; i++) {
        const VbDeclParam *p = &member->params.items[i];
        if (!vb_lex_iequals(str_view(&p->name), name)) continue;
        best.found = best.parameter = true;
        best.name = str_from(str_view(&p->name));
        best.type = str_from(str_view(&p->type));
        best.param_text = str_from(str_view(&p->text));
        best.line = member->selection.line;
        best.col = member->selection.col;
        for (int row = best.line; row <= best.line + 8; row++) {
            const VbLexTokens *tokens = vb_lsp_source_tokens(ctx->source, (size_t)row);
            if (!tokens) break;
            for (size_t j = 0; j < tokens->len; j++) {
                const VbLexToken *t = &tokens->items[j];
                if ((row > best.line || t->col > best.col) && vb_lsp_token_is_name(t) && vb_lex_iequals(vb_lsp_token_name(t), name)) {
                    best.line = row;
                    best.col = t->col;
                    return best;
                }
            }
        }
        break;
    }
    return best;
}

static VbLookupRef member_named(const VbResolveContext *ctx, VbLookupRef type, StrView name) {
    VbLookupRefs members = vb_lookup_members(ctx->files, ctx->count, type);
    VbLookupRef match = missing;
    for (size_t i = 0; i < members.len; i++) {
        VbLookupRef ref = members.items[i];
        if (vb_lex_iequals(str_view(&declaration(ctx, ref)->name), name)) {
            match = ref;
            break;
        }
    }
    array_free(&members);
    return match;
}

static VbLookupRef first_named(const VbResolveContext *ctx, StrView name) {
    VbLookupRef module = missing, ns = missing;
    for (size_t i = 0; i < ctx->count; i++) {
        const VbDeclIndices *matches = vb_decl_index_find(&ctx->files[i]->index, false, name);
        for (size_t j = 0; j < matches->len; j++) {
            VbLookupRef hit = {i, matches->items[j]};
            const VbDeclaration *d = declaration(ctx, hit);
            if (is_type(d->kind)) return hit;
            if (module.index < 0 && d->container_kind == VB_DECL_MODULE) module = hit;
            if (ns.index < 0 && d->kind == VB_DECL_NAMESPACE && !d->container.len) ns = hit;
        }
    }
    return module.index >= 0 ? module : ns;
}

static VbLookupRef namespace_member(const VbResolveContext *ctx, StrView ns, StrView name) {
    for (size_t i = 0; i < ctx->count; i++) {
        const VbDeclIndices *matches = vb_decl_index_find(&ctx->files[i]->index, true, ns);
        for (size_t j = 0; j < matches->len; j++) {
            VbLookupRef ref = {i, matches->items[j]};
            if (vb_lex_iequals(str_view(&declaration(ctx, ref)->name), name)) return ref;
        }
    }
    return missing;
}

static StrView namespace_prefix(const VbResolveContext *ctx, StrView name) {
    for (size_t i = 0; i < ctx->count; i++) {
        const VbDeclarations *decls = &ctx->files[i]->declarations;
        for (size_t j = 0; j < decls->len; j++) {
            const VbDeclaration *d = &decls->items[j];
            StrView q = str_view(&d->qualified);
            if (d->kind == VB_DECL_NAMESPACE && q.len >= name.len &&
                (q.len == name.len || q.ptr[name.len] == '.') &&
                vb_lex_iequals(sv_sub(q, 0, name.len), name))
                return sv_sub(q, 0, name.len);
        }
    }
    return (StrView){0};
}

static VbResolution empty_resolution(void) {
    VbResolution r = {0};
    r.decl = r.type = missing;
    return r;
}

static void clear_value(VbResolution *r) {
    r->type = missing;
    str_free(&r->type_text);
    str_free(&r->namespace_name);
    r->is_static = r->is_ns = false;
}

void vb_resolution_free(VbResolution *r) {
    clear_value(r);
    vb_resolved_local_free(&r->local);
    *r = empty_resolution();
}

static void set_type(const VbResolveContext *ctx, VbResolution *r, StrView name) {
    str_set(&r->type_text, name);
    r->type = vb_lookup_type(ctx->files, ctx->count, name);
}

static void value_of_decl(const VbResolveContext *ctx, VbResolution *r, VbLookupRef ref) {
    const VbDeclaration *d = declaration(ctx, ref);
    clear_value(r);
    if (is_type(d->kind)) {
        r->type = ref;
        r->type_text = str_from(str_view(&d->name));
        r->is_static = true;
    } else if (d->kind == VB_DECL_NAMESPACE) {
        r->is_ns = true;
        r->namespace_name = str_from(str_view(&d->qualified));
    } else if ((d->kind == VB_DECL_ENUM_MEMBER || d->kind == VB_DECL_CONSTRUCTOR) && d->parent >= 0) {
        r->type = (VbLookupRef){ref.file, d->parent};
        r->type_text = str_from(str_view(&declaration(ctx, r->type)->name));
    } else {
        set_type(ctx, r, str_view(&d->type));
    }
}

static const char *literal_type(const VbLexToken *t) {
    if (t->kind == VB_LEX_STRING && t->text.len) {
        char last = t->text.ptr[t->text.len - 1];
        if (t->text.ptr[0] == '#') return "Date";
        return last == 'c' || last == 'C' ? "Char" : "String";
    }
    if (t->kind == VB_LEX_NUMBER) return sv_find_char(t->text, '.', 0) != SV_NPOS ? "Double" : "Integer";
    if (t->kind == VB_LEX_KEYWORD &&
        (vb_lex_iequals(t->text, SV_LIT("True")) || vb_lex_iequals(t->text, SV_LIT("False")))) return "Boolean";
    return "";
}

static VbResolution resolve_chain(const VbResolveContext *ctx, int line, const VbChain *chain, int depth);

static void value_of_local(const VbResolveContext *ctx, VbResolution *r, int depth) {
    const VbResolvedLocal *local = &r->local;
    if (local->type.len) {
        set_type(ctx, r, str_view(&local->type));
        return;
    }
    if (!local->init_count || depth > 8) return;
    Str cast = STR_INIT;
    VbChain chain = vb_chain_forward(local->init, local->init_count, &cast);
    if (cast.len) {
        set_type(ctx, r, str_view(&cast));
    } else if (!chain.len) {
        if (local->init_count == 1) r->type_text = str_from_cstr(literal_type(local->init));
    } else {
        VbResolution value = resolve_chain(ctx, local->line, &chain, depth + 1);
        if (value.ok) {
            r->type = value.type;
            r->type_text = value.type_text;
            r->namespace_name = value.namespace_name;
            r->is_ns = value.is_ns;
            r->is_static = value.is_static && !chain.items[chain.len - 1].is_new;
            str_init(&value.type_text);
            str_init(&value.namespace_name);
        }
        vb_resolution_free(&value);
    }
    vb_chain_free(&chain);
    str_free(&cast);
}

static void resolve_first(const VbResolveContext *ctx, int line, const VbChainSegment *first,
                          int depth, VbResolution *r) {
    StrView name = str_view(&first->name);
    VbLookupRef container = vb_resolve_enclosing(ctx, line, false);
    if (first->is_new) {
        set_type(ctx, r, name);
        r->decl = r->type;
        VbLookupRef ctor = member_named(ctx, r->type, SV_LIT("New"));
        if (ctor.index >= 0) r->decl = ctor;
    } else if (vb_lex_iequals(name, SV_LIT("Me")) || vb_lex_iequals(name, SV_LIT("MyClass"))) {
        r->type = container;
        if (container.index >= 0) r->type_text = str_from(str_view(&declaration(ctx, container)->name));
    } else if (vb_lex_iequals(name, SV_LIT("MyBase"))) {
        if (container.index >= 0) {
            const StrList *bases = &declaration(ctx, container)->bases;
            if (bases->len) set_type(ctx, r, str_view(&bases->items[0]));
        }
    } else if (vb_lex_iequals(name, SV_LIT("Global"))) {
        r->is_ns = true;
    } else {
        r->local = vb_resolve_local(ctx, line, name);
        if (r->local.found) {
            value_of_local(ctx, r, depth);
        } else {
            r->decl = member_named(ctx, container, name);
            if (r->decl.index < 0) r->decl = first_named(ctx, name);
            if (r->decl.index >= 0) {
                value_of_decl(ctx, r, r->decl);
            } else {
                StrView prefix = namespace_prefix(ctx, name);
                if (prefix.ptr) {
                    r->is_ns = true;
                    r->namespace_name = str_from(prefix);
                }
            }
        }
    }
}

static VbResolution resolve_chain(const VbResolveContext *ctx, int line, const VbChain *chain, int depth) {
    VbResolution r = empty_resolution();
    if (!chain->len || depth > 10 || !ctx->count) return r;
    resolve_first(ctx, line, &chain->items[0], depth, &r);
    for (size_t i = 1; i < chain->len; i++) {
        StrView name = str_view(&chain->items[i].name);
        vb_resolved_local_free(&r.local);
        VbLookupRef hit = missing;
        if (r.type.index >= 0) {
            hit = member_named(ctx, r.type, name);
        } else if (r.is_ns) {
            hit = namespace_member(ctx, str_view(&r.namespace_name), name);
            if (hit.index < 0) {
                Str qualified = str_from(str_view(&r.namespace_name));
                if (qualified.len) str_push(&qualified, '.');
                str_append(&qualified, name);
                if (namespace_prefix(ctx, str_view(&qualified)).ptr) {
                    clear_value(&r);
                    r.is_ns = true;
                    r.namespace_name = qualified;
                    r.decl = missing;
                    continue;
                }
                str_free(&qualified);
            }
        }
        if (hit.index < 0) {
            vb_resolution_free(&r);
            return r;
        }
        r.decl = hit;
        value_of_decl(ctx, &r, hit);
    }
    r.ok = r.decl.index >= 0 || r.local.found || r.type.index >= 0 || r.is_ns || r.type_text.len;
    return r;
}

VbResolution vb_resolve_chain(const VbResolveContext *ctx, int line, const VbChain *chain) {
    return resolve_chain(ctx, line, chain, 0);
}

static VbResolution resolve_at(const VbResolveContext *ctx, const VbLexTokens *tokens, int line, int index) {
    VbResolution result = empty_resolution();
    if (index < 0 || !ctx->count) return result;
    const VbLexToken *token = &tokens->items[index];
    if (!vb_lsp_token_is_name(token)) return result;
    const VbLookupFile *file = ctx->files[0];
    const VbDeclIndices *matches = vb_decl_index_find(&file->index, false, vb_lsp_token_name(token));
    for (size_t i = 0; i < matches->len; i++) {
        int decl = matches->items[i];
        VbDeclRange sel = file->declarations.items[decl].selection;
        if (sel.line == line && sel.col == token->col) {
            result.decl = (VbLookupRef){0, decl};
            result.ok = true;
            return result;
        }
    }
    VbChain parts = vb_chain_backward(tokens->items, tokens->len, index);
    if (parts.len == 1 && !parts.items[0].is_new && index > 0 &&
        vb_lsp_token_is_dot(&tokens->items[index - 1])) {
        // The receiver of a With block or object initializer is absent.
        vb_chain_free(&parts);
        return result;
    }
    size_t next = (size_t)index + 1;
    if (parts.len && next < tokens->len && tokens->items[next].kind == VB_LEX_OPERATOR &&
        sv_eq_cstr(tokens->items[next].text, "(")) parts.items[parts.len - 1].call = true;
    result = vb_resolve_chain(ctx, line, &parts);
    vb_chain_free(&parts);
    return result;
}

const char *vb_lsp_kind_word(VbDeclKind kind) {
    static const char *const words[] = {
        [VB_DECL_NAMESPACE] = "namespace", [VB_DECL_CLASS] = "class", [VB_DECL_STRUCTURE] = "structure",
        [VB_DECL_MODULE] = "module", [VB_DECL_INTERFACE] = "interface", [VB_DECL_ENUM] = "enum",
        [VB_DECL_ENUM_MEMBER] = "enum-member", [VB_DECL_SUB] = "sub", [VB_DECL_FUNCTION] = "function",
        [VB_DECL_CONSTRUCTOR] = "constructor", [VB_DECL_PROPERTY] = "property", [VB_DECL_FIELD] = "field",
        [VB_DECL_CONST] = "const", [VB_DECL_EVENT] = "event", [VB_DECL_DELEGATE] = "delegate",
        [VB_DECL_DECLARE] = "declare", [VB_DECL_OPERATOR] = "operator"
    };
    return (size_t)kind < sizeof(words) / sizeof(words[0]) ? words[kind] : "";
}

static void append_documentation(Str *out, Str doc) {
    if (doc.len) {
        str_append_cstr(out, "\n\n");
        str_append(out, str_view(&doc));
    }
    str_free(&doc);
}

static Str hover_local(const VbResolveContext *ctx, const VbResolution *result, int line) {
    const VbResolvedLocal *local = &result->local;
    const VbDeclaration *type = result->type.index >= 0 ? declaration(ctx, result->type) : NULL;
    Str out = str_from_cstr("```vb\n");
    if (local->parameter) {
        str_append_cstr(&out, "(parameter) ");
        str_append(&out, str_view(&local->param_text));
    } else {
        str_append_cstr(&out, "Dim ");
        str_append(&out, str_view(&local->name));
        const Str *name = local->type.len ? &local->type : type ? &type->name : &result->type_text;
        if (name->len) {
            str_append_cstr(&out, " As ");
            str_append(&out, str_view(name));
        }
    }
    str_append_cstr(&out, "\n```");
    if (local->parameter) {
        VbLookupRef member = vb_resolve_enclosing(ctx, line, true);
        if (member.index >= 0)
            append_documentation(&out, vb_lsp_doc_param(str_view(&declaration(ctx, member)->doc),
                                                       str_view(&local->name)));
    }
    if (type) {
        str_append_cstr(&out, "\n\n`");
        str_append(&out, str_view(&type->qualified));
        str_push(&out, '`');
        Str summary = vb_lsp_doc_first_sentence(str_view(&type->doc));
        if (summary.len) {
            str_append_cstr(&out, ": ");
            str_append(&out, str_view(&summary));
        }
        str_free(&summary);
    }
    return out;
}

static size_t count_overloads(const VbResolveContext *ctx, const VbDeclaration *decl) {
    size_t total = 0;
    for (size_t i = 0; i < ctx->count; i++) {
        const VbLookupFile *file = ctx->files[i];
        const VbDeclIndices *members = vb_decl_index_find(&file->index, true, str_view(&decl->container));
        for (size_t j = 0; j < members->len; j++) {
            const VbDeclaration *other = &file->declarations.items[members->items[j]];
            if (vb_lex_iequals(str_view(&other->name), str_view(&decl->name)) &&
                !sv_eq(str_view(&other->signature), str_view(&decl->signature))) total++;
        }
    }
    return total;
}

static Str hover_declaration(const VbResolveContext *ctx, const VbDeclaration *d) {
    Str out = vb_lsp_declaration_markdown(d);
    if (enclosing_kind(d->kind, true) || d->kind == VB_DECL_DECLARE) {
        size_t overloads = count_overloads(ctx, d);
        if (overloads) str_appendf(&out, "\n\n(+%zu overload%s)", overloads, overloads > 1 ? "s" : "");
    }
    return out;
}

VbNativeHover vb_lsp_hover(const VbResolveContext *ctx, int line, int col) {
    VbNativeHover out = {0};
    const VbLexTokens *tokens = vb_lsp_source_tokens(ctx->source, (size_t)line);
    int index = vb_lsp_token_at(tokens, col);
    if (index < 0) return out;
    const VbLexToken *token = &tokens->items[index];
    out.range = (VbDeclRange){line, token->col, line, token->col + (int)token->text.len};
    VbResolution result = resolve_at(ctx, tokens, line, index);
    if (result.local.found) {
        out.text = hover_local(ctx, &result, line);
        out.found = true;
    } else if (result.decl.index >= 0) {
        out.text = hover_declaration(ctx, declaration(ctx, result.decl));
        out.found = true;
    } else if (result.is_ns) {
        out.text = str_from_cstr("```vb\nNamespace ");
        str_append(&out.text, str_view(&result.namespace_name));
        str_append_cstr(&out.text, "\n```");
        out.found = true;
    }
    vb_resolution_free(&result);
    return out;
}

VbNativeDefinition vb_lsp_definition(const VbResolveContext *ctx, int line, int col) {
    VbNativeDefinition out = {0};
    const VbLexTokens *tokens = vb_lsp_source_tokens(ctx->source, (size_t)line);
    VbResolution result = resolve_at(ctx, tokens, line, vb_lsp_token_at(tokens, col));
    if (result.local.found) {
        const VbResolvedLocal *local = &result.local;
        out.range = (VbDeclRange){local->line, local->col, local->line, local->col + (int)local->name.len};
        out.found = true;
    } else if (result.decl.index >= 0) {
        out.range = declaration(ctx, result.decl)->selection;
        out.file = result.decl.file;
        out.found = true;
    }
    vb_resolution_free(&result);
    return out;
}

typedef struct SignatureToken {
    VbLexToken token;
    int line;
} SignatureToken;

typedef ARRAY(SignatureToken) SignatureTokens;

static bool signature_op(const VbLexToken *token, const char *op) {
    return token->kind == VB_LEX_OPERATOR && sv_eq_cstr(token->text, op);
}

static VbChain signature_chain(const VbResolveContext *ctx, int line, int col, int *callee_line, int *commas) {
    SignatureTokens tokens = ARRAY_INIT;
    for (int row = line > 10 ? line - 10 : 0; row <= line; row++) {
        const VbLexTokens *input = vb_lsp_source_tokens(ctx->source, (size_t)row);
        if (!input) continue;
        for (size_t i = 0; i < input->len; i++) {
            VbLexToken token = input->items[i];
            if (row == line && token.col >= col) break;
            if (token.kind == VB_LEX_COMMENT || token.kind == VB_LEX_CONTINUATION) continue;
            SignatureToken item = {token, row};
            array_push(&tokens, item);
        }
    }
    int depth = 0, open = -1;
    for (size_t i = tokens.len; i-- > 0;) {
        const VbLexToken *token = &tokens.items[i].token;
        if (signature_op(token, ")") || signature_op(token, "}")) {
            depth++;
        } else if (signature_op(token, "{")) {
            if (!depth) break;
            depth--;
        } else if (signature_op(token, "(")) {
            if (!depth) {
                open = (int)i;
                break;
            }
            depth--;
        } else if (!depth && signature_op(token, ",")) {
            (*commas)++;
        }
    }
    VbChain chain = ARRAY_INIT;
    if (open > 0 && vb_lsp_token_is_name(&tokens.items[open - 1].token)) {
        size_t last = (size_t)open - 1, first = last;
        *callee_line = tokens.items[last].line;
        while (first && tokens.items[first - 1].line == *callee_line) first--;
        VbLexTokens prefix = ARRAY_INIT;
        for (size_t i = first; i <= last; i++) array_push(&prefix, tokens.items[i].token);
        chain = vb_chain_backward(prefix.items, prefix.len, (int)prefix.len - 1);
        array_free(&prefix);
        if (chain.len) chain.items[chain.len - 1].call = true;
    }
    array_free(&tokens);
    return chain;
}

static const VbDeclaration *pick_signature(const VbResolveContext *ctx, const VbResolution *r,
                                           bool constructor, size_t commas) {
    const VbDeclaration *fallback = NULL;
    if (constructor) {
        VbLookupRefs members = vb_lookup_members(ctx->files, ctx->count, r->type);
        for (size_t i = 0; i < members.len; i++) {
            const VbDeclaration *member = declaration(ctx, members.items[i]);
            if (!vb_lex_iequals(str_view(&member->name), SV_LIT("New"))) continue;
            if (!fallback) fallback = member;
            if (member->params.len > commas) {
                fallback = member;
                break;
            }
        }
        array_free(&members);
        return fallback;
    }
    if (r->decl.index < 0) return NULL;
    const VbDeclaration *decl = declaration(ctx, r->decl);
    if (!enclosing_kind(decl->kind, true) && decl->kind != VB_DECL_DECLARE && decl->kind != VB_DECL_DELEGATE)
        return NULL;
    for (size_t i = 0; i < ctx->count; i++) {
        const VbLookupFile *file = ctx->files[i];
        const VbDeclIndices *members = vb_decl_index_find(&file->index, true, str_view(&decl->container));
        for (size_t j = 0; j < members->len; j++) {
            const VbDeclaration *candidate = &file->declarations.items[members->items[j]];
            if (!vb_lex_iequals(str_view(&candidate->name), str_view(&decl->name)) ||
                (!enclosing_kind(candidate->kind, true) && candidate->kind != VB_DECL_DECLARE)) continue;
            if (!fallback) fallback = candidate;
            if (candidate->params.len > commas) return candidate;
        }
    }
    return fallback ? fallback : decl;
}

VbNativeSignature vb_lsp_signature(const VbResolveContext *ctx, int line, int col) {
    VbNativeSignature out = {0};
    if (line < 0 || (size_t)line >= vb_lsp_source_line_count(ctx->source)) return out;
    int callee_line = 0, commas = 0;
    VbChain chain = signature_chain(ctx, line, col, &callee_line, &commas);
    if (!chain.len) return out;
    VbResolution resolved = vb_resolve_chain(ctx, callee_line, &chain);
    bool constructor = chain.len == 1 && chain.items[0].is_new;
    const VbDeclaration *decl = pick_signature(ctx, &resolved, constructor, (size_t)commas);
    vb_resolution_free(&resolved);
    vb_chain_free(&chain);
    if (!decl) return out;
    if (decl->kind == VB_DECL_CONSTRUCTOR) {
        StrView container = str_view(&decl->container);
        size_t dot = sv_rfind_char(container, '.');
        str_append_cstr(&out.label, "New ");
        str_append(&out.label, dot == SV_NPOS ? container : sv_tail(container, dot + 1));
    } else {
        str_append(&out.label, str_view(&decl->name));
    }
    str_push(&out.label, '(');
    for (size_t i = 0; i < decl->params.len; i++) {
        StrView param = str_view(&decl->params.items[i].text);
        if (i) str_append_cstr(&out.label, ", ");
        str_append(&out.label, param);
        strlist_push(&out.params, param);
    }
    str_push(&out.label, ')');
    if (decl->type.len) {
        str_append_cstr(&out.label, " As ");
        str_append(&out.label, str_view(&decl->type));
    }
    size_t count = decl->params.len;
    out.active_param = (size_t)commas < count ? commas : count ? (int)(count - 1) : 0;
    out.documentation = vb_lsp_doc_summary(str_view(&decl->doc));
    if ((size_t)commas < count) {
        StrView name = str_view(&decl->params.items[commas].name);
        Str param_doc = vb_lsp_doc_param(str_view(&decl->doc), name);
        if (param_doc.len) {
            if (out.documentation.len) str_append_cstr(&out.documentation, "\n\n");
            str_push(&out.documentation, '`');
            str_append(&out.documentation, name);
            str_append_cstr(&out.documentation, "`: ");
            str_append(&out.documentation, str_view(&param_doc));
        }
        str_free(&param_doc);
    }
    out.found = true;
    return out;
}

void vb_lsp_signature_free(VbNativeSignature *signature) {
    str_free(&signature->label);
    str_free(&signature->documentation);
    strlist_free(&signature->params);
}
