// The Lua 5.4 parser behind mep-lua-lsp: see lua_parse.h. The structure
// follows Lua's llex.c and lparser.c function for function (the names are
// theirs), so a reader can hold the two side by side; what is added is the
// tree, the name resolution and the recovery after an error.
//
// Errors unwind with longjmp, as Lua's own luaD_throw does: a lexical error
// back to the scanner loop (which turns it into a TK_LEXERR token), a parse
// error back to the statement being parsed (lp_guarded, which skips to the
// next statement). Nothing jumped over owns memory: the tree and every list
// the parser keeps while it works live in the result's arena, and the
// parser's own stacks are freed once, at the end.
#include "lua_parse.h"

#include <errno.h>
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---- tokens (llex.h's RESERVED, in its order) ------------------------------

enum {
    TK_AND = 256, TK_BREAK, TK_DO, TK_ELSE, TK_ELSEIF, TK_END, TK_FALSE, TK_FOR, TK_FUNCTION, TK_GOTO, TK_IF,
    TK_IN, TK_LOCAL, TK_NIL, TK_NOT, TK_OR, TK_REPEAT, TK_RETURN, TK_THEN, TK_TRUE, TK_UNTIL, TK_WHILE,
    TK_IDIV, TK_CONCAT, TK_DOTS, TK_EQ, TK_GE, TK_LE, TK_NE, TK_SHL, TK_SHR, TK_DBCOLON, TK_EOS,
    TK_FLT, TK_INT, TK_NAME, TK_STRING,
    TK_LEXERR,  // mep's: a lexical error, raised when the parser reaches it
};
enum { kFirstReserved = 256, kNumReserved = TK_WHILE - TK_AND + 1, kEOZ = -1 };

static const char *const kTokens[] = {
    "and", "break", "do", "else", "elseif", "end", "false", "for", "function", "goto", "if", "in", "local", "nil",
    "not", "or", "repeat", "return", "then", "true", "until", "while", "//", "..", "...", "==", ">=", "<=", "~=",
    "<<", ">>", "::", "<eof>", "<number>", "<integer>", "<name>", "<string>",
};

static bool l_isalpha(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
static bool l_isdigit(int c) { return c >= '0' && c <= '9'; }
static bool l_isalnum(int c) { return l_isalpha(c) || l_isdigit(c); }
static bool l_isxdigit(int c) { return l_isdigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
static bool l_isspace(int c) { return c == ' ' || (c >= '\t' && c <= '\r'); }
static bool l_isprint(int c) { return c >= 32 && c < 127; }
static int hex_value(int c) { return l_isdigit(c) ? c - '0' : (c | 0x20) - 'a' + 10; }

// Appends luaX_token2str's text for `token`.
static void token2str(Str *out, int token) {
    if (token < kFirstReserved) {
        if (token >= 0 && l_isprint(token)) {
            str_appendf(out, "'%c'", (char)token);
        } else {
            str_appendf(out, "'<\\%d>'", token);
        }
        return;
    }
    const char *s = kTokens[token - kFirstReserved];
    if (token < TK_EOS) {
        str_appendf(out, "'%s'", s);
    } else {
        str_append_cstr(out, s);
    }
}

// ---- arena lists ------------------------------------------------------------

// Grows an arena-backed list (the old storage stays in the arena until it is freed).
static void *lp_grow(Arena *ar, void *items, size_t *cap, size_t need, size_t elem) {
    if (need <= *cap) return items;
    size_t nc = *cap ? *cap * 2 : 4;
    while (nc < need) nc *= 2;
    void *n = arena_alloc(ar, xmul(nc, elem));
    if (items) memcpy(n, items, *cap * elem);
    *cap = nc;
    return n;
}
#define LP_PUSH(ar, a, v) \
    ((a)->items = lp_grow((ar), (a)->items, &(a)->cap, (a)->len + 1, sizeof *(a)->items), (a)->items[(a)->len++] = (v))

static StrView lp_dup(Arena *ar, const char *p, size_t n) { return sv_make(arena_strndup(ar, p, n), n); }

// ---- the token stream ----------------------------------------------------------

typedef struct Token {
    int type;
    int start, end;      // byte range in the source
    int line;            // line where it starts
    int end_line;        // the scanner's line once it has read the token (ls->linenumber)
    StrView near_text;   // NAME/STRING/numbers: how the scanner's buffer shows it
    StrView value;       // NAME: the name; STRING: the value
    // TK_LEXERR
    StrView err;
    int err_line;
} Token;

typedef ARRAY(Token) TokenList;

// ---- luaO_str2num -----------------------------------------------------------

static bool str2int(StrView s) {
    size_t i = 0;
    while (i < s.len && l_isspace((unsigned char)s.ptr[i])) i++;
    bool neg = false;
    if (i < s.len && s.ptr[i] == '-') {
        neg = true;
        i++;
    } else if (i < s.len && s.ptr[i] == '+') {
        i++;
    }
    bool empty = true;
    if (i + 1 < s.len && s.ptr[i] == '0' && (s.ptr[i + 1] == 'x' || s.ptr[i + 1] == 'X')) {
        i += 2;
        while (i < s.len && l_isxdigit((unsigned char)s.ptr[i])) {
            i++;
            empty = false;
        }
    } else {
        const uint64_t maxby10 = (uint64_t)INT64_MAX / 10;
        const uint64_t maxlastd = (uint64_t)INT64_MAX % 10;
        uint64_t a = 0;
        while (i < s.len && l_isdigit((unsigned char)s.ptr[i])) {
            const uint64_t d = (uint64_t)(s.ptr[i] - '0');
            if (a >= maxby10 && (a > maxby10 || d > maxlastd + (neg ? 1 : 0))) return false;
            a = a * 10 + d;
            i++;
            empty = false;
        }
    }
    while (i < s.len && l_isspace((unsigned char)s.ptr[i])) i++;
    return !empty && i == s.len;
}

// `s` is NUL-terminated at s.len (and holds no NUL before it).
static bool str2num(StrView s) {
    if (str2int(s)) return true;
    if (sv_find_any(s, "nN", 0) != SV_NPOS) return false;
    const char *b = s.ptr;
    char *endp = NULL;
    errno = 0;
    (void)strtod(b, &endp);
    if (endp == b) return false;
    while (*endp && l_isspace((unsigned char)*endp)) endp++;
    return *endp == '\0';
}

// ---- the scanner (llex.c) ---------------------------------------------------

typedef struct Lexer {
    StrView s;
    size_t p;
    int cur;
    int line;
    Str buff;
    LuaCommentList *comments;
    Arena *ar;
    jmp_buf jb;          // lex_error's target: the token loop in lex_run
    Str fail_msg;
    int fail_token;      // the token for "near", 0 for none
    Token tok;           // the token being read (kept here, not in lex_run's frame, across the longjmp)
} Lexer;

static void lex_next(Lexer *ls) {
    ls->p++;
    ls->cur = ls->p < ls->s.len ? (unsigned char)ls->s.ptr[ls->p] : kEOZ;
}
static void lex_save(Lexer *ls, int c) { str_push(&ls->buff, (char)c); }
static void lex_save_and_next(Lexer *ls) {
    lex_save(ls, ls->cur);
    lex_next(ls);
}
static bool lex_curr_is_newline(const Lexer *ls) { return ls->cur == '\n' || ls->cur == '\r'; }

// The scanner's buffer up to its first NUL.
static StrView lex_buff_text(const Lexer *ls) {
    StrView b = str_view(&ls->buff);
    const size_t z = sv_find_char(b, '\0', 0);
    return z == SV_NPOS ? b : sv_sub(b, 0, z);
}

static void lex_txt_token(Lexer *ls, Str *out, int token) {
    switch (token) {
        case TK_NAME:
        case TK_STRING:
        case TK_FLT:
        case TK_INT: {
            const StrView b = lex_buff_text(ls);
            str_push(out, '\'');
            str_append(out, b);
            str_push(out, '\'');
            return;
        }
        default:
            token2str(out, token);
    }
}

_Noreturn static void lex_error(Lexer *ls, const char *msg, int token) {
    str_clear(&ls->fail_msg);
    str_append_cstr(&ls->fail_msg, msg);
    ls->fail_token = token;
    longjmp(ls->jb, 1);
}

static void lex_inc_line_number(Lexer *ls) {
    const int old = ls->cur;
    lex_next(ls);
    if (lex_curr_is_newline(ls) && ls->cur != old) lex_next(ls);
    ++ls->line;
}

static bool lex_check_next1(Lexer *ls, int c) {
    if (ls->cur == c) {
        lex_next(ls);
        return true;
    }
    return false;
}
static bool lex_check_next2(Lexer *ls, const char *set) {
    if (ls->cur == set[0] || ls->cur == set[1]) {
        lex_save_and_next(ls);
        return true;
    }
    return false;
}

static int lex_read_numeral(Lexer *ls) {
    const char *expo = "Ee";
    const int first = ls->cur;
    lex_save_and_next(ls);
    if (first == '0' && lex_check_next2(ls, "xX")) expo = "Pp";
    for (;;) {
        if (lex_check_next2(ls, expo)) {
            lex_check_next2(ls, "-+");
        } else if (l_isxdigit(ls->cur) || ls->cur == '.') {
            lex_save_and_next(ls);
        } else {
            break;
        }
    }
    if (l_isalpha(ls->cur)) lex_save_and_next(ls);  // force an error
    lex_save(ls, '\0');
    const StrView num = sv_make(ls->buff.ptr, ls->buff.len - 1);
    if (!str2num(num)) lex_error(ls, "malformed number", TK_FLT);
    return str2int(num) ? TK_INT : TK_FLT;
}

static size_t lex_skip_sep(Lexer *ls) {
    size_t count = 0;
    const int s = ls->cur;
    lex_save_and_next(ls);
    while (ls->cur == '=') {
        lex_save_and_next(ls);
        count++;
    }
    return ls->cur == s ? count + 2 : count == 0 ? 1 : 0;
}

static void lex_read_long_string(Lexer *ls, Token *tok, size_t sep, int start_off) {
    const int line = ls->line;
    lex_save_and_next(ls);  // skip 2nd '['
    if (lex_curr_is_newline(ls)) lex_inc_line_number(ls);
    for (;;) {
        switch (ls->cur) {
            case kEOZ: {
                const char *what = tok ? "string" : "comment";
                if (!tok) {
                    LuaComment c = {start_off, (int)ls->p, true, line};
                    LP_PUSH(ls->ar, ls->comments, c);
                }
                char msg[96];
                snprintf(msg, sizeof msg, "unfinished long %s (starting at line %d)", what, line);
                lex_error(ls, msg, TK_EOS);
            }
            case ']':
                if (lex_skip_sep(ls) == sep) {
                    lex_save_and_next(ls);
                    goto endloop;
                }
                break;
            case '\n':
            case '\r':
                lex_save(ls, '\n');
                lex_inc_line_number(ls);
                if (!tok) str_clear(&ls->buff);
                break;
            default:
                if (tok) {
                    lex_save_and_next(ls);
                } else {
                    lex_next(ls);
                }
        }
    }
endloop:
    if (tok) tok->value = lp_dup(ls->ar, ls->buff.ptr + sep, ls->buff.len - 2 * sep);
}

static void lex_esc_check(Lexer *ls, bool c, const char *msg) {
    if (!c) {
        if (ls->cur != kEOZ) lex_save_and_next(ls);
        lex_error(ls, msg, TK_STRING);
    }
}
static int lex_get_hexa(Lexer *ls) {
    lex_save_and_next(ls);
    lex_esc_check(ls, l_isxdigit(ls->cur), "hexadecimal digit expected");
    return hex_value(ls->cur);
}
static int lex_read_hexa_esc(Lexer *ls) {
    int r = lex_get_hexa(ls);
    r = (r << 4) + lex_get_hexa(ls);
    str_truncate(&ls->buff, ls->buff.len - 2);
    return r;
}
static unsigned long lex_read_utf8_esc(Lexer *ls) {
    unsigned long r;
    size_t i = 4;
    lex_save_and_next(ls);  // skip 'u'
    lex_esc_check(ls, ls->cur == '{', "missing '{'");
    r = (unsigned long)lex_get_hexa(ls);
    while (lex_save_and_next(ls), l_isxdigit(ls->cur)) {
        i++;
        lex_esc_check(ls, r <= (0x7FFFFFFFu >> 4), "UTF-8 value too large");
        r = (r << 4) + (unsigned long)hex_value(ls->cur);
    }
    lex_esc_check(ls, ls->cur == '}', "missing '}'");
    lex_next(ls);
    str_truncate(&ls->buff, ls->buff.len - i);
    return r;
}
static void lex_utf8_esc(Lexer *ls) {
    unsigned long x = lex_read_utf8_esc(ls);
    // luaO_utf8esc
    char buf[8];
    int n = 1;
    if (x < 0x80) {
        buf[7] = (char)x;
    } else {
        unsigned int mfb = 0x3f;
        do {
            buf[8 - (n++)] = (char)(0x80 | (x & 0x3f));
            x >>= 6;
            mfb >>= 1;
        } while (x > mfb);
        buf[8 - n] = (char)((~mfb << 1) | x);
    }
    for (; n > 0; n--) lex_save(ls, (unsigned char)buf[8 - n]);
}
static int lex_read_dec_esc(Lexer *ls) {
    int i;
    int r = 0;
    for (i = 0; i < 3 && l_isdigit(ls->cur); i++) {
        r = 10 * r + ls->cur - '0';
        lex_save_and_next(ls);
    }
    lex_esc_check(ls, r <= 255, "decimal escape too large");
    str_truncate(&ls->buff, ls->buff.len - (size_t)i);
    return r;
}

static void lex_read_string(Lexer *ls, int del, Token *tok) {
    lex_save_and_next(ls);
    while (ls->cur != del) {
        switch (ls->cur) {
            case kEOZ:
                lex_error(ls, "unfinished string", TK_EOS);
            case '\n':
            case '\r':
                lex_error(ls, "unfinished string", TK_STRING);
            case '\\': {
                // 0: read the char and save c; 1: save c (already past it); 2: save nothing
                int c = 0;
                int action = 0;
                lex_save_and_next(ls);  // keep '\\' for error messages
                switch (ls->cur) {
                    case 'a': c = '\a'; break;
                    case 'b': c = '\b'; break;
                    case 'f': c = '\f'; break;
                    case 'n': c = '\n'; break;
                    case 'r': c = '\r'; break;
                    case 't': c = '\t'; break;
                    case 'v': c = '\v'; break;
                    case 'x': c = lex_read_hexa_esc(ls); break;
                    case 'u':
                        lex_utf8_esc(ls);
                        action = 2;
                        break;
                    case '\n':
                    case '\r':
                        lex_inc_line_number(ls);
                        c = '\n';
                        action = 1;
                        break;
                    case '\\':
                    case '"':
                    case '\'':
                        c = ls->cur;
                        break;
                    case kEOZ:
                        action = 2;
                        break;
                    case 'z': {
                        str_truncate(&ls->buff, ls->buff.len - 1);
                        lex_next(ls);
                        while (l_isspace(ls->cur)) {
                            if (lex_curr_is_newline(ls)) {
                                lex_inc_line_number(ls);
                            } else {
                                lex_next(ls);
                            }
                        }
                        action = 2;
                        break;
                    }
                    default:
                        lex_esc_check(ls, l_isdigit(ls->cur), "invalid escape sequence");
                        c = lex_read_dec_esc(ls);
                        action = 1;
                        break;
                }
                if (action == 0) lex_next(ls);
                if (action <= 1) {
                    str_truncate(&ls->buff, ls->buff.len - 1);  // remove '\\'
                    lex_save(ls, c);
                }
                break;
            }
            default:
                lex_save_and_next(ls);
        }
    }
    lex_save_and_next(ls);
    tok->value = lp_dup(ls->ar, ls->buff.ptr + 1, ls->buff.len - 2);
}

static int lex_llex(Lexer *ls, Token *t) {
    for (;;) {
        t->start = (int)ls->p;
        t->line = ls->line;
        switch (ls->cur) {
            case '\n':
            case '\r':
                lex_inc_line_number(ls);
                break;
            case ' ':
            case '\f':
            case '\t':
            case '\v':
                lex_next(ls);
                break;
            case '-': {
                lex_next(ls);
                if (ls->cur != '-') return '-';
                const int cstart = t->start, cline = ls->line;
                lex_next(ls);
                if (ls->cur == '[') {
                    const size_t sep = lex_skip_sep(ls);
                    str_clear(&ls->buff);
                    if (sep >= 2) {
                        lex_read_long_string(ls, NULL, sep, cstart);
                        str_clear(&ls->buff);
                        LuaComment c = {cstart, (int)ls->p, true, cline};
                        LP_PUSH(ls->ar, ls->comments, c);
                        break;
                    }
                }
                while (!lex_curr_is_newline(ls) && ls->cur != kEOZ) lex_next(ls);
                LuaComment c = {cstart, (int)ls->p, false, cline};
                LP_PUSH(ls->ar, ls->comments, c);
                break;
            }
            case '[': {
                const size_t sep = lex_skip_sep(ls);
                if (sep >= 2) {
                    lex_read_long_string(ls, t, sep, t->start);
                    return TK_STRING;
                }
                if (sep == 0) lex_error(ls, "invalid long string delimiter", TK_STRING);
                return '[';
            }
            case '=':
                lex_next(ls);
                return lex_check_next1(ls, '=') ? TK_EQ : '=';
            case '<':
                lex_next(ls);
                if (lex_check_next1(ls, '=')) return TK_LE;
                if (lex_check_next1(ls, '<')) return TK_SHL;
                return '<';
            case '>':
                lex_next(ls);
                if (lex_check_next1(ls, '=')) return TK_GE;
                if (lex_check_next1(ls, '>')) return TK_SHR;
                return '>';
            case '/':
                lex_next(ls);
                return lex_check_next1(ls, '/') ? TK_IDIV : '/';
            case '~':
                lex_next(ls);
                return lex_check_next1(ls, '=') ? TK_NE : '~';
            case ':':
                lex_next(ls);
                return lex_check_next1(ls, ':') ? TK_DBCOLON : ':';
            case '"':
            case '\'':
                lex_read_string(ls, ls->cur, t);
                return TK_STRING;
            case '.':
                lex_save_and_next(ls);
                if (lex_check_next1(ls, '.')) return lex_check_next1(ls, '.') ? TK_DOTS : TK_CONCAT;
                if (!l_isdigit(ls->cur)) return '.';
                return lex_read_numeral(ls);
            case '0': case '1': case '2': case '3': case '4':
            case '5': case '6': case '7': case '8': case '9':
                return lex_read_numeral(ls);
            case kEOZ:
                return TK_EOS;
            default: {
                if (l_isalpha(ls->cur)) {
                    do {
                        lex_save_and_next(ls);
                    } while (l_isalnum(ls->cur));
                    t->value = lp_dup(ls->ar, ls->buff.ptr, ls->buff.len);
                    for (int i = 0; i < kNumReserved; i++) {
                        if (sv_eq_cstr(str_view(&ls->buff), kTokens[i])) return kFirstReserved + i;
                    }
                    return TK_NAME;
                }
                const int c = ls->cur;
                lex_next(ls);
                return c;
            }
        }
    }
}

// Scans the whole source; a lexical error becomes a TK_LEXERR token and
// scanning goes on after the rest of its line.
static void lex_run(Lexer *ls, TokenList *out) {
    for (;;) {
        Token *t = &ls->tok;
        memset(t, 0, sizeof *t);
        t->type = TK_EOS;
        str_clear(&ls->buff);
        if (setjmp(ls->jb) == 0) {
            t->type = lex_llex(ls, t);
        } else {
            t->type = TK_LEXERR;
            t->err_line = ls->line;
            Str err = STR_INIT;
            str_append(&err, str_view(&ls->fail_msg));
            if (ls->fail_token) {
                str_append_cstr(&err, " near ");
                lex_txt_token(ls, &err, ls->fail_token);
            }
            t->err = lp_dup(ls->ar, err.ptr ? err.ptr : "", err.len);
            str_free(&err);
            t->end = (int)ls->p;
            if (t->start >= t->end) t->end = t->start + 1;
            t->end_line = ls->line;
            array_push(out, *t);
            // Carry on after the rest of the line, so an editor still gets the tokens after it.
            while (ls->cur != kEOZ && ls->cur != '\n' && ls->cur != '\r') lex_next(ls);
            continue;
        }
        t->end = (int)ls->p;
        t->end_line = ls->line;
        if (t->type == TK_NAME || t->type == TK_STRING || t->type == TK_FLT || t->type == TK_INT) {
            const StrView b = lex_buff_text(ls);
            t->near_text = lp_dup(ls->ar, b.ptr ? b.ptr : "", b.len);
        }
        array_push(out, *t);
        if (t->type == TK_EOS) break;
    }
}

// ---- the parser (lparser.c) ---------------------------------------------------

enum { kMaxVars = 200, kMaxUpval = 255, kMaxCCalls = 200 };

typedef struct VarSlot {
    LuaVar *var;  // null for "(for state)"
    StrView name;
    bool ctc;     // compile-time constant (not a register, never an upvalue)
    bool readonly;
} VarSlot;

typedef struct Upval {
    StrView name;
    LuaVar *var;
    bool readonly;
} Upval;

typedef struct LabelDesc {
    StrView name;
    int line;
    int nactvar;
    int start, end;  // where it is written (for the underline)
} LabelDesc;

typedef ARRAY(VarSlot) VarSlotList;
typedef ARRAY(Upval) UpvalList;
typedef ARRAY(LabelDesc) LabelList;

typedef struct BlockCnt {
    struct BlockCnt *previous;
    int nactvar;
    size_t firstlabel, firstgoto;
    bool isloop;
} BlockCnt;

typedef struct FuncState {
    struct FuncState *prev;
    LuaFuncBody *f;      // null for the main chunk
    int linedefined;
    bool is_vararg;
    size_t firstlocal;   // index into actvar
    size_t firstlabel;
    int nactvar;
    UpvalList upvalues;  // in the result's arena (a longjmp may abandon this frame)
    BlockCnt *bl;
} FuncState;

typedef enum ResolvedKind { RES_VOID, RES_LOCAL, RES_CONST, RES_UPVAL } ResolvedKind;

typedef struct Resolved {
    ResolvedKind k;
    LuaVar *var;
    bool readonly;
} Resolved;

typedef struct Parser {
    TokenList toks;
    size_t idx;
    bool started;
    bool la_active;
    int prev_end;
    LuaParseResult *r;
    Arena *ar;
    FuncState *fs;
    VarSlotList actvar;
    LabelList labels, gotos;
    int level;
    LuaNodeList readonly;            // Names whose variable is <const>/<close> (check_readonly)
    LuaNodeList pending_after_label; // labels/`;` read inside labelstat (kept out of the tree); arena-backed
    StrView src;
    jmp_buf *jb;                     // where a parse error unwinds to
    Str msg;                         // scratch for error messages
} Parser;

static const Token *p_t(const Parser *p) { return &p->toks.items[p->idx]; }
static const Token *p_peek(const Parser *p) {
    const size_t i = p->idx + 1 < p->toks.len - 1 ? p->idx + 1 : p->toks.len - 1;
    return &p->toks.items[i];
}
static int p_line_now(const Parser *p) { return p->la_active ? p_peek(p)->end_line : p_t(p)->end_line; }

// ---- errors ----
static void p_record(Parser *p, StrView msg, const char *code, int start, int end, int line) {
    if (p->r->has_error) return;
    LuaParseError e;
    e.line = line;
    e.start = start;
    e.end = end > start ? end : start;
    e.message = lp_dup(p->ar, msg.ptr ? msg.ptr : "", msg.len);
    e.code = sv_from_cstr(code);
    LP_PUSH(p->ar, &p->r->errors, e);
    p->r->has_error = true;
    p->r->first_error_offset = start;
}
_Noreturn static void p_throw(Parser *p) { longjmp(*p->jb, 1); }

// Starts an error message in p->msg.
static Str *p_msg(Parser *p) {
    str_clear(&p->msg);
    return &p->msg;
}

// Reports p->msg plus " near TOKEN".
_Noreturn static void p_syntax_error_msg(Parser *p) {
    const Token *t = p_t(p);
    str_append_cstr(&p->msg, " near ");
    switch (t->type) {
        case TK_NAME:
        case TK_STRING:
        case TK_FLT:
        case TK_INT:
            str_push(&p->msg, '\'');
            str_append(&p->msg, t->near_text);
            str_push(&p->msg, '\'');
            break;
        default:
            token2str(&p->msg, t->type);
    }
    p_record(p, str_view(&p->msg), "syntax-error", t->start, t->type == TK_EOS ? t->start : t->end, p_line_now(p));
    p_throw(p);
}
_Noreturn static void p_syntax_error(Parser *p, const char *msg) {
    str_append_cstr(p_msg(p), msg);
    p_syntax_error_msg(p);
}
// Reports p->msg.
_Noreturn static void p_sem_error_msg(Parser *p, const char *code, int start, int end) {
    p_record(p, str_view(&p->msg), code, start, end, p_line_now(p));
    p_throw(p);
}
_Noreturn static void p_raise_lex(Parser *p, const Token *tok) {
    p_record(p, tok->err, "syntax-error", tok->start, tok->end, tok->err_line);
    p_throw(p);
}
_Noreturn static void p_error_expected(Parser *p, int token) {
    Str *m = p_msg(p);
    token2str(m, token);
    str_append_cstr(m, " expected");
    p_syntax_error_msg(p);
}
_Noreturn static void p_error_limit(Parser *p, int limit, const char *what) {
    Str *m = p_msg(p);
    str_appendf(m, "too many %s (limit is %d) in ", what, limit);
    if (p->fs->linedefined == 0) {
        str_append_cstr(m, "main function");
    } else {
        str_appendf(m, "function at line %d", p->fs->linedefined);
    }
    p_syntax_error_msg(p);
}
static void p_enter_level(Parser *p) {
    if (++p->level >= kMaxCCalls) {
        p_record(p, SV_LIT("C stack overflow"), "limit", p_t(p)->start, p_t(p)->end, 0);
        p_throw(p);
    }
}
static void p_leave_level(Parser *p) { p->level--; }

// ---- token stream ----
static void p_next_raw(Parser *p) {
    if (p->started) {
        p->prev_end = p_t(p)->end;
        if (p->idx + 1 < p->toks.len) p->idx++;
    }
    p->started = true;
    p->la_active = false;
}
static void p_next(Parser *p) {
    p_next_raw(p);
    if (p_t(p)->type == TK_LEXERR) p_raise_lex(p, p_t(p));
}
static int p_lookahead(Parser *p) {
    if (p_peek(p)->type == TK_LEXERR) p_raise_lex(p, p_peek(p));
    p->la_active = true;
    return p_peek(p)->type;
}
static bool p_test_next(Parser *p, int c) {
    if (p_t(p)->type == c) {
        p_next(p);
        return true;
    }
    return false;
}
static void p_check(Parser *p, int c) {
    if (p_t(p)->type != c) p_error_expected(p, c);
}
static void p_check_next(Parser *p, int c) {
    p_check(p, c);
    p_next(p);
}
static void p_check_match(Parser *p, int what, int who, int where) {
    if (!p_test_next(p, what)) {
        if (where == p_line_now(p)) p_error_expected(p, what);
        Str *m = p_msg(p);
        token2str(m, what);
        str_append_cstr(m, " expected (to close ");
        token2str(m, who);
        str_appendf(m, " at line %d)", where);
        p_syntax_error_msg(p);
    }
}
static StrView p_str_check_name(Parser *p, int *start, int *end) {
    p_check(p, TK_NAME);
    const StrView n = p_t(p)->value;
    if (start) *start = p_t(p)->start;
    if (end) *end = p_t(p)->end;
    p_next(p);
    return n;
}
static bool p_block_follow(const Parser *p, bool withuntil) {
    switch (p_t(p)->type) {
        case TK_ELSE:
        case TK_ELSEIF:
        case TK_END:
        case TK_EOS:
            return true;
        case TK_UNTIL:
            return withuntil;
        default:
            return false;
    }
}

// ---- tree ----
static LuaNode *p_new_node(Parser *p, LuaKind k, int start) {
    LuaNode *n = arena_calloc(p->ar, 1, sizeof *n);
    n->kind = k;
    n->start = start;
    n->end = start;
    n->line = p_t(p)->line;
    n->open = -1;
    n->close = -1;
    return n;
}
static LuaNode *p_finish(Parser *p, LuaNode *n) {
    n->end = n->start > p->prev_end ? n->start : p->prev_end;
    return n;
}

// ---- variables ----
static Resolved p_single_var_aux(Parser *p, FuncState *fs, StrView n, bool probe);

static LuaVar *p_new_local_var(Parser *p, StrView name, int start, int end, LuaVarKind kind, LuaNode *decl) {
    if ((int)p->actvar.len + 1 - (int)p->fs->firstlocal > kMaxVars) p_error_limit(p, kMaxVars, "local variables");
    LuaVar *v = arena_calloc(p->ar, 1, sizeof *v);
    v->name = name;
    v->start = start;
    v->end = end;
    v->kind = kind;
    v->decl = decl;
    v->owner = p->fs->f;
    // An outer variable of the same name visible here.
    const Resolved outer = p_single_var_aux(p, p->fs, name, /*probe=*/true);
    v->shadows = outer.var;
    LP_PUSH(p->ar, &p->r->vars, v);
    const VarSlot s = {v, name, false, false};
    array_push(&p->actvar, s);
    return v;
}
static void p_new_local_var_literal(Parser *p, const char *name) {
    if ((int)p->actvar.len + 1 - (int)p->fs->firstlocal > kMaxVars) p_error_limit(p, kMaxVars, "local variables");
    const VarSlot s = {NULL, sv_from_cstr(name), false, false};
    array_push(&p->actvar, s);
}
static void p_adjust_local_vars(Parser *p, int nvars) {
    for (int i = 0; i < nvars; i++) {
        VarSlot *s = &p->actvar.items[p->fs->firstlocal + (size_t)p->fs->nactvar];
        if (s->var) s->var->scope_start = p_t(p)->start;
        p->fs->nactvar++;
    }
}
static void p_actvar_resize(Parser *p, size_t n) { array_resize(&p->actvar, n); }
static void p_remove_vars(Parser *p, int tolevel) {
    while (p->fs->nactvar > tolevel) {
        p->fs->nactvar--;
        VarSlot *s = &p->actvar.items[p->fs->firstlocal + (size_t)p->fs->nactvar];
        if (s->var) s->var->scope_end = p_t(p)->start;
    }
    p_actvar_resize(p, p->fs->firstlocal + (size_t)p->fs->nactvar);
}

// singlevaraux. `probe` resolves without side effects (no upvalue is created).
static Resolved p_single_var_aux(Parser *p, FuncState *fs, StrView n, bool probe) {
    Resolved res = {RES_VOID, NULL, false};
    if (!fs) return res;
    for (int i = fs->nactvar - 1; i >= 0; i--) {
        const VarSlot *s = &p->actvar.items[fs->firstlocal + (size_t)i];
        if (sv_eq(s->name, n)) {
            res.k = s->ctc ? RES_CONST : RES_LOCAL;
            res.var = s->var;
            res.readonly = s->readonly;
            return res;
        }
    }
    for (size_t i = 0; i < fs->upvalues.len; i++) {
        const Upval *u = &fs->upvalues.items[i];
        if (sv_eq(u->name, n)) {
            res.k = RES_UPVAL;
            res.var = u->var;
            res.readonly = u->readonly;
            return res;
        }
    }
    res = p_single_var_aux(p, fs->prev, n, probe);
    if (res.k == RES_LOCAL || res.k == RES_UPVAL) {
        if (!probe) {
            if ((int)fs->upvalues.len + 1 > kMaxUpval) {
                p->fs = fs;  // the error names this function (and unwinds: p->fs is restored by the catcher)
                p_error_limit(p, kMaxUpval, "upvalues");
            }
            const Upval u = {n, res.var, res.readonly};
            LP_PUSH(p->ar, &fs->upvalues, u);
        }
        res.k = RES_UPVAL;
    }
    return res;
}

static LuaNode *p_single_var(Parser *p) {
    LuaNode *n = p_new_node(p, LP_NAME, p_t(p)->start);
    n->line = p_t(p)->line;
    int s = 0, e = 0;
    n->text = p_str_check_name(p, &s, &e);
    n->name_start = s;
    n->name_end = e;
    p_finish(p, n);
    const Resolved res = p_single_var_aux(p, p->fs, n->text, false);
    if (res.k == RES_VOID) {
        const Resolved env = p_single_var_aux(p, p->fs, SV_LIT("_ENV"), false);
        n->var = NULL;
        n->custom_env = env.var != NULL;
        LP_PUSH(p->ar, &p->r->globals, n);
    } else {
        n->var = res.var;
        if (res.var) {
            LP_PUSH(p->ar, &res.var->reads, n);
            if (res.var->owner != p->fs->f) LP_PUSH(p->ar, &res.var->upvalue_uses, n);
        }
    }
    // Remember constness for check_readonly.
    if (res.readonly) array_push(&p->readonly, n);
    return n;
}
static bool p_is_readonly(const Parser *p, const LuaNode *n) {
    for (size_t i = 0; i < p->readonly.len; i++) {
        if (p->readonly.items[i] == n) return true;
    }
    return false;
}
static void p_mark_write(Parser *p, LuaNode *n) {
    if (n->kind != LP_NAME) return;
    n->is_write = true;
    if (n->var) {
        LuaNodeList *rd = &n->var->reads;
        for (size_t i = 0; i < rd->len; i++) {
            if (rd->items[i] == n) {
                array_remove(rd, i);
                break;
            }
        }
        LP_PUSH(p->ar, &n->var->writes, n);
    }
}
static void p_check_readonly(Parser *p, LuaNode *v) {
    if (v->kind == LP_NAME && p_is_readonly(p, v)) {
        str_appendf(p_msg(p), "attempt to assign to const variable '%.*s'", (int)v->text.len, v->text.ptr);
        p_sem_error_msg(p, "const-assign", v->start, v->end);
    }
}

// ---- labels and gotos ----
static void p_new_label_entry(Parser *p, LabelList *l, StrView name, int line, int start, int end) {
    LabelDesc d;
    d.name = name;
    d.line = line;
    d.nactvar = p->fs->nactvar;
    d.start = start;
    d.end = end;
    array_push(l, d);
}
static LabelDesc *p_find_label(Parser *p, StrView name) {
    for (size_t i = p->fs->firstlabel; i < p->labels.len; i++) {
        if (sv_eq(p->labels.items[i].name, name)) return &p->labels.items[i];
    }
    return NULL;
}
static void p_solve_gotos(Parser *p, const LabelDesc *lb) {
    size_t i = p->fs->bl->firstgoto;
    while (i < p->gotos.len) {
        if (sv_eq(p->gotos.items[i].name, lb->name)) {
            const LabelDesc gt = p->gotos.items[i];
            if (gt.nactvar < lb->nactvar) {
                const VarSlot *s = &p->actvar.items[p->fs->firstlocal + (size_t)gt.nactvar];
                str_appendf(p_msg(p), "<goto %.*s> at line %d jumps into the scope of local '%.*s'", (int)gt.name.len,
                            gt.name.ptr, gt.line, (int)s->name.len, s->name.ptr);
                p_sem_error_msg(p, "goto", gt.start, gt.end);
            }
            array_remove(&p->gotos, i);
        } else {
            i++;
        }
    }
}
static void p_create_label(Parser *p, StrView name, int line, bool last, int start, int end) {
    p_new_label_entry(p, &p->labels, name, line, start, end);
    if (last) array_last(&p->labels).nactvar = p->fs->bl->nactvar;
    const LabelDesc lb = array_last(&p->labels);
    p_solve_gotos(p, &lb);
}
static void p_move_gotos_out(Parser *p, BlockCnt *bl) {
    for (size_t i = bl->firstgoto; i < p->gotos.len; i++) p->gotos.items[i].nactvar = bl->nactvar;
}
static void p_enter_block(Parser *p, BlockCnt *bl, bool isloop) {
    bl->isloop = isloop;
    bl->nactvar = p->fs->nactvar;
    bl->firstlabel = p->labels.len;
    bl->firstgoto = p->gotos.len;
    bl->previous = p->fs->bl;
    p->fs->bl = bl;
}
static void p_leave_block(Parser *p) {
    BlockCnt *bl = p->fs->bl;
    p_remove_vars(p, bl->nactvar);
    if (bl->isloop) p_create_label(p, SV_LIT("break"), 0, false, 0, 0);
    array_resize(&p->labels, bl->firstlabel);
    p->fs->bl = bl->previous;
    if (bl->previous) {
        p_move_gotos_out(p, bl);
    } else if (bl->firstgoto < p->gotos.len) {
        const LabelDesc gt = p->gotos.items[bl->firstgoto];
        if (sv_eq_cstr(gt.name, "break")) {
            str_appendf(p_msg(p), "break outside loop at line %d", gt.line);
            p_sem_error_msg(p, "goto", gt.start, gt.end);
        }
        str_appendf(p_msg(p), "no visible label '%.*s' for <goto> at line %d", (int)gt.name.len, gt.name.ptr, gt.line);
        p_sem_error_msg(p, "goto", gt.start, gt.end);
    }
}

static void p_open_func(Parser *p, FuncState *fs, BlockCnt *bl) {
    fs->prev = p->fs;
    p->fs = fs;
    fs->firstlocal = p->actvar.len;
    fs->firstlabel = p->labels.len;
    fs->bl = NULL;
    p_enter_block(p, bl, false);
}
static void p_close_func(Parser *p) {
    p_leave_block(p);
    p->fs = p->fs->prev;
}

// ---- statements ----
static LuaNode *p_statement(Parser *p);
static LuaNode *p_expr(Parser *p);
static LuaNode *p_suffixed_exp(Parser *p);
static LuaFuncBody *p_body(Parser *p, bool ismethod, int line, LuaNode *decl, int self_start, int self_end);
static int p_exp_list(Parser *p, LuaNodeList *out);

static void p_guarded(Parser *p, LuaBlock *blk);

static void p_statlist(Parser *p, LuaBlock *blk) {
    if (blk->start == 0 && blk->stats.len == 0) blk->start = p_t(p)->start;
    while (!p_block_follow(p, true)) {
        if (p_t(p)->type == TK_RETURN) {
            p_guarded(p, blk);
            blk->end = p->prev_end;
            return;
        }
        p_guarded(p, blk);
    }
    blk->end = blk->start > p->prev_end ? blk->start : p->prev_end;
}

static bool p_is_sync(const Parser *p) {
    switch (p_t(p)->type) {
        case TK_EOS:
        case TK_END:
        case TK_ELSE:
        case TK_ELSEIF:
        case TK_UNTIL:
        case TK_LOCAL:
        case TK_FUNCTION:
        case TK_IF:
        case TK_FOR:
        case TK_WHILE:
        case TK_REPEAT:
        case TK_RETURN:
        case TK_DO:
        case TK_GOTO:
        case TK_BREAK:
        case TK_DBCOLON:
        case ';':
            return true;
        default:
            return false;
    }
}

// statement(), with the recovery: a failed statement is replaced by an Error node over what was skipped.
static void p_guarded(Parser *p, LuaBlock *blk) {
    // Nothing below is written between the setjmp and a longjmp back to it.
    FuncState *const fs = p->fs;
    BlockCnt *const bl = fs->bl;
    const int nact = fs->nactvar;
    const size_t nvars = p->actvar.len, nlabels = p->labels.len, ngotos = p->gotos.len;
    const size_t nup = fs->upvalues.len;
    const int lvl = p->level;
    const size_t at = p->idx;
    const int start = p_t(p)->start;
    jmp_buf *const outer = p->jb;
    jmp_buf jb;
    p->jb = &jb;
    if (setjmp(jb) == 0) {
        LuaNode *s = p_statement(p);
        p->jb = outer;
        if (s) LP_PUSH(p->ar, &blk->stats, s);
        for (size_t i = 0; i < p->pending_after_label.len; i++)
            LP_PUSH(p->ar, &blk->stats, p->pending_after_label.items[i]);
        p->pending_after_label = (LuaNodeList)ARRAY_INIT;
        return;
    }
    p->jb = outer;
    p->pending_after_label = (LuaNodeList)ARRAY_INIT;
    // Back to the state before the statement.
    p->fs = fs;
    fs->bl = bl;
    while (fs->nactvar > nact) {
        fs->nactvar--;
        VarSlot *sl = &p->actvar.items[fs->firstlocal + (size_t)fs->nactvar];
        if (sl->var) sl->var->scope_end = p_t(p)->start;
    }
    fs->nactvar = nact;
    p_actvar_resize(p, nvars);
    if (p->labels.len > nlabels) p->labels.len = nlabels;
    if (p->gotos.len > ngotos) p->gotos.len = ngotos;
    if (fs->upvalues.len > nup) fs->upvalues.len = nup;
    p->level = lvl;
    p->la_active = false;
    // Skip to something that can start a statement or end the block.
    if (p->idx == at) p_next_raw(p);
    while (!p_is_sync(p)) p_next_raw(p);
    LuaNode *e = p_new_node(p, LP_ERROR, start);
    e->end = start > p->prev_end ? start : p->prev_end;
    LP_PUSH(p->ar, &blk->stats, e);
}

static void p_block(Parser *p, LuaBlock *blk) {
    BlockCnt bl;
    p_enter_block(p, &bl, false);
    p_statlist(p, blk);
    p_leave_block(p);
}

static void p_test_then_block(Parser *p, LuaNode *s) {
    LuaIfClause c;
    memset(&c, 0, sizeof c);
    c.kw = p_t(p)->start;
    p_next(p);
    c.cond = p_expr(p);
    p_check_next(p, TK_THEN);
    LP_PUSH(p->ar, &s->clauses, c);
    LuaBlock *body = &array_last(&s->clauses).body;
    BlockCnt bl;
    if (p_t(p)->type == TK_BREAK) {
        const int line = p_line_now(p);
        const int bstart = p_t(p)->start, bend = p_t(p)->end;
        LuaNode *br = p_new_node(p, LP_BREAK, bstart);
        p_next(p);
        br->end = bend;
        body->start = bstart;
        LP_PUSH(p->ar, &body->stats, br);
        p_enter_block(p, &bl, false);  // before the goto, as lparser.c does
        p_new_label_entry(p, &p->gotos, SV_LIT("break"), line, bstart, bend);
        while (p_t(p)->type == ';') {
            LuaNode *e = p_new_node(p, LP_EMPTY, p_t(p)->start);
            p_next(p);
            LP_PUSH(p->ar, &body->stats, p_finish(p, e));
        }
        if (p_block_follow(p, false)) {
            body->end = p->prev_end;
            p_leave_block(p);
            return;
        }
    } else {
        p_enter_block(p, &bl, false);
    }
    p_statlist(p, body);
    p_leave_block(p);
}

static LuaNode *p_if_stat(Parser *p, int line) {
    LuaNode *s = p_new_node(p, LP_IF, p_t(p)->start);
    p_test_then_block(p, s);
    while (p_t(p)->type == TK_ELSEIF) p_test_then_block(p, s);
    if (p_t(p)->type == TK_ELSE) {
        LuaIfClause c;
        memset(&c, 0, sizeof c);
        c.kw = p_t(p)->start;
        p_next(p);
        LP_PUSH(p->ar, &s->clauses, c);
        p_block(p, &array_last(&s->clauses).body);
    }
    p_check_match(p, TK_END, TK_IF, line);
    return s;
}

static LuaNode *p_while_stat(Parser *p, int line) {
    LuaNode *s = p_new_node(p, LP_WHILE, p_t(p)->start);
    p_next(p);
    s->b = p_expr(p);
    BlockCnt bl;
    p_enter_block(p, &bl, true);
    p_check_next(p, TK_DO);
    p_block(p, &s->block);
    p_check_match(p, TK_END, TK_WHILE, line);
    p_leave_block(p);
    return s;
}

static LuaNode *p_repeat_stat(Parser *p, int line) {
    LuaNode *s = p_new_node(p, LP_REPEAT, p_t(p)->start);
    BlockCnt bl1, bl2;
    p_enter_block(p, &bl1, true);
    p_enter_block(p, &bl2, false);
    p_next(p);
    p_statlist(p, &s->block);
    p_check_match(p, TK_UNTIL, TK_REPEAT, line);
    s->b = p_expr(p);
    p_leave_block(p);
    p_leave_block(p);
    return s;
}

static void p_for_body(Parser *p, LuaNode *s, int nvars) {
    p_check_next(p, TK_DO);
    BlockCnt bl;
    p_enter_block(p, &bl, false);
    p_adjust_local_vars(p, nvars);
    p_block(p, &s->block);
    p_leave_block(p);
}
static void p_for_num(Parser *p, LuaNode *s, StrView varname, int ns, int ne) {
    p_new_local_var_literal(p, "(for state)");
    p_new_local_var_literal(p, "(for state)");
    p_new_local_var_literal(p, "(for state)");
    LuaVar *v = p_new_local_var(p, varname, ns, ne, LP_VAR_FOR, s);
    LP_PUSH(p->ar, &s->vars, v);
    p_check_next(p, '=');
    s->a = p_expr(p);
    p_check_next(p, ',');
    s->b = p_expr(p);
    if (p_test_next(p, ',')) s->c = p_expr(p);
    p_adjust_local_vars(p, 3);
    p_for_body(p, s, 1);
}
static void p_for_list(Parser *p, LuaNode *s, StrView indexname, int ns, int ne) {
    int nvars = 5;
    p_new_local_var_literal(p, "(for state)");
    p_new_local_var_literal(p, "(for state)");
    p_new_local_var_literal(p, "(for state)");
    p_new_local_var_literal(p, "(for state)");
    LuaVar *v = p_new_local_var(p, indexname, ns, ne, LP_VAR_FOR, s);
    LP_PUSH(p->ar, &s->vars, v);
    while (p_test_next(p, ',')) {
        int a = 0, b = 0;
        const StrView n = p_str_check_name(p, &a, &b);
        LuaVar *w = p_new_local_var(p, n, a, b, LP_VAR_FOR, s);
        LP_PUSH(p->ar, &s->vars, w);
        nvars++;
    }
    p_check_next(p, TK_IN);
    p_exp_list(p, &s->list);
    p_adjust_local_vars(p, 4);
    p_for_body(p, s, nvars - 4);
}
static LuaNode *p_for_stat(Parser *p, int line) {
    BlockCnt bl;
    p_enter_block(p, &bl, true);
    const int start = p_t(p)->start;
    p_next(p);
    int ns = 0, ne = 0;
    const StrView varname = p_str_check_name(p, &ns, &ne);
    LuaNode *s = NULL;
    switch (p_t(p)->type) {
        case '=':
            s = p_new_node(p, LP_NUM_FOR, start);
            p_for_num(p, s, varname, ns, ne);
            break;
        case ',':
        case TK_IN:
            s = p_new_node(p, LP_GEN_FOR, start);
            p_for_list(p, s, varname, ns, ne);
            break;
        default:
            p_syntax_error(p, "'=' or 'in' expected");
    }
    p_check_match(p, TK_END, TK_FOR, line);
    p_leave_block(p);
    return s;
}

static LuaNode *p_field_sel(Parser *p, LuaNode *obj, LuaNodeList *path) {
    LuaNode *f = p_new_node(p, LP_FIELD, obj->start);
    f->a = obj;
    p_next(p);  // skip '.' or ':'
    int ns = 0, ne = 0;
    f->text = p_str_check_name(p, &ns, &ne);
    f->name_start = ns;
    f->name_end = ne;
    p_finish(p, f);
    if (path) LP_PUSH(p->ar, path, f);
    return f;
}

static LuaNode *p_func_stat(Parser *p, int line) {
    LuaNode *s = p_new_node(p, LP_FUNCTION_STAT, p_t(p)->start);
    p_next(p);
    // funcname -> NAME {fieldsel} [':' NAME]
    LuaNode *v = p_single_var(p);
    LP_PUSH(p->ar, &s->targets, v);
    LuaNode *obj = v;
    while (p_t(p)->type == '.') obj = p_field_sel(p, obj, &s->targets);
    if (p_t(p)->type == ':') {
        s->method = true;
        obj = p_field_sel(p, obj, &s->targets);
    }
    if (s->targets.len == 1) p_mark_write(p, v);
    const LuaNode *last = array_last(&s->targets);
    s->func = p_body(p, s->method, line, s, last->kind == LP_FIELD ? last->name_start : last->start,
                     last->kind == LP_FIELD ? last->name_end : last->end);
    p_check_readonly(p, v);
    // Only a plain name is assignable-checked; fields never are.
    return s;
}

static LuaNode *p_local_func(Parser *p, int start) {
    LuaNode *s = p_new_node(p, LP_LOCAL_FUNCTION, start);
    int ns = 0, ne = 0;
    const StrView name = p_str_check_name(p, &ns, &ne);
    LuaVar *v = p_new_local_var(p, name, ns, ne, LP_VAR_LOCAL_FUNCTION, s);
    LP_PUSH(p->ar, &s->vars, v);
    p_adjust_local_vars(p, 1);
    s->func = p_body(p, false, p_line_now(p), s, ns, ne);
    return s;
}

static LuaVarAttrib p_get_local_attribute(Parser *p) {
    if (p_test_next(p, '<')) {
        const int as = p_t(p)->start;
        const StrView attr = p_str_check_name(p, NULL, NULL);
        const int ae = p_t(p)->end;
        p_check_next(p, '>');
        if (sv_eq_cstr(attr, "const")) return LP_ATTRIB_CONST;
        if (sv_eq_cstr(attr, "close")) return LP_ATTRIB_CLOSE;
        str_appendf(p_msg(p), "unknown attribute '%.*s'", (int)attr.len, attr.ptr);
        p_sem_error_msg(p, "attribute", as, ae);
    }
    return LP_ATTRIB_NONE;
}

static bool p_is_const_expr(const LuaNode *e) {
    if (!e) return false;
    switch (e->kind) {
        case LP_NIL:
        case LP_TRUE:
        case LP_FALSE:
        case LP_NUMBER:
        case LP_STRING:
            return true;
        default:
            return false;
    }
}

static LuaNode *p_local_stat(Parser *p, int start) {
    LuaNode *s = p_new_node(p, LP_LOCAL, start);
    int toclose = -1;
    int nvars = 0;
    LuaVar *last = NULL;
    do {
        int ns = 0, ne = 0;
        const StrView name = p_str_check_name(p, &ns, &ne);
        last = p_new_local_var(p, name, ns, ne, LP_VAR_LOCAL, s);
        last->attrib = p_get_local_attribute(p);
        array_last(&p->actvar).readonly = last->attrib != LP_ATTRIB_NONE;
        LP_PUSH(p->ar, &s->vars, last);
        if (last->attrib == LP_ATTRIB_CLOSE) {
            if (toclose != -1) {
                str_append_cstr(p_msg(p), "multiple to-be-closed variables in local list");
                p_sem_error_msg(p, "attribute", ns, ne);
            }
            toclose = p->fs->nactvar + nvars;
        }
        nvars++;
    } while (p_test_next(p, ','));
    int nexps = 0;
    if (p_test_next(p, '=')) nexps = p_exp_list(p, &s->list);
    if (nvars == nexps && last->attrib == LP_ATTRIB_CONST && p_is_const_expr(array_last(&s->list))) {
        array_last(&p->actvar).ctc = true;
    }
    p_adjust_local_vars(p, nvars);
    return s;
}

static void p_label_stat(Parser *p, LuaNode *s, int line) {
    p_check_next(p, TK_DBCOLON);
    LuaNodeList followers = ARRAY_INIT;  // arena-backed
    while (p_t(p)->type == ';' || p_t(p)->type == TK_DBCOLON) {
        LuaNode *x = p_statement(p);
        const LuaNodeList xs = p->pending_after_label;
        p->pending_after_label = (LuaNodeList)ARRAY_INIT;
        if (x) LP_PUSH(p->ar, &followers, x);
        for (size_t i = 0; i < xs.len; i++) LP_PUSH(p->ar, &followers, xs.items[i]);
    }
    const LabelDesc *lb = p_find_label(p, s->text);
    if (lb) {
        str_appendf(p_msg(p), "label '%.*s' already defined on line %d", (int)s->text.len, s->text.ptr, lb->line);
        p_sem_error_msg(p, "label", s->name_start, s->name_end);
    }
    p_create_label(p, s->text, line, p_block_follow(p, false), s->name_start, s->name_end);
    p->pending_after_label = followers;
}

static void p_break_stat(Parser *p, int start) {
    const int line = p_line_now(p);
    const int end = p_t(p)->end;
    p_next(p);
    p_new_label_entry(p, &p->gotos, SV_LIT("break"), line, start, end);
}

static void p_goto_stat(Parser *p, LuaNode *s) {
    const int line = p_line_now(p);
    int ns = 0, ne = 0;
    s->text = p_str_check_name(p, &ns, &ne);
    s->name_start = ns;
    s->name_end = ne;
    if (!p_find_label(p, s->text)) p_new_label_entry(p, &p->gotos, s->text, line, s->start, ne);
}

static LuaNode *p_ret_stat(Parser *p, int start) {
    LuaNode *s = p_new_node(p, LP_RETURN, start);
    if (!(p_block_follow(p, true) || p_t(p)->type == ';')) p_exp_list(p, &s->list);
    if (p_test_next(p, ';')) s->semicolon = true;
    return s;
}

static bool p_is_var(const LuaNode *v) { return v && (v->kind == LP_NAME || v->kind == LP_INDEX || v->kind == LP_FIELD); }

static void p_rest_assign(Parser *p, LuaNode *s, LuaNode *lh) {
    if (!p_is_var(lh)) p_syntax_error(p, "syntax error");
    p_check_readonly(p, lh);
    if (p_test_next(p, ',')) {
        LuaNode *nv = p_suffixed_exp(p);
        LP_PUSH(p->ar, &s->targets, nv);
        p_enter_level(p);
        p_rest_assign(p, s, nv);
        p_leave_level(p);
    } else {
        p_check_next(p, '=');
        p_exp_list(p, &s->list);
    }
}

static LuaNode *p_expr_stat(Parser *p) {
    const int start = p_t(p)->start;
    LuaNode *v = p_suffixed_exp(p);
    if (p_t(p)->type == '=' || p_t(p)->type == ',') {
        LuaNode *s = p_new_node(p, LP_ASSIGN, start);
        LP_PUSH(p->ar, &s->targets, v);
        p_rest_assign(p, s, v);
        for (size_t i = 0; i < s->targets.len; i++) p_mark_write(p, s->targets.items[i]);
        return s;
    }
    if (v->kind != LP_CALL) p_syntax_error(p, "syntax error");
    LuaNode *s = p_new_node(p, LP_CALL_STAT, start);
    s->a = v;
    return s;
}

static LuaNode *p_statement(Parser *p) {
    const int line = p_line_now(p);
    p_enter_level(p);
    LuaNode *s = NULL;
    const int start = p_t(p)->start;
    switch (p_t(p)->type) {
        case ';':
            s = p_new_node(p, LP_EMPTY, start);
            p_next(p);
            break;
        case TK_IF:
            s = p_if_stat(p, line);
            break;
        case TK_WHILE:
            s = p_while_stat(p, line);
            break;
        case TK_DO:
            s = p_new_node(p, LP_DO, start);
            p_next(p);
            p_block(p, &s->block);
            p_check_match(p, TK_END, TK_DO, line);
            break;
        case TK_FOR:
            s = p_for_stat(p, line);
            break;
        case TK_REPEAT:
            s = p_repeat_stat(p, line);
            break;
        case TK_FUNCTION:
            s = p_func_stat(p, line);
            break;
        case TK_LOCAL:
            p_next(p);
            if (p_test_next(p, TK_FUNCTION)) {
                s = p_local_func(p, start);
            } else {
                s = p_local_stat(p, start);
            }
            break;
        case TK_DBCOLON: {
            p_next(p);
            s = p_new_node(p, LP_LABEL, start);
            int ns = 0, ne = 0;
            s->text = p_str_check_name(p, &ns, &ne);
            s->name_start = ns;
            s->name_end = ne;
            p_label_stat(p, s, line);
            break;
        }
        case TK_RETURN:
            p_next(p);
            s = p_ret_stat(p, start);
            break;
        case TK_BREAK:
            s = p_new_node(p, LP_BREAK, start);
            p_break_stat(p, start);
            break;
        case TK_GOTO:
            p_next(p);
            s = p_new_node(p, LP_GOTO, start);
            p_goto_stat(p, s);
            break;
        default:
            s = p_expr_stat(p);
            break;
    }
    LuaNode *out = s ? p_finish(p, s) : NULL;
    p_leave_level(p);
    return out;
}

// ---- functions ----
static void p_par_list(Parser *p, LuaFuncBody *f, LuaNode *decl) {
    int nparams = 0;
    if (p_t(p)->type != ')') {
        do {
            switch (p_t(p)->type) {
                case TK_NAME: {
                    int ns = 0, ne = 0;
                    const StrView n = p_str_check_name(p, &ns, &ne);
                    LuaVar *v = p_new_local_var(p, n, ns, ne, LP_VAR_PARAM, decl);
                    LP_PUSH(p->ar, &f->params, v);
                    nparams++;
                    break;
                }
                case TK_DOTS:
                    p_next(p);
                    f->vararg = true;
                    break;
                default:
                    p_syntax_error(p, "<name> or '...' expected");
            }
        } while (!f->vararg && p_test_next(p, ','));
    }
    p_adjust_local_vars(p, nparams);
    p->fs->is_vararg = f->vararg;
}

static LuaFuncBody *p_body(Parser *p, bool ismethod, int line, LuaNode *decl, int self_start, int self_end) {
    LuaFuncBody *f = arena_calloc(p->ar, 1, sizeof *f);
    f->end_kw = -1;
    f->line = line;
    f->is_method = ismethod;
    FuncState nfs;
    memset(&nfs, 0, sizeof nfs);
    BlockCnt bl;
    nfs.f = f;
    nfs.linedefined = line;
    p_open_func(p, &nfs, &bl);
    f->open_paren = p_t(p)->start;
    p_check_next(p, '(');
    if (ismethod) {
        LuaVar *self = p_new_local_var(p, SV_LIT("self"), self_start, self_end, LP_VAR_SELF, decl);
        LP_PUSH(p->ar, &f->params, self);
        p_adjust_local_vars(p, 1);
    }
    p_par_list(p, f, decl);
    f->close_paren = p_t(p)->start;
    p_check_next(p, ')');
    p_statlist(p, &f->body);
    f->last_line = p_line_now(p);
    f->end_kw = p_t(p)->start;
    p_check_match(p, TK_END, TK_FUNCTION, line);
    p_close_func(p);
    return f;
}

static int p_exp_list(Parser *p, LuaNodeList *out) {
    int n = 1;
    LuaNode *e = p_expr(p);
    LP_PUSH(p->ar, out, e);
    while (p_test_next(p, ',')) {
        e = p_expr(p);
        LP_PUSH(p->ar, out, e);
        n++;
    }
    return n;
}

static StrView p_source_text(Parser *p, const Token *t) {
    return lp_dup(p->ar, p->src.ptr + t->start, (size_t)(t->end - t->start));
}

static LuaNode *p_string_node(Parser *p) {
    LuaNode *n = p_new_node(p, LP_STRING, p_t(p)->start);
    n->text = p_source_text(p, p_t(p));
    n->value = p_t(p)->value;
    p_next(p);
    return p_finish(p, n);
}

static LuaNode *p_constructor(Parser *p);

static void p_func_args(Parser *p, LuaNode *call) {
    const int line = p_line_now(p);
    switch (p_t(p)->type) {
        case '(': {
            call->args = LP_ARGS_PARENS;
            call->open = p_t(p)->start;
            p_next(p);
            if (p_t(p)->type != ')') p_exp_list(p, &call->list);
            call->close = p_t(p)->start;
            p_check_match(p, ')', '(', line);
            break;
        }
        case '{': {
            call->args = LP_ARGS_TABLE;
            LuaNode *t = p_constructor(p);
            LP_PUSH(p->ar, &call->list, t);
            break;
        }
        case TK_STRING: {
            call->args = LP_ARGS_STRING;
            LuaNode *s = p_string_node(p);
            LP_PUSH(p->ar, &call->list, s);
            break;
        }
        default:
            p_syntax_error(p, "function arguments expected");
    }
    p_finish(p, call);
}

static LuaNode *p_primary_exp(Parser *p) {
    switch (p_t(p)->type) {
        case '(': {
            const int line = p_line_now(p);
            LuaNode *n = p_new_node(p, LP_PAREN, p_t(p)->start);
            n->open = p_t(p)->start;
            p_next(p);
            n->a = p_expr(p);
            n->close = p_t(p)->start;
            p_check_match(p, ')', '(', line);
            return p_finish(p, n);
        }
        case TK_NAME:
            return p_single_var(p);
        default:
            p_syntax_error(p, "unexpected symbol");
    }
}

static LuaNode *p_yindex(Parser *p, int *close) {
    p_next(p);  // skip '['
    LuaNode *e = p_expr(p);
    *close = p_t(p)->start;
    p_check_next(p, ']');
    return e;
}

static LuaNode *p_suffixed_exp(Parser *p) {
    LuaNode *v = p_primary_exp(p);
    for (;;) {
        switch (p_t(p)->type) {
            case '.':
                v = p_field_sel(p, v, NULL);
                break;
            case '[': {
                LuaNode *ix = p_new_node(p, LP_INDEX, v->start);
                ix->a = v;
                ix->open = p_t(p)->start;
                ix->b = p_yindex(p, &ix->close);
                v = p_finish(p, ix);
                break;
            }
            case ':': {
                LuaNode *c = p_new_node(p, LP_CALL, v->start);
                c->a = v;
                c->method = true;
                p_next(p);
                int ns = 0, ne = 0;
                c->text = p_str_check_name(p, &ns, &ne);
                c->name_start = ns;
                c->name_end = ne;
                p_func_args(p, c);
                v = c;
                break;
            }
            case '(':
            case TK_STRING:
            case '{': {
                LuaNode *c = p_new_node(p, LP_CALL, v->start);
                c->a = v;
                p_func_args(p, c);
                v = c;
                break;
            }
            default:
                return v;
        }
    }
}

static bool p_test_sep(Parser *p, LuaNode *tb) {
    if (p_t(p)->type == ',' || p_t(p)->type == ';') {
        if (tb->fields.len) array_last(&tb->fields).sep = (char)p_t(p)->type;
        p_next(p);
        return true;
    }
    return false;
}
static void p_field(Parser *p, LuaNode *tb) {
    LuaTableField f;
    memset(&f, 0, sizeof f);
    f.start = p_t(p)->start;
    switch (p_t(p)->type) {
        case TK_NAME:
            if (p_lookahead(p) != '=') {
                f.kind = LP_FIELD_POSITIONAL;
                f.value = p_expr(p);
            } else {
                f.kind = LP_FIELD_NAMED;
                f.name = p_t(p)->value;
                f.name_start = p_t(p)->start;
                f.name_end = p_t(p)->end;
                p_next(p);
                p_check_next(p, '=');
                f.value = p_expr(p);
            }
            break;
        case '[': {
            f.kind = LP_FIELD_KEYED;
            int close = 0;
            f.key = p_yindex(p, &close);
            p_check_next(p, '=');
            f.value = p_expr(p);
            break;
        }
        default:
            f.kind = LP_FIELD_POSITIONAL;
            f.value = p_expr(p);
            break;
    }
    f.end = p->prev_end;
    LP_PUSH(p->ar, &tb->fields, f);
}
static LuaNode *p_constructor(Parser *p) {
    const int line = p_line_now(p);
    LuaNode *tb = p_new_node(p, LP_TABLE, p_t(p)->start);
    tb->open = p_t(p)->start;
    p_check_next(p, '{');
    do {
        if (p_t(p)->type == '}') break;
        p_field(p, tb);
    } while (p_test_sep(p, tb));
    tb->close = p_t(p)->start;
    p_check_match(p, '}', '{', line);
    return p_finish(p, tb);
}

static LuaNode *p_simple_exp(Parser *p) {
    const int start = p_t(p)->start;
    LuaNode *n = NULL;
    switch (p_t(p)->type) {
        case TK_FLT:
        case TK_INT:
            n = p_new_node(p, LP_NUMBER, start);
            n->text = p_source_text(p, p_t(p));
            break;
        case TK_STRING:
            return p_string_node(p);
        case TK_NIL:
            n = p_new_node(p, LP_NIL, start);
            break;
        case TK_TRUE:
            n = p_new_node(p, LP_TRUE, start);
            break;
        case TK_FALSE:
            n = p_new_node(p, LP_FALSE, start);
            break;
        case TK_DOTS:
            if (!p->fs->is_vararg) p_syntax_error(p, "cannot use '...' outside a vararg function");
            n = p_new_node(p, LP_VARARG, start);
            break;
        case '{':
            return p_constructor(p);
        case TK_FUNCTION: {
            n = p_new_node(p, LP_FUNCTION, start);
            p_next(p);
            n->func = p_body(p, false, p_line_now(p), n, start, start + 8);
            return p_finish(p, n);
        }
        default:
            return p_suffixed_exp(p);
    }
    p_next(p);
    return p_finish(p, n);
}

static int p_unopr(int op) {
    switch (op) {
        case TK_NOT:
        case '-':
        case '~':
        case '#':
            return 1;
        default:
            return 0;
    }
}
// Left and right priorities (lparser.c's table), 0 for "not a binary operator".
static void p_bin_prio(int op, int *left, int *right, const char **text) {
    *left = *right = 0;
    switch (op) {
        case '+': *left = *right = 10; *text = "+"; break;
        case '-': *left = *right = 10; *text = "-"; break;
        case '*': *left = *right = 11; *text = "*"; break;
        case '%': *left = *right = 11; *text = "%"; break;
        case '^': *left = 14; *right = 13; *text = "^"; break;
        case '/': *left = *right = 11; *text = "/"; break;
        case TK_IDIV: *left = *right = 11; *text = "//"; break;
        case '&': *left = *right = 6; *text = "&"; break;
        case '|': *left = *right = 4; *text = "|"; break;
        case '~': *left = *right = 5; *text = "~"; break;
        case TK_SHL: *left = *right = 7; *text = "<<"; break;
        case TK_SHR: *left = *right = 7; *text = ">>"; break;
        case TK_CONCAT: *left = 9; *right = 8; *text = ".."; break;
        case TK_NE: *left = *right = 3; *text = "~="; break;
        case TK_EQ: *left = *right = 3; *text = "=="; break;
        case '<': *left = *right = 3; *text = "<"; break;
        case TK_LE: *left = *right = 3; *text = "<="; break;
        case '>': *left = *right = 3; *text = ">"; break;
        case TK_GE: *left = *right = 3; *text = ">="; break;
        case TK_AND: *left = *right = 2; *text = "and"; break;
        case TK_OR: *left = *right = 1; *text = "or"; break;
        default: break;
    }
}

// subexpr; returns the first operator it did not take (via *pending).
static LuaNode *p_sub_expr(Parser *p, int limit, int *pending) {
    p_enter_level(p);
    LuaNode *v;
    const int start = p_t(p)->start;
    if (p_unopr(p_t(p)->type)) {
        LuaNode *u = p_new_node(p, LP_UNARY, start);
        const int op = p_t(p)->type;
        u->text = op == TK_NOT ? SV_LIT("not") : op == '-' ? SV_LIT("-") : op == '~' ? SV_LIT("~") : SV_LIT("#");
        p_next(p);
        int dummy = 0;
        u->a = p_sub_expr(p, 12, &dummy);
        v = p_finish(p, u);
        // The operator subexpr returned is re-read below from the current token.
    } else {
        v = p_simple_exp(p);
    }
    int left = 0, right = 0;
    const char *text = "";
    p_bin_prio(p_t(p)->type, &left, &right, &text);
    while (left > 0 && left > limit) {
        LuaNode *b = p_new_node(p, LP_BINARY, v->start);
        b->text = sv_from_cstr(text);
        b->a = v;
        p_next(p);
        int nextop = 0;
        b->b = p_sub_expr(p, right, &nextop);
        v = p_finish(p, b);
        p_bin_prio(p_t(p)->type, &left, &right, &text);
    }
    *pending = left;
    p_leave_level(p);
    return v;
}
static LuaNode *p_expr(Parser *p) {
    int pending = 0;
    return p_sub_expr(p, 0, &pending);
}

static void p_main_func(Parser *p) {
    FuncState fs;
    memset(&fs, 0, sizeof fs);
    BlockCnt bl;
    p_open_func(p, &fs, &bl);
    fs.is_vararg = true;
    const Upval env = {SV_LIT("_ENV"), NULL, false};
    LP_PUSH(p->ar, &fs.upvalues, env);
    jmp_buf jb;
    p->jb = &jb;
    if (setjmp(jb) == 0) {
        p_next_raw(p);
        if (p_t(p)->type == TK_LEXERR) p_raise_lex(p, p_t(p));
        p_statlist(p, &p->r->chunk);
        p->r->chunk.start = p->toks.len == 0 ? 0 : p->toks.items[0].start;
        p->r->chunk.end = p_t(p)->start;
        p_check(p, TK_EOS);
        p_close_func(p);
    }
    // else: only reachable before any statement list could catch it (or from the final checks).
    p->jb = NULL;
}

bool lua_parse_is_reserved(StrView s) {
    for (int i = 0; i < kNumReserved; i++) {
        if (sv_eq_cstr(s, kTokens[i])) return true;
    }
    return false;
}

LuaParseResult *lua_parse(StrView src) {
    LuaParseResult *r = xcalloc(1, sizeof *r);
    arena_init(&r->arena);
    r->first_error_offset = -1;
    size_t start = 0;
    if (src.len >= 3 && (unsigned char)src.ptr[0] == 0xEF && (unsigned char)src.ptr[1] == 0xBB &&
        (unsigned char)src.ptr[2] == 0xBF)
        start = 3;
    if (start < src.len && src.ptr[start] == '#') {
        size_t e = start;
        while (e < src.len && src.ptr[e] != '\n') e++;
        const LuaComment c = {(int)start, (int)e, false, 1};
        LP_PUSH(&r->arena, &r->comments, c);
        r->shebang_end = (int)e;
        start = e;
    }
    Lexer lx;
    memset(&lx, 0, sizeof lx);
    lx.s = src;
    lx.p = start;
    lx.cur = lx.p < src.len ? (unsigned char)src.ptr[lx.p] : kEOZ;
    lx.line = 1;
    lx.comments = &r->comments;
    lx.ar = &r->arena;
    Parser p;
    memset(&p, 0, sizeof p);
    lex_run(&lx, &p.toks);
    str_free(&lx.buff);
    str_free(&lx.fail_msg);
    p.r = r;
    p.ar = &r->arena;
    p.level = 1;
    p.src = src;
    p_main_func(&p);
    array_free(&p.toks);
    array_free(&p.actvar);
    array_free(&p.labels);
    array_free(&p.gotos);
    array_free(&p.readonly);
    str_free(&p.msg);
    return r;
}

void lua_parse_result_free(LuaParseResult *r) {
    if (!r) return;
    arena_free(&r->arena);
    free(r);
}

void lua_parse_format_error(Str *out, StrView chunkname, const LuaParseError *e) {
    if (e->line <= 0) {
        str_append(out, e->message);
        return;
    }
    // luaO_chunkid: "@name" fits in LUA_IDSIZE (60) bytes, or "..." and the tail that fits.
    if (chunkname.len + 1 > 60) {
        str_append_cstr(out, "...");
        str_append(out, sv_tail(chunkname, chunkname.len - 56));
    } else {
        str_append(out, chunkname);
    }
    str_appendf(out, ":%d: ", e->line);
    str_append(out, e->message);
}
