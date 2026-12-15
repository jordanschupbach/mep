#include "php_lsp_scan.h"

static bool op(const PhpTokens *tokens, size_t i, const char *name) {
    return i < tokens->len && tokens->items[i].kind == PHP_TOK_OPERATOR && sv_eq_cstr(tokens->items[i].text, name);
}

static bool keyword(const PhpTokens *tokens, size_t i, const char *name) {
    return i < tokens->len && tokens->items[i].kind == PHP_TOK_KEYWORD &&
           sv_eq_ignore_ascii_case(tokens->items[i].text, sv_from_cstr(name));
}

static bool name_token(const PhpTokens *tokens, size_t i) {
    return i < tokens->len && (tokens->items[i].kind == PHP_TOK_NAME || tokens->items[i].kind == PHP_TOK_KEYWORD);
}

bool php_lsp_significant(const PhpToken *token) {
    const PhpTokenKind k = token->kind;
    return k != PHP_TOK_NEWLINE && k != PHP_TOK_COMMENT && k != PHP_TOK_DOC_COMMENT &&
           k != PHP_TOK_INLINE_HTML && k != PHP_TOK_OPEN_TAG && k != PHP_TOK_CLOSE_TAG;
}

size_t php_lsp_next_significant(const PhpTokens *tokens, size_t i) {
    for (++i; i < tokens->len && !php_lsp_significant(&tokens->items[i]); ++i) {}
    return i;
}

static int grouping(StrView text) {
    if (sv_eq_cstr(text, "#[")) return 1;
    if (text.len != 1) return 0;
    const char c = text.ptr[0];
    if (c == '(' || c == '[' || c == '{') return 1;
    if (c == ')' || c == ']' || c == '}') return -1;
    return 0;
}

size_t php_lsp_skip_group(const PhpTokens *tokens, size_t i) {
    int depth = 0;
    for (; i < tokens->len; ++i) {
        const PhpToken *token = &tokens->items[i];
        if (token->kind != PHP_TOK_OPERATOR) continue;
        const int step = grouping(token->text);
        depth += step;
        if (step < 0 && depth <= 0) return i + 1;
    }
    return i;
}

size_t php_lsp_skip_statement(const PhpTokens *tokens, size_t i) {
    while (i < tokens->len) {
        if (op(tokens, i, ";")) return i + 1;
        if (op(tokens, i, "}")) return i;
        if (op(tokens, i, "{")) return php_lsp_skip_group(tokens, i);
        if (op(tokens, i, "(") || op(tokens, i, "[") || op(tokens, i, "#[")) {
            i = php_lsp_skip_group(tokens, i);
        } else {
            ++i;
        }
    }
    return i;
}

Str php_lsp_collapse(StrView source) {
    Str out = STR_INIT;
    bool space = false;
    for (size_t i = 0; i < source.len; ++i) {
        const char c = source.ptr[i];
        if (c == '\t' || c == '\n' || c == '\r' || c == ' ') {
            space = out.len != 0;
            continue;
        }
        if (space && c != ')' && c != ',' && c != ']' && out.ptr[out.len - 1] != '(' && out.ptr[out.len - 1] != '[') {
            str_push(&out, ' ');
        }
        space = false;
        str_push(&out, c);
    }
    return out;
}

Str php_lsp_signature_slice(const PhpTokens *tokens, StrView source, size_t from, size_t end) {
    if (from >= tokens->len || end >= tokens->len || end < from) return (Str)STR_INIT;
    const size_t start = tokens->items[from].offset;
    const size_t stop = tokens->items[end].offset + tokens->items[end].text.len;
    return php_lsp_collapse(sv_sub(source, start, stop - start));
}

static bool matches_any(StrView text, const char *const *names, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        if (sv_eq_ignore_ascii_case(text, sv_from_cstr(names[i]))) return true;
    }
    return false;
}

#define COUNT(items) (sizeof(items) / sizeof((items)[0]))

StrView php_lsp_doc_before(const PhpTokens *tokens, size_t i) {
    static const char *const modifiers[] = {
        "public", "protected", "private", "static", "abstract", "final", "readonly", "var",
    };
    while (i > 0) {
        const PhpToken *token = &tokens->items[--i];
        const PhpTokenKind kind = token->kind;
        if (kind == PHP_TOK_NEWLINE || kind == PHP_TOK_COMMENT) continue;
        if (kind == PHP_TOK_DOC_COMMENT) return token->text;
        if ((kind == PHP_TOK_KEYWORD || kind == PHP_TOK_NAME || kind == PHP_TOK_VARIABLE) &&
            matches_any(token->text, modifiers, COUNT(modifiers))) continue;
        if (op(tokens, i, "]")) {
            int depth = 0;
            while (i > 0) {
                if (op(tokens, i, "]")) ++depth;
                if ((op(tokens, i, "[") || op(tokens, i, "#[")) && --depth == 0) break;
                --i;
            }
            continue;
        }
        break;
    }
    return SV_LIT("");
}

size_t php_lsp_type_after(const PhpTokens *tokens, size_t i, Str *type) {
    size_t j = php_lsp_next_significant(tokens, i);
    while (j < tokens->len) {
        const PhpToken *token = &tokens->items[j];
        if (!name_token(tokens, j) && !op(tokens, j, "?") && !op(tokens, j, "|") && !op(tokens, j, "&") &&
            !op(tokens, j, "(") && !op(tokens, j, ")")) break;
        if (op(tokens, j, ")") && sv_find_char(str_view(type), '(', 0) == SV_NPOS) break;
        str_append(type, token->text);
        j = php_lsp_next_significant(tokens, j);
    }
    return j;
}

static PhpScannedParam read_param(const PhpTokens *tokens, StrView source, size_t begin, size_t last, size_t end) {
    static const char *const modifiers[] = {"public", "protected", "private", "readonly"};
    PhpScannedParam param = {0};
    if (op(tokens, begin, "#[")) begin = php_lsp_next_significant(tokens, php_lsp_skip_group(tokens, begin) - 1);
    size_t text_start = begin;
    for (size_t i = begin; i <= last && i < end; i = php_lsp_next_significant(tokens, i)) {
        const PhpToken *token = &tokens->items[i];
        if (token->kind == PHP_TOK_KEYWORD && matches_any(token->text, modifiers, COUNT(modifiers))) {
            param.promoted = true;
            if (i == text_start) text_start = php_lsp_next_significant(tokens, i);
            continue;
        }
        if (token->kind == PHP_TOK_VARIABLE) {
            param.name = token->text;
            param.name_token = i;
            break;
        }
        if (op(tokens, i, "...")) {
            param.variadic = true;
            continue;
        }
        if (op(tokens, i, "&")) {
            const size_t next = php_lsp_next_significant(tokens, i);
            if (next < end && tokens->items[next].kind == PHP_TOK_VARIABLE) continue;
        }
        str_append(&param.type, token->text);
    }
    if (param.name.len) param.text = php_lsp_signature_slice(tokens, source, text_start, last);
    return param;
}

size_t php_lsp_scan_params(const PhpTokens *tokens, StrView source, size_t open, PhpScannedParams *out) {
    const size_t end = php_lsp_skip_group(tokens, open);
    if (!end) return end;
    size_t begin = php_lsp_next_significant(tokens, open);
    while (begin < end - 1) {
        size_t last = begin, i = begin;
        int depth = 0;
        for (; i < end - 1; ++i) {
            const PhpToken *token = &tokens->items[i];
            if (token->kind == PHP_TOK_OPERATOR) {
                depth += grouping(token->text);
                if (!depth && op(tokens, i, ",")) break;
            }
            if (php_lsp_significant(token)) last = i;
        }
        const PhpScannedParam param = read_param(tokens, source, begin, last, end);
        if (param.name.len) {
            array_push(out, param);
        } else {
            Str type = param.type;
            str_free(&type);
        }
        begin = i < end - 1 ? php_lsp_next_significant(tokens, i) : end;
    }
    return end;
}

void php_lsp_scanned_params_free(PhpScannedParams *params) {
    for (size_t i = 0; i < params->len; ++i) {
        str_free(&params->items[i].type);
        str_free(&params->items[i].text);
    }
    array_free(params);
}

typedef enum { IMPORT_CLASS, IMPORT_FUNCTION, IMPORT_CONST } ImportKind;

static ImportKind import_kind(StrView name) {
    if (sv_eq_ignore_ascii_case(name, SV_LIT("function"))) return IMPORT_FUNCTION;
    if (sv_eq_ignore_ascii_case(name, SV_LIT("const"))) return IMPORT_CONST;
    return IMPORT_CLASS;
}

static StrView strip_slashes(StrView name) {
    while (name.len && name.ptr[0] == '\\') name = sv_tail(name, 1);
    return name;
}

static size_t read_alias(const PhpTokens *tokens, size_t i, StrView *alias) {
    if (!keyword(tokens, i, "as")) return i;
    i = php_lsp_next_significant(tokens, i);
    if (i < tokens->len) *alias = tokens->items[i].text;
    return php_lsp_next_significant(tokens, i);
}

static void emit_import(PhpImportVisitor visit, void *context, ImportKind kind, StrView name, StrView alias) {
    if (kind == IMPORT_CONST) return;
    name = strip_slashes(name);
    if (!alias.len) {
        const size_t slash = sv_rfind_char(name, '\\');
        alias = slash == SV_NPOS ? name : sv_tail(name, slash + 1);
    }
    visit(context, alias, name, kind == IMPORT_FUNCTION);
}

static size_t import_group(const PhpTokens *tokens, size_t i, StrView prefix, ImportKind kind,
                           PhpImportVisitor visit, void *context) {
    while (i < tokens->len && !op(tokens, i, "}")) {
        ImportKind member_kind = kind;
        if (keyword(tokens, i, "function") || keyword(tokens, i, "const")) {
            member_kind = import_kind(tokens->items[i].text);
            i = php_lsp_next_significant(tokens, i);
        }
        if (name_token(tokens, i)) {
            Str full = str_from(strip_slashes(prefix));
            str_push(&full, '\\');
            str_append(&full, tokens->items[i].text);
            StrView alias = SV_LIT("");
            i = read_alias(tokens, php_lsp_next_significant(tokens, i), &alias);
            emit_import(visit, context, member_kind, str_view(&full), alias);
            str_free(&full);
        } else {
            i = php_lsp_next_significant(tokens, i);
        }
        if (op(tokens, i, ",")) i = php_lsp_next_significant(tokens, i);
    }
    return php_lsp_next_significant(tokens, i);
}

size_t php_lsp_scan_imports(const PhpTokens *tokens, size_t start, PhpImportVisitor visit, void *context) {
    size_t i = php_lsp_next_significant(tokens, start);
    ImportKind kind = IMPORT_CLASS;
    if (name_token(tokens, i)) {
        kind = import_kind(tokens->items[i].text);
        if (kind != IMPORT_CLASS) i = php_lsp_next_significant(tokens, i);
    }
    while (i < tokens->len && !op(tokens, i, ";")) {
        if (!name_token(tokens, i)) {
            i = php_lsp_next_significant(tokens, i);
            continue;
        }
        const StrView name = tokens->items[i].text;
        i = php_lsp_next_significant(tokens, i);
        const size_t group = php_lsp_next_significant(tokens, i);
        if (op(tokens, i, "\\") && op(tokens, group, "{")) {
            i = import_group(tokens, php_lsp_next_significant(tokens, group), name, kind, visit, context);
        } else {
            StrView alias = SV_LIT("");
            i = read_alias(tokens, i, &alias);
            emit_import(visit, context, kind, name, alias);
        }
    }
    return i < tokens->len ? i + 1 : i;
}
