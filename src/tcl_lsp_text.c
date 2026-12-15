#include "tcl_lsp_text.h"

#include "base/map.h"
#include "tcl_format.h"
#include "tcl_parse_scan.h"
#include "lsp_uri.h"

#include <ctype.h>

void tcl_lsp_text_pos(const int *starts, size_t count, int offset, int *line, int *col) {
    size_t lo = 0, hi = count;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (starts[mid] <= offset) lo = mid + 1;
        else hi = mid;
    }
    const size_t index = lo ? lo - 1 : 0;
    *line = (int)index;
    *col = offset - (count ? starts[index] : 0);
}

int tcl_lsp_text_offset(const int *starts, size_t count, int size, int line, int col) {
    if (line < 0) return 0;
    const size_t index = (size_t)line;
    if (index >= count) return size;
    const int start = starts[index];
    const int end = index + 1 < count ? starts[index + 1] - 1 : size;
    if (col <= 0) return start;
    return col > end - start ? end : start + col;
}

void tcl_lsp_text_range(const int *starts, size_t count, int start, int end, TclLspTextRange *range) {
    tcl_lsp_text_pos(starts, count, start, &range->line, &range->col);
    tcl_lsp_text_pos(starts, count, end, &range->end_line, &range->end_col);
}

int tcl_lsp_text_scope(const TclLspRegion *regions, size_t count, int offset) {
    int best = 0, best_len = 1 << 30;
    for (size_t i = 0; i < count; ++i) {
        const TclLspRegion r = regions[i];
        if (offset >= r.start && offset <= r.end && r.end - r.start < best_len) {
            best = r.scope;
            best_len = r.end - r.start;
        }
    }
    return best;
}

static bool comment_line(StrView line) {
    size_t i = 0;
    while (i < line.len && (line.ptr[i] == ' ' || line.ptr[i] == '\t')) ++i;
    return i < line.len && line.ptr[i] == '#';
}

void tcl_lsp_text_folds(const int *starts, size_t starts_count, const TclLspSpan *spans,
                        size_t span_count, const StrView *lines, size_t line_count,
                        TclLspFoldRows *out) {
    IntMap seen;
    intmap_init(&seen, sizeof(char));
    for (size_t i = 0; i < span_count; ++i) {
        const TclLspSpan span = spans[i];
        const int last = span.end > span.start ? span.end - 1 : span.start;
        TclLspTextRange range;
        tcl_lsp_text_range(starts, starts_count, span.start, last, &range);
        const int end = range.end_line - 1;
        if (end <= range.line) continue;
        const uint64_t key = ((uint64_t)(uint32_t)range.line << 32) | (uint32_t)end;
        bool added;
        intmap_put(&seen, key, &added);
        if (added) array_push(out, ((TclLspFoldRow){range.line, end, false}));
    }
    intmap_free(&seen);

    int start = -1;
    for (size_t i = 0; i <= line_count; ++i) {
        if (i < line_count && comment_line(lines[i])) {
            if (start < 0) start = (int)i;
        } else if (start >= 0) {
            const int end = (int)i - 1;
            if (end > start) array_push(out, ((TclLspFoldRow){start, end, true}));
            start = -1;
        }
    }
}

typedef ARRAY(StrView) Lines;

static void split_lines(StrView text, Lines *lines) {
    size_t start = 0;
    for (size_t i = 0; i < text.len; ++i) {
        if (text.ptr[i] == '\n') {
            array_push(lines, sv_make(text.ptr + start, i - start));
            start = i + 1;
        }
    }
    array_push(lines, sv_sub(text, start, text.len - start));
}

bool tcl_lsp_text_format(const StrView *lines, size_t count, int width,
                         TclLspTextRange *range, Str *replacement, Str *error) {
    Str text = {0};
    for (size_t i = 0; i < count; ++i) {
        if (i) str_push(&text, '\n');
        str_append(&text, lines[i]);
    }
    TclFormatOptions options = TCL_FORMAT_OPTIONS_INIT;
    if (width > 0) options.width = width;
    TclFormatResult formatted = tcl_format_source(str_view(&text), &options);
    bool changed = false;
    if (!formatted.ok) {
        str_clear(error);
        if (formatted.error_line > 0) str_appendf(error, "line %d: ", formatted.error_line);
        str_append(error, str_view(&formatted.error));
    } else if (!sv_eq(str_view(&text), str_view(&formatted.text))) {
        Lines output = ARRAY_INIT;
        split_lines(str_view(&formatted.text), &output);
        size_t pre = 0, suf = 0;
        while (pre < count && pre < output.len && sv_eq(lines[pre], output.items[pre])) ++pre;
        while (suf < count - pre && suf < output.len - pre &&
               sv_eq(lines[count - 1 - suf], output.items[output.len - 1 - suf])) ++suf;
        const size_t end = count - suf;
        const bool trailing_line = end < count;
        *range = (TclLspTextRange){(int)pre, 0, trailing_line ? (int)end : (int)count - 1,
                                  trailing_line || !count ? 0 : (int)lines[count - 1].len};
        for (size_t i = pre; i < output.len - suf; ++i) {
            if (i > pre && !trailing_line) str_push(replacement, '\n');
            str_append(replacement, output.items[i]);
            if (trailing_line) str_push(replacement, '\n');
        }
        array_free(&output);
        changed = true;
    }
    tcl_format_result_free(&formatted);
    str_free(&text);
    return changed;
}

size_t tcl_lsp_name_tail(StrView name) {
    for (size_t i = name.len; i >= 2; --i)
        if (name.ptr[i - 2] == ':' && name.ptr[i - 1] == ':') return i;
    return 0;
}

StrView tcl_lsp_builtin_name(StrView written) {
    if (!sv_starts_with(written, SV_LIT("::"))) return written;
    const StrView rest = sv_sub(written, 2, written.len - 2);
    if (tcl_lsp_name_tail(rest) == 0 || sv_starts_with(rest, SV_LIT("oo::"))) return rest;
    return (StrView){0};
}

bool tcl_lsp_plain_name(StrView name) {
    for (size_t i = 0; i < name.len; ++i)
        if (!tcl_parse_is_bareword(name.ptr[i])) return false;
    return name.len != 0;
}

bool tcl_lsp_command_position(StrView line, int start) {
    int i = start - 1;
    while (i >= 0 && (line.ptr[i] == ' ' || line.ptr[i] == '\t')) --i;
    if (i < 0) return true;
    const char c = line.ptr[i];
    return c == '[' || c == '{' || c == ';';
}

StrView tcl_lsp_simple_var(StrView word) {
    if (word.len < 2 || word.ptr[0] != '$') return (StrView){0};
    if (word.len >= 3 && word.ptr[1] == '{' && word.ptr[word.len - 1] == '}')
        return sv_sub(word, 2, word.len - 3);
    for (size_t i = 1; i < word.len; ++i) {
        const unsigned char ch = (unsigned char)word.ptr[i];
        if (!isalnum(ch) && ch != '_' && ch != ':') return (StrView){0};
    }
    return sv_sub(word, 1, word.len - 1);
}

static StrView constructor_word(StrView value, size_t *cursor) {
    size_t i = *cursor;
    const size_t end = value.len - 1;
    while (i < end && isspace((unsigned char)value.ptr[i])) ++i;
    const size_t start = i;
    while (i < end && !isspace((unsigned char)value.ptr[i])) ++i;
    *cursor = i;
    return sv_sub(value, start, i - start);
}

StrView tcl_lsp_constructor_class(StrView value) {
    if (value.len < 3 || value.ptr[0] != '[' || value.ptr[value.len - 1] != ']')
        return (StrView){0};
    size_t cursor = 1;
    const StrView name = constructor_word(value, &cursor);
    const StrView method = constructor_word(value, &cursor);
    if ((!sv_eq_cstr(method, "new") && !sv_eq_cstr(method, "create")) ||
        sv_find_any(name, "$[\"{", 0) != SV_NPOS)
        return (StrView){0};
    return name;
}

void tcl_lsp_usage_params(StrView usage, int skip, StrList *out) {
    if (skip < 0) return;
    size_t start = 0;
    int depth = 0;
    for (size_t i = 0; i <= usage.len; ++i) {
        const char c = i < usage.len ? usage.ptr[i] : '\0';
        if (c == '?') {
            if (i == start || usage.ptr[i - 1] == ' ') ++depth;
            else if (depth > 0) --depth;
        }
        if (i == usage.len || (c == ' ' && depth == 0)) {
            if (i > start) {
                if (skip) --skip;
                else strlist_push(out, sv_sub(usage, start, i - start));
            }
            start = i + 1;
        }
    }
}

void tcl_lsp_name_candidates(StrView name, StrView ns, bool allow_empty_ns, StrList *out) {
    if (sv_starts_with(name, SV_LIT("::"))) {
        strlist_push(out, name);
        return;
    }
    Str candidate = {0};
    if ((ns.len || allow_empty_ns) && !sv_eq_cstr(ns, "::")) {
        str_append(&candidate, ns);
        str_append_cstr(&candidate, "::");
        str_append(&candidate, name);
        strlist_push(out, str_view(&candidate));
        str_clear(&candidate);
    }
    str_append_cstr(&candidate, "::");
    str_append(&candidate, name);
    strlist_push(out, str_view(&candidate));
    str_free(&candidate);
}

bool tcl_lsp_ends_with_tail(StrView qname, StrView name) {
    if (sv_starts_with(name, SV_LIT("::"))) name = sv_sub(name, 2, name.len - 2);
    if (qname.len <= name.len || qname.len - name.len <= 2) return false;
    const size_t pos = qname.len - name.len - 2;
    return qname.ptr[pos] == ':' && qname.ptr[pos + 1] == ':' && sv_ends_with(qname, name);
}

bool tcl_lsp_accepts_arity(unsigned mask, bool more, int count) {
    if (!mask) return true;
    if (count > 30) return more;
    return count >= 0 && ((mask >> (unsigned)count) & 1u) != 0;
}

bool tcl_lsp_new_subcommand(StrView name) {
    static const char *const names[] = {
        "file home", "file tildeexpand", "string insert", "dict getwithdefault", "dict getdef", "info cmdtype",
        "info constant", "info consts", "chan isbinary", "array default", "array for", "namespace which",
        "info object creationid", "info class definitionnamespace", "string is dict", "encoding profiles",
        "zlib",
    };
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i)
        if (sv_eq_cstr(name, names[i])) return true;
    return false;
}

void tcl_lsp_uri_path(StrView uri, Str *out) {
    Str path = lsp_uri_to_path(uri);
#ifdef _WIN32
    if (sv_starts_with(uri, SV_LIT("file://")) && path.len > 2 && path.ptr[0] == '/' && path.ptr[2] == ':')
        str_erase(&path, 0, 1);
#endif
    str_free(out);
    *out = path;
}

static bool name_byte(char c) {
    return tcl_parse_is_bareword(c) || c == ':';
}

void tcl_lsp_completion_cursor(StrView line, int col, TclLspCompletionCursor *out) {
    if (col < 0) col = 0;
    if ((size_t)col > line.len) col = (int)line.len;
    int start = col;
    while (start > 0 && name_byte(line.ptr[start - 1])) --start;
    int dollar = start - 1;
    if (dollar >= 0 && line.ptr[dollar] == '{') --dollar;
    *out = (TclLspCompletionCursor){
        .prefix = sv_sub(line, (size_t)start, (size_t)(col - start)),
        .start = start,
        .end = col,
        .variable = dollar >= 0 && line.ptr[dollar] == '$',
        .command = tcl_lsp_command_position(line, start),
    };
    int end = start - 1;
    while (end >= 0 && (line.ptr[end] == ' ' || line.ptr[end] == '\t')) --end;
    int begin = end;
    while (begin >= 0 && name_byte(line.ptr[begin])) --begin;
    if (end > begin && end < start - 1 && tcl_lsp_command_position(line, begin + 1))
        out->ensemble = tcl_lsp_builtin_name(sv_sub(line, (size_t)(begin + 1), (size_t)(end - begin)));
}

bool tcl_lsp_completion_accept(StrMap *seen, StrView prefix, StrView label) {
    if (label.len == prefix.len || !sv_starts_with(label, prefix)) return false;
    bool added;
    strmap_put(seen, label, &added);
    return added;
}

void tcl_lsp_completion_words(const StrView *lines, size_t count, size_t line,
                              const TclLspCompletionCursor *cursor, StrMap *seen, TclLspWordViews *out) {
    for (size_t row = 0; row < count; ++row) {
        const StrView text = lines[row];
        size_t i = 0;
        while (i < text.len) {
            if (!name_byte(text.ptr[i]) || isdigit((unsigned char)text.ptr[i])) {
                ++i;
                continue;
            }
            const size_t start = i;
            while (i < text.len && name_byte(text.ptr[i])) ++i;
            if (row == line && start == (size_t)cursor->start) continue;
            const StrView word = sv_sub(text, start, i - start);
            if (tcl_lsp_completion_accept(seen, cursor->prefix, word)) array_push(out, word);
        }
    }
}

int tcl_lsp_signature_argument(const TclLspSpan *words, size_t count, int offset) {
    if (!count) return 0;
    int arg = 0;
    for (size_t i = 0; i < count; ++i)
        if (offset > words[i].end) arg = (int)i;
    return arg;
}
