#include "fortran_format_text.h"
#include "fortran_format.h"
#include "base/array.h"
#include "base/mem.h"

#include <stdlib.h>
#include <string.h>

bool fortran_format_space(uint32_t c) {
    switch (c) {
    case 9: case 10: case 11: case 12: case 13: case 0x1c: case 0x1d: case 0x1e: case 0x1f:
    case 0x20: case 0x85: case 0xa0: case 0x1680: case 0x2028: case 0x2029: case 0x202f:
    case 0x205f: case 0x3000:
        return true;
    default:
        return c >= 0x2000 && c <= 0x200a;
    }
}

bool fortran_format_word(uint32_t c) {
    if (c < 0x80) return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
    if (fortran_format_space(c)) return false;
    if (c < 0xC0)
        return c == 0xAA || c == 0xB2 || c == 0xB3 || c == 0xB5 || c == 0xB9 || c == 0xBA || c == 0xBC ||
               c == 0xBD || c == 0xBE;
    if (c == 0xD7 || c == 0xF7) return false;
    if (c >= 0x2000 && c <= 0x206F) return false;  // general punctuation
    if (c >= 0x20A0 && c <= 0x20FF) return false;  // currency, combining marks for symbols
    if (c >= 0x2190 && c <= 0x2BFF) return false;  // arrows, maths, box drawing, shapes
    if (c >= 0x3000 && c <= 0x303F) return false;
    if (c >= 0xFF00 && c <= 0xFF0F) return false;
    if (c == 0xFEFF || (c >= 0xFFF0 && c <= 0xFFFF)) return false;  // byte-order mark, specials
    if (c >= 0xE000 && c <= 0xF8FF) return false;
    if (c >= 0x1F000) return false;
    return true;
}

typedef struct FormatInputScan {
    size_t length, continuations;
    int line;
    uint32_t last_non_space;
    FortranFormatInputStatus status;
} FormatInputScan;

static void finish_line(FormatInputScan *scan) {
    if (scan->status.error) return;
    if (scan->length > (1u << 20)) {
        scan->status = (FortranFormatInputStatus){"line too long to format", scan->line};
        return;
    }
    scan->continuations = scan->last_non_space == '&' ? scan->continuations + 1 : 0;
    if (scan->continuations > 20000) {
        scan->status = (FortranFormatInputStatus){"statement too long to format", scan->line};
        return;
    }
    ++scan->line;
    scan->length = 0;
    scan->last_non_space = 0;
}

FortranFormatInputStatus fortran_format_prepare(StrView input, bool fixed,
    void (*codepoint)(void *context, uint32_t value), void *context) {
    if (fixed) return (FortranFormatInputStatus){"fixed-form Fortran is not formatted (fprettify handles free form only)", 0};
    if (input.len > (64u << 20)) return (FortranFormatInputStatus){"file too large to format", 0};

    FormatInputScan scan = {.line = 1};
    for (size_t i = 0; i < input.len;) {
        uint32_t value;
        const size_t width = utf8_decode(input.ptr + i, input.len - i, &value);
        if (width == 1 && value == UTF8_REPLACEMENT) return (FortranFormatInputStatus){"not valid UTF-8", 0};
        i += width;
        if (value == '\r') {
            if (i < input.len && input.ptr[i] == '\n') ++i;
            value = '\n';
        }
        if (value == '\n') {
            finish_line(&scan);
        } else if (!scan.status.error) {
            ++scan.length;
            if (!fortran_format_space(value)) scan.last_non_space = value;
        }
        // Still validate the rest of the input after a line limit error.
        if (!scan.status.error) codepoint(context, value);
    }
    finish_line(&scan);
    return scan.status;
}

Str fortran_format_encode(size_t count, uint32_t (*codepoint)(const void *, size_t), const void *context) {
    Str out = STR_INIT;
    str_reserve(&out, count);
    for (size_t i = 0; i < count; ++i) str_push_codepoint(&out, codepoint(context, i));
    return out;
}

static uint32_t char_at(FortranFormatChars text, long offset) {
    uint32_t codepoint = 0;
    if (offset >= 0 && offset < text.length) {
        const unsigned char *bytes = text.data;
        memcpy(&codepoint, bytes + (size_t)offset * sizeof(codepoint), sizeof(codepoint));
    }
    return codepoint;
}

bool fortran_format_not_code(FortranFormatChars text, long offset, bool fypp) {
    if (offset >= text.length) return false;
    const uint32_t ch = char_at(text, offset);
    if (ch == '!') return true;
    if (offset + 1 >= text.length) return false;
    const uint32_t next = char_at(text, offset + 1);
    if (ch == '#') return next != '{' && next != '}' && (fypp || (next != '!' && next != ':'));
    return fypp && (ch == '$' || ch == '@') && next == ':';
}

bool fortran_format_fypp_line(FortranFormatChars text, long offset) {
    if (offset + 1 >= text.length) return false;
    const uint32_t ch = char_at(text, offset), next = char_at(text, offset + 1);
    return (ch == '#' && (next == '!' || next == ':')) || ((ch == '$' || ch == '@') && next == ':');
}

bool fortran_format_fypp_open(FortranFormatChars text, long offset) {
    const uint32_t ch = char_at(text, offset);
    return (ch == '#' || ch == '$' || ch == '@') && char_at(text, offset + 1) == '{';
}

static bool fypp_close(FortranFormatChars text, long offset) {
    const uint32_t next = char_at(text, offset + 1);
    return char_at(text, offset) == '}' && (next == '#' || next == '$' || next == '@');
}

bool fortran_format_scan_next(FortranFormatScan *scan, long *position, uint32_t *codepoint) {
    size_t discard = 0;
    while (scan->offset < scan->text.length) {
        const long pos = scan->offset++;
        const uint32_t ch = char_at(scan->text, pos);
        if (!scan->quote && !scan->in_fypp) {
            if (!scan->comment) {
                if (fortran_format_fypp_open(scan->text, pos)) scan->in_fypp = true;
                else if (fortran_format_not_code(scan->text, pos, scan->fypp)) scan->comment = true;
                else if (ch == '"' || ch == '\'') scan->quote = ch;
            }
        } else if (scan->in_fypp) {
            if (fypp_close(scan->text, pos)) {
                scan->in_fypp = false;
                if (scan->skip_strings) {
                    // Keep the layout walk's skip of the next yielded character.
                    ++discard;
                    continue;
                }
            }
        } else if (ch == scan->quote) {
            scan->quote = 0;
            if (scan->skip_strings) continue;
        }
        if (scan->stop_at_comment && scan->comment) return false;
        if (scan->skip_strings && (scan->quote || scan->in_fypp)) continue;
        if (discard) {
            --discard;
            continue;
        }
        *position = pos;
        *codepoint = ch;
        return true;
    }
    return false;
}

static long skip_space(FortranFormatChars text, long i) {
    while (i < text.length && fortran_format_space(char_at(text, i))) ++i;
    return i;
}

static long skip_word(FortranFormatChars text, long i) {
    while (i < text.length && fortran_format_word(char_at(text, i))) ++i;
    return i;
}

static long back_space(FortranFormatChars text, long i) {
    while (i > 0 && fortran_format_space(char_at(text, i - 1))) --i;
    return i;
}

static long statement_end(FortranFormatChars text) {
    const long end = back_space(text, text.length);
    return char_at(text, end - 1) == ';' ? back_space(text, end - 1) : end;
}

static bool keyword_at(FortranFormatChars text, long start, const char *word) {
    for (long i = 0; word[i]; ++i) {
        if (start + i >= text.length) return false;
        uint32_t ch = char_at(text, start + i);
        if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
        if (ch != (unsigned char)word[i]) return false;
    }
    return true;
}

static bool paren_end(FortranFormatChars text, long opening, long end) {
    return end - 1 > opening && char_at(text, end - 1) == ')';
}

static bool paren_then(FortranFormatChars text, long opening, long end) {
    return end >= 4 && keyword_at(text, end - 4, "then") &&
           paren_end(text, opening, back_space(text, end - 4));
}

static bool labeled_shape(FortranFormatChars text, FortranFormatShape shape, long start, long end) {
    switch (shape) {
        case FORTRAN_SHAPE_IF_THEN: {
            if (!keyword_at(text, start, "if")) return false;
            const long opening = skip_space(text, start + 2);
            return char_at(text, opening) == '(' && paren_then(text, opening, end);
        }
        case FORTRAN_SHAPE_DO: {
            if (!keyword_at(text, start, "do")) return false;
            const long tail = start + 2;
            return tail >= end || (fortran_format_space(char_at(text, tail)) &&
                                    fortran_format_word(char_at(text, skip_space(text, tail))));
        }
        case FORTRAN_SHAPE_BLOCK:
            return keyword_at(text, start, "block") && start + 5 >= end;
        default:
            return false;
    }
}

static bool case_tail(FortranFormatChars text, long start, long end) {
    const long tail = skip_space(text, start);
    return (char_at(text, tail) == '(' && paren_end(text, tail, end)) ||
           (keyword_at(text, tail, "default") && tail + 7 >= end);
}

bool fortran_format_statement_shape(FortranFormatChars text, FortranFormatShape shape) {
    const long start = skip_space(text, 0), end = statement_end(text);
    switch (shape) {
        case FORTRAN_SHAPE_IF_THEN:
        case FORTRAN_SHAPE_DO:
        case FORTRAN_SHAPE_BLOCK: {
            if (labeled_shape(text, shape, start, end)) return true;
            if (!fortran_format_word(char_at(text, start))) return false;
            const long colon = skip_space(text, skip_word(text, start));
            return char_at(text, colon) == ':' && labeled_shape(text, shape, skip_space(text, colon + 1), end);
        }
        case FORTRAN_SHAPE_ELSE: {
            if (!keyword_at(text, start, "else")) return false;
            if (start + 4 >= end) return true;
            const long nested = skip_space(text, start + 4);
            if (!keyword_at(text, nested, "if")) return false;
            const long opening = skip_space(text, nested + 2);
            return char_at(text, opening) == '(' && paren_then(text, opening, end);
        }
        case FORTRAN_SHAPE_SELECT: {
            if (!keyword_at(text, start, "select")) return false;
            const long kind = skip_space(text, start + 6);
            if (!keyword_at(text, kind, "case") && !keyword_at(text, kind, "rank") &&
                !keyword_at(text, kind, "type")) return false;
            const long opening = skip_space(text, kind + 4);
            return char_at(text, opening) == '(' && paren_end(text, opening, end);
        }
        case FORTRAN_SHAPE_ASSOCIATE: {
            if (!keyword_at(text, start, "associate")) return false;
            const long opening = skip_space(text, start + 9);
            return char_at(text, opening) == '(' && paren_end(text, opening, end);
        }
        case FORTRAN_SHAPE_CASE: {
            if ((keyword_at(text, start, "case") || keyword_at(text, start, "rank")) &&
                case_tail(text, start + 4, end)) return true;
            const bool type = keyword_at(text, start, "type");
            const bool class = keyword_at(text, start, "class");
            if (!type && !class) return false;
            const long boundary = start + (type ? 4 : 5);
            if (!fortran_format_space(char_at(text, boundary))) return false;
            const long tail = skip_space(text, boundary);
            if (keyword_at(text, tail, "is") && case_tail(text, tail + 2, end)) return true;
            return class && keyword_at(text, tail, "default") && tail + 7 >= end;
        }
    }
    return false;
}

bool fortran_format_end_shape(FortranFormatChars text, const char *keyword, bool accepts_name) {
    const long end = statement_end(text);
    const long start = skip_space(text, 0);
    if (!keyword_at(text, start, "end")) return false;
    const long kind = skip_space(text, start + 3);
    if (!keyword_at(text, kind, keyword)) return false;
    const long after = kind + (long)strlen(keyword);
    if (after >= end) return true;
    if (!accepts_name || !fortran_format_space(char_at(text, after))) return false;
    const long name = skip_space(text, after);
    return fortran_format_word(char_at(text, name)) && skip_word(text, name) >= end;
}

static bool result_tail(FortranFormatChars text, long from, long end) {
    const long result = skip_space(text, from);
    if (!keyword_at(text, result, "result")) return false;
    const long open = skip_space(text, result + 6);
    if (char_at(text, open) != '(' || !fortran_format_word(char_at(text, open + 1))) return false;
    const long close = skip_word(text, open + 1);
    return char_at(text, close) == ')' && close + 1 >= end;
}

static bool procedure_tail(FortranFormatChars text, long from, long end, bool function) {
    if (!fortran_format_space(char_at(text, from))) return false;
    const long name = skip_space(text, from);
    if (!fortran_format_word(char_at(text, name))) return false;
    const long tail = skip_space(text, skip_word(text, name));
    if (tail >= end || (function && result_tail(text, tail, end))) return true;
    if (char_at(text, tail) != '(') return false;
    if (paren_end(text, tail, end)) return true;
    if (!function || char_at(text, end - 1) != ')') return false;
    long result_name = end - 1;
    while (result_name > 0 && fortran_format_word(char_at(text, result_name - 1))) --result_name;
    if (result_name == end - 1 || char_at(text, result_name - 1) != '(') return false;
    const long result_word_end = back_space(text, result_name - 1);
    if (result_word_end < 6 || !keyword_at(text, result_word_end - 6, "result")) return false;
    return paren_end(text, tail, back_space(text, result_word_end - 6));
}

static bool interface_tail(FortranFormatChars text, long from, long end) {
    if (from >= end) return true;
    if (!fortran_format_space(char_at(text, from))) return false;
    const long name = skip_space(text, from);
    if (fortran_format_word(char_at(text, name)) && skip_word(text, name) >= end) return true;
    static const char *const generic[] = {"operator", "assignment"};
    for (size_t i = 0; i < sizeof(generic) / sizeof(generic[0]); ++i) {
        if (!keyword_at(text, name, generic[i])) continue;
        const long open = skip_space(text, name + (long)strlen(generic[i]));
        if (char_at(text, open) == '(' && paren_end(text, open, end)) return true;
    }
    return false;
}

static bool procedure_header(FortranFormatChars text, FortranFormatDeclaration form, long end) {
    const char *word = form == FORTRAN_DECL_SUBROUTINE ? "subroutine" :
                       form == FORTRAN_DECL_FUNCTION ? "function" : "interface";
    const long len = (long)strlen(word);
    for (long i = 0; i + len <= text.length; ++i) {
        const uint32_t ch = char_at(text, i);
        if (ch == '\'' || ch == '"') return false;
        if (i && char_at(text, i - 1) != ' ') continue;
        if (!keyword_at(text, i, word)) continue;
        if (form == FORTRAN_DECL_INTERFACE ? interface_tail(text, i + len, end) :
            procedure_tail(text, i + len, end, form == FORTRAN_DECL_FUNCTION)) return true;
    }
    return false;
}

static bool type_separator(FortranFormatChars text, long first, long last) {
    if (first >= last) return false;
    const long colon = skip_space(text, first);
    if (colon >= last) return true;
    return colon + 2 <= last && char_at(text, colon) == ':' && char_at(text, colon + 1) == ':' &&
           skip_space(text, colon + 2) >= last;
}

static long bind_c_end(FortranFormatChars text, long i) {
    if (!keyword_at(text, i, "bind")) return -1;
    const long open = skip_space(text, i + 4);
    if (char_at(text, open) != '(' || !keyword_at(text, skip_space(text, open + 1), "c")) return -1;
    const long close = skip_space(text, skip_space(text, open + 1) + 1);
    return char_at(text, close) == ')' ? close + 1 : -1;
}

static long beginning_of_name(FortranFormatChars text, long end) {
    while (end > 0 && fortran_format_word(char_at(text, end - 1))) --end;
    return end;
}

static bool type_header(FortranFormatChars text, long start, long end) {
    if (!keyword_at(text, start, "type")) return false;
    const long name = beginning_of_name(text, end);
    if (name == end || name < start + 4) return false;
    bool *seen = xcalloc((size_t)name + 1, sizeof(*seen));
    ARRAY(long) todo = {0};
    array_push(&todo, start + 4);
    bool matched = false;
    while (todo.len) {
        const long pos = todo.items[--todo.len];
        if (pos > name || seen[pos]) continue;
        seen[pos] = true;
        const long comma = skip_space(text, pos);
        if (type_separator(text, pos, name) ||
            (char_at(text, comma) == ',' && type_separator(text, comma + 1, name))) {
            matched = true;
            break;
        }
        if (char_at(text, comma) != ',') continue;
        const long attr = skip_space(text, comma + 1);
        const long binding = bind_c_end(text, attr);
        if (binding >= 0) array_push(&todo, binding);
        if (keyword_at(text, attr, "extends")) {
            const long open = skip_space(text, attr + 7);
            if (char_at(text, open) == '(') {
                for (long i = open + 1; i < name && char_at(text, i) != '\n'; ++i) {
                    if (char_at(text, i) == ')') array_push(&todo, i + 1);
                }
            }
        }
        static const char *const attrs[] = {"abstract", "public", "private"};
        for (size_t i = 0; i < sizeof(attrs) / sizeof(attrs[0]); ++i) {
            if (keyword_at(text, attr, attrs[i])) array_push(&todo, attr + (long)strlen(attrs[i]));
        }
    }
    array_free(&todo);
    free(seen);
    return matched;
}

bool fortran_format_declaration_shape(FortranFormatChars text, FortranFormatDeclaration form) {
    const long start = skip_space(text, 0), end = statement_end(text);
    switch (form) {
        case FORTRAN_DECL_SUBROUTINE:
        case FORTRAN_DECL_FUNCTION:
        case FORTRAN_DECL_INTERFACE:
            return procedure_header(text, form, end);
        case FORTRAN_DECL_END_INTERFACE: {
            if (!keyword_at(text, start, "end")) return false;
            const long word = skip_space(text, start + 3);
            return keyword_at(text, word, "interface") && interface_tail(text, word + 9, end);
        }
        case FORTRAN_DECL_MODULE:
        case FORTRAN_DECL_PROGRAM: {
            const char *word = form == FORTRAN_DECL_MODULE ? "module" : "program";
            if (!keyword_at(text, start, word)) return false;
            const long after = start + (long)strlen(word);
            if (!fortran_format_space(char_at(text, after))) return false;
            const long name = skip_space(text, after);
            return fortran_format_word(char_at(text, name)) && skip_word(text, name) >= end;
        }
        case FORTRAN_DECL_SUBMODULE: {
            if (!keyword_at(text, start, "submodule")) return false;
            const long open = skip_space(text, start + 9);
            if (char_at(text, open) != '(' || !fortran_format_word(char_at(text, open + 1))) return false;
            const long close = skip_word(text, open + 1);
            if (char_at(text, close) != ')' || !fortran_format_space(char_at(text, close + 1))) return false;
            const long name = skip_space(text, close + 1);
            return fortran_format_word(char_at(text, name)) && skip_word(text, name) >= end;
        }
        case FORTRAN_DECL_TYPE:
            return type_header(text, start, end);
        case FORTRAN_DECL_ENUM: {
            if (!keyword_at(text, start, "enum")) return false;
            const long name = beginning_of_name(text, end), after = start + 4;
            if (after >= end || (name < end && type_separator(text, after, name))) return true;
            const long comma = skip_space(text, after);
            if (char_at(text, comma) != ',') return false;
            const long binding = bind_c_end(text, skip_space(text, comma + 1));
            return binding >= 0 && (binding >= end || (name < end && type_separator(text, binding, name)));
        }
        case FORTRAN_DECL_CONTAINS:
            return keyword_at(text, start, "contains") && start + 8 >= end;
        case FORTRAN_DECL_END:
            return keyword_at(text, start, "end") && start + 3 >= end;
    }
    return false;
}

static bool mask_header(FortranFormatChars text, long start, long end, const char *keyword) {
    if (!keyword_at(text, start, keyword)) return false;
    const long open = skip_space(text, start + (long)strlen(keyword));
    return char_at(text, open) == '(' && paren_end(text, open, end);
}

static bool mask_scope(FortranFormatChars text, const char *keyword) {
    const long first = skip_space(text, 0), end = statement_end(text);
    if (!mask_header(text, first, end, keyword)) {
        const long label = skip_space(text, skip_word(text, first));
        if (!fortran_format_word(char_at(text, first)) || char_at(text, label) != ':' ||
            !mask_header(text, skip_space(text, label + 1), end, keyword)) return false;
    }
    int depth = 0;
    FortranFormatScan scan = {.text = text, .stop_at_comment = true, .skip_strings = true, .fypp = true};
    long pos;
    uint32_t ch;
    while (fortran_format_scan_next(&scan, &pos, &ch)) {
        if (ch == '(' && char_at(text, pos + 1) != '/') ++depth;
        if (ch == ')') {
            if (depth == 1) return skip_space(text, pos + 1) == text.length;
            --depth;
        }
    }
    return false;
}

static bool else_where(FortranFormatChars text) {
    const long end = statement_end(text), first = skip_space(text, 0);
    if (!keyword_at(text, first, "else")) return false;
    const long where = skip_space(text, first + 4);
    if (!keyword_at(text, where, "where")) return false;
    const long tail = where + 5;
    if (tail >= end) return true;
    const long name = skip_space(text, tail);
    if (name < end && skip_word(text, name) == end) return true;
    if (char_at(text, tail) != '(') return false;
    if (paren_end(text, tail, end)) return true;
    long name_start = end;
    while (name_start > 0 && fortran_format_word(char_at(text, name_start - 1))) --name_start;
    return name_start < end && paren_end(text, tail, back_space(text, name_start));
}

static bool fypp_directive(FortranFormatChars text, const char *word, bool blank) {
    const long first = skip_space(text, 0);
    return char_at(text, first) == '#' && char_at(text, first + 1) == ':' && keyword_at(text, first + 2, word) &&
           (!blank || fortran_format_space(char_at(text, first + 2 + (long)strlen(word))));
}

#define SHAPE_TEST(name, shape) \
    static bool name(FortranFormatChars text) { return fortran_format_statement_shape(text, shape); }
#define DECL_TEST(name, shape) \
    static bool name(FortranFormatChars text) { return fortran_format_declaration_shape(text, shape); }
#define END_TEST(name, keyword, named) \
    static bool name(FortranFormatChars text) { return fortran_format_end_shape(text, keyword, named); }
#define FYPP_TEST(name, keyword, blank) \
    static bool name(FortranFormatChars text) { return fypp_directive(text, keyword, blank); }

SHAPE_TEST(scope_if, FORTRAN_SHAPE_IF_THEN)
SHAPE_TEST(scope_else, FORTRAN_SHAPE_ELSE)
SHAPE_TEST(scope_do, FORTRAN_SHAPE_DO)
SHAPE_TEST(scope_select, FORTRAN_SHAPE_SELECT)
SHAPE_TEST(scope_case, FORTRAN_SHAPE_CASE)
SHAPE_TEST(scope_associate, FORTRAN_SHAPE_ASSOCIATE)
SHAPE_TEST(scope_block, FORTRAN_SHAPE_BLOCK)
DECL_TEST(scope_subroutine, FORTRAN_DECL_SUBROUTINE)
DECL_TEST(scope_function, FORTRAN_DECL_FUNCTION)
DECL_TEST(scope_interface, FORTRAN_DECL_INTERFACE)
DECL_TEST(scope_end_interface, FORTRAN_DECL_END_INTERFACE)
DECL_TEST(scope_type, FORTRAN_DECL_TYPE)
DECL_TEST(scope_enum, FORTRAN_DECL_ENUM)
DECL_TEST(scope_module, FORTRAN_DECL_MODULE)
DECL_TEST(scope_submodule, FORTRAN_DECL_SUBMODULE)
DECL_TEST(scope_program, FORTRAN_DECL_PROGRAM)
DECL_TEST(scope_contains, FORTRAN_DECL_CONTAINS)
DECL_TEST(scope_end, FORTRAN_DECL_END)
END_TEST(end_if, "if", true)
END_TEST(end_do, "do", true)
END_TEST(end_select, "select", false)
END_TEST(end_subroutine, "subroutine", true)
END_TEST(end_function, "function", true)
END_TEST(end_type, "type", true)
END_TEST(end_enum, "enum", true)
END_TEST(end_associate, "associate", false)
END_TEST(end_block, "block", true)
END_TEST(end_where, "where", true)
END_TEST(end_forall, "forall", true)
END_TEST(end_module, "module", true)
END_TEST(end_submodule, "submodule", true)
END_TEST(end_program, "program", true)
FYPP_TEST(fypp_def, "def", true)
FYPP_TEST(fypp_enddef, "enddef", false)
FYPP_TEST(fypp_if, "if", true)
FYPP_TEST(fypp_endif, "endif", false)
FYPP_TEST(fypp_for, "for", true)
FYPP_TEST(fypp_endfor, "endfor", false)
FYPP_TEST(fypp_block, "block", true)
FYPP_TEST(fypp_endblock, "endblock", false)
FYPP_TEST(fypp_call, "call", true)
FYPP_TEST(fypp_endcall, "endcall", false)
FYPP_TEST(fypp_mute, "mute", false)
FYPP_TEST(fypp_endmute, "endmute", false)

#undef SHAPE_TEST
#undef DECL_TEST
#undef END_TEST
#undef FYPP_TEST

static bool scope_where(FortranFormatChars text) { return mask_scope(text, "where"); }
static bool scope_forall(FortranFormatChars text) { return mask_scope(text, "forall"); }
static bool fypp_else(FortranFormatChars text) {
    return fypp_directive(text, "elif", true) || fypp_directive(text, "else", false);
}

typedef bool (*ScopeTest)(FortranFormatChars);
typedef struct ScopeRule { ScopeTest open, continuation, close; bool strict; } ScopeRule;

static const ScopeRule scope_rules[] = {
    {scope_if, scope_else, end_if, true},
    {scope_do, NULL, end_do, true},
    {scope_select, scope_case, end_select, true},
    {scope_subroutine, scope_contains, end_subroutine, true},
    {scope_function, scope_contains, end_function, true},
    {scope_interface, NULL, scope_end_interface, true},
    {scope_type, scope_contains, end_type, true},
    {scope_enum, NULL, end_enum, true},
    {scope_associate, NULL, end_associate, true},
    {NULL, NULL, scope_end, false},
    {scope_block, NULL, end_block, true},
    {scope_where, else_where, end_where, true},
    {scope_forall, NULL, end_forall, true},
    {scope_module, scope_contains, end_module, true},
    {scope_submodule, scope_contains, end_submodule, true},
    {scope_program, scope_contains, end_program, true},
    {fypp_def, NULL, fypp_enddef, true},
    {fypp_if, fypp_else, fypp_endif, true},
    {fypp_for, NULL, fypp_endfor, true},
    {fypp_block, NULL, fypp_endblock, true},
    {fypp_call, NULL, fypp_endcall, true},
    {fypp_mute, NULL, fypp_endmute, true},
};

enum { FORTRAN_FYPP_START = 16, FORTRAN_SCOPE_COUNT = sizeof(scope_rules) / sizeof(scope_rules[0]) };

void fortran_format_indent_init(FortranFormatIndent *indent, long first, long step) {
    *indent = (FortranFormatIndent){.initial = true};
    if (step > 0 && first >= 0) {
        for (long level = first % step;; level += step) {
            array_push(&indent->levels, level);
            if (level == first) break;
        }
    } else {
        array_push(&indent->levels, 0);
    }
}

void fortran_format_indent_free(FortranFormatIndent *indent) {
    array_free(&indent->levels);
    array_free(&indent->scopes);
}

long fortran_format_current_indent(const FortranFormatIndent *indent) {
    return indent->levels.items[indent->levels.len - 1];
}

void fortran_format_apply_indent(FortranFormatIndent *indent, FortranFormatChars statement,
    FortranFormatChars (*line)(const void *, size_t), const void *context, size_t lines, long step, long *offsets) {
    if (indent->initial && (scope_program(statement) || scope_module(statement))) {
        indent->levels.items[indent->levels.len - 1] = 0;
    }
    FortranFormatU32 code = {0};
    FortranFormatScan scan = {.text = statement, .stop_at_comment = true, .skip_strings = true};
    long pos;
    uint32_t ch;
    while (fortran_format_scan_next(&scan, &pos, &ch)) array_push(&code, ch);
    const FortranFormatChars filtered = {code.items, (long)code.len};

    bool opens = false, continues = false, valid_continuation = false, closes = false, valid_close = false;
    for (int k = 0; k < FORTRAN_SCOPE_COUNT; ++k) {
        if (scope_rules[k].open && scope_rules[k].open(filtered) &&
            !scope_rules[k].close(filtered)) {
            opens = true;
            array_push(&indent->scopes, k);
        }
    }
    for (int k = 0; k < FORTRAN_SCOPE_COUNT; ++k) {
        if (scope_rules[k].continuation && scope_rules[k].continuation(filtered)) {
            continues = true;
            if (indent->scopes.len && indent->scopes.items[indent->scopes.len - 1] == k) valid_continuation = true;
        }
    }
    for (int k = 0; k < FORTRAN_SCOPE_COUNT; ++k) {
        if (!scope_rules[k].close(filtered)) continue;
        closes = true;
        if (indent->scopes.len) {
            const int open = indent->scopes.items[--indent->scopes.len];
            if (open == k || !scope_rules[k].strict) valid_close = true;
        } else {
            valid_close = true;
        }
    }

    if (lines > 1 && !fortran_format_fypp_line(filtered, 0)) {
        for (int k = FORTRAN_FYPP_START; k < FORTRAN_SCOPE_COUNT; ++k) {
            for (size_t i = 0; i < lines; ++i) {
                if (scope_rules[k].open(line(context, i))) {
                    opens = true;
                    array_push(&indent->scopes, k - FORTRAN_FYPP_START);
                }
            }
        }
        for (int k = FORTRAN_FYPP_START; k < FORTRAN_SCOPE_COUNT; ++k) {
            for (size_t i = 0; i < lines; ++i) {
                if (scope_rules[k].close(line(context, i))) {
                    closes = true;
                    valid_close = true;
                    if (indent->scopes.len) --indent->scopes.len;
                }
            }
        }
    }

    const long current = fortran_format_current_indent(indent);
    long base = current;
    if (opens && !closes) {
        array_push(&indent->levels, current + step);
    } else if (!opens && (continues || closes)) {
        const bool valid = continues ? valid_continuation : valid_close;
        if (valid) {
            base = indent->initial ? current : indent->levels.len > 1 ? indent->levels.items[indent->levels.len - 2] : 0;
            if (closes) {
                if (indent->levels.len > 1) --indent->levels.len;
                else indent->levels.items[0] = 0;
            }
        }
    }
    for (size_t i = 0; i < lines; ++i) offsets[i] += base;
    indent->initial = false;
    array_free(&code);
}

bool fortran_format_linebreak_amp(FortranFormatChars text, long offset) {
    if (char_at(text, offset) != '&') return false;
    const long start = skip_space(text, offset + 1);
    if (start >= text.length) return true;
    if (char_at(text, start) != '!') return false;
    for (long i = start; i < text.length; ++i) {
        if (char_at(text, i) == '\n') return i == text.length - 1;
    }
    return true;
}

typedef struct AlignmentBreaks {
    bool assignment, double_colon, colon, opener;
} AlignmentBreaks;

static AlignmentBreaks alignment_breaks(FortranFormatChars text) {
    AlignmentBreaks breaks = {0};
    for (long i = 0; i < text.length; ++i) {
        if (!fortran_format_linebreak_amp(text, i)) continue;
        const long end = back_space(text, i);
        const uint32_t last = char_at(text, end - 1), previous = char_at(text, end - 2);
        if (last == '=' || (last == '>' && previous == '=')) breaks.assignment = true;
        if (last == ':') {
            breaks.colon = true;
            if (previous == ':') breaks.double_colon = true;
        }
        if (last == '(' || last == '[' || (last == '/' && previous == '(')) breaks.opener = true;
    }
    return breaks;
}

typedef ARRAY(long) AlignmentStack;

static const char *align_line(AlignmentStack *stack, int *depth, FortranFormatChars line,
                              bool declaration, bool use, long step) {
    static const char empty_stack[] = "internal: empty continuation stack";
    const AlignmentBreaks breaks = alignment_breaks(line);
    if (!stack->len) return empty_stack;
    const long rel = stack->items[stack->len - 1];
    FortranFormatScan scan = {.text = line, .stop_at_comment = true, .skip_strings = true, .fypp = true};
    long assignment = 0, delimiter_end = -1, pos;
    uint32_t ch;
    while (fortran_format_scan_next(&scan, &pos, &ch)) {
        const uint32_t next = char_at(line, pos + 1);
        if (pos > delimiter_end) {
            if (ch == '(' || ch == '[') {
                const long length = ch == '(' && next == '/' ? 2 : 1;
                delimiter_end = pos + length - 1;
                ++*depth;
                array_push(stack, pos + length + rel);
            } else if (ch == ')' || ch == ']' || (ch == '/' && next == ')')) {
                delimiter_end = pos + (ch == '/' ? 1 : 0);
                if (*depth > 0) {
                    --*depth;
                    if (!stack->len) return empty_stack;
                    --stack->len;
                }
            }
        }
        if (ch == ',' && !*depth && assignment) {
            assignment = 0;
            if (!stack->len) return empty_stack;
            --stack->len;
        }
        bool assign = false;
        if (!*depth && !declaration && ch == '=') {
            const long first = pos > 0 ? pos - 1 : 0;
            const long end = pos + 2 < line.length ? pos + 2 : line.length;
            const unsigned char *bytes = line.data;
            const FortranFormatChars window = {bytes + (size_t)first * sizeof(uint32_t), end - first};
            FortranFormatOperator match;
            assign = !fortran_format_next_relational(window, 0, &match);
        }
        if (assign) {
            if (assignment) return "found more than one assignment in the same Fortran line";
            if (pos + 1 >= line.length) return "assignment at the end of a line";
            assignment = pos + 1;
            if (!breaks.assignment) {
                if (!stack->len) return empty_stack;
                const long indent = assignment + 1 + (next == '>') + stack->items[stack->len - 1];
                array_push(stack, indent);
            }
        } else if ((declaration && ch == ':' && next == ':' && !breaks.double_colon) ||
                   (use && ch == ':' && !breaks.colon)) {
            if (!stack->len) return empty_stack;
            const long indent = pos + (declaration && next == ':' && !breaks.double_colon ? 3 : 2) +
                                stack->items[stack->len - 1];
            array_push(stack, indent);
        }
    }
    if (!stack->len) return empty_stack;
    if (*depth && breaks.opener) {
        stack->items[stack->len - 1] = stack->len > 1 ? stack->items[stack->len - 2] : 0;
    }
    if (!stack->items[stack->len - 1]) stack->items[stack->len - 1] = step;
    return NULL;
}

const char *fortran_format_align(FortranFormatChars (*line)(const void *, size_t), const void *context,
    size_t count, bool declaration, bool use, long step, long *offsets) {
    AlignmentStack stack = {0};
    array_push(&stack, 0);
    int depth = 0;
    const char *error = NULL;
    for (size_t i = 0; i < count; ++i) {
        offsets[i] = stack.items[stack.len - 1];
        error = align_line(&stack, &depth, line(context, i), declaration, use, step);
        if (error) break;
    }
    array_free(&stack);
    return error;
}

static long relational_length(FortranFormatChars text, long i) {
    const uint32_t ch = char_at(text, i), next = char_at(text, i + 1);
    if (ch == '.') {
        static const char *const names[] = {".eq.", ".ne.", ".lt.", ".le.", ".gt.", ".ge."};
        for (size_t k = 0; k < sizeof(names) / sizeof(names[0]); ++k) {
            if (keyword_at(text, i, names[k])) return 4;
        }
    }
    if ((ch == '=' || ch == '/') && next == '=') return 2;
    if (ch == '<') return next == '=' ? 2 : 1;
    if (ch == '>') {
        if (next == '=') return 2;
        return char_at(text, i - 1) == '=' ? 0 : 1;
    }
    return 0;
}

bool fortran_format_next_relational(FortranFormatChars text, long start, FortranFormatOperator *match) {
    while (start <= text.length) {
        const long first = skip_space(text, start);
        const long length = relational_length(text, first);
        if (length) {
            const long last = first + length;
            const long after = skip_space(text, last);
            long end = after;
            if (char_at(text, after) == ')') end = after > last ? after - 1 : -1;
            if (end >= 0) {
                const bool follows_paren = char_at(text, start - 1) == '(';
                if (!follows_paren || start < first) {
                    *match = (FortranFormatOperator){start + follows_paren, first, last, end};
                    return true;
                }
            }
        }
        start = first + 1;
    }
    return false;
}

bool fortran_format_next_logical(FortranFormatChars text, long start, FortranFormatOperator *match) {
    static const char *const names[] = {".and.", ".or.", ".eqv.", ".neqv."};
    while (start < text.length) {
        const long first = skip_space(text, start);
        if (char_at(text, first) == '.') {
            for (size_t k = 0; k < sizeof(names) / sizeof(names[0]); ++k) {
                if (!keyword_at(text, first, names[k])) continue;
                const long last = first + (long)strlen(names[k]);
                *match = (FortranFormatOperator){start, first, last, skip_space(text, last)};
                return true;
            }
        }
        start = first + 1;
    }
    return false;
}

bool fortran_format_ends_in_mantissa(FortranFormatChars text) {
    const long end = statement_end(text);
    const uint32_t exponent = char_at(text, end - 1);
    if (exponent != 'd' && exponent != 'D' && exponent != 'e' && exponent != 'E') return false;
    int dots = 0, digits = 0;
    for (long i = end - 2; i >= 0; --i) {
        const uint32_t ch = char_at(text, i);
        if (ch == '.') ++dots;
        else if (ch >= '0' && ch <= '9') ++digits;
        else break;
        if (dots > 1) break;
        if (digits && fortran_format_word(char_at(text, i - 1)) != fortran_format_word(ch)) return true;
    }
    return false;
}

typedef struct VerifyToken {
    Str text;
    int line;
} VerifyToken;

typedef ARRAY(VerifyToken) VerifyTokens;
typedef ARRAY(uint32_t) VerifyLine;

static void push_token(VerifyTokens *tokens, Str text, int line) {
    const VerifyToken token = {text, line};
    array_push(tokens, token);
}

static void push_literal(VerifyTokens *tokens, StrView text, int line) {
    push_token(tokens, str_from(text), line);
}

static void push_span(VerifyTokens *tokens, FortranFormatChars text, long first, long end, int line) {
    Str token = STR_INIT;
    for (long i = first; i < end; ++i) str_push_codepoint(&token, char_at(text, i));
    push_token(tokens, token, line);
}

static void end_statement(VerifyTokens *tokens, bool *open, int line) {
    if (*open) push_literal(tokens, SV_LIT(";"), line);
    *open = false;
}

static void push_collapsed(VerifyTokens *tokens, Str word, FortranFormatChars line, long start, int row) {
    bool gap = false, has_text = false;
    for (long i = start; i < line.length; ++i) {
        const uint32_t ch = char_at(line, i);
        if (fortran_format_space(ch)) {
            gap = true;
        } else {
            if (gap && has_text) str_push(&word, ' ');
            gap = false;
            has_text = true;
            str_push_codepoint(&word, ch);
        }
    }
    push_token(tokens, word, row);
}

static bool verify_digit(uint32_t ch) { return ch >= '0' && ch <= '9'; }

static uint32_t ascii_lower(uint32_t ch) {
    return ch >= 'A' && ch <= 'Z' ? ch + ('a' - 'A') : ch;
}

static long dot_word_length(FortranFormatChars text, long start) {
    if (char_at(text, start) != '.') return 0;
    long end = start + 1;
    while (end < text.length) {
        const uint32_t ch = ascii_lower(char_at(text, end));
        if (ch < 'a' || ch > 'z') break;
        ++end;
    }
    return end > start + 1 && char_at(text, end) == '.' ? end + 1 - start : 0;
}

static long number_end(FortranFormatChars text, long start) {
    long end = start;
    while (verify_digit(char_at(text, end))) ++end;
    if (char_at(text, end) == '.' && !dot_word_length(text, end)) {
        ++end;
        while (verify_digit(char_at(text, end))) ++end;
    }
    const uint32_t exponent = ascii_lower(char_at(text, end));
    if (exponent == 'e' || exponent == 'd' || exponent == 'q') {
        long next = end + 1;
        if (char_at(text, next) == '+' || char_at(text, next) == '-') ++next;
        if (verify_digit(char_at(text, next))) {
            end = next;
            while (verify_digit(char_at(text, end))) ++end;
        }
    }
    return skip_word(text, end);
}

static bool paired_token(FortranFormatChars text, long i) {
    static const char *const pairs[] = {"**", "//", "==", "/=", "<=", ">=", "=>", "::"};
    for (size_t k = 0; k < sizeof(pairs) / sizeof(pairs[0]); ++k) {
        if (keyword_at(text, i, pairs[k])) return true;
    }
    return false;
}

static void lex_verify_line(VerifyTokens *tokens, FortranFormatChars line, int row,
                            uint32_t *quote, Str *string, int *string_line,
                            bool *open, bool *previous_continued) {
    long i = 0;
    bool continued = false, code = false;
    if (*quote) {
        const long first = skip_space(line, 0);
        if (char_at(line, first) == '&') i = first + 1;
    } else {
        i = skip_space(line, 0);
        if (char_at(line, i) == '#') {
            if (!*previous_continued) end_statement(tokens, open, row);
            push_collapsed(tokens, str_from(SV_LIT("#")), line, i + 1, row);
            return;
        }
        if (keyword_at(line, i, "!$ ")) {
            push_literal(tokens, SV_LIT("!$"), row);
            i = skip_space(line, i + 3);
        }
        if (char_at(line, i) == '&') ++i;
    }
    while (i < line.length) {
        const uint32_t ch = char_at(line, i);
        if (*quote) {
            if (ch == *quote) {
                str_push_codepoint(string, ch);
                if (char_at(line, i + 1) == *quote) {
                    str_push_codepoint(string, ch);
                    i += 2;
                    continue;
                }
                push_token(tokens, *string, *string_line);
                *string = (Str){0};
                *quote = 0;
                *open = true;
                code = true;
                ++i;
                continue;
            }
            if (ch == '&' && skip_space(line, i + 1) >= line.length) {
                continued = true;
                break;
            }
            str_push_codepoint(string, ch);
            ++i;
            continue;
        }
        if (fortran_format_space(ch)) {
            ++i;
            continue;
        }
        if (ch == '!') {
            push_collapsed(tokens, (Str){0}, line, i, row);
            break;
        }
        if (ch == '&') {
            const long after = skip_space(line, i + 1);
            if (after >= line.length || char_at(line, after) == '!') {
                continued = true;
                if (after < line.length) push_collapsed(tokens, (Str){0}, line, after, row);
                break;
            }
            push_literal(tokens, SV_LIT("&"), row);
            ++i;
            continue;
        }
        *open = true;
        code = true;
        if (ch == '\'' || ch == '"') {
            *quote = ch;
            *string_line = row;
            str_push_codepoint(string, ch);
            ++i;
        } else if (ch == ';') {
            end_statement(tokens, open, row);
            ++i;
        } else {
            long next = i + dot_word_length(line, i);
            if (next == i) {
                if (verify_digit(ch) || (ch == '.' && verify_digit(char_at(line, i + 1)))) {
                    next = number_end(line, i);
                } else if (fortran_format_word(ch)) {
                    next = skip_word(line, i);
                } else {
                    next = i + (paired_token(line, i) ? 2 : 1);
                }
            }
            push_span(tokens, line, i, next, row);
            i = next;
        }
    }
    if (*quote && !continued) {
        push_token(tokens, *string, *string_line);
        *string = (Str){0};
        *quote = 0;
    }
    if (!continued && !*quote) {
        if (!code && *previous_continued) continued = true;
        else end_statement(tokens, open, row);
    }
    *previous_continued = continued || *quote;
}

static bool ascii_token_equal(StrView token, const char *word) {
    if (token.len != strlen(word)) return false;
    for (size_t i = 0; i < token.len; ++i) {
        if (ascii_lower((unsigned char)token.ptr[i]) != (unsigned char)word[i]) return false;
    }
    return true;
}

static bool end_keyword(StrView word) {
    static const char *const names[] = {"if", "do", "select", "associate", "block", "subroutine",
        "function", "module", "submodule", "type", "program", "interface", "enum", "where", "forall"};
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
        if (ascii_token_equal(word, names[i])) return true;
    }
    return false;
}

static VerifyTokens lex_verify(FortranFormatChars text) {
    VerifyTokens tokens = {0};
    VerifyLine line = {0};
    uint32_t quote = 0;
    Str string = STR_INIT;
    int row = 0, string_line = 0;
    bool open = false, previous_continued = false;
    for (long pos = 0; pos < text.length;) {
        line.len = 0;
        while (pos < text.length) {
            const uint32_t ch = char_at(text, pos++);
            if (ch == '\n') break;
            if (ch == '\t') {
                for (int i = 0; i < 8; ++i) array_push(&line, ' ');
            } else {
                array_push(&line, ch);
            }
        }
        while (line.len && line.items[line.len - 1] == '\r') --line.len;
        const FortranFormatChars view = {line.items, (long)line.len};
        lex_verify_line(&tokens, view, ++row, &quote, &string, &string_line, &open, &previous_continued);
    }
    array_free(&line);
    if (quote) push_token(&tokens, string, string_line);
    else str_free(&string);
    end_statement(&tokens, &open, row);
    size_t count = 0;
    for (size_t i = 0; i < tokens.len; ++i) {
        VerifyToken token = tokens.items[i];
        if (i + 1 < tokens.len && ascii_token_equal(str_view(&token.text), "end") &&
            end_keyword(str_view(&tokens.items[i + 1].text))) {
            str_append(&token.text, str_view(&tokens.items[++i].text));
            str_free(&tokens.items[i].text);
        }
        tokens.items[count++] = token;
    }
    tokens.len = count;
    return tokens;
}

static void free_verify_tokens(VerifyTokens *tokens) {
    for (size_t i = 0; i < tokens->len; ++i) str_free(&tokens->items[i].text);
    array_free(tokens);
}

Str fortran_format_verify(FortranFormatChars before, FortranFormatChars after, int *error_line) {
    VerifyTokens want = lex_verify(before), got = lex_verify(after);
    size_t i = 0;
    while (i < want.len && i < got.len &&
           sv_eq(str_view(&want.items[i].text), str_view(&got.items[i].text))) ++i;
    Str error = STR_INIT;
    *error_line = 0;
    if (i < want.len || i < got.len) {
        error = str_from(SV_LIT("formatting would change the code"));
        if (i < want.len) {
            str_append(&error, SV_LIT(" near `"));
            str_append(&error, str_view(&want.items[i].text));
            str_push(&error, '`');
            *error_line = want.items[i].line;
        } else {
            *error_line = got.items[i].line;
        }
    }
    free_verify_tokens(&want);
    free_verify_tokens(&got);
    return error;
}

static long code_length(FortranFormatChars line) {
    FortranFormatScan scan = {.text = line, .stop_at_comment = true, .skip_strings = true, .fypp = true};
    long last = 0, pos;
    uint32_t ch;
    while (fortran_format_scan_next(&scan, &pos, &ch)) last = pos;
    return last + 1;
}

static FortranFormatChars slice_chars(FortranFormatChars text, long first, long last) {
    if (first >= last) return (FortranFormatChars){0};
    const unsigned char *bytes = text.data;
    return (FortranFormatChars){bytes + (size_t)first * sizeof(uint32_t), last - first};
}

void fortran_format_render_line(FortranFormatChars line, FortranFormatChars original,
    FortranFormatChars label, long indent, long width, bool omp, const FortranFormatEmitOps *ops, void *context) {
    static const uint32_t omp_prefix[] = {'!', '$', ' '};
    const long length = code_length(line);
    const long first = skip_space(line, 0);
    if (first + 1 < line.length && char_at(line, first) == '#' &&
        fortran_format_not_code(line, first, false)) indent = 0;
    long leading = 0;
    while (leading < line.length && char_at(line, leading) == ' ') ++leading;
    const long label_length = label.length ? label.length + 1 : 0;
    // An overlong line moves left only when its code fits at column zero.
    long spaces;
    if (indent + length <= width + 1) {
        spaces = indent - (omp ? 3 : 0) - label_length + leading;
    } else if (length <= width + 1) {
        const long tail = line.length - leading;
        spaces = width + 1 - (omp ? 3 : 0) - label_length - tail;
    } else {
        ops->text(context, original);
        return;
    }
    if (omp) ops->text(context, (FortranFormatChars){omp_prefix, 3});
    if (label.length) {
        ops->text(context, label);
        ops->spaces(context, 1);
    }
    if (spaces > 0) ops->spaces(context, spaces);
    ops->text(context, slice_chars(line, leading, line.length));
}

typedef struct ReaderPiece {
    FortranFormatU32 text;
    long end;
    bool omp;
} ReaderPiece;

struct FortranFormatReader {
    size_t count, next, consumed;
    int line_number;
    bool fypp;
    FortranFormatChars (*line)(const void *context, size_t index);
    const void *context;
    ARRAY(ReaderPiece) pieces;
};

static FortranFormatChars u32_view(const FortranFormatU32 *text) {
    return (FortranFormatChars){text->items, (long)text->len};
}

static void append_chars(FortranFormatU32 *buffer, FortranFormatChars text) {
    if (!text.length) return;
    const size_t old = buffer->len, count = (size_t)text.length;
    array_reserve(buffer, old + count);
    memcpy(buffer->items + old, text.data, count * sizeof(uint32_t));
    buffer->len += count;
}

static void append_omp(FortranFormatU32 *text, bool omp) {
    static const uint32_t prefix[] = {'!', '$', ' '};
    if (omp) append_chars(text, (FortranFormatChars){prefix, 3});
}

static void append_piece(FortranFormatReader *reader, FortranFormatChars line, long end, bool omp) {
    ReaderPiece piece = {.end = end, .omp = omp};
    append_chars(&piece.text, line);
    array_push(&reader->pieces, piece);
}

FortranFormatReader *fortran_format_reader_new(size_t count, bool fypp,
    FortranFormatChars (*line)(const void *context, size_t index), const void *context) {
    FortranFormatReader *reader = xcalloc(1, sizeof(*reader));
    reader->count = count;
    reader->fypp = fypp;
    reader->line = line;
    reader->context = context;
    return reader;
}

void fortran_format_reader_free(FortranFormatReader *reader) {
    for (size_t i = reader->consumed; i < reader->pieces.len; ++i) array_free(&reader->pieces.items[i].text);
    array_free(&reader->pieces);
    free(reader);
}

void fortran_format_logical_line_free(FortranFormatLogicalLine *line) {
    array_free(&line->joined);
    fortran_format_lines_free(&line->comments);
    fortran_format_lines_free(&line->lines);
}

static void fill_reader(FortranFormatReader *reader, FortranFormatScan *strings, bool fypp_cont) {
    reader->pieces.len = 0;
    reader->consumed = 0;
    ++reader->line_number;
    if (reader->next >= reader->count) {
        append_piece(reader, (FortranFormatChars){0}, 0, false);
        return;
    }
    const FortranFormatChars raw = reader->line(reader->context, reader->next++);
    const long first = skip_space(raw, 0);
    bool omp = keyword_at(raw, first, "!$ ");
    FortranFormatU32 work = {0};
    FortranFormatChars line = raw;
    if (omp) {
        append_chars(&work, slice_chars(raw, 0, first));
        append_chars(&work, slice_chars(raw, first + 3, raw.length));
        line = u32_view(&work);
    }
    if ((strings->quote || strings->in_fypp) && char_at(line, skip_space(line, 0)) != '&') {
        if (!omp) append_chars(&work, raw);
        const size_t length = work.len;
        array_push(&work, '&');
        memmove(work.items + 1, work.items, length * sizeof(*work.items));
        work.items[0] = '&';
        line = u32_view(&work);
    }

    long start = 0, last = -1, pos;
    uint32_t codepoint;
    strings->text = line;
    strings->offset = 0;
    while (fortran_format_scan_next(strings, &pos, &codepoint)) {
        last = pos;
        if (codepoint == ';' || pos + 1 == line.length) {
            append_piece(reader, slice_chars(line, start, pos + 1), pos - start, omp);
            omp = false;
            start = pos + 1;
        }
    }
    if (last + 1 < line.length) {
        if (fypp_cont) {
            append_piece(reader, line, -1, omp);
        } else {
            FortranFormatScan rest = {.text = slice_chars(line, last + 1, line.length),
                                      .skip_strings = true, .fypp = true};
            while (fortran_format_scan_next(&rest, &pos, &codepoint)) {
                if (fortran_format_not_code(line, last + 1 + pos, reader->fypp)) {
                    append_piece(reader, slice_chars(line, start, line.length), last + pos - start, omp);
                    break;
                }
            }
        }
    }
    if (!reader->pieces.len) append_piece(reader, line, line.length, false);
    array_free(&work);
}

const char *fortran_format_reader_next(FortranFormatReader *reader, FortranFormatLogicalLine *out, int *line_number) {
    bool continuation = false, fypp_cont = false;
    FortranFormatScan strings = {.stop_at_comment = true, .skip_strings = true, .fypp = true};
    do {
        if (reader->consumed == reader->pieces.len) fill_reader(reader, &strings, fypp_cont);
        *line_number = reader->line_number;
        ReaderPiece piece = reader->pieces.items[reader->consumed++];
        const FortranFormatChars line = u32_view(&piece.text);
        if (!line.length) {
            array_free(&piece.text);
            break;
        }
        FortranFormatU32 physical = {0};
        append_omp(&physical, piece.omp);
        append_chars(&physical, line);
        array_push(&out->lines, physical);

        const long core_end = piece.end + 1 < line.length ? piece.end + 1 : line.length;
        const long comment_start = core_end < 0 ? 0 : core_end;
        FortranFormatChars comment = {0};
        if ((comment_start < line.length && fortran_format_not_code(line, comment_start, reader->fypp)) ||
            fypp_cont) comment = slice_chars(line, comment_start, line.length);
        const bool newline = char_at(line, core_end - 1) == '\n';
        long first = skip_space(line, 0);
        long last = back_space(line, core_end);
        if (first < last && !fortran_format_not_code(slice_chars(line, first, last), 0, true)) continuation = false;
        if (first < last && char_at(line, last - 1) == '&') continuation = true;
        if (comment.length) {
            if (fortran_format_fypp_line(line, comment_start) || fypp_cont) {
                const long end = back_space(comment, comment.length);
                if (!end) {
                    array_free(&piece.text);
                    return "empty fypp continuation";
                }
                fypp_cont = char_at(comment, end - 1) == '&';
            } else {
                fypp_cont = false;
            }
        }
        while (first < last && char_at(line, first) == '&') ++first;
        while (last > first && char_at(line, last - 1) == '&') --last;
        FortranFormatU32 comment_buffer = {0};
        while (comment.length && char_at(comment, comment.length - 1) == '\n') --comment.length;
        append_chars(&comment_buffer, comment);
        array_push(&out->comments, comment_buffer);

        if (skip_space(u32_view(&out->joined), 0) < (long)out->joined.len) {
            while (out->joined.len && out->joined.items[out->joined.len - 1] == '\n') --out->joined.len;
        } else {
            out->joined.len = 0;
            append_omp(&out->joined, piece.omp);
        }
        append_chars(&out->joined, slice_chars(line, first, last));
        if (newline) array_push(&out->joined, '\n');
        array_free(&piece.text);
    } while (continuation || fypp_cont);
    return NULL;
}

FortranFormatBreaks fortran_format_find_breaks(size_t count, bool fypp,
    FortranFormatChars (*line_at)(const void *context, size_t index), const void *context) {
    FortranFormatBreaks breaks = {0};
    long sum = 0;
    for (size_t i = 0; i < count; ++i) {
        const FortranFormatChars line = line_at(context, i);
        FortranFormatScan scan = {.text = line, .stop_at_comment = true, .fypp = true};
        long found = -1, pos;
        uint32_t ch;
        while (fortran_format_scan_next(&scan, &pos, &ch)) {
            if (ch == '&' && fortran_format_linebreak_amp(line, pos)) found = pos;
        }
        if (found > 0) {
            sum += found;
            array_push(&breaks, sum - 1);
        } else {
            long first = 0;
            while (char_at(line, first) == ' ') ++first;
            if (fortran_format_not_code(line, first, fypp)) array_push(&breaks, sum - 1);
        }
    }
    return breaks;
}

void fortran_format_lines_free(FortranFormatLines *lines) {
    for (size_t i = 0; i < lines->len; ++i) array_free(&lines->items[i]);
    array_free(lines);
}

static long skip_ascii_spaces(FortranFormatChars text, long first) {
    while (char_at(text, first) == ' ') ++first;
    return first;
}

const char *fortran_format_split_breaks(FortranFormatChars original, FortranFormatChars formatted,
    const FortranFormatBreaks *breaks, const long *amp_spacing, size_t amp_count, FortranFormatLines *out) {
    long old = 0, next = 0, first = 0;
    size_t index = 0;
    while (old < original.length && next < formatted.length) {
        if (char_at(original, old) != char_at(formatted, next)) return "failed at finding line break position";
        if (index < breaks->len && old > breaks->items[index]) {
            if (index >= amp_count) return "unbalanced continuation lines";
            FortranFormatU32 line = {0};
            long end = next;
            while (end > first && char_at(formatted, end - 1) == ' ') --end;
            append_chars(&line, slice_chars(formatted, first, end));
            for (long i = 0; i < amp_spacing[index]; ++i) array_push(&line, ' ');
            if (next > first) array_push(&line, '&');
            array_push(out, line);
            first = next;
            ++index;
        } else {
            old = skip_ascii_spaces(original, old + 1);
            next = skip_ascii_spaces(formatted, next + 1);
        }
    }
    FortranFormatU32 tail = {0};
    append_chars(&tail, slice_chars(formatted, first, formatted.length));
    array_push(out, tail);
    return NULL;
}

typedef ARRAY(FortranFormatChars) SpacingParts;

static void push_spacing_parts(SpacingParts *parts, FortranFormatChars text, long first, long middle,
                               long op, long end) {
    array_push(parts, slice_chars(text, first, middle));
    array_push(parts, slice_chars(text, op, end));
}

static bool after_operand(uint32_t ch) {
    return fortran_format_word(ch) || ch == ')' || ch == ']';
}

static void split_arithmetic(SpacingParts *parts, FortranFormatChars text, bool multiply) {
    bool *no_double_colon = NULL;
    if (multiply) {
        no_double_colon = xcalloc((size_t)text.length + 1, sizeof(*no_double_colon));
        no_double_colon[text.length] = true;
        for (long i = text.length; i-- > 0;) {
            const uint32_t c = char_at(text, i);
            no_double_colon[i] = c == '\n' ||
                (!(c == ':' && char_at(text, i + 1) == ':') && no_double_colon[i + 1]);
        }
    }
    long last = 0;
    for (long i = 1; i <= text.length; ++i) {
        if (!after_operand(char_at(text, i - 1))) continue;
        const long op = skip_space(text, i);
        const uint32_t ch = char_at(text, op);
        if (multiply) {
            if (ch != '*' && ch != '/') continue;
            if (char_at(text, op - 1) == ch || char_at(text, op + 1) == ch) continue;
            const uint32_t operand = char_at(text, op + 1);
            if (op + 1 >= text.length || !(fortran_format_space(operand) ||
                fortran_format_word(operand) || operand == '(') || !no_double_colon[op + 1]) continue;
        } else if (ch != '+' && ch != '-') {
            continue;
        }
        push_spacing_parts(parts, text, last, i, op, op + 1);
        last = multiply ? op + 1 : skip_space(text, op + 1);
        i = last - 1;
    }
    array_push(parts, slice_chars(text, last, text.length));
    free(no_double_colon);
}

static void split_print_read(SpacingParts *parts, FortranFormatChars text) {
    long last = 0;
    for (long i = 4; i <= text.length; ++i) {
        const bool print = i >= 5 && keyword_at(text, i - 5, "print") &&
                           !fortran_format_word(char_at(text, i - 6));
        const bool read = keyword_at(text, i - 4, "read") && !fortran_format_word(char_at(text, i - 5));
        if (!print && !read) continue;
        const long star = skip_space(text, i);
        if (char_at(text, star) != '*') continue;
        const long end = star + 1 + (char_at(text, star + 1) == ',');
        push_spacing_parts(parts, text, last, i, star, end);
        last = skip_space(text, end);
        i = last - 1;
    }
    array_push(parts, slice_chars(text, last, text.length));
}

static void split_namelist(SpacingParts *parts, FortranFormatChars text) {
    long last = 0;
    for (long i = 0; i < text.length; ++i) {
        if (char_at(text, i) != '/' || !fortran_format_word(char_at(text, i + 1))) continue;
        const long closing = skip_word(text, i + 1);
        if (char_at(text, closing) != '/') continue;
        push_spacing_parts(parts, text, last, i, i, closing + 1);
        last = closing + 1;
        i = closing;
    }
    array_push(parts, slice_chars(text, last, text.length));
}

static void split_conditions(SpacingParts *parts, FortranFormatChars text, bool relational) {
    FortranFormatOperator match;
    long last = 0;
    bool (*next)(FortranFormatChars, long, FortranFormatOperator *) =
        relational ? fortran_format_next_relational : fortran_format_next_logical;
    while (next(text, last, &match)) {
        push_spacing_parts(parts, text, last, match.start, match.first, match.last);
        last = match.end;
    }
    array_push(parts, slice_chars(text, last, text.length));
}

static FortranFormatU32 remove_extra_blanks(FortranFormatChars text) {
    const long length = text.length;
    long *next = xcalloc((size_t)length + 1, sizeof(*next));
    next[length] = length;
    for (long i = length; i-- > 0;) {
        next[i] = fortran_format_space(char_at(text, i)) ? next[i + 1] : i;
    }
    long *prev = xcalloc((size_t)length + 1, sizeof(*prev));
    prev[0] = -1;
    for (long i = 1; i <= length; ++i) {
        prev[i] = fortran_format_space(char_at(text, i - 1)) ? prev[i - 1] : i - 1;
    }
    FortranFormatScan scan = {.text = text, .stop_at_comment = true, .skip_strings = true, .fypp = true};
    FortranFormatU32 out = {0};
    long last = -1, pos;
    uint32_t ch;
    while (fortran_format_scan_next(&scan, &pos, &ch)) {
        const long left = prev[pos], right = next[pos];
        const bool declaration = (char_at(text, right) == ':' && char_at(text, right + 1) == ':') ||
                                 (left >= 1 && char_at(text, left) == ':' && char_at(text, left - 1) == ':');
        append_chars(&out, slice_chars(text, last + 1, pos));
        if (ch == ' ') {
            if (out.len && (fortran_format_word(out.items[out.len - 1]) || declaration)) array_push(&out, ch);
        } else {
            if (out.len && out.items[out.len - 1] == ' ' && !fortran_format_word(ch) && !declaration) --out.len;
            array_push(&out, ch);
        }
        last = pos;
    }
    append_chars(&out, slice_chars(text, last + 1, length));
    free(next);
    free(prev);
    return out;
}

FortranFormatU32 fortran_format_operator_spacing(FortranFormatChars text, FortranFormatSpacing mode) {
    if (mode == FORTRAN_SPACE_REMOVE_EXTRA) return remove_extra_blanks(text);
    SpacingParts parts = {0};
    switch (mode) {
        case FORTRAN_SPACE_RELATIONAL: split_conditions(&parts, text, true); break;
        case FORTRAN_SPACE_LOGICAL: split_conditions(&parts, text, false); break;
        case FORTRAN_SPACE_ADD_SUBTRACT: split_arithmetic(&parts, text, false); break;
        case FORTRAN_SPACE_MULTIPLY_DIVIDE: split_arithmetic(&parts, text, true); break;
        case FORTRAN_SPACE_PRINT_READ: split_print_read(&parts, text); break;
        case FORTRAN_SPACE_NAMELIST: split_namelist(&parts, text); break;
        case FORTRAN_SPACE_REMOVE_EXTRA: break;
    }
    FortranFormatU32 out = {0};
    for (size_t i = 0; i < parts.len; ++i) {
        if (i && mode != FORTRAN_SPACE_MULTIPLY_DIVIDE) {
            const size_t operand = (i - 1) & ~(size_t)1;
            if (mode != FORTRAN_SPACE_ADD_SUBTRACT ||
                !fortran_format_ends_in_mantissa(parts.items[operand])) array_push(&out, ' ');
        }
        append_chars(&out, parts.items[i]);
    }
    array_free(&parts);
    return out;
}

static bool keyword_end(FortranFormatChars pre, long start, const char *keyword) {
    return keyword_at(pre, start, keyword) && skip_space(pre, start + (long)strlen(keyword)) == pre.length;
}

static bool if_before_paren(FortranFormatChars pre, long start) {
    if (keyword_at(pre, start, "else") && keyword_end(pre, skip_space(pre, start + 4), "if")) return true;
    return keyword_end(pre, skip_space(pre, start), "if");
}

static bool do_while_before_paren(FortranFormatChars pre, long start) {
    const long next = skip_space(pre, start);
    return keyword_at(pre, next, "do") && fortran_format_space(char_at(pre, next + 2)) &&
           keyword_end(pre, skip_space(pre, next + 2), "while");
}

static bool blank_before_paren(FortranFormatChars line, long pos, long first_start, long first_end) {
    const FortranFormatChars pre = slice_chars(line, 0, pos);
    const long end = back_space(pre, pos);
    const uint32_t before = char_at(pre, end - 1);
    if (end > 0 && !(fortran_format_word(before) || before == '(' || before == '[' || before == '*' ||
        before == '/' || before == '=' || before == '+' || before == '-' || before == ':')) return true;

    const long start = skip_space(pre, 0);
    if (if_before_paren(pre, start) || do_while_before_paren(pre, start)) return true;
    if (first_end > first_start) {
        const long colon = skip_space(pre, first_end);
        if (char_at(pre, colon) == ':' && colon < pos &&
            (if_before_paren(pre, colon + 1) || do_while_before_paren(pre, colon + 1))) return true;
    }
    if (keyword_end(pre, start, "case") || keyword_end(pre, start, "rank")) return true;
    if (keyword_at(pre, start, "select")) {
        const long kind = skip_space(pre, start + 6);
        if (keyword_end(pre, kind, "case") || keyword_end(pre, kind, "rank") || keyword_end(pre, kind, "type")) return true;
    }
    const bool class = keyword_at(pre, start, "class");
    if (class && keyword_end(pre, skip_space(pre, start + 5), "default")) return true;
    const bool type = keyword_at(pre, start, "type");
    if (type || class) {
        const long next = start + (class ? 5 : 4);
        if (fortran_format_space(char_at(pre, next)) && keyword_end(pre, skip_space(pre, next), "is")) return true;
    }
    if (end > 0 && fortran_format_word(before)) {
        const long word = beginning_of_name(pre, end);
        if (!word || char_at(pre, word - 1) != '%') {
            static const char *const keywords[] = {"allocate", "deallocate", "open", "close", "read",
                "write", "flush", "endfile", "rewind", "backspace", "inquire", "forall", "where", "associate", "nullify"};
            for (size_t i = 0; i < sizeof(keywords) / sizeof(keywords[0]); ++i) {
                if (end - word == (long)strlen(keywords[i]) && keyword_at(pre, word, keywords[i])) return true;
            }
        }
    }
    return false;
}

typedef struct PunctuationOutput {
    FortranFormatU32 text;
    long cursor, end;
} PunctuationOutput;

static void flush_punctuation(PunctuationOutput *output, FortranFormatChars line, long pos) {
    if (pos <= output->cursor) return;
    append_chars(&output->text, slice_chars(line, output->cursor, pos));
    output->cursor = pos;
}

static void trim_ascii_spaces(FortranFormatU32 *text) {
    while (text->len && text->items[text->len - 1] == ' ') --text->len;
}

static void push_spaces(FortranFormatU32 *text, long count) {
    for (long i = 0; i < count; ++i) array_push(text, ' ');
}

static long closing_space(FortranFormatChars line, long pos, long length, long end) {
    const long next = skip_space(line, pos + 1);
    const uint32_t ch = char_at(line, next);
    const bool tight = ch == ')' || ch == ']' || ch == ',' || ch == '%' || ch == ':' || ch == '/' || ch == '*';
    if (!tight) return 1;
    if (ch != ':' || char_at(line, next + 1) != ':') return 0;
    const long first = pos + length < end ? pos + length : end;
    long after = first;
    while (after < end && char_at(line, after) == ' ') ++after;
    return after - first;
}

static bool relational_at_equals(FortranFormatChars line, long pos) {
    long first = pos - 1;
    long last = pos + 2 < line.length ? pos + 2 : line.length;
    if (!pos) {
        first = line.length - 1;
        last = first < 2 && line.length >= 2 ? 2 : 0;
    }
    FortranFormatOperator match;
    return fortran_format_next_relational(slice_chars(line, first, last), 0, &match);
}

FortranFormatU32 fortran_format_punctuation(FortranFormatChars line, const char **error) {
    *error = NULL;
    PunctuationOutput output = {.end = line.length};
    ARRAY(long) equals = {0};
    long delimiter_end = -1;
    int depth = 0;
    const long first_start = skip_space(line, 0), first_end = skip_word(line, first_start);
    FortranFormatScan scan = {.text = line, .stop_at_comment = true, .skip_strings = true, .fypp = true};
    long pos;
    uint32_t ch;
    while (fortran_format_scan_next(&scan, &pos, &ch)) {
        if (pos >= output.end) continue;
        if (pos > delimiter_end) {
            const uint32_t next = char_at(line, pos + 1);
            const bool open = ch == '(' || ch == '[';
            const bool close = ch == ')' || ch == ']' || (ch == '/' && next == ')');
            if (open || close) {
                const long length = ((ch == '(' && next == '/') || ch == '/') ? 2 : 1;
                long left = 0, right = 0;
                if (open) {
                    ++depth;
                    left = blank_before_paren(line, pos, first_start, first_end);
                } else {
                    if (depth > 0) --depth;
                    right = closing_space(line, pos, length, output.end);
                }
                delimiter_end = pos + length - 1;
                flush_punctuation(&output, line, pos);
                trim_ascii_spaces(&output.text);
                push_spaces(&output.text, left);
                append_chars(&output.text, slice_chars(line, pos, pos + length));
                push_spaces(&output.text, right);
                output.cursor = pos + length < output.end ? pos + length : output.end;
                while (output.cursor < output.end && char_at(line, output.cursor) == ' ') ++output.cursor;
            }
        }
        if (ch == ',' || ch == ';' || ch == '%') {
            flush_punctuation(&output, line, pos);
            trim_ascii_spaces(&output.text);
            array_push(&output.text, ch);
            if (ch != '%') array_push(&output.text, ' ');
            output.cursor = pos + 1;
            while (output.cursor < output.end && char_at(line, output.cursor) == ' ') ++output.cursor;
            while (output.end > output.cursor && char_at(line, output.end - 1) == ' ') --output.end;
            if (output.cursor >= output.end) trim_ascii_spaces(&output.text);
        }
        if (keyword_at(line, pos, ".not.")) {
            flush_punctuation(&output, line, pos);
            trim_ascii_spaces(&output.text);
            append_chars(&output.text, slice_chars(line, pos, pos + 5));
            array_push(&output.text, ' ');
            output.cursor = pos + 5 < output.end ? pos + 5 : output.end;
            while (output.cursor < output.end && char_at(line, output.cursor) == ' ') ++output.cursor;
        }
        if (ch == '=' && !relational_at_equals(line, pos)) {
            flush_punctuation(&output, line, pos);
            trim_ascii_spaces(&output.text);
            const long eq = (long)output.text.len;
            array_push(&output.text, '=');
            output.cursor = pos + 1;
            while (output.cursor < output.end && char_at(line, output.cursor) == ' ') ++output.cursor;
            if (pos + 1 >= line.length) {
                *error = "assignment at the end of a line";
                array_free(&equals);
                array_free(&output.text);
                return output.text;
            }
            if (!depth || char_at(line, pos + 1) == '>') array_push(&equals, eq);
        }
    }
    flush_punctuation(&output, line, output.end);
    if (!equals.len) {
        array_free(&equals);
        return output.text;
    }

    FortranFormatU32 result = {0};
    const FortranFormatChars spaced = u32_view(&output.text);
    long previous = 0;
    for (size_t i = 0; i < equals.len; ++i) {
        const long eq = equals.items[i];
        if (eq < previous) continue;
        append_chars(&result, slice_chars(spaced, previous, eq));
        trim_ascii_spaces(&result);
        const bool pointer = char_at(spaced, eq + 1) == '>';
        array_push(&result, ' ');
        array_push(&result, '=');
        if (pointer) array_push(&result, '>');
        array_push(&result, ' ');
        previous = skip_ascii_spaces(spaced, eq + 1 + pointer);
    }
    append_chars(&result, slice_chars(spaced, previous, spaced.length));
    array_free(&equals);
    array_free(&output.text);
    return result;
}

static bool access_statement(FortranFormatChars text, const char *word) {
    const long start = skip_space(text, 0);
    if (!keyword_at(text, start, word)) return false;
    const long separator = skip_space(text, start + (long)strlen(word));
    return char_at(text, separator) == ':' && char_at(text, separator + 1) == ':';
}

bool fortran_format_declaration_spacing(FortranFormatChars text) {
    if (access_statement(text, "public") || access_statement(text, "private")) return true;
    const long start = skip_ascii_spaces(text, 0);
    static const char *const names[] = {"integer", "logical", "character", "real", "complex", "type"};
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
        if (!keyword_at(text, start, names[i])) continue;
        for (long j = start + (long)strlen(names[i]); j < text.length; ++j) {
            if (char_at(text, j) != '\n') return true;
        }
    }
    return false;
}

static bool use_tail(FortranFormatChars text, long module, long end) {
    if (!fortran_format_word(char_at(text, module))) return false;
    const long name_end = skip_word(text, module);
    if (name_end == end || name_end == text.length) return true;
    if (char_at(text, name_end) != ',') return false;
    for (long i = name_end; i < end; ++i) if (char_at(text, i) == '\n') return false;
    for (long i = name_end + 2; i + 2 < end; ++i) {
        if (char_at(text, i) == '=' && char_at(text, i + 1) == '>') return true;
    }
    const long only = skip_space(text, name_end + 1);
    if (!keyword_at(text, only, "only")) return false;
    const long colon = skip_space(text, only + 4);
    return char_at(text, colon) == ':' && colon + 1 < end;
}

bool fortran_format_use_statement(FortranFormatChars text) {
    const long first = skip_space(text, 0);
    if (!keyword_at(text, first, "use")) return false;
    const long end = text.length - (char_at(text, text.length - 1) == '\n');
    const long after = first + 3;
    if (fortran_format_space(char_at(text, after)) && use_tail(text, skip_space(text, after), end)) return true;
    const bool attrs = char_at(text, after) == ',';
    if (!attrs && !(char_at(text, after) == ':' && char_at(text, after + 1) == ':')) return false;
    for (long i = attrs ? after + 2 : after; i + 1 < text.length; ++i) {
        if (attrs && char_at(text, i) == '\n') break;
        if (char_at(text, i) == ':' && char_at(text, i + 1) == ':' &&
            use_tail(text, skip_space(text, i + 2), end)) return true;
        if (!attrs) break;
    }
    return false;
}

static bool namelist_statement(FortranFormatChars text) {
    const long start = skip_space(text, 0);
    if (!keyword_at(text, start, "namelist")) return false;
    int slashes = 0;
    for (long i = start + 8; i < text.length && char_at(text, i) != '\n'; ++i) {
        if (char_at(text, i) == '/' && ++slashes == 2) return true;
    }
    return false;
}

static bool data_statement(FortranFormatChars text) {
    const long start = skip_space(text, 0);
    return keyword_at(text, start, "data") && fortran_format_space(char_at(text, start + 4)) &&
           fortran_format_word(char_at(text, skip_space(text, start + 4)));
}

static bool string_open(FortranFormatChars text) {
    const uint32_t first = char_at(text, 0);
    return first == '\'' || first == '"' || first == '!' || fortran_format_fypp_open(text, 0);
}

static void rewrite_label(FortranFormatU32 *buffer) {
    static const FortranFormatShape scopes[] = {FORTRAN_SHAPE_IF_THEN, FORTRAN_SHAPE_DO, FORTRAN_SHAPE_BLOCK};
    for (size_t i = 0; i < sizeof(scopes) / sizeof(scopes[0]); ++i) {
        const FortranFormatChars text = u32_view(buffer);
        if (!fortran_format_statement_shape(text, scopes[i])) continue;
        const long first = skip_space(text, 0);
        if (!fortran_format_word(char_at(text, first))) continue;
        const long colon = skip_space(text, skip_word(text, first));
        if (char_at(text, colon) != ':') continue;
        FortranFormatU32 result = {0};
        append_chars(&result, slice_chars(text, first, back_space(text, colon)));
        array_push(&result, ':');
        array_push(&result, ' ');
        append_chars(&result, slice_chars(text, skip_space(text, colon + 1), back_space(text, text.length)));
        array_free(buffer);
        *buffer = result;
    }
}

static void rewrite_use_only(FortranFormatU32 *buffer) {
    const FortranFormatChars text = u32_view(buffer);
    if (!fortran_format_use_statement(text)) return;
    FortranFormatU32 result = {0};
    for (long i = 0; i < text.length;) {
        if (keyword_at(text, i, "only")) {
            const long colon = skip_space(text, i + 4);
            if (char_at(text, colon) == ':') {
                append_chars(&result, slice_chars(text, i, i + 4));
                array_push(&result, ':');
                array_push(&result, ' ');
                i = skip_space(text, colon + 1);
                continue;
            }
        }
        array_push(&result, char_at(text, i));
        ++i;
    }
    array_free(buffer);
    *buffer = result;
}

FortranFormatU32 fortran_format_space_statement(FortranFormatChars text) {
    FortranFormatLines parts = {0};
    array_push(&parts, (FortranFormatU32){0});
    FortranFormatScan scan = {.text = text, .stop_at_comment = true, .skip_strings = true, .fypp = true};
    long previous = -1, pos;
    uint32_t ch;
    while (fortran_format_scan_next(&scan, &pos, &ch)) {
        if (pos > previous + 1) {
            FortranFormatU32 literal = {0};
            const FortranFormatChars gap = slice_chars(text, previous + 1, pos);
            append_chars(&literal, slice_chars(gap, skip_space(gap, 0), back_space(gap, gap.length)));
            array_push(&parts, literal);
            array_push(&parts, (FortranFormatU32){0});
        }
        FortranFormatU32 *current = &parts.items[parts.len - 1];
        array_push(current, ch);
        previous = pos;
    }
    if (previous + 1 < text.length) {
        FortranFormatU32 tail = {0};
        append_chars(&tail, slice_chars(text, previous + 1, text.length));
        array_push(&parts, tail);
    }

    const bool namelist = namelist_statement(text);
    if (namelist || !data_statement(text)) {
        const int first = namelist ? FORTRAN_SPACE_NAMELIST : FORTRAN_SPACE_RELATIONAL;
        const int last = namelist ? FORTRAN_SPACE_NAMELIST : FORTRAN_SPACE_PRINT_READ;
        for (int mode = first; mode <= last; ++mode) {
            for (size_t i = 0; i < parts.len; ++i) {
                FortranFormatU32 *part = &parts.items[i];
                if (string_open(u32_view(part))) continue;
                FortranFormatU32 spaced = fortran_format_operator_spacing(u32_view(part), (FortranFormatSpacing)mode);
                array_free(part);
                *part = spaced;
            }
        }
    }
    FortranFormatU32 result = {0};
    for (size_t i = 0; i < parts.len; ++i) append_chars(&result, u32_view(&parts.items[i]));
    fortran_format_lines_free(&parts);
    rewrite_label(&result);
    rewrite_use_only(&result);
    return result;
}

void fortran_format_space_end(FortranFormatU32 *buffer, bool fypp) {
    const FortranFormatChars text = u32_view(buffer);
    const long start = skip_space(text, 0);
    if (!keyword_at(text, start, "end")) return;
    const long word = skip_space(text, start + 3);
    static const char *const names[] = {"if", "do", "select", "associate", "block", "subroutine",
        "function", "module", "submodule", "type", "program", "interface", "enum", "where", "forall"};
    bool known = false;
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
        if (keyword_at(text, word, names[i])) {
            known = true;
            break;
        }
    }
    if (!known) return;
    const int count = fypp ? FORTRAN_SCOPE_COUNT : FORTRAN_FYPP_START;
    for (int i = 0; i < count; ++i) {
        if (!scope_rules[i].close(text)) continue;
        FortranFormatU32 result = {0};
        append_chars(&result, slice_chars(text, start, start + 3));
        array_push(&result, ' ');
        append_chars(&result, slice_chars(text, word, text.length));
        array_free(buffer);
        *buffer = result;
        return;
    }
}

// Two layout passes over the logical lines.
typedef struct FormatPass {
    bool indent_pass, same_line, skip_blank, disabled;
    int special_indent, error_line;
    long step, width;
    FortranFormatIndent indent;
    FortranFormatBreaks requested;
    size_t index;
    FortranFormatU32 text;
} FormatPass;

typedef struct PassStatement {
    FortranFormatLines original, comments, amps;
    FortranFormatBreaks offsets, amp_spacing, manual;
    ARRAY(bool) special;
    FortranFormatU32 label;
} PassStatement;

static void free_pass_statement(PassStatement *statement) {
    fortran_format_lines_free(&statement->original);
    fortran_format_lines_free(&statement->comments);
    fortran_format_lines_free(&statement->amps);
    array_free(&statement->offsets);
    array_free(&statement->amp_spacing);
    array_free(&statement->manual);
    array_free(&statement->special);
    array_free(&statement->label);
}

static FortranFormatChars line_at(const void *context, size_t index) {
    const FortranFormatLines *lines = context;
    return u32_view(&lines->items[index]);
}

static FortranFormatU32 copy_chars(FortranFormatChars text) {
    FortranFormatU32 out = {0};
    append_chars(&out, text);
    return out;
}

static void replace_chars(FortranFormatU32 *text, FortranFormatU32 replacement) {
    array_free(text);
    *text = replacement;
}

static bool all_space(FortranFormatChars text) { return skip_space(text, 0) == text.length; }

static FortranFormatChars strip_space(FortranFormatChars text) {
    return slice_chars(text, skip_space(text, 0), back_space(text, text.length));
}

static long back_ascii_space(FortranFormatChars text) {
    long end = text.length;
    while (char_at(text, end - 1) == ' ') --end;
    return end;
}

static long label_end(FortranFormatChars text, long start) {
    long end = start;
    while (verify_digit(char_at(text, end))) ++end;
    return end;
}

static void blank_label(FortranFormatU32 *line, long width) {
    const FortranFormatChars text = u32_view(line);
    const long first = skip_space(text, 0), end = label_end(text, first);
    if (first == end) return;
    FortranFormatU32 out = {0};
    push_spaces(&out, width);
    append_chars(&out, slice_chars(text, end, text.length));
    replace_chars(line, out);
}

static FortranFormatChars statement_label(FortranFormatChars text) {
    const long first = skip_space(text, 0);
    return slice_chars(text, first, label_end(text, first));
}

static bool strip_omp(FortranFormatU32 *line) {
    const FortranFormatChars text = u32_view(line);
    const long first = skip_space(text, 0);
    if (!keyword_at(text, first, "!$ ")) return false;
    FortranFormatU32 out = {0};
    push_spaces(&out, 3);
    append_chars(&out, slice_chars(text, first + 3, text.length));
    replace_chars(line, out);
    return true;
}

static long skip_amps(FortranFormatChars text, long first) {
    while (char_at(text, first) == '&') ++first;
    return first;
}

static FortranFormatLines split_physical(FortranFormatChars text) {
    FortranFormatLines lines = {0};
    for (long i = 0; i < text.length;) {
        FortranFormatU32 line = {0};
        while (i < text.length) {
            const uint32_t c = char_at(text, i++);
            if (c == '\t') push_spaces(&line, 8);
            else array_push(&line, c);
            if (c == '\n') break;
        }
        array_push(&lines, line);
    }
    return lines;
}

static const char *inspect_indents(const FortranFormatLines *raw, FormatPass *pass, long *first) {
    FortranFormatReader *reader = fortran_format_reader_new(raw->len, !pass->indent_pass, line_at, raw);
    const char *error;
    long previous = 0;
    *first = -1;
    for (;;) {
        FortranFormatLogicalLine line = {0};
        error = fortran_format_reader_next(reader, &line, &pass->error_line);
        if (error || !line.lines.len) {
            fortran_format_logical_line_free(&line);
            break;
        }
        const FortranFormatChars label = statement_label(u32_view(&line.joined));
        if (label.length) {
            blank_label(&line.joined, label.length);
            blank_label(&line.lines.items[0], label.length);
        }
        const FortranFormatChars joined = u32_view(&line.joined);
        const long offset = skip_ascii_spaces(u32_view(&line.lines.items[0]), 0);
        if (*first == -1 && !all_space(joined)) *first = offset;
        const bool flat = previous == offset && (scope_if(joined) || scope_do(joined));
        array_push(&pass->requested, flat ? 0 : pass->step);
        previous = offset;
        fortran_format_logical_line_free(&line);
    }
    fortran_format_reader_free(reader);
    return error;
}

static long comment_spacing(FortranFormatChars line, FortranFormatChars comment) {
    if (all_space(comment)) return 0;
    // The original pass discards every exact occurrence before measuring trailing blanks.
    FortranFormatU32 code = {0};
    long first = 0;
    for (long i = 0; i + comment.length <= line.length;) {
        const FortranFormatChars word = slice_chars(line, i, i + comment.length);
        if (memcmp(word.data, comment.data, (size_t)comment.length * sizeof(uint32_t)) == 0) {
            append_chars(&code, slice_chars(line, first, i));
            first = i + comment.length;
            i = first;
        } else {
            ++i;
        }
    }
    append_chars(&code, slice_chars(line, first, line.length));
    const FortranFormatChars rest = u32_view(&code);
    long without_nl = rest.length;
    while (char_at(rest, without_nl - 1) == '\n') --without_nl;
    const long spacing = without_nl - back_space(rest, rest.length);
    array_free(&code);
    return spacing;
}

static void emit_comment_lines(const FortranFormatLogicalLine *line, FortranFormatLines *out) {
    for (size_t i = 0; i < line->lines.len && i < line->comments.len; ++i) {
        const FortranFormatChars physical = line_at(&line->lines, i);
        if (all_space(physical)) continue;
        const FortranFormatChars comment = line_at(&line->comments, i);
        FortranFormatU32 text = {0};
        push_spaces(&text, comment_spacing(physical, comment));
        append_chars(&text, strip_space(comment));
        array_push(out, text);
    }
}

static bool manual_alignment(const FortranFormatLines *lines) {
    for (size_t i = 0; i < lines->len; ++i) {
        const FortranFormatChars line = line_at(lines, i);
        const long amp = skip_space(line, 0);
        if (char_at(line, amp) == '&') {
            const long next = skip_space(line, amp + 1);
            if (next < line.length && !fortran_format_space(char_at(line, next)) && char_at(line, next) != '*') return true;
        }
    }
    return false;
}

static bool any_comment(const FortranFormatLines *comments) {
    for (size_t i = 0; i < comments->len; ++i) if (comments->items[i].len) return true;
    return false;
}

static const char *prepare_continuations(FortranFormatLines *lines, PassStatement *part, bool align) {
    for (size_t i = 0; i < lines->len; ++i) {
        const FortranFormatChars line = line_at(lines, i);
        if (!align) {
            const long offset = skip_amps(line, skip_ascii_spaces(line, 0));
            const long base = i ? part->manual.items[0] : offset;
            array_push(&part->manual, i ? offset - base : offset);
        }
        const long first = skip_space(line, 0);
        FortranFormatU32 amp = {0};
        if (char_at(line, first) == '&') {
            append_chars(&amp, slice_chars(line, first, skip_space(line, first + 1)));
            const FortranFormatChars previous = line_at(lines, i ? i - 1 : lines->len - 1);
            long sep = -1;
            for (long j = 0; j < previous.length; ++j) {
                if (!fortran_format_linebreak_amp(previous, j)) continue;
                sep = j - back_space(previous, j);
                break;
            }
            if (sep < 0) {
                array_free(&amp);
                return "bad continuation line format";
            }
            array_push(&part->amp_spacing, sep);
        } else if (i) {
            array_push(&part->amp_spacing, 1);
        }
        array_push(&part->amps, amp);
    }
    if (!align && part->manual.len) part->manual.items[0] = 0;
    for (size_t i = 0; i < lines->len; ++i) {
        if (part->special.items[i]) continue;
        const FortranFormatChars text = line_at(lines, i);
        long end = back_ascii_space(text);
        const long first = skip_amps(text, skip_ascii_spaces(text, 0));
        while (end > first && char_at(text, end - 1) == '&') --end;
        replace_chars(&lines->items[i], copy_chars(slice_chars(text, first, end)));
    }
    return NULL;
}

static const char *rewrite_whitespace(FortranFormatLogicalLine *line, const PassStatement *part, bool auto_format) {
    FortranFormatU32 formatted = {0};
    if (auto_format) {
        const char *error = NULL;
        FortranFormatU32 blank = fortran_format_operator_spacing(u32_view(&line->joined), FORTRAN_SPACE_REMOVE_EXTRA);
        FortranFormatU32 punctuation = fortran_format_punctuation(u32_view(&blank), &error);
        array_free(&blank);
        if (error) return error;
        fortran_format_space_end(&punctuation, false);
        formatted = fortran_format_space_statement(u32_view(&punctuation));
        array_free(&punctuation);
    } else {
        formatted = copy_chars(u32_view(&line->joined));
    }
    FortranFormatBreaks breaks = fortran_format_find_breaks(line->lines.len, true, line_at, &line->lines);
    FortranFormatLines split = {0};
    const char *error = fortran_format_split_breaks(u32_view(&line->joined), u32_view(&formatted), &breaks,
        part->amp_spacing.items, part->amp_spacing.len, &split);
    array_free(&breaks);
    array_free(&formatted);
    if (error) {
        fortran_format_lines_free(&split);
        return error;
    }
    fortran_format_lines_free(&line->lines);
    line->lines = split;
    for (size_t i = 0; i < split.len && i < part->comments.len; ++i) {
        FortranFormatU32 *physical = &split.items[i];
        FortranFormatChars comment = line_at(&part->comments, i);
        const FortranFormatChars text = u32_view(physical);
        const bool more = i + 1 < split.len;
        if (more && all_space(text) && i < part->special.len && !part->special.items[i]) {
            comment = slice_chars(comment, skip_space(comment, 0), comment.length);
        }
        const bool newline = more || char_at(text, back_space(text, text.length) - 1) != ';';
        trim_ascii_spaces(physical);
        append_chars(physical, comment);
        if (newline) array_push(physical, '\n');
    }
    return NULL;
}

static void pass_emit_text(void *context, FortranFormatChars text) { append_chars(context, text); }
static void pass_emit_spaces(void *context, long count) { push_spaces(context, count); }

static const char *format_statement(FormatPass *pass, FortranFormatLogicalLine *line, PassStatement *part) {
    ++pass->index;
    const size_t count = line->lines.len;
    for (size_t i = 0; i < count; ++i) {
        const FortranFormatChars physical = line_at(&line->lines, i);
        const FortranFormatU32 copy = copy_chars(physical);
        array_push(&part->original, copy);
        const long offset = pass->special_indent == 3 ? skip_amps(physical, skip_ascii_spaces(physical, 0)) : 0;
        array_push(&part->offsets, offset);
    }
    emit_comment_lines(line, &part->comments);
    bool auto_format = !pass->disabled;
    for (size_t i = 0; i < part->comments.len; ++i) {
        const FortranFormatChars comment = line_at(&part->comments, i);
        if (keyword_at(comment, skip_space(comment, 0), "!&")) auto_format = false;
    }
    const bool align = auto_format && !manual_alignment(&line->lines);
    if (count == 1) {
        const FortranFormatChars text = strip_space(line_at(&line->lines, 0));
        const bool disable = keyword_at(text, 0, "!&<"), enable = keyword_at(text, 0, "!&>");
        if ((disable && pass->disabled) || (enable && !pass->disabled)) {
            return "wrong usage of formatting-specific directives '&', '!&', '!&<' or '!&>'";
        }
        if (disable || enable) pass->disabled = disable;
    }

    const bool omp = strip_omp(&line->joined);
    if (omp) for (size_t i = 0; i < count; ++i) strip_omp(&line->lines.items[i]);
    part->label = copy_chars(statement_label(u32_view(&line->joined)));
    if (part->label.len) {
        blank_label(&line->joined, (long)part->label.len);
        blank_label(&line->lines.items[0], (long)part->label.len);
        if (!omp) replace_chars(&part->original.items[0], copy_chars(line_at(&line->lines, 0)));
    }
    for (size_t i = 0; i < count; ++i) {
        const FortranFormatChars physical = line_at(&line->lines, i);
        const long first = skip_space(physical, 0);
        const bool special = (i > 0 && part->special.items[0]) || keyword_at(physical, first, "!!") ||
            ((!pass->indent_pass || i > 0) && fortran_format_fypp_line(physical, first));
        array_push(&part->special, special);
    }
    const bool empty = all_space(u32_view(&line->joined));
    const bool comment = any_comment(&line->comments);
    if (part->special.items[0]) pass->special_indent = 3;
    if (empty) {
        if (comment && char_at(line_at(&line->lines, 0), 0) == ' ' && pass->special_indent == 0) pass->special_indent = 2;
        if (!comment && pass->skip_blank) return NULL;
        for (size_t i = 0; i < count; ++i) {
            if (part->special.items[i]) continue;
            FortranFormatU32 *physical = &line->lines.items[i];
            const FortranFormatChars text = u32_view(physical);
            replace_chars(physical, copy_chars(slice_chars(text, skip_ascii_spaces(text, 0), back_ascii_space(text))));
        }
        if (pass->special_indent == 2) {
            for (size_t i = 0; i < count; ++i) part->offsets.items[i] = fortran_format_current_indent(&pass->indent);
        } else if (pass->special_indent == 0) {
            pass->special_indent = 1;
        }
    } else {
        const char *error = prepare_continuations(&line->lines, part, align);
        if (error) return error;
        const FortranFormatChars joined = u32_view(&line->joined);
        replace_chars(&line->joined, copy_chars(slice_chars(joined, skip_ascii_spaces(joined, 0), back_ascii_space(joined))));
        if (!pass->indent_pass) {
            error = rewrite_whitespace(line, part, auto_format);
            if (error) return error;
        }
        const size_t physical_count = line->lines.len;
        if (pass->special_indent != 3) {
            array_resize(&part->offsets, physical_count);
            if (align) {
                const FortranFormatChars statement = u32_view(&line->joined);
                error = fortran_format_align(line_at, &line->lines, physical_count,
                    fortran_format_declaration_spacing(statement), fortran_format_use_statement(statement),
                    pass->step, part->offsets.items);
                if (error) return error;
            } else {
                if (physical_count > part->manual.len) return "internal: continuation indents";
                for (size_t i = 0; i < physical_count; ++i) part->offsets.items[i] = part->manual.items[i];
            }
            const long step = pass->index < pass->requested.len ? pass->requested.items[pass->index] : 0;
            fortran_format_apply_indent(&pass->indent, u32_view(&line->joined), line_at, &line->lines,
                                       physical_count, step, part->offsets.items);
        }
        for (size_t i = 0; i < physical_count; ++i) {
            if (i >= part->amps.len) return "internal: continuation lines";
            if (!part->amps.items[i].len) continue;
            if (i >= part->offsets.len) return "internal: continuation lines";
            --part->offsets.items[i];
            const FortranFormatChars text = line_at(&line->lines, i);
            FortranFormatU32 result = copy_chars(line_at(&part->amps, i));
            append_chars(&result, slice_chars(text, skip_space(text, 0), text.length));
            replace_chars(&line->lines.items[i], result);
        }
    }

    bool special = false;
    for (size_t i = 0; i < part->special.len; ++i) special = special || part->special.items[i];
    if (special) {
        for (size_t i = 0; i < line->lines.len; ++i) {
            if (i >= part->special.len || i >= part->offsets.len) return "internal: special lines";
            if (!part->special.items[i]) continue;
            const FortranFormatChars text = line_at(&line->lines, i);
            part->offsets.items[i] = skip_ascii_spaces(text, 0);
            replace_chars(&line->lines.items[i], copy_chars(slice_chars(text, part->offsets.items[i], text.length)));
        }
    }
    static const FortranFormatEmitOps emit_ops = {pass_emit_text, pass_emit_spaces};
    for (size_t i = 0; i < line->lines.len && i < part->offsets.len && i < count; ++i) {
        FortranFormatU32 *physical = &line->lines.items[i];
        if (physical->len && fortran_format_space(physical->items[physical->len - 1])) {
            physical->len = (size_t)back_space(u32_view(physical), (long)physical->len);
            array_push(physical, '\n');
        }
        const long column = pass->special_indent != 1 ? part->offsets.items[i] : pass->same_line;
        fortran_format_render_line(u32_view(physical), line_at(&part->original, i),
            i ? (FortranFormatChars){0} : u32_view(&part->label), column, pass->width, omp, &emit_ops, &pass->text);
    }
    const FortranFormatChars joined = u32_view(&line->joined);
    pass->same_line = char_at(joined, back_space(joined, joined.length) - 1) == ';';
    if (pass->indent_pass) pass->special_indent = pass->same_line ? 1 : 0;
    pass->skip_blank = all_space(joined) && !comment && !omp && !part->label.len;
    return NULL;
}

static const char *run_pass(FortranFormatChars input, FormatPass *pass) {
    FortranFormatLines raw = split_physical(input);
    long first;
    const char *error = inspect_indents(&raw, pass, &first);
    if (!error) {
        fortran_format_indent_init(&pass->indent, first, pass->step);
        FortranFormatReader *reader = fortran_format_reader_new(raw.len, !pass->indent_pass, line_at, &raw);
        for (;;) {
            FortranFormatLogicalLine line = {0};
            error = fortran_format_reader_next(reader, &line, &pass->error_line);
            if (error || !line.lines.len) {
                fortran_format_logical_line_free(&line);
                break;
            }
            PassStatement statement = {0};
            error = format_statement(pass, &line, &statement);
            if (error && (strcmp(error, "internal: continuation indents") == 0 ||
                          strcmp(error, "failed at finding line break position") == 0 ||
                          strcmp(error, "unbalanced continuation lines") == 0 ||
                          strcmp(error, "assignment at the end of a line") == 0 ||
                          strcmp(error, "found more than one assignment in the same Fortran line") == 0 ||
                          strcmp(error, "internal: empty continuation stack") == 0)) pass->error_line = 0;
            free_pass_statement(&statement);
            fortran_format_logical_line_free(&line);
            if (error) break;
        }
        fortran_format_reader_free(reader);
        fortran_format_indent_free(&pass->indent);
    }
    fortran_format_lines_free(&raw);
    array_free(&pass->requested);
    return error;
}

static void append_codepoint(void *context, uint32_t value) {
    FortranFormatU32 *text = context;
    array_push(text, value);
}

static uint32_t output_codepoint(const void *context, size_t index) {
    const FortranFormatU32 *text = context;
    return text->items[index];
}

FortranFormatResult fortran_format(StrView input, const FortranFormatOptions *options) {
    const FortranFormatOptions defaults = {132, 3, false};
    if (!options) options = &defaults;
    FortranFormatResult result = {0};
    FortranFormatU32 original = {0};
    const FortranFormatInputStatus status =
        fortran_format_prepare(input, options->fixed_form, append_codepoint, &original);
    const long width = options->width == 0 ? 1024 : options->width;
    FormatPass spacing = {.special_indent = 3, .step = options->indent, .width = width};
    FormatPass indent = {.indent_pass = true, .step = options->indent, .width = width};
    const char *error = status.error;
    if (error) {
        result.error_line = status.line;
    } else if ((error = run_pass(u32_view(&original), &spacing))) {
        result.error_line = spacing.error_line;
    } else if ((error = run_pass(u32_view(&spacing.text), &indent))) {
        result.error_line = indent.error_line;
    }
    if (error) result.error = str_from_cstr(error);
#ifndef FORTRANFMT_NO_SELFCHECK
    if (!error) result.error = fortran_format_verify(u32_view(&original), u32_view(&indent.text), &result.error_line);
#endif
    result.ok = !result.error.len;
    result.text = result.ok ? fortran_format_encode(indent.text.len, output_codepoint, &indent.text) : str_from(input);
    array_free(&original);
    array_free(&spacing.text);
    array_free(&indent.text);
    return result;
}

void fortran_format_result_free(FortranFormatResult *result) {
    str_free(&result->text);
    str_free(&result->error);
}
