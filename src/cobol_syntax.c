// COBOL line structure: see cobol_syntax.h.
#include "cobol_syntax.h"

#include <ctype.h>
#include <string.h>

// Sorted for binary search and the order used by completion.
static const char *const keywords[] = {
    "ACCEPT", "ACCESS", "ADD", "ADDRESS", "ADVANCING", "AFTER", "ALL", "ALLOCATE", "ALPHABETIC",
    "ALPHABETIC-LOWER", "ALPHABETIC-UPPER", "ALPHANUMERIC", "ALSO", "ALTER", "ALTERNATE", "AND", "ANY", "ARE",
    "ARGUMENT-NUMBER", "ARGUMENT-VALUE", "AS", "ASCENDING", "ASSIGN", "AT", "AUTHOR", "BASED", "BEFORE",
    "BINARY", "BINARY-C-LONG", "BINARY-CHAR", "BINARY-DOUBLE", "BINARY-LONG", "BINARY-SHORT", "BLANK", "BLOCK",
    "BY", "CALL", "CANCEL", "CD", "CHARACTER", "CHARACTERS", "CLASS", "CLOSE", "COMMA", "COMMAND-LINE",
    "COMMIT", "COMMON", "COMMUNICATION", "COMP", "COMP-1", "COMP-2", "COMP-3", "COMP-4", "COMP-5", "COMP-6",
    "COMP-X", "COMPUTATIONAL", "COMPUTATIONAL-1", "COMPUTATIONAL-2", "COMPUTATIONAL-3", "COMPUTATIONAL-4",
    "COMPUTATIONAL-5", "COMPUTATIONAL-X", "COMPUTE", "CONFIGURATION", "CONSOLE", "CONSTANT", "CONTAINS",
    "CONTENT", "CONTINUE", "CONVERTING", "COPY", "CORR", "CORRESPONDING", "COUNT", "CRT", "CURRENCY", "CURSOR",
    "DATA", "DATE-COMPILED", "DATE-WRITTEN", "DEBUGGING", "DECIMAL-POINT", "DECLARATIVES", "DELETE",
    "DELIMITED", "DEPENDING", "DESCENDING", "DISPLAY", "DIVIDE", "DIVISION", "DOWN", "DUPLICATES", "DYNAMIC",
    "ELSE", "END", "END-ACCEPT", "END-ADD", "END-CALL", "END-COMPUTE", "END-DELETE", "END-DISPLAY",
    "END-DIVIDE", "END-EVALUATE", "END-IF", "END-MULTIPLY", "END-OF-PAGE", "END-PERFORM", "END-READ",
    "END-RETURN", "END-REWRITE", "END-SEARCH", "END-START", "END-STRING", "END-SUBTRACT", "END-UNSTRING",
    "END-WRITE", "ENTRY", "ENTRY-CONVENTION", "ENVIRONMENT", "ENVIRONMENT-NAME", "ENVIRONMENT-VALUE", "EOP",
    "EQUAL", "EQUALS", "ERROR", "EVALUATE", "EXCEPTION", "EXCEPTION-OBJECT", "EXIT", "EXTEND", "EXTERNAL",
    "FALSE", "FD", "FILE", "FILE-CONTROL", "FILLER", "FIRST", "FLOAT-DECIMAL-16", "FLOAT-DECIMAL-34",
    "FLOAT-LONG", "FLOAT-SHORT", "FOR", "FREE", "FROM", "FUNCTION", "FUNCTION-ID", "FUNCTION-POINTER",
    "GENERATE", "GIVING", "GLOBAL", "GO", "GOBACK", "GREATER", "HIGH-VALUE", "HIGH-VALUES", "I-O",
    "I-O-CONTROL", "ID", "IDENTIFICATION", "IF", "IN", "INDEX", "INDEXED", "INDICATE", "INITIAL", "INITIALIZE",
    "INITIALIZED", "INPUT", "INPUT-OUTPUT", "INSPECT", "INSTALLATION", "INTO", "INVALID", "INVOKE", "IS",
    "JUST", "JUSTIFIED", "KEY", "LABEL", "LEADING", "LEFT", "LENGTH", "LESS", "LINE", "LINES", "LINKAGE",
    "LOCAL-STORAGE", "LOCALE", "LOCK", "LOW-VALUE", "LOW-VALUES", "MERGE", "MODE", "MOVE", "MULTIPLY",
    "NATIONAL", "NEGATIVE", "NEXT", "NO", "NOT", "NULL", "NULLS", "NUMERIC", "OBJECT-COMPUTER", "OCCURS", "OF",
    "OMITTED", "ON", "OPEN", "OPTIONAL", "OR", "ORGANIZATION", "OTHER", "OUTPUT", "OVERFLOW", "PACKED-DECIMAL",
    "PAGE", "PERFORM", "PIC", "PICTURE", "POINTER", "POSITIVE", "PROCEDURE", "PROCEED", "PROGRAM", "PROGRAM-ID",
    "PROGRAM-POINTER", "QUOTE", "QUOTES", "RAISE", "RAISING", "RANDOM", "RD", "READ", "READY", "RECORD",
    "RECORDS", "RECURSIVE", "REDEFINES", "REFERENCE", "RELATIVE", "RELEASE", "REMAINDER", "RENAMES", "REPLACE",
    "REPLACING", "REPORT", "REPOSITORY", "RESET", "RESUME", "RETURN", "RETURN-CODE", "RETURNING", "REWRITE",
    "RIGHT", "ROLLBACK", "ROUNDED", "RUN", "SCREEN", "SD", "SEARCH", "SECTION", "SECURITY", "SELECT", "SELF",
    "SENTENCE", "SEPARATE", "SEQUENTIAL", "SET", "SIGN", "SIGNED", "SIZE", "SORT", "SOURCE-COMPUTER", "SPACE",
    "SPACES", "SPECIAL-NAMES", "STANDARD", "START", "STATIC", "STATUS", "STOP", "STRING", "SUBTRACT", "SUPER",
    "SYMBOLIC", "SYNC", "SYNCHRONIZED", "SYSERR", "SYSIN", "SYSOUT", "TALLY", "TALLYING", "TEST", "THAN",
    "THEN", "THROUGH", "THRU", "TIMES", "TO", "TRACE", "TRAILING", "TRUE", "TYPEDEF", "UNLOCK", "UNSIGNED",
    "UNSTRING", "UNTIL", "UP", "UPON", "USAGE", "USE", "USING", "VALUE", "VALUES", "VARYING", "WAIT", "WHEN",
    "WHEN-COMPILED", "WITH", "WORKING-STORAGE", "WRITE", "ZERO", "ZEROES", "ZEROS",
};

const char *const *cobol_keywords(size_t *count) {
    *count = sizeof(keywords) / sizeof(*keywords);
    return keywords;
}

static StrView trimmed(StrView text) {
    if (!text.len) return text;
    size_t first = 0, end = text.len;
    while (first < end && isspace((unsigned char)text.ptr[first])) first++;
    while (end > first && isspace((unsigned char)text.ptr[end - 1])) end--;
    return sv_sub(text, first, end - first);
}

Str cobol_upper(StrView text) {
    Str out = str_from(text);
    for (size_t i = 0; i < out.len; i++) out.ptr[i] = (char)toupper((unsigned char)out.ptr[i]);
    return out;
}

bool cobol_word_char(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
}

bool cobol_is_keyword(StrView word) {
    Str upper = cobol_upper(word);
    size_t left = 0, right = sizeof(keywords) / sizeof(*keywords);
    bool found = false;
    while (left < right) {
        const size_t mid = left + (right - left) / 2;
        const int cmp = sv_cmp(str_view(&upper), sv_from_cstr(keywords[mid]));
        if (cmp == 0) {
            found = true;
            break;
        }
        if (cmp < 0) right = mid;
        else left = mid + 1;
    }
    str_free(&upper);
    return found;
}

static bool all_digits(StrView text) {
    if (!text.len) return false;
    for (size_t i = 0; i < text.len; i++) {
        if (!isdigit((unsigned char)text.ptr[i])) return false;
    }
    return true;
}

// A directive changes the format starting with the next line.
static bool directive_format(StrView line, CobolSourceFormat *format) {
    Str upper = cobol_upper(line);
    const StrView text = str_view(&upper);
    size_t at = sv_find(text, SV_LIT(">>SOURCE"), 0);
    if (at == SV_NPOS && sv_find(text, SV_LIT("$SET"), 0) != SV_NPOS)
        at = sv_find(text, SV_LIT("SOURCEFORMAT"), 0);
    if (at == SV_NPOS) {
        str_free(&upper);
        return false;
    }
    const StrView rest = sv_tail(text, at);
    const bool free_format = sv_find(rest, SV_LIT("FREE"), 0) != SV_NPOS;
    const bool fixed_format = !free_format && sv_find(rest, SV_LIT("FIXED"), 0) != SV_NPOS;
    if (free_format || fixed_format) *format = free_format ? COBOL_FORMAT_FREE : COBOL_FORMAT_FIXED;
    str_free(&upper);
    return free_format || fixed_format;
}

static bool looks_free(StrView line) {
    const StrView text = trimmed(line);
    if (!text.len || sv_starts_with(text, SV_LIT("*>")) || sv_starts_with(text, SV_LIT(">>"))) return false;
    const StrView area = sv_sub(line, 0, 6);
    const StrView sequence = trimmed(area);
    if (!sequence.len || sv_find_char(line, '\t', 0) < 6) return false;
    // A populated sequence area followed by an indicator still reads as fixed format.
    if (area.len == 6 && sv_find_char(area, ' ', 0) == SV_NPOS &&
        (line.len == 6 || strchr(" */-Dd", line.ptr[6]) != NULL)) return false;
    return !all_digits(sequence);
}

static int floating_comment(StrView line, int from) {
    char quote = 0;
    for (size_t i = (size_t)from; i < line.len; i++) {
        const char c = line.ptr[i];
        if (quote) {
            if (c == quote) quote = 0; // A doubled quote reopens on the next character.
        } else if (c == '"' || c == '\'') {
            quote = c;
        } else if (c == '*' && i + 1 < line.len && line.ptr[i + 1] == '>') {
            return (int)i;
        }
    }
    return -1;
}

void cobol_line_formats(const StrView *lines, size_t count, CobolSourceFormat *formats) {
    CobolSourceFormat current = COBOL_FORMAT_FIXED;
    for (size_t i = 0; i < count; i++) {
        CobolSourceFormat directive;
        if (directive_format(lines[i], &directive)) break;
        if (looks_free(lines[i])) {
            current = COBOL_FORMAT_FREE;
            break;
        }
    }
    for (size_t i = 0; i < count; i++) {
        formats[i] = current;
        directive_format(lines[i], &current);
    }
}

static size_t skip_indent(StrView line) {
    size_t first = 0;
    while (first < line.len && (line.ptr[first] == ' ' || line.ptr[first] == '\t')) first++;
    return first;
}

CobolLineInfo cobol_classify_line(StrView line, CobolSourceFormat format) {
    CobolLineInfo info = {.comment_start = -1};
    if (!line.len) return info;
    const int len = (int)line.len;
    const size_t first = skip_indent(line);
    if (sv_starts_with(sv_tail(line, first), SV_LIT(">>"))) {
        info.directive = true;
        info.code_start = (int)first;
        info.comment_start = floating_comment(line, info.code_start);
        info.code_end = info.comment_start >= 0 ? info.comment_start : len;
        return info;
    }
    if (format == COBOL_FORMAT_FIXED) {
        if (len <= 6) {
            info.code_start = info.code_end = len;
            return info;
        }
        const char indicator = line.ptr[6];
        if (indicator == '*' || indicator == '/') {
            info.comment_line = true;
            info.comment_start = info.code_start = info.code_end = 6;
            return info;
        }
        info.continuation = indicator == '-';
        info.code_start = indicator == '>' || indicator == '$' ? 6 : 7;
    }
    info.comment_start = floating_comment(line, info.code_start);
    info.code_end = info.comment_start >= 0 ? info.comment_start : len;
    const StrView code = trimmed(sv_sub(line, (size_t)info.code_start, (size_t)(info.code_end - info.code_start)));
    info.comment_line = !code.len && info.comment_start >= 0;
    info.directive = sv_starts_with(code, SV_LIT(">>")) ||
                     (code.len > 1 && code.ptr[0] == '$' && isalpha((unsigned char)code.ptr[1]));
    return info;
}

bool cobol_doc_comment_text(StrView line, StrView *text) {
    size_t at = skip_indent(line);
    if (at == line.len) return false;
    if (!sv_starts_with(sv_tail(line, at), SV_LIT("*>>"))) {
        if (!sv_starts_with(sv_tail(line, 6), SV_LIT("*>>"))) return false;
        at = 6;
    }
    StrView rest = sv_tail(line, at + 3);
    if (rest.len && rest.ptr[0] == ' ') rest = sv_tail(rest, 1);
    while (rest.len) {
        const char c = rest.ptr[rest.len - 1];
        if (c != ' ' && c != '\t' && c != '\r') break;
        rest.len--;
    }
    if (text) *text = rest;
    return true;
}
