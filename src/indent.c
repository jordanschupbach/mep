#include "indent.h"

#include <string.h>

#include "base/array.h"

static bool is_python(StrView filetype) { return sv_eq(filetype, SV_LIT("py")) || sv_eq(filetype, SV_LIT("pyi")); }

// Whether `line` is blank: empty, or nothing but spaces/tabs.
static bool is_blank(StrView line) {
    for (size_t i = 0; i < line.len; i++)
        if (line.ptr[i] != ' ' && line.ptr[i] != '\t') return false;
    return true;
}

// `width` columns of indent appended to `out`, as tabs (plus a remainder of
// spaces) when the surrounding file indents with tabs, and as spaces otherwise.
static void append_indent(Str *out, int width, bool use_tabs) {
    if (width <= 0) return;
    if (!use_tabs) {
        for (int i = 0; i < width; i++) str_push(out, ' ');
        return;
    }
    for (int i = 0; i < width / INDENT_SHIFT_WIDTH; i++) str_push(out, '\t');
    for (int i = 0; i < width % INDENT_SHIFT_WIDTH; i++) str_push(out, ' ');
}

// One indent level shallower than `ws`: drop a trailing 4-space shift, else a
// trailing tab, else fall to column 0. Never returns something longer than the
// input, so it can only ever dedent. (A prefix of `ws`.)
static StrView dedent_one(StrView ws) {
    if (sv_ends_with(ws, SV_LIT(INDENT_SHIFT))) return sv_sub(ws, 0, ws.len - INDENT_SHIFT_WIDTH);
    if (ws.len > 0 && ws.ptr[ws.len - 1] == '\t') return sv_sub(ws, 0, ws.len - 1);
    return sv_make(ws.ptr, 0);
}

// One indent level deeper than `ws`, in whatever the file indents with, so a
// tab-indented file does not gain a four-space level. The mirror of dedent_one.
// `like` is a second sample of the file's indentation (the line being
// re-indented), consulted when `ws` is empty and so has nothing to say -- which
// is exactly the common case here, a `match` at column 0.
static Str indent_one(StrView ws, StrView like) {
    const StrView hint = ws.len == 0 ? like : ws;
    Str out = str_from(ws);
    if (hint.len > 0 && sv_find_char(hint, ' ', 0) == SV_NPOS) str_push(&out, '\t');
    else str_append(&out, SV_LIT(INDENT_SHIFT));
    return out;
}

// The last significant character of `line` -- ignoring trailing whitespace and
// a trailing `#` comment -- or '\0' if there is none. Tracks single/double
// quoted strings (with backslash escapes) so a '#' or ':' inside a string is
// not mistaken for a comment start or a block opener. Triple-quoted strings
// spanning lines are not tracked (a single line can't tell it is inside one);
// the worst case is a one-level indent guess the caller can fix.
static char last_code_char(StrView line) {
    char last = '\0';
    char quote = '\0';
    for (size_t i = 0; i < line.len; i++) {
        const char c = line.ptr[i];
        if (quote != '\0') {
            if (c == '\\') {
                i++;  // skip the escaped char
                continue;
            }
            if (c == quote) quote = '\0';
            last = c;
            continue;
        }
        if (c == '#') break;  // start of comment -- rest of the line is not code
        if (c == '\'' || c == '"') {
            quote = c;
            last = c;
            continue;
        }
        if (c != ' ' && c != '\t') last = c;
    }
    return last;
}

// The leading run of identifier letters of the trimmed line -- its first "word".
// Only ASCII letters, which is all the keywords we test against need.
static StrView first_word(StrView line) {
    size_t i = 0;
    while (i < line.len && (line.ptr[i] == ' ' || line.ptr[i] == '\t')) i++;
    const size_t start = i;
    while (i < line.len && ((line.ptr[i] >= 'a' && line.ptr[i] <= 'z') || (line.ptr[i] >= 'A' && line.ptr[i] <= 'Z'))) i++;
    // A real word boundary: the char after the letters must not continue an
    // identifier, so `returns`/`elsewhere` don't read as `return`/`else`.
    if (i < line.len && (line.ptr[i] == '_' || (line.ptr[i] >= '0' && line.ptr[i] <= '9'))) return sv_make(line.ptr, 0);
    return sv_sub(line, start, i - start);
}

static bool word_in(StrView w, const char *const *words, size_t n) {
    for (size_t i = 0; i < n; i++)
        if (sv_eq_cstr(w, words[i])) return true;
    return false;
}

static bool is_flow_keyword(StrView w) {
    static const char *const k[] = {"return", "pass", "break", "continue", "raise"};
    return word_in(w, k, sizeof k / sizeof k[0]);
}

static bool is_dedent_clause(StrView w) {
    static const char *const k[] = {"else", "elif", "except", "finally", "case"};
    return word_in(w, k, sizeof k / sizeof k[0]);
}

// Whether a statement starting with `opener` can own a `clause` -- Python's own
// pairing rules, including the ones easy to forget: `for`/`while` take an
// `else`, so does `try` (after its last `except`), and a `finally` can follow
// that `else` in turn.
static bool opens_clause(StrView clause, StrView opener) {
    if (sv_eq_cstr(clause, "else")) {
        static const char *const k[] = {"if", "elif", "for", "while", "try", "except"};
        return word_in(opener, k, sizeof k / sizeof k[0]);
    }
    if (sv_eq_cstr(clause, "elif")) return sv_eq_cstr(opener, "if") || sv_eq_cstr(opener, "elif");
    if (sv_eq_cstr(clause, "except")) return sv_eq_cstr(opener, "try") || sv_eq_cstr(opener, "except");
    if (sv_eq_cstr(clause, "finally"))
        return sv_eq_cstr(opener, "try") || sv_eq_cstr(opener, "except") || sv_eq_cstr(opener, "else");
    // A `case` belongs to the `case` above it (same column) or, when it is the
    // first one, to the `match` itself (one column further in) -- see the
    // indent_one branch in indent_reindent_dedent_keyword.
    if (sv_eq_cstr(clause, "case")) return sv_eq_cstr(opener, "case") || sv_eq_cstr(opener, "match");
    return false;
}

Str indent_newline(StrView line_before_cursor, StrView filetype) {
    const StrView indent = indent_leading_whitespace(line_before_cursor);
    Str out = str_from(indent);
    if (!is_python(filetype)) return out;
    if (last_code_char(line_before_cursor) == ':') {
        str_append(&out, SV_LIT(INDENT_SHIFT));
    } else if (is_flow_keyword(first_word(line_before_cursor))) {
        str_set(&out, dedent_one(indent));
    }
    return out;
}

bool indent_reindent_dedent_keyword(const StrView *lines, size_t nlines, int row, StrView filetype, Str *out) {
    if (!is_python(filetype)) return false;
    if (row < 0 || row >= (int)nlines) return false;
    const StrView current_line = lines[row];
    const StrView clause = first_word(current_line);
    if (!is_dedent_clause(clause)) return false;
    const StrView indent = indent_leading_whitespace(current_line);
    if (indent.len == 0) return false;  // already at column 0, nothing to do
    const int cur = indent_width(indent);
    // The statement this clause closes: the nearest line above that opens a
    // block it can attach to, at this clause's own column or further out.
    for (int j = row - 1; j >= 0; j--) {
        const StrView above = lines[j];
        if (is_blank(above)) continue;
        const StrView ws = indent_leading_whitespace(above);
        if (above.ptr[ws.len] == '#') continue;  // a comment decides nothing
        // Deeper than the clause: that is the body being closed, not an opener
        // for it -- an `if` nested inside the block cannot own this `else`.
        if (indent_width(ws) > cur) continue;
        const StrView opener = first_word(above);
        if (!opens_clause(clause, opener)) continue;
        // Every clause takes its opener's own column -- except the first `case`
        // of a match statement, which sits one level *inside* its `match` (a
        // later `case` aligns with the `case` above it, which the same rule
        // gives for free).
        Str target = (sv_eq_cstr(clause, "case") && sv_eq_cstr(opener, "match")) ? indent_one(ws, indent) : str_from(ws);
        const bool unchanged = sv_eq(str_view(&target), indent);             // already where it belongs
        const bool deeper = indent_width(str_view(&target)) > cur;           // only ever dedents
        if (unchanged || deeper) {
            str_free(&target);
            return false;
        }
        str_free(out);
        *out = target;
        return true;
    }
    // `case` is a soft keyword, so a line starting with the word `case` and
    // containing a ':' is only a clause if a match statement is actually open
    // above it -- `case = {1: 2}` anywhere else is an ordinary assignment, and
    // the fallback below would dedent it for no reason.
    if (sv_eq_cstr(clause, "case")) return false;
    // Nothing above owns it (a clause being typed into an unfinished buffer):
    // one level out, which is where it would most often have belonged anyway.
    const StrView dedented = dedent_one(indent);
    if (sv_eq(dedented, indent)) return false;
    str_set(out, dedented);
    return true;
}

StrView indent_leading_whitespace(StrView line) {
    size_t n = 0;
    while (n < line.len && (line.ptr[n] == ' ' || line.ptr[n] == '\t')) n++;
    return sv_sub(line, 0, n);
}

int indent_width(StrView whitespace) {
    int w = 0;
    for (size_t i = 0; i < whitespace.len; i++)
        w = (whitespace.ptr[i] == '\t') ? (w / INDENT_SHIFT_WIDTH + 1) * INDENT_SHIFT_WIDTH : w + 1;
    return w;
}

Str indent_reindent_pasted_text(StrView text, StrView target_indent, bool indent_first_line) {
    if (sv_find_char(text, '\n', 0) == SV_NPOS) return str_from(text);  // one line: no shape to keep
    const bool trailing_newline = text.ptr[text.len - 1] == '\n';
    // The lines of `text`, split on '\n', with the empty segment a trailing
    // newline leaves dropped (that newline is re-appended at the end).
    StrView *lines = NULL;
    size_t nlines = 0, cap = 0;
    StrView rest = text, line;
    while (sv_split_next(&rest, '\n', &line)) {
        lines = (StrView *)array_grow_(lines, &cap, nlines + 1, sizeof *lines);
        lines[nlines++] = line;
    }
    if (nlines > 0 && lines[nlines - 1].len == 0) nlines--;
    if (nlines == 0) {
        free(lines);
        return str_from(text);
    }
    // The baseline the whole block is measured against: the first non-blank
    // line's indent. A block of nothing but blank lines has no indentation to
    // re-align, so it goes in as it came.
    int base = -1;
    for (size_t i = 0; i < nlines; i++) {
        if (!is_blank(lines[i])) {
            base = indent_width(indent_leading_whitespace(lines[i]));
            break;
        }
    }
    if (base < 0) {
        free(lines);
        return str_from(text);
    }
    // Match the surrounding file's indent character rather than mixing: tabs
    // only if that is all the target indent is made of.
    const bool use_tabs = target_indent.len > 0 && sv_find_char(target_indent, ' ', 0) == SV_NPOS;
    Str out = STR_INIT;
    str_reserve(&out, text.len + nlines * target_indent.len);
    for (size_t i = 0; i < nlines; i++) {
        if (i > 0) str_push(&out, '\n');
        const StrView l = lines[i];
        const bool last = i + 1 == nlines;
        // A blank line goes in empty -- no point trailing the target indent
        // across it. The one exception is a trailing partial line (the copied
        // text ended mid-line, in whitespace): that whitespace is where the
        // cursor lands and typing continues, so it keeps its indent.
        if (is_blank(l) && !(last && !trailing_newline && l.len > 0)) continue;
        const StrView ws = indent_leading_whitespace(l);
        const int rel = indent_width(ws) - base;
        // The first line of a charwise/Insert-mode paste is spliced onto text
        // that is already on the line, which is what puts it at the target
        // indent -- so it is stripped but not re-prefixed.
        if (i > 0 || indent_first_line) str_append(&out, target_indent);
        append_indent(&out, rel > 0 ? rel : 0, use_tabs);
        str_append(&out, sv_tail(l, ws.len));
    }
    if (trailing_newline) str_push(&out, '\n');
    free(lines);
    return out;
}

int indent_paste_splice_col(StrView line, int col) {
    if (col < 0) return 0;
    const int indent = (int)indent_leading_whitespace(line).len;
    return col < indent ? indent : col;
}

int indent_backspace_width(StrView line, int col) {
    if (col <= 0 || col > (int)line.len) return 0;
    // Only inside the leading whitespace: a space between words is not indent.
    for (int i = 0; i < col; i++)
        if (line.ptr[i] != ' ' && line.ptr[i] != '\t') return 0;
    if (line.ptr[col - 1] != ' ') return 0;  // a literal tab is one press already
    const int vcol = indent_width(sv_sub(line, 0, (size_t)col));
    const int stop = ((vcol - 1) / INDENT_SHIFT_WIDTH) * INDENT_SHIFT_WIDTH;  // previous tab stop, strictly left
    int n = 0;
    while (col - n > 0 && line.ptr[col - n - 1] == ' ' && vcol - n > stop) n++;
    return n;
}

int indent_delete_width(StrView line, int col) {
    if (col < 0 || col >= (int)line.len) return 0;
    if (line.ptr[col] != ' ') return 0;
    for (int i = 0; i < col; i++)
        if (line.ptr[i] != ' ' && line.ptr[i] != '\t') return 0;
    const int vcol = indent_width(sv_sub(line, 0, (size_t)col));
    const int stop = (vcol / INDENT_SHIFT_WIDTH + 1) * INDENT_SHIFT_WIDTH;  // next tab stop, strictly right
    int n = 0;
    while (col + n < (int)line.len && line.ptr[col + n] == ' ' && vcol + n < stop) n++;
    return n;
}
