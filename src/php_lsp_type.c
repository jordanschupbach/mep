#include "php_lsp_type.h"

#include "php_lsp_doc.h"

static bool keyword(StrView text, const char *value) {
    return sv_eq_ignore_ascii_case(text, sv_from_cstr(value));
}

static bool generic_list(StrView type) {
    static const char *const containers[] = {
        "list", "array", "iterable", "non-empty-list", "non-empty-array",
        "\\traversable", "traversable", "generator", "\\generator",
    };
    for (size_t i = 0; i < sizeof(containers) / sizeof(containers[0]); ++i) {
        if (keyword(type, containers[i])) return true;
    }
    return false;
}

static StrView generic_value(StrView inner) {
    if (inner.len && inner.ptr[inner.len - 1] == '>') --inner.len;
    size_t start = 0;
    int depth = 0;
    for (size_t i = 0; i < inner.len; ++i) {
        const char c = inner.ptr[i];
        if (c == '<') ++depth;
        if (c == '>') --depth;
        if (c == ',' && !depth) start = i + 1;
    }
    return sv_trim(sv_tail(inner, start));
}

static Str type_component(StrView type, const PhpDeclRegion *region, StrView self, bool *is_list) {
    type = sv_trim(type);
    while (type.len && (type.ptr[0] == '?' || type.ptr[0] == '(')) type = sv_tail(type, 1);
    while (type.len && type.ptr[type.len - 1] == ')') --type.len;
    const bool list = type.len > 2 && sv_ends_with(type, SV_LIT("[]"));
    if (list) type.len -= 2;
    const size_t generic = sv_find_char(type, '<', 0);
    if (generic != SV_NPOS) {
        const StrView head = sv_sub(type, 0, generic);
        if (generic_list(head)) {
            if (!is_list) return (Str)STR_INIT;
            Str value = php_lsp_class_of_type(generic_value(sv_tail(type, generic + 1)), region, self, NULL);
            if (value.len) *is_list = true;
            return value;
        }
        type = head;
    }
    if (!type.len || (list && !is_list)) return (Str)STR_INIT;
    if (keyword(type, "self") || keyword(type, "static") || keyword(type, "$this")) {
        if (self.len && is_list) *is_list = list;
        return str_from(self);
    }
    if (php_lsp_scalar_type(type)) return (Str)STR_INIT;
    if (is_list) *is_list = list;
    return php_lsp_resolve_class(region, type);
}

Str php_lsp_class_of_type(StrView type, const PhpDeclRegion *region, StrView self, bool *is_list) {
    if (is_list) *is_list = false;
    type = sv_trim(type);
    size_t start = 0;
    int depth = 0;
    for (size_t i = 0; i < type.len; ++i) {
        const char c = type.ptr[i];
        if (c == '<' || c == '(' || c == '{') ++depth;
        if (c == '>' || c == ')' || c == '}') --depth;
        if ((c == '|' || c == '&') && !depth) {
            Str cls = type_component(sv_sub(type, start, i - start), region, self, is_list);
            if (cls.len) return cls;
            str_free(&cls);
            start = i + 1;
        }
    }
    return type_component(sv_tail(type, start), region, self, is_list);
}

Str php_lsp_member_type(const PhpDecl *decl, const PhpDeclRegion *region, bool *is_list) {
    if (is_list) *is_list = false;
    const StrView self = decl->kind == PHP_DECL_FUNCTION ? SV_LIT("") : str_view(&decl->container);
    if (decl->kind == PHP_DECL_ENUM_CASE) return str_from(self);
    if (decl->kind == PHP_DECL_CLASS_CONST) return php_lsp_class_of_type(str_view(&decl->type), region, self, NULL);
    if (decl->kind != PHP_DECL_FUNCTION && decl->kind != PHP_DECL_METHOD && decl->kind != PHP_DECL_PROPERTY) {
        return (Str)STR_INIT;
    }

    const char *expected = decl->kind == PHP_DECL_PROPERTY ? "var" : "return";
    Str cls = php_lsp_class_of_type(str_view(&decl->type), region, self, is_list);
    PhpParsedDoc doc = php_doc_parse(str_view(&decl->doc));
    for (size_t i = 0; i < doc.tags.len; ++i) {
        const PhpDocTag *tag = &doc.tags.items[i];
        if (!keyword(str_view(&tag->tag), expected)) continue;
        bool doc_list = false;
        Str documented = php_lsp_class_of_type(str_view(&tag->type), region, self, &doc_list);
        if (documented.len && (!cls.len || doc_list)) {
            str_free(&cls);
            cls = documented;
            if (is_list) *is_list = doc_list;
        } else {
            str_free(&documented);
        }
        break;
    }
    php_doc_free(&doc);
    return cls;
}

void php_lsp_index_lines(const PhpTokens *tokens, size_t *starts, size_t count) {
    for (size_t i = 0; i < count; ++i) starts[i] = tokens->len;
    for (size_t i = tokens->len; i-- > 0;) {
        const int line = tokens->items[i].line;
        if (line >= 0 && (size_t)line < count) starts[line] = i;
    }
    for (size_t i = count; i > 1; --i) {
        if (starts[i - 2] > starts[i - 1]) starts[i - 2] = starts[i - 1];
    }
}

int php_lsp_token_at(const PhpTokens *tokens, const size_t *starts, size_t count, int line, int column, bool *inside) {
    *inside = false;
    if (line < 0 || (size_t)line >= count) return -1;
    size_t i = starts[line];
    int best = -1;
    if (i && tokens->items[i - 1].end_line >= line) {
        best = (int)i - 1;
        *inside = true;
    }
    for (; i < tokens->len && tokens->items[i].line == line; ++i) {
        const PhpToken *t = &tokens->items[i];
        if (t->kind == PHP_TOK_NEWLINE || t->col > column) break;
        best = (int)i;
        const int end = t->col + (int)t->text.len;
        *inside = column != end && (column < end || t->end_line > t->line);
    }
    return best < 0 && i ? (int)i - 1 : best;
}

int php_lsp_previous_token(const PhpTokens *tokens, int i) {
    for (int j = i - 1; j >= 0; --j) {
        if (php_lsp_significant(&tokens->items[j])) return j;
    }
    return -1;
}

int php_lsp_next_token(const PhpTokens *tokens, int i) {
    const size_t next = php_lsp_next_significant(tokens, (size_t)i);
    return next < tokens->len ? (int)next : -1;
}

static int group_step(const PhpToken *token, bool attributes) {
    if (token->kind != PHP_TOK_OPERATOR) return 0;
    const StrView t = token->text;
    if (attributes && sv_eq_cstr(t, "#[")) return 1;
    if (t.len != 1) return 0;
    if (t.ptr[0] == '(' || t.ptr[0] == '[' || t.ptr[0] == '{') return 1;
    if (t.ptr[0] == ')' || t.ptr[0] == ']' || t.ptr[0] == '}') return -1;
    return 0;
}

int php_lsp_match_open(const PhpTokens *tokens, int close) {
    if (close < 0 || (size_t)close >= tokens->len) return -1;
    int depth = 0;
    for (int i = close; i >= 0; --i) {
        const int step = group_step(&tokens->items[i], true);
        depth -= step;
        if (step > 0 && !depth) return i;
    }
    return -1;
}

int php_lsp_match_close(const PhpTokens *tokens, int open) {
    int depth = 0;
    for (size_t i = (size_t)open; i < tokens->len; ++i) {
        const int step = group_step(&tokens->items[i], true);
        depth += step;
        if (step < 0 && !depth) return (int)i;
    }
    return -1;
}

static bool expression_break(StrView text) {
    static const char *const operators[] = {";", ",", "=>", "??", "?", ":", "||", "&&", ".", "+", "-", "*", "/", "="};
    for (size_t i = 0; i < sizeof(operators) / sizeof(operators[0]); ++i) {
        if (sv_eq_cstr(text, operators[i])) return true;
    }
    return false;
}

int php_lsp_expression_end(const PhpTokens *tokens, int start) {
    int depth = 0, last = start;
    for (size_t i = (size_t)start; i < tokens->len; ++i) {
        const PhpToken *t = &tokens->items[i];
        if (!php_lsp_significant(t)) continue;
        const int step = group_step(t, false);
        if (!depth && ((t->kind == PHP_TOK_OPERATOR && (step < 0 || expression_break(t->text))) ||
                       (t->kind == PHP_TOK_KEYWORD && (keyword(t->text, "as") || keyword(t->text, "instanceof"))))) break;
        depth += step;
        last = (int)i;
    }
    return last;
}

static bool op(const PhpTokens *tokens, int i, const char *text) {
    return i >= 0 && tokens->items[i].kind == PHP_TOK_OPERATOR && sv_eq_cstr(tokens->items[i].text, text);
}

static bool callable_end(const PhpTokens *tokens, int i, bool allow_keyword) {
    if (i < 0) return false;
    const PhpTokenKind kind = tokens->items[i].kind;
    return kind == PHP_TOK_NAME || kind == PHP_TOK_VARIABLE || (allow_keyword && kind == PHP_TOK_KEYWORD) ||
           op(tokens, i, ")") || op(tokens, i, "]");
}

int php_lsp_chain_start(const PhpTokens *tokens, int end) {
    if (end < 0 || (size_t)end >= tokens->len) return -1;
    for (int i = end; i >= 0;) {
        int head = i;
        const PhpToken *t = &tokens->items[i];
        if (op(tokens, i, ")") || op(tokens, i, "]")) {
            const int open = php_lsp_match_open(tokens, i);
            if (open < 0) return -1;
            const int prev = php_lsp_previous_token(tokens, open);
            if (op(tokens, i, ")") && !callable_end(tokens, prev, true)) {
                head = open;
            } else if (op(tokens, i, "]") && !callable_end(tokens, prev, false)) {
                return -1;
            } else {
                i = prev;
                continue;
            }
        } else if (t->kind != PHP_TOK_VARIABLE && t->kind != PHP_TOK_NAME &&
                   !(t->kind == PHP_TOK_KEYWORD && keyword(t->text, "static"))) {
            return -1;
        }
        const int prev = php_lsp_previous_token(tokens, head);
        const bool variable = tokens->items[head].kind == PHP_TOK_VARIABLE;
        if (prev >= 0 && tokens->items[prev].line >= tokens->items[head].line &&
            (op(tokens, prev, "::") || (!variable && (op(tokens, prev, "->") || op(tokens, prev, "?->"))))) {
            i = php_lsp_previous_token(tokens, prev);
            continue;
        }
        if (prev >= 0 && tokens->items[prev].kind == PHP_TOK_KEYWORD && keyword(tokens->items[prev].text, "new")) {
            return prev;
        }
        return head;
    }
    return -1;
}

#define FUNCTION_KINDS ((1u << PHP_DECL_FUNCTION) | (1u << PHP_DECL_METHOD))

static bool type_known(const PhpType *type) { return type->cls.len != 0; }

static PhpType class_type(StrView cls) {
    return (PhpType){.cls = str_from(cls)};
}

static PhpType resolve_type(const PhpTypeContext *ctx, StrView cls) {
    return (PhpType){.cls = php_lsp_resolve_class(ctx->region, cls)};
}

static PhpType type_of_ref(PhpDeclRef ref) {
    if (!ref.file || ref.index < 0) return (PhpType){0};
    const PhpDecl *decl = &ref.file->symbols.declarations.items[ref.index];
    const PhpDeclRegion *region = &ref.file->symbols.regions.items[decl->region];
    PhpType type = {0};
    type.cls = php_lsp_member_type(decl, region, &type.list);
    return type;
}

static PhpDeclRef find_class(const PhpTypeContext *ctx, StrView name) {
    PhpDeclRef ref;
    php_lsp_class_named(ctx->files, ctx->file_count, name, &ref);
    return ref;
}

static PhpDeclRef find_member(const PhpTypeContext *ctx, PhpDeclRef cls, StrView name, bool property) {
    PhpDeclRefs refs = php_lsp_members(ctx->files, ctx->file_count, cls, &name, property);
    const PhpDeclRef found = refs.len ? refs.items[0] : (PhpDeclRef){NULL, -1};
    php_lsp_refs_free(&refs);
    return found;
}

static StrView no_leading_slash(StrView name) {
    while (name.len && name.ptr[0] == '\\') name = sv_tail(name, 1);
    return name;
}

static bool ends_with_parts(StrView qualified, StrView name) {
    if (!name.len || qualified.len < name.len) return false;
    const size_t start = qualified.len - name.len;
    if (!sv_eq_ignore_ascii_case(sv_tail(qualified, start), name)) return false;
    return !start || qualified.ptr[start - 1] == '\\' || qualified.ptr[start - 1] == ':';
}

static PhpType function_type(const PhpTypeContext *ctx, StrView name) {
    StrView imported = php_lsp_import(ctx->region, name, true);
    if (imported.len) name = imported;
    const size_t slash = sv_rfind_char(name, '\\');
    const StrView simple = slash == SV_NPOS ? name : sv_tail(name, slash + 1);
    PhpDeclRefs refs = php_lsp_lookup_files(ctx->files, ctx->file_count, false, simple);
    PhpDeclRef best = {NULL, -1};
    const StrView wanted = no_leading_slash(name);
    for (size_t i = 0; i < refs.len; ++i) {
        const PhpDeclRef ref = refs.items[i];
        const PhpDecl *decl = &ref.file->symbols.declarations.items[ref.index];
        if (decl->kind != PHP_DECL_FUNCTION) continue;
        if (!best.file || ends_with_parts(str_view(&decl->qualified), wanted)) best = ref;
    }
    const PhpType type = type_of_ref(best);
    php_lsp_refs_free(&refs);
    return type;
}

static const PhpToken *at(const PhpTypeContext *ctx, int i) { return &ctx->tokens->items[i]; }
static int next(const PhpTypeContext *ctx, int i) { return php_lsp_next_token(ctx->tokens, i); }
static int previous(const PhpTypeContext *ctx, int i) { return php_lsp_previous_token(ctx->tokens, i); }

static bool kw(const PhpTypeContext *ctx, int i, const char *word) {
    return i >= 0 && at(ctx, i)->kind == PHP_TOK_KEYWORD && keyword(at(ctx, i)->text, word);
}

static int after_call(const PhpTypeContext *ctx, int open) {
    const int close = php_lsp_match_close(ctx->tokens, open);
    return close < 0 ? -1 : next(ctx, close);
}

static bool is_call(const PhpTypeContext *ctx, int i, int end) {
    return i >= 0 && i <= end && op(ctx->tokens, i, "(");
}

static PhpType new_type(const PhpTypeContext *ctx, int *i, int end) {
    int name = next(ctx, *i);
    if (name < 0 || name > end) {
        *i = -1;
        return (PhpType){0};
    }
    PhpType type = {0};
    if (at(ctx, name)->kind == PHP_TOK_NAME) {
        const StrView word = at(ctx, name)->text;
        type = keyword(word, "self") || keyword(word, "static") ? class_type(ctx->self) : resolve_type(ctx, word);
    } else if (kw(ctx, name, "static")) {
        type = class_type(ctx->self);
    }
    *i = next(ctx, name);
    if (is_call(ctx, *i, end)) *i = after_call(ctx, *i);
    return type;
}

static PhpDeclRef static_class(const PhpTypeContext *ctx, StrView name) {
    if (keyword(name, "self") || keyword(name, "static")) return find_class(ctx, ctx->self);
    if (keyword(name, "parent")) {
        const PhpDeclRef self = find_class(ctx, ctx->self);
        if (self.file) {
            const PhpDecl *decl = &self.file->symbols.declarations.items[self.index];
            if (decl->bases.len) return find_class(ctx, str_view(&decl->bases.items[0]));
        }
        return (PhpDeclRef){NULL, -1};
    }
    Str resolved = php_lsp_resolve_class(ctx->region, name);
    const PhpDeclRef cls = find_class(ctx, str_view(&resolved));
    str_free(&resolved);
    return cls;
}

static PhpType named_expression(const PhpTypeContext *ctx, int *i, int end) {
    const StrView name = at(ctx, *i)->text;
    const int after = next(ctx, *i);
    if (after >= 0 && after <= end && op(ctx->tokens, after, "::")) {
        const int member = next(ctx, after);
        *i = -1;
        if (member < 0 || member > end) return (PhpType){0};
        const PhpToken *t = at(ctx, member);
        const PhpDeclRef cls = static_class(ctx, name);
        const int following = next(ctx, member);
        if (t->kind == PHP_TOK_NAME || t->kind == PHP_TOK_KEYWORD) {
            if (keyword(t->text, "class")) return (PhpType){0};
            *i = is_call(ctx, following, end) ? after_call(ctx, following) : following;
            return type_of_ref(find_member(ctx, cls, t->text, false));
        }
        if (t->kind == PHP_TOK_VARIABLE) {
            *i = following;
            return type_of_ref(find_member(ctx, cls, sv_tail(t->text, 1), true));
        }
        return (PhpType){0};
    }
    *i = -1;
    if (!is_call(ctx, after, end)) return (PhpType){0};
    *i = after_call(ctx, after);
    return function_type(ctx, name);
}

static PhpType expression_type(const PhpTypeContext *ctx, int start, int end, int depth);
static PhpType variable_type(const PhpTypeContext *ctx, int at_token, StrView var, int depth);

static PhpType expression_head(const PhpTypeContext *ctx, int *i, int end, int depth) {
    if (op(ctx->tokens, *i, "(")) {
        const int close = php_lsp_match_close(ctx->tokens, *i);
        if (close < 0 || close > end) {
            *i = -1;
            return (PhpType){0};
        }
        const PhpType type = expression_type(ctx, *i + 1, close - 1, depth + 1);
        *i = next(ctx, close);
        return type;
    }
    if (kw(ctx, *i, "new")) return new_type(ctx, i, end);
    if (at(ctx, *i)->kind == PHP_TOK_VARIABLE) {
        const StrView name = at(ctx, *i)->text;
        const PhpType type = sv_eq_cstr(name, "$this") ? class_type(ctx->self) : variable_type(ctx, *i, name, depth + 1);
        *i = next(ctx, *i);
        return type;
    }
    if (at(ctx, *i)->kind == PHP_TOK_NAME || kw(ctx, *i, "static")) return named_expression(ctx, i, end);
    *i = -1;
    return (PhpType){0};
}

static PhpType expression_type(const PhpTypeContext *ctx, int start, int end, int depth) {
    if (depth > 12 || start < 0 || end < start || (size_t)end >= ctx->tokens->len) return (PhpType){0};
    int i = start;
    while (i <= end && !php_lsp_significant(at(ctx, i))) ++i;
    if (i > end) return (PhpType){0};
    if (kw(ctx, i, "clone")) return expression_type(ctx, next(ctx, i), end, depth + 1);
    PhpType current = expression_head(ctx, &i, end, depth);
    while (i >= 0 && i <= end) {
        if (op(ctx->tokens, i, "[")) {
            const int close = php_lsp_match_close(ctx->tokens, i);
            if (close < 0) break;
            if (!current.list) str_free(&current.cls);
            current.list = false;
            i = next(ctx, close);
            continue;
        }
        const bool arrow = op(ctx->tokens, i, "->") || op(ctx->tokens, i, "?->");
        const bool colons = op(ctx->tokens, i, "::");
        if (!arrow && !colons) return current;
        const int member = next(ctx, i);
        if (member < 0 || member > end || !type_known(&current) || current.list) break;
        const PhpDeclRef cls = find_class(ctx, str_view(&current.cls));
        if (!cls.file) break;
        const int after = next(ctx, member);
        const bool call = is_call(ctx, after, end);
        const PhpToken *t = at(ctx, member);
        PhpDeclRef ref = {NULL, -1};
        if (t->kind == PHP_TOK_VARIABLE && colons) {
            ref = find_member(ctx, cls, sv_tail(t->text, 1), true);
        } else if (t->kind == PHP_TOK_NAME || t->kind == PHP_TOK_KEYWORD) {
            ref = find_member(ctx, cls, t->text, arrow && !call);
            if (!ref.file && arrow && !call) ref = find_member(ctx, cls, t->text, false);
        }
        if (!ref.file) break;
        str_free(&current.cls);
        current = type_of_ref(ref);
        i = call ? after_call(ctx, after) : after;
    }
    if (i < 0 || i > end) return current;
    str_free(&current.cls);
    return (PhpType){0};
}

static const PhpDecl *enclosing_function(const PhpTypeContext *ctx, int line) {
    const PhpDecls *symbols = &ctx->document->symbols;
    const int i = php_lsp_enclosing(symbols, line, FUNCTION_KINDS);
    return i < 0 ? NULL : &symbols->declarations.items[i];
}

int php_lsp_scope_start(const PhpTypeContext *ctx, int index) {
    if (index < 0 || (size_t)index >= ctx->tokens->len) return 0;
    const PhpDecl *fn = enclosing_function(ctx, at(ctx, index)->line);
    if (!fn || fn->range.line < 0 || (size_t)fn->range.line >= ctx->line_count) return 0;
    return (int)ctx->line_starts[fn->range.line];
}

static PhpType documented_variable(const PhpTypeContext *ctx, int i, StrView var) {
    PhpParsedDoc doc = php_doc_parse(at(ctx, i)->text);
    PhpType type = {0};
    for (size_t j = 0; j < doc.tags.len; ++j) {
        const PhpDocTag *tag = &doc.tags.items[j];
        if (!keyword(str_view(&tag->tag), "var")) continue;
        if (tag->name.len) {
            if (!sv_eq(str_view(&tag->name), var)) continue;
        } else {
            const int target = next(ctx, i);
            if (target < 0 || !sv_eq(at(ctx, target)->text, var)) continue;
        }
        type.cls = php_lsp_class_of_type(str_view(&tag->type), ctx->region, ctx->self, &type.list);
        if (type_known(&type)) break;
        str_free(&type.cls);
    }
    php_doc_free(&doc);
    return type;
}

static int foreach_as(const PhpTypeContext *ctx, int prev) {
    if (kw(ctx, prev, "as")) return prev;
    if (op(ctx->tokens, prev, "&")) {
        const int as = previous(ctx, prev);
        if (kw(ctx, as, "as")) return as;
    } else if (op(ctx->tokens, prev, "=>")) {
        const int key = previous(ctx, prev);
        const int as = key >= 0 ? previous(ctx, key) : -1;
        if (kw(ctx, as, "as")) return as;
    }
    return -1;
}

static PhpType foreach_item(const PhpTypeContext *ctx, int as, int scope, int depth) {
    int nesting = 0;
    for (int i = as - 1; i >= scope; --i) {
        if (op(ctx->tokens, i, ")") || op(ctx->tokens, i, "]")) ++nesting;
        if (op(ctx->tokens, i, "(") || op(ctx->tokens, i, "[")) {
            if (nesting) {
                --nesting;
                continue;
            }
            PhpType type = expression_type(ctx, next(ctx, i), previous(ctx, as), depth + 1);
            if (type_known(&type) && type.list) {
                type.list = false;
                return type;
            }
            str_free(&type.cls);
            break;
        }
    }
    return (PhpType){0};
}

static bool parameter_piece(const PhpTypeContext *ctx, int i) {
    const PhpToken *t = at(ctx, i);
    return t->kind == PHP_TOK_NAME || t->kind == PHP_TOK_KEYWORD || op(ctx->tokens, i, "?") ||
           op(ctx->tokens, i, "|") || op(ctx->tokens, i, "&") || op(ctx->tokens, i, "...");
}

static PhpType typed_parameter(const PhpTypeContext *ctx, int prev, int scope) {
    Str type = STR_INIT;
    int i = prev;
    for (; i >= scope && parameter_piece(ctx, i); i = previous(ctx, i)) {
        if (kw(ctx, i, "public") || kw(ctx, i, "private") || kw(ctx, i, "protected") || kw(ctx, i, "readonly")) {
            i = previous(ctx, i);
            break;
        }
        if (op(ctx->tokens, i, "...") || (i == prev && op(ctx->tokens, i, "&"))) continue;
        Str piece = str_from(at(ctx, i)->text);
        str_append(&piece, str_view(&type));
        str_free(&type);
        type = piece;
    }
    while (i >= scope && at(ctx, i)->kind == PHP_TOK_KEYWORD) i = previous(ctx, i);
    Str cls = STR_INIT;
    if (type.len && (op(ctx->tokens, i, "(") || op(ctx->tokens, i, ","))) {
        cls = php_lsp_class_of_type(str_view(&type), ctx->region, ctx->self, NULL);
    }
    str_free(&type);
    return (PhpType){.cls = cls};
}

static PhpType function_parameter(const PhpTypeContext *ctx, int line, StrView name) {
    const PhpDecl *fn = enclosing_function(ctx, line);
    if (!fn) return (PhpType){0};
    PhpParsedDoc doc = php_doc_parse(str_view(&fn->doc));
    PhpType type = {0};
    for (size_t i = 0; i < doc.tags.len; ++i) {
        const PhpDocTag *tag = &doc.tags.items[i];
        if (keyword(str_view(&tag->tag), "param") && (!name.len || sv_eq(str_view(&tag->name), name))) {
            type.cls = php_lsp_class_of_type(str_view(&tag->type), ctx->region, ctx->self, &type.list);
            break;
        }
    }
    php_doc_free(&doc);
    if (type_known(&type)) return type;
    str_free(&type.cls);
    for (size_t i = 0; i < fn->params.len; ++i) {
        const PhpDeclParam *param = &fn->params.items[i];
        if (!sv_eq(str_view(&param->name), name)) continue;
        type.cls = php_lsp_class_of_type(str_view(&param->type), ctx->region, ctx->self, NULL);
        if (type_known(&type)) {
            type.list = param->variadic;
            return type;
        }
        str_free(&type.cls);
    }
    return (PhpType){0};
}

static PhpType variable_type(const PhpTypeContext *ctx, int index, StrView var, int depth) {
    if (depth > 12 || (index >= 0 && (size_t)index >= ctx->tokens->len)) return (PhpType){0};
    if (sv_eq_cstr(var, "$this")) return class_type(ctx->self);
    const int scope = php_lsp_scope_start(ctx, index);
    for (int j = index; j >= scope; --j) {
        const PhpToken *t = at(ctx, j);
        PhpType type = {0};
        if (t->kind == PHP_TOK_DOC_COMMENT) {
            type = documented_variable(ctx, j, var);
        } else if (t->kind == PHP_TOK_VARIABLE && sv_eq(t->text, var)) {
            const int n = next(ctx, j);
            if (op(ctx->tokens, n, "=")) {
                int rhs = next(ctx, n);
                if (op(ctx->tokens, rhs, "&")) rhs = next(ctx, rhs);
                if (rhs >= 0) {
                    type = expression_type(ctx, rhs, php_lsp_expression_end(ctx->tokens, rhs), depth + 1);
                }
            } else {
                const int prev = previous(ctx, j);
                const int as = foreach_as(ctx, prev);
                type = as >= 0 ? foreach_item(ctx, as, scope, depth) : typed_parameter(ctx, prev, scope);
            }
        }
        if (type_known(&type)) return type;
        str_free(&type.cls);
    }
    return function_parameter(ctx, index >= 0 ? at(ctx, index)->line : 0, var);
}

PhpType php_lsp_expression_type(const PhpTypeContext *ctx, int start, int end) {
    return expression_type(ctx, start, end, 0);
}

PhpType php_lsp_variable_type(const PhpTypeContext *ctx, int index, StrView name) {
    return variable_type(ctx, index, name, 0);
}
