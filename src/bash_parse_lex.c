#include "bash_parse_lex.h"

#include <string.h>

bool bash_lex_is_blank(char c) { return c == ' ' || c == '\t'; }
bool bash_lex_is_digit(char c) { return c >= '0' && c <= '9'; }

bool bash_lex_is_meta(char c) {
    return c == 0 || c == ' ' || c == '\t' || c == '\n' || c == ';' || c == '&' || c == '|' ||
           c == '(' || c == ')' || c == '<' || c == '>';
}

StrView bash_lex_token_text(StrView text, size_t start) {
    if (start >= text.len) return SV_LIT("");
    size_t end = start;
    while (end < text.len && !bash_lex_is_meta(text.ptr[end])) ++end;
    return sv_make(text.ptr + start, end - start);
}

bool bash_lex_is_name_start(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

bool bash_lex_is_name_char(char c) {
    return bash_lex_is_name_start(c) || bash_lex_is_digit(c);
}

size_t bash_lex_normalize(const char *text, size_t end, size_t pos) {
    while (pos < end && end - pos > 1 && text[pos] == '\\' && text[pos + 1] == '\n') pos += 2;
    return pos;
}

const char *bash_lex_operator(char c, char c1, char c2) {
    switch (c) {
        case ';':
            if (c1 == ';') return c2 == '&' ? ";;&" : ";;";
            if (c1 == '&') return ";&";
            return ";";
        case '&':
            if (c1 == '&') return "&&";
            if (c1 == '>') return c2 == '>' ? "&>>" : "&>";
            return "&";
        case '|':
            if (c1 == '|') return "||";
            if (c1 == '&') return "|&";
            return "|";
        case '(':
            return "(";
        case ')':
            return ")";
        case '<':
            if (c1 == '<') {
                if (c2 == '<') return "<<<";
                if (c2 == '-') return "<<-";
                return "<<";
            }
            if (c1 == '&') return "<&";
            if (c1 == '>') return "<>";
            if (c1 == '(') return "<(";
            return "<";
        case '>':
            if (c1 == '>') return ">>";
            if (c1 == '&') return ">&";
            if (c1 == '|') return ">|";
            if (c1 == '(') return ">(";
            return ">";
        case '\n':
            return "\n";
        default:
            return "";
    }
}

static bool in_table(StrView word, const char *const *words, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        if (sv_eq_cstr(word, words[i])) return true;
    }
    return false;
}

bool bash_lex_is_reserved(StrView word) {
    static const char *const words[] = {
        "if", "then", "else", "elif", "fi", "case", "esac", "for", "select", "while", "until",
        "do", "done", "in", "function", "time", "{", "}", "!", "[[", "]]", "coproc",
    };
    return in_table(word, words, sizeof words / sizeof *words);
}

bool bash_lex_is_name(StrView word) {
    if (!word.len || !bash_lex_is_name_start(word.ptr[0])) return false;
    for (size_t i = 1; i < word.len; ++i) {
        if (!bash_lex_is_name_char(word.ptr[i])) return false;
    }
    return true;
}

bool bash_lex_is_declaration(StrView word) {
    static const char *const words[] = {"declare", "typeset", "local", "export", "readonly"};
    return in_table(word, words, sizeof words / sizeof *words);
}

bool bash_lex_is_closer(StrView word) {
    static const char *const words[] = {"then", "else", "elif", "fi", "do", "done", "esac", "}", "]]"};
    return in_table(word, words, sizeof words / sizeof *words);
}

bool bash_lex_is_unary_test(StrView word) {
    static const char *const words[] = {
        "-a", "-b", "-c", "-d", "-e", "-f", "-g", "-h", "-k", "-p", "-r", "-s", "-t", "-u", "-w",
        "-x", "-G", "-L", "-N", "-O", "-S", "-z", "-n", "-o", "-v", "-R",
    };
    return in_table(word, words, sizeof words / sizeof *words);
}

bool bash_lex_is_binary_test(StrView word) {
    static const char *const words[] = {
        "==", "=", "!=", "=~", "<", ">", "-eq", "-ne", "-lt", "-le", "-gt", "-ge", "-nt", "-ot", "-ef",
    };
    return in_table(word, words, sizeof words / sizeof *words);
}

// A closing pair makes the opener arithmetic rather than two subshells.
bool bash_lex_looks_like_arith(StrView source, size_t end, size_t pos, size_t opener_len) {
    const char *text = source.ptr;
    pos = bash_lex_normalize(text, end, pos);
    for (size_t i = 0; i < opener_len; ++i) pos = bash_lex_normalize(text, end, pos + 1);
    size_t depth = 0;
    while (pos < end) {
        char c = text[pos];
        if (c == '\\') {
            pos = bash_lex_normalize(text, end, pos + 2);
            continue;
        }
        if (c == '\'' || c == '"') {
            // Match the outer text even when the current parser window ends earlier.
            const char *close = memchr(text + pos + 1, c, source.len - pos - 1);
            if (!close) return false;
            pos = bash_lex_normalize(text, end, (size_t)(close - text) + 1);
            continue;
        }
        if (c == '(') ++depth;
        if (c == ')') {
            if (!depth) {
                size_t next = bash_lex_normalize(text, end, pos + 1);
                return next < end && text[next] == ')';
            }
            --depth;
        }
        pos = bash_lex_normalize(text, end, pos + 1);
    }
    // Bash treats an unclosed opener as arithmetic and reports the missing closer.
    return true;
}

static char at(StrView text, size_t pos) {
    return pos < text.len ? text.ptr[pos] : '\0';
}

size_t bash_lex_plain_word_end(StrView text, size_t start, size_t *length) {
    size_t pos = start;
    size_t count = 0;
    while (pos < text.len) {
        char c = text.ptr[pos];
        if (bash_lex_is_meta(c) || c == '"' || c == '\'' || c == '\\' || c == '$' || c == '`') break;
        ++count;
        pos = bash_lex_normalize(text.ptr, text.len, pos + 1);
    }
    if (!bash_lex_is_meta(at(text, pos))) return SV_NPOS;
    *length = count;
    return pos;
}

void bash_lex_copy_plain_word(StrView text, size_t start, size_t length, char *out) {
    size_t pos = start;
    for (size_t i = 0; i < length; ++i) {
        out[i] = text.ptr[pos];
        pos = bash_lex_normalize(text.ptr, text.len, pos + 1);
    }
}

bool bash_lex_assignment_ahead(StrView text, size_t start) {
    size_t pos = start;
    if (!bash_lex_is_name_start(at(text, pos))) return false;
    do {
        pos = bash_lex_normalize(text.ptr, text.len, pos + 1);
    } while (bash_lex_is_name_char(at(text, pos)));
    if (at(text, pos) == '[') {
        size_t depth = 0;
        while (pos < text.len) {
            char c = text.ptr[pos];
            if (c == '\\') {
                pos = bash_lex_normalize(text.ptr, text.len, pos + 2);
                continue;
            }
            if (c == '\'' || c == '"') {
                size_t quote = sv_find_char(text, c, pos + 1);
                if (quote == SV_NPOS) return false;
                pos = bash_lex_normalize(text.ptr, text.len, quote + 1);
                continue;
            }
            if (c == '\n') return false;
            if (c == '[') ++depth;
            if (c == ']' && --depth == 0) break;
            pos = bash_lex_normalize(text.ptr, text.len, pos + 1);
        }
        if (at(text, pos) != ']') return false;
        pos = bash_lex_normalize(text.ptr, text.len, pos + 1);
    }
    if (at(text, pos) == '+') pos = bash_lex_normalize(text.ptr, text.len, pos + 1);
    return at(text, pos) == '=';
}

bool bash_lex_array_assignment_ahead(StrView source, size_t end, size_t start) {
    StrView text = sv_make(source.ptr, end);
    size_t pos = start;
    while (pos < end && text.ptr[pos] != '=') {
        char c = text.ptr[pos];
        if (c == '\'' || c == '"') {
            pos = sv_find_char(source, c, pos + 1);
            if (pos == SV_NPOS) return false;
        }
        pos = bash_lex_normalize(text.ptr, end, pos + 1);
    }
    return at(text, pos) == '=' && at(text, bash_lex_normalize(text.ptr, end, pos + 1)) == '(';
}

size_t bash_lex_backquote_end(StrView text, size_t start) {
    for (size_t pos = start; pos < text.len; ++pos) {
        if (text.ptr[pos] == '`') return pos;
        if (text.ptr[pos] == '\\') ++pos;
    }
    return SV_NPOS;
}

static size_t next_pos(StrView text, size_t pos) {
    return bash_lex_normalize(text.ptr, text.len, pos + 1);
}

static bool is_angle(char c) { return c == '<' || c == '>'; }

bool bash_lex_redirect_ahead(StrView text, size_t start) {
    char c = at(text, start);
    if (is_angle(c)) return at(text, next_pos(text, start)) != '(';
    if (c == '&') return at(text, next_pos(text, start)) == '>';

    size_t pos = start;
    if (bash_lex_is_digit(c)) {
        do {
            pos = next_pos(text, pos);
        } while (bash_lex_is_digit(at(text, pos)));
        return is_angle(at(text, pos)) && at(text, next_pos(text, pos)) != '(';
    }
    if (c == '{') {
        pos = next_pos(text, pos);
        if (!bash_lex_is_name_start(at(text, pos))) return false;
        do {
            pos = next_pos(text, pos);
        } while (bash_lex_is_name_char(at(text, pos)));
        return at(text, pos) == '}' && is_angle(at(text, next_pos(text, pos)));
    }
    return false;
}

BashRedirectPrefix bash_lex_redirect_prefix(StrView text, size_t start, Str *fd) {
    size_t pos = start;
    if (bash_lex_is_digit(at(text, pos))) {
        do {
            str_push(fd, at(text, pos));
            pos = next_pos(text, pos);
        } while (bash_lex_is_digit(at(text, pos)));
    } else if (at(text, pos) == '{') {
        while (pos < text.len && at(text, pos) != '}') {
            str_push(fd, at(text, pos));
            pos = next_pos(text, pos);
        }
        if (pos < text.len) {
            str_push(fd, '}');
            pos = next_pos(text, pos);
        }
    }
    const size_t fd_end = pos;
    const size_t second = next_pos(text, pos);
    const char first = at(text, pos);
    const char next = at(text, second);
    const char *op = bash_lex_operator(first, next, at(text, next_pos(text, second)));
    // A named descriptor can precede an angle and a process substitution.
    if (is_angle(first) && next == '(') op = first == '<' ? "<" : ">";
    for (size_t i = 0; op[i]; ++i) pos = next_pos(text, pos);
    while (bash_lex_is_blank(at(text, pos))) pos = next_pos(text, pos);
    return (BashRedirectPrefix){fd_end, pos, op};
}

static bool paired_word_stop(char c, char open, char close, int *depth) {
    if (c == open) ++*depth;
    if (c == close) return (*depth)-- == 0;
    return false;
}

static bool word_stop(StrView text, size_t pos, BashWordScan *scan, bool at_word_start) {
    char c = text.ptr[pos];
    switch (scan->mode) {
        case BASH_WORD_NORMAL:
            return bash_lex_is_meta(c) && !(is_angle(c) && at_word_start && at(text, next_pos(text, pos)) == '(');
        case BASH_WORD_DOUBLE_QUOTED:
            return c == '"';
        case BASH_WORD_HEREDOC:
            return false;
        case BASH_WORD_PARAMETER:
            // The first unquoted closing brace ends the parameter word.
            return c == '}' || (scan->extra_stop && c == scan->extra_stop);
        case BASH_WORD_REGEX:
            return paired_word_stop(c, '(', ')', &scan->depth) ||
                   ((bash_lex_is_blank(c) || c == '\n') && scan->depth <= 0);
        case BASH_WORD_EXTGLOB:
            return paired_word_stop(c, '(', ')', &scan->depth);
        case BASH_WORD_SUBSCRIPT:
            return paired_word_stop(c, '[', ']', &scan->depth);
    }
    return false;
}

BashWordAction bash_lex_word_action(StrView text, size_t *pos, BashWordScan *scan, bool at_word_start) {
    const size_t start = *pos;
    if (start >= text.len || word_stop(text, start, scan, at_word_start)) return BASH_WORD_STOP;

    char c = text.ptr[start];
    const bool restricted_quotes = scan->mode == BASH_WORD_DOUBLE_QUOTED || scan->mode == BASH_WORD_HEREDOC;
    if (c == '\\') {
        char next = at(text, start + 1);
        bool escaped = next && (!restricted_quotes || strchr("$`\"\\\n", next));
        *pos = bash_lex_normalize(text.ptr, text.len, start + (escaped ? 2 : 1));
        return BASH_WORD_LITERAL;
    }

    // Single quotes still pair inside a double-quoted parameter expansion.
    if (c == '\'' && !restricted_quotes) return BASH_WORD_SINGLE_QUOTE;
    if (c == '"' && !restricted_quotes) return BASH_WORD_DOUBLE_QUOTE;

    if (c == '$') {
        char next = at(text, next_pos(text, start));
        bool quoted_word = (next == '\'' || next == '"') &&
                           ((!scan->in_double_quotes && !restricted_quotes) || scan->mode == BASH_WORD_PARAMETER);
        if (quoted_word || next == '(' || next == '{' || next == '[' || bash_lex_is_name_char(next) ||
            (next && strchr("@*#?-$!", next))) return BASH_WORD_DOLLAR;
    }
    if (c == '`') return BASH_WORD_BACKQUOTE;
    if (is_angle(c) && scan->mode == BASH_WORD_NORMAL && at(text, next_pos(text, start)) == '(')
        return BASH_WORD_PROCESS;
    if ((scan->mode == BASH_WORD_NORMAL || scan->mode == BASH_WORD_PARAMETER || scan->mode == BASH_WORD_EXTGLOB ||
         scan->mode == BASH_WORD_REGEX) && strchr("?*+@!", c) && at(text, next_pos(text, start)) == '(')
        return BASH_WORD_GLOB;

    *pos = next_pos(text, start);
    return BASH_WORD_LITERAL;
}

static bool is_parameter_special(char c) { return c && strchr("@*#?-$!0", c); }

BashParameterName bash_lex_parameter_name(StrView text, size_t start, bool braced) {
    BashParameterName result = {0};
    size_t pos = start;
    char c = at(text, pos);
    if (braced && (c == '#' || c == '!')) {
        size_t next = next_pos(text, pos);
        char after = at(text, next);
        if (bash_lex_is_name_char(after) || is_parameter_special(after)) {
            result.length_prefix = c == '#';
            result.indirect = c == '!';
            pos = next;
            c = after;
        }
    }
    result.start = pos;
    if (bash_lex_is_name_start(c)) {
        do {
            pos = next_pos(text, pos);
            ++result.length;
        } while (bash_lex_is_name_char(at(text, pos)));
    } else if (braced && bash_lex_is_digit(c)) {
        do {
            pos = next_pos(text, pos);
            ++result.length;
        } while (bash_lex_is_digit(at(text, pos)));
    } else if ((braced && is_parameter_special(c)) || (!braced && pos < text.len)) {
        pos = next_pos(text, pos);
        result.length = 1;
    }
    result.end = pos;
    return result;
}

const char *bash_lex_parameter_operator(StrView text, size_t start) {
    static const char *const ops[] = {
        ":-", ":=", ":+", ":?", "##", "%%", "//", "/#", "/%", "^^", ",,", "~~",
        ":", "-", "=", "+", "?", "#", "%", "/", "^", ",", "~", "@",
    };
    for (size_t i = 0; i < sizeof ops / sizeof *ops; ++i) {
        const char *op = ops[i];
        size_t pos = start;
        while (*op && *op == at(text, pos)) {
            ++op;
            pos = next_pos(text, pos);
        }
        if (!*op) return ops[i];
    }
    return "";
}
