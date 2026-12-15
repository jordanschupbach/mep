#include "php_lsp_decl.h"

#include <ctype.h>

typedef struct {
    StrView source;
    const PhpTokens *tokens;
    PhpDecls file;
    bool braced_namespace;
} Extractor;

typedef struct {
    StrView container, doc;
    int parent, depth;
    size_t start;
    const char *visibility;
    bool is_static;
    Str modifiers;
} DeclContext;

static const PhpToken *token(const Extractor *ex, size_t i) { return &ex->tokens->items[i]; }
static size_t next(const Extractor *ex, size_t i) { return php_lsp_next_significant(ex->tokens, i); }
static size_t group(const Extractor *ex, size_t i) { return php_lsp_skip_group(ex->tokens, i); }
static size_t skip(const Extractor *ex, size_t i) { return php_lsp_skip_statement(ex->tokens, i); }
static bool significant(const Extractor *ex, size_t i) {
    return i < ex->tokens->len && php_lsp_significant(token(ex, i));
}
static bool op(const Extractor *ex, size_t i, const char *text) {
    return i < ex->tokens->len && token(ex, i)->kind == PHP_TOK_OPERATOR && sv_eq_cstr(token(ex, i)->text, text);
}
static bool same(StrView text, const char *word) {
    return sv_eq_ignore_ascii_case(text, sv_from_cstr(word));
}
static bool keyword(const Extractor *ex, size_t i, const char *word) {
    return i < ex->tokens->len && token(ex, i)->kind == PHP_TOK_KEYWORD && same(token(ex, i)->text, word);
}
static bool name(const Extractor *ex, size_t i) {
    return i < ex->tokens->len && (token(ex, i)->kind == PHP_TOK_NAME || token(ex, i)->kind == PHP_TOK_KEYWORD);
}
static Str slice(const Extractor *ex, size_t start, size_t end) {
    return php_lsp_signature_slice(ex->tokens, ex->source, start, end);
}

static Str lower(StrView text) {
    Str out = str_from(text);
    for (size_t i = 0; i < out.len; ++i) out.ptr[i] = (char)tolower((unsigned char)out.ptr[i]);
    return out;
}

bool php_lsp_scalar_type(StrView word) {
    static const char *const types[] = {
        "int", "integer", "float", "double", "string", "bool", "boolean", "array", "iterable", "callable", "void",
        "null", "mixed", "never", "false", "true", "object", "resource", "list", "non-empty-list", "non-empty-array",
        "class-string", "positive-int", "negative-int", "non-empty-string", "numeric", "scalar", "array-key",
        "numeric-string", "callable-string", "literal-string", "key-of", "value-of",
    };
    for (size_t i = 0; i < sizeof(types) / sizeof(types[0]); ++i) {
        if (same(word, types[i])) return true;
    }
    return false;
}

static Str qualified(StrView prefix, StrView member, const char *separator) {
    Str out = str_from(prefix);
    if (prefix.len) str_append_cstr(&out, separator);
    str_append(&out, member);
    return out;
}

Str php_lsp_resolve_class(const PhpDeclRegion *region, StrView written) {
    if (!written.len) return (Str)STR_INIT;
    if (written.ptr[0] == '\\') return str_from(sv_tail(written, 1));
    if (php_lsp_scalar_type(written) || same(written, "self") || same(written, "static") || same(written, "parent")) {
        return str_from(written);
    }
    if (same(sv_sub(written, 0, 10), "namespace\\")) {
        return qualified(str_view(&region->ns), sv_tail(written, 10), "\\");
    }
    const size_t slash = sv_find_char(written, '\\', 0);
    Str key = lower(sv_sub(written, 0, slash));
    const Str *imported = strmap_get(&region->uses, str_view(&key));
    str_free(&key);
    if (!imported) return qualified(str_view(&region->ns), written, "\\");
    Str out = str_from(str_view(imported));
    if (slash != SV_NPOS) str_append(&out, sv_tail(written, slash));
    return out;
}

static PhpDeclRegion *region(Extractor *ex) { return &array_last(&ex->file.regions); }

static void start_region(Extractor *ex, StrView ns, int line) {
    PhpDeclRegion r = {.ns = str_from(ns), .start_line = line, .end_line = 1 << 30};
    strmap_init(&r.uses, sizeof(Str));
    strmap_init(&r.function_uses, sizeof(Str));
    array_push(&ex->file.regions, r);
}

static void add_import(void *context, StrView alias, StrView imported, bool function) {
    PhpDeclRegion *r = context;
    Str key = lower(alias);
    Str *value = strmap_put(function ? &r->function_uses : &r->uses, str_view(&key), NULL);
    str_set(value, imported);
    str_free(&key);
}

static PhpDecl new_decl(PhpDeclKind kind, StrView name, const DeclContext *ctx, const char *separator) {
    return (PhpDecl){
        .kind = kind,
        .name = str_from(name),
        .container = str_from(ctx->container),
        .qualified = qualified(ctx->container, name, separator),
        .doc = str_from(ctx->doc),
        .visibility = ctx->visibility,
        .is_static = ctx->is_static,
        .depth = ctx->depth,
        .parent = ctx->parent,
    };
}

static int add_decl(Extractor *ex, PhpDecl decl, size_t name_at, size_t start, size_t end) {
    const PhpToken *n = token(ex, name_at), *a = token(ex, start), *b = token(ex, end);
    decl.sel = (PhpLspRange){n->line, n->col, n->line, n->col + (int)n->text.len};
    decl.range = (PhpLspRange){a->line, a->col, b->end_line, b->col + (int)b->text.len};
    decl.region = (int)ex->file.regions.len - 1;
    const int index = (int)ex->file.declarations.len;
    array_push(&ex->file.declarations, decl);
    return index;
}

static void truncate_signature(Str *signature) {
    if (signature->len <= 160) return;
    str_truncate(signature, 157);
    str_append_cstr(signature, "...");
}

static void add_base(Extractor *ex, PhpDecl *decl, StrView name) {
    Str base = php_lsp_resolve_class(region(ex), name);
    strlist_push(&decl->bases, str_view(&base));
    str_free(&base);
}

static size_t function_decl(Extractor *ex, size_t i, const DeclContext *ctx, PhpDeclKind kind) {
    size_t j = next(ex, i);
    if (op(ex, j, "&")) j = next(ex, j);
    if (!name(ex, j)) return skip(ex, i);
    const size_t name_at = j;
    const StrView spelling = token(ex, j)->text;
    PhpDecl decl = new_decl(kind, spelling, ctx, kind == PHP_DECL_METHOD ? "::" : "\\");
    j = next(ex, j);
    PhpScannedParams params = ARRAY_INIT;
    if (op(ex, j, "(")) j = php_lsp_scan_params(ex->tokens, ex->source, j, &params);
    if (op(ex, j, ":")) j = php_lsp_type_after(ex->tokens, j, &decl.type);
    size_t signature_end = j ? j - 1 : j;
    while (signature_end > ctx->start && !significant(ex, signature_end)) --signature_end;
    decl.signature = slice(ex, ctx->start, signature_end);
    size_t after, end;
    if (op(ex, j, "{")) {
        after = group(ex, j);
        end = after - 1;
    } else if (op(ex, j, ";")) {
        after = j + 1;
        end = j;
    } else {
        after = skip(ex, j);
        end = after ? after - 1 : 0;
    }
    if (end >= ex->tokens->len) end = ex->tokens->len - 1;
    for (size_t p = 0; p < params.len; ++p) {
        const PhpScannedParam *param = &params.items[p];
        const PhpDeclParam entry = {
            str_from(param->name), str_from(str_view(&param->type)), str_from(str_view(&param->text)), param->variadic,
        };
        array_push(&decl.params, entry);
    }
    add_decl(ex, decl, name_at, ctx->start, end);
    if (kind == PHP_DECL_METHOD && same(spelling, "__construct")) {
        const DeclContext promoted = {.container = ctx->container, .parent = ctx->parent, .depth = ctx->depth};
        for (size_t p = 0; p < params.len; ++p) {
            const PhpScannedParam *param = &params.items[p];
            if (!param->promoted) continue;
            PhpDecl property = new_decl(PHP_DECL_PROPERTY, sv_tail(param->name, 1), &promoted, "::$");
            property.type = str_from(str_view(&param->type));
            property.signature = str_from(str_view(&param->text));
            const size_t at = param->name_token;
            add_decl(ex, property, at, at, at);
        }
    }
    php_lsp_scanned_params_free(&params);
    return after;
}

static size_t scan_value(const Extractor *ex, size_t i, size_t limit, size_t *last) {
    *last = i;
    size_t j = next(ex, i);
    while (j < limit && !op(ex, j, ",") && !op(ex, j, ";")) {
        *last = op(ex, j, "(") || op(ex, j, "[") ? group(ex, j) - 1 : j;
        j = next(ex, *last);
    }
    return j;
}

static size_t constants(Extractor *ex, size_t i, size_t limit, DeclContext ctx, bool member) {
    size_t j = next(ex, i);
    StrView type = SV_LIT("");
    if (member && j < limit && name(ex, j) && !op(ex, next(ex, j), "=")) {
        type = token(ex, j)->text;
        j = next(ex, j);
    }
    while (j < limit && !op(ex, j, ";")) {
        if (name(ex, j)) {
            PhpDecl decl = new_decl(member ? PHP_DECL_CLASS_CONST : PHP_DECL_CONST, token(ex, j)->text, &ctx,
                                    member ? "::" : "\\");
            decl.is_static = member;
            decl.type = str_from(type);
            size_t last;
            const size_t after = scan_value(ex, j, limit, &last);
            decl.signature = str_from_cstr("const ");
            if (type.len) {
                str_append(&decl.signature, type);
                str_push(&decl.signature, ' ');
            }
            Str value = slice(ex, j, last);
            str_append(&decl.signature, str_view(&value));
            str_free(&value);
            if (member) truncate_signature(&decl.signature);
            add_decl(ex, decl, j, ctx.start, last);
            j = after;
        }
        if (!op(ex, j, ";")) j = next(ex, j);
    }
    return j < limit ? j + 1 : limit;
}

static size_t properties(Extractor *ex, size_t i, size_t close, const DeclContext *ctx, StrView type) {
    while (i < close) {
        if (token(ex, i)->kind == PHP_TOK_VARIABLE) {
            PhpDecl decl = new_decl(PHP_DECL_PROPERTY, sv_tail(token(ex, i)->text, 1), ctx, "::$");
            decl.type = str_from(type);
            size_t last;
            const size_t after = scan_value(ex, i, close, &last);
            Str prefix = str_from(str_view(&ctx->modifiers));
            if (prefix.len) str_push(&prefix, ' ');
            str_append(&prefix, type);
            decl.signature = php_lsp_collapse(str_view(&prefix));
            str_free(&prefix);
            Str value = slice(ex, i, last);
            str_append(&decl.signature, str_view(&value));
            str_free(&value);
            truncate_signature(&decl.signature);
            add_decl(ex, decl, i, ctx->start, last);
            i = after;
        }
        if (op(ex, i, ";")) return i + 1;
        if (i >= close) break;
        i = next(ex, i);
    }
    return close;
}

static bool member_modifier(StrView word) {
    return same(word, "public") || same(word, "protected") || same(word, "private") || same(word, "static") ||
           same(word, "abstract") || same(word, "final") || same(word, "readonly") || same(word, "var");
}

static size_t member_body(Extractor *ex, size_t i, size_t close, size_t original, DeclContext *ctx) {
    if (keyword(ex, i, "function")) return function_decl(ex, i, ctx, PHP_DECL_METHOD);
    if (keyword(ex, i, "use")) {
        size_t j = next(ex, i);
        while (j < close && !op(ex, j, ";") && !op(ex, j, "{")) {
            if (token(ex, j)->kind == PHP_TOK_NAME) add_base(ex, &ex->file.declarations.items[ctx->parent], token(ex, j)->text);
            j = next(ex, j);
        }
        return op(ex, j, "{") ? group(ex, j) : j + 1;
    }
    if (keyword(ex, i, "case")) {
        const size_t j = next(ex, i);
        if (j >= close || !name(ex, j)) return skip(ex, i);
        const size_t end = skip(ex, j);
        DeclContext case_ctx = *ctx;
        case_ctx.visibility = NULL;
        case_ctx.is_static = false;
        PhpDecl decl = new_decl(PHP_DECL_ENUM_CASE, token(ex, j)->text, &case_ctx, "::");
        decl.signature = slice(ex, i, end > 1 && op(ex, end - 1, ";") ? end - 2 : j);
        add_decl(ex, decl, j, ctx->start, j);
        return end;
    }
    if (keyword(ex, i, "const")) return constants(ex, i, close, *ctx, true);
    size_t j = i;
    Str type = STR_INIT;
    while (j < close && token(ex, j)->kind != PHP_TOK_VARIABLE &&
           !op(ex, j, ";") && !op(ex, j, "{") && !op(ex, j, "}")) {
        str_append(&type, token(ex, j)->text);
        j = next(ex, j);
    }
    size_t end;
    if (j < close && token(ex, j)->kind == PHP_TOK_VARIABLE) {
        end = properties(ex, j, close, ctx, str_view(&type));
    } else {
        end = skip(ex, i);
        if (end <= original) end = original + 1;
    }
    str_free(&type);
    return end;
}

static size_t member(Extractor *ex, size_t i, size_t close, int parent, StrView container, int depth) {
    if (!significant(ex, i)) return i + 1;
    DeclContext ctx = {
        .container = container, .doc = php_lsp_doc_before(ex->tokens, i), .parent = parent, .depth = depth,
    };
    size_t j = i;
    while (op(ex, j, "#[")) j = next(ex, group(ex, j) - 1);
    ctx.start = j;
    while (j < close && token(ex, j)->kind == PHP_TOK_KEYWORD && member_modifier(token(ex, j)->text)) {
        const StrView word = token(ex, j)->text;
        if (same(word, "private")) ctx.visibility = "private";
        else if (!ctx.visibility && same(word, "protected")) ctx.visibility = "protected";
        if (same(word, "static")) ctx.is_static = true;
        if (ctx.modifiers.len) str_push(&ctx.modifiers, ' ');
        Str folded = lower(word);
        str_append(&ctx.modifiers, str_view(&folded));
        str_free(&folded);
        j = next(ex, j);
    }
    const size_t end = member_body(ex, j, close, i, &ctx);
    str_free(&ctx.modifiers);
    return end > i ? end : i + 1;
}

static size_t class_like(Extractor *ex, size_t i, const DeclContext *ctx) {
    const StrView word = token(ex, i)->text;
    size_t j = next(ex, i);
    if (!name(ex, j)) return skip(ex, i);
    const size_t name_at = j;
    const PhpDeclKind kind = same(word, "class") ? PHP_DECL_CLASS : same(word, "interface") ? PHP_DECL_INTERFACE :
                             same(word, "trait") ? PHP_DECL_TRAIT : PHP_DECL_ENUM;
    PhpDecl decl = new_decl(kind, token(ex, j)->text, ctx, "\\");
    j = next(ex, j);
    if (kind == PHP_DECL_ENUM && op(ex, j, ":")) j = php_lsp_type_after(ex->tokens, j, &decl.type);
    bool bases = false;
    while (j < ex->tokens->len && !op(ex, j, "{") && !op(ex, j, ";")) {
        if (keyword(ex, j, "extends") || keyword(ex, j, "implements")) bases = true;
        else if (bases && token(ex, j)->kind == PHP_TOK_NAME) add_base(ex, &decl, token(ex, j)->text);
        j = next(ex, j);
    }
    size_t header_end = j;
    while (header_end > ctx->start && (!significant(ex, header_end) || op(ex, header_end, "{"))) --header_end;
    decl.signature = slice(ex, ctx->start, header_end);
    if (!op(ex, j, "{")) {
        add_decl(ex, decl, name_at, ctx->start, header_end);
        return j + 1;
    }
    const size_t end = group(ex, j);
    const StrView container = str_view(&decl.qualified);
    const int parent = add_decl(ex, decl, name_at, ctx->start, end - 1);
    for (size_t k = next(ex, j); k < end - 1;) k = member(ex, k, end - 1, parent, container, ctx->depth + 1);
    return end;
}

static size_t namespace_statement(Extractor *ex, size_t i) {
    size_t j = next(ex, i);
    if (op(ex, j, "\\")) return skip(ex, i);
    StrView ns = SV_LIT("");
    const size_t name_at = j;
    if (j < ex->tokens->len && token(ex, j)->kind == PHP_TOK_NAME) {
        ns = token(ex, j)->text;
        while (ns.len && ns.ptr[0] == '\\') ns = sv_tail(ns, 1);
        j = next(ex, j);
    }
    const int line = token(ex, i)->line;
    region(ex)->end_line = line - 1;
    start_region(ex, ns, line);
    if (ns.len) {
        const size_t slash = sv_rfind_char(ns, '\\');
        const DeclContext ctx = {
            .container = slash == SV_NPOS ? SV_LIT("") : sv_sub(ns, 0, slash),
            .doc = php_lsp_doc_before(ex->tokens, i), .parent = -1,
        };
        PhpDecl decl = new_decl(PHP_DECL_NAMESPACE, slash == SV_NPOS ? ns : sv_tail(ns, slash + 1), &ctx, "\\");
        decl.signature = str_from_cstr("namespace ");
        str_append(&decl.signature, ns);
        add_decl(ex, decl, name_at, i, op(ex, j, "{") ? group(ex, j) - 1 : name_at);
    }
    if (op(ex, j, "{")) {
        ex->braced_namespace = true;
        return j + 1;
    }
    return op(ex, j, ";") ? j + 1 : j;
}

static size_t statement(Extractor *ex, size_t i) {
    if (!significant(ex, i)) return i + 1;
    const PhpToken *t = token(ex, i);
    if (op(ex, i, "}")) {
        if (ex->braced_namespace) {
            ex->braced_namespace = false;
            region(ex)->end_line = t->line;
            start_region(ex, SV_LIT(""), t->line + 1);
        }
        return i + 1;
    }
    const DeclContext ctx = {
        .container = str_view(&region(ex)->ns),
        .doc = php_lsp_doc_before(ex->tokens, i), .parent = -1, .start = i,
    };
    if (t->kind == PHP_TOK_KEYWORD) {
        if (same(t->text, "namespace")) return namespace_statement(ex, i);
        if (same(t->text, "use")) return php_lsp_scan_imports(ex->tokens, i, add_import, region(ex));
        size_t j = i;
        while (keyword(ex, j, "abstract") || keyword(ex, j, "final") || keyword(ex, j, "readonly")) j = next(ex, j);
        if (keyword(ex, j, "class") || keyword(ex, j, "interface") || keyword(ex, j, "trait") || keyword(ex, j, "enum")) {
            return class_like(ex, j, &ctx);
        }
        if (keyword(ex, j, "function")) return function_decl(ex, j, &ctx, PHP_DECL_FUNCTION);
        if (same(t->text, "const")) return constants(ex, i, ex->tokens->len, ctx, false);
    }
    if (t->kind == PHP_TOK_NAME && same(t->text, "enum")) {
        const size_t j = next(ex, i);
        if (j < ex->tokens->len && token(ex, j)->kind == PHP_TOK_NAME) {
            const size_t k = next(ex, j);
            if (op(ex, k, "{") || op(ex, k, ":") || keyword(ex, k, "implements")) return class_like(ex, i, &ctx);
        }
    }
    if (op(ex, i, "#[")) return group(ex, i);
    if (t->kind == PHP_TOK_NAME && same(t->text, "define") && op(ex, next(ex, i), "(")) {
        const size_t open = next(ex, i), j = next(ex, open);
        const size_t end = group(ex, open);
        if (j < ex->tokens->len && token(ex, j)->kind == PHP_TOK_STRING && token(ex, j)->text.len >= 2) {
            DeclContext global = ctx;
            global.container = SV_LIT("");
            PhpDecl decl = new_decl(PHP_DECL_CONST, sv_sub(token(ex, j)->text, 1, token(ex, j)->text.len - 2),
                                    &global, "\\");
            decl.signature = slice(ex, i, end - 1);
            truncate_signature(&decl.signature);
            add_decl(ex, decl, j, i, end - 1);
        }
    }
    const size_t end = skip(ex, i);
    return end > i ? end : i + 1;
}

static void put_index(StrMap *map, StrView name, int index) {
    Str key = lower(name);
    PhpDeclIndices *indices = strmap_put(map, str_view(&key), NULL);
    array_push(indices, index);
    str_free(&key);
}

static void index_declarations(PhpDecls *file) {
    strmap_init(&file->by_name, sizeof(PhpDeclIndices));
    strmap_init(&file->by_container, sizeof(PhpDeclIndices));
    for (size_t i = 0; i < file->declarations.len; ++i) {
        const PhpDecl *decl = &file->declarations.items[i];
        put_index(&file->by_name, str_view(&decl->name), (int)i);
        if (decl->kind == PHP_DECL_METHOD || decl->kind == PHP_DECL_PROPERTY ||
            decl->kind == PHP_DECL_CLASS_CONST || decl->kind == PHP_DECL_ENUM_CASE) {
            put_index(&file->by_container, str_view(&decl->container), (int)i);
        }
    }
}

void php_lsp_extract(StrView source, const PhpTokens *tokens, PhpDecls *out) {
    Extractor ex = {.source = source, .tokens = tokens};
    start_region(&ex, SV_LIT(""), 0);
    for (size_t i = 0; i < tokens->len;) {
        const size_t after = statement(&ex, i);
        i = after > i ? after : i + 1;
    }
    region(&ex)->end_line = 1 << 30;
    index_declarations(&ex.file);
    *out = ex.file;
}

const PhpDeclIndices *php_lsp_lookup(const PhpDecls *file, bool by_container, StrView name) {
    Str key = lower(name);
    const PhpDeclIndices *indices = strmap_get(by_container ? &file->by_container : &file->by_name, str_view(&key));
    str_free(&key);
    return indices;
}

const PhpDeclRegion *php_lsp_region_at(const PhpDecls *file, int line) {
    for (size_t i = file->regions.len; i-- > 0;) {
        const PhpDeclRegion *r = &file->regions.items[i];
        if (line >= r->start_line && line <= r->end_line) return r;
    }
    return file->regions.len ? &file->regions.items[0] : NULL;
}

StrView php_lsp_import(const PhpDeclRegion *region, StrView alias, bool function) {
    Str key = lower(alias);
    const Str *value = strmap_get(function ? &region->function_uses : &region->uses, str_view(&key));
    str_free(&key);
    return value ? str_view(value) : SV_LIT("");
}

int php_lsp_enclosing(const PhpDecls *file, int line, unsigned kinds) {
    int best = -1;
    for (size_t i = 0; i < file->declarations.len; ++i) {
        const PhpDecl *decl = &file->declarations.items[i];
        if (line < decl->range.line || line > decl->range.end_line || !(kinds & (1u << decl->kind))) continue;
        if (best < 0 || decl->range.line >= file->declarations.items[best].range.line) best = (int)i;
    }
    return best;
}

static void free_index(StrMap *map) {
    for (size_t i = 0; i < strmap_len(map); ++i) {
        PhpDeclIndices *indices = strmap_value_at(map, i);
        array_free(indices);
    }
    strmap_free(map);
}

static void free_imports(StrMap *map) {
    for (size_t i = 0; i < strmap_len(map); ++i) str_free(strmap_value_at(map, i));
    strmap_free(map);
}

void php_lsp_decls_free(PhpDecls *file) {
    free_index(&file->by_name);
    free_index(&file->by_container);
    for (size_t i = 0; i < file->declarations.len; ++i) {
        PhpDecl *decl = &file->declarations.items[i];
        str_free(&decl->name);
        str_free(&decl->container);
        str_free(&decl->qualified);
        str_free(&decl->signature);
        str_free(&decl->type);
        str_free(&decl->doc);
        strlist_free(&decl->bases);
        for (size_t j = 0; j < decl->params.len; ++j) {
            PhpDeclParam *param = &decl->params.items[j];
            str_free(&param->name);
            str_free(&param->type);
            str_free(&param->text);
        }
        array_free(&decl->params);
    }
    array_free(&file->declarations);
    for (size_t i = 0; i < file->regions.len; ++i) {
        PhpDeclRegion *r = &file->regions.items[i];
        str_free(&r->ns);
        free_imports(&r->uses);
        free_imports(&r->function_uses);
    }
    array_free(&file->regions);
}
