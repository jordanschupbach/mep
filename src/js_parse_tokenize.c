// Port of acorn 8.15.0 (MIT): token types, token contexts, the tokenizer,
// parser utilities, node construction and scope tracking. See
// js_parse_parser.h.

#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE  // strtod_l / newlocale under -std=c17
#endif

#include <limits.h>
#include <locale.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#ifdef __APPLE__
#include <xlocale.h>
#endif

#include "js_parse_parser.h"

// acorn's charCodeAt() past the end is NaN; INT_MIN stands in for it (it
// fails every `x >= lo && x <= hi` test, the sites that compare it
// otherwise handle it explicitly).
#define kNaN INT_MIN

// ---------------------------------------------------------------- UTF-16 helpers

static void AppendCodePoint16(JspU16Buf *out, int code) {
    // acorn's codePointToString; NaN (kNaN) comes out as U+10000 there.
    if (code == kNaN) {
        jsp_u16_push(out, 0xD800);
        jsp_u16_push(out, 0xDC00);
        return;
    }
    if (code <= 0xFFFF) {
        jsp_u16_push(out, (uint16_t)code);
        return;
    }
    int c = code - 0x10000;
    jsp_u16_push(out, (uint16_t)((c >> 10) + 0xD800));
    jsp_u16_push(out, (uint16_t)((c & 1023) + 0xDC00));
}

// CodePointToString, in p->tmp (for error messages).
static StrView CodePointToString(JsParser *p, int code) {
    JspU16Buf b = {NULL, 0, 0};
    AppendCodePoint16(&b, code);
    Str s = STR_INIT;
    jsp_to_wtf8(&s, jsp_u16_view(&b));
    free(b.items);
    StrView r = jsp_tmp_str(p, str_view(&s));
    str_free(&s);
    return r;
}

// ---------------------------------------------------------------- token types

// label, keyword, beforeExpr, startsExpr, isLoop, isAssign, prefix, postfix, binop
const JsTokenType jt_num = {"num", NULL, false, true, false, false, false, false, -1};
const JsTokenType jt_regexp = {"regexp", NULL, false, true, false, false, false, false, -1};
const JsTokenType jt_string = {"string", NULL, false, true, false, false, false, false, -1};
const JsTokenType jt_name = {"name", NULL, false, true, false, false, false, false, -1};
const JsTokenType jt_privateId = {"privateId", NULL, false, true, false, false, false, false, -1};
const JsTokenType jt_eof = {"eof", NULL, false, false, false, false, false, false, -1};
const JsTokenType jt_bracketL = {"[", NULL, true, true, false, false, false, false, -1};
const JsTokenType jt_bracketR = {"]", NULL, false, false, false, false, false, false, -1};
const JsTokenType jt_braceL = {"{", NULL, true, true, false, false, false, false, -1};
const JsTokenType jt_braceR = {"}", NULL, false, false, false, false, false, false, -1};
const JsTokenType jt_parenL = {"(", NULL, true, true, false, false, false, false, -1};
const JsTokenType jt_parenR = {")", NULL, false, false, false, false, false, false, -1};
const JsTokenType jt_comma = {",", NULL, true, false, false, false, false, false, -1};
const JsTokenType jt_semi = {";", NULL, true, false, false, false, false, false, -1};
const JsTokenType jt_colon = {":", NULL, true, false, false, false, false, false, -1};
const JsTokenType jt_dot = {".", NULL, false, false, false, false, false, false, -1};
const JsTokenType jt_question = {"?", NULL, true, false, false, false, false, false, -1};
const JsTokenType jt_questionDot = {"?.", NULL, false, false, false, false, false, false, -1};
const JsTokenType jt_arrow = {"=>", NULL, true, false, false, false, false, false, -1};
const JsTokenType jt_template_ = {"template", NULL, false, false, false, false, false, false, -1};
const JsTokenType jt_invalidTemplate = {"invalidTemplate", NULL, false, false, false, false, false, false, -1};
const JsTokenType jt_ellipsis = {"...", NULL, true, false, false, false, false, false, -1};
const JsTokenType jt_backQuote = {"`", NULL, false, true, false, false, false, false, -1};
const JsTokenType jt_dollarBraceL = {"${", NULL, true, true, false, false, false, false, -1};
const JsTokenType jt_eq = {"=", NULL, true, false, false, true, false, false, -1};
const JsTokenType jt_assign = {"_=", NULL, true, false, false, true, false, false, -1};
const JsTokenType jt_incDec = {"++/--", NULL, false, true, false, false, true, true, -1};
const JsTokenType jt_prefix = {"!/~", NULL, true, true, false, false, true, false, -1};
const JsTokenType jt_logicalOR = {"||", NULL, true, false, false, false, false, false, 1};
const JsTokenType jt_logicalAND = {"&&", NULL, true, false, false, false, false, false, 2};
const JsTokenType jt_bitwiseOR = {"|", NULL, true, false, false, false, false, false, 3};
const JsTokenType jt_bitwiseXOR = {"^", NULL, true, false, false, false, false, false, 4};
const JsTokenType jt_bitwiseAND = {"&", NULL, true, false, false, false, false, false, 5};
const JsTokenType jt_equality = {"==/!=/===/!==", NULL, true, false, false, false, false, false, 6};
const JsTokenType jt_relational = {"</>/<=/>=", NULL, true, false, false, false, false, false, 7};
const JsTokenType jt_bitShift = {"<</>>/>>>", NULL, true, false, false, false, false, false, 8};
const JsTokenType jt_plusMin = {"+/-", NULL, true, true, false, false, true, false, 9};
const JsTokenType jt_modulo = {"%", NULL, true, false, false, false, false, false, 10};
const JsTokenType jt_star = {"*", NULL, true, false, false, false, false, false, 10};
const JsTokenType jt_slash = {"/", NULL, true, false, false, false, false, false, 10};
const JsTokenType jt_starstar = {"**", NULL, true, false, false, false, false, false, -1};
const JsTokenType jt_coalesce = {"??", NULL, true, false, false, false, false, false, 1};
const JsTokenType jt__break = {"break", "break", false, false, false, false, false, false, -1};
const JsTokenType jt__case = {"case", "case", true, false, false, false, false, false, -1};
const JsTokenType jt__catch = {"catch", "catch", false, false, false, false, false, false, -1};
const JsTokenType jt__continue = {"continue", "continue", false, false, false, false, false, false, -1};
const JsTokenType jt__debugger = {"debugger", "debugger", false, false, false, false, false, false, -1};
const JsTokenType jt__default = {"default", "default", true, false, false, false, false, false, -1};
const JsTokenType jt__do = {"do", "do", true, false, true, false, false, false, -1};
const JsTokenType jt__else = {"else", "else", true, false, false, false, false, false, -1};
const JsTokenType jt__finally_ = {"finally", "finally", false, false, false, false, false, false, -1};
const JsTokenType jt__for = {"for", "for", false, false, true, false, false, false, -1};
const JsTokenType jt__function = {"function", "function", false, true, false, false, false, false, -1};
const JsTokenType jt__if = {"if", "if", false, false, false, false, false, false, -1};
const JsTokenType jt__return = {"return", "return", true, false, false, false, false, false, -1};
const JsTokenType jt__switch = {"switch", "switch", false, false, false, false, false, false, -1};
const JsTokenType jt__throw = {"throw", "throw", true, false, false, false, false, false, -1};
const JsTokenType jt__try_ = {"try", "try", false, false, false, false, false, false, -1};
const JsTokenType jt__var = {"var", "var", false, false, false, false, false, false, -1};
const JsTokenType jt__const = {"const", "const", false, false, false, false, false, false, -1};
const JsTokenType jt__while = {"while", "while", false, false, true, false, false, false, -1};
const JsTokenType jt__with = {"with", "with", false, false, false, false, false, false, -1};
const JsTokenType jt__new = {"new", "new", true, true, false, false, false, false, -1};
const JsTokenType jt__this = {"this", "this", false, true, false, false, false, false, -1};
const JsTokenType jt__super = {"super", "super", false, true, false, false, false, false, -1};
const JsTokenType jt__class = {"class", "class", false, true, false, false, false, false, -1};
const JsTokenType jt__extends = {"extends", "extends", true, false, false, false, false, false, -1};
const JsTokenType jt__export = {"export", "export", false, false, false, false, false, false, -1};
const JsTokenType jt__import = {"import", "import", false, true, false, false, false, false, -1};
const JsTokenType jt__null = {"null", "null", false, true, false, false, false, false, -1};
const JsTokenType jt__true = {"true", "true", false, true, false, false, false, false, -1};
const JsTokenType jt__false = {"false", "false", false, true, false, false, false, false, -1};
const JsTokenType jt__in = {"in", "in", true, false, false, false, false, false, 7};
const JsTokenType jt__instanceof = {"instanceof", "instanceof", true, false, false, false, false, false, 7};
const JsTokenType jt__typeof = {"typeof", "typeof", true, true, false, false, true, false, -1};
const JsTokenType jt__void = {"void", "void", true, true, false, false, true, false, -1};
const JsTokenType jt__delete = {"delete", "delete", true, true, false, false, true, false, -1};
const JsTokenType jt_jsxName = {"jsxName", NULL, false, false, false, false, false, false, -1};
const JsTokenType jt_jsxText = {"jsxText", NULL, true, false, false, false, false, false, -1};
const JsTokenType jt_jsxTagStart = {"jsxTagStart", NULL, false, true, false, false, false, false, -1};
const JsTokenType jt_jsxTagEnd = {"jsxTagEnd", NULL, false, false, false, false, false, false, -1};

const JsTokenType *jt_keyword(StrView w) {
    static const JsTokenType *const all[] = {&jt__break, &jt__case,   &jt__catch, &jt__continue, &jt__debugger,
                                             &jt__default, &jt__do,   &jt__else,  &jt__finally_, &jt__for,
                                             &jt__function, &jt__if,  &jt__return, &jt__switch,  &jt__throw,
                                             &jt__try_,  &jt__var,    &jt__const, &jt__while,    &jt__with,
                                             &jt__new,   &jt__this,   &jt__super, &jt__class,    &jt__extends,
                                             &jt__export, &jt__import, &jt__null, &jt__true,     &jt__false,
                                             &jt__in,    &jt__instanceof, &jt__typeof, &jt__void, &jt__delete};
    for (size_t i = 0; i < sizeof all / sizeof all[0]; i++)
        if (sv_eq_cstr(w, all[i]->keyword)) return all[i];
    return NULL;
}

// token, isExpr, preserveSpace, override(template), generator
const JsTokContext jc_b_stat = {"{", false, false, false, false};
const JsTokContext jc_b_expr = {"{", true, false, false, false};
const JsTokContext jc_b_tmpl = {"${", false, false, false, false};
const JsTokContext jc_p_stat = {"(", false, false, false, false};
const JsTokContext jc_p_expr = {"(", true, false, false, false};
const JsTokContext jc_q_tmpl = {"`", true, true, true, false};
const JsTokContext jc_f_stat = {"function", false, false, false, false};
const JsTokContext jc_f_expr = {"function", true, false, false, false};
const JsTokContext jc_f_expr_gen = {"function", true, false, false, true};
const JsTokContext jc_f_gen = {"function", false, false, false, true};
const JsTokContext jc_j_oTag = {"<tag", false, false, false, false};
const JsTokContext jc_j_cTag = {"</tag", false, false, false, false};
const JsTokContext jc_j_expr = {"<tag>...</tag>", true, true, false, false};

static bool IsFunctionCtx(const JsTokContext *c) { return c && strcmp(c->token, "function") == 0; }

static bool IsNewLine(int code) { return code == 10 || code == 13 || code == 0x2028 || code == 0x2029; }

static bool IsNonAsciiWhitespace(int ch) {
    return ch == 0x1680 || (ch >= 0x2000 && ch <= 0x200a) || ch == 0x202f || ch == 0x205f || ch == 0x3000 ||
           ch == 0xfeff;
}

// JavaScript's \s
static bool IsJsSpace(int ch) {
    return ch == 9 || ch == 10 || ch == 11 || ch == 12 || ch == 13 || ch == 32 || ch == 0xa0 || ch == 0x2028 ||
           ch == 0x2029 || IsNonAsciiWhitespace(ch);
}

static const char *const kEcma5Keywords[] = {"break", "case",   "catch",  "continue", "debugger", "default", "do",
                                             "else",  "finally", "for",   "function", "if",       "return",  "switch",
                                             "throw", "try",    "var",    "while",    "with",     "null",    "true",
                                             "false", "instanceof", "typeof", "void", "delete",   "new",     "in",
                                             "this"};

// ---------------------------------------------------------------- parser state

static void push_name(JspNameArray *a, const char *w) { array_push(a, sv_from_cstr(w)); }

static void copy_names(JspNameArray *dst, const JspNameArray *src) {
    for (size_t i = 0; i < src->len; i++) array_push(dst, src->items[i]);
}

void jsp_init(JsParser *p, const JspVt *vt, const JsParseOptions *o, const uint16_t *in, int inLen,
              JsParseResult *r) {
    memset(p, 0, sizeof *p);
    p->vt = vt;
    p->arena = &r->arena;
    arena_init(&p->tmp);
    p->out = r;
    p->input = in;
    p->inputLen = inLen;
    p->type = &jt_eof;
    // C++ default member initializers
    p->exprAllowed = true;
    p->potentialArrowAt = -1;
    p->curAllowArrowReturnType = true;  // TsParser's (unused otherwise)

    p->ecmaVersion = o->ecma_version;
    if (p->ecmaVersion >= 2015 && p->ecmaVersion < 100000000) p->ecmaVersion -= 2009;
    p->sourceType = o->source_type;
    p->allowReserved = p->ecmaVersion < 5;
    p->allowHashBang = o->allow_hash_bang < 0 ? p->ecmaVersion >= 14 : o->allow_hash_bang != 0;
    p->allowReturnOutsideFunction = o->allow_return_outside_function;
    p->allowImportExportEverywhere = o->allow_import_export_everywhere;
    p->allowAwaitOutsideFunction = o->allow_await_outside_function > 0;
    p->allowSuperOutsideMethod = o->allow_super_outside_method;
    p->checkPrivateFields = o->check_private_fields;
    p->preserveParens = o->preserve_parens;
    p->recover = o->recover;
    p->collectTokens = o->tokens;
    p->maxDepth = o->max_depth;
    p->keywordSet = p->ecmaVersion >= 6 ? 6 : p->sourceType == JS_SOURCE_MODULE ? 50 : 5;

    JspNameArray reserved = {NULL, 0, 0};
    if (!p->allowReserved) {
        static const char *const r3[] = {"abstract", "boolean", "byte", "char", "class", "double", "enum", "export",
                                         "extends", "final", "float", "goto", "implements", "import", "int",
                                         "interface", "long", "native", "package", "private", "protected",
                                         "public", "short", "static", "super", "synchronized", "throws",
                                         "transient", "volatile"};
        static const char *const r5[] = {"class", "enum", "extends", "super", "const", "export", "import"};
        if (p->ecmaVersion >= 6) {
            push_name(&reserved, "enum");
        } else if (p->ecmaVersion == 5) {
            for (size_t i = 0; i < sizeof r5 / sizeof r5[0]; i++) push_name(&reserved, r5[i]);
        } else {
            for (size_t i = 0; i < sizeof r3 / sizeof r3[0]; i++) push_name(&reserved, r3[i]);
        }
        if (p->sourceType == JS_SOURCE_MODULE) push_name(&reserved, "await");
    }
    copy_names(&p->reservedWords, &reserved);
    copy_names(&p->reservedWordsStrict, &reserved);
    static const char *const strictWords[] = {"implements", "interface", "let",    "package", "private",
                                              "protected",  "public",    "static", "yield"};
    for (size_t i = 0; i < sizeof strictWords / sizeof strictWords[0]; i++)
        push_name(&p->reservedWordsStrict, strictWords[i]);
    copy_names(&p->reservedWordsStrictBind, &p->reservedWordsStrict);
    push_name(&p->reservedWordsStrictBind, "eval");
    push_name(&p->reservedWordsStrictBind, "arguments");
    array_free(&reserved);

    p->pos = p->lineStart = 0;
    p->curLine = 1;
    p->start = p->end = p->pos;
    p->startLoc = p->endLoc = jsp_curPosition(p);
    p->lastTokStart = p->lastTokEnd = p->pos;
    array_push(&p->context, &jc_b_stat);
    p->exprAllowed = true;
    p->inModule = p->sourceType == JS_SOURCE_MODULE;
    p->strict = p->inModule || jsp_strictDirective(p, p->pos);
    if (p->pos == 0 && p->allowHashBang && p->inputLen >= 2 && p->input[0] == '#' && p->input[1] == '!')
        jsp_skipLineComment(p, 2);
    jsp_enterScope(p, SCOPE_TOP);
}

static void free_scope(JspScope *s) {
    array_free(&s->var);
    array_free(&s->lexical);
    array_free(&s->functions);
}

static void free_private_scope(JspPrivateNameScope *s) {
    array_free(&s->declared);
    array_free(&s->used);
}

void jsp_destroy(JsParser *p) {
    array_free(&p->reservedWords);
    array_free(&p->reservedWordsStrict);
    array_free(&p->reservedWordsStrictBind);
    str_free(&p->value);
    str_free(&p->bigintValue);
    str_free(&p->regexPattern);
    str_free(&p->regexFlags);
    array_free(&p->context);
    array_free(&p->labels);
    array_free(&p->undefinedExports);
    for (size_t i = 0; i < p->scopeStack.len; i++) free_scope(&p->scopeStack.items[i]);
    array_free(&p->scopeStack);
    for (size_t i = 0; i < p->privateNameStack.len; i++) free_private_scope(&p->privateNameStack.items[i]);
    array_free(&p->privateNameStack);
    for (size_t i = 0; i < sizeof p->buf16 / sizeof p->buf16[0]; i++) {
        free(p->buf16[i].items);
        p->buf16[i].items = NULL;
        p->buf16[i].len = p->buf16[i].cap = 0;
    }
    for (size_t i = 0; i < sizeof p->buf8 / sizeof p->buf8[0]; i++) str_free(&p->buf8[i]);
    array_free(&p->snap_ctx);
    array_free(&p->snap_labels);
    str_free(&p->snap_chars);
    array_free(&p->tsNotArrowAt);
    arena_free(&p->tmp);
}

int jsp_charAt(const JsParser *p, int i) { return i >= 0 && i < p->inputLen ? p->input[(size_t)i] : -1; }

JsPos jsp_curPosition(const JsParser *p) {
    JsPos r;
    r.line = (uint32_t)p->curLine;
    r.column = (uint32_t)(p->pos - p->lineStart);
    return r;
}

bool jsp_value_is(const JsParser *p, const char *lit) { return sv_eq_cstr(str_view(&p->value), lit); }

bool jsp_lineBreakIn(const JsParser *p, int a, int b) {
    if (a < 0) a = 0;
    if (b > p->inputLen) b = p->inputLen;
    for (int i = a; i < b; ++i)
        if (IsNewLine(p->input[(size_t)i])) return true;
    return false;
}

// skipWhiteSpace = /(?:\s|\/\/.*|\/\*[^]*?\*\/)*/g
int jsp_skipWhiteSpaceAt(const JsParser *p, int pos) {
    const int inputLen = p->inputLen;
    const uint16_t *input = p->input;
    for (;;) {
        if (pos >= inputLen) return pos;
        int c = input[(size_t)pos];
        if (IsJsSpace(c)) {
            ++pos;
            continue;
        }
        if (c == '/' && pos + 1 < inputLen) {
            int n = input[(size_t)(pos + 1)];
            if (n == '/') {
                pos += 2;
                while (pos < inputLen && !IsNewLine(input[(size_t)pos])) ++pos;
                continue;
            }
            if (n == '*') {
                int q = pos + 2;
                bool found = false;
                for (; q + 1 < inputLen; ++q) {
                    if (input[(size_t)q] == '*' && input[(size_t)(q + 1)] == '/') {
                        found = true;
                        break;
                    }
                }
                if (!found) return pos;
                pos = q + 2;
                continue;
            }
        }
        return pos;
    }
}

bool jsp_inList(const JspNameArray *l, StrView w) {
    for (size_t i = 0; i < l->len; i++)
        if (sv_eq(l->items[i], w)) return true;
    return false;
}

bool jsp_isKeywordWord(const JsParser *p, StrView w) {
    for (size_t i = 0; i < sizeof kEcma5Keywords / sizeof kEcma5Keywords[0]; i++)
        if (sv_eq_cstr(w, kEcma5Keywords[i])) return true;
    if (p->keywordSet == 50) return sv_eq_cstr(w, "export") || sv_eq_cstr(w, "import");
    if (p->keywordSet == 6)
        return sv_eq_cstr(w, "const") || sv_eq_cstr(w, "class") || sv_eq_cstr(w, "extends") ||
               sv_eq_cstr(w, "export") || sv_eq_cstr(w, "import") || sv_eq_cstr(w, "super");
    return false;
}

// getLineInfo
int jsp_lineIndentAt(const JsParser *p, int pos) {
    int ls = pos < 0 ? 0 : pos > p->inputLen ? p->inputLen : pos;
    while (ls > 0 && !IsNewLine(jsp_charAt(p, ls - 1))) --ls;
    int i = ls;
    while (i < p->inputLen && (jsp_charAt(p, i) == ' ' || jsp_charAt(p, i) == '\t')) ++i;
    return i - ls;
}

JsPos jsp_lineInfo(const JsParser *p, int offset) {
    int line = 1, cur = 0;
    for (;;) {
        int nextBreak = -1;
        for (int i = cur; i < offset && i < p->inputLen; ++i) {
            int c = p->input[(size_t)i];
            if (IsNewLine(c)) {
                nextBreak = (i < offset - 1 && c == 13 && i + 1 < p->inputLen && p->input[(size_t)(i + 1)] == 10)
                                ? i + 2
                                : i + 1;
                break;
            }
        }
        if (nextBreak < 0) {
            JsPos r;
            r.line = (uint32_t)line;
            r.column = (uint32_t)(offset - cur > 0 ? offset - cur : 0);
            return r;
        }
        ++line;
        cur = nextBreak;
    }
}

void jsp_raiseRecoverable(JsParser *p, int at, StrView message) {
    if (!p->recover) jsp_raise(p, at, message);
    if (!p->quietRecoverable) {
        JspErr e;
        e.message = message;
        e.pos = at;
        e.raisedAt = p->pos;
        jsp_recordError(p, &e);
    }
}

// ---- state accessors (acorn's prototypeAccessors) ----

bool jsp_inFunction(JsParser *p) { return (jsp_currentVarScope(p)->flags & SCOPE_FUNCTION) > 0; }
bool jsp_inGenerator(JsParser *p) { return (jsp_currentVarScope(p)->flags & SCOPE_GENERATOR) > 0; }
bool jsp_inAsync(JsParser *p) { return (jsp_currentVarScope(p)->flags & SCOPE_ASYNC) > 0; }
bool jsp_allowSuper(JsParser *p) {
    return (jsp_currentThisScope(p)->flags & SCOPE_SUPER) > 0 || p->allowSuperOutsideMethod;
}
bool jsp_allowDirectSuper(JsParser *p) { return (jsp_currentThisScope(p)->flags & SCOPE_DIRECT_SUPER) > 0; }
bool jsp_treatFunctionsAsVar(JsParser *p) { return jsp_treatFunctionsAsVarInScope(p, jsp_currentScope(p)); }
bool jsp_inClassStaticBlock(JsParser *p) {
    return (jsp_currentVarScope(p)->flags & SCOPE_CLASS_STATIC_BLOCK) > 0;
}

bool jsp_canAwait(JsParser *p) {
    for (size_t i = p->scopeStack.len; i-- > 0;) {
        int flags = p->scopeStack.items[i].flags;
        if (flags & (SCOPE_CLASS_STATIC_BLOCK | SCOPE_CLASS_FIELD_INIT)) return false;
        if (flags & SCOPE_FUNCTION) return (flags & SCOPE_ASYNC) > 0;
    }
    return (p->inModule && p->ecmaVersion >= 13) || p->allowAwaitOutsideFunction;
}

bool jsp_allowNewDotTarget(JsParser *p) {
    for (size_t i = p->scopeStack.len; i-- > 0;) {
        int flags = p->scopeStack.items[i].flags;
        if ((flags & (SCOPE_CLASS_STATIC_BLOCK | SCOPE_CLASS_FIELD_INIT)) ||
            ((flags & SCOPE_FUNCTION) && !(flags & SCOPE_ARROW)))
            return true;
    }
    return false;
}

// ---------------------------------------------------------------- parseutil

bool jsp_strictDirective(JsParser *p, int s) {
    if (p->ecmaVersion < 5) return false;
    const int inputLen = p->inputLen;
    const uint16_t *input = p->input;
    for (;;) {
        s = jsp_skipWhiteSpaceAt(p, s);
        // literal = /^(?:'((?:\\[^]|[^'\\])*?)'|"((?:\\[^]|[^"\\])*?)")/
        if (s >= inputLen) return false;
        int q = input[(size_t)s];
        if (q != '\'' && q != '"') return false;
        int i = s + 1;
        bool closed = false;
        while (i < inputLen) {
            int c = input[(size_t)i];
            if (c == '\\') {
                if (i + 1 >= inputLen) break;
                i += 2;
                continue;
            }
            if (c == q) {
                closed = true;
                break;
            }
            ++i;
        }
        if (!closed) return false;
        int matchLen = i + 1 - s;
        JspU16View content = jsp_slice(p, s + 1, i);
        if (jsp_u16_eq_ascii(content, "use strict")) {
            int e = jsp_skipWhiteSpaceAt(p, s + matchLen);
            int next = e < inputLen ? input[(size_t)e] : -1;
            if (next == ';' || next == '}') return true;
            if (!jsp_lineBreakIn(p, s + matchLen, e)) return false;
            static const char kOps[] = "(`.[+-/*%<>=,?^&";
            bool isOp = false;
            for (const char *c = kOps; *c; ++c)
                if (next == *c) isOp = true;
            int next2 = e + 1 < inputLen ? input[(size_t)(e + 1)] : -1;
            return !(isOp || (next == '!' && next2 == '='));
        }
        s += matchLen;
        s = jsp_skipWhiteSpaceAt(p, s);
        if (s < inputLen && input[(size_t)s] == ';') ++s;
    }
}

bool jsp_eat(JsParser *p, const JsTokenType *t) {
    if (p->type == t) {
        JSP_V(p, next)(p, false);
        return true;
    }
    return false;
}

bool jsp_isContextual(const JsParser *p, const char *n) {
    return p->type == &jt_name && jsp_value_is(p, n) && !p->containsEsc;
}

bool jsp_eatContextual(JsParser *p, const char *n) {
    if (!jsp_isContextual(p, n)) return false;
    JSP_V(p, next)(p, false);
    return true;
}

void jsp_expectContextual(JsParser *p, const char *n) {
    if (!jsp_eatContextual(p, n)) jsp_unexpected(p, -1);
}

bool jsp_canInsertSemicolon(const JsParser *p) {
    return p->type == &jt_eof || p->type == &jt_braceR || jsp_lineBreakIn(p, p->lastTokEnd, p->start);
}

bool jsp_insertSemicolon(JsParser *p) { return jsp_canInsertSemicolon(p); }

void jsp_semicolon(JsParser *p) {
    if (!jsp_eat(p, &jt_semi) && !jsp_insertSemicolon(p)) jsp_unexpected(p, -1);
}

bool jsp_afterTrailingComma(JsParser *p, const JsTokenType *tokType, bool notNext) {
    if (p->type == tokType) {
        if (!notNext) JSP_V(p, next)(p, false);
        return true;
    }
    return false;
}

void jsp_expect(JsParser *p, const JsTokenType *t) {
    if (!jsp_eat(p, t)) jsp_unexpected(p, -1);
}

void jsp_checkPatternErrors(JsParser *p, JspDestructuringErrors *r, bool isAssign) {
    if (!r) return;
    if (r->trailingComma > -1)
        JSP_V(p, raiseRecoverable)(p, r->trailingComma, SV_LIT("Comma is not permitted after the rest element"));
    int parens = isAssign ? r->parenthesizedAssign : r->parenthesizedBind;
    if (parens > -1)
        JSP_V(p, raiseRecoverable)(p, parens, isAssign ? SV_LIT("Assigning to rvalue") : SV_LIT("Parenthesized pattern"));
}

bool jsp_checkExpressionErrors(JsParser *p, JspDestructuringErrors *r, bool andThrow) {
    if (!r) return false;
    int shorthandAssign = r->shorthandAssign, doubleProto = r->doubleProto;
    if (!andThrow) return shorthandAssign >= 0 || doubleProto >= 0;
    if (shorthandAssign >= 0)
        jsp_raise(p, shorthandAssign, SV_LIT("Shorthand property assignments are valid only in destructuring patterns"));
    if (doubleProto >= 0) JSP_V(p, raiseRecoverable)(p, doubleProto, SV_LIT("Redefinition of __proto__ property"));
    return false;
}

void jsp_checkYieldAwaitInDefaultParams(JsParser *p) {
    if (p->yieldPos && (!p->awaitPos || p->yieldPos < p->awaitPos))
        jsp_raise(p, p->yieldPos, SV_LIT("Yield expression cannot be a default value"));
    if (p->awaitPos) jsp_raise(p, p->awaitPos, SV_LIT("Await expression cannot be a default value"));
}

bool jsp_isSimpleAssignTarget(JsParser *p, JsNode *expr) {
    if (expr->type == JSN_ParenthesizedExpression) return jsp_isSimpleAssignTarget(p, jn_expression(expr));
    return expr->type == JSN_Identifier || expr->type == JSN_MemberExpression;
}

// ---------------------------------------------------------------- nodes

JsNode *jsp_newNode(JsParser *p) {
    JsNode *n = (JsNode *)arena_calloc(p->arena, 1, sizeof(JsNode));
    n->loc_start.line = 1;
    n->loc_end.line = 1;
    return n;
}

JsNode *jsp_startNode(JsParser *p) { return jsp_startNodeAt(p, p->start, p->startLoc); }

JsNode *jsp_startNodeAt(JsParser *p, int pos, JsPos loc) {
    JsNode *n = jsp_newNode(p);
    n->ustart = (uint32_t)pos;
    n->loc_start = loc;
    return n;
}

JsNode *jsp_finishNode(JsParser *p, JsNode *node, JsNodeType t) {
    return jsp_finishNodeAt(p, node, t, p->lastTokEnd, p->lastTokEndLoc);
}

JsNode *jsp_finishNodeAt(JsParser *p, JsNode *node, JsNodeType t, int pos, JsPos loc) {
    node->type = (uint8_t)t;
    node->uend = (uint32_t)pos;
    node->loc_end = loc;
    node->start = js_parse_byte_offset(p->out, node->ustart);
    node->end = js_parse_byte_offset(p->out, node->uend);
    return node;
}

JsNode *jsp_copyNode(JsParser *p, JsNode *node) {
    JsNode *n = jsp_newNode(p);
    *n = *node;
    return n;
}

// ---------------------------------------------------------------- scope

void jsp_enterScope(JsParser *p, int flags) {
    JspScope *s = array_push_zeroed(&p->scopeStack, 1);
    s->flags = flags;
}

void jsp_exitScope(JsParser *p) {
    free_scope(&array_last(&p->scopeStack));
    p->scopeStack.len--;
}

void jsp_truncateScopes(JsParser *p, size_t depth) {
    while (p->scopeStack.len > depth) jsp_exitScope(p);
}

JspScope *jsp_currentScope(JsParser *p) { return &array_last(&p->scopeStack); }

bool jsp_treatFunctionsAsVarInScope(const JsParser *p, const JspScope *scope) {
    return (scope->flags & SCOPE_FUNCTION) || (!p->inModule && (scope->flags & SCOPE_TOP));
}

void jsp_removeUndefinedExport(JsParser *p, StrView name) {
    for (size_t i = 0; i < p->undefinedExports.len; i++) {
        if (sv_eq(p->undefinedExports.items[i].name, name)) {
            array_remove(&p->undefinedExports, i);
            return;
        }
    }
}

void jsp_declareName(JsParser *p, StrView name, int bindingType, int pos) {
    bool redeclared = false;
    if (bindingType == BIND_LEXICAL) {
        JspScope *scope = jsp_currentScope(p);
        redeclared = jsp_inList(&scope->lexical, name) || jsp_inList(&scope->functions, name) ||
                     jsp_inList(&scope->var, name);
        array_push(&scope->lexical, name);
        if (p->inModule && (scope->flags & SCOPE_TOP)) jsp_removeUndefinedExport(p, name);
    } else if (bindingType == BIND_SIMPLE_CATCH) {
        array_push(&jsp_currentScope(p)->lexical, name);
    } else if (bindingType == BIND_FUNCTION) {
        JspScope *scope = jsp_currentScope(p);
        if (jsp_treatFunctionsAsVar(p))
            redeclared = jsp_inList(&scope->lexical, name);
        else
            redeclared = jsp_inList(&scope->lexical, name) || jsp_inList(&scope->var, name);
        array_push(&scope->functions, name);
    } else {
        for (size_t i = p->scopeStack.len; i-- > 0;) {
            JspScope *scope = &p->scopeStack.items[i];
            if ((jsp_inList(&scope->lexical, name) &&
                 !((scope->flags & SCOPE_SIMPLE_CATCH) && sv_eq(scope->lexical.items[0], name))) ||
                (!jsp_treatFunctionsAsVarInScope(p, scope) && jsp_inList(&scope->functions, name))) {
                redeclared = true;
                break;
            }
            array_push(&scope->var, name);
            if (p->inModule && (scope->flags & SCOPE_TOP)) jsp_removeUndefinedExport(p, name);
            if (scope->flags & SCOPE_VAR) break;
        }
    }
    if (redeclared)
        JSP_V(p, raiseRecoverable)(p, pos, jsp_cat(p, 3, SV_LIT("Identifier '"), name, SV_LIT("' has already been declared")));
}

void jsp_checkLocalExport(JsParser *p, JsNode *id) {
    if (!jsp_inList(&p->scopeStack.items[0].lexical, id->str) && !jsp_inList(&p->scopeStack.items[0].var, id->str)) {
        for (size_t i = 0; i < p->undefinedExports.len; i++) {
            JspUndefinedExport *e = &p->undefinedExports.items[i];
            if (sv_eq(e->name, id->str)) {
                e->node = id;
                return;
            }
        }
        JspUndefinedExport e;
        e.name = id->str;
        e.node = id;
        array_push(&p->undefinedExports, e);
    }
}

JspScope *jsp_currentVarScope(JsParser *p) {
    for (size_t i = p->scopeStack.len; i-- > 0;) {
        JspScope *scope = &p->scopeStack.items[i];
        if (scope->flags & (SCOPE_VAR | SCOPE_CLASS_FIELD_INIT | SCOPE_CLASS_STATIC_BLOCK)) return scope;
    }
    return &p->scopeStack.items[0];
}

JspScope *jsp_currentThisScope(JsParser *p) {
    for (size_t i = p->scopeStack.len; i-- > 0;) {
        JspScope *scope = &p->scopeStack.items[i];
        if ((scope->flags & (SCOPE_VAR | SCOPE_CLASS_FIELD_INIT | SCOPE_CLASS_STATIC_BLOCK)) &&
            !(scope->flags & SCOPE_ARROW))
            return scope;
    }
    return &p->scopeStack.items[0];
}

// ---------------------------------------------------------------- context

const JsTokContext *jsp_curContext(const JsParser *p) {
    return p->context.len == 0 ? NULL : p->context.items[p->context.len - 1];
}

bool jsp_braceIsBlock(JsParser *p, const JsTokenType *prevType) {
    const JsTokContext *parent = jsp_curContext(p);
    if (parent == &jc_f_expr || parent == &jc_f_stat) return true;
    if (prevType == &jt_colon && (parent == &jc_b_stat || parent == &jc_b_expr)) return !parent->isExpr;
    if (prevType == &jt__return || (prevType == &jt_name && p->exprAllowed))
        return jsp_lineBreakIn(p, p->lastTokEnd, p->start);
    if (prevType == &jt__else || prevType == &jt_semi || prevType == &jt_eof || prevType == &jt_parenR ||
        prevType == &jt_arrow)
        return true;
    if (prevType == &jt_braceL) return parent == &jc_b_stat;
    if (prevType == &jt__var || prevType == &jt__const || prevType == &jt_name) return false;
    return !p->exprAllowed;
}

bool jsp_inGeneratorContext(const JsParser *p) {
    for (size_t i = p->context.len; i-- > 1;) {
        if (IsFunctionCtx(p->context.items[i])) return p->context.items[i]->generator;
    }
    return false;
}

void jsp_overrideContext(JsParser *p, const JsTokContext *tokenCtx) {
    if (jsp_curContext(p) != tokenCtx && p->context.len != 0) array_last(&p->context) = tokenCtx;
}

void jsp_updateContext(JsParser *p, const JsTokenType *prevType) { jsp_updateContextBase(p, prevType); }

void jsp_updateContextBase(JsParser *p, const JsTokenType *prevType) {
    const JsTokenType *t = p->type;
    if (t->keyword && prevType == &jt_dot) {
        p->exprAllowed = false;
        return;
    }
    if (t == &jt_parenR || t == &jt_braceR) {
        if (p->context.len <= 1) {
            p->exprAllowed = true;
            return;
        }
        const JsTokContext *o = array_pop(&p->context);
        if (o == &jc_b_stat && IsFunctionCtx(jsp_curContext(p))) o = array_pop(&p->context);
        p->exprAllowed = !o->isExpr;
    } else if (t == &jt_braceL) {
        const JsTokContext *c = jsp_braceIsBlock(p, prevType) ? &jc_b_stat : &jc_b_expr;
        array_push(&p->context, c);
        p->exprAllowed = true;
    } else if (t == &jt_dollarBraceL) {
        array_push(&p->context, &jc_b_tmpl);
        p->exprAllowed = true;
    } else if (t == &jt_parenL) {
        bool statementParens = prevType == &jt__if || prevType == &jt__for || prevType == &jt__with ||
                               prevType == &jt__while;
        array_push(&p->context, statementParens ? &jc_p_stat : &jc_p_expr);
        p->exprAllowed = true;
    } else if (t == &jt_incDec) {
        // tokExprAllowed stays unchanged
    } else if (t == &jt__function || t == &jt__class) {
        if (prevType->beforeExpr && prevType != &jt__else &&
            !(prevType == &jt_semi && jsp_curContext(p) != &jc_p_stat) &&
            !(prevType == &jt__return && jsp_lineBreakIn(p, p->lastTokEnd, p->start)) &&
            !((prevType == &jt_colon || prevType == &jt_braceL) && jsp_curContext(p) == &jc_b_stat))
            array_push(&p->context, &jc_f_expr);
        else
            array_push(&p->context, &jc_f_stat);
        p->exprAllowed = false;
    } else if (t == &jt_colon) {
        if (IsFunctionCtx(jsp_curContext(p))) p->context.len--;
        p->exprAllowed = true;
    } else if (t == &jt_backQuote) {
        if (jsp_curContext(p) == &jc_q_tmpl)
            p->context.len--;
        else
            array_push(&p->context, &jc_q_tmpl);
        p->exprAllowed = false;
    } else if (t == &jt_star) {
        if (prevType == &jt__function && p->context.len != 0) {
            const JsTokContext **top = &array_last(&p->context);
            *top = *top == &jc_f_expr ? &jc_f_expr_gen : &jc_f_gen;
        }
        p->exprAllowed = true;
    } else if (t == &jt_name) {
        bool allowed = false;
        if (p->ecmaVersion >= 6 && prevType != &jt_dot) {
            if ((jsp_value_is(p, "of") && !p->exprAllowed) || (jsp_value_is(p, "yield") && jsp_inGeneratorContext(p)))
                allowed = true;
        }
        p->exprAllowed = allowed;
    } else if (t == &jt_jsxTagStart) {
        array_push(&p->context, &jc_j_expr);
        array_push(&p->context, &jc_j_oTag);
        p->exprAllowed = false;
    } else if (t == &jt_jsxTagEnd) {
        const JsTokContext *o = NULL;
        if (p->context.len != 0) o = array_pop(&p->context);
        if ((o == &jc_j_oTag && prevType == &jt_slash) || o == &jc_j_cTag) {
            if (p->context.len != 0) p->context.len--;
            p->exprAllowed = jsp_curContext(p) == &jc_j_expr;
        } else {
            p->exprAllowed = true;
        }
    } else {
        p->exprAllowed = t->beforeExpr;
    }
}

// ---------------------------------------------------------------- tokenizer

void jsp_next(JsParser *p, bool ignoreEscapeSequenceInKeyword) {
    if (!ignoreEscapeSequenceInKeyword && p->type->keyword && p->containsEsc)
        JSP_V(p, raiseRecoverable)(p, p->start,
                                   jsp_cat(p, 2, SV_LIT("Escape sequence in keyword "), sv_from_cstr(p->type->keyword)));
    if (p->collectTokens) {
        JsToken t;
        memset(&t, 0, sizeof t);
        t.type = p->type->label;
        t.value = jsp_str(p, str_view(&p->value));
        t.ustart = (uint32_t)p->start;
        t.uend = (uint32_t)p->end;
        t.start = js_parse_byte_offset(p->out, t.ustart);
        t.end = js_parse_byte_offset(p->out, t.uend);
        t.loc_start = p->startLoc;
        t.loc_end = p->endLoc;
        array_push(&p->out->tokens, t);
    }
    p->lastTokEnd = p->end;
    p->lastTokStart = p->start;
    p->lastTokEndLoc = p->endLoc;
    p->lastTokStartLoc = p->startLoc;
    JSP_V(p, nextToken)(p);
}

void jsp_nextToken(JsParser *p) {
    const JsTokContext *cur = jsp_curContext(p);
    if (!cur || !cur->preserveSpace) jsp_skipSpace(p);
    p->start = p->pos;
    p->startLoc = jsp_curPosition(p);
    if (p->pos >= p->inputLen) {
        jsp_finishToken(p, &jt_eof);
        return;
    }
    if (cur && cur->overrideTemplate) {
        jsp_tryReadTemplateToken(p);
        return;
    }
    JSP_V(p, readToken)(p, jsp_fullCharCodeAtPos(p));
}

void jsp_readToken(JsParser *p, int code) {
    if (js_is_identifier_start(code, p->ecmaVersion >= 6) || code == 92) {
        jsp_readWord(p);
        return;
    }
    JSP_V(p, getTokenFromCode)(p, code);
}

int jsp_fullCharCodeAtPos(const JsParser *p) {
    int code = jsp_charAt(p, p->pos);
    if (code == -1) return kNaN;
    if (code <= 0xd7ff || code >= 0xdc00) return code;
    int nx = jsp_charAt(p, p->pos + 1);
    if (nx == -1) return kNaN;
    return nx <= 0xdbff || nx >= 0xe000 ? code : (code << 10) + nx - 0x35fdc00;
}

// A comment's text as a WTF-8 string in the result arena.
static StrView comment_text(JsParser *p, int a, int b) {
    Str *s = &p->buf8[1];
    str_clear(s);
    jsp_to_wtf8(s, jsp_slice(p, a, b));
    return jsp_str(p, str_view(s));
}

void jsp_skipBlockComment(JsParser *p) {
    JsPos sLoc = jsp_curPosition(p);
    int s = p->pos;
    int e = -1;
    p->pos += 2;
    for (int i = p->pos; i + 1 < p->inputLen; ++i) {
        if (p->input[(size_t)i] == '*' && p->input[(size_t)(i + 1)] == '/') {
            e = i;
            break;
        }
    }
    if (e == -1) jsp_raise(p, p->pos - 2, SV_LIT("Unterminated comment"));
    p->pos = e + 2;
    for (int i = s; i < p->pos; ++i) {
        int c = p->input[(size_t)i];
        if (IsNewLine(c)) {
            int nb = (i < p->pos - 1 && c == 13 && p->input[(size_t)(i + 1)] == 10) ? i + 2 : i + 1;
            ++p->curLine;
            p->lineStart = nb;
            i = nb - 1;
        }
    }
    JsComment c;
    memset(&c, 0, sizeof c);
    c.block = true;
    c.value = comment_text(p, s + 2, e);
    c.ustart = (uint32_t)s;
    c.uend = (uint32_t)p->pos;
    c.start = js_parse_byte_offset(p->out, c.ustart);
    c.end = js_parse_byte_offset(p->out, c.uend);
    c.loc_start = sLoc;
    c.loc_end = jsp_curPosition(p);
    array_push(&p->out->comments, c);
}

void jsp_skipLineComment(JsParser *p, int startSkip) {
    int s = p->pos;
    JsPos sLoc = jsp_curPosition(p);
    p->pos += startSkip;
    int ch = jsp_charAt(p, p->pos);
    while (p->pos < p->inputLen && !IsNewLine(ch)) ch = jsp_charAt(p, ++p->pos);
    JsComment c;
    memset(&c, 0, sizeof c);
    c.block = false;
    c.value = comment_text(p, s + startSkip, p->pos);
    c.ustart = (uint32_t)s;
    c.uend = (uint32_t)p->pos;
    c.start = js_parse_byte_offset(p->out, c.ustart);
    c.end = js_parse_byte_offset(p->out, c.uend);
    c.loc_start = sLoc;
    c.loc_end = jsp_curPosition(p);
    array_push(&p->out->comments, c);
}

void jsp_skipSpace(JsParser *p) {
    while (p->pos < p->inputLen) {
        int ch = p->input[(size_t)p->pos];
        switch (ch) {
        case 32:
        case 160:
            ++p->pos;
            break;
        case 13:
            if (jsp_charAt(p, p->pos + 1) == 10) ++p->pos;
            JSP_FALLTHROUGH;
        case 10:
        case 8232:
        case 8233:
            ++p->pos;
            ++p->curLine;
            p->lineStart = p->pos;
            break;
        case 47:
            switch (jsp_charAt(p, p->pos + 1)) {
            case 42:
                jsp_skipBlockComment(p);
                break;
            case 47:
                jsp_skipLineComment(p, 2);
                break;
            default:
                return;
            }
            break;
        default:
            if ((ch > 8 && ch < 14) || (ch >= 5760 && IsNonAsciiWhitespace(ch)))
                ++p->pos;
            else
                return;
        }
    }
}

void jsp_finishToken(JsParser *p, const JsTokenType *t) {
    p->end = p->pos;
    p->endLoc = jsp_curPosition(p);
    const JsTokenType *prevType = p->type;
    p->type = t;
    str_clear(&p->value);
    p->valueIsNull = true;
    JSP_V(p, updateContext)(p, prevType);
}

void jsp_finishToken_val(JsParser *p, const JsTokenType *t, JspU16View val) {
    p->end = p->pos;
    p->endLoc = jsp_curPosition(p);
    const JsTokenType *prevType = p->type;
    p->type = t;
    str_clear(&p->value);
    jsp_to_wtf8(&p->value, val);
    p->valueIsNull = false;
    JSP_V(p, updateContext)(p, prevType);
}

void jsp_finishOp(JsParser *p, const JsTokenType *t, int size) {
    JspU16View s = jsp_slice(p, p->pos, p->pos + size);
    p->pos += size;
    jsp_finishToken_val(p, t, s);
}

void jsp_readToken_dot(JsParser *p) {
    int nx = jsp_charAt(p, p->pos + 1);
    if (nx >= 48 && nx <= 57) {
        jsp_readNumber(p, true);
        return;
    }
    int nx2 = jsp_charAt(p, p->pos + 2);
    if (p->ecmaVersion >= 6 && nx == 46 && nx2 == 46) {
        p->pos += 3;
        jsp_finishToken(p, &jt_ellipsis);
        return;
    }
    ++p->pos;
    jsp_finishToken(p, &jt_dot);
}

void jsp_readToken_slash(JsParser *p) {
    int nx = jsp_charAt(p, p->pos + 1);
    if (p->exprAllowed) {
        ++p->pos;
        jsp_readRegexp(p);
        return;
    }
    if (nx == 61) {
        jsp_finishOp(p, &jt_assign, 2);
        return;
    }
    jsp_finishOp(p, &jt_slash, 1);
}

void jsp_readToken_mult_modulo_exp(JsParser *p, int code) {
    int nx = jsp_charAt(p, p->pos + 1);
    int size = 1;
    const JsTokenType *tokentype = code == 42 ? &jt_star : &jt_modulo;
    if (p->ecmaVersion >= 7 && code == 42 && nx == 42) {
        ++size;
        tokentype = &jt_starstar;
        nx = jsp_charAt(p, p->pos + 2);
    }
    if (nx == 61) {
        jsp_finishOp(p, &jt_assign, size + 1);
        return;
    }
    jsp_finishOp(p, tokentype, size);
}

void jsp_readToken_pipe_amp(JsParser *p, int code) {
    int nx = jsp_charAt(p, p->pos + 1);
    if (nx == code) {
        if (p->ecmaVersion >= 12) {
            int nx2 = jsp_charAt(p, p->pos + 2);
            if (nx2 == 61) {
                jsp_finishOp(p, &jt_assign, 3);
                return;
            }
        }
        jsp_finishOp(p, code == 124 ? &jt_logicalOR : &jt_logicalAND, 2);
        return;
    }
    if (nx == 61) {
        jsp_finishOp(p, &jt_assign, 2);
        return;
    }
    jsp_finishOp(p, code == 124 ? &jt_bitwiseOR : &jt_bitwiseAND, 1);
}

void jsp_readToken_caret(JsParser *p) {
    int nx = jsp_charAt(p, p->pos + 1);
    if (nx == 61) {
        jsp_finishOp(p, &jt_assign, 2);
        return;
    }
    jsp_finishOp(p, &jt_bitwiseXOR, 1);
}

void jsp_readToken_plus_min(JsParser *p, int code) {
    int nx = jsp_charAt(p, p->pos + 1);
    if (nx == code) {
        if (nx == 45 && !p->inModule && jsp_charAt(p, p->pos + 2) == 62 &&
            (p->lastTokEnd == 0 || jsp_lineBreakIn(p, p->lastTokEnd, p->pos))) {
            // A `-->` line comment
            jsp_skipLineComment(p, 3);
            jsp_skipSpace(p);
            JSP_V(p, nextToken)(p);
            return;
        }
        jsp_finishOp(p, &jt_incDec, 2);
        return;
    }
    if (nx == 61) {
        jsp_finishOp(p, &jt_assign, 2);
        return;
    }
    jsp_finishOp(p, &jt_plusMin, 1);
}

void jsp_readToken_lt_gt(JsParser *p, int code) {
    int nx = jsp_charAt(p, p->pos + 1);
    int size = 1;
    if (nx == code) {
        size = code == 62 && jsp_charAt(p, p->pos + 2) == 62 ? 3 : 2;
        if (jsp_charAt(p, p->pos + size) == 61) {
            jsp_finishOp(p, &jt_assign, size + 1);
            return;
        }
        jsp_finishOp(p, &jt_bitShift, size);
        return;
    }
    if (nx == 33 && code == 60 && !p->inModule && jsp_charAt(p, p->pos + 2) == 45 && jsp_charAt(p, p->pos + 3) == 45) {
        // `<!--`, an XML-style comment that should be interpreted as a line comment
        jsp_skipLineComment(p, 4);
        jsp_skipSpace(p);
        JSP_V(p, nextToken)(p);
        return;
    }
    if (nx == 61) size = 2;
    jsp_finishOp(p, &jt_relational, size);
}

void jsp_readToken_eq_excl(JsParser *p, int code) {
    int nx = jsp_charAt(p, p->pos + 1);
    if (nx == 61) {
        jsp_finishOp(p, &jt_equality, jsp_charAt(p, p->pos + 2) == 61 ? 3 : 2);
        return;
    }
    if (code == 61 && nx == 62 && p->ecmaVersion >= 6) {
        p->pos += 2;
        jsp_finishToken(p, &jt_arrow);
        return;
    }
    jsp_finishOp(p, code == 61 ? &jt_eq : &jt_prefix, 1);
}

void jsp_readToken_question(JsParser *p) {
    if (p->ecmaVersion >= 11) {
        int nx = jsp_charAt(p, p->pos + 1);
        if (nx == 46) {
            int nx2 = jsp_charAt(p, p->pos + 2);
            // NaN (past the end) fails both comparisons in acorn
            if (nx2 != -1 && (nx2 < 48 || nx2 > 57)) {
                jsp_finishOp(p, &jt_questionDot, 2);
                return;
            }
        }
        if (nx == 63) {
            if (p->ecmaVersion >= 12) {
                int nx2 = jsp_charAt(p, p->pos + 2);
                if (nx2 == 61) {
                    jsp_finishOp(p, &jt_assign, 3);
                    return;
                }
            }
            jsp_finishOp(p, &jt_coalesce, 2);
            return;
        }
    }
    jsp_finishOp(p, &jt_question, 1);
}

void jsp_readToken_numberSign(JsParser *p) {
    int code = 35;
    if (p->ecmaVersion >= 13) {
        ++p->pos;
        code = jsp_fullCharCodeAtPos(p);
        if (js_is_identifier_start(code, true) || code == 92) {
            JspU16View w = jsp_readWord1(p);
            jsp_finishToken_val(p, &jt_privateId, w);
            return;
        }
    }
    jsp_raise(p, p->pos, jsp_cat(p, 3, SV_LIT("Unexpected character '"), CodePointToString(p, code), SV_LIT("'")));
}

void jsp_getTokenFromCode(JsParser *p, int code) {
    switch (code) {
    case 46:
        jsp_readToken_dot(p);
        return;
    case 40:
        ++p->pos;
        jsp_finishToken(p, &jt_parenL);
        return;
    case 41:
        ++p->pos;
        jsp_finishToken(p, &jt_parenR);
        return;
    case 59:
        ++p->pos;
        jsp_finishToken(p, &jt_semi);
        return;
    case 44:
        ++p->pos;
        jsp_finishToken(p, &jt_comma);
        return;
    case 91:
        ++p->pos;
        jsp_finishToken(p, &jt_bracketL);
        return;
    case 93:
        ++p->pos;
        jsp_finishToken(p, &jt_bracketR);
        return;
    case 123:
        ++p->pos;
        jsp_finishToken(p, &jt_braceL);
        return;
    case 125:
        ++p->pos;
        jsp_finishToken(p, &jt_braceR);
        return;
    case 58:
        ++p->pos;
        jsp_finishToken(p, &jt_colon);
        return;
    case 96:
        if (p->ecmaVersion < 6) break;
        ++p->pos;
        jsp_finishToken(p, &jt_backQuote);
        return;
    case 48: {
        int nx = jsp_charAt(p, p->pos + 1);
        if (nx == 120 || nx == 88) {
            jsp_readRadixNumber(p, 16);
            return;
        }
        if (p->ecmaVersion >= 6) {
            if (nx == 111 || nx == 79) {
                jsp_readRadixNumber(p, 8);
                return;
            }
            if (nx == 98 || nx == 66) {
                jsp_readRadixNumber(p, 2);
                return;
            }
        }
        jsp_readNumber(p, false);
        return;
    }
    case 49:
    case 50:
    case 51:
    case 52:
    case 53:
    case 54:
    case 55:
    case 56:
    case 57:
        jsp_readNumber(p, false);
        return;
    case 34:
    case 39:
        jsp_readString(p, code);
        return;
    case 47:
        jsp_readToken_slash(p);
        return;
    case 37:
    case 42:
        jsp_readToken_mult_modulo_exp(p, code);
        return;
    case 124:
    case 38:
        jsp_readToken_pipe_amp(p, code);
        return;
    case 94:
        jsp_readToken_caret(p);
        return;
    case 43:
    case 45:
        jsp_readToken_plus_min(p, code);
        return;
    case 60:
    case 62:
        jsp_readToken_lt_gt(p, code);
        return;
    case 61:
    case 33:
        jsp_readToken_eq_excl(p, code);
        return;
    case 63:
        jsp_readToken_question(p);
        return;
    case 126:
        jsp_finishOp(p, &jt_prefix, 1);
        return;
    case 35:
        jsp_readToken_numberSign(p);
        return;
    default:
        break;
    }
    jsp_raise(p, p->pos, jsp_cat(p, 3, SV_LIT("Unexpected character '"), CodePointToString(p, code), SV_LIT("'")));
}

void jsp_readRegexp(JsParser *p) {
    bool escaped = false, inClass = false;
    int s = p->pos;
    for (;;) {
        if (p->pos >= p->inputLen) jsp_raise(p, s, SV_LIT("Unterminated regular expression"));
        int ch = p->input[(size_t)p->pos];
        if (IsNewLine(ch)) jsp_raise(p, s, SV_LIT("Unterminated regular expression"));
        if (!escaped) {
            if (ch == '[')
                inClass = true;
            else if (ch == ']' && inClass)
                inClass = false;
            else if (ch == '/' && !inClass)
                break;
            escaped = ch == '\\';
        } else {
            escaped = false;
        }
        ++p->pos;
    }
    JspU16View pattern = jsp_slice(p, s, p->pos);
    ++p->pos;
    int flagsStart = p->pos;
    JspU16View flags = jsp_readWord1(p);
    if (p->containsEsc) jsp_unexpected(p, flagsStart);
    str_clear(&p->regexPattern);
    jsp_to_wtf8(&p->regexPattern, pattern);
    str_clear(&p->regexFlags);
    jsp_to_wtf8(&p->regexFlags, flags);
    if (!p->skipRegExpValidation) jsp_validateRegExpFlagsAndPattern(p, s, pattern, flags);
    p->end = p->pos;
    p->endLoc = jsp_curPosition(p);
    const JsTokenType *prevType = p->type;
    p->type = &jt_regexp;
    str_clear(&p->value);
    p->valueIsNull = false;
    JSP_V(p, updateContext)(p, prevType);
}

bool jsp_readInt(JsParser *p, int radix, int len, bool maybeLegacyOctal, double *result) {
    // len < 0 is acorn's `undefined`; a computed negative length (readCodePoint
    // with no closing brace) is passed as INT_MIN + n and reads nothing.
    bool lenGiven = len != -1;
    bool allowSeparators = p->ecmaVersion >= 12 && !lenGiven;
    bool isLegacyOctal = maybeLegacyOctal && jsp_charAt(p, p->pos) == 48;
    int s = p->pos;
    double total = 0;
    int lastCode = 0;
    long e = lenGiven ? len : LONG_MAX;
    for (long i = 0; i < e; ++i, ++p->pos) {
        int code = jsp_charAt(p, p->pos);
        if (code == -1) code = kNaN;
        double val;
        if (allowSeparators && code == 95) {
            if (isLegacyOctal)
                JSP_V(p, raiseRecoverable)(p, p->pos,
                                           SV_LIT("Numeric separator is not allowed in legacy octal numeric literals"));
            if (lastCode == 95)
                JSP_V(p, raiseRecoverable)(p, p->pos, SV_LIT("Numeric separator must be exactly one underscore"));
            if (i == 0)
                JSP_V(p, raiseRecoverable)(p, p->pos, SV_LIT("Numeric separator is not allowed at the first of digits"));
            lastCode = code;
            continue;
        }
        if (code >= 97)
            val = code - 97 + 10;
        else if (code >= 65)
            val = code - 65 + 10;
        else if (code >= 48 && code <= 57)
            val = code - 48;
        else
            val = HUGE_VAL;
        if (val >= radix) break;
        lastCode = code;
        total = total * radix + val;
    }
    if (allowSeparators && lastCode == 95)
        JSP_V(p, raiseRecoverable)(p, p->pos - 1, SV_LIT("Numeric separator is not allowed at the last of digits"));
    if (p->pos == s || (lenGiven && p->pos - s != len)) return false;
    *result = total;
    return true;
}

// BigInt(str).toString() for a numeric literal's digits (prefix 0x/0o/0b or
// decimal, underscores already allowed), into `out` (replacing it). Cannot
// throw, so its own heap limbs are safe.
static void BigIntDecimal(JspU16View s, Str *out) {
    int radix = 10;
    size_t i = 0;
    if (s.len >= 2 && s.ptr[0] == '0') {
        uint16_t pfx = s.ptr[1];
        if (pfx == 'x' || pfx == 'X') radix = 16;
        if (pfx == 'o' || pfx == 'O') radix = 8;
        if (pfx == 'b' || pfx == 'B') radix = 2;
        if (radix != 10) i = 2;
    }
    ARRAY(uint32_t) limbs = {NULL, 0, 0};  // base 1e9, little-endian
    for (; i < s.len; ++i) {
        uint16_t c = s.ptr[i];
        if (c == '_') continue;
        uint32_t d = c >= 'a' ? (uint32_t)(c - 'a' + 10) : c >= 'A' ? (uint32_t)(c - 'A' + 10) : (uint32_t)(c - '0');
        uint64_t carry = d;
        for (size_t k = 0; k < limbs.len; k++) {
            uint64_t v = (uint64_t)limbs.items[k] * (uint64_t)radix + carry;
            limbs.items[k] = (uint32_t)(v % 1000000000u);
            carry = v / 1000000000u;
        }
        while (carry) {
            array_push(&limbs, (uint32_t)(carry % 1000000000u));
            carry /= 1000000000u;
        }
    }
    str_clear(out);
    if (limbs.len == 0) {
        str_push(out, '0');
        return;
    }
    str_appendf(out, "%u", (unsigned)limbs.items[limbs.len - 1]);
    for (size_t k = limbs.len - 1; k-- > 0;) str_appendf(out, "%09u", (unsigned)limbs.items[k]);
    array_free(&limbs);
}

void jsp_readRadixNumber(JsParser *p, int radix) {
    int s = p->pos;
    p->pos += 2;
    double val = 0;
    if (!jsp_readInt(p, radix, -1, false, &val)) jsp_raisef(p, p->start + 2, "Expected number in radix %d", radix);
    bool big = false;
    if (p->ecmaVersion >= 11 && jsp_charAt(p, p->pos) == 110) {
        BigIntDecimal(jsp_slice(p, s, p->pos), &p->bigintValue);
        big = true;
        ++p->pos;
    } else if (js_is_identifier_start(jsp_fullCharCodeAtPos(p), true)) {
        jsp_raise(p, p->pos, SV_LIT("Identifier directly after number"));
    }
    jsp_finishToken(p, &jt_num);
    p->numValue = val;
    p->numIsBigInt = big;
}

// The "C" locale, for a locale-independent strtod.
#if defined(_WIN32)
static _locale_t c_locale(void) {
    static _locale_t loc;
    if (!loc) loc = _create_locale(LC_ALL, "C");
    return loc;
}
#else
static locale_t c_locale(void) {
    static locale_t loc;
#if defined(__GNUC__) || defined(__clang__)
    locale_t l = __atomic_load_n(&loc, __ATOMIC_ACQUIRE);
    if (!l) {
        l = newlocale(LC_ALL_MASK, "C", (locale_t)0);
        locale_t expected = (locale_t)0;
        if (!__atomic_compare_exchange_n(&loc, &expected, l, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            freelocale(l);
            l = expected;
        }
    }
    return l;
#else
    if (!loc) loc = newlocale(LC_ALL_MASK, "C", (locale_t)0);
    return loc;
#endif
}
#endif

void jsp_readNumber(JsParser *p, bool startsWithDot) {
    int s = p->pos;
    double ignored = 0;
    if (!startsWithDot && !jsp_readInt(p, 10, -1, true, &ignored)) jsp_raise(p, s, SV_LIT("Invalid number"));
    bool octal = p->pos - s >= 2 && jsp_charAt(p, s) == 48;
    if (octal && p->strict) jsp_raise(p, s, SV_LIT("Invalid number"));
    int nx = jsp_charAt(p, p->pos);
    if (!octal && !startsWithDot && p->ecmaVersion >= 11 && nx == 110) {
        Str *big = &p->buf8[0];
        BigIntDecimal(jsp_slice(p, s, p->pos), big);
        ++p->pos;
        if (js_is_identifier_start(jsp_fullCharCodeAtPos(p), true))
            jsp_raise(p, p->pos, SV_LIT("Identifier directly after number"));
        jsp_finishToken(p, &jt_num);
        p->numIsBigInt = true;
        str_clear(&p->bigintValue);
        str_append(&p->bigintValue, str_view(big));
        p->numValue = 0;
        return;
    }
    if (octal) {
        for (int i = s; i < p->pos; ++i) {
            int c = p->input[(size_t)i];
            if (c == '8' || c == '9') {
                octal = false;
                break;
            }
        }
    }
    if (nx == 46 && !octal) {
        ++p->pos;
        jsp_readInt(p, 10, -1, false, &ignored);
        nx = jsp_charAt(p, p->pos);
    }
    if ((nx == 69 || nx == 101) && !octal) {
        nx = jsp_charAt(p, ++p->pos);
        if (nx == 43 || nx == 45) ++p->pos;
        if (!jsp_readInt(p, 10, -1, false, &ignored)) jsp_raise(p, s, SV_LIT("Invalid number"));
    }
    if (js_is_identifier_start(jsp_fullCharCodeAtPos(p), true))
        jsp_raise(p, p->pos, SV_LIT("Identifier directly after number"));

    JspU16View text = jsp_slice(p, s, p->pos);
    double val = 0;
    if (octal) {
        // parseInt(str, 8)
        for (size_t i = 0; i < text.len; i++) {
            uint16_t c = text.ptr[i];
            if (c < '0' || c > '7') break;
            val = val * 8 + (c - '0');
        }
    } else {
        Str *a = &p->buf8[0];
        str_clear(a);
        for (size_t i = 0; i < text.len; i++)
            if (text.ptr[i] != '_') str_push(a, (char)text.ptr[i]);
        // parseFloat: correctly rounded, independent of the process locale
#if defined(_WIN32)
        val = _strtod_l(str_cstr(a), NULL, c_locale());
#else
        val = strtod_l(str_cstr(a), NULL, c_locale());
#endif
    }
    jsp_finishToken(p, &jt_num);
    p->numValue = val;
    p->numIsBigInt = false;
}

int jsp_readCodePoint(JsParser *p) {
    int ch = jsp_charAt(p, p->pos);
    int code;
    if (ch == 123) {
        if (p->ecmaVersion < 6) jsp_unexpected(p, -1);
        int codePos = ++p->pos;
        int close = -1;
        for (int i = p->pos; i < p->inputLen; ++i) {
            if (p->input[(size_t)i] == '}') {
                close = i;
                break;
            }
        }
        int len = close - p->pos;  // -1 - pos when there is none: reads nothing
        double n = 0;
        if (len < 0 || !jsp_readInt(p, 16, len, false, &n)) {
            jsp_invalidStringToken(p, codePos, SV_LIT("Bad character escape sequence"));
            n = 0;
        }
        ++p->pos;
        if (n > 0x10FFFF) jsp_invalidStringToken(p, codePos, SV_LIT("Code point out of bounds"));
        code = (int)n;
    } else {
        code = jsp_readHexChar(p, 4);
    }
    return code;
}

int jsp_readHexChar(JsParser *p, int len) {
    int codePos = p->pos;
    double n = 0;
    if (!jsp_readInt(p, 16, len, false, &n)) jsp_invalidStringToken(p, codePos, SV_LIT("Bad character escape sequence"));
    return (int)n;
}

void jsp_readString(JsParser *p, int quote) {
    JspU16Buf *o = &p->buf16[0];
    o->len = 0;
    int chunkStart = ++p->pos;
    for (;;) {
        if (p->pos >= p->inputLen) jsp_raise(p, p->start, SV_LIT("Unterminated string constant"));
        int ch = p->input[(size_t)p->pos];
        if (ch == quote) break;
        if (ch == 92) {
            jsp_u16_append(o, jsp_slice(p, chunkStart, p->pos));
            jsp_readEscapedChar(p, false, o);
            chunkStart = p->pos;
        } else if (ch == 0x2028 || ch == 0x2029) {
            if (p->ecmaVersion < 10) jsp_raise(p, p->start, SV_LIT("Unterminated string constant"));
            ++p->pos;
            p->curLine++;
            p->lineStart = p->pos;
        } else {
            if (IsNewLine(ch)) jsp_raise(p, p->start, SV_LIT("Unterminated string constant"));
            ++p->pos;
        }
    }
    jsp_u16_append(o, jsp_slice(p, chunkStart, p->pos++));
    jsp_finishToken_val(p, &jt_string, jsp_u16_view(o));
}

// InvalidTemplateEscape is thrown as JSP_EXC_INVALID_TEMPLATE.
static void try_read_tmpl(JsParser *p, void *ctx) {
    (void)ctx;
    jsp_readTmplToken(p);
}

void jsp_tryReadTemplateToken(JsParser *p) {
    p->inTemplateElement = true;
    if (!jsp_try(p, JSP_EXC_INVALID_TEMPLATE, try_read_tmpl, NULL, NULL, NULL)) jsp_readInvalidTemplateToken(p);
    p->inTemplateElement = false;
}

void jsp_invalidStringToken(JsParser *p, int position, StrView message) {
    if (p->inTemplateElement && p->ecmaVersion >= 9) {
        JspErr e;
        e.message = sv_make("", 0);
        e.pos = position;
        e.raisedAt = p->pos;
        jsp_throw(p, JSP_EXC_INVALID_TEMPLATE, &e);
    }
    jsp_raise(p, position, message);
}

void jsp_readTmplToken(JsParser *p) {
    JspU16Buf *o = &p->buf16[0];
    o->len = 0;
    int chunkStart = p->pos;
    for (;;) {
        if (p->pos >= p->inputLen) jsp_raise(p, p->start, SV_LIT("Unterminated template"));
        int ch = p->input[(size_t)p->pos];
        if (ch == 96 || (ch == 36 && jsp_charAt(p, p->pos + 1) == 123)) {
            if (p->pos == p->start && (p->type == &jt_template_ || p->type == &jt_invalidTemplate)) {
                if (ch == 36) {
                    p->pos += 2;
                    jsp_finishToken(p, &jt_dollarBraceL);
                    return;
                }
                ++p->pos;
                jsp_finishToken(p, &jt_backQuote);
                return;
            }
            jsp_u16_append(o, jsp_slice(p, chunkStart, p->pos));
            jsp_finishToken_val(p, &jt_template_, jsp_u16_view(o));
            return;
        }
        if (ch == 92) {
            jsp_u16_append(o, jsp_slice(p, chunkStart, p->pos));
            jsp_readEscapedChar(p, true, o);
            chunkStart = p->pos;
        } else if (IsNewLine(ch)) {
            jsp_u16_append(o, jsp_slice(p, chunkStart, p->pos));
            ++p->pos;
            switch (ch) {
            case 13:
                if (jsp_charAt(p, p->pos) == 10) ++p->pos;
                JSP_FALLTHROUGH;
            case 10:
                jsp_u16_push(o, '\n');
                break;
            default:
                jsp_u16_push(o, (uint16_t)ch);
                break;
            }
            ++p->curLine;
            p->lineStart = p->pos;
            chunkStart = p->pos;
        } else {
            ++p->pos;
        }
    }
}

void jsp_readInvalidTemplateToken(JsParser *p) {
    for (; p->pos < p->inputLen; p->pos++) {
        int c = p->input[(size_t)p->pos];
        switch (c) {
        case '\\':
            ++p->pos;
            break;
        case '$':
            if (jsp_charAt(p, p->pos + 1) != '{') break;
            JSP_FALLTHROUGH;
        case '`':
            jsp_finishToken_val(p, &jt_invalidTemplate, jsp_slice(p, p->start, p->pos));
            return;
        case '\r':
            if (jsp_charAt(p, p->pos + 1) == '\n') ++p->pos;
            JSP_FALLTHROUGH;
        case '\n':
        case 0x2028:
        case 0x2029:
            ++p->curLine;
            p->lineStart = p->pos + 1;
            break;
        default:
            break;
        }
    }
    jsp_raise(p, p->start, SV_LIT("Unterminated template"));
}

void jsp_readEscapedChar(JsParser *p, bool inTemplate, JspU16Buf *o) {
    int ch = jsp_charAt(p, ++p->pos);
    ++p->pos;
    switch (ch) {
    case 110:
        jsp_u16_push(o, '\n');
        return;
    case 114:
        jsp_u16_push(o, '\r');
        return;
    case 120:
        jsp_u16_push(o, (uint16_t)jsp_readHexChar(p, 2));
        return;
    case 117:
        AppendCodePoint16(o, jsp_readCodePoint(p));
        return;
    case 116:
        jsp_u16_push(o, '\t');
        return;
    case 98:
        jsp_u16_push(o, '\b');
        return;
    case 118:
        jsp_u16_push(o, '\v');
        return;
    case 102:
        jsp_u16_push(o, '\f');
        return;
    case 13:
        if (jsp_charAt(p, p->pos) == 10) ++p->pos;
        JSP_FALLTHROUGH;
    case 10:
        p->lineStart = p->pos;
        ++p->curLine;
        return;
    case 56:
    case 57:
        if (p->strict) jsp_invalidStringToken(p, p->pos - 1, SV_LIT("Invalid escape sequence"));
        if (inTemplate) jsp_invalidStringToken(p, p->pos - 1, SV_LIT("Invalid escape sequence in template string"));
        JSP_FALLTHROUGH;
    default:
        if (ch >= 48 && ch <= 55) {
            int len = 0;
            while (len < 3 && jsp_charAt(p, p->pos - 1 + len) >= '0' && jsp_charAt(p, p->pos - 1 + len) <= '7') ++len;
            int octal = 0;
            for (int i = 0; i < len; ++i) octal = octal * 8 + (jsp_charAt(p, p->pos - 1 + i) - '0');
            if (octal > 255) {
                --len;
                octal /= 8;
            }
            p->pos += len - 1;
            ch = jsp_charAt(p, p->pos);
            bool isZero = len == 1 && jsp_charAt(p, p->pos - 1) == '0';
            if ((!isZero || ch == 56 || ch == 57) && (p->strict || inTemplate))
                jsp_invalidStringToken(p, p->pos - 1 - len,
                                       inTemplate ? SV_LIT("Octal literal in template string")
                                                  : SV_LIT("Octal literal in strict mode"));
            jsp_u16_push(o, (uint16_t)octal);
            return;
        }
        if (IsNewLine(ch)) {
            p->lineStart = p->pos;
            ++p->curLine;
            return;
        }
        jsp_u16_push(o, (uint16_t)(ch == -1 ? 0 : ch));
        return;
    }
}

JspU16View jsp_readWord1(JsParser *p) {
    p->containsEsc = false;
    JspU16Buf *word = &p->buf16[1];
    word->len = 0;
    bool first = true;
    int chunkStart = p->pos;
    bool astral = p->ecmaVersion >= 6;
    while (p->pos < p->inputLen) {
        int ch = jsp_fullCharCodeAtPos(p);
        if (js_is_identifier_char(ch, astral)) {
            p->pos += ch <= 0xffff ? 1 : 2;
        } else if (ch == 92) {
            p->containsEsc = true;
            jsp_u16_append(word, jsp_slice(p, chunkStart, p->pos));
            int escStart = p->pos;
            if (jsp_charAt(p, ++p->pos) != 117)
                jsp_invalidStringToken(p, p->pos, SV_LIT("Expecting Unicode escape sequence \\uXXXX"));
            ++p->pos;
            int esc = jsp_readCodePoint(p);
            if (!(first ? js_is_identifier_start(esc, astral) : js_is_identifier_char(esc, astral)))
                jsp_invalidStringToken(p, escStart, SV_LIT("Invalid Unicode escape"));
            AppendCodePoint16(word, esc);
            chunkStart = p->pos;
        } else {
            break;
        }
        first = false;
    }
    jsp_u16_append(word, jsp_slice(p, chunkStart, p->pos));
    return jsp_u16_view(word);
}

void jsp_readWord(JsParser *p) {
    JspU16View word = jsp_readWord1(p);
    const JsTokenType *t = &jt_name;
    Str *w = &p->buf8[0];
    str_clear(w);
    jsp_to_wtf8(w, word);
    if (jsp_isKeywordWord(p, str_view(w))) t = jt_keyword(str_view(w));
    jsp_finishToken_val(p, t, word);
}
