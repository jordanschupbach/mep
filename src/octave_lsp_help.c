#include "octave_lsp_help.h"

#include "base/array.h"

#include <ctype.h>
#include <string.h>

typedef ARRAY(StrView) HelpLines;

static StrView trim_left(StrView line) {
    size_t index = 0;
    while (index < line.len && (line.ptr[index] == ' ' || line.ptr[index] == '\t')) ++index;
    return index ? sv_tail(line, index) : line;
}

static StrView trim_right(StrView line) {
    while (line.len && (line.ptr[line.len - 1] == ' ' || line.ptr[line.len - 1] == '\t' ||
                        line.ptr[line.len - 1] == '\r')) --line.len;
    return line;
}

static bool is_blank(StrView line) { return !trim_left(line).len; }

static bool is_comment(StrView line) {
    line = trim_left(line);
    return line.len && (line.ptr[0] == '%' || line.ptr[0] == '#');
}

static bool is_block_open(StrView line) {
    line = trim_right(trim_left(line));
    return sv_eq_cstr(line, "%{") || sv_eq_cstr(line, "#{");
}

static bool is_block_close(StrView line) {
    line = trim_right(trim_left(line));
    return sv_eq_cstr(line, "%}") || sv_eq_cstr(line, "#}");
}

// Drop the leading run of comment markers and one space.
static StrView comment_text(StrView line) {
    line = trim_left(line);
    size_t start = 0;
    while (start < line.len && (line.ptr[start] == '%' || line.ptr[start] == '#')) ++start;
    if (start < line.len && line.ptr[start] == ' ') ++start;
    return trim_right(sv_tail(line, start));
}

static void block_forward(HelpLines *block, const StrView *lines, size_t count, size_t start) {
    block->len = 0;
    if (start >= count) return;
    if (is_block_open(lines[start])) {
        for (size_t i = start + 1; i < count && !is_block_close(lines[i]); ++i) array_push(block, lines[i]);
    } else {
        for (size_t i = start; i < count && is_comment(lines[i]) && !is_block_open(lines[i]); ++i) {
            array_push(block, comment_text(lines[i]));
        }
    }
}

static size_t block_backward(HelpLines *block, const StrView *lines, size_t end) {
    block->len = 0;
    size_t start = end;
    if (is_block_close(lines[end])) {
        while (start && !is_block_open(lines[start])) --start;
        if (!is_block_open(lines[start])) return start;
        for (size_t i = start + 1; i < end; ++i) array_push(block, lines[i]);
    } else {
        while (start && is_comment(lines[start - 1]) && !is_block_close(lines[start - 1])) --start;
        for (size_t i = start; i <= end; ++i) array_push(block, comment_text(lines[i]));
    }
    return start;
}

static bool is_copyright(const HelpLines *block) {
    for (size_t i = 0; i < block->len; ++i) {
        const StrView line = trim_left(block->items[i]);
        if (!line.len) continue;
        return sv_starts_with(line, SV_LIT("Copyright")) || sv_starts_with(line, SV_LIT("Author:")) ||
               sv_starts_with(line, SV_LIT("SPDX"));
    }
    return false;
}

static bool is_texinfo(StrView line) {
    return sv_find(line, SV_LIT("-*- texinfo -*-"), 0) != SV_NPOS;
}

// The contents of a brace argument, retaining escapes for inline rendering.
static StrView brace_argument(StrView text, size_t open, size_t *end) {
    size_t depth = 1;
    const size_t first = open + 1;
    for (size_t i = first; i < text.len; ++i) {
        const char c = text.ptr[i];
        if (c == '@' && i + 1 < text.len && strchr("{}@", text.ptr[i + 1])) {
            ++i;
        } else if (c == '{') {
            ++depth;
        } else if (c == '}' && --depth == 0) {
            *end = i + 1;
            return sv_sub(text, first, i - first);
        }
    }
    *end = text.len;
    return sv_tail(text, first);
}

static void texinfo_inline(Str *out, StrView text) {
    for (size_t i = 0; i < text.len; ++i) {
        if (text.ptr[i] != '@') {
            str_push(out, text.ptr[i]);
            continue;
        }
        if (i + 1 < text.len && strchr("{}@", text.ptr[i + 1])) {
            str_push(out, text.ptr[++i]);
            continue;
        }
        size_t j = i + 1;
        while (j < text.len && isalpha((unsigned char)text.ptr[j])) ++j;
        const StrView cmd = sv_sub(text, i + 1, j - i - 1);
        if (j == text.len || text.ptr[j] != '{') {
            i = j - 1;  // Drop unknown bare commands.
            continue;
        }
        size_t end;
        const StrView arg = brace_argument(text, j, &end);
        i = end - 1;
        if (sv_eq_cstr(cmd, "dots")) {
            str_append(out, SV_LIT("..."));
        } else if (sv_eq_cstr(cmd, "result")) {
            str_append(out, SV_LIT("=>"));
        } else if (sv_eq_cstr(cmd, "print")) {
            str_append(out, SV_LIT("-|"));
        } else if (sv_eq_cstr(cmd, "error")) {
            str_append(out, SV_LIT("error:"));
        } else if (sv_eq_cstr(cmd, "seealso")) {
            str_append(out, SV_LIT("See also: "));
            texinfo_inline(out, arg);
            str_push(out, '.');
        } else if (sv_eq_cstr(cmd, "code") || sv_eq_cstr(cmd, "samp") || sv_eq_cstr(cmd, "command") ||
                   sv_eq_cstr(cmd, "env") || sv_eq_cstr(cmd, "file")) {
            str_push(out, '\'');
            texinfo_inline(out, arg);
            str_push(out, '\'');
        } else {
            const size_t start = out->len;
            texinfo_inline(out, arg);
            if (sv_eq_cstr(cmd, "var")) {
                for (size_t k = start; k < out->len; ++k) out->ptr[k] = (char)toupper((unsigned char)out->ptr[k]);
            }
        }
    }
}

static void texinfo_definition(Str *out, StrView line) {
    size_t end;
    StrView rest = trim_left(sv_tail(line, sv_find_char(line, ' ', 0)));
    if (rest.len && rest.ptr[0] == '{') {
        brace_argument(rest, 0, &end);  // Skip the category.
        rest = trim_left(sv_tail(rest, end));
    }
    str_append(out, SV_LIT(" -- "));
    if (rest.len && rest.ptr[0] == '{') {
        const size_t start = out->len;
        texinfo_inline(out, brace_argument(rest, 0, &end));
        if (out->len != start) str_push(out, ' ');
        rest = trim_left(sv_tail(rest, end));
    }
    texinfo_inline(out, rest);
}

static void texinfo_block(Str *out, const StrView *lines, size_t count) {
    bool in_example = false;
    size_t last_nonblank = out->len;
    for (size_t i = 0; i < count; ++i) {
        const StrView line = lines[i];
        if (is_texinfo(line)) continue;
        const StrView text = trim_left(line);
        const size_t start = out->len;
        if (sv_starts_with(text, SV_LIT("@deftypefn"))) {
            texinfo_definition(out, text);
        } else if (sv_starts_with(text, SV_LIT("@end"))) {
            if (sv_find(text, SV_LIT("example"), 0) != SV_NPOS) in_example = false;
            continue;
        } else if (sv_starts_with(text, SV_LIT("@example")) || sv_starts_with(text, SV_LIT("@display"))) {
            in_example = true;
            continue;
        } else if (sv_starts_with(text, SV_LIT("@item"))) {
            str_append(out, SV_LIT("     * "));
            texinfo_inline(out, trim_left(sv_tail(text, 5)));
        } else {
            if (text.len && text.ptr[0] == '@' && sv_find_char(text, '{', 0) == SV_NPOS) continue;
            str_append(out, in_example ? SV_LIT("          ") : SV_LIT("     "));
            texinfo_inline(out, line);
        }
        const bool nonblank = !is_blank(sv_tail(str_view(out), start));
        str_push(out, '\n');
        if (nonblank) last_nonblank = out->len;
    }
    if (out->len > last_nonblank) {
        out->len = last_nonblank;
        out->ptr[last_nonblank] = '\0';
    }
}

static void join_help(Str *out, const HelpLines *block) {
    size_t first = 0, last = block->len;
    while (first < last && is_blank(block->items[first])) ++first;
    while (first < last && is_blank(block->items[last - 1])) --last;
    if (first < last && is_texinfo(block->items[first])) {
        texinfo_block(out, block->items + first, last - first);
    } else {
        for (size_t i = first; i < last; ++i) {
            str_append(out, block->items[i]);
            str_push(out, '\n');
        }
    }
}

static void function_help(const StrView *lines, size_t count, size_t function_line, bool first_in_file,
                          HelpLines *block, Str *out) {
    // Look above the function first, skipping blank lines and copyright blocks.
    size_t i = function_line;
    while (i) {
        while (i && is_blank(lines[i - 1])) --i;
        if (!i || !is_comment(lines[i - 1])) break;
        i = block_backward(block, lines, i - 1);
        if (!is_copyright(block)) {
            join_help(out, block);
            if (out->len) return;
        }
    }
    if (first_in_file) {
        for (size_t k = 0; k < function_line; ++k) {
            if (is_blank(lines[k])) continue;
            if (!is_comment(lines[k])) break;
            block_forward(block, lines, count, k);
            if (!is_copyright(block)) {
                join_help(out, block);
                if (out->len) return;
            }
            if (is_block_open(lines[k])) {
                while (k < function_line && !is_block_close(lines[k])) ++k;
            } else {
                while (k + 1 < function_line && is_comment(lines[k + 1])) ++k;
            }
        }
    }
    // Look below the possibly continued signature.
    size_t k = function_line;
    while (k + 1 < count && sv_find(lines[k], SV_LIT("..."), 0) != SV_NPOS && !is_comment(lines[k])) ++k;
    ++k;
    while (k < count && is_blank(lines[k])) ++k;
    if (k < count && is_comment(lines[k])) {
        block_forward(block, lines, count, k);
        if (!is_copyright(block)) join_help(out, block);
    }
}

void octave_lsp_function_help(const StrView *lines, size_t count, int function_line, bool first_in_file, Str *out) {
    str_clear(out);
    if (function_line < 0 || (size_t)function_line >= count) return;
    HelpLines block = {0};
    function_help(lines, count, (size_t)function_line, first_in_file, &block, out);
    array_free(&block);
}

void octave_lsp_script_help(const StrView *lines, size_t count, Str *out) {
    str_clear(out);
    HelpLines block = {0};
    size_t k = 0;
    while (k < count && is_blank(lines[k])) ++k;
    while (k < count && is_comment(lines[k])) {
        block_forward(&block, lines, count, k);
        if (!is_copyright(&block)) {
            join_help(out, &block);
            break;
        }
        while (k < count && is_comment(lines[k])) ++k;
        while (k < count && is_blank(lines[k])) ++k;
    }
    array_free(&block);
}
