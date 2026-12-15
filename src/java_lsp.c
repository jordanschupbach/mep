#include "java_lsp.h"

#include <ctype.h>
#include <stdlib.h>

#include "base/map.h"
#include "base/mem.h"
#include "java_format.h"
#include "java_lsp_javadoc.h"

struct JavaCoreDocument {
    Str text;
    StrView *lines;
    size_t count;
    JavaDocDecls decls;
};

typedef struct TypeContext {
    const StrView *lines;
    size_t count;
    JavaCoreMethodType method_type;
    void *context;
} TypeContext;

static bool word_char(char c) { return isalnum((unsigned char)c) || c == '_'; }
static bool horizontal_space(char c) { return c == ' ' || c == '\t'; }

static bool type_char(char c) { return word_char(c) || c == '.'; }

static Str join_lines(const StrView *lines, size_t count) {
    Str text = {0};
    size_t length = count ? count - 1 : 0;
    for (size_t i = 0; i < count; i++) length += lines[i].len;
    str_reserve(&text, length);
    for (size_t i = 0; i < count; i++) {
        if (i) str_push(&text, '\n');
        str_append(&text, lines[i]);
    }
    return text;
}

JavaCoreDocument *java_lsp_analyze(const StrView *lines, size_t count) {
    JavaCoreDocument *doc = xcalloc(1, sizeof(*doc));
    doc->text = join_lines(lines, count);
    doc->count = count;
    doc->lines = xmalloc(xmul(count, sizeof(*doc->lines)));
    size_t offset = 0;
    for (size_t i = 0; i < count; i++) {
        doc->lines[i] = sv_sub(str_view(&doc->text), offset, lines[i].len);
        offset += lines[i].len + 1;
    }
    doc->decls = java_javadoc_index(str_view(&doc->text), (StrView){0});
    return doc;
}

void java_lsp_document_free(JavaCoreDocument *doc) {
    if (!doc) return;
    java_javadoc_decls_free(&doc->decls);
    free(doc->lines);
    str_free(&doc->text);
    free(doc);
}

StrView java_lsp_text(const JavaCoreDocument *doc) { return str_view(&doc->text); }

static size_t column(StrView line, int col) {
    if (col < 0) return 0;
    return (size_t)col < line.len ? (size_t)col : line.len;
}

static size_t word_start(StrView line, size_t at) {
    while (at && word_char(line.ptr[at - 1])) at--;
    return at;
}

JavaCoreCompletions java_lsp_complete(const JavaCoreDocument *doc, int line, int col) {
    JavaCoreCompletions out = {0};
    if (line < 0 || (size_t)line >= doc->count) return out;
    StrView current = doc->lines[line];
    size_t end = column(current, col);
    size_t start = word_start(current, end);
    StrView prefix = sv_sub(current, start, end - start);
    out.start = (int)start;
    out.end = (int)end;
    StrMap words;
    strmap_init(&words, 1);
    for (size_t row = 0; row < doc->count; row++) {
        StrView text = doc->lines[row];
        for (size_t i = 0; i < text.len;) {
            unsigned char ch = (unsigned char)text.ptr[i];
            if (!word_char((char)ch) || isdigit(ch)) {
                i++;
                continue;
            }
            size_t j = i + 1;
            while (j < text.len && word_char(text.ptr[j])) j++;
            if (!(row == (size_t)line && i == start) && sv_starts_with(sv_tail(text, i), prefix)) {
                strmap_put(&words, sv_sub(text, i, j - i), NULL);
            }
            i = j;
        }
    }
    size_t *order = strmap_sorted_order(&words);
    for (size_t i = 0; i < strmap_len(&words); i++) strlist_push(&out.words, strmap_key_at(&words, order[i]));
    free(order);
    strmap_free(&words);
    return out;
}

static Str mask_literals(StrView text) {
    Str out = str_from(text);
    char quote = 0;
    for (size_t i = 0; i < out.len; i++) {
        char c = out.ptr[i];
        if (!quote) {
            if (c == '"' || c == '\'') quote = c;
        } else if (c == '\\' && i + 1 < out.len) {
            out.ptr[i] = out.ptr[i + 1] = ' ';
            i++;
        } else if (c == quote) {
            quote = 0;
        } else {
            out.ptr[i] = ' ';
        }
    }
    return out;
}

static size_t matching_open(StrView text, size_t close) {
    int depth = 0;
    for (size_t i = close + 1; i-- > 0;) {
        if (text.ptr[i] == ')') depth++;
        else if (text.ptr[i] == '(' && --depth == 0) return i;
    }
    return SV_NPOS;
}

static StrView base_type(StrView type) {
    return sv_trim(sv_sub(type, 0, sv_find_char(type, '<', 0)));
}

static StrView receiver_at_end(StrView text, StrView masked) {
    size_t end = masked.len;
    while (end && horizontal_space(masked.ptr[end - 1])) end--;
    size_t b = end;
    while (b) {
        if (masked.ptr[b - 1] == ')') {
            size_t open = matching_open(masked, b - 1);
            if (open == SV_NPOS) return (StrView){0};
            b = open;
            continue;
        }
        if (!word_char(masked.ptr[b - 1])) break;
        b = word_start(masked, b);
        size_t k = b;
        while (k && horizontal_space(masked.ptr[k - 1])) k--;
        if (k >= 3 && k < b && sv_eq_cstr(sv_sub(masked, k - 3, 3), "new") && (k == 3 || !word_char(masked.ptr[k - 4]))) {
            b = k - 3;
            break;
        }
        if (k && masked.ptr[k - 1] == '.') {
            b = k - 1;
            while (b && horizontal_space(masked.ptr[b - 1])) b--;
        } else {
            break;
        }
    }
    return sv_trim(sv_sub(text, b, end - b));
}

static size_t skip_type_arguments(StrView text, size_t end) {
    if (!end || text.ptr[end - 1] != '>') return end;
    int depth = 0;
    while (end) {
        char c = text.ptr[--end];
        if (c == '>') depth++;
        if (c == '<' && --depth == 0) break;
    }
    return end;
}

Str java_lsp_variable_type(const StrView *lines, size_t count, StrView name) {
    if (!name.len) return (Str){0};
    for (size_t i = 0; i < count; i++) {
        StrView line = lines[i];
        for (size_t at = sv_find(line, name, 0); at != SV_NPOS; at = sv_find(line, name, at + 1)) {
            size_t end = at + name.len;
            if ((at && word_char(line.ptr[at - 1])) || (end < line.len && word_char(line.ptr[end]))) continue;
            while (end < line.len && line.ptr[end] == ' ') end++;
            if (end < line.len) {
                char next = line.ptr[end];
                if (next != '=' && next != ';' && next != ',' && next != ')' && next != ':') continue;
                if (next == '=' && end + 1 < line.len && line.ptr[end + 1] == '=') continue;
            }
            size_t b = at;
            if (!b || line.ptr[b - 1] != ' ') continue;
            while (b && line.ptr[b - 1] == ' ') b--;
            while (b >= 2 && line.ptr[b - 1] == ']' && line.ptr[b - 2] == '[') b -= 2;
            b = skip_type_arguments(line, b);
            size_t a = b;
            while (a && type_char(line.ptr[a - 1])) a--;
            if (a == b) continue;
            if (!isupper((unsigned char)line.ptr[a])) {
                size_t dot = sv_rfind_char(sv_sub(line, a, b - a), '.');
                if (dot == SV_NPOS || !isupper((unsigned char)line.ptr[a + dot + 1])) continue;
            }
            StrView type = sv_sub(line, a, b - a);
            if (!sv_eq_cstr(type, "return") && !sv_eq_cstr(type, "new")) return str_from(type);
        }
    }
    return (Str){0};
}

static bool modifier(StrView type) {
    static const char *const names[] = {"public", "protected", "private", "static", "final",
                                        "abstract", "synchronized", "native", "default", "strictfp"};
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) if (sv_eq_cstr(type, names[i])) return true;
    return false;
}

Str java_lsp_return_type(StrView signature, StrView name) {
    size_t p = SV_NPOS;
    for (size_t at = sv_find(signature, name, 0); at != SV_NPOS; at = sv_find(signature, name, at + 1)) {
        if (at && word_char(signature.ptr[at - 1])) continue;
        size_t k = at + name.len;
        while (k < signature.len && horizontal_space(signature.ptr[k])) k++;
        if (k < signature.len && signature.ptr[k] == '(') {
            p = at;
            break;
        }
    }
    if (p == SV_NPOS) return (Str){0};
    StrView before = sv_trim(sv_sub(signature, 0, p));
    size_t b = before.len;
    while (b >= 2 && before.ptr[b - 1] == ']' && before.ptr[b - 2] == '[') b -= 2;
    size_t brackets = before.len - b;
    b = skip_type_arguments(before, b);
    size_t a = b;
    while (a && type_char(before.ptr[a - 1])) a--;
    StrView type = sv_sub(before, a, b - a);
    if (!type.len || modifier(type)) return (Str){0};
    Str out = str_from(type);
    str_append(&out, sv_tail(before, before.len - brackets));
    return out;
}

Str java_lsp_superclass(StrView signature) {
    bool starts_with_extends = sv_starts_with(signature, SV_LIT("extends "));
    size_t start = starts_with_extends ? 0 : sv_find(signature, SV_LIT(" extends "), 0);
    if (start == SV_NPOS) return (Str){0};
    start += starts_with_extends ? 8u : 9u;
    while (start < signature.len && horizontal_space(signature.ptr[start])) start++;
    size_t end = start;
    while (end < signature.len && type_char(signature.ptr[end])) end++;
    return str_from(sv_sub(signature, start, end - start));
}

static Str capture_initializer(const TypeContext *ctx, size_t row, size_t start) {
    Str rhs = {0};
    int depth = 0;
    bool in_string = false;
    for (size_t i = row; i < ctx->count && i - row < 8; i++, start = 0) {
        StrView text = ctx->lines[i];
        for (size_t k = start; k < text.len; k++) {
            char c = text.ptr[k];
            if (in_string) {
                str_push(&rhs, c);
                if (c == '\\' && k + 1 < text.len) str_push(&rhs, text.ptr[++k]);
                else if (c == '"') in_string = false;
                continue;
            }
            if (c == '"') {
                in_string = true;
            } else if (c == '(' || c == '[' || c == '{') {
                depth++;
            } else if (c == ')' || c == ']' || c == '}') {
                if (!depth) goto done;
                depth--;
            } else if (c == ';' && !depth) {
                goto done;
            }
            str_push(&rhs, c);
        }
        str_push(&rhs, ' ');
    }
    str_free(&rhs);
    return (Str){0};

done: {
        Str result = str_from(sv_trim(str_view(&rhs)));
        str_free(&rhs);
        return result;
    }
}

static Str variable_initializer(const TypeContext *ctx, StrView name) {
    for (size_t i = 0; i < ctx->count; i++) {
        StrView line = ctx->lines[i];
        for (size_t at = sv_find(line, SV_LIT("var"), 0); at != SV_NPOS; at = sv_find(line, SV_LIT("var"), at + 1)) {
            if (at && word_char(line.ptr[at - 1])) continue;
            size_t k = at + 3;
            if (k >= line.len || !horizontal_space(line.ptr[k])) continue;
            while (k < line.len && horizontal_space(line.ptr[k])) k++;
            if (!sv_starts_with(sv_tail(line, k), name)) continue;
            k += name.len;
            if (k < line.len && word_char(line.ptr[k])) continue;
            while (k < line.len && horizontal_space(line.ptr[k])) k++;
            if (k >= line.len || line.ptr[k] != '=' || (k + 1 < line.len && line.ptr[k + 1] == '=')) continue;
            return capture_initializer(ctx, i, k + 1);
        }
    }
    return (Str){0};
}

static Str expression_type(const TypeContext *ctx, StrView expr, int depth);

static bool type_spelling(StrView type) {
    for (size_t i = 0; i < type.len; i++) if (!type_char(type.ptr[i])) return false;
    return true;
}

static Str call_type(const TypeContext *ctx, StrView expr, int depth) {
    size_t open = matching_open(expr, expr.len - 1);
    if (open == SV_NPOS) return (Str){0};
    StrView callee = sv_trim(sv_sub(expr, 0, open));
    if (sv_starts_with(callee, SV_LIT("new "))) {
        StrView type = base_type(sv_tail(callee, 4));
        return type_spelling(type) ? str_from(type) : (Str){0};
    }
    if (!ctx->method_type) return (Str){0};
    int parens = 0;
    for (size_t i = callee.len; i-- > 0;) {
        char ch = callee.ptr[i];
        if (ch == ')') parens++;
        else if (ch == '(') parens--;
        else if (ch == '.' && parens == 0) {
            StrView method = sv_trim(sv_tail(callee, i + 1));
            Str receiver = expression_type(ctx, sv_sub(callee, 0, i), depth + 1);
            Str out = {0};
            if (method.len && receiver.len) {
                Str result = ctx->method_type(str_view(&receiver), method, ctx->context);
                out = str_from(base_type(str_view(&result)));
                str_free(&result);
            }
            str_free(&receiver);
            return out;
        }
    }
    return (Str){0};
}

static Str expression_type(const TypeContext *ctx, StrView expr, int depth) {
    if (depth > 8) return (Str){0};
    Str masked = mask_literals(sv_trim(expr));
    StrView text = str_view(&masked);
    Str out = {0};
    if (text.len && text.ptr[text.len - 1] == ')') {
        out = call_type(ctx, text, depth);
    } else if (text.len && type_spelling(text)) {
        size_t last_dot = sv_rfind_char(text, '.');
        StrView last = last_dot == SV_NPOS ? text : sv_tail(text, last_dot + 1);
        if (last.len && isupper((unsigned char)last.ptr[0])) {
            out = str_from(text);
        } else if (last.len && last_dot == SV_NPOS && !isdigit((unsigned char)last.ptr[0])) {
            Str declared = java_lsp_variable_type(ctx->lines, ctx->count, text);
            if (declared.len) {
                out = str_from(base_type(str_view(&declared)));
            } else {
                Str init = variable_initializer(ctx, text);
                if (init.len) out = expression_type(ctx, str_view(&init), depth + 1);
                str_free(&init);
            }
            str_free(&declared);
        }
    }
    str_free(&masked);
    return out;
}

Str java_lsp_expression_type(const StrView *lines, size_t count, StrView expr, JavaCoreMethodType method_type, void *context) {
    TypeContext ctx = {lines, count, method_type, context};
    return expression_type(&ctx, expr, 0);
}

static Str text_before(const JavaCoreDocument *doc, size_t line, size_t end) {
    Str out = {0};
    for (size_t i = line > 8 ? line - 8 : 0; i < line; i++) {
        StrView text = doc->lines[i];
        str_append(&out, sv_sub(text, 0, sv_find(text, SV_LIT("//"), 0)));
        str_push(&out, ' ');
    }
    str_append(&out, sv_sub(doc->lines[line], 0, end));
    return out;
}

JavaCoreQuery java_lsp_query(const JavaCoreDocument *doc, int line, int col, JavaCoreMethodType method_type, void *context) {
    JavaCoreQuery query = {0};
    if (line < 0 || (size_t)line >= doc->count) return query;
    StrView text = doc->lines[line];
    size_t end = column(text, col);
    size_t start = word_start(text, end);
    while (end < text.len && word_char(text.ptr[end])) end++;
    if (start == end || isdigit((unsigned char)text.ptr[start])) return query;
    if (start && text.ptr[start - 1] == '.') {
        size_t dot = start - 1;
        size_t left = word_start(text, dot);
        StrView qualifier = sv_sub(text, left, dot - left);
        bool chained = !qualifier.len || (left && text.ptr[left - 1] == '.');
        bool resolved = qualifier.len && isupper((unsigned char)qualifier.ptr[0]);
        Str type = {0};
        if (qualifier.len && !resolved) {
            type = java_lsp_variable_type(doc->lines, doc->count, qualifier);
            resolved = type.len != 0;
            if (resolved) qualifier = str_view(&type);
        }
        Str inferred = {0};
        if (chained || !resolved) {
            Str prefix = text_before(doc, (size_t)line, dot);
            Str masked = mask_literals(str_view(&prefix));
            StrView receiver = receiver_at_end(str_view(&prefix), str_view(&masked));
            inferred = java_lsp_expression_type(doc->lines, doc->count, receiver, method_type, context);
            str_free(&masked);
            str_free(&prefix);
            if (inferred.len) qualifier = str_view(&inferred);
        }
        if (qualifier.len) {
            str_append(&query.name, qualifier);
            str_push(&query.name, '.');
        }
        str_free(&inferred);
        str_free(&type);
    }
    str_append(&query.name, sv_sub(text, start, end - start));
    query.range = (JavaCoreRange){line, (int)start, line, (int)end};
    return query;
}

JavaCoreHover java_lsp_hover(const JavaCoreDocument *doc, int line, int col) {
    JavaCoreHover out = {0};
    JavaCoreQuery query = java_lsp_query(doc, line, col, NULL, NULL);
    if (!query.name.len) return out;
    size_t hits = 0;
    for (size_t i = 0; i < doc->decls.len && hits < 4; i++) {
        const JavaDocDecl *d = &doc->decls.items[i];
        if (!java_javadoc_matches(str_view(&d->package), str_view(&d->owner), str_view(&d->name), str_view(&query.name))) continue;
        if (hits++) str_append_cstr(&out.text, "\n\n---\n\n");
        Str page = java_javadoc_render_decl(str_view(&d->signature), sv_from_cstr(d->kind), str_view(&d->package),
                                           str_view(&d->owner), str_view(&d->doc), (StrView){0}, d->line);
        str_append(&out.text, str_view(&page));
        str_free(&page);
    }
    if (hits) out.range = query.range;
    str_free(&query.name);
    return out;
}

Str java_lsp_format_diagnostic(StrView path, JavaCoreRange range, int severity, StrView code, StrView message) {
    const char *kind = severity == 1 ? "error" : severity == 2 ? "warning" : severity == 3 ? "info" : "hint";
    Str out = str_from(path);
    str_appendf(&out, ":%d:%d: %s: ", range.line + 1, range.col + 1, kind);
    str_append(&out, message);
    str_append_cstr(&out, " [");
    str_append(&out, code);
    str_push(&out, ']');
    return out;
}

bool java_lsp_diagnostic_fails(int severity) { return severity == 1 || severity == 2; }

JavaCoreEdit java_lsp_format(const StrView *lines, size_t count, int width, Str *error) {
    JavaCoreEdit edit = {0};
    Str source = join_lines(lines, count);
    JavaFormatOptions options = {width > 0 ? width : 100, 4};
    JavaFormatResult result = java_format(str_view(&source), &options);
    if (!result.ok) {
        str_clear(error);
        if (result.error_line > 0) str_appendf(error, "line %d: ", result.error_line);
        str_append(error, str_view(&result.error));
    } else if (!sv_eq(str_view(&source), str_view(&result.text))) {
        edit.changed = true;
        edit.range.end_line = (int)count - 1;
        edit.range.end_col = count ? (int)lines[count - 1].len : 0;
        edit.text = result.text;
        result.text = (Str){0};
    }
    java_format_free(&result);
    str_free(&source);
    return edit;
}

JavaCoreEdit java_lsp_format_document(const JavaCoreDocument *doc, int width, Str *error) {
    return java_lsp_format(doc->lines, doc->count, width, error);
}
