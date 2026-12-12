// TypeScript dialect (see js_parse_ts.h): construction, tokenizer hooks,
// speculation helpers and type parsing (tsc's parser.ts, "TYPES").

#include "js_parse_ts.h"

#include <ctype.h>
#include <stdint.h>
#include <string.h>

// label, keyword, beforeExpr, startsExpr, isLoop, isAssign, prefix, postfix, binop
const JsTokenType jt_at = {"@", NULL, false, false, false, false, false, false, -1};

void tsp_init(JsParser *p, const JsParseOptions *o, const uint16_t *input, int inputLen, JsParseResult *out) {
    jsp_init(p, &jsp_vt_ts, o, input, inputLen, out);
    // TsParser's default member initializers
    p->topLevelAwait = false;
    p->sawTopLevelAwait = false;
    p->inDisallowConditionalTypes = false;
    p->inDecorator = false;
    p->inType = false;
    p->inAmbient = 0;
    p->pendingNoArrowReturnType = false;
    p->curAllowArrowReturnType = true;
    p->tsNotArrowAt.len = 0;

    p->tsx = o->jsx;
    p->dts = o->dts;
    p->inAmbient = p->dts ? 1 : 0;
    // tsc's parser has no strict mode, no scope checks and no placement
    // rules for return/import/export; its binder and checker do that.
    p->neverStrict = true;
    p->strict = false;
    p->allowReturnOutsideFunction = true;
    p->allowImportExportEverywhere = true;
    p->checkPrivateFields = false;
    p->allowSuperOutsideMethod = true;
    p->skipRegExpValidation = true;
    // No HTML-like comments; top-level await as in a module.
    p->inModule = true;
    array_clear(&p->reservedWords);
    array_push(&p->reservedWords, SV_LIT("enum"));
    array_clear(&p->reservedWordsStrict);
    array_push(&p->reservedWordsStrict, SV_LIT("enum"));
    array_clear(&p->reservedWordsStrictBind);
    array_push(&p->reservedWordsStrictBind, SV_LIT("enum"));
}

// ---------------------------------------------------------------- tokenizer

void tsp_readToken(JsParser *p, int code) {
    if (p->tsx) {
        jsxp_readToken(p, code);
        return;
    }
    jsp_readToken(p, code);
}

void tsp_getTokenFromCode(JsParser *p, int code) {
    if (code == '@') {
        ++p->pos;
        jsp_finishToken(p, &jt_at);
        return;
    }
    if (code == 0x85 || code == 0x200B) {
        // tsc's whitespace has NEL and ZERO WIDTH SPACE too
        ++p->pos;
        JSP_V(p, nextToken)(p);
        return;
    }
    if (code == '0' && jsp_charAt(p, p->pos + 1) >= '0' && jsp_charAt(p, p->pos + 1) <= '9') {
        // tsc's scanner rejects legacy octal (`01`) and leading-zero
        // decimals (`09`) in every file; acorn only in strict mode
        bool decimal = false;
        for (int i = p->pos + 1; jsp_charAt(p, i) >= '0' && jsp_charAt(p, i) <= '9'; ++i)
            if (jsp_charAt(p, i) >= '8') decimal = true;
        JSP_V(p, raiseRecoverable)(p, p->pos, decimal ? SV_LIT("Decimals with leading zeros are not allowed")
                                                      : SV_LIT("Octal literals are not allowed"));
    }
    jsp_getTokenFromCode(p, code);
}

void tsp_updateContext(JsParser *p, const JsTokenType *prevType) {
    if (p->type == &jt_at) {
        p->exprAllowed = false;
        return;
    }
    jsxp_updateContext(p, prevType);
}

// ---------------------------------------------------------------- pragmas

// The two regular expressions the C++ ran with std::regex (ECMAScript, the
// "C" locale's classes), matched by hand.
static bool regex_space(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r';
}

// ^///\s*<(\S+)\s.*?/>  -- the pragma name (group 1) of a `///` comment.
// (`.` stops at \n and \r, which a line comment never holds.)
static bool match_xml_start(StrView text, StrView *name) {
    size_t n = text.len, i = 0;
    if (n < 3 || memcmp(text.ptr, "///", 3) != 0) return false;
    i = 3;
    while (i < n && regex_space(text.ptr[i])) ++i;
    if (i >= n || text.ptr[i] != '<') return false;
    ++i;
    size_t nameStart = i;
    while (i < n && !regex_space(text.ptr[i])) ++i;
    if (i == nameStart) return false;
    size_t nameEnd = i;
    // \S+ is maximal, so what follows must be the \s
    if (i >= n) return false;
    ++i;
    // .*?/>
    bool found = false;
    for (size_t k = i; k + 1 < n; ++k) {
        if (text.ptr[k] == '\n' || text.ptr[k] == '\r') break;
        if (text.ptr[k] == '/' && text.ptr[k + 1] == '>') {
            found = true;
            break;
        }
    }
    if (!found) return false;
    *name = sv_make(text.ptr + nameStart, nameEnd - nameStart);
    return true;
}

// (\s<name>\s*=\s*)(?:(?:'([^']*)')|(?:"([^"]*)")), case-insensitive,
// searched: the argument's value, *at its offset in `text`. The C++
// returned the value as a C string, so it ends at its first NUL.
static bool pragma_arg(StrView text, const char *name, size_t *at, StrView *value) {
    size_t n = text.len, nl = strlen(name);
    for (size_t i = 0; i < n; ++i) {
        if (!regex_space(text.ptr[i])) continue;
        size_t j = i + 1;
        if (j + nl > n) continue;
        bool same = true;
        for (size_t k = 0; k < nl; ++k)
            if (tolower((unsigned char)text.ptr[j + k]) != tolower((unsigned char)name[k])) {
                same = false;
                break;
            }
        if (!same) continue;
        j += nl;
        while (j < n && regex_space(text.ptr[j])) ++j;
        if (j >= n || text.ptr[j] != '=') continue;
        ++j;
        while (j < n && regex_space(text.ptr[j])) ++j;
        if (j >= n || (text.ptr[j] != '\'' && text.ptr[j] != '"')) continue;
        char q = text.ptr[j];
        size_t v = j + 1, e = v;
        while (e < n && text.ptr[e] != q) ++e;
        if (e >= n) continue;
        *at = j + 1;
        size_t len = e - v;
        const void *nul = memchr(text.ptr + v, '\0', len);
        if (nul) len = (size_t)((const char *)nul - (text.ptr + v));
        *value = sv_make(text.ptr + v, len);
        return true;
    }
    return false;
}

typedef struct PragmaFound {
    int pos;
    const char *message;
} PragmaFound;

typedef struct PragmaBucket {
    PragmaFound *items;
    size_t len, cap;
} PragmaBucket;

static void bucket_push(JsParser *p, PragmaBucket *b, int pos, const char *message) {
    if (b->len == b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 4;
        PragmaFound *items = (PragmaFound *)arena_alloc(&p->tmp, xmul(cap, sizeof *items));
        if (b->len) memcpy(items, b->items, b->len * sizeof *items);
        b->items = items;
        b->cap = cap;
    }
    b->items[b->len].pos = pos;
    b->items[b->len].message = message;
    b->len++;
}

typedef struct PragmaRaise {
    PragmaBucket *buckets[2];
    int nbuckets;
} PragmaRaise;

static void pragma_raise_all(JsParser *p, void *ctx) {
    PragmaRaise *r = (PragmaRaise *)ctx;
    for (int k = 0; k < r->nbuckets; ++k)
        for (size_t i = 0; i < r->buckets[k]->len; ++i)
            jsp_raiseRecoverable(p, r->buckets[k]->items[i].pos, sv_from_cstr(r->buckets[k]->items[i].message));
}

void tsp_tsCheckPragmas(JsParser *p) {
    if (!p->out->program) return;
    JsNodeList *body = &jn_body_list(p->out->program);
    uint32_t limit = body->count ? body->items[0]->ustart : UINT32_MAX;
    // pragma names in first-seen order (tsc walks a Map), with their errors
    PragmaBucket reference = {NULL, 0, 0}, amd = {NULL, 0, 0};
    PragmaRaise order;
    order.nbuckets = 0;
    bool haveReference = false, haveAmd = false;
    int amdNames = 0;
    Str text = STR_INIT;
    for (size_t ci = 0; ci < p->out->comments.len; ++ci) {
        const JsComment *c = &p->out->comments.items[ci];
        if (c->ustart >= limit) break;
        if (c->block) continue;
        str_clear(&text);
        str_append(&text, SV_LIT("//"));
        str_append(&text, c->value);
        StrView tv = str_view(&text);
        StrView rawName;
        if (!match_xml_start(tv, &rawName)) continue;
        char nameBuf[16];
        bool isReference = false, isAmd = false;
        if (rawName.len < sizeof nameBuf) {
            for (size_t k = 0; k < rawName.len; ++k) nameBuf[k] = (char)tolower((unsigned char)rawName.ptr[k]);
            nameBuf[rawName.len] = '\0';
            isReference = rawName.len == 9 && memcmp(nameBuf, "reference", 9) == 0;
            isAmd = rawName.len == 10 && memcmp(nameBuf, "amd-module", 10) == 0;
        }
        int at = (int)c->ustart;
        size_t ap = 0;
        StrView v;
        if (isReference) {
            if (!haveReference) {
                haveReference = true;
                order.buckets[order.nbuckets++] = &reference;
            }
            if (pragma_arg(tv, "no-default-lib", &ap, &v) && sv_eq_cstr(v, "true")) continue;
            size_t typesAt = 0;
            if (pragma_arg(tv, "types", &typesAt, &v)) {
                StrView mode;
                if (pragma_arg(tv, "resolution-mode", &ap, &mode) && !sv_eq_cstr(mode, "import") &&
                    !sv_eq_cstr(mode, "require"))
                    bucket_push(p, &reference, (int)js_parse_u16_offset(p->out, c->start + (uint32_t)typesAt),
                                "`resolution-mode` should be either `require` or `import`");
                continue;
            }
            if (pragma_arg(tv, "lib", &ap, &v) || pragma_arg(tv, "path", &ap, &v)) continue;
            bucket_push(p, &reference, at, "Invalid 'reference' directive syntax");
        } else if (isAmd) {
            if (!pragma_arg(tv, "name", &ap, &v)) continue;  // a pragma without its required argument is ignored
            if (!haveAmd) {
                haveAmd = true;
                order.buckets[order.nbuckets++] = &amd;
            }
            if (amdNames++) bucket_push(p, &amd, at, "An AMD module cannot have multiple name assignments");
        }
    }
    str_free(&text);
    // Called after the parse, outside its recovery: with recovery off the
    // error is thrown, and js_parse records it like one escaping the parse.
    pragma_raise_all(p, &order);
}

// ---------------------------------------------------------------- errors

void tsp_raiseRecoverable(JsParser *p, int at, StrView message) {
    // Keep what tsc's scanner and parser report; drop acorn's early errors
    // that tsc leaves to its binder and checker.
    static const char *const kKeep[] = {
        "Escape sequence in keyword",
        "Bad escape sequence",
        "Octal literal in template",
        "Invalid escape sequence in template",
        "Numeric separator",
        "The keyword 'enum' is reserved",
        "Octal literals are not allowed",
        "Decimals with leading zeros are not allowed",
        "Unexpected keyword",
        "'super' may not use type arguments",
        "Neither decorators nor modifiers may be applied to 'this' parameters",
        "An optional chain cannot contain private identifiers",
    };
    for (size_t i = 0; i < sizeof kKeep / sizeof kKeep[0]; ++i)
        if (sv_starts_with(message, sv_from_cstr(kKeep[i]))) {
            jsp_raiseRecoverable(p, at, message);
            return;
        }
}

void tsp_checkPatternErrors(JsParser *p, JspDestructuringErrors *r, bool isAssign) {
    (void)p;
    (void)r;
    (void)isAssign;
}

bool tsp_checkExpressionErrors(JsParser *p, JspDestructuringErrors *r, bool andThrow) {
    (void)p;
    // `({a = 1})` parses in tsc (a ShorthandPropertyAssignment with an
    // initializer); the checker rejects it.
    if (!r || andThrow) return false;
    return r->shorthandAssign >= 0 || r->doubleProto >= 0;
}

void tsp_checkYieldAwaitInDefaultParams(JsParser *p) { (void)p; }

void tsp_checkUnreserved(JsParser *p, JsNode *ref) {
    int s = (int)ref->ustart;
    StrView name = ref->str;
    if (jsp_inGenerator(p) && sv_eq_cstr(name, "yield"))
        JSP_V(p, raiseRecoverable)(p, s, SV_LIT("Cannot use 'yield' as identifier inside a generator"));
    if (jsp_inAsync(p) && sv_eq_cstr(name, "await"))
        JSP_V(p, raiseRecoverable)(p, s, SV_LIT("Cannot use 'await' as identifier inside an async function"));
    if (jsp_isKeywordWord(p, name)) jsp_raise(p, s, jsp_cat(p, 3, SV_LIT("Unexpected keyword '"), name, SV_LIT("'")));
    if (sv_eq_cstr(name, "enum")) JSP_V(p, raiseRecoverable)(p, s, SV_LIT("The keyword 'enum' is reserved"));
}

void tsp_checkLValSimple(JsParser *p, JsNode *expr, int bindingType, JspSvVec *checkClashes) {
    (void)p;
    (void)expr;
    (void)bindingType;
    (void)checkClashes;
}
void tsp_checkLValPattern(JsParser *p, JsNode *expr, int bindingType, JspSvVec *checkClashes) {
    (void)p;
    (void)expr;
    (void)bindingType;
    (void)checkClashes;
}
void tsp_checkLValInnerPattern(JsParser *p, JsNode *expr, int bindingType, JspSvVec *checkClashes) {
    (void)p;
    (void)expr;
    (void)bindingType;
    (void)checkClashes;
}

// ---------------------------------------------------------------- speculation

void tsp_tsSave(JsParser *p, TspSave *s) {
    jsp_takeSnapshot(p, &s->snap);
    s->errors = p->out->errors.len;
    s->sawErrors = p->sawErrors;
    s->hasError = p->out->has_error;
    s->firstErrorOffset = p->out->first_error_offset;
    s->inDisallowConditionalTypes = p->inDisallowConditionalTypes;
    s->inDecorator = p->inDecorator;
    s->inType = p->inType;
    s->inAmbient = p->inAmbient;
}

void tsp_tsRestore(JsParser *p, const TspSave *s) {
    jsp_restoreSnapshot(p, &s->snap);
    if (p->out->errors.len > s->errors) jsp_errors_truncate(p, s->errors);
    p->sawErrors = s->sawErrors;
    p->out->has_error = s->hasError;
    p->out->first_error_offset = s->firstErrorOffset;
    p->inDisallowConditionalTypes = s->inDisallowConditionalTypes;
    p->inDecorator = s->inDecorator;
    p->inType = s->inType;
    p->inAmbient = s->inAmbient;
}

void tsp_tsRelease(JsParser *p, const TspSave *s) { jsp_releaseSnapshot(p, &s->snap); }

typedef struct LookCtx {
    TspBoolFn f;
    void *ctx;
    bool r;
} LookCtx;

static void look_run(JsParser *p, void *ctx) {
    LookCtx *c = (LookCtx *)ctx;
    c->r = c->f(p, c->ctx);
}

bool tsp_lookAhead(JsParser *p, TspBoolFn f, void *ctx) {
    TspSave s;
    tsp_tsSave(p, &s);
    LookCtx c;
    c.f = f;
    c.ctx = ctx;
    c.r = false;
    if (!jsp_try(p, JSP_EXC_SYNTAX, look_run, &c, NULL, NULL)) c.r = false;
    tsp_tsRestore(p, &s);
    tsp_tsRelease(p, &s);
    return c.r;
}

typedef struct TryCtx {
    TspNodeFn f;
    void *ctx;
    JsNode *r;
} TryCtx;

static void try_run(JsParser *p, void *ctx) {
    TryCtx *c = (TryCtx *)ctx;
    c->r = c->f(p, c->ctx);
}

JsNode *tsp_tryParse(JsParser *p, TspNodeFn f, void *ctx) {
    TspSave s;
    tsp_tsSave(p, &s);
    TryCtx c;
    c.f = f;
    c.ctx = ctx;
    c.r = NULL;
    if (!jsp_try(p, JSP_EXC_SYNTAX, try_run, &c, NULL, NULL)) c.r = NULL;
    if (!c.r) tsp_tsRestore(p, &s);
    tsp_tsRelease(p, &s);
    return c.r;
}

// ---------------------------------------------------------------- token helpers

bool tsp_isWord(const JsParser *p, const char *w) {
    return p->type == &jt_name && jsp_value_is(p, w) && !p->containsEsc;
}

bool tsp_hasPrecedingLineBreak(const JsParser *p) { return jsp_lineBreakIn(p, p->lastTokEnd, p->start); }

bool tsp_isIdentToken(JsParser *p) {
    if (p->type != &jt_name) return false;
    if (jsp_value_is(p, "enum")) return false;
    if (jsp_value_is(p, "yield") && !p->containsEsc && jsp_inGenerator(p)) return false;
    return true;
}

bool tsp_isIdentOrKeywordToken(const JsParser *p) { return p->type == &jt_name || p->type->keyword != NULL; }

bool tsp_isLiteralPropertyNameToken(const JsParser *p) {
    return tsp_isIdentOrKeywordToken(p) || p->type == &jt_string || p->type == &jt_num;
}

bool tsp_isModifierToken(const JsParser *p) {
    if (p->type == &jt__const || p->type == &jt__export || p->type == &jt__default || p->type == &jt__in) return true;
    if (p->type != &jt_name) return false;
    static const char *const kMods[] = {"abstract", "accessor", "async",    "declare",  "out",   "override",
                                        "private",  "protected", "public", "readonly", "static"};
    for (size_t i = 0; i < sizeof kMods / sizeof kMods[0]; ++i)
        if (jsp_value_is(p, kMods[i])) return true;
    return false;
}

bool tsp_isLt(JsParser *p) {
    return (p->type == &jt_relational && jsp_value_is(p, "<")) || p->type == &jt_jsxTagStart ||
           (p->type == &jt_bitShift && p->value.len >= 2 && p->value.ptr[0] == '<');
}

bool tsp_isGtStart(const JsParser *p) {
    return (p->type == &jt_relational || p->type == &jt_bitShift || p->type == &jt_assign) && p->value.len != 0 &&
           p->value.ptr[0] == '>';
}

void tsp_splitToken(JsParser *p, int len, const JsTokenType *t, const char *val) {
    p->pos = p->start + len;
    p->end = p->pos;
    p->endLoc.line = p->startLoc.line;
    p->endLoc.column = p->startLoc.column + (uint32_t)len;
    p->type = t;
    str_set(&p->value, sv_from_cstr(val));
    p->exprAllowed = true;
}

void tsp_reReadLtAsRelational(JsParser *p) {
    if (p->type == &jt_jsxTagStart) {
        // acorn-jsx pushed j_expr and j_oTag for the tag start.
        if (p->context.len >= 2 && array_last(&p->context) == &jc_j_oTag) p->context.len--;
        if (p->context.len != 0 && array_last(&p->context) == &jc_j_expr) p->context.len--;
        p->type = &jt_relational;
        str_set(&p->value, SV_LIT("<"));
        p->exprAllowed = true;
    } else if (p->type == &jt_bitShift && p->value.len >= 2 && p->value.ptr[0] == '<') {
        tsp_splitToken(p, 1, &jt_relational, "<");
    }
}

bool tsp_eatLt(JsParser *p) {
    if (!tsp_isLt(p)) return false;
    tsp_reReadLtAsRelational(p);
    JSP_V(p, next)(p, false);
    return true;
}

void tsp_expectGt(JsParser *p) {
    if (p->type == &jt_relational && jsp_value_is(p, ">")) {
        JSP_V(p, next)(p, false);
        return;
    }
    if (tsp_isGtStart(p)) {
        tsp_splitToken(p, 1, &jt_relational, ">");
        JSP_V(p, next)(p, false);
        return;
    }
    jsp_unexpected(p, -1);
}

typedef struct PeekCtx {
    TspPeek r;
} PeekCtx;

static void peek_run(JsParser *p, void *ctx) {
    PeekCtx *c = (PeekCtx *)ctx;
    JSP_V(p, next)(p, false);
    c->r.type = p->type;
    c->r.value = jsp_tmp_str(p, str_view(&p->value));
    c->r.lineBreakBefore = jsp_lineBreakIn(p, p->lastTokEnd, p->start);
    c->r.esc = p->containsEsc;
    c->r.start = p->start;
}

TspPeek tsp_peek(JsParser *p) {
    TspSave s;
    tsp_tsSave(p, &s);
    PeekCtx c;
    c.r.type = NULL;
    c.r.value = sv_make("", 0);
    c.r.lineBreakBefore = false;
    c.r.esc = false;
    c.r.start = -1;
    if (!jsp_try(p, JSP_EXC_SYNTAX, peek_run, &c, NULL, NULL)) c.r.type = NULL;
    tsp_tsRestore(p, &s);
    tsp_tsRelease(p, &s);
    return c.r;
}

bool tsp_peekIs(JsParser *p, const JsTokenType *t) { return tsp_peek(p).type == t; }

static bool la_nextIdentSameLine(JsParser *p, void *ctx) {
    (void)ctx;
    JSP_V(p, next)(p, false);
    return tsp_isIdentToken(p) && !tsp_hasPrecedingLineBreak(p);
}

bool tsp_nextTokenIsIdentOnSameLine(JsParser *p) { return tsp_lookAhead(p, la_nextIdentSameLine, NULL); }

static bool la_nextIdentOrKeywordSameLine(JsParser *p, void *ctx) {
    (void)ctx;
    JSP_V(p, next)(p, false);
    return tsp_isIdentOrKeywordToken(p) && !tsp_hasPrecedingLineBreak(p);
}

bool tsp_nextTokenIsIdentOrKeywordOnSameLine(JsParser *p) {
    return tsp_lookAhead(p, la_nextIdentOrKeywordSameLine, NULL);
}

bool tsp_canFollowModifier(const JsParser *p) {
    return p->type == &jt_bracketL || p->type == &jt_braceL || p->type == &jt_star || p->type == &jt_ellipsis ||
           p->type == &jt_privateId || tsp_isLiteralPropertyNameToken(p);
}

static bool canFollowExport(JsParser *p) {
    return p->type == &jt_at ||
           (p->type != &jt_star && !tsp_isWord(p, "as") && p->type != &jt_braceL && tsp_canFollowModifier(p));
}

static bool la_nextIsClassSameLine(JsParser *p, void *ctx) {
    (void)ctx;
    JSP_V(p, next)(p, false);
    return p->type == &jt__class && !tsp_hasPrecedingLineBreak(p);
}

static bool la_nextIsFunctionSameLine(JsParser *p, void *ctx) {
    (void)ctx;
    JSP_V(p, next)(p, false);
    return p->type == &jt__function && !tsp_hasPrecedingLineBreak(p);
}

static bool nextCanFollowDefault(JsParser *p, void *ctx) {
    (void)ctx;
    JSP_V(p, next)(p, false);
    if (p->type == &jt__class || p->type == &jt__function || tsp_isWord(p, "interface") || p->type == &jt_at)
        return true;
    if (tsp_isWord(p, "abstract")) return tsp_lookAhead(p, la_nextIsClassSameLine, NULL);
    if (tsp_isWord(p, "async")) return tsp_lookAhead(p, la_nextIsFunctionSameLine, NULL);
    return false;
}

static bool la_nextCanFollowExport(JsParser *p, void *ctx) {
    (void)ctx;
    JSP_V(p, next)(p, false);
    return canFollowExport(p);
}

// nextTokenCanFollowModifier, at a modifier token (consumes tokens).
bool tsp_nextTokenCanFollowModifier(JsParser *p) {
    if (p->type == &jt__const) {
        JSP_V(p, next)(p, false);
        return tsp_isWord(p, "enum");
    }
    if (p->type == &jt__export) {
        JSP_V(p, next)(p, false);
        if (p->type == &jt__default) return tsp_lookAhead(p, nextCanFollowDefault, NULL);
        if (tsp_isWord(p, "type")) return tsp_lookAhead(p, la_nextCanFollowExport, NULL);
        return canFollowExport(p);
    }
    if (p->type == &jt__default) return nextCanFollowDefault(p, NULL);
    if (tsp_isWord(p, "static")) {
        JSP_V(p, next)(p, false);
        return tsp_canFollowModifier(p);
    }
    if (tsp_isWord(p, "get") || tsp_isWord(p, "set")) {
        JSP_V(p, next)(p, false);
        return p->type == &jt_bracketL || p->type == &jt_privateId || tsp_isLiteralPropertyNameToken(p);
    }
    JSP_V(p, next)(p, false);
    if (tsp_hasPrecedingLineBreak(p)) return false;
    return tsp_canFollowModifier(p);
}

typedef struct OkCtx {
    bool ok;
} OkCtx;

static void run_nextTokenCanFollowModifier(JsParser *p, void *ctx) {
    ((OkCtx *)ctx)->ok = tsp_nextTokenCanFollowModifier(p);
}

bool tsp_parseAnyContextualModifier(JsParser *p) {
    if (!tsp_isModifierToken(p)) return false;
    TspSave s;
    tsp_tsSave(p, &s);
    OkCtx c;
    c.ok = false;
    if (!jsp_try(p, JSP_EXC_SYNTAX, run_nextTokenCanFollowModifier, &c, NULL, NULL)) c.ok = false;
    tsp_tsRestore(p, &s);
    tsp_tsRelease(p, &s);
    if (c.ok) JSP_V(p, next)(p, false);
    return c.ok;
}

JsNode *tsp_extendTo(JsParser *p, JsNode *n) {
    if (p->lastTokEnd > (int)n->uend) jsp_finishNode(p, n, (JsNodeType)n->type);
    return n;
}

JsNode *tsp_finishAt(JsParser *p, JsNode *n, JsNodeType t, JsNode *endNode) {
    return jsp_finishNodeAt(p, n, t, (int)endNode->uend, endNode->loc_end);
}

// ---------------------------------------------------------------- types

// The C++ `catch (...) { restore; throw; }` around a type parse: the two
// context flags go back to what they were as an exception passes.
typedef struct TypeFlagsGuard {
    JspUnwind u;
    bool saved, savedType;
} TypeFlagsGuard;

static void type_flags_unwind(JsParser *p, JspUnwind *self) {
    TypeFlagsGuard *g = (TypeFlagsGuard *)self;
    p->inDisallowConditionalTypes = g->saved;
    p->inType = g->savedType;
}

JsNode *tsp_tsWrapAnnotation(JsParser *p, int startPos, JsPos sLoc, JsNode *t) {
    JsNode *a = jsp_startNodeAt(p, startPos, sLoc);
    jn_typeAnnotation(a) = t;
    return jsp_finishNode(p, a, JSN_TSTypeAnnotation);
}

JsNode *tsp_tsParseTypeInContext(JsParser *p, bool disallowConditional) {
    TypeFlagsGuard g;
    g.saved = p->inDisallowConditionalTypes;
    g.savedType = p->inType;
    p->inDisallowConditionalTypes = disallowConditional;
    p->inType = true;
    JsNode *t = NULL;
    jsp_unwind_push(p, &g.u, type_flags_unwind);
    t = tsp_tsParseType(p);
    jsp_unwind_pop(p, &g.u);
    p->inDisallowConditionalTypes = g.saved;
    p->inType = g.savedType;
    return t;
}

JsNode *tsp_tsParseTypeAnnotation(JsParser *p) {
    int s = p->start;
    JsPos sl = p->startLoc;
    jsp_expect(p, &jt_colon);
    return tsp_tsWrapAnnotation(p, s, sl, tsp_tsParseTypeInContext(p, false));
}

JsNode *tsp_tsTryParseTypeAnnotation(JsParser *p) {
    return p->type == &jt_colon ? tsp_tsParseTypeAnnotation(p) : NULL;
}

// parseReturnType: `: T` (or, in a function type, `=> T`), as a
// TSTypeAnnotation starting at the `:` / `=>`.
JsNode *tsp_tsParseReturnType(JsParser *p, bool arrow, bool isType) {
    int s = p->start;
    JsPos sl = p->startLoc;
    if (arrow) {
        jsp_expect(p, &jt_arrow);
    } else if (!jsp_eat(p, &jt_colon)) {
        if (isType && p->type == &jt_arrow) {
            // tsc: "':' expected", then parses the type anyway
            jsp_raiseRecoverable(p, p->start, SV_LIT("Unexpected token"));
            JSP_V(p, next)(p, false);
        } else {
            return NULL;
        }
    }
    TypeFlagsGuard g;
    g.saved = p->inDisallowConditionalTypes;
    g.savedType = p->inType;
    p->inDisallowConditionalTypes = false;
    p->inType = true;
    JsNode *t;
    jsp_unwind_push(p, &g.u, type_flags_unwind);
    t = tsp_tsParseTypeOrTypePredicate(p);
    jsp_unwind_pop(p, &g.u);
    p->inDisallowConditionalTypes = g.saved;
    p->inType = g.savedType;
    return tsp_tsWrapAnnotation(p, s, sl, t);
}

static JsNode *try_identIs(JsParser *p, void *ctx) {
    (void)ctx;
    JsNode *id = JSP_V(p, parseIdent)(p, true);
    if (tsp_isWord(p, "is") && !tsp_hasPrecedingLineBreak(p)) {
        JSP_V(p, next)(p, false);
        return id;
    }
    return NULL;
}

JsNode *tsp_tsParseTypeOrTypePredicate(JsParser *p) {
    int s = p->start;
    JsPos sl = p->startLoc;
    JsNode *param = NULL;
    if (tsp_isIdentToken(p)) param = tsp_tryParse(p, try_identIs, NULL);
    JsNode *t = tsp_tsParseType(p);
    if (!param) return t;
    JsNode *node = jsp_startNodeAt(p, s, sl);
    jn_parameterName(node) = param;
    // the predicate's annotation spans the type (without its parentheses)
    jn_typeAnnotation(node) =
        tsp_finishAt(p, jsp_startNodeAt(p, (int)t->ustart, t->loc_start), JSN_TSTypeAnnotation, t);
    jn_typeAnnotation(jn_typeAnnotation(node)) = t;
    return jsp_finishNode(p, node, JSN_TSTypePredicate);
}

static JsNode *tsParseType_body(JsParser *p) {
    if (p->type == &jt_jsxTagStart) tsp_reReadLtAsRelational(p);
    if (tsp_tsIsStartOfFunctionTypeOrConstructorType(p)) return tsp_tsParseFunctionOrConstructorType(p);
    int s = p->start;
    JsPos sl = p->startLoc;
    JsNode *t = tsp_tsParseUnionOrIntersection(p, true);
    if (!p->inDisallowConditionalTypes && !tsp_hasPrecedingLineBreak(p) && p->type == &jt__extends) {
        JSP_V(p, next)(p, false);
        JsNode *node = jsp_startNodeAt(p, s, sl);
        jn_checkType(node) = t;
        jn_extendsType(node) = tsp_tsParseTypeInContext(p, true);
        jsp_expect(p, &jt_question);
        jn_trueType(node) = tsp_tsParseTypeInContext(p, false);
        jsp_expect(p, &jt_colon);
        jn_falseType(node) = tsp_tsParseTypeInContext(p, false);
        return jsp_finishNode(p, node, JSN_TSConditionalType);
    }
    return t;
}

JsNode *tsp_tsParseType(JsParser *p) {
    JspDepthGuard guard;
    jsp_depth_enter(p, &guard);
    JsNode *r = tsParseType_body(p);
    jsp_depth_leave(p, &guard);
    return r;
}

static JsNode *union_constituent(JsParser *p, bool isUnion) {
    return isUnion ? tsp_tsParseUnionOrIntersection(p, false) : tsp_tsParseTypeOperatorOrHigher(p);
}

static JsNode *union_toError(JsParser *p, bool isUnion) {
    // tsc: function/constructor types must be parenthesized in a union
    // or intersection; it parses one anyway and reports it.
    if (!tsp_tsIsStartOfFunctionTypeOrConstructorType(p)) return NULL;
    JsNode *t = tsp_tsParseFunctionOrConstructorType(p);
    jsp_raiseRecoverable(p, (int)t->ustart,
                         jsp_cat(p, 4, t->type == JSN_TSFunctionType ? SV_LIT("Function") : SV_LIT("Constructor"),
                                 SV_LIT(" type notation must be parenthesized when used in "),
                                 isUnion ? SV_LIT("a union") : SV_LIT("an intersection"), SV_LIT(" type")));
    return t;
}

JsNode *tsp_tsParseUnionOrIntersection(JsParser *p, bool isUnion) {
    const JsTokenType *op = isUnion ? &jt_bitwiseOR : &jt_bitwiseAND;
    int s = p->start;
    JsPos sl = p->startLoc;
    bool leading = jsp_eat(p, op);
    JsNode *t = NULL;
    if (leading) t = union_toError(p, isUnion);
    if (!t) t = union_constituent(p, isUnion);
    if (p->type == op || leading) {
        JsNodeVec types = JSP_NVEC_INIT;
        jsp_nvec_push(p, &types, t);
        while (jsp_eat(p, op)) {
            JsNode *n = union_toError(p, isUnion);
            jsp_nvec_push(p, &types, n ? n : union_constituent(p, isUnion));
        }
        JsNode *node = jsp_startNodeAt(p, s, sl);
        jn_types(node) = jsp_list(p, &types);
        t = jsp_finishNode(p, node, isUnion ? JSN_TSUnionType : JSN_TSIntersectionType);
    }
    return t;
}

typedef struct DisallowGuard {
    JspUnwind u;
    bool saved;
} DisallowGuard;

static void disallow_unwind(JsParser *p, JspUnwind *self) {
    p->inDisallowConditionalTypes = ((DisallowGuard *)self)->saved;
}

static JsNode *tsParseTypeOperatorOrHigher_body(JsParser *p) {
    if (tsp_isWord(p, "keyof") || tsp_isWord(p, "unique") || tsp_isWord(p, "readonly")) {
        JsNode *node = jsp_startNode(p);
        node->op = tsp_isWord(p, "keyof")    ? SV_LIT("keyof")
                   : tsp_isWord(p, "unique") ? SV_LIT("unique")
                                             : SV_LIT("readonly");
        JSP_V(p, next)(p, false);
        jn_typeAnnotation(node) = tsp_tsParseTypeOperatorOrHigher(p);
        return jsp_finishNode(p, node, JSN_TSTypeOperator);
    }
    if (tsp_isWord(p, "infer")) return tsp_tsParseInferType(p);
    DisallowGuard g;
    g.saved = p->inDisallowConditionalTypes;
    p->inDisallowConditionalTypes = false;
    JsNode *t;
    jsp_unwind_push(p, &g.u, disallow_unwind);
    t = tsp_tsParsePostfixTypeOrHigher(p);
    jsp_unwind_pop(p, &g.u);
    p->inDisallowConditionalTypes = g.saved;
    return t;
}

JsNode *tsp_tsParseTypeOperatorOrHigher(JsParser *p) {
    JspDepthGuard guard;
    jsp_depth_enter(p, &guard);
    JsNode *r = tsParseTypeOperatorOrHigher_body(p);
    jsp_depth_leave(p, &guard);
    return r;
}

static JsNode *try_inferConstraint(JsParser *p, void *ctx) {
    (void)ctx;
    if (!jsp_eat(p, &jt__extends)) return NULL;
    JsNode *c = tsp_tsParseTypeInContext(p, true);
    if (p->inDisallowConditionalTypes || p->type != &jt_question) return c;
    return NULL;
}

JsNode *tsp_tsParseInferType(JsParser *p) {
    JsNode *node = jsp_startNode(p);
    JSP_V(p, next)(p, false);  // infer
    JsNode *tp = jsp_startNode(p);
    if (!tsp_isIdentToken(p)) jsp_unexpected(p, -1);
    jn_name(tp) = JSP_V(p, parseIdent)(p, true);
    JsNode *constraint = tsp_tryParse(p, try_inferConstraint, NULL);
    jn_constraint(tp) = constraint;
    jn_typeParameter(node) = jsp_finishNode(p, tp, JSN_TSTypeParameter);
    return jsp_finishNode(p, node, JSN_TSInferType);
}

static bool la_nextStartsType(JsParser *p, void *ctx) {
    (void)ctx;
    JSP_V(p, next)(p, false);
    return tsp_tsIsStartOfType(p, false);
}

JsNode *tsp_tsParsePostfixTypeOrHigher(JsParser *p) {
    int s = p->start;
    JsPos sl = p->startLoc;
    JsNode *t = tsp_tsParseNonArrayType(p);
    while (!tsp_hasPrecedingLineBreak(p)) {
        if (p->type == &jt_prefix && jsp_value_is(p, "!")) {
            // JSDoc `T!` (tsc parses it; the checker rejects it)
            JSP_V(p, next)(p, false);
            t = tsp_tsJsDocWrap(p, JSN_TSJSDocNonNullableType, t, s, sl, true);
        } else if (p->type == &jt_question) {
            bool startsType = tsp_lookAhead(p, la_nextStartsType, NULL);
            if (startsType) return t;
            // JSDoc `T?`; a tuple element turns it into a TSOptionalType
            JSP_V(p, next)(p, false);
            t = tsp_tsJsDocWrap(p, JSN_TSJSDocNullableType, t, s, sl, true);
        } else if (p->type == &jt_bracketL) {
            JSP_V(p, next)(p, false);
            JsNode *node = jsp_startNodeAt(p, s, sl);
            if (tsp_tsIsStartOfType(p, false)) {
                jn_objectType(node) = t;
                jn_indexType(node) = tsp_tsParseTypeInContext(p, false);
                jsp_expect(p, &jt_bracketR);
                t = jsp_finishNode(p, node, JSN_TSIndexedAccessType);
            } else {
                jsp_expect(p, &jt_bracketR);
                jn_elementType(node) = t;
                t = jsp_finishNode(p, node, JSN_TSArrayType);
            }
        } else {
            return t;
        }
    }
    return t;
}

JsNode *tsp_tsParseKeywordType(JsParser *p, JsNodeType t) {
    JsNode *node = jsp_startNode(p);
    JSP_V(p, next)(p, false);
    return jsp_finishNode(p, node, t);
}

static bool la_nextIsImport(JsParser *p, void *ctx) {
    (void)ctx;
    JSP_V(p, next)(p, false);
    return p->type == &jt__import;
}

static JsNode *tsParseNonArrayType_body(JsParser *p) {
    if (p->type == &jt_name && !p->containsEsc) {
        static const struct {
            const char *word;
            JsNodeType t;
        } kKeywords[] = {{"any", JSN_TSAnyKeyword},         {"unknown", JSN_TSUnknownKeyword},
                         {"string", JSN_TSStringKeyword},   {"number", JSN_TSNumberKeyword},
                         {"bigint", JSN_TSBigIntKeyword},   {"symbol", JSN_TSSymbolKeyword},
                         {"boolean", JSN_TSBooleanKeyword}, {"undefined", JSN_TSUndefinedKeyword},
                         {"never", JSN_TSNeverKeyword},     {"object", JSN_TSObjectKeyword}};
        for (size_t i = 0; i < sizeof kKeywords / sizeof kKeywords[0]; ++i) {
            if (jsp_value_is(p, kKeywords[i].word)) {
                TspPeek pk = tsp_peek(p);
                if (pk.type == &jt_dot) return tsp_tsParseTypeReference(p);
                return tsp_tsParseKeywordType(p, kKeywords[i].t);
            }
        }
        if (jsp_value_is(p, "asserts")) {
            TspPeek pk = tsp_peek(p);
            if (pk.type && (pk.type == &jt_name || pk.type->keyword) && !pk.lineBreakBefore)
                return tsp_tsParseAssertsTypePredicate(p);
            return tsp_tsParseTypeReference(p);
        }
        return tsp_tsParseTypeReference(p);
    }
    if (p->type == &jt_string || p->type == &jt_num || p->type == &jt__true || p->type == &jt__false)
        return tsp_tsParseLiteralType(p, false);
    if (p->type == &jt__null) return tsp_tsParseKeywordType(p, JSN_TSNullKeyword);
    if (p->type == &jt_plusMin && jsp_value_is(p, "-")) {
        TspPeek pk = tsp_peek(p);
        if (pk.type == &jt_num) return tsp_tsParseLiteralType(p, true);
        return tsp_tsParseTypeReference(p);
    }
    if (p->type == &jt__void) return tsp_tsParseKeywordType(p, JSN_TSVoidKeyword);
    if (p->type == &jt__this) {
        JsNode *thisType = tsp_tsParseKeywordType(p, JSN_TSThisType);
        if (tsp_isWord(p, "is") && !tsp_hasPrecedingLineBreak(p)) return tsp_tsParseThisTypePredicate(p, thisType);
        return thisType;
    }
    if (p->type == &jt__typeof) {
        bool isImport = tsp_lookAhead(p, la_nextIsImport, NULL);
        if (isImport) {
            int s = p->start;
            JsPos sl = p->startLoc;
            JSP_V(p, next)(p, false);
            return tsp_tsParseImportType(p, s, sl, true);
        }
        return tsp_tsParseTypeQuery(p);
    }
    if (p->type == &jt_braceL) return tsp_tsParseTypeLiteralOrMapped(p);
    if (p->type == &jt_bracketL) return tsp_tsParseTupleType(p);
    if (p->type == &jt_parenL) return tsp_tsParseParenthesizedType(p);
    if (p->type == &jt__import) return tsp_tsParseImportType(p, p->start, p->startLoc, false);
    if (p->type == &jt_backQuote) return tsp_tsParseTemplateType(p);
    // JSDoc types (`*`, `?`, `?T`, `!T`, `function(T): U`): tsc parses them
    // and its checker rejects them in TypeScript; typescript-estree's
    // TSJSDoc* nodes (see js_parse.h).
    if (p->type == &jt_star) {
        JsNode *node = jsp_startNode(p);
        JSP_V(p, next)(p, false);
        return jsp_finishNode(p, node, JSN_TSJSDocAllType);
    }
    if (p->type == &jt_question || p->type == &jt_coalesce) {
        if (p->type == &jt_coalesce) tsp_splitToken(p, 1, &jt_question, "?");
        int s = p->start;
        JsPos sl = p->startLoc;
        JsNode *node = jsp_startNode(p);
        JSP_V(p, next)(p, false);
        if (p->type == &jt_comma || p->type == &jt_braceR || p->type == &jt_parenR || tsp_isGtStart(p) ||
            p->type == &jt_eq || p->type == &jt_bitwiseOR)
            return jsp_finishNode(p, node, JSN_TSJSDocUnknownType);
        return tsp_tsJsDocWrap(p, JSN_TSJSDocNullableType, tsp_tsParseType(p), s, sl, false);
    }
    if (p->type == &jt_prefix && jsp_value_is(p, "!")) {
        int s = p->start;
        JsPos sl = p->startLoc;
        JSP_V(p, next)(p, false);
        return tsp_tsJsDocWrap(p, JSN_TSJSDocNonNullableType, tsp_tsParseNonArrayType(p), s, sl, false);
    }
    if (p->type == &jt__function) {
        if (!tsp_peekIs(p, &jt_parenL)) return tsp_tsParseTypeReference(p);
        JsNode *node = jsp_startNode(p);
        JSP_V(p, next)(p, false);
        jsp_expect(p, &jt_parenL);
        JsNodeVec params = JSP_NVEC_INIT;
        bool first = true;
        while (!jsp_eat(p, &jt_parenR)) {
            if (!first) {
                jsp_expect(p, &jt_comma);
                if (jsp_eat(p, &jt_parenR)) break;
            }
            first = false;
            int ps = p->start;
            JsPos psl = p->startLoc;
            JsNode *label = NULL;
            if ((p->type == &jt__this || p->type == &jt__new) && tsp_peekIs(p, &jt_colon)) {
                label = jsp_startNode(p);
                label->str = p->type == &jt__this ? SV_LIT("this") : SV_LIT("new");
                JSP_V(p, next)(p, false);
                jsp_finishNode(p, label, JSN_Identifier);
                JSP_V(p, next)(p, false);
            }
            int ts0 = p->start;
            JsPos tl = p->startLoc;
            bool rest = jsp_eat(p, &jt_ellipsis);
            JsNode *t = tsp_tsParseTypeInContext(p, false);
            if (rest) {
                JsNode *r = jsp_startNodeAt(p, ts0, tl);
                jn_typeAnnotation(r) = t;
                t = jsp_finishNode(p, r, JSN_TSRestType);
            }
            if (jsp_eat(p, &jt_eq)) t = tsp_tsJsDocWrap(p, JSN_TSJSDocOptionalType, t, ts0, tl, true);
            if (label) {
                JsNode *m = jsp_startNodeAt(p, ps, psl);
                jn_label(m) = label;
                jn_elementType(m) = t;
                t = jsp_finishNode(p, m, JSN_TSNamedTupleMember);
            }
            jsp_nvec_push(p, &params, t);
        }
        jn_params(node) = jsp_list(p, &params);
        jn_returnType(node) = tsp_tsParseReturnType(p, false, false);
        return jsp_finishNode(p, node, JSN_TSJSDocFunctionType);
    }
    return tsp_tsParseTypeReference(p);
}

JsNode *tsp_tsParseNonArrayType(JsParser *p) {
    JspDepthGuard guard;
    jsp_depth_enter(p, &guard);
    JsNode *r = tsParseNonArrayType_body(p);
    jsp_depth_leave(p, &guard);
    return r;
}

JsNode *tsp_tsParseLiteralType(JsParser *p, bool negative) {
    JsNode *node = jsp_startNode(p);
    JsNode *lit;
    if (negative) {
        JsNode *u = jsp_startNode(p);
        u->op = SV_LIT("-");
        jn_set(u, JS_FLAG_PREFIX, true);
        JSP_V(p, next)(p, false);
        if (p->type != &jt_num) jsp_unexpected(p, -1);
        jn_argument(u) = JSP_V(p, parseLiteral)(p);
        lit = jsp_finishNode(p, u, JSN_UnaryExpression);
    } else if (p->type == &jt__true || p->type == &jt__false) {
        lit = jsp_startNode(p);
        lit->lit = JS_LIT_BOOL;
        jn_set(lit, JS_FLAG_BOOL_VALUE, p->type == &jt__true);
        lit->str = sv_from_cstr(p->type->keyword);
        JSP_V(p, next)(p, false);
        jsp_finishNode(p, lit, JSN_Literal);
    } else {
        lit = JSP_V(p, parseLiteral)(p);
    }
    jn_literal(node) = lit;
    return jsp_finishNode(p, node, JSN_TSLiteralType);
}

JsNode *tsp_tsParseTemplateType(JsParser *p) {
    JsNode *outer = jsp_startNode(p);
    JsNode *tmpl = jsp_startNode(p);
    JSP_V(p, next)(p, false);  // `
    JsNodeVec quasis = JSP_NVEC_INIT, types = JSP_NVEC_INIT;
    JsNode *cur = JSP_V(p, parseTemplateElement)(p, false);
    jsp_nvec_push(p, &quasis, cur);
    while (!jn_has(cur, JS_FLAG_TAIL)) {
        if (p->type == &jt_eof) jsp_raise(p, p->pos, SV_LIT("Unterminated template literal"));
        jsp_expect(p, &jt_dollarBraceL);
        jsp_nvec_push(p, &types, tsp_tsParseTypeInContext(p, false));
        jsp_expect(p, &jt_braceR);
        cur = JSP_V(p, parseTemplateElement)(p, false);
        jsp_nvec_push(p, &quasis, cur);
    }
    JSP_V(p, next)(p, false);
    if (types.len == 0) {
        jn_quasis(tmpl) = jsp_list(p, &quasis);
        jn_expressions(tmpl).items = NULL;
        jn_expressions(tmpl).count = 0;
        jsp_finishNode(p, tmpl, JSN_TemplateLiteral);
        jn_literal(outer) = tmpl;
        return jsp_finishNode(p, outer, JSN_TSLiteralType);
    }
    jn_quasis(tmpl) = jsp_list(p, &quasis);
    jn_template_types(tmpl) = jsp_list(p, &types);
    return jsp_finishNode(p, tmpl, JSN_TSTemplateLiteralType);
}

static bool la_nextIsLt(JsParser *p, void *ctx) {
    (void)ctx;
    JSP_V(p, next)(p, false);
    return tsp_isLt(p);
}

JsNode *tsp_tsParseEntityName(JsParser *p, bool allowReservedWords, bool thisExpression) {
    int s = p->start;
    JsPos sl = p->startLoc;
    JsNode *entity = NULL;
    if (thisExpression && p->type == &jt__this) {
        // `typeof this.x`: typescript-estree's ThisExpression
        entity = jsp_startNode(p);
        JSP_V(p, next)(p, false);
        entity = jsp_finishNode(p, entity, JSN_ThisExpression);
    } else if (allowReservedWords ? tsp_isIdentOrKeywordToken(p) : tsp_isIdentToken(p))
        entity = JSP_V(p, parseIdent)(p, true);
    else
        jsp_unexpected(p, -1);
    while (p->type == &jt_dot) {
        // `A.<` (JSDoc `Array.<T>`) ends the name
        bool ltNext = tsp_lookAhead(p, la_nextIsLt, NULL);
        if (ltNext) {
            JSP_V(p, next)(p, false);
            break;
        }
        JSP_V(p, next)(p, false);
        JsNode *q = jsp_startNodeAt(p, s, sl);
        jn_left(q) = entity;
        if (p->type == &jt_privateId)
            jn_right(q) = JSP_V(p, parsePrivateIdent)(p);
        else if (tsp_isIdentOrKeywordToken(p))
            jn_right(q) = JSP_V(p, parseIdent)(p, true);
        else
            jsp_unexpected(p, -1);
        entity = jsp_finishNode(p, q, JSN_TSQualifiedName);
    }
    return entity;
}

JsNode *tsp_tsParseTypeReference(JsParser *p) {
    JsNode *node = jsp_startNode(p);
    jn_typeName(node) = tsp_tsParseEntityName(p, true, false);
    if (!tsp_hasPrecedingLineBreak(p) && tsp_isLt(p)) jn_typeArguments(node) = tsp_tsParseTypeArguments(p);
    return jsp_finishNode(p, node, JSN_TSTypeReference);
}

static JsNode *try_typeArguments(JsParser *p, void *ctx) {
    (void)ctx;
    return tsp_tsParseTypeArguments(p);
}

JsNode *tsp_tsParseTypeQuery(JsParser *p) {
    JsNode *node = jsp_startNode(p);
    JSP_V(p, next)(p, false);  // typeof
    jn_exprName(node) = tsp_tsParseEntityName(p, true, true);
    if (!tsp_hasPrecedingLineBreak(p) && tsp_isLt(p)) {
        JsNode *args = tsp_tryParse(p, try_typeArguments, NULL);
        jn_typeArguments(node) = args;
    }
    return jsp_finishNode(p, node, JSN_TSTypeQuery);
}

static bool la_importOptionsKey(JsParser *p, void *ctx) {
    int *keyAt = (int *)ctx;
    JSP_V(p, next)(p, false);
    if (!tsp_isWord(p, "with") && !tsp_isWord(p, "assert") && p->type != &jt__with) *keyAt = p->start;
    return true;
}

JsNode *tsp_tsParseImportType(JsParser *p, int s, JsPos sl, bool isTypeOf) {
    JsNode *node = jsp_startNodeAt(p, isTypeOf ? p->start : s, isTypeOf ? p->startLoc : sl);
    jsp_expect(p, &jt__import);
    jsp_expect(p, &jt_parenL);
    // tsc parses a type here; ESTree's `source` is the string literal.
    JsNode *arg = tsp_tsParseTypeInContext(p, false);
    jn_source(node) = arg->type == JSN_TSLiteralType ? jn_literal(arg) : arg;
    if (jsp_eat(p, &jt_comma)) {
        // tsc: `, { with: { ... } }` (or `assert:`), nothing else
        if (p->type != &jt_braceL) jsp_unexpected(p, -1);
        int keyAt = -1;
        tsp_lookAhead(p, la_importOptionsKey, &keyAt);
        if (keyAt >= 0) jsp_raise(p, keyAt, SV_LIT("Unexpected token"));
        node->kid[2] = JSP_V(p, parseExprAtom)(p, NULL, JSP_FORINIT_NO, false);  // options: { with: { ... } }
    }
    jsp_expect(p, &jt_parenR);
    if (jsp_eat(p, &jt_dot)) jn_qualifier(node) = tsp_tsParseEntityName(p, true, false);
    if (!tsp_hasPrecedingLineBreak(p) && tsp_isLt(p)) jn_typeArguments(node) = tsp_tsParseTypeArguments(p);
    jsp_finishNode(p, node, JSN_TSImportType);
    if (!isTypeOf) return node;
    JsNode *q = jsp_startNodeAt(p, s, sl);
    jn_exprName(q) = node;
    return jsp_finishNode(p, q, JSN_TSTypeQuery);
}

JsNode *tsp_tsParseThisTypePredicate(JsParser *p, JsNode *thisType) {
    JSP_V(p, next)(p, false);  // is
    JsNode *node = jsp_startNodeAt(p, (int)thisType->ustart, thisType->loc_start);
    jn_parameterName(node) = thisType;
    JsNode *t = tsp_tsParseTypeInContext(p, false);
    JsNode *ann = jsp_startNodeAt(p, (int)t->ustart, t->loc_start);
    jn_typeAnnotation(ann) = t;
    jn_typeAnnotation(node) = tsp_finishAt(p, ann, JSN_TSTypeAnnotation, t);
    return jsp_finishNode(p, node, JSN_TSTypePredicate);
}

JsNode *tsp_tsParseAssertsTypePredicate(JsParser *p) {
    JsNode *node = jsp_startNode(p);
    JSP_V(p, next)(p, false);  // asserts
    jn_set_ts(node, JS_TS_ASSERTS, true);
    if (p->type == &jt__this)
        jn_parameterName(node) = tsp_tsParseKeywordType(p, JSN_TSThisType);
    else if (tsp_isIdentToken(p))
        jn_parameterName(node) = JSP_V(p, parseIdent)(p, true);
    else
        jsp_unexpected(p, -1);
    if (tsp_isWord(p, "is")) {
        JSP_V(p, next)(p, false);
        JsNode *t = tsp_tsParseTypeInContext(p, false);
        JsNode *ann = jsp_startNodeAt(p, (int)t->ustart, t->loc_start);
        jn_typeAnnotation(ann) = t;
        jn_typeAnnotation(node) = tsp_finishAt(p, ann, JSN_TSTypeAnnotation, t);
    }
    return jsp_finishNode(p, node, JSN_TSTypePredicate);
}

static bool la_startOfMappedType(JsParser *p, void *ctx) {
    (void)ctx;
    JSP_V(p, next)(p, false);
    if (p->type == &jt_plusMin) {
        JSP_V(p, next)(p, false);
        return tsp_isWord(p, "readonly");
    }
    if (tsp_isWord(p, "readonly")) JSP_V(p, next)(p, false);
    if (p->type != &jt_bracketL) return false;
    JSP_V(p, next)(p, false);
    if (!tsp_isIdentToken(p)) return false;
    JSP_V(p, next)(p, false);
    return p->type == &jt__in;
}

bool tsp_tsIsStartOfMappedType(JsParser *p) { return tsp_lookAhead(p, la_startOfMappedType, NULL); }

JsNode *tsp_tsParseTypeLiteralOrMapped(JsParser *p) {
    if (tsp_tsIsStartOfMappedType(p)) return tsp_tsParseMappedType(p);
    JsNode *node = jsp_startNode(p);
    JsNodeVec members = tsp_tsParseObjectTypeMembers(p);
    jn_members(node) = jsp_list(p, &members);
    return jsp_finishNode(p, node, JSN_TSTypeLiteral);
}

JsNodeVec tsp_tsParseObjectTypeMembers(JsParser *p) {
    JsNodeVec members = JSP_NVEC_INIT;
    jsp_expect(p, &jt_braceL);
    while (p->type != &jt_braceR) {
        if (p->type == &jt_eof) jsp_unexpected(p, -1);
        jsp_nvec_push(p, &members, tsp_tsParseTypeMember(p));
    }
    JSP_V(p, next)(p, false);
    return members;
}

JsNode *tsp_tsParseMappedType(JsParser *p) {
    JsNode *node = jsp_startNode(p);
    jsp_expect(p, &jt_braceL);
    if (tsp_isWord(p, "readonly")) {
        jn_set_ts(node, JS_TS_READONLY, true);
        JSP_V(p, next)(p, false);
    } else if (p->type == &jt_plusMin) {
        jn_set_ts(node, JS_TS_READONLY, true);
        jn_set_ts(node, jsp_value_is(p, "+") ? JS_TS_READONLY_PLUS : JS_TS_READONLY_MINUS, true);
        JSP_V(p, next)(p, false);
        if (!tsp_isWord(p, "readonly")) jsp_unexpected(p, -1);
        JSP_V(p, next)(p, false);
    }
    jsp_expect(p, &jt_bracketL);
    if (!tsp_isIdentOrKeywordToken(p)) jsp_unexpected(p, -1);
    jn_key(node) = JSP_V(p, parseIdent)(p, true);
    jsp_expect(p, &jt__in);
    jn_constraint(node) = tsp_tsParseTypeInContext(p, false);
    if (tsp_isWord(p, "as")) {
        JSP_V(p, next)(p, false);
        jn_nameType(node) = tsp_tsParseTypeInContext(p, false);
    } else {
        jn_nameType(node) = NULL;
    }
    jsp_expect(p, &jt_bracketR);
    if (p->type == &jt_question) {
        jn_set_ts(node, JS_TS_OPTIONAL, true);
        JSP_V(p, next)(p, false);
    } else if (p->type == &jt_plusMin) {
        jn_set_ts(node, JS_TS_OPTIONAL, true);
        jn_set_ts(node, jsp_value_is(p, "+") ? JS_TS_MAPPED_PLUS : JS_TS_MAPPED_MINUS, true);
        JSP_V(p, next)(p, false);
        jsp_expect(p, &jt_question);
    }
    if (jsp_eat(p, &jt_colon)) jn_typeAnnotation(node) = tsp_tsParseTypeInContext(p, false);
    jsp_semicolon(p);
    // tsc parses (and the checker rejects) members after the mapping
    while (p->type != &jt_braceR) {
        if (p->type == &jt_eof) jsp_unexpected(p, -1);
        tsp_tsParseTypeMember(p);
    }
    JSP_V(p, next)(p, false);
    return jsp_finishNode(p, node, JSN_TSMappedType);
}

static bool la_tupleElementName(JsParser *p, void *ctx) {
    (void)ctx;
    if (p->type == &jt_ellipsis) JSP_V(p, next)(p, false);
    if (!tsp_isIdentOrKeywordToken(p)) return false;
    JSP_V(p, next)(p, false);
    if (p->type == &jt_colon) return true;
    if (p->type != &jt_question) return false;
    JSP_V(p, next)(p, false);
    return p->type == &jt_colon;
}

bool tsp_tsIsTupleElementName(JsParser *p) { return tsp_lookAhead(p, la_tupleElementName, NULL); }

JsNode *tsp_tsParseTupleElement(JsParser *p) {
    int s = p->start;
    JsPos sl = p->startLoc;
    if (tsp_tsIsTupleElementName(p)) {
        bool rest = jsp_eat(p, &jt_ellipsis);
        JsNode *member = jsp_startNode(p);
        jn_label(member) = JSP_V(p, parseIdent)(p, true);
        if (jsp_eat(p, &jt_question)) jn_set_ts(member, JS_TS_OPTIONAL, true);
        jsp_expect(p, &jt_colon);
        // parseTupleElementType
        int es = p->start;
        JsPos el = p->startLoc;
        JsNode *et;
        if (jsp_eat(p, &jt_ellipsis)) {
            JsNode *r = jsp_startNodeAt(p, es, el);
            jn_typeAnnotation(r) = tsp_tsParseTypeInContext(p, false);
            et = jsp_finishNode(p, r, JSN_TSRestType);
        } else {
            et = tsp_tsOptionalTupleType(p, tsp_tsParseTypeInContext(p, false));
        }
        jn_elementType(member) = et;
        jsp_finishNode(p, member, JSN_TSNamedTupleMember);
        if (!rest) return member;
        JsNode *r = jsp_startNodeAt(p, s, sl);
        jn_typeAnnotation(r) = member;
        return jsp_finishNode(p, r, JSN_TSRestType);
    }
    if (jsp_eat(p, &jt_ellipsis)) {
        JsNode *r = jsp_startNodeAt(p, s, sl);
        jn_typeAnnotation(r) = tsp_tsParseTypeInContext(p, false);
        return jsp_finishNode(p, r, JSN_TSRestType);
    }
    return tsp_tsOptionalTupleType(p, tsp_tsParseTypeInContext(p, false));
}

// parseTupleElementType: a tuple element `T?` (a postfix JSDoc nullable
// type at the top) is an optional element.
JsNode *tsp_tsOptionalTupleType(JsParser *p, JsNode *t) {
    if (t->type != JSN_TSJSDocNullableType || !jn_has_ts(t, JS_TS_POSTFIX)) return t;
    JsNode *inner = jn_typeAnnotation(jn_typeAnnotation(t));
    JsNode *opt = jsp_startNodeAt(p, (int)t->ustart, t->loc_start);
    jn_typeAnnotation(opt) = inner;
    return jsp_finishNodeAt(p, opt, JSN_TSOptionalType, (int)t->uend, t->loc_end);
}

// A JSDoc wrapper type around `inner`, from s to the last token; its
// typeAnnotation is a TSTypeAnnotation (typescript-estree's shape) spanning
// the wrapper (prefix) or the inner type (postfix).
JsNode *tsp_tsJsDocWrap(JsParser *p, JsNodeType t, JsNode *inner, int s, JsPos sl, bool postfix) {
    JsNode *node = jsp_startNodeAt(p, s, sl);
    JsNode *ann = postfix ? jsp_startNodeAt(p, (int)inner->ustart, inner->loc_start) : jsp_startNodeAt(p, s, sl);
    jn_typeAnnotation(ann) = inner;
    jn_typeAnnotation(node) = jsp_finishNodeAt(p, ann, JSN_TSTypeAnnotation, (int)inner->uend, inner->loc_end);
    if (postfix && t != JSN_TSJSDocOptionalType) jn_set_ts(node, JS_TS_POSTFIX, true);
    return jsp_finishNode(p, node, t);
}

JsNode *tsp_tsParseTupleType(JsParser *p) {
    JsNode *node = jsp_startNode(p);
    jsp_expect(p, &jt_bracketL);
    JsNodeVec elems = JSP_NVEC_INIT;
    bool first = true;
    while (!jsp_eat(p, &jt_bracketR)) {
        if (!first) {
            jsp_expect(p, &jt_comma);
            if (jsp_eat(p, &jt_bracketR)) break;
        }
        first = false;
        jsp_nvec_push(p, &elems, tsp_tsParseTupleElement(p));
    }
    jn_elementTypes(node) = jsp_list(p, &elems);
    return jsp_finishNode(p, node, JSN_TSTupleType);
}

JsNode *tsp_tsParseParenthesizedType(JsParser *p) {
    jsp_expect(p, &jt_parenL);
    JsNode *t = tsp_tsParseTypeInContext(p, false);
    jsp_expect(p, &jt_parenR);
    return t;
}

bool tsp_tsSkipParameterStart(JsParser *p) {
    if (tsp_isModifierToken(p)) {
        TspMods m;
        tsp_mods_init(&m);
        tsp_tsParseModifiers(p, &m, false, false, false);
    }
    if (tsp_isIdentToken(p) || p->type == &jt__this) {
        JSP_V(p, next)(p, false);
        return true;
    }
    if (p->type == &jt_bracketL || p->type == &jt_braceL) {
        size_t before = p->out->errors.len;
        JSP_V(p, parseBindingAtom)(p);
        return p->out->errors.len == before;
    }
    return false;
}

static bool la_unambiguousFunctionType(JsParser *p, void *ctx) {
    (void)ctx;
    JSP_V(p, next)(p, false);
    if (p->type == &jt_parenR || p->type == &jt_ellipsis) return true;
    if (tsp_tsSkipParameterStart(p)) {
        if (p->type == &jt_colon || p->type == &jt_comma || p->type == &jt_question || p->type == &jt_eq) return true;
        if (p->type == &jt_parenR) {
            JSP_V(p, next)(p, false);
            if (p->type == &jt_arrow) return true;
        }
    }
    return false;
}

bool tsp_tsIsUnambiguouslyStartOfFunctionType(JsParser *p) {
    return tsp_lookAhead(p, la_unambiguousFunctionType, NULL);
}

static bool la_nextIsNew(JsParser *p, void *ctx) {
    (void)ctx;
    JSP_V(p, next)(p, false);
    return p->type == &jt__new;
}

bool tsp_tsIsStartOfFunctionTypeOrConstructorType(JsParser *p) {
    if (tsp_isLt(p)) return true;
    if (p->type == &jt_parenL && tsp_tsIsUnambiguouslyStartOfFunctionType(p)) return true;
    if (p->type == &jt__new) return true;
    if (tsp_isWord(p, "abstract")) return tsp_lookAhead(p, la_nextIsNew, NULL);
    return false;
}

JsNode *tsp_tsParseFunctionOrConstructorType(JsParser *p) {
    JsNode *node = jsp_startNode(p);
    bool isCtor = false;
    if (tsp_isWord(p, "abstract")) {
        jn_set_ts(node, JS_TS_ABSTRACT, true);
        JSP_V(p, next)(p, false);
    }
    if (jsp_eat(p, &jt__new)) isCtor = true;
    bool savedType = p->inType;
    jn_typeParameters(node) = tsp_tsTryParseTypeParameters(p);
    JsNodeVec params = tsp_tsParseParams(p);
    jn_params(node) = jsp_list(p, &params);
    p->inType = savedType;
    jn_returnType(node) = tsp_tsParseReturnType(p, true, false);
    return jsp_finishNode(p, node, isCtor ? JSN_TSConstructorType : JSN_TSFunctionType);
}

static bool la_parenStartsType(JsParser *p, void *ctx) {
    (void)ctx;
    JSP_V(p, next)(p, false);
    if (p->type == &jt_parenR) return true;
    // isStartOfParameter(false)
    if (p->type == &jt_ellipsis || tsp_isIdentToken(p) || p->type == &jt_bracketL || p->type == &jt_braceL ||
        p->type == &jt_privateId || tsp_isModifierToken(p) || p->type == &jt_at || p->type == &jt__this)
        return true;
    return tsp_tsIsStartOfType(p, false);
}

bool tsp_tsIsStartOfType(JsParser *p, bool inStartOfParameter) {
    if (p->type == &jt_name) {
        if (p->containsEsc) return tsp_isIdentToken(p);
        static const char *const kStart[] = {"any",      "unknown", "string", "number",    "bigint", "boolean",
                                             "readonly", "symbol",  "unique", "undefined", "never",  "object",
                                             "infer",    "asserts"};
        for (size_t i = 0; i < sizeof kStart / sizeof kStart[0]; ++i)
            if (jsp_value_is(p, kStart[i])) return true;
        return tsp_isIdentToken(p);
    }
    if (p->type == &jt__void || p->type == &jt__null || p->type == &jt__this || p->type == &jt__typeof ||
        p->type == &jt_braceL || p->type == &jt_bracketL || tsp_isLt(p) || p->type == &jt_bitwiseOR ||
        p->type == &jt_bitwiseAND || p->type == &jt__new || p->type == &jt_string || p->type == &jt_num ||
        p->type == &jt__true || p->type == &jt__false || p->type == &jt_star || p->type == &jt_question ||
        (p->type == &jt_prefix && jsp_value_is(p, "!")) || p->type == &jt_ellipsis || p->type == &jt__import ||
        p->type == &jt_backQuote)
        return true;
    if (p->type == &jt__function) return !inStartOfParameter;
    if (p->type == &jt_plusMin && jsp_value_is(p, "-")) {
        if (inStartOfParameter) return false;
        return tsp_peek(p).type == &jt_num;
    }
    if (p->type == &jt_parenL) {
        if (inStartOfParameter) return false;
        return tsp_lookAhead(p, la_parenStartsType, NULL);
    }
    return false;
}

// ---------------------------------------------------------------- type members

void tsp_tsParseTypeMemberSemicolon(JsParser *p) {
    if (jsp_eat(p, &jt_comma)) return;
    jsp_semicolon(p);
}

JsNode *tsp_tsParsePropertyNameNode(JsParser *p, JsNode *holder) {
    if (p->type == &jt_privateId) {
        jn_set(holder, JS_FLAG_COMPUTED, false);
        JsNode *k = jsp_startNode(p);
        k->str = jsp_str(p, str_view(&p->value));
        JSP_V(p, next)(p, false);
        return jn_key(holder) = jsp_finishNode(p, k, JSN_PrivateIdentifier);
    }
    if (p->type == &jt_bracketL) {
        JSP_V(p, next)(p, false);
        jn_set(holder, JS_FLAG_COMPUTED, true);
        jn_key(holder) = JSP_V(p, parseExpression)(p, JSP_FORINIT_NO, NULL);
        jsp_expect(p, &jt_bracketR);
        return jn_key(holder);
    }
    jn_set(holder, JS_FLAG_COMPUTED, false);
    if (p->type == &jt_num || p->type == &jt_string) return jn_key(holder) = JSP_V(p, parseLiteral)(p);
    if (!tsp_isIdentOrKeywordToken(p)) jsp_unexpected(p, -1);
    return jn_key(holder) = JSP_V(p, parseIdent)(p, true);
}

JsNodeVec tsp_tsParseParams(JsParser *p) {
    jsp_expect(p, &jt_parenL);
    return JSP_V(p, parseBindingList)(p, &jt_parenR, false, true, true);
}

static bool la_unambiguousIndexSignature(JsParser *p, void *ctx) {
    (void)ctx;
    JSP_V(p, next)(p, false);  // [
    if (p->type == &jt_ellipsis || p->type == &jt_bracketR) return true;
    if (tsp_isModifierToken(p)) {
        JSP_V(p, next)(p, false);
        if (tsp_isIdentToken(p)) return true;
    } else if (!tsp_isIdentToken(p)) {
        return false;
    } else {
        JSP_V(p, next)(p, false);
    }
    if (p->type == &jt_colon || p->type == &jt_comma) return true;
    if (p->type != &jt_question) return false;
    JSP_V(p, next)(p, false);
    return p->type == &jt_colon || p->type == &jt_comma || p->type == &jt_bracketR;
}

bool tsp_tsIsUnambiguouslyIndexSignature(JsParser *p) { return tsp_lookAhead(p, la_unambiguousIndexSignature, NULL); }

bool tsp_tsIsIndexSignature(JsParser *p) { return p->type == &jt_bracketL && tsp_tsIsUnambiguouslyIndexSignature(p); }

JsNode *tsp_tsParseIndexSignature(JsParser *p, JsNode *node) {
    jsp_expect(p, &jt_bracketL);
    JsNodeVec params = JSP_V(p, parseBindingList)(p, &jt_bracketR, false, true, true);
    jn_parameters(node) = jsp_list(p, &params);
    jn_typeAnnotation(node) = tsp_tsTryParseTypeAnnotation(p);
    return node;
}

JsNode *tsp_tsParseSignatureMember(JsParser *p, JsNodeType kind, JsNode *node) {
    if (kind == JSN_TSConstructSignatureDeclaration) jsp_expect(p, &jt__new);
    jn_typeParameters(node) = tsp_tsTryParseTypeParameters(p);
    JsNodeVec params = tsp_tsParseParams(p);
    jn_params(node) = jsp_list(p, &params);
    jn_returnType(node) = tsp_tsParseReturnType(p, false, true);
    tsp_tsParseTypeMemberSemicolon(p);
    return jsp_finishNode(p, node, kind);
}

JsNode *tsp_tsParsePropertyOrMethodSignature(JsParser *p, JsNode *node) {
    tsp_tsParsePropertyNameNode(p, node);
    if (jsp_eat(p, &jt_question)) jn_set_ts(node, JS_TS_OPTIONAL, true);
    if (p->type == &jt_parenL || tsp_isLt(p)) {
        node->kind = SV_LIT("method");
        jn_typeParameters(node) = tsp_tsTryParseTypeParameters(p);
        JsNodeVec params = tsp_tsParseParams(p);
        jn_params(node) = jsp_list(p, &params);
        jn_returnType(node) = tsp_tsParseReturnType(p, false, true);
        tsp_tsParseTypeMemberSemicolon(p);
        return jsp_finishNode(p, node, JSN_TSMethodSignature);
    }
    jn_typeAnnotation(node) = tsp_tsTryParseTypeAnnotation(p);
    if (p->type == &jt_eq) {
        // tsc parses an initializer for the checker to reject
        JSP_V(p, next)(p, false);
        JSP_V(p, parseMaybeAssign)(p, JSP_FORINIT_NO, NULL, false);
    }
    tsp_tsParseTypeMemberSemicolon(p);
    return jsp_finishNode(p, node, JSN_TSPropertySignature);
}

static bool la_nextIsSignatureStart(JsParser *p, void *ctx) {
    (void)ctx;
    JSP_V(p, next)(p, false);
    return p->type == &jt_parenL || tsp_isLt(p);
}

static JsNode *tsParseTypeMember_body(JsParser *p) {
    JsNode *node = jsp_startNode(p);
    if (p->type == &jt_parenL || tsp_isLt(p)) return tsp_tsParseSignatureMember(p, JSN_TSCallSignatureDeclaration, node);
    if (p->type == &jt__new) {
        bool sig = tsp_lookAhead(p, la_nextIsSignatureStart, NULL);
        if (sig) return tsp_tsParseSignatureMember(p, JSN_TSConstructSignatureDeclaration, node);
    }
    TspMods m;
    tsp_mods_init(&m);
    tsp_tsParseModifiers(p, &m, false, false, false);
    if (m.readonly_) jn_set_ts(node, JS_TS_READONLY, true);
    if (m.static_) jn_set(node, JS_FLAG_STATIC, true);
    if (m.access.len != 0) node->accessibility = m.access;
    static const char *const kAccessors[] = {"get", "set"};
    for (size_t ai = 0; ai < 2; ++ai) {
        const char *acc = kAccessors[ai];
        if (tsp_isWord(p, acc)) {
            TspSave s;
            tsp_tsSave(p, &s);
            OkCtx c;
            c.ok = false;
            if (!jsp_try(p, JSP_EXC_SYNTAX, run_nextTokenCanFollowModifier, &c, NULL, NULL)) c.ok = false;
            tsp_tsRestore(p, &s);
            tsp_tsRelease(p, &s);
            if (c.ok) {
                JSP_V(p, next)(p, false);
                node->kind = sv_from_cstr(acc);
                tsp_tsParsePropertyNameNode(p, node);
                jn_typeParameters(node) = tsp_tsTryParseTypeParameters(p);
                JsNodeVec params = tsp_tsParseParams(p);
                jn_params(node) = jsp_list(p, &params);
                jn_returnType(node) = tsp_tsParseReturnType(p, false, true);
                // parseFunctionBlockOrSemicolon
                if (p->type == &jt_braceL) {
                    JsNode *body = JSP_V(p, parseBlock)(p, true, NULL, false);
                    (void)body;
                } else {
                    tsp_tsParseTypeMemberSemicolon(p);
                }
                return jsp_finishNode(p, node, JSN_TSMethodSignature);
            }
        }
    }
    if (tsp_tsIsIndexSignature(p)) {
        tsp_tsParseIndexSignature(p, node);
        tsp_tsParseTypeMemberSemicolon(p);
        return jsp_finishNode(p, node, JSN_TSIndexSignature);
    }
    return tsp_tsParsePropertyOrMethodSignature(p, node);
}

JsNode *tsp_tsParseTypeMember(JsParser *p) {
    JspDepthGuard guard;
    jsp_depth_enter(p, &guard);
    JsNode *r = tsParseTypeMember_body(p);
    jsp_depth_leave(p, &guard);
    return r;
}

// ---------------------------------------------------------------- type parameters / arguments

JsNode *tsp_tsParseTypeArguments(JsParser *p) {
    JsNode *node = jsp_startNode(p);
    if (!tsp_eatLt(p)) jsp_unexpected(p, -1);
    JsNodeVec params = JSP_NVEC_INIT;
    bool savedType = p->inType;
    p->inType = true;
    bool first = true;
    while (!tsp_isGtStart(p)) {
        if (!first) {
            jsp_expect(p, &jt_comma);
            if (tsp_isGtStart(p)) break;
        }
        first = false;
        jsp_nvec_push(p, &params, tsp_tsParseTypeInContext(p, false));
    }
    p->inType = savedType;
    tsp_expectGt(p);
    jn_params(node) = jsp_list(p, &params);
    return jsp_finishNode(p, node, JSN_TSTypeParameterInstantiation);
}

JsNode *tsp_tsTryParseTypeArguments(JsParser *p) { return tsp_isLt(p) ? tsp_tsParseTypeArguments(p) : NULL; }

static bool la_constModifier(JsParser *p, void *ctx) {
    (void)ctx;
    JSP_V(p, next)(p, false);
    return !tsp_hasPrecedingLineBreak(p) && tsp_canFollowModifier(p);
}

JsNode *tsp_tsParseTypeParameter(JsParser *p, bool permitModifiers) {
    JsNode *node = jsp_startNode(p);
    if (permitModifiers) {
        for (;;) {
            if (p->type == &jt__const) {
                bool ok = tsp_lookAhead(p, la_constModifier, NULL);
                if (!ok) break;
                JSP_V(p, next)(p, false);
                jn_set_ts(node, JS_TS_CONST, true);
            } else if (p->type == &jt__in || tsp_isWord(p, "out")) {
                bool isIn = p->type == &jt__in;
                if (!tsp_parseAnyContextualModifier(p)) break;
                jn_set_ts(node, isIn ? JS_TS_IN : JS_TS_OUT, true);
            } else if (tsp_isModifierToken(p)) {
                if (!tsp_parseAnyContextualModifier(p)) break;
            } else {
                break;
            }
        }
    }
    if (!tsp_isIdentToken(p)) jsp_unexpected(p, -1);
    jn_name(node) = JSP_V(p, parseIdent)(p, true);
    if (jsp_eat(p, &jt__extends)) {
        if (tsp_tsIsStartOfType(p, false) || !tsp_tsIsStartOfExpression(p))
            jn_constraint(node) = tsp_tsParseTypeInContext(p, false);
        else
            jn_constraint(node) = JSP_V(p, parseMaybeUnary)(p, NULL, false, false, JSP_FORINIT_NO);
    }
    if (jsp_eat(p, &jt_eq)) jn_defaultType(node) = tsp_tsParseTypeInContext(p, false);
    return jsp_finishNode(p, node, JSN_TSTypeParameter);
}

JsNode *tsp_tsTryParseTypeParameters(JsParser *p) {
    if (!tsp_isLt(p)) return NULL;
    JsNode *node = jsp_startNode(p);
    tsp_eatLt(p);
    JsNodeVec params = JSP_NVEC_INIT;
    bool savedType = p->inType;
    p->inType = true;
    bool first = true;
    while (!tsp_isGtStart(p)) {
        if (!first) {
            jsp_expect(p, &jt_comma);
            if (tsp_isGtStart(p)) break;
        }
        first = false;
        jsp_nvec_push(p, &params, tsp_tsParseTypeParameter(p, true));
    }
    p->inType = savedType;
    tsp_expectGt(p);
    jn_params(node) = jsp_list(p, &params);
    return jsp_finishNode(p, node, JSN_TSTypeParameterDeclaration);
}
