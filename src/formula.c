#include "formula.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"

// Row/column arithmetic on values a file supplied: wraps (two's
// complement) instead of overflowing, so a absurd reference in a
// spreadsheet is a wrong address rather than undefined behaviour.
static int WrapAdd(int a, int b) { return (int)((unsigned)a + (unsigned)b); }

// ============================================================================
// Nodes
// ============================================================================

FormulaAst *formula_ast_new(void) { return (FormulaAst *)xcalloc(1, sizeof(FormulaAst)); }

void formula_ast_free(FormulaAst *node) {
    if (!node) return;
    str_free(&node->text);
    str_free(&node->cell.sheet_name);
    str_free(&node->range_end.sheet_name);
    formula_ast_free(node->lhs);
    formula_ast_free(node->rhs);
    for (size_t i = 0; i < node->nargs; i++) formula_ast_free(node->args[i]);
    free(node->args);
    free(node);
}

static FormulaAstRef RefCopy(const FormulaAstRef *r) {
    FormulaAstRef o = *r;
    o.sheet_name = str_from(str_view(&r->sheet_name));
    return o;
}

static void PushArg(FormulaAst *call, FormulaAst *arg) {
    if (call->nargs == call->args_cap) {
        call->args_cap = call->args_cap ? call->args_cap * 2 : 4;
        call->args = (FormulaAst **)xrealloc(call->args, xmul(call->args_cap, sizeof *call->args));
    }
    call->args[call->nargs++] = arg;
}

// ============================================================================
// Lexer
// ============================================================================

typedef enum TokKind { TOK_END, TOK_NUMBER, TOK_STRING, TOK_IDENT, TOK_OP } TokKind;

typedef struct Token {
    TokKind kind;
    Str text;
    double number;
} Token;

typedef struct Lexer {
    Str s;  // the formula source, NUL-terminated for strtod
    size_t pos;
} Lexer;

// Advances the cursor past any run of whitespace at the current position.
static void SkipSpaces(Lexer *lx) {
    while (lx->pos < lx->s.len && isspace((unsigned char)lx->s.ptr[lx->pos])) lx->pos++;
}

// Lexes a numeric literal starting at the current position.
static Token LexNumber(Lexer *lx) {
    const char *start = str_cstr(&lx->s) + lx->pos;
    char *end = NULL;
    const double val = strtod(start, &end);
    lx->pos += (size_t)(end - start);
    Token t = {TOK_NUMBER, STR_INIT, val};
    return t;
}

// Excel-style string escaping: a doubled `""` inside a quoted string
// is one literal `"`, not two separate tokens' worth of quote. Also
// Excel-style quoted sheet names ('My Sheet'!A1, `quote` = '\''): needed
// because a bare LexIdent stops at the first non-alnum/underscore/$
// character, so a sheet name containing a space or other punctuation
// (extremely common in real XLSX/ODS files) could never otherwise be
// lexed as one token. Doubled `''` is a literal apostrophe, mirroring the
// string literal's own `""` convention (this is exactly Excel's own
// escaping rule for quoted sheet names). A quoted sheet name comes back a
// plain Ident token -- ParsePrimary's existing IsOp("!") branch after an
// Ident already builds a sheet-qualified ref from it, so quoting needs no
// parser changes.
static Token LexQuoted(Lexer *lx, char quote, TokKind kind) {
    lx->pos++;  // opening quote
    Token t = {kind, STR_INIT, 0};
    while (lx->pos < lx->s.len) {
        const char c = lx->s.ptr[lx->pos];
        if (c == quote) {
            if (lx->pos + 1 < lx->s.len && lx->s.ptr[lx->pos + 1] == quote) {
                str_push(&t.text, quote);
                lx->pos += 2;
                continue;
            }
            lx->pos++;  // closing quote
            break;
        }
        str_push(&t.text, c);
        lx->pos++;
    }
    return t;
}

// `$` is accepted mid-run so a cell reference like "$A$1" lexes as a
// single Ident token (formula_parse_cell_address strips the $ signs
// later) -- a plain identifier (function/sheet name) never legitimately
// contains one, so accepting it here unconditionally is harmless.
static Token LexIdent(Lexer *lx) {
    const size_t start = lx->pos;
    while (lx->pos < lx->s.len) {
        const char c = lx->s.ptr[lx->pos];
        if (isalnum((unsigned char)c) || c == '_' || c == '$') lx->pos++;
        else break;
    }
    Token t = {TOK_IDENT, STR_INIT, 0};
    str_append_n(&t.text, lx->s.ptr + start, lx->pos - start);
    return t;
}

// Lexes a one- or two-character operator token starting at the current position.
static Token LexOp(Lexer *lx) {
    Token t = {TOK_OP, STR_INIT, 0};
    if (lx->pos + 1 < lx->s.len) {
        const StrView two = sv_make(lx->s.ptr + lx->pos, 2);
        if (sv_eq_cstr(two, "<>") || sv_eq_cstr(two, "<=") || sv_eq_cstr(two, ">=")) {
            lx->pos += 2;
            str_append(&t.text, two);
            return t;
        }
    }
    str_push(&t.text, lx->s.ptr[lx->pos]);
    lx->pos++;
    return t;
}

// Skips leading whitespace and lexes the next token from the input: a
// TOK_END token once the input is exhausted.
static Token LexNext(Lexer *lx) {
    SkipSpaces(lx);
    if (lx->pos >= lx->s.len) {
        Token t = {TOK_END, STR_INIT, 0};
        return t;
    }
    const char c = lx->s.ptr[lx->pos];
    if (isdigit((unsigned char)c) || (c == '.' && lx->pos + 1 < lx->s.len && isdigit((unsigned char)lx->s.ptr[lx->pos + 1])))
        return LexNumber(lx);
    if (c == '"') return LexQuoted(lx, '"', TOK_STRING);
    if (c == '\'') return LexQuoted(lx, '\'', TOK_IDENT);
    if (isalpha((unsigned char)c) || c == '_' || c == '$') return LexIdent(lx);
    return LexOp(lx);
}

// ============================================================================
// Parser -- recursive descent, precedence climbing tier by tier:
// compare (lowest) -> concat -> add -> mul -> unary -> power -> primary
// (highest). See formula.h's own comment for the unary-vs-power ordering
// deliberate divergence from real Excel.
// ============================================================================

typedef struct Parser {
    Lexer lexer;
    Token cur;
    Str error;
} Parser;

// Consumes the current token and lexes the next one into `cur`.
static void Advance(Parser *p) {
    str_free(&p->cur.text);
    p->cur = LexNext(&p->lexer);
}

// Whether the current token is an operator token matching `s`.
static bool IsOp(const Parser *p, const char *s) { return p->cur.kind == TOK_OP && sv_eq_cstr(str_view(&p->cur.text), s); }

// Records a parse error, keeping only the first one reported. The message
// is the concatenation of `a`, `b` and `c`.
static void Fail3(Parser *p, const char *a, StrView b, const char *c) {
    if (p->error.len > 0) return;
    str_append_cstr(&p->error, a);
    str_append(&p->error, b);
    str_append_cstr(&p->error, c);
}

static void Fail(Parser *p, const char *msg) { Fail3(p, msg, sv_make("", 0), ""); }

static FormulaAst *MakeKind(FormulaAstKind kind) {
    FormulaAst *n = formula_ast_new();
    n->kind = kind;
    return n;
}

static FormulaAst *MakeBinary(FormulaAstOp op, FormulaAst *lhs, FormulaAst *rhs) {
    FormulaAst *n = MakeKind(FORMULA_BINARY_OP);
    n->op = op;
    n->lhs = lhs;
    n->rhs = rhs;
    return n;
}

// Parses an already-lexed identifier as a cell address into `out` (Fail()
// is not called here).
static bool AddressFromIdent(const Str *ident, FormulaAstRef *out) {
    int r, c;
    bool ra, ca;
    if (!formula_parse_cell_address(str_view(ident), &r, &c, &ra, &ca)) return false;
    out->row = r;
    out->col = c;
    out->row_abs = ra;
    out->col_abs = ca;
    return true;
}

// Parses an optional ":addr2" range suffix onto an already-parsed
// `start` ref (which may or may not itself be sheet-qualified --
// range_end always inherits `start`'s sheet_name, matching how "A1:B10"
// and "Sheet2!A1:B10" both only name the sheet once). Takes `*start` over;
// returns a CellRef node if no ':' follows, a Range node if a valid range
// end follows, or NULL on error.
static FormulaAst *FinishRefOrRange(Parser *p, FormulaAstRef start) {
    if (!IsOp(p, ":")) {
        FormulaAst *n = MakeKind(FORMULA_CELL_REF);
        n->cell = start;
        return n;
    }
    Advance(p);
    if (p->cur.kind != TOK_IDENT) {
        Fail(p, "expected range end after ':'");
        str_free(&start.sheet_name);
        return NULL;
    }
    FormulaAstRef end;
    memset(&end, 0, sizeof end);
    if (!AddressFromIdent(&p->cur.text, &end)) {
        Fail3(p, "invalid range end '", str_view(&p->cur.text), "'");
        str_free(&start.sheet_name);
        return NULL;
    }
    end.sheet_name = str_from(str_view(&start.sheet_name));
    Advance(p);
    FormulaAst *n = MakeKind(FORMULA_RANGE);
    n->cell = start;
    n->range_end = end;
    return n;
}

static FormulaAst *ParseCompare(Parser *p);
static FormulaAst *ParseUnary(Parser *p);

static void AsciiUpper(Str *s) {
    for (size_t k = 0; k < s->len; k++) {
        const char c = s->ptr[k];
        if (c >= 'a' && c <= 'z') s->ptr[k] = (char)(c - 'a' + 'A');
    }
}

// The highest-precedence grammar tier: literals, parenthesized
// expressions, function calls, cell references, and ranges. NULL on error.
static FormulaAst *ParsePrimary(Parser *p) {
    if (p->error.len > 0) return NULL;
    if (p->cur.kind == TOK_NUMBER) {
        const double v = p->cur.number;
        Advance(p);
        FormulaAst *n = MakeKind(FORMULA_NUMBER);
        n->number = v;
        return n;
    }
    if (p->cur.kind == TOK_STRING) {
        FormulaAst *n = MakeKind(FORMULA_STRING);
        n->text = p->cur.text;
        str_init(&p->cur.text);
        Advance(p);
        return n;
    }
    if (IsOp(p, "(")) {
        Advance(p);
        FormulaAst *e = ParseCompare(p);
        if (!IsOp(p, ")")) {
            Fail(p, "expected ')'");
            formula_ast_free(e);
            return NULL;
        }
        Advance(p);
        return e;
    }
    if (p->cur.kind == TOK_IDENT) {
        Str ident = p->cur.text;
        str_init(&p->cur.text);
        Str upper = str_from(str_view(&ident));
        AsciiUpper(&upper);
        Advance(p);
        FormulaAst *result = NULL;
        if (sv_eq_cstr(str_view(&upper), "TRUE") || sv_eq_cstr(str_view(&upper), "FALSE")) {
            // Real producers write both the bare literal ("TRUE") and
            // the zero-arg function-call form ("TRUE()") -- confirmed
            // directly against real LibreOffice XLSX/ODS exports
            // (LO always emits the call form). Consume an optional
            // "()" so both parse to the same Bool node; a genuinely
            // user-defined 0-arg function happening to be named
            // TRUE/FALSE is not a real-world concern (both are
            // reserved words in every spreadsheet application this
            // engine targets).
            const bool v = sv_eq_cstr(str_view(&upper), "TRUE");
            if (IsOp(p, "(")) {
                Advance(p);
                if (!IsOp(p, ")")) {
                    Fail3(p, "expected ')' after ", str_view(&upper), "(");
                    goto done;
                }
                Advance(p);
            }
            result = MakeKind(FORMULA_BOOL);
            result->boolean = v;
            goto done;
        }
        if (IsOp(p, "(")) {
            Advance(p);
            FormulaAst *call = MakeKind(FORMULA_FUNCTION_CALL);
            if (!IsOp(p, ")")) {
                PushArg(call, ParseCompare(p));
                while (IsOp(p, ",")) {
                    Advance(p);
                    PushArg(call, ParseCompare(p));
                }
            }
            if (!IsOp(p, ")")) {
                Fail(p, "expected ')' after function arguments");
                formula_ast_free(call);
                goto done;
            }
            Advance(p);
            call->text = upper;
            str_init(&upper);
            result = call;
            goto done;
        }
        if (IsOp(p, "!")) {
            Advance(p);
            if (p->cur.kind != TOK_IDENT) {
                Fail(p, "expected cell reference after '!'");
                goto done;
            }
            FormulaAstRef ref;
            memset(&ref, 0, sizeof ref);
            if (!AddressFromIdent(&p->cur.text, &ref)) {
                Fail3(p, "invalid cell reference '", str_view(&p->cur.text), "'");
                goto done;
            }
            ref.sheet_name = ident;
            str_init(&ident);
            Advance(p);
            result = FinishRefOrRange(p, ref);
            goto done;
        }
        {
            FormulaAstRef ref;
            memset(&ref, 0, sizeof ref);
            if (AddressFromIdent(&ident, &ref)) {
                result = FinishRefOrRange(p, ref);
                goto done;
            }
        }
        Fail3(p, "unknown identifier '", str_view(&ident), "'");
    done:
        str_free(&ident);
        str_free(&upper);
        return result;
    }
    Fail(p, "unexpected token in formula");
    return NULL;
}

// An optional right-associative '^' power expression over a primary operand.
static FormulaAst *ParsePower(Parser *p) {
    FormulaAst *base = ParsePrimary(p);
    if (IsOp(p, "^")) {
        Advance(p);
        FormulaAst *exp = ParseUnary(p);  // right-assoc: "2^-3" is valid
        return MakeBinary(FORMULA_POW, base, exp);
    }
    return base;
}

// An optional leading unary minus, otherwise falls through to power/primary parsing.
static FormulaAst *ParseUnary(Parser *p) {
    if (p->error.len > 0) return NULL;
    if (IsOp(p, "-")) {
        Advance(p);
        FormulaAst *n = MakeKind(FORMULA_UNARY_OP);
        n->op = FORMULA_NEG;
        n->lhs = ParseUnary(p);
        return n;
    }
    return ParsePower(p);
}

// A left-associative chain of '*'/'/' multiplication and division.
static FormulaAst *ParseMul(Parser *p) {
    FormulaAst *lhs = ParseUnary(p);
    while (IsOp(p, "*") || IsOp(p, "/")) {
        const FormulaAstOp op = IsOp(p, "*") ? FORMULA_MUL : FORMULA_DIV;
        Advance(p);
        FormulaAst *rhs = ParseUnary(p);
        lhs = MakeBinary(op, lhs, rhs);
    }
    return lhs;
}

// A left-associative chain of '+'/'-' addition and subtraction.
static FormulaAst *ParseAdd(Parser *p) {
    FormulaAst *lhs = ParseMul(p);
    while (IsOp(p, "+") || IsOp(p, "-")) {
        const FormulaAstOp op = IsOp(p, "+") ? FORMULA_ADD : FORMULA_SUB;
        Advance(p);
        FormulaAst *rhs = ParseMul(p);
        lhs = MakeBinary(op, lhs, rhs);
    }
    return lhs;
}

// A left-associative chain of '&' string concatenation.
static FormulaAst *ParseConcat(Parser *p) {
    FormulaAst *lhs = ParseAdd(p);
    while (IsOp(p, "&")) {
        Advance(p);
        FormulaAst *rhs = ParseAdd(p);
        lhs = MakeBinary(FORMULA_CONCAT, lhs, rhs);
    }
    return lhs;
}

// The lowest-precedence grammar tier: a chain of comparison operators (=, <>, <, >, <=, >=).
static FormulaAst *ParseCompare(Parser *p) {
    FormulaAst *lhs = ParseConcat(p);
    for (;;) {
        FormulaAstOp op;
        if (IsOp(p, "=")) op = FORMULA_EQ;
        else if (IsOp(p, "<>")) op = FORMULA_NE;
        else if (IsOp(p, "<=")) op = FORMULA_LE;
        else if (IsOp(p, ">=")) op = FORMULA_GE;
        else if (IsOp(p, "<")) op = FORMULA_LT;
        else if (IsOp(p, ">")) op = FORMULA_GT;
        else break;
        Advance(p);
        FormulaAst *rhs = ParseConcat(p);
        lhs = MakeBinary(op, lhs, rhs);
    }
    return lhs;
}

FormulaAst *formula_parse(StrView text, Str *error) {
    Parser p;
    memset(&p, 0, sizeof p);
    str_append(&p.lexer.s, text);
    str_reserve(&p.lexer.s, 1);  // (so str_cstr has a buffer even for "")
    Advance(&p);
    FormulaAst *node = ParseCompare(&p);
    if (p.error.len > 0) {
        if (error) str_set(error, str_view(&p.error));
        formula_ast_free(node);
        node = NULL;
    } else if (p.cur.kind != TOK_END) {
        if (error) str_set(error, SV_LIT("unexpected trailing input in formula"));
        formula_ast_free(node);
        node = NULL;
    }
    str_free(&p.cur.text);
    str_free(&p.error);
    str_free(&p.lexer.s);
    return node;
}

int formula_column_letters_to_index(StrView letters) {
    int result = 0;
    for (size_t k = 0; k < letters.len; k++) {
        const char c = letters.ptr[k];
        if (c < 'A' || c > 'Z') return -1;
        result = (int)((unsigned)result * 26u + (unsigned)(c - 'A' + 1));
    }
    return WrapAdd(result, -1);
}

Str formula_column_index_to_letters(int col) {
    char buf[16];
    size_t at = sizeof buf;
    int n = WrapAdd(col, 1);
    while (n > 0) {
        const int rem = (n - 1) % 26;
        buf[--at] = (char)('A' + rem);
        n = (n - 1) / 26;
    }
    return str_from(sv_make(buf + at, sizeof buf - at));
}

bool formula_parse_cell_address(StrView text, int *row, int *col, bool *row_abs, bool *col_abs) {
    size_t i = 0;
    const size_t n = text.len;
    *row_abs = *col_abs = false;
    if (i < n && text.ptr[i] == '$') {
        *col_abs = true;
        i++;
    }
    const size_t letters_start = i;
    while (i < n && isalpha((unsigned char)text.ptr[i])) i++;
    if (i == letters_start) return false;
    Str letters = str_from(sv_make(text.ptr + letters_start, i - letters_start));
    AsciiUpper(&letters);
    if (i < n && text.ptr[i] == '$') {
        *row_abs = true;
        i++;
    }
    const size_t digits_start = i;
    while (i < n && isdigit((unsigned char)text.ptr[i])) i++;
    if (i == digits_start || i != n) {
        str_free(&letters);
        return false;
    }
    Str digits = str_from(sv_make(text.ptr + digits_start, i - digits_start));
    const int row1 = atoi(str_cstr(&digits));
    str_free(&digits);
    if (row1 < 1) {
        str_free(&letters);
        return false;
    }
    const int c = formula_column_letters_to_index(str_view(&letters));
    str_free(&letters);
    if (c < 0) return false;
    *col = c;
    *row = row1 - 1;
    return true;
}

Str formula_cell_address_to_string(int row, int col) {
    Str s = formula_column_index_to_letters(col);
    str_appendf(&s, "%d", WrapAdd(row, 1));
    return s;
}

// ============================================================================
// Serialization -- AST back to text. Two consumers: sheet_xlsx.cpp's
// shared-formula expansion (native style, round-tripping through this
// engine's own parser) and sheet_ods.cpp's save-back (ods_style, ODF
// bracket-ref syntax). See formula.h's own comments for why parens are
// always added rather than computed minimally.
// ============================================================================

// Whether `name` must be single-quoted when serialized (empty or
// containing non alnum/'_'/'$' characters).
static bool SheetNameNeedsQuote(const Str *name) {
    if (name->len == 0) return true;
    for (size_t k = 0; k < name->len; k++) {
        const char c = name->ptr[k];
        if (!(isalnum((unsigned char)c) || c == '_' || c == '$')) return true;
    }
    return false;
}

// Formats a sheet name for serialization: single-quoted (any embedded
// apostrophe doubled) only if it needs to be.
static void FormatSheetName(Str *out, const Str *name) {
    if (!SheetNameNeedsQuote(name)) {
        str_append(out, str_view(name));
        return;
    }
    str_push(out, '\'');
    for (size_t k = 0; k < name->len; k++) {
        if (name->ptr[k] == '\'') str_append_cstr(out, "''");
        else str_push(out, name->ptr[k]);
    }
    str_push(out, '\'');
}

// A cell reference's address text ("A1", "$A$1", ...), without any sheet qualifier.
static void FormatCellRefText(Str *out, const FormulaAstRef *ref) {
    if (ref->col_abs) str_push(out, '$');
    Str letters = formula_column_index_to_letters(ref->col);
    str_append(out, str_view(&letters));
    str_free(&letters);
    if (ref->row_abs) str_push(out, '$');
    str_appendf(out, "%d", WrapAdd(ref->row, 1));
}

// A FormulaAstOp's formula-text operator symbol ("+", "<>"), or "" for an unrecognized value.
static const char *OpToText(FormulaAstOp op) {
    switch (op) {
        case FORMULA_ADD: return "+";
        case FORMULA_SUB: return "-";
        case FORMULA_MUL: return "*";
        case FORMULA_DIV: return "/";
        case FORMULA_POW: return "^";
        case FORMULA_CONCAT: return "&";
        case FORMULA_EQ: return "=";
        case FORMULA_NE: return "<>";
        case FORMULA_LT: return "<";
        case FORMULA_GT: return ">";
        case FORMULA_LE: return "<=";
        case FORMULA_GE: return ">=";
        case FORMULA_NEG: return "-";
    }
    return "";
}

// A cell reference in this engine's native syntax ("A1" or "Sheet2!A1").
static void SerializeCellRefNative(Str *out, const FormulaAstRef *ref) {
    if (ref->sheet_name.len > 0) {
        FormatSheetName(out, &ref->sheet_name);
        str_push(out, '!');
    }
    FormatCellRefText(out, ref);
}

// ODS bracket form: "[.A1]" (same sheet) or "[Sheet2.A1]" (qualified). A
// range's end side is always left unqualified ("[Sheet2.A1:.B2]") --
// range_end.sheet_name always mirrors start's (see FinishRefOrRange), so
// there's never a genuinely different end-sheet to print here. `end` is
// NULL for a single cell.
static void SerializeRefOds(Str *out, const FormulaAstRef *start, const FormulaAstRef *end) {
    str_push(out, '[');
    if (start->sheet_name.len > 0) FormatSheetName(out, &start->sheet_name);
    str_push(out, '.');
    FormatCellRefText(out, start);
    if (end) {
        str_append_cstr(out, ":.");
        FormatCellRefText(out, end);
    }
    str_push(out, ']');
}

// Serializes an AST node and its subtree, in either native or ODS-bracket style.
static void SerializeImpl(Str *out, const FormulaAst *node, bool ods_style) {
    switch (node->kind) {
        case FORMULA_NUMBER: {
            char buf[64];
            snprintf(buf, sizeof(buf), "%.10g", node->number);
            str_append_cstr(out, buf);
            return;
        }
        case FORMULA_STRING:
            str_push(out, '"');
            for (size_t k = 0; k < node->text.len; k++) {
                if (node->text.ptr[k] == '"') str_append_cstr(out, "\"\"");
                else str_push(out, node->text.ptr[k]);
            }
            str_push(out, '"');
            return;
        case FORMULA_BOOL: str_append_cstr(out, node->boolean ? "TRUE" : "FALSE"); return;
        case FORMULA_CELL_REF:
            if (ods_style) SerializeRefOds(out, &node->cell, NULL);
            else SerializeCellRefNative(out, &node->cell);
            return;
        case FORMULA_RANGE:
            if (ods_style) {
                SerializeRefOds(out, &node->cell, &node->range_end);
            } else {
                SerializeCellRefNative(out, &node->cell);
                str_push(out, ':');
                FormatCellRefText(out, &node->range_end);
            }
            return;
        case FORMULA_UNARY_OP:
            str_append_cstr(out, "-(");
            SerializeImpl(out, node->lhs, ods_style);
            str_push(out, ')');
            return;
        case FORMULA_BINARY_OP:
            str_push(out, '(');
            SerializeImpl(out, node->lhs, ods_style);
            str_append_cstr(out, OpToText(node->op));
            SerializeImpl(out, node->rhs, ods_style);
            str_push(out, ')');
            return;
        case FORMULA_FUNCTION_CALL: {
            str_append(out, str_view(&node->text));
            str_push(out, '(');
            for (size_t i = 0; i < node->nargs; i++) {
                if (i) str_push(out, ods_style ? ';' : ',');
                SerializeImpl(out, node->args[i], ods_style);
            }
            str_push(out, ')');
            return;
        }
    }
}

Str formula_serialize(const FormulaAst *node, bool ods_style) {
    Str out = STR_INIT;
    if (node) SerializeImpl(&out, node, ods_style);
    return out;
}

static void ShiftRef(FormulaAstRef *ref, int dr, int dc) {
    if (!ref->row_abs) ref->row = WrapAdd(ref->row, dr);
    if (!ref->col_abs) ref->col = WrapAdd(ref->col, dc);
}

// A deep copy of `node`, shifted when `shift` (else copied as it is). Which
// children a node's own shift reaches follows its kind: an operator's
// operands and a call's arguments; anything else a node carries is copied
// unshifted.
static FormulaAst *ShiftCopy(const FormulaAst *node, int dr, int dc, bool shift) {
    if (!node) return NULL;
    FormulaAst *n = formula_ast_new();
    n->kind = node->kind;
    n->number = node->number;
    n->text = str_from(str_view(&node->text));
    n->boolean = node->boolean;
    n->cell = RefCopy(&node->cell);
    n->range_end = RefCopy(&node->range_end);
    n->op = node->op;
    const bool kids = shift && (n->kind == FORMULA_UNARY_OP || n->kind == FORMULA_BINARY_OP);
    n->lhs = ShiftCopy(node->lhs, dr, dc, kids);
    n->rhs = ShiftCopy(node->rhs, dr, dc, shift && n->kind == FORMULA_BINARY_OP);
    for (size_t i = 0; i < node->nargs; i++) PushArg(n, ShiftCopy(node->args[i], dr, dc, shift && n->kind == FORMULA_FUNCTION_CALL));
    if (shift && n->kind == FORMULA_CELL_REF) ShiftRef(&n->cell, dr, dc);
    if (shift && n->kind == FORMULA_RANGE) {
        ShiftRef(&n->cell, dr, dc);
        ShiftRef(&n->range_end, dr, dc);
    }
    return n;
}

FormulaAst *formula_shift_refs(const FormulaAst *node, int dr, int dc) { return ShiftCopy(node, dr, dc, true); }
