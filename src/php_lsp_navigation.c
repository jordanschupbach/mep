#include "php_lsp_navigation.h"

#include <ctype.h>
#include <string.h>

#include "php_lsp_doc.h"

static PhpLspRange token_range(const PhpToken *token) {
    return (PhpLspRange){token->line, token->col, token->line, token->col + (int)token->text.len};
}

bool php_lsp_local_definition(const PhpTypeContext *ctx, int token, PhpLspRange *range) {
    if (token < 0 || (size_t)token >= ctx->tokens->len) return false;
    const PhpToken *items = ctx->tokens->items;
    const PhpToken *target = &items[token];
    if (target->kind != PHP_TOK_VARIABLE) return false;
    const int prev = php_lsp_previous_token(ctx->tokens, token);
    if (prev >= 0 && items[prev].kind == PHP_TOK_OPERATOR && sv_eq_cstr(items[prev].text, "::")) return false;
    for (int i = php_lsp_scope_start(ctx, token); i <= token; ++i) {
        if (items[i].kind == PHP_TOK_VARIABLE && sv_eq(items[i].text, target->text)) {
            *range = token_range(&items[i]);
            return true;
        }
    }
    return false;
}

static bool declaration_at(const PhpDecls *decls, const PhpToken *token) {
    for (size_t i = 0; i < decls->declarations.len; ++i) {
        const PhpLspRange range = decls->declarations.items[i].sel;
        if (range.line == token->line && range.col == token->col) return true;
    }
    return false;
}

PhpReferences php_lsp_references(const PhpTypeContext *ctx, int token) {
    PhpReferences refs = ARRAY_INIT;
    if (token < 0 || (size_t)token >= ctx->tokens->len) return refs;
    const PhpToken *target = &ctx->tokens->items[token];
    const bool variable = target->kind == PHP_TOK_VARIABLE;
    if (!variable && target->kind != PHP_TOK_NAME) return refs;

    const PhpDecls *decls = &ctx->document->symbols;
    size_t start = 0, end = ctx->tokens->len;
    if (variable && !sv_eq_cstr(target->text, "$this")) {
        const unsigned kinds = (1u << PHP_DECL_FUNCTION) | (1u << PHP_DECL_METHOD);
        const int fn = php_lsp_enclosing(decls, target->line, kinds);
        if (fn >= 0) {
            const PhpLspRange range = decls->declarations.items[fn].range;
            const size_t after = (size_t)range.end_line + 1;
            start = (size_t)php_lsp_scope_start(ctx, token);
            if (after < ctx->line_count) end = ctx->line_starts[after];
        }
    }
    for (size_t i = start; i < end; ++i) {
        const PhpToken *item = &ctx->tokens->items[i];
        if (item->kind != target->kind) continue;
        const bool same = variable ? sv_eq(item->text, target->text) :
                                     sv_eq_ignore_ascii_case(item->text, target->text);
        if (!same) continue;
        const PhpReference ref = {token_range(item), variable ? refs.len == 0 : declaration_at(decls, item)};
        array_push(&refs, ref);
    }
    return refs;
}

void php_lsp_references_free(PhpReferences *refs) { array_free(refs); }

StrView php_lsp_prepare_rename(const PhpTokens *tokens, int token, PhpLspRange *range) {
    if (token < 0 || (size_t)token >= tokens->len) return (StrView){0};
    const PhpToken *item = &tokens->items[token];
    if ((item->kind != PHP_TOK_VARIABLE && item->kind != PHP_TOK_NAME) || sv_eq_cstr(item->text, "$this"))
        return (StrView){0};
    if (item->kind == PHP_TOK_NAME && sv_find_char(item->text, '\\', 0) != SV_NPOS) return (StrView){0};
    *range = token_range(item);
    return item->text;
}

static bool valid_name(StrView name) {
    if (!name.len) return false;
    const unsigned char first = (unsigned char)name.ptr[0];
    if (!(isalpha(first) || first == '_' || first >= 0x80)) return false;
    for (size_t i = 1; i < name.len; ++i) {
        const unsigned char c = (unsigned char)name.ptr[i];
        if (!(isalnum(c) || c == '_' || c >= 0x80)) return false;
    }
    return true;
}

static Str rename_spelling(StrView old_name, StrView new_name, Str *error) {
    Str name = {0};
    if (!old_name.len) {
        str_append_cstr(error, "nothing to rename here");
        return name;
    }
    const bool variable = old_name.ptr[0] == '$';
    const bool has_dollar = new_name.len && new_name.ptr[0] == '$';
    const StrView identifier = variable && has_dollar ? sv_tail(new_name, 1) : new_name;
    if (!valid_name(identifier)) {
        str_append_cstr(error, "not a valid PHP name: ");
        str_append(error, new_name);
        return name;
    }
    if (!variable && php_is_keyword(identifier)) {
        str_append(error, identifier);
        str_append_cstr(error, " is a reserved word");
        return name;
    }
    if (variable && !has_dollar) str_append_cstr(&name, "$");
    str_append(&name, new_name);
    return name;
}

static bool token_is(const PhpTokens *tokens, int index, PhpTokenKind kind, const char *word) {
    return index >= 0 && tokens->items[index].kind == kind &&
           sv_eq_ignore_ascii_case(tokens->items[index].text, sv_from_cstr(word));
}

static PhpDeclRef class_named(const PhpTypeContext *ctx, StrView name) {
    PhpDeclRef ref;
    php_lsp_class_named(ctx->files, ctx->file_count, name, &ref);
    return ref;
}

static const PhpDecl *decl_at(PhpDeclRef ref) {
    return &ref.file->symbols.declarations.items[ref.index];
}

static StrView simple_name(StrView name) {
    const size_t slash = sv_rfind_char(name, '\\');
    return slash == SV_NPOS ? name : sv_tail(name, slash + 1);
}

static StrView without_slashes(StrView name) {
    while (name.len && name.ptr[0] == '\\') name = sv_tail(name, 1);
    return name;
}

static bool self_name(StrView name) {
    return sv_eq_ignore_ascii_case(name, SV_LIT("self")) || sv_eq_ignore_ascii_case(name, SV_LIT("static"));
}

static PhpDeclRefs matching_names(const PhpTypeContext *ctx, StrView name, unsigned kinds) {
    PhpDeclRefs refs = php_lsp_lookup_files(ctx->files, ctx->file_count, false, name);
    size_t count = 0;
    for (size_t i = 0; i < refs.len && count < 8; ++i) {
        if (kinds & (1u << decl_at(refs.items[i])->kind)) refs.items[count++] = refs.items[i];
    }
    refs.len = count;
    return refs;
}

static Str static_receiver(const PhpTypeContext *ctx, StrView name) {
    if (self_name(name)) return str_from(ctx->self);
    if (sv_eq_ignore_ascii_case(name, SV_LIT("parent"))) {
        const PhpDeclRef self = class_named(ctx, ctx->self);
        if (self.file && decl_at(self)->bases.len) return str_from(str_view(&decl_at(self)->bases.items[0]));
        return (Str){0};
    }
    return php_lsp_resolve_class(ctx->region, name);
}

static PhpDeclRefs member_refs(const PhpTypeContext *ctx, const PhpToken *token, int access, bool is_static,
                              bool call) {
    const int end = php_lsp_previous_token(ctx->tokens, access);
    const int start = php_lsp_chain_start(ctx->tokens, end);
    const bool variable = token->kind == PHP_TOK_VARIABLE;
    const StrView name = variable ? sv_tail(token->text, 1) : token->text;
    PhpType recv = {0};
    if (is_static && start >= 0 && start == end && ctx->tokens->items[end].kind == PHP_TOK_NAME) {
        recv.cls = static_receiver(ctx, ctx->tokens->items[end].text);
    } else if (start >= 0) {
        recv = php_lsp_expression_type(ctx, start, end);
    }
    if (!recv.cls.len || recv.list) {
        str_free(&recv.cls);
        const unsigned kinds = (1u << PHP_DECL_METHOD) | (1u << PHP_DECL_PROPERTY) |
                               (1u << PHP_DECL_CLASS_CONST) | (1u << PHP_DECL_ENUM_CASE);
        return matching_names(ctx, name, kinds);
    }
    const PhpDeclRef cls = class_named(ctx, str_view(&recv.cls));
    str_free(&recv.cls);
    const bool property = variable || (!is_static && !call);
    PhpDeclRefs refs = php_lsp_members(ctx->files, ctx->file_count, cls, &name, property);
    if (!refs.len && !variable) {
        php_lsp_refs_free(&refs);
        refs = php_lsp_members(ctx->files, ctx->file_count, cls, &name, !property);
    }
    return refs;
}

static PhpDeclRefs function_refs(const PhpTypeContext *ctx, StrView name) {
    const StrView imported = php_lsp_import(ctx->region, name, true);
    const StrView wanted = without_slashes(imported.len ? imported : name);
    Str qualified = str_from(str_view(&ctx->region->ns));
    if (qualified.len) str_append_cstr(&qualified, "\\");
    str_append(&qualified, wanted);
    PhpDeclRefs names = php_lsp_lookup_files(ctx->files, ctx->file_count, false, simple_name(wanted));
    PhpDeclRefs refs = ARRAY_INIT;
    for (size_t i = 0; i < names.len; ++i) {
        const PhpDeclRef ref = names.items[i];
        const PhpDecl *decl = decl_at(ref);
        if (decl->kind != PHP_DECL_FUNCTION) continue;
        const StrView fqn = str_view(&decl->qualified);
        array_push(&refs, ref);
        if (sv_eq_ignore_ascii_case(fqn, str_view(&qualified)) || sv_eq_ignore_ascii_case(fqn, wanted)) {
            for (size_t j = refs.len - 1; j > 0; --j) refs.items[j] = refs.items[j - 1];
            refs.items[0] = ref;
        }
    }
    str_free(&qualified);
    php_lsp_refs_free(&names);
    return refs;
}

static bool in_use_statement(const PhpTokens *tokens, int previous, int line) {
    for (int i = previous; i >= 0; i = php_lsp_previous_token(tokens, i)) {
        if (token_is(tokens, i, PHP_TOK_KEYWORD, "use")) return true;
        if (token_is(tokens, i, PHP_TOK_OPERATOR, "{")) continue;
        if (tokens->items[i].line < line - 20 || token_is(tokens, i, PHP_TOK_OPERATOR, ";") ||
            token_is(tokens, i, PHP_TOK_OPERATOR, "}") || token_is(tokens, i, PHP_TOK_OPERATOR, "(")) break;
    }
    return false;
}

PhpDeclRefs php_lsp_resolve_token(const PhpTypeContext *ctx, int token) {
    PhpDeclRefs refs = ARRAY_INIT;
    if (token < 0 || (size_t)token >= ctx->tokens->len) return refs;
    const PhpTokens *tokens = ctx->tokens;
    const PhpToken *item = &tokens->items[token];
    const int previous = php_lsp_previous_token(tokens, token);
    const int next = php_lsp_next_token(tokens, token);
    const bool call = token_is(tokens, next, PHP_TOK_OPERATOR, "(");
    const bool is_static = token_is(tokens, previous, PHP_TOK_OPERATOR, "::");
    const bool is_arrow = token_is(tokens, previous, PHP_TOK_OPERATOR, "->") ||
                          token_is(tokens, previous, PHP_TOK_OPERATOR, "?->");
    if ((is_static || is_arrow) && (item->kind == PHP_TOK_NAME || item->kind == PHP_TOK_KEYWORD ||
                                   (is_static && item->kind == PHP_TOK_VARIABLE))) {
        return member_refs(ctx, item, previous, is_static, call);
    }
    if (item->kind != PHP_TOK_NAME) return refs;
    const StrView name = item->text;
    if (call && !token_is(tokens, previous, PHP_TOK_KEYWORD, "new")) {
        refs = function_refs(ctx, name);
        if (refs.len) return refs;
        php_lsp_refs_free(&refs);
    }
    if (self_name(name)) {
        const PhpDeclRef cls = class_named(ctx, ctx->self);
        if (cls.file) array_push(&refs, cls);
        return refs;
    }
    Str resolved = {0};
    StrView fqn = without_slashes(name);
    if (!in_use_statement(tokens, previous, item->line)) {
        resolved = php_lsp_resolve_class(ctx->region, name);
        fqn = str_view(&resolved);
    }
    const PhpDeclRef cls = class_named(ctx, fqn);
    str_free(&resolved);
    if (cls.file) {
        array_push(&refs, cls);
        return refs;
    }
    const unsigned kinds = (1u << PHP_DECL_CONST) | (1u << PHP_DECL_NAMESPACE) | (1u << PHP_DECL_FUNCTION);
    return matching_names(ctx, simple_name(name), kinds);
}

static int signature_callee(const PhpTypeContext *ctx, int line, int column, int *commas) {
    bool inside = false;
    const int token = php_lsp_token_at(ctx->tokens, ctx->line_starts, ctx->line_count, line, column, &inside);
    int depth = 0;
    for (int i = token; i >= 0 && i > token - 4000; --i) {
        const PhpToken *item = &ctx->tokens->items[i];
        if (i == token && item->line == line && item->col >= column) continue;
        if (item->kind != PHP_TOK_OPERATOR) continue;
        const StrView text = item->text;
        if (sv_eq_cstr(text, ")") || sv_eq_cstr(text, "]") || sv_eq_cstr(text, "}")) {
            ++depth;
        } else if (sv_eq_cstr(text, "(") || sv_eq_cstr(text, "[") || sv_eq_cstr(text, "{")) {
            if (!depth) return sv_eq_cstr(text, "(") ? php_lsp_previous_token(ctx->tokens, i) : -1;
            --depth;
        } else if (!depth && sv_eq_cstr(text, ",")) {
            ++*commas;
        } else if (!depth && sv_eq_cstr(text, ";")) {
            break;
        }
    }
    return -1;
}

static void context_at(PhpTypeContext *ctx, int line) {
    const PhpDecls *decls = &ctx->document->symbols;
    const unsigned kinds = (1u << PHP_DECL_CLASS) | (1u << PHP_DECL_INTERFACE) |
                           (1u << PHP_DECL_TRAIT) | (1u << PHP_DECL_ENUM);
    const int owner = php_lsp_enclosing(decls, line, kinds);
    ctx->region = php_lsp_region_at(decls, line);
    ctx->self = owner >= 0 ? str_view(&decls->declarations.items[owner].qualified) : SV_LIT("");
}

static PhpDeclRefs signature_refs(PhpTypeContext ctx, int callee) {
    const PhpToken *item = &ctx.tokens->items[callee];
    context_at(&ctx, item->line);
    const int previous = php_lsp_previous_token(ctx.tokens, callee);
    if (item->kind == PHP_TOK_NAME && token_is(ctx.tokens, previous, PHP_TOK_KEYWORD, "new")) {
        Str resolved = {0};
        StrView name = ctx.self;
        if (!self_name(item->text)) {
            resolved = php_lsp_resolve_class(ctx.region, item->text);
            name = str_view(&resolved);
        }
        const PhpDeclRef cls = class_named(&ctx, name);
        str_free(&resolved);
        const StrView constructor = SV_LIT("__construct");
        return php_lsp_members(ctx.files, ctx.file_count, cls, &constructor, false);
    }
    if (item->kind == PHP_TOK_NAME || item->kind == PHP_TOK_KEYWORD) return php_lsp_resolve_token(&ctx, callee);
    return (PhpDeclRefs){0};
}

static void signature_doc(PhpSignature *sig, const PhpDecl *decl) {
    const StrView doc = str_view(&decl->doc);
    sig->documentation = php_doc_markdown(doc);
    if ((size_t)sig->active_param >= decl->params.len) return;
    const StrView name = str_view(&decl->params.items[sig->active_param].name);
    PhpParsedDoc parsed = php_doc_parse(doc);
    for (size_t i = 0; i < parsed.tags.len; ++i) {
        const PhpDocTag *tag = &parsed.tags.items[i];
        if (!sv_eq_ignore_ascii_case(str_view(&tag->tag), SV_LIT("param")) ||
            (name.len && !sv_eq(name, str_view(&tag->name)))) continue;
        if (tag->text.len) {
            Str prefix = str_from_cstr("`");
            str_append(&prefix, str_view(&tag->name));
            str_append_cstr(&prefix, "`: ");
            str_append(&prefix, str_view(&tag->text));
            str_append_cstr(&prefix, "\n\n");
            str_insert(&sig->documentation, 0, str_view(&prefix));
            str_free(&prefix);
        }
        break;
    }
    php_doc_free(&parsed);
}

PhpSignature php_lsp_signature(const PhpTypeContext *ctx, int line, int column) {
    PhpSignature sig = {0};
    int commas = 0;
    const int callee = signature_callee(ctx, line, column, &commas);
    if (callee < 0) return sig;
    PhpDeclRefs refs = signature_refs(*ctx, callee);
    for (size_t i = 0; i < refs.len; ++i) {
        const PhpDecl *decl = decl_at(refs.items[i]);
        if (decl->kind != PHP_DECL_METHOD && decl->kind != PHP_DECL_FUNCTION) continue;
        sig.label = str_from(str_view(&decl->name));
        str_push(&sig.label, '(');
        for (size_t j = 0; j < decl->params.len; ++j) {
            const StrView param = str_view(&decl->params.items[j].text);
            if (j) str_append_cstr(&sig.label, ", ");
            str_append(&sig.label, param);
            strlist_push(&sig.params, param);
        }
        str_push(&sig.label, ')');
        if (decl->type.len) {
            str_append_cstr(&sig.label, ": ");
            str_append(&sig.label, str_view(&decl->type));
        }
        sig.active_param = commas;
        if (decl->params.len && (size_t)commas >= decl->params.len && decl->params.items[decl->params.len - 1].variadic)
            sig.active_param = (int)decl->params.len - 1;
        signature_doc(&sig, decl);
        break;
    }
    php_lsp_refs_free(&refs);
    return sig;
}

void php_lsp_signature_free(PhpSignature *signature) {
    str_free(&signature->label);
    str_free(&signature->documentation);
    strlist_free(&signature->params);
}

Str php_lsp_decl_markdown(const PhpDecl *decl) {
    Str text = str_from_cstr("```php\n");
    str_append(&text, str_view(&decl->signature));
    str_append_cstr(&text, "\n```");
    Str body = php_doc_markdown(str_view(&decl->doc));
    if (body.len) {
        str_append_cstr(&text, "\n\n");
        str_append(&text, str_view(&body));
    }
    str_free(&body);
    if (decl->container.len && (decl->kind == PHP_DECL_METHOD || decl->kind == PHP_DECL_PROPERTY ||
                                decl->kind == PHP_DECL_CLASS_CONST || decl->kind == PHP_DECL_ENUM_CASE)) {
        str_append_cstr(&text, "\n\n*in* `");
        str_append(&text, str_view(&decl->container));
        str_push(&text, '`');
    }
    return text;
}

static Str variable_hover(const PhpTypeContext *ctx, int token) {
    const StrView name = ctx->tokens->items[token].text;
    const bool self = sv_eq_cstr(name, "$this");
    PhpType type = self ? (PhpType){.cls = str_from(ctx->self)} : php_lsp_variable_type(ctx, token, name);
    Str text = {0};
    if (type.cls.len) {
        text = str_from_cstr("```php\n");
        str_append(&text, name);
        str_append_cstr(&text, ": ");
        str_append(&text, str_view(&type.cls));
        if (type.list) str_append_cstr(&text, "[]");
        str_append_cstr(&text, "\n```");
        if (!self) {
            const PhpDeclRef cls = class_named(ctx, str_view(&type.cls));
            if (cls.file) {
                Str summary = php_doc_summary(str_view(&decl_at(cls)->doc));
                if (summary.len) {
                    str_append_cstr(&text, "\n\n");
                    str_append(&text, str_view(&summary));
                }
                str_free(&summary);
            }
        }
    }
    str_free(&type.cls);
    return text;
}

static Str hover_refs(const PhpTypeContext *ctx, int token) {
    Str text = {0};
    StrView shown[3];
    size_t count = 0;
    PhpDeclRefs refs = php_lsp_resolve_token(ctx, token);
    for (size_t i = 0; i < refs.len && count < sizeof(shown) / sizeof(shown[0]); ++i) {
        const PhpDecl *decl = decl_at(refs.items[i]);
        const StrView signature = str_view(&decl->signature);
        size_t j = 0;
        while (j < count && !sv_eq(shown[j], signature)) ++j;
        if (j < count) continue;
        shown[count++] = signature;
        if (text.len) str_append_cstr(&text, "\n\n---\n\n");
        Str markdown = php_lsp_decl_markdown(decl);
        str_append(&text, str_view(&markdown));
        str_free(&markdown);
    }
    php_lsp_refs_free(&refs);
    return text;
}

Str php_lsp_hover(PhpTypeContext ctx, int line, int column, PhpLspRange *range) {
    *range = (PhpLspRange){0};
    bool inside = false;
    const int token = php_lsp_token_at(ctx.tokens, ctx.line_starts, ctx.line_count, line, column, &inside);
    if (token < 0) return (Str){0};
    const PhpToken *item = &ctx.tokens->items[token];
    if (!inside && (item->line != line || item->col + (int)item->text.len != column)) return (Str){0};
    if (item->kind != PHP_TOK_NAME && item->kind != PHP_TOK_VARIABLE && item->kind != PHP_TOK_KEYWORD) return (Str){0};
    *range = token_range(item);
    const PhpDecls *decls = &ctx.document->symbols;
    for (size_t i = 0; i < decls->declarations.len; ++i) {
        const PhpDecl *decl = &decls->declarations.items[i];
        if (decl->sel.line == item->line && decl->sel.col == item->col) {
            return php_lsp_decl_markdown(decl);
        }
    }
    context_at(&ctx, item->line);
    const int previous = php_lsp_previous_token(ctx.tokens, token);
    return item->kind == PHP_TOK_VARIABLE && !token_is(ctx.tokens, previous, PHP_TOK_OPERATOR, "::")
                 ? variable_hover(&ctx, token) : hover_refs(&ctx, token);
}

size_t php_lsp_definitions(PhpTypeContext ctx, int line, int column, PhpDefinition *out, size_t capacity) {
    if (!capacity) return 0;
    bool inside = false;
    const int token = php_lsp_token_at(ctx.tokens, ctx.line_starts, ctx.line_count, line, column, &inside);
    if (token < 0) return 0;
    PhpLspRange range;
    if (php_lsp_local_definition(&ctx, token, &range)) {
        out[0] = (PhpDefinition){SV_LIT(""), range};
        return 1;
    }
    context_at(&ctx, ctx.tokens->items[token].line);
    PhpDeclRefs refs = php_lsp_resolve_token(&ctx, token);
    const size_t count = refs.len < capacity ? refs.len : capacity;
    for (size_t i = 0; i < count; ++i) {
        const PhpDeclRef ref = refs.items[i];
        const StrView path = ref.file == ctx.document ? SV_LIT("") : str_view(&ref.file->path);
        out[i] = (PhpDefinition){path, decl_at(ref)->sel};
    }
    php_lsp_refs_free(&refs);
    return count;
}

static const char *kind_word(PhpDeclKind k) {
    switch (k) {
    case PHP_DECL_NAMESPACE: return "namespace";
    case PHP_DECL_CLASS: return "class";
    case PHP_DECL_INTERFACE: return "interface";
    case PHP_DECL_TRAIT: return "trait";
    case PHP_DECL_ENUM: return "enum";
    case PHP_DECL_FUNCTION: return "function";
    case PHP_DECL_METHOD: return "method";
    case PHP_DECL_PROPERTY: return "property";
    case PHP_DECL_CONST: return "const";
    case PHP_DECL_CLASS_CONST: return "const";
    case PHP_DECL_ENUM_CASE: return "case";
    }
    return "";
}

static Str declaration_name(const PhpDecl *decl) {
    Str name = {0};
    if (decl->kind == PHP_DECL_PROPERTY) str_push(&name, '$');
    str_append(&name, str_view(&decl->name));
    return name;
}

PhpOutline php_lsp_outline_row(const PhpDecl *decl) {
    return (PhpOutline){kind_word(decl->kind), declaration_name(decl),
                        php_doc_summary(str_view(&decl->doc)), str_view(&decl->qualified),
                        str_view(&decl->signature), decl->sel.line, decl->depth};
}

/* LSP SymbolKind values. */
static int symbol_kind(const PhpDecl *decl) {
    enum {
        NAMESPACE = 3, CLASS = 5, METHOD = 6, PROPERTY = 7, CONSTRUCTOR = 9, ENUM = 10,
        INTERFACE = 11, FUNCTION = 12, VARIABLE = 13, CONSTANT = 14, ENUM_MEMBER = 22,
    };
    switch (decl->kind) {
        case PHP_DECL_NAMESPACE: return NAMESPACE;
        case PHP_DECL_CLASS:
        case PHP_DECL_TRAIT: return CLASS;
        case PHP_DECL_INTERFACE: return INTERFACE;
        case PHP_DECL_ENUM: return ENUM;
        case PHP_DECL_FUNCTION: return FUNCTION;
        case PHP_DECL_METHOD:
            return sv_eq_ignore_ascii_case(str_view(&decl->name), SV_LIT("__construct")) ? CONSTRUCTOR : METHOD;
        case PHP_DECL_PROPERTY: return PROPERTY;
        case PHP_DECL_CONST:
        case PHP_DECL_CLASS_CONST: return CONSTANT;
        case PHP_DECL_ENUM_CASE: return ENUM_MEMBER;
    }
    return VARIABLE;
}

void php_lsp_symbol(const PhpDecl *decl, PhpSymbol *out) {
    StrView signature = str_view(&decl->signature);
    const bool truncate = signature.len > 120;
    if (truncate) signature.len = 117;
    Str detail = str_from(signature);
    if (truncate) str_append_cstr(&detail, "...");
    *out = (PhpSymbol){declaration_name(decl), detail, symbol_kind(decl), decl->range, decl->sel, decl->parent};
}

PhpTextEdits php_lsp_rename(const PhpTypeContext *ctx, int token, StrView new_name, Str *error) {
    PhpTextEdits edits = ARRAY_INIT;
    PhpLspRange range;
    const StrView old_name = php_lsp_prepare_rename(ctx->tokens, token, &range);
    Str spelling = rename_spelling(old_name, new_name, error);
    if (spelling.len) {
        PhpReferences refs = php_lsp_references(ctx, token);
        array_reserve(&edits, refs.len);
        for (size_t i = 0; i < refs.len; ++i) {
            const PhpTextEdit edit = {refs.items[i].range, str_from(str_view(&spelling))};
            array_push(&edits, edit);
        }
        php_lsp_references_free(&refs);
    }
    str_free(&spelling);
    return edits;
}

static const char *const keywords[] = {
    "abstract", "and", "array", "as", "break", "callable", "case", "catch", "class", "clone", "const", "continue",
    "declare", "default", "do", "echo", "else", "elseif", "empty", "enum", "extends", "false", "final", "finally",
    "fn", "for", "foreach", "function", "global", "if", "implements", "include", "include_once", "instanceof",
    "insteadof", "interface", "isset", "list", "match", "namespace", "new", "null", "or", "print", "private",
    "protected", "public", "readonly", "require", "require_once", "return", "self", "static", "switch", "throw",
    "trait", "true", "try", "unset", "use", "while", "xor", "yield",
};

// Common PHP functions (completion only).
static const char *const builtins[] = {
    "abs", "array_filter", "array_key_exists", "array_keys", "array_map", "array_merge", "array_pop", "array_push",
    "array_reduce", "array_reverse", "array_search", "array_shift", "array_slice", "array_sum", "array_unique",
    "array_values", "ceil", "count", "date", "define", "dirname", "explode", "fdiv", "file_exists",
    "file_get_contents", "file_put_contents", "floor", "fopen", "fclose", "fwrite", "getenv", "implode",
    "in_array", "intdiv", "is_array", "is_float", "is_infinite", "is_int", "is_nan", "is_null", "is_numeric",
    "is_string", "iterator_to_array", "json_decode", "json_encode", "ksort", "log", "max", "min", "number_format",
    "preg_match", "preg_replace", "preg_split", "printf", "print_r", "range", "round", "rtrim", "sort", "sprintf",
    "sqrt", "str_contains", "str_ends_with", "str_pad", "str_repeat", "str_replace", "str_starts_with", "strlen",
    "strtolower", "strtoupper", "substr", "trim", "usort", "var_dump", "var_export",
};

enum {
    COMPLETION_TEXT = 1, COMPLETION_METHOD = 2, COMPLETION_FUNCTION = 3,
    COMPLETION_CONSTRUCTOR = 4, COMPLETION_VARIABLE = 6, COMPLETION_CLASS = 7,
    COMPLETION_INTERFACE = 8, COMPLETION_MODULE = 9, COMPLETION_PROPERTY = 10,
    COMPLETION_ENUM = 13, COMPLETION_KEYWORD = 14, COMPLETION_ENUM_MEMBER = 20,
    COMPLETION_CONSTANT = 21,
};

static int completion_kind(const PhpDecl *decl) {
    switch (decl->kind) {
        case PHP_DECL_NAMESPACE: return COMPLETION_MODULE;
        case PHP_DECL_CLASS:
        case PHP_DECL_TRAIT: return COMPLETION_CLASS;
        case PHP_DECL_INTERFACE: return COMPLETION_INTERFACE;
        case PHP_DECL_ENUM: return COMPLETION_ENUM;
        case PHP_DECL_FUNCTION: return COMPLETION_FUNCTION;
        case PHP_DECL_METHOD:
            return sv_eq_ignore_ascii_case(str_view(&decl->name), SV_LIT("__construct"))
                       ? COMPLETION_CONSTRUCTOR : COMPLETION_METHOD;
        case PHP_DECL_PROPERTY: return COMPLETION_PROPERTY;
        case PHP_DECL_CONST:
        case PHP_DECL_CLASS_CONST: return COMPLETION_CONSTANT;
        case PHP_DECL_ENUM_CASE: return COMPLETION_ENUM_MEMBER;
    }
    return COMPLETION_TEXT;
}

typedef struct {
    PhpTypeContext ctx;
    StrView prefix;
    StrMap seen;
    PhpCompletions items;
    int line, start, end;
} CompletionQuery;

static StrView without_dollar(StrView text) {
    return text.len && text.ptr[0] == '$' ? sv_tail(text, 1) : text;
}

static void complete_item(CompletionQuery *q, StrView label, int kind, StrView detail, StrView doc) {
    const StrView name = without_dollar(label);
    if (name.len < q->prefix.len ||
        !sv_eq_ignore_ascii_case((StrView){name.ptr, q->prefix.len}, q->prefix)) return;
    bool added;
    strmap_put(&q->seen, label, &added);
    if (!added) return;
    const PhpCompletion item = {
        str_from(label), str_from(detail), php_doc_markdown(doc), kind, q->start, q->end,
    };
    array_push(&q->items, item);
}

static bool visible_member(const PhpDecl *decl, StrView self, bool arrow, bool static_access) {
    if (decl->visibility && strcmp(decl->visibility, "public")) {
        if (!self.len) return false;
        if (!strcmp(decl->visibility, "private") && !sv_eq_ignore_ascii_case(str_view(&decl->container), self))
            return false;
    }
    const StrView name = str_view(&decl->name);
    if (sv_eq_ignore_ascii_case(name, SV_LIT("__construct")) ||
        (decl->kind == PHP_DECL_METHOD && sv_starts_with(name, SV_LIT("__")))) return false;
    if (arrow) return decl->kind != PHP_DECL_CLASS_CONST && decl->kind != PHP_DECL_ENUM_CASE &&
                      (decl->kind != PHP_DECL_PROPERTY || !decl->is_static);
    return !static_access || decl->is_static || (decl->kind != PHP_DECL_METHOD && decl->kind != PHP_DECL_PROPERTY);
}

static void complete_members(CompletionQuery *q, int access_column, bool arrow) {
    const PhpTypeContext *ctx = &q->ctx;
    const PhpTokens *tokens = ctx->tokens;
    bool inside = false;
    int access = php_lsp_token_at(tokens, ctx->line_starts, ctx->line_count, q->line, access_column, &inside);
    if (access >= 0 && !token_is(tokens, access, PHP_TOK_OPERATOR, "->") &&
        !token_is(tokens, access, PHP_TOK_OPERATOR, "?->") && !token_is(tokens, access, PHP_TOK_OPERATOR, "::")) {
        access = php_lsp_token_at(tokens, ctx->line_starts, ctx->line_count, q->line, access_column - 1, &inside);
    }
    if (access < 0) return;
    const int end = php_lsp_previous_token(tokens, access);
    if (end < 0) return;
    const int start = php_lsp_chain_start(tokens, end);
    if (start < 0) return;
    bool static_access = !arrow;
    PhpType receiver;
    if (!arrow && start == end && tokens->items[end].kind == PHP_TOK_NAME) {
        const StrView name = tokens->items[end].text;
        receiver = (PhpType){.cls = static_receiver(ctx, name)};
        static_access = !sv_eq_ignore_ascii_case(name, SV_LIT("parent"));
    } else {
        receiver = php_lsp_expression_type(ctx, start, end);
    }
    PhpDeclRef cls = {0};
    if (receiver.cls.len && !receiver.list) cls = class_named(ctx, str_view(&receiver.cls));
    str_free(&receiver.cls);
    if (!cls.file) return;
    PhpDeclRefs refs = php_lsp_members(ctx->files, ctx->file_count, cls, NULL, false);
    for (size_t i = 0; i < refs.len; ++i) {
        const PhpDecl *decl = decl_at(refs.items[i]);
        if (!visible_member(decl, ctx->self, arrow, static_access)) continue;
        Str label = {0};
        if (!arrow && decl->kind == PHP_DECL_PROPERTY) label = declaration_name(decl);
        complete_item(q, label.len ? str_view(&label) : str_view(&decl->name), completion_kind(decl),
                      str_view(&decl->signature), str_view(&decl->doc));
        str_free(&label);
    }
    php_lsp_refs_free(&refs);
    if (!arrow) complete_item(q, SV_LIT("class"), COMPLETION_KEYWORD, SV_LIT("the class name as a string"), SV_LIT(""));
}

static void complete_variables(CompletionQuery *q) {
    const PhpTypeContext *ctx = &q->ctx;
    bool inside = false;
    const int token = php_lsp_token_at(ctx->tokens, ctx->line_starts, ctx->line_count, q->line,
                                      q->start ? q->start - 1 : 0, &inside);
    const size_t scope = (size_t)php_lsp_scope_start(ctx, token < 0 ? 0 : token);
    if (ctx->self.len) complete_item(q, SV_LIT("$this"), COMPLETION_VARIABLE, ctx->self, SV_LIT(""));
    const PhpDecls *decls = &ctx->document->symbols;
    const int fn = php_lsp_enclosing(decls, q->line, (1u << PHP_DECL_FUNCTION) | (1u << PHP_DECL_METHOD));
    if (fn >= 0) {
        const PhpDecl *decl = &decls->declarations.items[fn];
        for (size_t i = 0; i < decl->params.len; ++i) {
            const PhpDeclParam *param = &decl->params.items[i];
            complete_item(q, str_view(&param->name), COMPLETION_VARIABLE, str_view(&param->text), SV_LIT(""));
        }
    }
    const size_t end = ctx->line_starts[(size_t)q->line + 1];
    for (size_t i = scope; i < end && i < ctx->tokens->len; ++i) {
        const PhpToken *item = &ctx->tokens->items[i];
        if (item->kind == PHP_TOK_VARIABLE && (item->line != q->line || item->col != q->start))
            complete_item(q, item->text, COMPLETION_VARIABLE, SV_LIT(""), SV_LIT(""));
    }
    static const char *const globals[] = {"$_GET", "$_POST", "$_SERVER", "$_ENV", "$GLOBALS", "$argv", "$argc"};
    for (size_t i = 0; i < sizeof(globals) / sizeof(globals[0]); ++i)
        complete_item(q, sv_from_cstr(globals[i]), COMPLETION_VARIABLE, SV_LIT("superglobal"), SV_LIT(""));
}

static void complete_names(CompletionQuery *q, bool after_new) {
    const unsigned hidden = (1u << PHP_DECL_NAMESPACE) | (1u << PHP_DECL_METHOD) | (1u << PHP_DECL_PROPERTY) |
                            (1u << PHP_DECL_CLASS_CONST) | (1u << PHP_DECL_ENUM_CASE);
    if (!q->prefix.len || simple_name(q->prefix).len) {
        const size_t budget = 400;
        for (size_t i = 0; i < q->ctx.file_count && q->items.len < budget; ++i) {
            const PhpDecls *decls = &q->ctx.files[i]->symbols;
            for (size_t j = 0; j < decls->declarations.len && q->items.len < budget; ++j) {
                const PhpDecl *decl = &decls->declarations.items[j];
                if ((hidden & (1u << decl->kind)) || (after_new && decl->kind != PHP_DECL_CLASS)) continue;
                complete_item(q, str_view(&decl->name), completion_kind(decl),
                              str_view(&decl->qualified), str_view(&decl->doc));
            }
        }
    }
    if (after_new) return;
    for (size_t i = 0; i < sizeof(builtins) / sizeof(builtins[0]); ++i)
        complete_item(q, sv_from_cstr(builtins[i]), COMPLETION_FUNCTION, SV_LIT("PHP function"), SV_LIT(""));
    for (size_t i = 0; i < sizeof(keywords) / sizeof(keywords[0]); ++i)
        complete_item(q, sv_from_cstr(keywords[i]), COMPLETION_KEYWORD, SV_LIT(""), SV_LIT(""));
}

static bool identifier_char(unsigned char c) {
    return isalnum(c) || c == '_' || c >= 0x80;
}

PhpCompletions php_lsp_complete(PhpTypeContext ctx, StrView text, int line, int column) {
    if (column < 0) column = 0;
    if ((size_t)column > text.len) column = (int)text.len;
    int start = column;
    while (start > 0 && (identifier_char((unsigned char)text.ptr[start - 1]) || text.ptr[start - 1] == '\\')) --start;
    const bool variable = start > 0 && text.ptr[start - 1] == '$';
    if (variable) --start;
    int before = start;
    while (before > 0 && (text.ptr[before - 1] == ' ' || text.ptr[before - 1] == '\t')) --before;
    const StrView op = before >= 2 ? (StrView){text.ptr + before - 2, 2} : SV_LIT("");
    const bool arrow = sv_eq_cstr(op, "->");
    context_at(&ctx, line);
    CompletionQuery query = {
        .ctx = ctx, .prefix = without_dollar(sv_sub(text, (size_t)start, (size_t)(column - start))),
        .line = line, .start = start, .end = column,
    };
    strmap_init(&query.seen, sizeof(bool));
    if (arrow || sv_eq_cstr(op, "::")) {
        complete_members(&query, before - 2, arrow);
    } else if (variable) {
        complete_variables(&query);
    } else {
        const bool after_new = before >= 3 && sv_eq_cstr((StrView){text.ptr + before - 3, 3}, "new") &&
                               (before < 4 || !identifier_char((unsigned char)text.ptr[before - 4]));
        complete_names(&query, after_new);
    }
    strmap_free(&query.seen);
    return query.items;
}

void php_lsp_completions_free(PhpCompletions *items) {
    for (size_t i = 0; i < items->len; ++i) {
        str_free(&items->items[i].label);
        str_free(&items->items[i].detail);
        str_free(&items->items[i].documentation);
    }
    array_free(items);
}

static bool type_kind(PhpDeclKind kind) {
    return kind == PHP_DECL_CLASS || kind == PHP_DECL_INTERFACE || kind == PHP_DECL_TRAIT || kind == PHP_DECL_ENUM;
}

static bool qualified_suffix(StrView name, StrView suffix) {
    if (!suffix.len || name.len < suffix.len) return false;
    const size_t start = name.len - suffix.len;
    return sv_eq_ignore_ascii_case(sv_tail(name, start), suffix) &&
           (!start || name.ptr[start - 1] == '\\' || name.ptr[start - 1] == ':');
}

typedef struct {
    const PhpIndexedFile *const *files;
    size_t count;
    StrMap seen;
    PhpDeclRefs ranks[4];
} DocumentationQuery;

static bool remember(StrMap *seen, StrView key) {
    bool added;
    strmap_put(seen, key, &added);
    return added;
}

static void documentation_hit(DocumentationQuery *q, PhpDeclRef ref) {
    const PhpDecl *decl = decl_at(ref);
    Str key = str_from(str_view(&decl->qualified));
    str_ascii_lower(&key);
    str_push(&key, '\n');
    str_append(&key, str_view(&decl->signature));
    if (remember(&q->seen, str_view(&key))) {
        const int rank = type_kind(decl->kind) ? 0 : decl->kind == PHP_DECL_FUNCTION ? 1 :
                         decl->kind == PHP_DECL_NAMESPACE ? 3 : 2;
        array_push(&q->ranks[rank], ref);
    }
    str_free(&key);
}

static void documentation_bases(DocumentationQuery *q, StrView owner, StrView member) {
    ARRAY(StrView) pending = ARRAY_INIT;
    array_push(&pending, owner);
    StrMap visited;
    strmap_init(&visited, sizeof(bool));
    while (pending.len && strmap_len(&visited) < 16) {
        const StrView current = pending.items[--pending.len];
        Str key = str_from(current);
        str_ascii_lower(&key);
        const bool first = remember(&visited, str_view(&key));
        str_free(&key);
        if (!first) continue;
        PhpDeclRefs refs = php_lsp_lookup_files(q->files, q->count, true, current);
        for (size_t i = 0; i < refs.len; ++i) {
            if (sv_eq_ignore_ascii_case(str_view(&decl_at(refs.items[i])->name), member))
                documentation_hit(q, refs.items[i]);
        }
        php_lsp_refs_free(&refs);
        refs = php_lsp_lookup_files(q->files, q->count, false, simple_name(current));
        for (size_t i = 0; i < refs.len; ++i) {
            const PhpDecl *decl = decl_at(refs.items[i]);
            if (!type_kind(decl->kind) || !sv_eq_ignore_ascii_case(str_view(&decl->qualified), current)) continue;
            for (size_t j = 0; j < decl->bases.len; ++j) array_push(&pending, str_view(&decl->bases.items[j]));
        }
        php_lsp_refs_free(&refs);
    }
    array_free(&pending);
    strmap_free(&visited);
}

static void documentation_members(Str *out, const DocumentationQuery *q, StrView owner) {
    PhpDeclRefs refs = php_lsp_lookup_files(q->files, q->count, true, owner);
    StrMap seen;
    strmap_init(&seen, sizeof(bool));
    for (size_t i = 0; i < refs.len; ++i) {
        const PhpDecl *decl = decl_at(refs.items[i]);
        if (decl->visibility && !strcmp(decl->visibility, "private")) continue;
        const StrView signature = str_view(&decl->signature);
        if (!remember(&seen, signature)) continue;
        if (strmap_len(&seen) == 1) str_append_cstr(out, "\n\n**Members**\n");
        str_append_cstr(out, "\n- `");
        str_append(out, signature);
        str_push(out, '`');
        Str summary = php_doc_summary(str_view(&decl->doc));
        if (summary.len) {
            str_append_cstr(out, ": ");
            str_append(out, str_view(&summary));
        }
        str_free(&summary);
    }
    strmap_free(&seen);
    php_lsp_refs_free(&refs);
}

static Str documentation_render(DocumentationQuery *q) {
    Str out = {0};
    size_t shown = 0;
    StrMap namespaces;
    strmap_init(&namespaces, sizeof(bool));
    for (size_t rank = 0; rank < sizeof(q->ranks) / sizeof(q->ranks[0]); ++rank) {
        PhpDeclRefs *refs = &q->ranks[rank];
        for (size_t i = 0; i < refs->len && shown < 20; ++i) {
            const PhpDecl *decl = decl_at(refs->items[i]);
            const StrView name = str_view(&decl->qualified);
            if (decl->kind == PHP_DECL_NAMESPACE) {
                Str key = str_from(name);
                str_ascii_lower(&key);
                const bool first = remember(&namespaces, str_view(&key));
                str_free(&key);
                if (!first) continue;
            }
            if (shown++) str_append_cstr(&out, "\n\n---\n\n");
            str_append_cstr(&out, "## ");
            str_append(&out, name);
            str_append_cstr(&out, "\n\n");
            Str markdown = php_lsp_decl_markdown(decl);
            str_append(&out, str_view(&markdown));
            str_free(&markdown);
            if (type_kind(decl->kind)) documentation_members(&out, q, name);
        }
        php_lsp_refs_free(refs);
    }
    strmap_free(&namespaces);
    return out;
}

Str php_lsp_documentation(const PhpIndexedFile *const *files, size_t count, StrView query) {
    Str spelling = str_from(sv_trim(query));
    const size_t arrow = sv_find(str_view(&spelling), SV_LIT("->"), 0);
    if (arrow != SV_NPOS) {
        spelling.ptr[arrow] = ':';
        spelling.ptr[arrow + 1] = ':';
    }
    StrView name = without_slashes(str_view(&spelling));
    while (name.len && (name.ptr[name.len - 1] == ')' || name.ptr[name.len - 1] == '(')) --name.len;
    if (name.len && name.ptr[0] == '$') {
        const size_t colon = sv_find(name, SV_LIT("::"), 0);
        name = sv_tail(name, colon == SV_NPOS ? 1 : colon + 2);
    }
    Str out = {0};
    if (name.len) {
        const size_t colon = sv_find(name, SV_LIT("::"), 0);
        const StrView owner = colon == SV_NPOS ? SV_LIT("") : sv_sub(name, 0, colon);
        const StrView member = without_dollar(colon == SV_NPOS ? name : sv_tail(name, colon + 2));
        DocumentationQuery q = {.files = files, .count = count};
        strmap_init(&q.seen, sizeof(bool));
        PhpDeclRefs refs = php_lsp_lookup_files(files, count, false, simple_name(owner.len ? owner : member));
        for (size_t i = 0; i < refs.len; ++i) {
            const PhpDecl *decl = decl_at(refs.items[i]);
            const StrView qualified = str_view(&decl->qualified);
            if (owner.len) {
                if (type_kind(decl->kind) && qualified_suffix(qualified, owner)) documentation_bases(&q, qualified, member);
            } else if (qualified_suffix(qualified, member) || sv_eq_ignore_ascii_case(str_view(&decl->name), member)) {
                documentation_hit(&q, refs.items[i]);
            }
        }
        php_lsp_refs_free(&refs);
        out = documentation_render(&q);
        strmap_free(&q.seen);
    }
    str_free(&spelling);
    return out;
}
