#include "cpp_lsp_text.h"

#include <ctype.h>
#include <limits.h>

#include "base/fs.h"
#include "base/map.h"
#include "base/sort.h"

size_t cpp_lsp_occurrence_at(CppLspSpans spans, int line, int col) {
    size_t best = SV_NPOS;
    int best_col = 0;
    for (size_t i = 0; i < spans.count; i++) {
        CppLspSpan span;
        spans.at(spans.context, i, &span);
        if (span.start.line != line || col < span.start.col || col > span.end.col) continue;
        if (best == SV_NPOS || span.start.col > best_col) {
            best = i;
            best_col = span.start.col;
        }
    }
    return best;
}

static bool contains(CppPos start, CppPos end, int line, int col, bool edges) {
    if (line < start.line || line > end.line) return false;
    if (line == start.line && (col < start.col || (!edges && col == start.col))) return false;
    if (line == end.line && (col > end.col || (!edges && col == end.col))) return false;
    return true;
}

bool cpp_lsp_position_in_literal(CppLspComments comments, CppLspSpans literals, int line, int col) {
    for (size_t i = 0; i < comments.count; i++) {
        CppLexComment comment;
        comments.at(comments.context, i, &comment);
        if (contains(comment.start, comment.end, line, col, true)) return true;
    }
    for (size_t i = 0; i < literals.count; i++) {
        CppLspSpan span;
        literals.at(literals.context, i, &span);
        if (span.active && contains(span.start, span.end, line, col, false)) return true;
    }
    return false;
}

static bool identifier_at(StrView line, size_t i) {
    return i < line.len && cpp_lex_ident_char((unsigned char)line.ptr[i]);
}

StrView cpp_lsp_word_at(StrView line, int col, int *start, int *end) {
    if (start) *start = col;
    if (end) *end = col;
    if (col < 0) return (StrView){0};
    size_t pos = (size_t)col < line.len ? (size_t)col : line.len;
    if (pos && !identifier_at(line, pos) && identifier_at(line, pos - 1)) pos--;
    if (!identifier_at(line, pos)) return (StrView){0};
    size_t a = pos, b = pos + 1;
    while (a && identifier_at(line, a - 1)) a--;
    while (identifier_at(line, b)) b++;
    if (start) *start = (int)a;
    if (end) *end = (int)b;
    return sv_make(line.ptr + a, b - a);
}

static bool space(char c) { return c == ' ' || c == '\t' || c == '\r'; }
static StrView trim_right(StrView s) {
    while (s.len && space(s.ptr[s.len - 1])) s.len--;
    return s;
}
static StrView trim(StrView s) {
    if (!s.len) return s;
    size_t first = 0;
    while (first < s.len && space(s.ptr[first])) first++;
    return trim_right(sv_tail(s, first));
}

static StrView word(StrView s, StrView *rest) {
    s = trim(s);
    size_t end = 0;
    while (end < s.len && s.ptr[end] != ' ' && s.ptr[end] != '\t') end++;
    *rest = end < s.len ? trim(sv_tail(s, end)) : (StrView){0};
    return sv_make(s.ptr, end);
}

static bool any_word(StrView text, const char *const *words, size_t count) {
    for (size_t i = 0; i < count; i++)
        if (sv_eq_cstr(text, words[i])) return true;
    return false;
}
#define ONE_OF(text, ...) \
    any_word((text), (const char *const[]){__VA_ARGS__}, sizeof((const char *const[]){__VA_ARGS__}) / sizeof(char *))

static Str strip_inline(StrView s) {
    Str out = {0};
    for (size_t i = 0; i < s.len; i++) {
        const char c = s.ptr[i];
        if ((c == '@' || c == '\\') && i + 1 < s.len) {
            size_t end = i + 1;
            while (end < s.len && isalpha((unsigned char)s.ptr[end])) end++;
            StrView command = sv_make(s.ptr + i + 1, end - i - 1);
            if (end < s.len && s.ptr[end] == ' ' && ONE_OF(command, "p", "a", "c", "e", "b", "em", "ref")) {
                i = end;
                continue;
            }
        }
        str_push(&out, c);
    }
    return out;
}

typedef struct DocEntry {
    StrView name;
    StrList text;
} DocEntry;
typedef ARRAY(DocEntry) DocEntries;
typedef ARRAY(StrView) DocLines;
typedef struct Doc {
    StrList prose, returns, see;
    DocEntries params, tparams, exceptions;
    DocEntries *list;
    StrList *flat;
    DocLines code;
    bool in_code;
} Doc;

static void inline_line(StrList *out, StrView text) { array_push(out, strip_inline(text)); }

static void blank(StrList *out) {
    if (out->len && out->items[out->len - 1].len) strlist_push(out, (StrView){0});
}

static size_t indent_size(StrView line) {
    size_t n = 0;
    while (n < line.len && (line.ptr[n] == ' ' || line.ptr[n] == '\t')) n++;
    return n;
}

static void flush_code(Doc *doc) {
    size_t indent = SV_NPOS;
    DocLines *code = &doc->code;
    for (size_t i = 0; i < code->len; i++) {
        if (!trim(code->items[i]).len) continue;
        const size_t n = indent_size(code->items[i]);
        if (n < indent) indent = n;
    }
    if (indent == SV_NPOS) indent = 0;
    while (code->len && !trim(code->items[code->len - 1]).len) code->len--;
    for (size_t i = 0; i < code->len; i++) {
        Str line = str_from(SV_LIT("    "));
        if (code->items[i].len >= indent) str_append(&line, sv_tail(code->items[i], indent));
        array_push(&doc->prose, line);
    }
    strlist_push(&doc->prose, (StrView){0});
    code->len = 0;
}

static bool labelled(Doc *doc, StrView command, StrView rest) {
    static const struct {
        const char *tag, *title;
    } labels[] = {
        {"note", "Note"},        {"warning", "Warning"},    {"attention", "Attention"},
        {"pre", "Precondition"}, {"post", "Postcondition"}, {"deprecated", "Deprecated"},
        {"since", "Since"},      {"todo", "To do"},         {"bug", "Bug"},
        {"remark", "Remark"},    {"remarks", "Remark"},     {"invariant", "Invariant"},
    };
    for (size_t i = 0; i < sizeof labels / sizeof labels[0]; i++) {
        if (!sv_eq_cstr(command, labels[i].tag)) continue;
        blank(&doc->prose);
        Str line = str_from(sv_from_cstr(labels[i].title));
        Str text = strip_inline(rest);
        str_append_cstr(&line, ": ");
        str_append(&line, str_view(&text));
        str_free(&text);
        array_push(&doc->prose, line);
        doc->flat = &doc->prose;
        return true;
    }
    return false;
}

static bool doc_command(Doc *doc, StrView text) {
    StrView rest;
    StrView command = sv_tail(word(text, &rest), 1);
    const size_t brace = sv_find_char(command, '{', 0);
    if (brace != SV_NPOS) command.len = brace;
    doc->flat = NULL;
    doc->list = NULL;
    if (ONE_OF(command, "code", "verbatim")) {
        doc->in_code = true;
        return true;
    }
    if (ONE_OF(command, "brief", "short", "details"))
        doc->flat = &doc->prose;
    else if (ONE_OF(command, "return", "returns", "retval", "result"))
        doc->flat = &doc->returns;
    else if (ONE_OF(command, "see", "sa"))
        doc->flat = &doc->see;
    if (doc->flat) {
        if (rest.len) inline_line(doc->flat, rest);
        return true;
    }
    const bool parameter = ONE_OF(command, "param", "tparam");
    if (parameter || ONE_OF(command, "throws", "throw", "exception")) {
        StrView description;
        StrView name = word(rest, &description);
        if (parameter && name.len && name.ptr[0] == '[') name = word(description, &description);
        DocEntry item = {.name = name};
        if (description.len) inline_line(&item.text, description);
        doc->list = !parameter ? &doc->exceptions : sv_eq_cstr(command, "param") ? &doc->params : &doc->tparams;
        array_push(doc->list, item);
        return true;
    }
    if (sv_eq_cstr(command, "par")) {
        blank(&doc->prose);
        Str label = rest.len ? strip_inline(rest) : str_from(SV_LIT("Note"));
        str_push(&label, ':');
        array_push(&doc->prose, label);
        doc->flat = &doc->prose;
        return true;
    }
    return labelled(doc, command, rest) ||
           ONE_OF(command, "{", "}", "name", "file", "ingroup", "addtogroup", "defgroup", "internal", "endinternal");
}

static void doc_line(Doc *doc, StrView line) {
    line = trim_right(line);
    StrView text = trim(line);
    if (doc->in_code) {
        if (ONE_OF(text, "@endcode", "\\endcode", "@endverbatim", "\\endverbatim")) {
            doc->in_code = false;
            flush_code(doc);
        } else {
            array_push(&doc->code, line);
        }
        return;
    }
    if (!text.len) {
        doc->list = NULL;
        doc->flat = NULL;
        blank(&doc->prose);
    } else if (!((text.ptr[0] == '@' || text.ptr[0] == '\\') && doc_command(doc, text))) {
        if (doc->list && doc->list->len)
            inline_line(&doc->list->items[doc->list->len - 1].text, text);
        else
            inline_line(doc->flat ? doc->flat : &doc->prose, text);
    }
}

static bool heading(StrView text, const char *const *prefixes, size_t count) {
    if (text.len < 2 || text.ptr[text.len - 1] != ':' || sv_find_char(text, ' ', 0) != SV_NPOS) return false;
    for (size_t i = 0; i < count; i++)
        if (sv_starts_with(text, sv_from_cstr(prefixes[i]))) return true;
    return false;
}

static void split_prose(StrList *prose, StrList *body, StrList *tail) {
    enum { NORMAL, EXAMPLE, REFERENCES } mode = NORMAL;
    while (prose->len && !prose->items[prose->len - 1].len) str_free(&prose->items[--prose->len]);
    const char *const samples[] = {"Example", "Usage"};
    const char *const references[] = {"Reference", "Source", "Bibliography", "Citation"};
    for (size_t i = 0; i < prose->len; i++) {
        const StrView text = str_view(&prose->items[i]);
        if (heading(text, samples, sizeof samples / sizeof samples[0])) {
            mode = EXAMPLE;
        } else if (heading(text, references, sizeof references / sizeof references[0])) {
            mode = REFERENCES;
        } else if (mode == EXAMPLE && text.len && !sv_starts_with(text, SV_LIT("    "))) {
            mode = NORMAL;
        } else if (mode == REFERENCES && !text.len) {
            size_t next = i + 1;
            while (next < prose->len && !prose->items[next].len) next++;
            if (next >= prose->len || !sv_starts_with(str_view(&prose->items[next]), SV_LIT("- "))) mode = NORMAL;
        } else if (mode == REFERENCES && !sv_starts_with(text, SV_LIT("- "))) {
            Str continuation = str_from(SV_LIT("  "));
            str_append(&continuation, text);
            array_push(tail, continuation);
            continue;
        }
        strlist_push(mode == NORMAL ? body : tail, text);
    }
}

static void add_line(Str *out, StrView line) {
    str_append(out, line);
    str_push(out, '\n');
}

static void add_block(Str *out, const StrList *block) {
    bool last_blank = true;
    for (size_t i = 0; i < block->len; i++) {
        const StrView line = str_view(&block->items[i]);
        if (!line.len && last_blank) continue;
        add_line(out, line);
        last_blank = !line.len;
    }
    while (out->len >= 2 && out->ptr[out->len - 1] == '\n' && out->ptr[out->len - 2] == '\n') {
        str_erase(out, out->len - 1, 1);
    }
}

static void add_indent(Str *out, size_t count) {
    for (size_t i = 0; i < count; i++) str_push(out, ' ');
}

static void add_entries(Str *out, const char *title, const DocEntries *entries) {
    if (!entries->len) return;
    if (out->len) str_push(out, '\n');
    add_line(out, sv_from_cstr(title));
    size_t width = 0;
    for (size_t i = 0; i < entries->len; i++) {
        if (entries->items[i].name.len > width) width = entries->items[i].name.len;
    }
    if (width > 24) width = 24;
    for (size_t i = 0; i < entries->len; i++) {
        const DocEntry *entry = &entries->items[i];
        add_indent(out, 2);
        str_append(out, entry->name);
        if (!entry->text.len) {
            str_push(out, '\n');
            continue;
        }
        add_indent(out, 2 + (width > entry->name.len ? width - entry->name.len : 0));
        add_line(out, str_view(&entry->text.items[0]));
        for (size_t j = 1; j < entry->text.len; j++) {
            add_indent(out, width + 4);
            add_line(out, str_view(&entry->text.items[j]));
        }
    }
}

static void free_entries(DocEntries *entries) {
    for (size_t i = 0; i < entries->len; i++) strlist_free(&entries->items[i].text);
    array_free(entries);
}

Str cpp_lsp_format_doc(StrView raw) {
    Doc doc = {0};
    for (size_t start = 0; start <= raw.len;) {
        const size_t newline = sv_find_char(raw, '\n', start);
        const size_t end = newline == SV_NPOS ? raw.len : newline;
        doc_line(&doc, sv_make(raw.ptr ? raw.ptr + start : NULL, end - start));
        if (newline == SV_NPOS) break;
        start = end + 1;
    }
    if (doc.in_code) flush_code(&doc);

    StrList body = {0}, tail = {0};
    split_prose(&doc.prose, &body, &tail);
    Str out = {0};
    add_block(&out, &body);
    add_entries(&out, "Template parameters:", &doc.tparams);
    add_entries(&out, "Parameters:", &doc.params);
    if (doc.returns.len) {
        if (out.len && !doc.params.len && !doc.tparams.len) str_push(&out, '\n');
        str_append_cstr(&out, "Returns: ");
        add_line(&out, str_view(&doc.returns.items[0]));
        for (size_t i = 1; i < doc.returns.len; i++) {
            add_indent(&out, 9);
            add_line(&out, str_view(&doc.returns.items[i]));
        }
    }
    add_entries(&out, "Throws:", &doc.exceptions);
    if (tail.len) {
        if (out.len) str_push(&out, '\n');
        add_block(&out, &tail);
    }
    if (doc.see.len) {
        if (out.len) str_push(&out, '\n');
        str_append_cstr(&out, "See also: ");
        bool any = false;
        for (size_t i = 0; i < doc.see.len; i++) {
            if (any) str_push(&out, ' ');
            str_append(&out, str_view(&doc.see.items[i]));
            any = any || doc.see.items[i].len;
        }
        str_push(&out, '\n');
    }
    size_t length = out.len;
    while (length && (out.ptr[length - 1] == '\n' || out.ptr[length - 1] == ' ')) length--;
    str_erase(&out, length, out.len - length);
    strlist_free(&body);
    strlist_free(&tail);
    strlist_free(&doc.prose);
    strlist_free(&doc.returns);
    strlist_free(&doc.see);
    free_entries(&doc.params);
    free_entries(&doc.tparams);
    free_entries(&doc.exceptions);
    array_free(&doc.code);
    return out;
}

static StrView drop_space(StrView text) { return text.len && text.ptr[0] == ' ' ? sv_tail(text, 1) : text; }

static StrView strip_block_end(StrView text) {
    if (sv_ends_with(text, SV_LIT("*/"))) text.len -= 2;
    return text;
}

static void append_comment(Str *out, CppLexComment comment) {
    StrView text = comment.text;
    if (out->len) str_push(out, '\n');
    if (!comment.block) {
        text = sv_tail(text, 2);
        if (text.len && (text.ptr[0] == '/' || text.ptr[0] == '!')) text = sv_tail(text, 1);
        str_append(out, drop_space(text));
        return;
    }
    if (sv_starts_with(text, SV_LIT("/*"))) text = sv_tail(text, 2);
    text = strip_block_end(text);
    if (text.len && (text.ptr[0] == '*' || text.ptr[0] == '!')) text = sv_tail(text, 1);
    for (size_t start = 0; start <= text.len;) {
        const size_t newline = sv_find_char(text, '\n', start);
        const size_t end = newline == SV_NPOS ? text.len : newline;
        StrView line = sv_make(text.ptr ? text.ptr + start : NULL, end - start);
        const size_t lead = indent_size(line);
        if (start) {
            str_push(out, '\n');
            if (lead < line.len && line.ptr[lead] == '*') line = drop_space(sv_tail(line, lead + 1));
        } else {
            line = drop_space(line);
        }
        str_append(out, line);
        if (newline == SV_NPOS) break;
        start = end + 1;
    }
}

Str cpp_lsp_doc_above(CppLspComments comments, int line) {
    ARRAY(CppLexComment) block = {0};
    int want = line;
    for (int guard = 0; want > INT_MIN && guard < 200; guard++) {
        CppLexComment found = {0};
        bool have = false;
        for (size_t i = 0; i < comments.count; i++) {
            CppLexComment comment;
            comments.at(comments.context, i, &comment);
            if (comment.own_line && comment.end.line == want - 1) {
                found = comment;
                have = true;
            }
        }
        if (!have) break;
        array_push(&block, found);
        want = found.start.line;
    }
    if (!block.len) {
        for (size_t i = 0; i < comments.count; i++) {
            CppLexComment comment;
            comments.at(comments.context, i, &comment);
            if (comment.own_line || comment.start.line != line || comment.text.len < 4) continue;
            if (!ONE_OF(sv_make(comment.text.ptr, 4), "///<", "//!<", "/**<", "/*!<")) continue;
            StrView text = sv_tail(comment.text, 4);
            if (comment.block) text = strip_block_end(text);
            return cpp_lsp_format_doc(trim(text));
        }
        return (Str){0};
    }
    Str raw = {0};
    for (size_t i = block.len; i > 0; i--) append_comment(&raw, block.items[i - 1]);
    array_free(&block);
    Str formatted = cpp_lsp_format_doc(str_view(&raw));
    str_free(&raw);
    return formatted;
}

static void count_parameter(StrView text, CppLspArity *arity) {
    if (sv_find(text, SV_LIT("..."), 0) != SV_NPOS) {
        arity->maximum = 1 << 20;
    } else {
        arity->maximum++;
        if (sv_find_char(text, '=', 0) == SV_NPOS && !sv_starts_with(text, SV_LIT("void"))) arity->minimum++;
    }
}

CppLspArity cpp_lsp_arity(StrView detail) {
    size_t open = 0;
    int angle = 0;
    for (; open < detail.len; open++) {
        const char c = detail.ptr[open];
        if (c == '<') angle++;
        if (c == '>' && angle > 0) angle--;
        if (c == '(' && !angle) break;
    }
    if (open == detail.len) return (CppLspArity){-1, -1};
    CppLspArity arity = {0};
    int depth = 0;
    size_t start = open + 1, i = start;
    size_t count = 0;
    StrView first_parameter = {0};
    for (; i < detail.len; i++) {
        const char c = detail.ptr[i];
        if (c == '(' || c == '<' || c == '{' || c == '[') depth++;
        if ((c == ')' || c == '>' || c == '}' || c == ']') && depth > 0)
            depth--;
        else if (c == ')' && !depth)
            break;
        if (c == ',' && !depth) {
            const StrView parameter = sv_sub(detail, start, i - start);
            if (!count++) first_parameter = parameter;
            count_parameter(parameter, &arity);
            start = i + 1;
        }
    }
    const StrView last = sv_sub(detail, start, i - start);
    size_t first = 0;
    while (first < last.len && last.ptr[first] == ' ') first++;
    if (first < last.len) {
        if (!count++) first_parameter = last;
        count_parameter(last, &arity);
    }
    if (count == 1) {
        size_t first_byte = 0;
        while (first_byte < first_parameter.len && first_parameter.ptr[first_byte] == ' ') first_byte++;
        if (sv_eq_cstr(sv_tail(first_parameter, first_byte), "void")) return (CppLspArity){0, 0};
    }
    return arity;
}

static void add_parameter(StrList *out, Str *current) {
    StrView param = str_view(current);
    size_t first = 0;
    while (first < param.len && param.ptr[first] == ' ') first++;
    while (param.len > first && param.ptr[param.len - 1] == ' ') param.len--;
    strlist_push(out, sv_sub(param, first, param.len - first));
    str_clear(current);
}

void cpp_lsp_split_parameters(StrView label, StrList *out) {
    const size_t open = sv_find_char(label, '(', 0);
    if (open == SV_NPOS) return;
    int depth = 0;
    Str current = {0};
    for (size_t i = open; i < label.len; i++) {
        const char c = label.ptr[i];
        if (c == '(' || c == '[' || c == '<') depth++;
        if (c == ')' || c == ']' || c == '>') {
            if (--depth == 0) break;
        }
        if (depth == 1 && c == ',') {
            add_parameter(out, &current);
        } else if (!(depth == 1 && !current.len && (c == ' ' || c == '('))) {
            str_push(&current, c);
        }
    }
    if (current.len) add_parameter(out, &current);
    str_free(&current);
}

StrView cpp_lsp_parameter_name(StrView param) {
    if (!param.len) return param;
    size_t end = sv_find_char(param, '=', 0);
    if (end == SV_NPOS) end = param.len;
    while (end && !identifier_at(param, end - 1)) end--;
    size_t start = end;
    while (start && identifier_at(param, start - 1)) start--;
    return sv_sub(param, start, end - start);
}

typedef struct CallCursor {
    const StrView *lines;
    size_t count, line, col;
} CallCursor;

static char call_at(const CallCursor *cursor) {
    if (cursor->line >= cursor->count) return '\0';
    const StrView text = cursor->lines[cursor->line];
    return cursor->col < text.len ? text.ptr[cursor->col] : '\0';
}

static void call_advance(CallCursor *cursor) {
    if (cursor->line >= cursor->count) return;
    if (++cursor->col < cursor->lines[cursor->line].len) return;
    cursor->line++;
    cursor->col = 0;
    while (cursor->line < cursor->count && !cursor->lines[cursor->line].len) cursor->line++;
}

static void call_skip_spaces(CallCursor *cursor) {
    while (call_at(cursor) == ' ' || call_at(cursor) == '\t') call_advance(cursor);
}

int cpp_lsp_call_arg_count(const StrView *lines, size_t count, int line, int col) {
    CallCursor cursor = {lines, count, (size_t)line, (size_t)col};
    call_skip_spaces(&cursor);
    if (call_at(&cursor) == '<') {
        int depth = 0;
        for (int guard = 0; guard < 400 && cursor.line < count; guard++) {
            const char c = call_at(&cursor);
            if (c == '<') depth++;
            const bool closed = c == '>' && --depth == 0;
            call_advance(&cursor);
            if (closed) break;
        }
        call_skip_spaces(&cursor);
    }
    if (call_at(&cursor) != '(') return -1;
    call_advance(&cursor);

    int depth = 0, commas = 0;
    bool any = false;
    char quote = 0;
    for (int guard = 0; guard < 4000 && cursor.line < count; guard++) {
        const char c = call_at(&cursor);
        if (quote) {
            if (c == '\\')
                call_advance(&cursor);
            else if (c == quote)
                quote = 0;
        } else if (c == '"' || c == '\'') {
            quote = c;
            any = true;
        } else if (c == '(' || c == '[' || c == '{') {
            depth++;
            any = true;
        } else if (c == ')' || c == ']' || c == '}') {
            if (!depth) return any ? commas + 1 : 0;
            depth--;
        } else if (c == ',' && !depth) {
            commas++;
        } else if (c != ' ' && c != '\t' && c != '\0') {
            any = true;
        }
        call_advance(&cursor);
    }
    return -1;
}

void cpp_lsp_signature_docs(StrView doc, const StrView *params, size_t count, Str *summary, StrList *param_docs) {
    StrMap descriptions;
    strmap_init(&descriptions, sizeof(Str));
    Str *current = NULL;
    bool summary_done = false, in_params = false;
    for (size_t offset = 0; offset <= doc.len;) {
        const size_t newline = sv_find_char(doc, '\n', offset);
        const size_t end = newline == SV_NPOS ? doc.len : newline;
        const StrView line = sv_make(doc.ptr ? doc.ptr + offset : NULL, end - offset);
        const bool heading = sv_eq_cstr(line, "Parameters:");
        if (!summary_done) {
            if (heading) {
                summary_done = true;
            } else if (indent_size(line) == line.len) {
                summary_done = summary->len != 0;
            } else {
                if (summary->len) str_push(summary, '\n');
                str_append(summary, line);
            }
        }
        if (heading) {
            in_params = true;
        } else if (in_params) {
            if (!line.len || line.ptr[0] != ' ') break;
            size_t start = 0;
            while (start < line.len && line.ptr[start] == ' ') start++;
            if (start == 2 && start < line.len) {
                size_t name_end = start;
                while (name_end < line.len && line.ptr[name_end] != ' ') name_end++;
                bool added;
                current = strmap_put(&descriptions, sv_sub(line, start, name_end - start), &added);
                if (added)
                    *current = (Str){0};
                else
                    str_clear(current);
                while (name_end < line.len && line.ptr[name_end] == ' ') name_end++;
                str_append(current, sv_tail(line, name_end));
            } else if (current && start < line.len) {
                str_push(current, ' ');
                str_append(current, sv_tail(line, start));
            }
        }
        if (newline == SV_NPOS) break;
        offset = end + 1;
    }
    for (size_t i = 0; i < count; i++) {
        const Str *description = strmap_get(&descriptions, cpp_lsp_parameter_name(params[i]));
        strlist_push(param_docs, description ? str_view(description) : (StrView){0});
    }
    for (size_t i = 0; i < strmap_len(&descriptions); i++) str_free(strmap_value_at(&descriptions, i));
    strmap_free(&descriptions);
}

Str cpp_lsp_symbol_detail(StrView name, StrView detail, StrView type_text) {
    if (detail.len) return str_from(detail);
    if (!type_text.len) return str_from(name);
    Str result = str_from(type_text);
    str_push(&result, ' ');
    str_append(&result, name);
    return result;
}

void cpp_lsp_collect_overloads(CppLspOverloadIds *out, int symbol, size_t count,
                               const void *context, CppLspReadOverloadSymbol read_symbol) {
    const size_t start = out->len;
    const CppLspOverloadSymbol target = read_symbol(context, (size_t)symbol);
    if (target.callable) {
        StrMap seen;
        strmap_init(&seen, sizeof(bool));
        for (size_t i = 0; i < count; i++) {
            const CppLspOverloadSymbol entry = read_symbol(context, i);
            if (!entry.callable || entry.scope != target.scope || !sv_eq(entry.name, target.name)) continue;
            Str detail = cpp_lsp_symbol_detail(entry.name, entry.detail, entry.type_text);
            bool added;
            strmap_put(&seen, str_view(&detail), &added);
            str_free(&detail);
            if (added) array_push(out, (int)i);
        }
        strmap_free(&seen);
    }
    if (out->len == start) array_push(out, symbol);
}

static bool arity_fits(CppLspArity arity, int args) {
    return arity.minimum >= 0 && args >= arity.minimum && args <= arity.maximum;
}

int cpp_lsp_pick_overload(const int *ids, size_t count, int preferred, int args,
                          const void *context, CppLspReadArity read_arity) {
    if (args < 0) return preferred;
    if (preferred >= 0 && arity_fits(read_arity(context, preferred), args)) return preferred;
    for (size_t i = 0; i < count; i++) {
        if (ids[i] >= 0 && arity_fits(read_arity(context, ids[i]), args)) return ids[i];
    }
    return preferred;
}

int cpp_lsp_pick_signature_overload(const int *ids, size_t count, int preferred, int typed, int total,
                                    const void *context, CppLspReadArity read_arity) {
    if (count <= 1) return preferred;
    const int want = typed > total ? typed : total;
    int typed_match = -1;
    int shortest = -1;
    int shortest_max = 0;
    for (size_t i = 0; i < count; i++) {
        const int id = ids[i];
        if (id < 0) continue;
        const CppLspArity arity = read_arity(context, id);
        if (arity_fits(arity, want)) return id;
        if (typed_match < 0 && arity_fits(arity, typed)) typed_match = id;
        if (arity.minimum >= 0 && arity.maximum >= typed && (shortest < 0 || arity.maximum < shortest_max)) {
            shortest = id;
            shortest_max = arity.maximum;
        }
    }
    if (typed_match >= 0) return typed_match;
    return shortest >= 0 ? shortest : preferred;
}

void cpp_lsp_reference_result_free(CppLspRefResult *result) {
    str_free(&result->name);
    str_free(&result->blocked_reason);
    array_free(&result->ranges);
}

static int compare_reference(const void *left, const void *right, void *context) {
    (void)context;
    const CppLspRefRange *a = left, *b = right;
    if (a->line != b->line) return a->line < b->line ? -1 : 1;
    return (a->col_start > b->col_start) - (a->col_start < b->col_start);
}

void cpp_lsp_symbol_references(CppLspRefRanges *out, int symbol, size_t count,
                               const void *context, CppLspReadRefOccurrence read_occurrence) {
    for (size_t i = 0; i < count; i++) {
        const CppLspRefOccurrence entry = read_occurrence(context, i);
        if (entry.symbol != symbol) continue;
        const CppLspRefRange range = {
            entry.pos.line, entry.pos.col, entry.pos.col + entry.length, entry.is_write || entry.is_declaration,
        };
        array_push(out, range);
    }
    sort_stable(out->items, out->len, sizeof *out->items, compare_reference, NULL);
}

void cpp_lsp_macro_references(CppLspRefRanges *out, CppLspTokens tokens, StrView name, int declaration_line) {
    for (size_t i = 0; i < tokens.count; i++) {
        const CppLexToken token = tokens.at(tokens.context, i);
        if (token.kind != CPP_LEX_IDENT || !sv_eq(token.text, name)) continue;
        const CppLspRefRange range = {
            token.start.line, token.start.col, token.start.col + (int)name.len, token.start.line == declaration_line,
        };
        array_push(out, range);
    }
}

Str cpp_lsp_rename_block_reason(StrView word, bool external, StrView file_name, bool unresolved_member) {
    const bool keyword = !external && cpp_lex_keyword(word);
    if (!external && !keyword && !unresolved_member) return (Str){0};

    Str reason = str_from(SV_LIT("'"));
    str_append(&reason, word);
    if (external) {
        str_append_cstr(&reason, "' is declared in ");
        str_append(&reason, file_name);
        str_append_cstr(&reason, ", which this server will not edit");
    } else if (keyword) {
        str_append_cstr(&reason, "' is a keyword");
    } else {
        str_append_cstr(&reason, "' belongs to a class whose base classes this server could not read");
    }
    return reason;
}

Str cpp_lsp_describe_symbol(StrView name, StrView detail, StrView qualified, StrView doc,
                            bool external, StrView file_name, int line) {
    Str description = str_from(detail);
    if (qualified.len && !sv_eq(qualified, name) && sv_find(detail, qualified, 0) == SV_NPOS) {
        str_push(&description, '\n');
        str_append(&description, qualified);
    }
    if (external) {
        str_append_cstr(&description, "\nfrom ");
        str_append(&description, file_name);
    } else if (line >= 0) {
        str_appendf(&description, "\ndeclared on line %lld", (long long)line + 1);
    }
    if (doc.len) {
        str_append_cstr(&description, "\n\n");
        str_append(&description, doc);
    }
    return description;
}

void cpp_lsp_describe_overload_note(Str *description, size_t other_count) {
    const size_t blank = sv_find(str_view(description), SV_LIT("\n\n"), 0);
    Str note = {0};
    str_appendf(&note, "\n(+%zu overload%s, listed at the end)", other_count, other_count == 1 ? "" : "s");
    str_insert(description, blank == SV_NPOS ? description->len : blank, str_view(&note));
    str_free(&note);
    str_append_cstr(description, "\n\nOther overloads:");
}

static int template_callee(CppLspTokens tokens, int last) {
    int angle = 0;
    for (int i = last; i >= 0; i--) {
        const CppLexToken token = tokens.at(tokens.context, (size_t)i);
        if (token.kind != CPP_LEX_OP) continue;
        if (sv_eq_cstr(token.text, ">")) angle++;
        else if (sv_eq_cstr(token.text, ">>")) angle += 2;
        else if (sv_eq_cstr(token.text, "<")) angle--;
        else if (ONE_OF(token.text, ";", "{", "}")) return -1;
        if (!angle) return i - 1;
    }
    return -1;
}

CppLspCallSite cpp_lsp_call_site(CppLspTokens tokens, int line, int col) {
    const CppLspCallSite missing = {.callee = -1};
    int from = -1;
    for (size_t i = 0; i < tokens.count; i++) {
        const CppLexToken token = tokens.at(tokens.context, i);
        if (token.kind == CPP_LEX_END || cpp_lex_pos_less((CppPos){line, col}, token.end)) break;
        from = (int)i;
    }

    int depth = 0;
    int active = 0;
    for (int i = from; i >= 0; i--) {
        const CppLexToken token = tokens.at(tokens.context, (size_t)i);
        if (token.directive_line >= 0 || token.kind != CPP_LEX_OP) continue;
        if (ONE_OF(token.text, ")", "]", "}")) {
            depth++;
        } else if (ONE_OF(token.text, "[", "{")) {
            if (!depth) return missing;
            depth--;
        } else if (sv_eq_cstr(token.text, "(")) {
            if (depth) {
                depth--;
                continue;
            }
            if (!i) return missing;
            int callee = i - 1;
            const CppLexToken before = tokens.at(tokens.context, (size_t)callee);
            if (before.kind == CPP_LEX_OP && ONE_OF(before.text, ">", ">>")) {
                callee = template_callee(tokens, callee);
            }
            if (callee < 0 || tokens.at(tokens.context, (size_t)callee).kind != CPP_LEX_IDENT) return missing;
            return (CppLspCallSite){.callee = callee, .active_param = active};
        } else if (sv_eq_cstr(token.text, ";")) {
            return missing;
        } else if (!depth && sv_eq_cstr(token.text, ",")) {
            active++;
        }
    }
    return missing;
}

Str cpp_lsp_spell_qualified(CppLspTokens tokens, int last) {
    int first = last;
    while (first >= 2) {
        const CppLexToken sep = tokens.at(tokens.context, (size_t)(first - 1));
        const CppLexToken qual = tokens.at(tokens.context, (size_t)(first - 2));
        if (sep.kind != CPP_LEX_OP || !sv_eq_cstr(sep.text, "::") || qual.kind != CPP_LEX_IDENT) break;
        first -= 2;
    }
    Str spelled = {0};
    for (int i = first; i <= last; i++) str_append(&spelled, tokens.at(tokens.context, (size_t)i).text);
    return spelled;
}

static size_t identifier_start_before(StrView text, size_t end) {
    while (end && identifier_at(text, end - 1)) end--;
    return end;
}

CppLspHoverContext cpp_lsp_hover_context(StrView text, size_t start, size_t end) {
    if (start > end || end > text.len) return (CppLspHoverContext){0};
    size_t before = start;
    while (before && (text.ptr[before - 1] == ' ' || text.ptr[before - 1] == '\t')) before--;
    const bool dot = before >= 1 && text.ptr[before - 1] == '.' &&
                     !(before >= 2 && isdigit((unsigned char)text.ptr[before - 2]));
    const bool arrow = sv_ends_with(sv_sub(text, 0, before), SV_LIT("->"));

    size_t left = start;
    while (sv_ends_with(sv_sub(text, 0, left), SV_LIT("::"))) {
        const size_t ident = identifier_start_before(text, left - 2);
        if (ident == left - 2) break;
        left = ident;
    }
    return (CppLspHoverContext){
        .qualified = sv_sub(text, left, end - left),
        .member = dot || arrow,
        .namespace_qualifier = left == start && sv_starts_with(sv_tail(text, end), SV_LIT("::")),
    };
}

int cpp_lsp_macro_name_column(StrView line, StrView name) {
    const size_t column = sv_find(line, name, 0);
    return column == SV_NPOS ? 0 : (int)column;
}

int cpp_lsp_occurrence_length(StrView name, CppPos start, CppPos end) {
    if (start.line == end.line && end.col > start.col) return end.col - start.col;
    return (int)name.len;
}

Str cpp_lsp_macro_definition(StrView name, bool function_like, const StrView *params, size_t param_count,
                             CppLspTokens tokens, size_t body_limit) {
    Str text = str_from(SV_LIT("#define "));
    str_append(&text, name);
    if (function_like) {
        str_push(&text, '(');
        for (size_t i = 0; i < param_count; i++) {
            if (i) str_append_cstr(&text, ", ");
            str_append(&text, params[i]);
        }
        str_push(&text, ')');
    }
    const size_t header_length = text.len;
    for (size_t i = 0; i < tokens.count; i++) {
        const CppLexToken token = tokens.at(tokens.context, i);
        if (text.len == header_length) {
            if (!token.text.len) continue;
            str_push(&text, ' ');
        } else if (token.space_before) {
            str_push(&text, ' ');
        }
        str_append(&text, token.text);
        if (text.len - header_length - 1 > body_limit) {
            str_append_cstr(&text, " ...");
            break;
        }
    }
    return text;
}

Str cpp_lsp_describe_macro(StrView name, bool function_like, const StrView *params, size_t param_count,
                           CppLspTokens tokens, int line, StrView doc) {
    Str text = cpp_lsp_macro_definition(name, function_like, params, param_count, tokens, SIZE_MAX);
    str_appendf(&text, "\ndefined on line %lld", (long long)line + 1);
    if (doc.len) {
        str_append_cstr(&text, "\n\n");
        str_append(&text, doc);
    }
    return text;
}

CppCompletionRequest cpp_lsp_completion_request(StrView text, int col) {
    if (!text.len) return (CppCompletionRequest){0};
    size_t cursor = col < 0 ? 0 : (size_t)col;
    if (cursor > text.len) cursor = text.len;
    const size_t start = identifier_start_before(text, cursor);
    CppCompletionRequest result = {
        .prefix = sv_sub(text, start, cursor - start), .replace_start = (int)start, .replace_end = (int)cursor,
    };

    const size_t first = indent_size(text);
    if (first < text.len && text.ptr[first] == '#') {
        const size_t word_start = first + 1;
        size_t word_end = word_start;
        while (identifier_at(text, word_end)) word_end++;
        const StrView directive = sv_sub(text, word_start, word_end - word_start);
        if (ONE_OF(directive, "include", "include_next", "import")) {
            const size_t open = sv_find_any(text, "<\"", word_end);
            if (open < cursor) {
                result.context = CPP_COMPLETE_INCLUDE_PATH;
                result.angled_include = text.ptr[open] == '<';
                result.prefix = sv_sub(text, open + 1, cursor - open - 1);
                result.replace_start = (int)(open + 1);
                return result;
            }
        }
        if (cursor <= word_end) {
            result.context = CPP_COMPLETE_DIRECTIVE;
            result.prefix = sv_sub(text, word_start, cursor - word_start);
            result.replace_start = (int)word_start;
            return result;
        }
    }

    size_t before = start;
    while (before && (text.ptr[before - 1] == ' ' || text.ptr[before - 1] == '\t')) before--;
    const StrView leader = sv_sub(text, 0, before);
    if (sv_ends_with(leader, SV_LIT("::"))) {
        result.context = CPP_COMPLETE_QUALIFIED;
        const size_t end = before - 2;
        size_t begin = end;
        while (begin) {
            if (identifier_at(text, begin - 1)) begin--;
            else if (sv_ends_with(sv_sub(text, 0, begin), SV_LIT("::"))) begin -= 2;
            else break;
        }
        result.qualifier = sv_sub(text, begin, end - begin);
    } else {
        size_t operator_length = 0;
        if (sv_ends_with(leader, SV_LIT("->"))) operator_length = 2;
        else if (sv_ends_with(leader, SV_LIT(".")) && !sv_ends_with(leader, SV_LIT(".."))) operator_length = 1;
        if (operator_length) {
            result.context = CPP_COMPLETE_MEMBER;
            const size_t end = before - operator_length;
            const size_t begin = identifier_start_before(text, end);
            result.qualifier = sv_sub(text, begin, end - begin);
        }
    }
    return result;
}

void cpp_lsp_complete_headers(const char *root, StrView prefix, StrList *out) {
    StrList names = {0};
    if (fs_list_dir_native_order(root, &names, SIZE_MAX)) {
        const StrView dir = sv_from_cstr(root);
        for (size_t i = 0; i < names.len; i++) {
            const StrView name = str_view(&names.items[i]);
            if (name.len <= 2 || !sv_starts_with(name, prefix)) continue;
            // The former .hpp offset test also admitted three-byte names.
            if (name.len != 3 && !sv_ends_with(name, SV_LIT(".h")) &&
                !sv_ends_with(name, SV_LIT(".hh")) && !sv_ends_with(name, SV_LIT(".hpp"))) continue;
            Str path = path_join(dir, name);
            const bool regular = fs_is_file(str_cstr(&path));
            str_free(&path);
            if (regular) strlist_push(out, name);
        }
    }
    strlist_free(&names);
}
