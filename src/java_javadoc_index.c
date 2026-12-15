#include "java_javadoc_index.h"

#include <ctype.h>

typedef enum TokenKind { PUNCT, IDENT, LITERAL, DOC } TokenKind;

typedef struct Token {
    TokenKind kind;
    StrView text;
    size_t start, end;
    Str doc;
} Token;

typedef ARRAY(Token) Tokens;
typedef ARRAY(size_t) Offsets;

static bool ident_start(unsigned char c) { return isalpha(c) || c == '_' || c == '$' || c >= 0x80; }
static bool ident_char(unsigned char c) { return isalnum(c) || c == '_' || c == '$' || c >= 0x80; }

static Str strip_doc(StrView body) {
    Str out = {0}, clean = {0};
    for (size_t i = 0; i < body.len; i++) if (body.ptr[i] != '\r') str_push(&clean, body.ptr[i]);
    StrView rest = str_view(&clean), line;
    size_t pending_lines = 0;
    while (sv_split_next(&rest, '\n', &line)) {
        size_t start = 0;
        while (start < line.len && (line.ptr[start] == ' ' || line.ptr[start] == '\t')) start++;
        if (start < line.len && line.ptr[start] == '*') {
            start++;
            if (start < line.len && line.ptr[start] == ' ') start++;
        }
        line = sv_tail(line, start);
        while (line.len && (line.ptr[line.len - 1] == ' ' || line.ptr[line.len - 1] == '\t')) line.len--;
        if (out.len) pending_lines++;
        if (!line.len) continue;
        while (pending_lines) {
            str_push(&out, '\n');
            pending_lines--;
        }
        str_append(&out, line);
    }
    str_free(&clean);
    return out;
}

static Tokens tokenize(StrView text) {
    Tokens out = {0};
    size_t i = 0;
    while (i < text.len) {
        unsigned char ch = (unsigned char)text.ptr[i];
        if (isspace(ch)) {
            i++;
            continue;
        }
        StrView rest = sv_tail(text, i);
        if (sv_starts_with(rest, SV_LIT("//"))) {
            size_t next = sv_find_char(text, '\n', i);
            i = next == SV_NPOS ? text.len : next;
            continue;
        }
        Token token = {.start = i, .end = i + 1};
        if (sv_starts_with(rest, SV_LIT("/*"))) {
            size_t close = sv_find(text, SV_LIT("*/"), i + 2);
            size_t end = close == SV_NPOS ? text.len : close + 2;
            if (sv_starts_with(rest, SV_LIT("/**")) && !sv_starts_with(rest, SV_LIT("/**/"))) {
                size_t body_end = close == SV_NPOS ? text.len : close;
                size_t start = i + 3;
                token.kind = DOC;
                token.end = end;
                token.doc = strip_doc(sv_sub(text, start, body_end > start ? body_end - start : 0));
                token.text = str_view(&token.doc);
                array_push(&out, token);
            }
            i = end;
            continue;
        }
        if (sv_starts_with(rest, SV_LIT("\"\"\""))) {
            size_t k = i + 3;
            while (k < text.len && !sv_starts_with(sv_tail(text, k), SV_LIT("\"\"\""))) k += text.ptr[k] == '\\' ? 2u : 1u;
            token.end = k + 3 < text.len ? k + 3 : text.len;
            token.kind = LITERAL;
            token.text = SV_LIT("\"\"\"");
        } else {
            size_t k = i + 1;
            if (ch == '"' || ch == '\'') {
                while (k < text.len && text.ptr[k] != (char)ch && text.ptr[k] != '\n') k += text.ptr[k] == '\\' ? 2u : 1u;
                k = k < text.len ? k + 1 : text.len;
                token.kind = LITERAL;
            } else if (ident_start(ch)) {
                while (k < text.len && ident_char((unsigned char)text.ptr[k])) k++;
                token.kind = IDENT;
            } else if (isdigit(ch)) {
                while (k < text.len && (ident_char((unsigned char)text.ptr[k]) || text.ptr[k] == '.')) k++;
                token.kind = LITERAL;
            }
            token.end = k;
            token.text = sv_sub(text, i, k - i);
        }
        array_push(&out, token);
        i = token.end;
    }
    return out;
}

static void tokens_free(Tokens *tokens) {
    for (size_t i = 0; i < tokens->len; i++) str_free(&tokens->items[i].doc);
    array_free(tokens);
}

static bool is(const Token *token, const char *text) {
    return token->kind != DOC && token->kind != LITERAL && sv_eq_cstr(token->text, text);
}

static bool modifier(StrView text) {
    static const char *const modifiers[] = {
        "public", "protected", "private", "static", "final", "abstract", "native", "synchronized",
        "transient", "volatile", "strictfp", "default", "sealed", "non-sealed",
    };
    for (size_t i = 0; i < sizeof(modifiers) / sizeof(modifiers[0]); i++) {
        if (sv_eq_cstr(text, modifiers[i])) return true;
    }
    return false;
}

typedef struct Context {
    StrView name;
    bool type_body, enum_constants;
} Context;

typedef struct Indexer {
    StrView source, file, doc;
    Str package;
    Tokens tokens;
    Offsets line_starts;
    ARRAY(Context) stack;
    JavaDocDecls decls;
} Indexer;

static int line_of(const Offsets *lines, size_t offset) {
    size_t lo = 0, hi = lines->len;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (lines->items[mid] <= offset) lo = mid + 1;
        else hi = mid;
    }
    return (int)lo;
}

static Str owner(const Indexer *index) {
    Str out = {0};
    for (size_t i = 0; i < index->stack.len; i++) {
        const Context *context = &index->stack.items[i];
        if (!context->type_body) continue;
        if (out.len) str_push(&out, '.');
        str_append(&out, context->name);
    }
    return out;
}

static Str signature(const Indexer *index, size_t start, size_t end) {
    Str out = {0};
    const Token *tokens = index->tokens.items;
    for (size_t i = start; i < end; i++) {
        if (tokens[i].kind == DOC) continue;
        if (out.len && i > start && tokens[i].start > tokens[i - 1].end) str_push(&out, ' ');
        for (size_t k = tokens[i].start; k < tokens[i].end; k++) {
            char c = index->source.ptr[k];
            str_push(&out, c == '\n' || c == '\r' || c == '\t' ? ' ' : c);
        }
    }
    return out;
}

static void add(Indexer *index, const char *kind, const Token *name, Str header) {
    JavaDocDecl decl = {
        .kind = kind, .name = str_from(name->text), .owner = owner(index), .package = str_from(str_view(&index->package)),
        .signature = header, .doc = str_from(index->doc), .file = str_from(index->file),
        .line = line_of(&index->line_starts, name->start),
    };
    array_push(&index->decls, decl);
}

static bool open_group(const Token *token) { return is(token, "(") || is(token, "[") || is(token, "{"); }
static bool close_group(const Token *token) { return is(token, ")") || is(token, "]") || is(token, "}"); }

static size_t skip_balanced(const Token *tokens, size_t k, size_t end) {
    int depth = 0;
    for (; k < end; k++) {
        if (open_group(&tokens[k])) depth++;
        if (close_group(&tokens[k]) && --depth == 0) return k + 1;
    }
    return end;
}

static size_t skip_annotation(const Token *tokens, size_t k, size_t end) {
    if (k + 1 >= end || !is(&tokens[k], "@") || is(&tokens[k + 1], "interface")) return k;
    k++;
    while (k < end && tokens[k].kind == IDENT) {
        k++;
        if (k + 1 >= end || !is(&tokens[k], ".") || tokens[k + 1].kind != IDENT) break;
        k++;
    }
    if (k < end && is(&tokens[k], "(")) k = skip_balanced(tokens, k, end);
    return k;
}

static size_t enum_constant(Indexer *index, size_t i) {
    const Token *tokens = index->tokens.items;
    size_t end = index->tokens.len;
    const Token *token = &tokens[i];
    if (is(token, ";") || is(token, "}") || is(token, ",")) {
        if (is(token, ";")) array_last(&index->stack).enum_constants = false;
        if (is(token, "}")) index->stack.len--;
        index->doc = (StrView){0};
        return i + 1;
    }
    size_t k = skip_annotation(tokens, i, end);
    while (k < end && tokens[k].kind == DOC) k++;
    if (k < end && tokens[k].kind == IDENT) {
        size_t name = k++;
        if (k < end && is(&tokens[k], "(")) k = skip_balanced(tokens, k, end);
        add(index, "constant", &tokens[name], signature(index, name, k));
        if (k < end && is(&tokens[k], "{")) k = skip_balanced(tokens, k, end);
        index->doc = (StrView){0};
        return k;
    }
    return k == i ? i + 1 : k;
}

static void add_field(Indexer *index, const Token *token, StrView type) {
    Str header = str_from(type);
    str_push(&header, ' ');
    str_append(&header, token->text);
    add(index, "field", token, header);
}

static size_t skip_initializer(Indexer *index, size_t k, StrView type) {
    size_t end = index->tokens.len;
    const Token *tokens = index->tokens.items;
    int depth = 0;
    for (; k < end; k++) {
        const Token *token = &tokens[k];
        if (open_group(token)) depth++;
        else if (close_group(token)) {
            if (--depth < 0) return k;
        } else if (depth == 0 && is(token, ";")) {
            return k + 1;
        } else if (depth == 0 && is(token, ",") && type.len && k + 1 < end && tokens[k + 1].kind == IDENT) {
            add_field(index, &tokens[k + 1], type);
        }
    }
    return end;
}

static size_t fields(Indexer *index, size_t start, size_t end, size_t sig_start) {
    const Token *tokens = index->tokens.items;
    int angle = 0;
    size_t type_end = end;
    Offsets names = {0};
    for (size_t k = start; k < end; k++) {
        const Token *token = &tokens[k];
        if (is(token, "<")) angle++;
        if (is(token, ">")) angle--;
        if (token->kind != IDENT || angle || k == start) continue;
        if (k + 1 == end || is(&tokens[k + 1], ",") || is(&tokens[k + 1], "[")) {
            if (!names.len) type_end = k;
            array_push(&names, k);
        }
    }
    if (!names.len) return end + 1;
    Str type = signature(index, sig_start, type_end);
    for (size_t i = 0; i < names.len; i++) add_field(index, &tokens[names.items[i]], str_view(&type));
    array_free(&names);
    size_t next = is(&tokens[end], "=") ? skip_initializer(index, end + 1, str_view(&type)) : end + 1;
    str_free(&type);
    return next;
}

static size_t member(Indexer *index, size_t start) {
    const Token *tokens = index->tokens.items;
    size_t end = index->tokens.len, j = start;
    int depth = 0;
    for (; j < end; j++) {
        const Token *t = &tokens[j];
        if (is(t, "(") || is(t, "[")) depth++;
        else if (is(t, ")") || is(t, "]")) depth--;
        else if (depth <= 0 && (is(t, "{") || is(t, ";") || is(t, "=") || is(t, "}"))) break;
        else if (depth > 0 && is(t, "{")) j = skip_balanced(tokens, j, end) - 1;
    }
    if (j == end || is(&tokens[j], "}")) return j;
    bool body = is(&tokens[j], "{");
    size_t h = start;
    for (;;) {
        while (h < j && tokens[h].kind == DOC) h++;
        size_t next = skip_annotation(tokens, h, j);
        if (next == h) break;
        h = next;
    }
    size_t sig_start = h;
    while (h < j && tokens[h].kind == IDENT && modifier(tokens[h].text)) h++;
    for (size_t k = h; k < j; k++) {
        const Token *t = &tokens[k];
        const char *kind = NULL;
        if (is(t, "class")) kind = "class";
        else if (is(t, "interface")) kind = "interface";
        else if (is(t, "enum")) kind = "enum";
        else if (is(t, "@") && k + 1 < j && is(&tokens[k + 1], "interface")) {
            kind = "annotation";
            k++;
        } else if (is(t, "record") && k + 2 < j && tokens[k + 1].kind == IDENT &&
                   (is(&tokens[k + 2], "(") || is(&tokens[k + 2], "<"))) {
            kind = "record";
        }
        if (!kind) continue;
        Context context = {0};
        if (k + 1 < j && tokens[k + 1].kind == IDENT) {
            const Token *name = &tokens[k + 1];
            add(index, kind, name, signature(index, sig_start, j));
            context = (Context){name->text, true, is(t, "enum")};
        }
        if (body) array_push(&index->stack, context);
        return j + 1;
    }
    for (size_t k = h; k < j; k++) {
        if (!is(&tokens[k], "(")) continue;
        if (k > h && tokens[k - 1].kind == IDENT) {
            bool ctor = index->stack.len && k - 1 == h && sv_eq(tokens[k - 1].text, array_last(&index->stack).name);
            add(index, ctor ? "constructor" : "method", &tokens[k - 1], signature(index, sig_start, j));
        }
        if (body) array_push(&index->stack, ((Context){0}));
        return is(&tokens[j], "=") ? skip_initializer(index, j + 1, (StrView){0}) : j + 1;
    }
    if (body) {
        array_push(&index->stack, ((Context){0}));
        return j + 1;
    }
    return fields(index, h, j, sig_start);
}

JavaDocDecls java_javadoc_index(StrView text, StrView file) {
    Indexer index = {.source = text, .file = file, .tokens = tokenize(text)};
    array_push(&index.line_starts, 0);
    for (size_t i = 0; i < text.len; i++) if (text.ptr[i] == '\n') array_push(&index.line_starts, i + 1);
    size_t n = index.tokens.len;
    const Token *tokens = index.tokens.items;
    for (size_t i = 0; i < n;) {
        const Token *token = &tokens[i];
        if (token->kind == DOC) {
            index.doc = token->text;
            i++;
            continue;
        }
        if (index.stack.len && !array_last(&index.stack).type_body) {
            if (is(token, "{")) array_push(&index.stack, ((Context){0}));
            if (is(token, "}")) index.stack.len--;
            i++;
        } else if (index.stack.len && array_last(&index.stack).enum_constants) {
            i = enum_constant(&index, i);
            continue;
        } else if (is(token, "}") || is(token, ";") || is(token, "{")) {
            if (is(token, "}") && index.stack.len) index.stack.len--;
            if (is(token, "{")) array_push(&index.stack, ((Context){0}));
            i++;
        } else if (!index.stack.len && (is(token, "package") || is(token, "import"))) {
            bool package = is(token, "package");
            if (package) str_clear(&index.package);
            size_t k = i + 1;
            while (k < n && !is(&tokens[k], ";")) {
                if (package && tokens[k].kind != DOC) str_append(&index.package, tokens[k].text);
                k++;
            }
            i = k + 1;
        } else {
            i = member(&index, i);
        }
        index.doc = (StrView){0};
    }
    tokens_free(&index.tokens);
    array_free(&index.stack);
    array_free(&index.line_starts);
    str_free(&index.package);
    return index.decls;
}

Str java_javadoc_package(StrView text) {
    Tokens tokens = tokenize(text);
    Str out = {0};
    for (size_t i = 0; i < tokens.len; i++) {
        const Token *token = &tokens.items[i];
        if (is(token, "package")) {
            for (size_t k = i + 1; k < tokens.len && !is(&tokens.items[k], ";"); k++) str_append(&out, tokens.items[k].text);
            break;
        }
        if (is(token, "import") || is(token, "class") || is(token, "interface") || is(token, "public")) break;
    }
    tokens_free(&tokens);
    return out;
}

void java_javadoc_decl_free(JavaDocDecl *d) {
    str_free(&d->name);
    str_free(&d->owner);
    str_free(&d->package);
    str_free(&d->signature);
    str_free(&d->doc);
    str_free(&d->file);
}

void java_javadoc_decls_free(JavaDocDecls *decls) {
    for (size_t i = 0; i < decls->len; i++) java_javadoc_decl_free(&decls->items[i]);
    array_free(decls);
}
