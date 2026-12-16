// SQLite's tokenizer (src/tokenize.c) and keyword table
// (tool/mkkeywordhash.c), ported: see sql_parse.h.
#include "sql_lex.h"

typedef struct Keyword {
    const char *word;
    SqlTokenKind type;
} Keyword;

// mkkeywordhash.c's table for a default build (no ORDERED_SET_AGGREGATES:
// WITHIN is an identifier), sorted for binary search.
static const Keyword kKeywords[] = {
    {"ABORT", SQL_TOK_ABORT},
    {"ACTION", SQL_TOK_ACTION},
    {"ADD", SQL_TOK_ADD},
    {"AFTER", SQL_TOK_AFTER},
    {"ALL", SQL_TOK_ALL},
    {"ALTER", SQL_TOK_ALTER},
    {"ALWAYS", SQL_TOK_ALWAYS},
    {"ANALYZE", SQL_TOK_ANALYZE},
    {"AND", SQL_TOK_AND},
    {"AS", SQL_TOK_AS},
    {"ASC", SQL_TOK_ASC},
    {"ATTACH", SQL_TOK_ATTACH},
    {"AUTOINCREMENT", SQL_TOK_AUTOINCR},
    {"BEFORE", SQL_TOK_BEFORE},
    {"BEGIN", SQL_TOK_BEGIN},
    {"BETWEEN", SQL_TOK_BETWEEN},
    {"BY", SQL_TOK_BY},
    {"CASCADE", SQL_TOK_CASCADE},
    {"CASE", SQL_TOK_CASE},
    {"CAST", SQL_TOK_CAST},
    {"CHECK", SQL_TOK_CHECK},
    {"COLLATE", SQL_TOK_COLLATE},
    {"COLUMN", SQL_TOK_COLUMN_KW},
    {"COMMIT", SQL_TOK_COMMIT},
    {"CONFLICT", SQL_TOK_CONFLICT},
    {"CONSTRAINT", SQL_TOK_CONSTRAINT},
    {"CREATE", SQL_TOK_CREATE},
    {"CROSS", SQL_TOK_JOIN_KW},
    {"CURRENT", SQL_TOK_CURRENT},
    {"CURRENT_DATE", SQL_TOK_CTIME_KW},
    {"CURRENT_TIME", SQL_TOK_CTIME_KW},
    {"CURRENT_TIMESTAMP", SQL_TOK_CTIME_KW},
    {"DATABASE", SQL_TOK_DATABASE},
    {"DEFAULT", SQL_TOK_DEFAULT},
    {"DEFERRABLE", SQL_TOK_DEFERRABLE},
    {"DEFERRED", SQL_TOK_DEFERRED},
    {"DELETE", SQL_TOK_DELETE},
    {"DESC", SQL_TOK_DESC},
    {"DETACH", SQL_TOK_DETACH},
    {"DISTINCT", SQL_TOK_DISTINCT},
    {"DO", SQL_TOK_DO},
    {"DROP", SQL_TOK_DROP},
    {"EACH", SQL_TOK_EACH},
    {"ELSE", SQL_TOK_ELSE},
    {"END", SQL_TOK_END},
    {"ESCAPE", SQL_TOK_ESCAPE},
    {"EXCEPT", SQL_TOK_EXCEPT},
    {"EXCLUDE", SQL_TOK_EXCLUDE},
    {"EXCLUSIVE", SQL_TOK_EXCLUSIVE},
    {"EXISTS", SQL_TOK_EXISTS},
    {"EXPLAIN", SQL_TOK_EXPLAIN},
    {"FAIL", SQL_TOK_FAIL},
    {"FILTER", SQL_TOK_FILTER},
    {"FIRST", SQL_TOK_FIRST},
    {"FOLLOWING", SQL_TOK_FOLLOWING},
    {"FOR", SQL_TOK_FOR},
    {"FOREIGN", SQL_TOK_FOREIGN},
    {"FROM", SQL_TOK_FROM},
    {"FULL", SQL_TOK_JOIN_KW},
    {"GENERATED", SQL_TOK_GENERATED},
    {"GLOB", SQL_TOK_LIKE_KW},
    {"GROUP", SQL_TOK_GROUP},
    {"GROUPS", SQL_TOK_GROUPS},
    {"HAVING", SQL_TOK_HAVING},
    {"IF", SQL_TOK_IF},
    {"IGNORE", SQL_TOK_IGNORE},
    {"IMMEDIATE", SQL_TOK_IMMEDIATE},
    {"IN", SQL_TOK_IN},
    {"INDEX", SQL_TOK_INDEX},
    {"INDEXED", SQL_TOK_INDEXED},
    {"INITIALLY", SQL_TOK_INITIALLY},
    {"INNER", SQL_TOK_JOIN_KW},
    {"INSERT", SQL_TOK_INSERT},
    {"INSTEAD", SQL_TOK_INSTEAD},
    {"INTERSECT", SQL_TOK_INTERSECT},
    {"INTO", SQL_TOK_INTO},
    {"IS", SQL_TOK_IS},
    {"ISNULL", SQL_TOK_IS_NULL},
    {"JOIN", SQL_TOK_JOIN},
    {"KEY", SQL_TOK_KEY},
    {"LAST", SQL_TOK_LAST},
    {"LEFT", SQL_TOK_JOIN_KW},
    {"LIKE", SQL_TOK_LIKE_KW},
    {"LIMIT", SQL_TOK_LIMIT},
    {"MATCH", SQL_TOK_MATCH},
    {"MATERIALIZED", SQL_TOK_MATERIALIZED},
    {"NATURAL", SQL_TOK_JOIN_KW},
    {"NO", SQL_TOK_NO},
    {"NOT", SQL_TOK_NOT},
    {"NOTHING", SQL_TOK_NOTHING},
    {"NOTNULL", SQL_TOK_NOT_NULL},
    {"NULL", SQL_TOK_NULL},
    {"NULLS", SQL_TOK_NULLS},
    {"OF", SQL_TOK_OF},
    {"OFFSET", SQL_TOK_OFFSET},
    {"ON", SQL_TOK_ON},
    {"OR", SQL_TOK_OR},
    {"ORDER", SQL_TOK_ORDER},
    {"OTHERS", SQL_TOK_OTHERS},
    {"OUTER", SQL_TOK_JOIN_KW},
    {"OVER", SQL_TOK_OVER},
    {"PARTITION", SQL_TOK_PARTITION},
    {"PLAN", SQL_TOK_PLAN},
    {"PRAGMA", SQL_TOK_PRAGMA},
    {"PRECEDING", SQL_TOK_PRECEDING},
    {"PRIMARY", SQL_TOK_PRIMARY},
    {"QUERY", SQL_TOK_QUERY},
    {"RAISE", SQL_TOK_RAISE},
    {"RANGE", SQL_TOK_RANGE},
    {"RECURSIVE", SQL_TOK_RECURSIVE},
    {"REFERENCES", SQL_TOK_REFERENCES},
    {"REGEXP", SQL_TOK_LIKE_KW},
    {"REINDEX", SQL_TOK_REINDEX},
    {"RELEASE", SQL_TOK_RELEASE},
    {"RENAME", SQL_TOK_RENAME},
    {"REPLACE", SQL_TOK_REPLACE},
    {"RESTRICT", SQL_TOK_RESTRICT},
    {"RETURNING", SQL_TOK_RETURNING},
    {"RIGHT", SQL_TOK_JOIN_KW},
    {"ROLLBACK", SQL_TOK_ROLLBACK},
    {"ROW", SQL_TOK_ROW},
    {"ROWS", SQL_TOK_ROWS},
    {"SAVEPOINT", SQL_TOK_SAVEPOINT},
    {"SELECT", SQL_TOK_SELECT},
    {"SET", SQL_TOK_SET},
    {"TABLE", SQL_TOK_TABLE},
    {"TEMP", SQL_TOK_TEMP},
    {"TEMPORARY", SQL_TOK_TEMP},
    {"THEN", SQL_TOK_THEN},
    {"TIES", SQL_TOK_TIES},
    {"TO", SQL_TOK_TO},
    {"TRANSACTION", SQL_TOK_TRANSACTION},
    {"TRIGGER", SQL_TOK_TRIGGER},
    {"UNBOUNDED", SQL_TOK_UNBOUNDED},
    {"UNION", SQL_TOK_UNION},
    {"UNIQUE", SQL_TOK_UNIQUE},
    {"UPDATE", SQL_TOK_UPDATE},
    {"USING", SQL_TOK_USING},
    {"VACUUM", SQL_TOK_VACUUM},
    {"VALUES", SQL_TOK_VALUES},
    {"VIEW", SQL_TOK_VIEW},
    {"VIRTUAL", SQL_TOK_VIRTUAL},
    {"WHEN", SQL_TOK_WHEN},
    {"WHERE", SQL_TOK_WHERE},
    {"WINDOW", SQL_TOK_WINDOW},
    {"WITH", SQL_TOK_WITH},
    {"WITHOUT", SQL_TOK_WITHOUT},
};

// tokenize.c's aiClass for ASCII.
enum CharClass {
    CC_X = 0, CC_KYWD0 = 1, CC_KYWD = 2, CC_DIGIT = 3, CC_DOLLAR = 4, CC_VARALPHA = 5, CC_VARNUM = 6,
    CC_SPACE = 7, CC_QUOTE = 8, CC_QUOTE2 = 9, CC_PIPE = 10, CC_MINUS = 11, CC_LT = 12, CC_GT = 13,
    CC_EQ = 14, CC_BANG = 15, CC_SLASH = 16, CC_LP = 17, CC_RP = 18, CC_SEMI = 19, CC_PLUS = 20,
    CC_STAR = 21, CC_PERCENT = 22, CC_COMMA = 23, CC_AND = 24, CC_TILDA = 25, CC_DOT = 26, CC_ID = 27,
    CC_ILLEGAL = 28, CC_NUL = 29, CC_BOM = 30,
};

static const unsigned char kClass[128] = {
    29, 28, 28, 28, 28, 28, 28, 28, 28, 7,  7,  28, 7,  7,  28, 28,  //
    28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28,  //
    7,  15, 8,  5,  4,  22, 24, 8,  17, 18, 21, 20, 23, 11, 26, 16,  //
    3,  3,  3,  3,  3,  3,  3,  3,  3,  3,  5,  19, 12, 14, 13, 6,   //
    5,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,   //
    1,  1,  1,  1,  1,  1,  1,  1,  0,  2,  2,  9,  28, 28, 28, 2,   //
    8,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,   //
    1,  1,  1,  1,  1,  1,  1,  1,  0,  2,  2,  28, 10, 28, 25, 28,  //
};

static unsigned char ClassOf(unsigned char c) {
    if (c < 128) return kClass[c];
    return c == 0xEF ? CC_BOM : CC_ID;
}

// sqlite3Isspace: 0x09-0x0d and space.
static bool IsSpace(unsigned char c) { return c == ' ' || (c >= 0x09 && c <= 0x0d); }
static bool IsDigit(unsigned char c) { return c >= '0' && c <= '9'; }
static bool IsXDigit(unsigned char c) { return IsDigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
// IdChar(): alphanumerics, '_', '$' and every byte >= 0x80.
static bool IdChar(unsigned char c) {
    return c >= 0x80 || IsDigit(c) || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '$';
}

// Reads the byte at i, 0 past the end (the C code reads up to a NUL).
static unsigned char byte_at(StrView text, size_t i) {
    return i < text.len ? (unsigned char)text.ptr[i] : 0;
}

/** @brief sqlite3GetToken: the length of the token at the start of `z`, and its type. */
static size_t GetToken(StrView text, size_t p, SqlTokenKind *type) {
    const unsigned char c0 = byte_at(text, p);
    if (p >= text.len) {
        *type = SQL_TOK_EOF;
        return 0;
    }
    size_t i = 0;
    switch (ClassOf(c0)) {
        case CC_SPACE:
            for (i = 1; IsSpace(byte_at(text, p + i)); i++) {
            }
            *type = SQL_TOK_SPACE;
            return i;
        case CC_MINUS:
            if (byte_at(text, p + 1) == '-') {
                for (i = 2; p + i < text.len && byte_at(text, p + i) != '\n'; i++) {
                }
                *type = SQL_TOK_COMMENT;
                return i;
            }
            if (byte_at(text, p + 1) == '>') {
                *type = SQL_TOK_PTR;
                return 2 + (byte_at(text, p + 2) == '>' ? 1 : 0);
            }
            *type = SQL_TOK_MINUS;
            return 1;
        case CC_LP: *type = SQL_TOK_LP; return 1;
        case CC_RP: *type = SQL_TOK_RP; return 1;
        case CC_SEMI: *type = SQL_TOK_SEMI; return 1;
        case CC_PLUS: *type = SQL_TOK_PLUS; return 1;
        case CC_STAR: *type = SQL_TOK_STAR; return 1;
        case CC_SLASH: {
            if (byte_at(text, p + 1) != '*' || p + 2 >= text.len) {
                *type = SQL_TOK_SLASH;
                return 1;
            }
            unsigned char c = byte_at(text, p + 2);
            for (i = 3; (c != '*' || byte_at(text, p + i) != '/') && p + i < text.len; i++) c = byte_at(text, p + i);
            if (p + i < text.len) i++;
            *type = SQL_TOK_COMMENT;
            return i;
        }
        case CC_PERCENT: *type = SQL_TOK_REM; return 1;
        case CC_EQ: *type = SQL_TOK_EQ; return 1 + (byte_at(text, p + 1) == '=' ? 1 : 0);
        case CC_LT: {
            const unsigned char c = byte_at(text, p + 1);
            if (c == '=') { *type = SQL_TOK_LE; return 2; }
            if (c == '>') { *type = SQL_TOK_NE; return 2; }
            if (c == '<') { *type = SQL_TOK_LSHIFT; return 2; }
            *type = SQL_TOK_LT;
            return 1;
        }
        case CC_GT: {
            const unsigned char c = byte_at(text, p + 1);
            if (c == '=') { *type = SQL_TOK_GE; return 2; }
            if (c == '>') { *type = SQL_TOK_RSHIFT; return 2; }
            *type = SQL_TOK_GT;
            return 1;
        }
        case CC_BANG:
            if (byte_at(text, p + 1) != '=') { *type = SQL_TOK_ILLEGAL; return 1; }
            *type = SQL_TOK_NE;
            return 2;
        case CC_PIPE:
            if (byte_at(text, p + 1) != '|') { *type = SQL_TOK_BIT_OR; return 1; }
            *type = SQL_TOK_CONCAT;
            return 2;
        case CC_COMMA: *type = SQL_TOK_COMMA; return 1;
        case CC_AND: *type = SQL_TOK_BIT_AND; return 1;
        case CC_TILDA: *type = SQL_TOK_BIT_NOT; return 1;
        case CC_QUOTE: {
            const unsigned char delim = c0;
            unsigned char c = 0;
            for (i = 1; p + i < text.len; i++) {
                c = byte_at(text, p + i);
                if (c == delim) {
                    if (byte_at(text, p + i + 1) == delim) {
                        i++;
                    } else {
                        break;
                    }
                }
            }
            if (p + i >= text.len) {
                *type = SQL_TOK_ILLEGAL;
                return i;
            }
            *type = c == '\'' ? SQL_TOK_STRING : SQL_TOK_ID;
            return i + 1;
        }
        case CC_DOT:
        case CC_DIGIT: {
            if (c0 == '.' && !IsDigit(byte_at(text, p + 1))) {
                *type = SQL_TOK_DOT;
                return 1;
            }
            *type = SQL_TOK_INTEGER;
            if (c0 == '0' && (byte_at(text, p + 1) == 'x' || byte_at(text, p + 1) == 'X') && IsXDigit(byte_at(text, p + 2))) {
                for (i = 3;; i++) {
                    if (!IsXDigit(byte_at(text, p + i))) {
                        if (byte_at(text, p + i) == '_') {
                            *type = SQL_TOK_QNUMBER;
                        } else {
                            break;
                        }
                    }
                }
            } else {
                for (i = 0;; i++) {
                    if (!IsDigit(byte_at(text, p + i))) {
                        if (byte_at(text, p + i) == '_') {
                            *type = SQL_TOK_QNUMBER;
                        } else {
                            break;
                        }
                    }
                }
                if (byte_at(text, p + i) == '.') {
                    if (*type == SQL_TOK_INTEGER) *type = SQL_TOK_FLOAT;
                    for (i++;; i++) {
                        if (!IsDigit(byte_at(text, p + i))) {
                            if (byte_at(text, p + i) == '_') {
                                *type = SQL_TOK_QNUMBER;
                            } else {
                                break;
                            }
                        }
                    }
                }
                if ((byte_at(text, p + i) == 'e' || byte_at(text, p + i) == 'E') &&
                    (IsDigit(byte_at(text, p + i + 1)) ||
                     ((byte_at(text, p + i + 1) == '+' || byte_at(text, p + i + 1) == '-') && IsDigit(byte_at(text, p + i + 2))))) {
                    if (*type == SQL_TOK_INTEGER) *type = SQL_TOK_FLOAT;
                    for (i += 2;; i++) {
                        if (!IsDigit(byte_at(text, p + i))) {
                            if (byte_at(text, p + i) == '_') {
                                *type = SQL_TOK_QNUMBER;
                            } else {
                                break;
                            }
                        }
                    }
                }
            }
            while (IdChar(byte_at(text, p + i))) {
                *type = SQL_TOK_ILLEGAL;
                i++;
            }
            return i;
        }
        case CC_QUOTE2: {
            unsigned char c = c0;
            for (i = 1; c != ']' && p + i < text.len; i++) c = byte_at(text, p + i);
            *type = c == ']' ? SQL_TOK_ID : SQL_TOK_ILLEGAL;
            return i;
        }
        case CC_VARNUM:
            *type = SQL_TOK_VARIABLE;
            for (i = 1; IsDigit(byte_at(text, p + i)); i++) {
            }
            return i;
        case CC_DOLLAR:
        case CC_VARALPHA: {
            size_t n = 0;
            *type = SQL_TOK_VARIABLE;
            for (i = 1; p + i < text.len; i++) {
                const unsigned char c = byte_at(text, p + i);
                if (IdChar(c)) {
                    n++;
                } else if (c == '(' && n > 0) {
                    unsigned char d = 0;
                    do {
                        i++;
                        d = byte_at(text, p + i);
                    } while (p + i < text.len && !IsSpace(d) && d != ')');
                    if (d == ')') {
                        i++;
                    } else {
                        *type = SQL_TOK_ILLEGAL;
                    }
                    break;
                } else if (c == ':' && byte_at(text, p + i + 1) == ':') {
                    i++;
                } else {
                    break;
                }
            }
            if (n == 0) *type = SQL_TOK_ILLEGAL;
            return i;
        }
        case CC_KYWD0: {
            if (ClassOf(byte_at(text, p + 1)) > CC_KYWD) {
                i = 1;
                break;
            }
            for (i = 2; ClassOf(byte_at(text, p + i)) <= CC_KYWD && p + i < text.len; i++) {
            }
            if (IdChar(byte_at(text, p + i))) {
                i++;
                break;
            }
            *type = sql_keyword_type(sv_sub(text, p, i));
            return i;
        }
        case CC_X:
            if (byte_at(text, p + 1) == '\'') {
                *type = SQL_TOK_BLOB;
                for (i = 2; IsXDigit(byte_at(text, p + i)); i++) {
                }
                if (byte_at(text, p + i) != '\'' || i % 2) {
                    *type = SQL_TOK_ILLEGAL;
                    while (p + i < text.len && byte_at(text, p + i) != '\'') i++;
                }
                if (p + i < text.len) i++;
                return i;
            }
            i = 1;
            break;
        case CC_KYWD:
        case CC_ID:
            i = 1;
            break;
        case CC_BOM:
            if (byte_at(text, p + 1) == 0xbb && byte_at(text, p + 2) == 0xbf) {
                *type = SQL_TOK_SPACE;
                return 3;
            }
            i = 1;
            break;
        case CC_NUL:
            *type = SQL_TOK_ILLEGAL;
            return 1;  // tokenize.c stops at a NUL; one byte keeps us moving
        default:
            *type = SQL_TOK_ILLEGAL;
            return 1;
    }
    while (IdChar(byte_at(text, p + i))) i++;
    *type = SQL_TOK_ID;
    return i;
}

/** @brief tokenize.c's getToken(): the next non-space, non-comment token's type, folded to ID where it would be. */
static SqlTokenKind PeekFolded(StrView text, size_t p) {
    SqlTokenKind t = SQL_TOK_SPACE;
    while (true) {
        const size_t n = GetToken(text, p, &t);
        if (t != SQL_TOK_SPACE && t != SQL_TOK_COMMENT) break;
        p += n;
        if (n == 0) break;
    }
    if (t == SQL_TOK_ID || t == SQL_TOK_STRING || t == SQL_TOK_JOIN_KW || t == SQL_TOK_WINDOW ||
        t == SQL_TOK_OVER || sql_is_fallback(t)) {
        return SQL_TOK_ID;
    }
    return t;
}

bool sql_is_fallback(SqlTokenKind t) {
    switch (t) {
        case SQL_TOK_ABORT: case SQL_TOK_ACTION: case SQL_TOK_AFTER: case SQL_TOK_ANALYZE: case SQL_TOK_ASC:
        case SQL_TOK_ATTACH: case SQL_TOK_BEFORE: case SQL_TOK_BEGIN: case SQL_TOK_BY: case SQL_TOK_CASCADE:
        case SQL_TOK_CAST: case SQL_TOK_COLUMN_KW: case SQL_TOK_CONFLICT: case SQL_TOK_DATABASE:
        case SQL_TOK_DEFERRED: case SQL_TOK_DESC: case SQL_TOK_DETACH: case SQL_TOK_DO: case SQL_TOK_EACH:
        case SQL_TOK_END: case SQL_TOK_EXCLUSIVE: case SQL_TOK_EXPLAIN: case SQL_TOK_FAIL: case SQL_TOK_FOR:
        case SQL_TOK_IGNORE: case SQL_TOK_IMMEDIATE: case SQL_TOK_INITIALLY: case SQL_TOK_INSTEAD:
        case SQL_TOK_LIKE_KW: case SQL_TOK_MATCH: case SQL_TOK_NO: case SQL_TOK_PLAN: case SQL_TOK_QUERY:
        case SQL_TOK_KEY: case SQL_TOK_OF: case SQL_TOK_OFFSET: case SQL_TOK_PRAGMA: case SQL_TOK_RAISE:
        case SQL_TOK_RECURSIVE: case SQL_TOK_RELEASE: case SQL_TOK_REPLACE: case SQL_TOK_RESTRICT:
        case SQL_TOK_ROW: case SQL_TOK_ROWS: case SQL_TOK_ROLLBACK: case SQL_TOK_SAVEPOINT: case SQL_TOK_TEMP:
        case SQL_TOK_TRIGGER: case SQL_TOK_VACUUM: case SQL_TOK_VIEW: case SQL_TOK_VIRTUAL: case SQL_TOK_WITH:
        case SQL_TOK_WITHOUT: case SQL_TOK_NULLS: case SQL_TOK_FIRST: case SQL_TOK_LAST:
        case SQL_TOK_CURRENT: case SQL_TOK_FOLLOWING: case SQL_TOK_PARTITION: case SQL_TOK_PRECEDING:
        case SQL_TOK_RANGE: case SQL_TOK_UNBOUNDED: case SQL_TOK_EXCLUDE: case SQL_TOK_GROUPS:
        case SQL_TOK_OTHERS: case SQL_TOK_TIES: case SQL_TOK_GENERATED: case SQL_TOK_ALWAYS:
        case SQL_TOK_MATERIALIZED: case SQL_TOK_REINDEX: case SQL_TOK_RENAME: case SQL_TOK_CTIME_KW:
        case SQL_TOK_IF:
            return true;
        default:
            return false;
    }
}


SqlTokenKind sql_keyword_type(StrView word) {
    if (word.len < 2 || word.len > 17) return SQL_TOK_ID;
    char upper[17];
    for (size_t i = 0; i < word.len; ++i) {
        const char c = word.ptr[i];
        upper[i] = c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c;
    }
    const StrView key = sv_make(upper, word.len);
    size_t first = 0, end = sizeof(kKeywords) / sizeof(kKeywords[0]);
    while (first < end) {
        const size_t mid = first + (end - first) / 2;
        const int cmp = sv_cmp(sv_from_cstr(kKeywords[mid].word), key);
        if (cmp == 0) return kKeywords[mid].type;
        if (cmp < 0) first = mid + 1;
        else end = mid;
    }
    return SQL_TOK_ID;
}

const char *sql_keyword_at(size_t index) {
    return index < sizeof(kKeywords) / sizeof(kKeywords[0]) ? kKeywords[index].word : NULL;
}

bool sql_lex_next(SqlLexer *lexer, SqlLexToken *token) {
    if (lexer->ended) return false;
    const StrView text = lexer->text;
    size_t p = lexer->pos;
    while (p < text.len) {
        SqlTokenKind t = SQL_TOK_EOF;
        size_t n = GetToken(text, p, &t);
        if (n == 0) n = 1;
        if (p + n > text.len) n = text.len - p;
        if (t == SQL_TOK_WINDOW) {
            // analyzeWindowKeyword: WINDOW only before `name AS`.
            size_t q = p + n;
            SqlTokenKind a = SQL_TOK_SPACE;
            while (true) {
                const size_t m = GetToken(text, q, &a);
                if (a != SQL_TOK_SPACE && a != SQL_TOK_COMMENT) {
                    q += m;
                    break;
                }
                q += m;
                if (m == 0) break;
            }
            const bool name = a == SQL_TOK_ID || a == SQL_TOK_STRING || a == SQL_TOK_JOIN_KW ||
                              a == SQL_TOK_WINDOW || a == SQL_TOK_OVER || sql_is_fallback(a);
            if (!name || PeekFolded(text, q) != SQL_TOK_AS) t = SQL_TOK_ID;
        } else if (t == SQL_TOK_OVER) {
            const SqlTokenKind next = PeekFolded(text, p + n);
            if (!(lexer->last == SQL_TOK_RP && (next == SQL_TOK_LP || next == SQL_TOK_ID))) t = SQL_TOK_ID;
        } else if (t == SQL_TOK_FILTER) {
            if (!(lexer->last == SQL_TOK_RP && PeekFolded(text, p + n) == SQL_TOK_LP)) t = SQL_TOK_ID;
        }
        lexer->pos = p + n;
        if (t != SQL_TOK_SPACE) {
            *token = (SqlLexToken){t, (int)p, (int)n};
            if (t != SQL_TOK_COMMENT) lexer->last = t;
            return true;
        }
        p += n;
    }
    *token = (SqlLexToken){SQL_TOK_EOF, (int)text.len, 0};
    lexer->ended = true;
    return true;
}

void sql_dequote(Str *out, StrView raw) {
    if (!raw.len) return;
    const char quote = raw.ptr[0];
    if (quote == '[') {
        const size_t end = raw.len >= 2 && raw.ptr[raw.len - 1] == ']' ? raw.len - 1 : raw.len;
        str_append(out, sv_sub(raw, 1, end - 1));
    } else if (quote == '"' || quote == '\'' || quote == '`') {
        for (size_t i = 1; i < raw.len; ++i) {
            if (raw.ptr[i] == quote) {
                if (i + 1 == raw.len || raw.ptr[i + 1] != quote) break;
                ++i;
            }
            str_push(out, raw.ptr[i]);
        }
    } else {
        str_append(out, raw);
    }
}

void sql_upper(Str *out, StrView text) {
    str_reserve(out, out->len + text.len);
    for (size_t i = 0; i < text.len; ++i) {
        const char c = text.ptr[i];
        str_push(out, c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c);
    }
}

void sql_build_line_index(StrView text, SqlLineStarts *starts) {
    array_clear(starts);
    array_push(starts, 0);
    for (size_t i = 0; i < text.len; ++i) {
        if (text.ptr[i] == '\n') array_push(starts, (int)(i + 1));
    }
}

void sql_copy_line_index(SqlLineStarts *out, const SqlLineStarts *starts) {
    if (out == starts) return;
    array_reserve(out, starts->len);
    out->len = starts->len;
    if (starts->len) memcpy(out->items, starts->items, starts->len * sizeof(*starts->items));
}

void sql_byte_range(const SqlLineStarts *starts, int first, int end, SqlByteRange *out) {
    const int line = sql_line_for_offset(starts->items, starts->len, first);
    const int end_line = sql_line_for_offset(starts->items, starts->len, end);
    if (line < 0 || end_line < 0) {
        *out = (SqlByteRange){0};
        return;
    }
    *out = (SqlByteRange){line, first - starts->items[line], end_line, end - starts->items[end_line]};
}

int sql_line_for_offset(const int *starts, size_t count, int offset) {
    size_t first = 0, end = count;
    while (first < end) {
        const size_t mid = first + (end - first) / 2;
        if (starts[mid] <= offset) first = mid + 1;
        else end = mid;
    }
    return (int)first - 1;
}

int sql_line_start(const int *starts, size_t count, int size, int line) {
    if (line < 0) return 0;
    return (size_t)line < count ? starts[line] : size;
}

int sql_line_offset(const int *starts, size_t count, int size, int line, int col) {
    if (line < 0) return 0;
    if ((size_t)line >= count) return size;
    const int start = starts[line];
    const int end = (size_t)line + 1 < count ? starts[line + 1] - 1 : size;
    if (col <= 0) return start;
    return col > end - start ? end : start + col;
}
