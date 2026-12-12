// The js_parse.h public API: source decoding, js_parse/js_parse_auto, the
// acorn-shaped JSON writer, child iteration, and the three method tables
// (base acorn, acorn-jsx, TypeScript). The parser itself is
// js_parse_tokenize.c, js_parse_statement.c, js_parse_expression.c,
// js_parse_regexp.c and js_parse_jsx.c (TypeScript: js_parse_ts*.c).

#include "js_parse.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/sort.h"
#include "js_parse_parser.h"
#include "js_parse_ts.h"

// ---------------------------------------------------------------- basics

const char *js_node_type_name(int t) {
    switch (t) {
#define JSPARSE_NAME_ITEM(n) \
    case JSN_##n:            \
        return #n;
        JSPARSE_NODE_TYPES(JSPARSE_NAME_ITEM)
        JSPARSE_TS_NODE_TYPES(JSPARSE_NAME_ITEM)
#undef JSPARSE_NAME_ITEM
    default:
        break;
    }
    return "None";
}

void js_error_full(Str *out, const JsError *e) {
    str_append(out, str_view(&e->message));
    str_appendf(out, " (%u:%u)", (unsigned)e->loc.line, (unsigned)e->loc.column);
}

void js_parse_options_init(JsParseOptions *o) {
    o->ecma_version = 100000000;
    o->source_type = JS_SOURCE_SCRIPT;
    o->jsx = false;
    o->allow_hash_bang = -1;
    o->allow_return_outside_function = false;
    o->allow_import_export_everywhere = false;
    o->allow_await_outside_function = -1;
    o->allow_super_outside_method = false;
    o->check_private_fields = true;
    o->preserve_parens = false;
    o->tokens = false;
    o->recover = true;
    o->max_depth = 1500;
    o->typescript = false;
    o->dts = false;
    o->mts = false;
}

void js_parse_result_init(JsParseResult *r) {
    memset(r, 0, sizeof *r);
    arena_init(&r->arena);
    r->source_type = JS_SOURCE_SCRIPT;
}

void js_parse_result_free(JsParseResult *r) {
    for (size_t i = 0; i < r->errors.len; i++) str_free(&r->errors.items[i].message);
    array_free(&r->errors);
    array_free(&r->comments);
    array_free(&r->tokens);
    array_free(&r->u16_to_byte);
    arena_free(&r->arena);
    js_parse_result_init(r);
}

uint32_t js_parse_byte_offset(const JsParseResult *r, uint32_t u16) {
    if (r->u16_to_byte.len == 0) return u16;
    if (u16 >= r->u16_to_byte.len) return r->u16_to_byte.items[r->u16_to_byte.len - 1];
    return r->u16_to_byte.items[u16];
}

uint32_t js_parse_u16_offset(const JsParseResult *r, uint32_t byte) {
    if (r->u16_to_byte.len == 0) return byte;
    // std::upper_bound: the first element greater than `byte`
    size_t lo = 0, hi = r->u16_to_byte.len;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (r->u16_to_byte.items[mid] > byte)
            hi = mid;
        else
            lo = mid + 1;
    }
    if (lo == 0) return 0;
    return (uint32_t)(lo - 1);
}

static int cmp_ustart(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const JsNode *x = *(const JsNode *const *)a;
    const JsNode *y = *(const JsNode *const *)b;
    return x->ustart < y->ustart ? -1 : x->ustart > y->ustart ? 1 : 0;
}

void js_collect_children(const JsNode *n, JsNodePtrArray *out) {
    out->len = 0;
    if (!n) return;
    for (int i = 0; i < 4; i++)
        if (n->kid[i]) array_push(out, n->kid[i]);
    for (int l = 0; l < 2; l++)
        for (uint32_t i = 0; i < n->list[l].count; i++)
            if (n->list[l].items[i]) array_push(out, n->list[l].items[i]);
    for (int i = 0; i < 4; i++)
        if (n->ts[i]) array_push(out, n->ts[i]);
    for (int l = 0; l < 2; l++)
        for (uint32_t i = 0; i < n->tslist[l].count; i++)
            if (n->tslist[l].items[i]) array_push(out, n->tslist[l].items[i]);
    sort_stable(out->items, out->len, sizeof *out->items, cmp_ustart, NULL);
}

// ---------------------------------------------------------------- decoding

typedef struct DecodeOut {
    uint16_t *u16;
    size_t n;
    JsU32Array *map;
} DecodeOut;

static void decode_emit(DecodeOut *d, uint32_t cp, size_t at) {
    uint32_t off = (uint32_t)at;
    if (cp >= 0x10000) {
        cp -= 0x10000;
        d->u16[d->n++] = (uint16_t)(0xD800 + (cp >> 10));
        d->u16[d->n++] = (uint16_t)(0xDC00 + (cp & 0x3FF));
        array_push(d->map, off);
        array_push(d->map, off);
    } else {
        d->u16[d->n++] = (uint16_t)cp;
        array_push(d->map, off);
    }
}

// WHATWG UTF-8 decode (maximal subpart -> one U+FFFD), as node's
// readFileSync(f, 'utf8') does. Fills *u16 (malloc'd, at most s.len units)
// and the offset map.
static void decode_utf8(StrView s, uint16_t **u16, size_t *n16, JsU32Array *map) {
    DecodeOut d;
    d.u16 = (uint16_t *)xmalloc(xmul(s.len + 1, sizeof(uint16_t)));
    d.n = 0;
    d.map = map;
    map->len = 0;
    array_reserve(map, s.len + 1);
    size_t i = 0;
    const size_t n = s.len;
    while (i < n) {
        size_t at = i;
        uint8_t b = (uint8_t)s.ptr[i];
        if (b < 0x80) {
            decode_emit(&d, b, at);
            ++i;
            continue;
        }
        int needed;
        uint32_t cp;
        uint8_t lower = 0x80, upper = 0xBF;
        if (b >= 0xC2 && b <= 0xDF) {
            needed = 1;
            cp = b & 0x1Fu;
        } else if (b >= 0xE0 && b <= 0xEF) {
            if (b == 0xE0) lower = 0xA0;
            if (b == 0xED) upper = 0x9F;
            needed = 2;
            cp = b & 0xFu;
        } else if (b >= 0xF0 && b <= 0xF4) {
            if (b == 0xF0) lower = 0x90;
            if (b == 0xF4) upper = 0x8F;
            needed = 3;
            cp = b & 0x7u;
        } else {
            decode_emit(&d, 0xFFFD, at);
            ++i;
            continue;
        }
        ++i;
        bool bad = false;
        for (int k = 0; k < needed; ++k) {
            if (i >= n) {
                bad = true;
                break;
            }
            uint8_t c = (uint8_t)s.ptr[i];
            if (c < lower || c > upper) {
                bad = true;
                break;
            }
            lower = 0x80;
            upper = 0xBF;
            cp = (cp << 6) | (c & 0x3Fu);
            ++i;
        }
        decode_emit(&d, bad ? 0xFFFD : cp, at);
    }
    array_push(map, (uint32_t)n);
    *u16 = d.u16;
    *n16 = d.n;
}

// ---------------------------------------------------------------- parsing

// isFileProbablyExternalModule: an import or export at the top level.
static bool is_ts_module(const JsNode *program) {
    for (uint32_t i = 0; i < program->list[0].count; i++) {
        const JsNode *s = program->list[0].items[i];
        switch (s->type) {
        case JSN_ImportDeclaration:
        case JSN_ExportNamedDeclaration:
        case JSN_ExportDefaultDeclaration:
        case JSN_ExportAllDeclaration:
        case JSN_TSExportAssignment:
            return true;
        case JSN_TSImportEqualsDeclaration:
            if (jn_moduleReference(s) && jn_moduleReference(s)->type == JSN_TSExternalModuleReference) return true;
            break;
        default:
            break;
        }
    }
    return false;
}

static void check_pragmas(JsParser *p, void *ctx) {
    (void)ctx;
    tsp_tsCheckPragmas(p);
}

void js_parse(JsParseResult *r, StrView source, const JsParseOptions *options) {
    JsParseOptions defaults;
    if (!options) {
        js_parse_options_init(&defaults);
        options = &defaults;
    }
    js_parse_result_init(r);
    r->source_type = options->source_type;
    r->jsx = options->jsx;
    r->typescript = options->typescript;
    uint16_t *u16 = NULL;
    size_t n16 = 0;
    decode_utf8(source, &u16, &n16, &r->u16_to_byte);
    JsParser p;
    if (options->typescript) {
        tsp_init(&p, options, u16, (int)n16, r);
        p.topLevelAwait = options->mts;
        r->program = jsp_parseRecording(&p);
        if (!options->mts && p.sawTopLevelAwait && r->program && is_ts_module(r->program)) {
            // tsc's reparseTopLevelAwait: in a module, top-level `await` is
            // an await expression
            JsParseResult again;
            js_parse_result_init(&again);
            again.source_type = r->source_type;
            again.jsx = r->jsx;
            again.typescript = true;
            again.u16_to_byte = r->u16_to_byte;
            r->u16_to_byte.items = NULL;
            r->u16_to_byte.len = r->u16_to_byte.cap = 0;
            jsp_destroy(&p);
            js_parse_result_free(r);
            *r = again;
            tsp_init(&p, options, u16, (int)n16, r);
            p.topLevelAwait = true;
            r->program = jsp_parseRecording(&p);
        }
        JspErr caught;
        // Its errors are raiseRecoverable ones, which throw with recovery
        // off: recorded like any error that escapes the parse (HEAD let
        // the exception terminate the process).
        if (r->program && !r->has_error && !jsp_try(&p, JSP_EXC_SYNTAX, check_pragmas, NULL, &caught, NULL)) {
            jsp_recordError(&p, &caught);
            r->program = NULL;
        }
    } else if (options->jsx) {
        jsp_init(&p, &jsp_vt_jsx, options, u16, (int)n16, r);
    } else {
        jsp_init(&p, &jsp_vt_base, options, u16, (int)n16, r);
    }
    if (!options->typescript) r->program = jsp_parseRecording(&p);
    if (!r->program && options->recover) {
        // An error that escaped every recovery point: an empty Program.
        JsNode *prog = jsp_newNode(&p);
        prog->type = JSN_Program;
        prog->kind = options->source_type == JS_SOURCE_MODULE ? SV_LIT("module") : SV_LIT("script");
        prog->ustart = 0;
        prog->uend = (uint32_t)n16;
        prog->start = 0;
        prog->end = (uint32_t)source.len;
        r->program = prog;
    }
    jsp_destroy(&p);
    free(u16);
}

void js_parse_auto(JsParseResult *out, StrView source, const JsParseOptions *options) {
    JsParseOptions o;
    if (options)
        o = *options;
    else
        js_parse_options_init(&o);
    o.source_type = JS_SOURCE_MODULE;
    js_parse(out, source, &o);
    if (!out->has_error) return;
    o.source_type = JS_SOURCE_SCRIPT;
    JsParseResult s;
    js_parse(&s, source, &o);
    if (!s.has_error) {
        js_parse_result_free(out);
        *out = s;
        return;
    }
    js_parse_result_free(&s);
}

// ---------------------------------------------------------------- JSON

// The shortest decimal digits that read back as exactly `v` (> 0, finite),
// as std::to_chars(scientific) picks them: the shortest length, and at that
// length the candidate closest to `v`. The correctly rounded %.*e digits
// are the closest; when they do not round-trip, the only other candidate
// that can is their neighbour on the other side of `v`. Fills digits (no
// point) and the decimal exponent of the first digit.
static void shortest_digits(double v, char *digits, int *ndigits, int *exp10) {
    char buf[64];
    for (int prec = 0; prec <= 16; prec++) {
        snprintf(buf, sizeof buf, "%.*e", prec, v);
        const char *e = strchr(buf, 'e');
        int ex = atoi(e + 1);
        int nd = 0;
        for (const char *q = buf; q < e; q++)
            if (*q != '.') digits[nd++] = *q;
        digits[nd] = '\0';
        if (strtod(buf, NULL) == v) {
            *ndigits = nd;
            *exp10 = ex;
            return;
        }
        if (prec == 16) {
            *ndigits = nd;
            *exp10 = ex;
            return;
        }
        // The neighbours one unit in the last digit away.
        unsigned long long m = strtoull(digits, NULL, 10);
        unsigned long long scale = 1;
        for (int k = 0; k < nd - 1; k++) scale *= 10;
        for (int dir = -1; dir <= 1; dir += 2) {
            unsigned long long c = dir < 0 ? m - 1 : m + 1;
            int cex = ex;
            if (c == 0) continue;
            char cd[32];
            int cn;
            if (c >= scale * 10) {  // 9.99 + 1 unit = 10.0
                c /= 10;
                cex++;
            } else if (c < scale) {  // 1.00 - 1 unit = 0.999
                cex--;
            }
            cn = snprintf(cd, sizeof cd, "%llu", c);
            char cand[64];
            if (cn > 1)
                snprintf(cand, sizeof cand, "%c.%se%d", cd[0], cd + 1, cex);
            else
                snprintf(cand, sizeof cand, "%ce%d", cd[0], cex);
            if (strtod(cand, NULL) == v) {
                // drop trailing zeros (to_chars never writes them)
                while (cn > 1 && cd[cn - 1] == '0') cn--;
                memcpy(digits, cd, (size_t)cn);
                digits[cn] = '\0';
                *ndigits = cn;
                *exp10 = cex;
                return;
            }
        }
    }
}

void js_number_to_string(Str *out, double v) {
    if (isnan(v)) {
        str_append(out, SV_LIT("NaN"));
        return;
    }
    if (isinf(v)) {
        str_append(out, v > 0 ? SV_LIT("Infinity") : SV_LIT("-Infinity"));
        return;
    }
    if (v == 0) {
        str_append(out, SV_LIT("0"));
        return;
    }
    if (v < 0) {
        str_push(out, '-');
        v = -v;
    }
    char digits[40];
    int k, exp;
    shortest_digits(v, digits, &k, &exp);
    int n = exp + 1;
    if (k <= n && n <= 21) {
        str_append_n(out, digits, (size_t)k);
        for (int i = 0; i < n - k; i++) str_push(out, '0');
    } else if (0 < n && n <= 21) {
        str_append_n(out, digits, (size_t)n);
        str_push(out, '.');
        str_append_n(out, digits + n, (size_t)(k - n));
    } else if (-6 < n && n <= 0) {
        str_append(out, SV_LIT("0."));
        for (int i = 0; i < -n; i++) str_push(out, '0');
        str_append_n(out, digits, (size_t)k);
    } else {
        str_push(out, digits[0]);
        if (k > 1) {
            str_push(out, '.');
            str_append_n(out, digits + 1, (size_t)(k - 1));
        }
        str_push(out, 'e');
        str_push(out, n - 1 >= 0 ? '+' : '-');
        str_appendf(out, "%d", abs(n - 1));
    }
}

typedef struct JsonWriter {
    Str *out;
    bool first;
    bool pendingValue;
} JsonWriter;

static void jw_str(JsonWriter *w, StrView s) {
    Str *out = w->out;
    str_push(out, '"');
    size_t i = 0;
    while (i < s.len) {
        unsigned char c = (unsigned char)s.ptr[i];
        // a lone surrogate in WTF-8: ED A0..BF xx
        if (c == 0xED && i + 2 < s.len && ((unsigned char)s.ptr[i + 1] & 0xE0) == 0xA0) {
            unsigned cp = ((c & 0x0Fu) << 12) | (((unsigned char)s.ptr[i + 1] & 0x3Fu) << 6) |
                          ((unsigned char)s.ptr[i + 2] & 0x3Fu);
            str_appendf(out, "\\u%04x", cp);
            i += 3;
            continue;
        }
        switch (c) {
        case '"':
            str_append(out, SV_LIT("\\\""));
            break;
        case '\\':
            str_append(out, SV_LIT("\\\\"));
            break;
        case '\b':
            str_append(out, SV_LIT("\\b"));
            break;
        case '\f':
            str_append(out, SV_LIT("\\f"));
            break;
        case '\n':
            str_append(out, SV_LIT("\\n"));
            break;
        case '\r':
            str_append(out, SV_LIT("\\r"));
            break;
        case '\t':
            str_append(out, SV_LIT("\\t"));
            break;
        default:
            if (c < 0x20)
                str_appendf(out, "\\u%04x", (unsigned)c);
            else
                str_push(out, (char)c);
        }
        ++i;
    }
    str_push(out, '"');
}

static void jw_sep(JsonWriter *w) {
    if (w->pendingValue) {
        w->pendingValue = false;
        return;
    }
    if (!w->first) str_push(w->out, ',');
    w->first = false;
}

static void jw_key(JsonWriter *w, const char *k) {
    jw_sep(w);
    str_push(w->out, '"');
    str_append_cstr(w->out, k);
    str_append(w->out, SV_LIT("\":"));
    w->pendingValue = true;  // the value follows without a comma
}

static void jw_open(JsonWriter *w, char c) {
    jw_sep(w);
    str_push(w->out, c);
    w->first = true;
}

static void jw_close(JsonWriter *w, char c) {
    str_push(w->out, c);
    w->first = false;
}

static void jw_null(JsonWriter *w) {
    jw_sep(w);
    str_append(w->out, SV_LIT("null"));
}

static void jw_bool(JsonWriter *w, bool b) {
    jw_sep(w);
    str_append(w->out, b ? SV_LIT("true") : SV_LIT("false"));
}

static void jw_num(JsonWriter *w, double d) {
    jw_sep(w);
    if (isfinite(d))
        js_number_to_string(w->out, d);
    else
        str_append(w->out, SV_LIT("null"));
}

static void jw_uint(JsonWriter *w, uint32_t v) {
    jw_sep(w);
    str_appendf(w->out, "%u", (unsigned)v);
}

static void jw_string(JsonWriter *w, StrView s) {
    jw_sep(w);
    jw_str(w, s);
}

static void write_pos(JsonWriter *w, const JsPos *p) {
    jw_open(w, '{');
    jw_key(w, "line");
    jw_uint(w, p->line);
    jw_key(w, "column");
    jw_uint(w, p->column);
    jw_close(w, '}');
}

static void write_loc(JsonWriter *w, const JsPos *s, const JsPos *e) {
    jw_key(w, "loc");
    jw_open(w, '{');
    jw_key(w, "start");
    write_pos(w, s);
    jw_key(w, "end");
    write_pos(w, e);
    jw_close(w, '}');
}

static void write_node(JsonWriter *w, const JsNode *n);

static void write_kid(JsonWriter *w, const char *key, const JsNode *n) {
    jw_key(w, key);
    write_node(w, n);
}

static void write_list(JsonWriter *w, const char *key, const JsNodeList *l) {
    jw_key(w, key);
    jw_open(w, '[');
    for (uint32_t i = 0; i < l->count; i++) write_node(w, l->items[i]);
    jw_close(w, ']');
}

static void ts_flag(JsonWriter *w, const char *k, bool on) {
    jw_key(w, k);
    jw_bool(w, on);
}

static void w_str(JsonWriter *w, const char *k, StrView s) {
    jw_key(w, k);
    jw_string(w, s);
}

// The fields of a TypeScript node (typescript-estree's names).
static void write_ts_fields(JsonWriter *w, const JsNode *n) {
    switch (n->type) {
    case JSN_Decorator:
    case JSN_JSXSpreadChild:
    case JSN_TSNonNullExpression:
    case JSN_TSExternalModuleReference:
    case JSN_TSExportAssignment:
        write_kid(w, "expression", jn_expression(n));
        break;
    case JSN_AccessorProperty:
    case JSN_TSAbstractPropertyDefinition:
    case JSN_TSAbstractAccessorProperty:
    case JSN_TSAbstractMethodDefinition:
        ts_flag(w, "static", jn_has(n, JS_FLAG_STATIC));
        ts_flag(w, "computed", jn_has(n, JS_FLAG_COMPUTED));
        write_kid(w, "key", jn_key(n));
        if (n->type == JSN_TSAbstractMethodDefinition) w_str(w, "kind", n->kind);
        write_kid(w, "value", jn_value(n));
        break;
    case JSN_TSTypeParameterDeclaration:
    case JSN_TSTypeParameterInstantiation:
        write_list(w, "params", &jn_params(n));
        break;
    case JSN_TSTypeParameter:
        write_kid(w, "name", jn_name(n));
        write_kid(w, "constraint", jn_constraint(n));
        write_kid(w, "default", jn_defaultType(n));
        break;
    case JSN_TSTypeReference:
        write_kid(w, "typeName", jn_typeName(n));
        break;
    case JSN_TSQualifiedName:
        write_kid(w, "left", jn_left(n));
        write_kid(w, "right", jn_right(n));
        break;
    case JSN_TSArrayType:
        write_kid(w, "elementType", jn_elementType(n));
        break;
    case JSN_TSTupleType:
        write_list(w, "elementTypes", &jn_elementTypes(n));
        break;
    case JSN_TSNamedTupleMember:
        write_kid(w, "label", jn_label(n));
        write_kid(w, "elementType", jn_elementType(n));
        break;
    case JSN_TSUnionType:
    case JSN_TSIntersectionType:
        write_list(w, "types", &jn_types(n));
        break;
    case JSN_TSJSDocNullableType:
    case JSN_TSJSDocNonNullableType:
        ts_flag(w, "postfix", jn_has_ts(n, JS_TS_POSTFIX));
        break;
    case JSN_TSJSDocFunctionType:
    case JSN_TSFunctionType:
    case JSN_TSConstructorType:
    case JSN_TSCallSignatureDeclaration:
    case JSN_TSConstructSignatureDeclaration:
    case JSN_TSEmptyBodyFunctionExpression:
    case JSN_TSDeclareFunction:
        if (n->type == JSN_TSDeclareFunction || n->type == JSN_TSEmptyBodyFunctionExpression) {
            write_kid(w, "id", jn_id(n));
            ts_flag(w, "generator", jn_has(n, JS_FLAG_GENERATOR));
            ts_flag(w, "async", jn_has(n, JS_FLAG_ASYNC));
            write_kid(w, "body", jn_body(n));
        }
        write_list(w, "params", &jn_params(n));
        break;
    case JSN_TSTypeLiteral:
        write_list(w, "members", &jn_members(n));
        break;
    case JSN_TSPropertySignature:
    case JSN_TSMethodSignature:
        ts_flag(w, "computed", jn_has(n, JS_FLAG_COMPUTED));
        write_kid(w, "key", jn_key(n));
        if (n->type == JSN_TSMethodSignature) {
            w_str(w, "kind", n->kind);
            write_list(w, "params", &jn_params(n));
        }
        break;
    case JSN_TSIndexSignature:
        write_list(w, "parameters", &jn_parameters(n));
        break;
    case JSN_TSTypeOperator:
        w_str(w, "operator", n->op);
        break;
    case JSN_TSIndexedAccessType:
        write_kid(w, "objectType", jn_objectType(n));
        write_kid(w, "indexType", jn_indexType(n));
        break;
    case JSN_TSConditionalType:
        write_kid(w, "checkType", jn_checkType(n));
        write_kid(w, "extendsType", jn_extendsType(n));
        write_kid(w, "trueType", jn_trueType(n));
        write_kid(w, "falseType", jn_falseType(n));
        break;
    case JSN_TSInferType:
        write_kid(w, "typeParameter", jn_typeParameter(n));
        break;
    case JSN_TSMappedType:
        write_kid(w, "key", jn_key(n));
        write_kid(w, "constraint", jn_constraint(n));
        write_kid(w, "nameType", jn_nameType(n));
        break;
    case JSN_TSLiteralType:
        write_kid(w, "literal", jn_literal(n));
        break;
    case JSN_TSTemplateLiteralType:
        write_list(w, "quasis", &jn_quasis(n));
        write_list(w, "types", &jn_template_types(n));
        break;
    case JSN_TSTypeQuery:
        write_kid(w, "exprName", jn_exprName(n));
        break;
    case JSN_TSImportType:
        write_kid(w, "source", jn_source(n));
        write_kid(w, "qualifier", jn_qualifier(n));
        write_kid(w, "options", jn_options(n));
        break;
    case JSN_TSTypePredicate:
        write_kid(w, "parameterName", jn_parameterName(n));
        break;
    case JSN_TSInterfaceDeclaration:
        write_kid(w, "id", jn_id(n));
        write_list(w, "extends", &jn_extends_list(n));
        write_kid(w, "body", jn_body(n));
        break;
    case JSN_TSInterfaceBody:
    case JSN_TSModuleBlock:
        write_list(w, "body", &jn_body_list(n));
        break;
    case JSN_TSInterfaceHeritage:
    case JSN_TSClassImplements:
    case JSN_TSInstantiationExpression:
    case JSN_TSAsExpression:
    case JSN_TSSatisfiesExpression:
    case JSN_TSTypeAssertion:
        write_kid(w, "expression", jn_expression(n));
        break;
    case JSN_TSTypeAliasDeclaration:
        write_kid(w, "id", jn_id(n));
        break;
    case JSN_TSEnumDeclaration:
    case JSN_TSModuleDeclaration:
        write_kid(w, "id", jn_id(n));
        write_kid(w, "body", jn_body(n));
        if (n->type == JSN_TSModuleDeclaration) w_str(w, "kind", n->kind);
        break;
    case JSN_TSEnumBody:
        write_list(w, "members", &jn_members(n));
        break;
    case JSN_TSEnumMember:
        write_kid(w, "id", jn_id(n));
        ts_flag(w, "computed", jn_has(n, JS_FLAG_COMPUTED));
        write_kid(w, "initializer", jn_initializer(n));
        break;
    case JSN_TSParameterProperty:
        write_kid(w, "parameter", jn_parameter(n));
        break;
    case JSN_TSImportEqualsDeclaration:
        write_kid(w, "id", jn_id(n));
        write_kid(w, "moduleReference", jn_moduleReference(n));
        break;
    case JSN_TSNamespaceExportDeclaration:
        write_kid(w, "id", jn_id(n));
        break;
    default:
        break;
    }
}

// The TypeScript fields any node may carry; written only when present, so
// a JavaScript tree's JSON is acorn's.
static void write_ts_extras(JsonWriter *w, const JsNode *n) {
    static const char *const kSlots[] = {"typeAnnotation", "typeParameters", "returnType", "typeArguments"};
    for (int i = 0; i < 4; ++i)
        if (n->ts[i]) write_kid(w, kSlots[i], n->ts[i]);
    if (n->tslist[0].count) write_list(w, "decorators", &n->tslist[0]);
    if (n->tslist[1].count) write_list(w, "implements", &n->tslist[1]);
    if (n->accessibility.len != 0) {
        jw_key(w, "accessibility");
        jw_string(w, n->accessibility);
    }
    static const struct {
        uint32_t bit;
        const char *key;
    } kFlags[] = {{JS_TS_OPTIONAL, "optional"}, {JS_TS_DEFINITE, "definite"}, {JS_TS_DECLARE, "declare"},
                  {JS_TS_ABSTRACT, "abstract"}, {JS_TS_READONLY, "readonly"}, {JS_TS_OVERRIDE, "override"},
                  {JS_TS_CONST, "const"},       {JS_TS_IN, "in"},             {JS_TS_OUT, "out"},
                  {JS_TS_ASSERTS, "asserts"},   {JS_TS_TYPE_ONLY, "typeOnly"}, {JS_TS_GLOBAL, "global"},
                  {JS_TS_STATIC, "static"}};
    for (size_t i = 0; i < sizeof kFlags / sizeof kFlags[0]; i++) {
        if (jn_has_ts(n, kFlags[i].bit)) {
            jw_key(w, kFlags[i].key);
            jw_bool(w, true);
        }
    }
}

static void n_flag(JsonWriter *w, const JsNode *n, const char *k, uint32_t f) {
    jw_key(w, k);
    jw_bool(w, jn_has(n, f));
}

static void write_node(JsonWriter *w, const JsNode *n) {
    if (!n) {
        jw_null(w);
        return;
    }
    jw_open(w, '{');
    jw_key(w, "type");
    jw_string(w, sv_from_cstr(js_node_type_name(n->type)));
    jw_key(w, "start");
    jw_uint(w, n->ustart);
    jw_key(w, "end");
    jw_uint(w, n->uend);
    write_loc(w, &n->loc_start, &n->loc_end);
    switch (n->type) {
    case JSN_Program:
        write_list(w, "body", &jn_body_list(n));
        w_str(w, "sourceType", n->kind);
        break;
    case JSN_Identifier:
    case JSN_PrivateIdentifier:
    case JSN_JSXIdentifier:
        w_str(w, "name", n->str);
        break;
    case JSN_Literal:
        jw_key(w, "value");
        switch (n->lit) {
        case JS_LIT_NULL:
        case JS_LIT_REGEXP:
        case JS_LIT_BIGINT:
        case JS_LIT_NONE:
            jw_null(w);
            break;
        case JS_LIT_BOOL:
            jw_bool(w, jn_has(n, JS_FLAG_BOOL_VALUE));
            break;
        case JS_LIT_NUMBER:
            jw_num(w, n->num);
            break;
        case JS_LIT_STRING:
            jw_string(w, n->str2);
            break;
        default:
            break;
        }
        w_str(w, "raw", n->str);
        if (n->lit == JS_LIT_REGEXP) {
            jw_key(w, "regex");
            jw_open(w, '{');
            w_str(w, "pattern", n->str2);
            w_str(w, "flags", n->str3);
            jw_close(w, '}');
        } else if (n->lit == JS_LIT_BIGINT) {
            w_str(w, "bigint", n->str2);
        }
        break;
    case JSN_JSXText:
        w_str(w, "value", n->str2);
        w_str(w, "raw", n->str);
        if (n->lit == JS_LIT_BIGINT) w_str(w, "bigint", n->str2);
        break;
    case JSN_ExpressionStatement:
        write_kid(w, "expression", jn_expression(n));
        if (jn_has(n, JS_FLAG_HAS_DIRECTIVE)) w_str(w, "directive", n->str);
        break;
    case JSN_BlockStatement:
    case JSN_StaticBlock:
    case JSN_ClassBody:
        write_list(w, "body", &jn_body_list(n));
        break;
    case JSN_EmptyStatement:
    case JSN_DebuggerStatement:
    case JSN_ThisExpression:
    case JSN_Super:
    case JSN_JSXEmptyExpression:
    case JSN_JSXClosingFragment:
        break;
    case JSN_WithStatement:
        write_kid(w, "object", jn_object(n));
        write_kid(w, "body", jn_body(n));
        break;
    case JSN_ReturnStatement:
    case JSN_ThrowStatement:
    case JSN_SpreadElement:
    case JSN_RestElement:
    case JSN_AwaitExpression:
    case JSN_JSXSpreadAttribute:
        write_kid(w, "argument", jn_argument(n));
        break;
    case JSN_LabeledStatement:
        write_kid(w, "body", jn_body(n));
        write_kid(w, "label", jn_label(n));
        break;
    case JSN_BreakStatement:
    case JSN_ContinueStatement:
        write_kid(w, "label", jn_label(n));
        break;
    case JSN_IfStatement:
    case JSN_ConditionalExpression:
        write_kid(w, "test", jn_test(n));
        write_kid(w, "consequent", jn_consequent(n));
        write_kid(w, "alternate", jn_alternate(n));
        break;
    case JSN_SwitchStatement:
        write_kid(w, "discriminant", jn_discriminant(n));
        write_list(w, "cases", &jn_cases(n));
        break;
    case JSN_SwitchCase:
        write_kid(w, "test", jn_test(n));
        write_list(w, "consequent", &jn_consequent_list(n));
        break;
    case JSN_TryStatement:
        write_kid(w, "block", jn_block(n));
        write_kid(w, "handler", jn_handler(n));
        write_kid(w, "finalizer", jn_finalizer(n));
        break;
    case JSN_CatchClause:
        write_kid(w, "param", jn_param(n));
        write_kid(w, "body", jn_body(n));
        break;
    case JSN_WhileStatement:
    case JSN_DoWhileStatement:
        write_kid(w, "test", jn_test(n));
        write_kid(w, "body", jn_body(n));
        break;
    case JSN_ForStatement:
        write_kid(w, "init", jn_init(n));
        write_kid(w, "test", jn_test(n));
        write_kid(w, "update", jn_update(n));
        write_kid(w, "body", jn_body(n));
        break;
    case JSN_ForInStatement:
        write_kid(w, "left", jn_left(n));
        write_kid(w, "right", jn_right(n));
        write_kid(w, "body", jn_body(n));
        break;
    case JSN_ForOfStatement:
        n_flag(w, n, "await", JS_FLAG_AWAIT);
        write_kid(w, "left", jn_left(n));
        write_kid(w, "right", jn_right(n));
        write_kid(w, "body", jn_body(n));
        break;
    case JSN_FunctionDeclaration:
    case JSN_FunctionExpression:
    case JSN_ArrowFunctionExpression:
        write_kid(w, "id", jn_id(n));
        n_flag(w, n, "expression", JS_FLAG_EXPRESSION);
        n_flag(w, n, "generator", JS_FLAG_GENERATOR);
        n_flag(w, n, "async", JS_FLAG_ASYNC);
        write_list(w, "params", &jn_params(n));
        write_kid(w, "body", jn_body(n));
        break;
    case JSN_VariableDeclaration:
        write_list(w, "declarations", &jn_declarations(n));
        w_str(w, "kind", n->kind);
        break;
    case JSN_VariableDeclarator:
        write_kid(w, "id", jn_id(n));
        write_kid(w, "init", jn_init(n));
        break;
    case JSN_ArrayExpression:
    case JSN_ArrayPattern:
        write_list(w, "elements", &jn_elements(n));
        break;
    case JSN_ObjectExpression:
    case JSN_ObjectPattern:
        write_list(w, "properties", &jn_properties(n));
        break;
    case JSN_Property:
        n_flag(w, n, "method", JS_FLAG_METHOD);
        n_flag(w, n, "shorthand", JS_FLAG_SHORTHAND);
        n_flag(w, n, "computed", JS_FLAG_COMPUTED);
        write_kid(w, "key", jn_key(n));
        w_str(w, "kind", n->kind);
        write_kid(w, "value", jn_value(n));
        break;
    case JSN_UnaryExpression:
    case JSN_UpdateExpression:
        w_str(w, "operator", n->op);
        n_flag(w, n, "prefix", JS_FLAG_PREFIX);
        write_kid(w, "argument", jn_argument(n));
        break;
    case JSN_BinaryExpression:
    case JSN_LogicalExpression:
    case JSN_AssignmentExpression:
        write_kid(w, "left", jn_left(n));
        w_str(w, "operator", n->op);
        write_kid(w, "right", jn_right(n));
        break;
    case JSN_AssignmentPattern:
        write_kid(w, "left", jn_left(n));
        write_kid(w, "right", jn_right(n));
        break;
    case JSN_CallExpression:
        write_kid(w, "callee", jn_callee(n));
        write_list(w, "arguments", &jn_arguments(n));
        n_flag(w, n, "optional", JS_FLAG_OPTIONAL);
        break;
    case JSN_NewExpression:
        write_kid(w, "callee", jn_callee(n));
        write_list(w, "arguments", &jn_arguments(n));
        break;
    case JSN_SequenceExpression:
        write_list(w, "expressions", &jn_expressions(n));
        break;
    case JSN_YieldExpression:
        n_flag(w, n, "delegate", JS_FLAG_DELEGATE);
        write_kid(w, "argument", jn_argument(n));
        break;
    case JSN_TemplateLiteral:
        write_list(w, "expressions", &jn_expressions(n));
        write_list(w, "quasis", &jn_quasis(n));
        break;
    case JSN_TaggedTemplateExpression:
        write_kid(w, "tag", jn_tag(n));
        write_kid(w, "quasi", jn_quasi(n));
        break;
    case JSN_TemplateElement:
        jw_key(w, "value");
        jw_open(w, '{');
        w_str(w, "raw", n->str);
        jw_key(w, "cooked");
        if (jn_has(n, JS_FLAG_HAS_COOKED))
            jw_string(w, n->str2);
        else
            jw_null(w);
        jw_close(w, '}');
        n_flag(w, n, "tail", JS_FLAG_TAIL);
        break;
    case JSN_ClassDeclaration:
    case JSN_ClassExpression:
        write_kid(w, "id", jn_id(n));
        write_kid(w, "superClass", jn_superClass(n));
        write_kid(w, "body", jn_body(n));
        break;
    case JSN_MethodDefinition:
    case JSN_PropertyDefinition:
        n_flag(w, n, "static", JS_FLAG_STATIC);
        n_flag(w, n, "computed", JS_FLAG_COMPUTED);
        write_kid(w, "key", jn_key(n));
        if (n->type == JSN_MethodDefinition) w_str(w, "kind", n->kind);
        write_kid(w, "value", jn_value(n));
        break;
    case JSN_MetaProperty:
        write_kid(w, "meta", jn_meta(n));
        write_kid(w, "property", jn_property(n));
        break;
    case JSN_ImportExpression:
        write_kid(w, "source", jn_source(n));
        if (jn_has(n, JS_FLAG_HAS_OPTIONS)) write_kid(w, "options", jn_options(n));
        break;
    case JSN_ChainExpression:
    case JSN_ParenthesizedExpression:
    case JSN_JSXExpressionContainer:
        write_kid(w, "expression", jn_expression(n));
        break;
    case JSN_MemberExpression:
        write_kid(w, "object", jn_object(n));
        write_kid(w, "property", jn_property(n));
        n_flag(w, n, "computed", JS_FLAG_COMPUTED);
        n_flag(w, n, "optional", JS_FLAG_OPTIONAL);
        break;
    case JSN_ImportDeclaration:
        write_list(w, "specifiers", &jn_specifiers(n));
        write_kid(w, "source", jn_source(n));
        write_list(w, "attributes", &jn_attributes(n));
        break;
    case JSN_ImportSpecifier:
        write_kid(w, "imported", jn_imported(n));
        write_kid(w, "local", jn_local(n));
        break;
    case JSN_ImportDefaultSpecifier:
    case JSN_ImportNamespaceSpecifier:
        write_kid(w, "local", jn_local(n));
        break;
    case JSN_ImportAttribute:
        write_kid(w, "key", jn_key(n));
        write_kid(w, "value", jn_value(n));
        break;
    case JSN_ExportNamedDeclaration:
        write_kid(w, "declaration", jn_declaration(n));
        write_list(w, "specifiers", &jn_specifiers(n));
        write_kid(w, "source", jn_source(n));
        write_list(w, "attributes", &jn_attributes(n));
        break;
    case JSN_ExportDefaultDeclaration:
        write_kid(w, "declaration", jn_declaration(n));
        break;
    case JSN_ExportAllDeclaration:
        write_kid(w, "exported", jn_exported(n));
        write_kid(w, "source", jn_source(n));
        write_list(w, "attributes", &jn_attributes(n));
        break;
    case JSN_ExportSpecifier:
        write_kid(w, "local", jn_local(n));
        write_kid(w, "exported", jn_exported(n));
        break;
    case JSN_JSXElement:
        write_kid(w, "openingElement", jn_opening(n));
        write_kid(w, "closingElement", jn_closing(n));
        write_list(w, "children", &jn_children(n));
        break;
    case JSN_JSXFragment:
        write_kid(w, "openingFragment", jn_opening(n));
        write_kid(w, "closingFragment", jn_closing(n));
        write_list(w, "children", &jn_children(n));
        break;
    case JSN_JSXOpeningElement:
        write_list(w, "attributes", &jn_attributes(n));
        write_kid(w, "name", jn_name(n));
        n_flag(w, n, "selfClosing", JS_FLAG_SELF_CLOSING);
        break;
    case JSN_JSXOpeningFragment:
        write_list(w, "attributes", &jn_attributes(n));
        n_flag(w, n, "selfClosing", JS_FLAG_SELF_CLOSING);
        break;
    case JSN_JSXClosingElement:
        write_kid(w, "name", jn_name(n));
        break;
    case JSN_JSXAttribute:
        write_kid(w, "name", jn_name(n));
        write_kid(w, "value", jn_value(n));
        break;
    case JSN_JSXNamespacedName:
        write_kid(w, "namespace", jn_nspace(n));
        write_kid(w, "name", jn_name(n));
        break;
    case JSN_JSXMemberExpression:
        write_kid(w, "object", jn_object(n));
        write_kid(w, "property", jn_property(n));
        break;
#define JSPARSE_TS_CASE(x) case JSN_##x:
        JSPARSE_TS_NODE_TYPES(JSPARSE_TS_CASE)
#undef JSPARSE_TS_CASE
        write_ts_fields(w, n);
        break;
    default:  // None, Count_
        break;
    }
    write_ts_extras(w, n);
    jw_close(w, '}');
}

void js_parse_to_json(Str *out, const JsParseResult *r, bool with_comments) {
    JsonWriter w;
    w.out = out;
    w.first = true;
    w.pendingValue = false;
    if (r->has_error && r->errors.len != 0) {
        const JsError *e = &r->errors.items[0];
        jw_open(&w, '{');
        jw_key(&w, "error");
        Str full = STR_INIT;
        js_error_full(&full, e);
        jw_string(&w, str_view(&full));
        str_free(&full);
        jw_key(&w, "pos");
        jw_uint(&w, e->upos);
        jw_key(&w, "line");
        jw_uint(&w, e->loc.line);
        jw_key(&w, "column");
        jw_uint(&w, e->loc.column);
        jw_close(&w, '}');
        return;
    }
    if (!with_comments) {
        write_node(&w, r->program);
        return;
    }
    jw_open(&w, '{');
    jw_key(&w, "ast");
    write_node(&w, r->program);
    jw_key(&w, "comments");
    jw_open(&w, '[');
    for (size_t i = 0; i < r->comments.len; i++) {
        const JsComment *c = &r->comments.items[i];
        jw_open(&w, '{');
        jw_key(&w, "type");
        jw_string(&w, c->block ? SV_LIT("Block") : SV_LIT("Line"));
        jw_key(&w, "value");
        jw_string(&w, c->value);
        jw_key(&w, "start");
        jw_uint(&w, c->ustart);
        jw_key(&w, "end");
        jw_uint(&w, c->uend);
        write_loc(&w, &c->loc_start, &c->loc_end);
        jw_close(&w, '}');
    }
    jw_close(&w, ']');
    jw_close(&w, '}');
}

// ---------------------------------------------------------------- method tables

const JspVt jsp_vt_base = {
    .raiseRecoverable = jsp_raiseRecoverable,
    .checkPatternErrors = jsp_checkPatternErrors,
    .checkExpressionErrors = jsp_checkExpressionErrors,
    .checkYieldAwaitInDefaultParams = jsp_checkYieldAwaitInDefaultParams,
    .next = jsp_next,
    .nextToken = jsp_nextToken,
    .readToken = jsp_readToken,
    .getTokenFromCode = jsp_getTokenFromCode,
    .updateContext = jsp_updateContext,
    .parseStatement = jsp_parseStatement,
    .parseBreakContinueStatement = jsp_parseBreakContinueStatement,
    .parseDebuggerStatement = jsp_parseDebuggerStatement,
    .parseDoStatement = jsp_parseDoStatement,
    .parseForStatement = jsp_parseForStatement,
    .parseForAfterInit = jsp_parseForAfterInit,
    .parseFunctionStatement = jsp_parseFunctionStatement,
    .parseIfStatement = jsp_parseIfStatement,
    .parseReturnStatement = jsp_parseReturnStatement,
    .parseSwitchStatement = jsp_parseSwitchStatement,
    .parseThrowStatement = jsp_parseThrowStatement,
    .parseCatchClauseParam = jsp_parseCatchClauseParam,
    .parseTryStatement = jsp_parseTryStatement,
    .parseVarStatement = jsp_parseVarStatement,
    .parseWhileStatement = jsp_parseWhileStatement,
    .parseWithStatement = jsp_parseWithStatement,
    .parseEmptyStatement = jsp_parseEmptyStatement,
    .parseLabeledStatement = jsp_parseLabeledStatement,
    .parseExpressionStatement = jsp_parseExpressionStatement,
    .parseBlock = jsp_parseBlock,
    .parseFor = jsp_parseFor,
    .parseForIn = jsp_parseForIn,
    .parseVar = jsp_parseVar,
    .parseVarId = jsp_parseVarId,
    .parseFunction = jsp_parseFunction,
    .parseFunctionParams = jsp_parseFunctionParams,
    .parseClass = jsp_parseClass,
    .parseClassElement = jsp_parseClassElement,
    .isClassElementNameStart = jsp_isClassElementNameStart,
    .parseClassElementName = jsp_parseClassElementName,
    .parseClassMethod = jsp_parseClassMethod,
    .parseClassField = jsp_parseClassField,
    .parseClassStaticBlock = jsp_parseClassStaticBlock,
    .parseClassId = jsp_parseClassId,
    .parseClassSuper = jsp_parseClassSuper,
    .parseExportAllDeclaration = jsp_parseExportAllDeclaration,
    .parseExport = jsp_parseExport,
    .parseExportDeclaration = jsp_parseExportDeclaration,
    .parseExportDefaultDeclaration = jsp_parseExportDefaultDeclaration,
    .shouldParseExportStatement = jsp_shouldParseExportStatement,
    .parseExportSpecifier = jsp_parseExportSpecifier,
    .parseImport = jsp_parseImport,
    .parseImportSpecifier = jsp_parseImportSpecifier,
    .parseImportDefaultSpecifier = jsp_parseImportDefaultSpecifier,
    .parseImportNamespaceSpecifier = jsp_parseImportNamespaceSpecifier,
    .parseImportAttribute = jsp_parseImportAttribute,
    .parseModuleExportName = jsp_parseModuleExportName,
    .toAssignable = jsp_toAssignable,
    .toAssignableList = jsp_toAssignableList,
    .parseSpread = jsp_parseSpread,
    .parseRestBinding = jsp_parseRestBinding,
    .parseBindingAtom = jsp_parseBindingAtom,
    .parseBindingList = jsp_parseBindingList,
    .parseAssignableListItem = jsp_parseAssignableListItem,
    .parseBindingListItem = jsp_parseBindingListItem,
    .parseMaybeDefault = jsp_parseMaybeDefault,
    .checkLValSimple = jsp_checkLValSimple,
    .checkLValPattern = jsp_checkLValPattern,
    .checkLValInnerPattern = jsp_checkLValInnerPattern,
    .parseExpression = jsp_parseExpression,
    .parseMaybeAssign = jsp_parseMaybeAssign,
    .parseMaybeConditional = jsp_parseMaybeConditional,
    .parseExprOps = jsp_parseExprOps,
    .parseExprOp = jsp_parseExprOp,
    .parseMaybeUnary = jsp_parseMaybeUnary,
    .parseExprSubscripts = jsp_parseExprSubscripts,
    .parseSubscripts = jsp_parseSubscripts,
    .shouldParseAsyncArrow = jsp_shouldParseAsyncArrow,
    .parseSubscriptAsyncArrow = jsp_parseSubscriptAsyncArrow,
    .parseSubscript = jsp_parseSubscript,
    .parseExprAtom = jsp_parseExprAtom,
    .parseExprAtomDefault = jsp_parseExprAtomDefault,
    .parseExprImport = jsp_parseExprImport,
    .parseDynamicImport = jsp_parseDynamicImport,
    .parseImportMeta = jsp_parseImportMeta,
    .parseLiteral = jsp_parseLiteral,
    .parseParenExpression = jsp_parseParenExpression,
    .shouldParseArrow = jsp_shouldParseArrow,
    .parseParenAndDistinguishExpression = jsp_parseParenAndDistinguishExpression,
    .parseParenItem = jsp_parseParenItem,
    .parseParenArrowList = jsp_parseParenArrowList,
    .parseNew = jsp_parseNew,
    .parseTemplateElement = jsp_parseTemplateElement,
    .parseTemplate = jsp_parseTemplate,
    .parseObj = jsp_parseObj,
    .parseProperty = jsp_parseProperty,
    .parseGetterSetter = jsp_parseGetterSetter,
    .parsePropertyValue = jsp_parsePropertyValue,
    .parsePropertyName = jsp_parsePropertyName,
    .parseMethod = jsp_parseMethod,
    .parseArrowExpression = jsp_parseArrowExpression,
    .parseFunctionBody = jsp_parseFunctionBody,
    .parseExprList = jsp_parseExprList,
    .checkUnreserved = jsp_checkUnreserved,
    .parseIdent = jsp_parseIdent,
    .parseIdentNode = jsp_parseIdentNode,
    .parsePrivateIdent = jsp_parsePrivateIdent,
    .parseYield = jsp_parseYield,
    .parseAwait = jsp_parseAwait,
    .jsx_parseAttributeValue = jsxp_jsx_parseAttributeValue,
    .jsx_parseExpressionContainer = jsxp_jsx_parseExpressionContainer,
    .jsx_parseOpeningElementAt = jsxp_jsx_parseOpeningElementAt,
};

const JspVt jsp_vt_jsx = {
    .raiseRecoverable = jsp_raiseRecoverable,
    .checkPatternErrors = jsp_checkPatternErrors,
    .checkExpressionErrors = jsp_checkExpressionErrors,
    .checkYieldAwaitInDefaultParams = jsp_checkYieldAwaitInDefaultParams,
    .next = jsp_next,
    .nextToken = jsp_nextToken,
    .readToken = jsxp_readToken,
    .getTokenFromCode = jsp_getTokenFromCode,
    .updateContext = jsxp_updateContext,
    .parseStatement = jsp_parseStatement,
    .parseBreakContinueStatement = jsp_parseBreakContinueStatement,
    .parseDebuggerStatement = jsp_parseDebuggerStatement,
    .parseDoStatement = jsp_parseDoStatement,
    .parseForStatement = jsp_parseForStatement,
    .parseForAfterInit = jsp_parseForAfterInit,
    .parseFunctionStatement = jsp_parseFunctionStatement,
    .parseIfStatement = jsp_parseIfStatement,
    .parseReturnStatement = jsp_parseReturnStatement,
    .parseSwitchStatement = jsp_parseSwitchStatement,
    .parseThrowStatement = jsp_parseThrowStatement,
    .parseCatchClauseParam = jsp_parseCatchClauseParam,
    .parseTryStatement = jsp_parseTryStatement,
    .parseVarStatement = jsp_parseVarStatement,
    .parseWhileStatement = jsp_parseWhileStatement,
    .parseWithStatement = jsp_parseWithStatement,
    .parseEmptyStatement = jsp_parseEmptyStatement,
    .parseLabeledStatement = jsp_parseLabeledStatement,
    .parseExpressionStatement = jsp_parseExpressionStatement,
    .parseBlock = jsp_parseBlock,
    .parseFor = jsp_parseFor,
    .parseForIn = jsp_parseForIn,
    .parseVar = jsp_parseVar,
    .parseVarId = jsp_parseVarId,
    .parseFunction = jsp_parseFunction,
    .parseFunctionParams = jsp_parseFunctionParams,
    .parseClass = jsp_parseClass,
    .parseClassElement = jsp_parseClassElement,
    .isClassElementNameStart = jsp_isClassElementNameStart,
    .parseClassElementName = jsp_parseClassElementName,
    .parseClassMethod = jsp_parseClassMethod,
    .parseClassField = jsp_parseClassField,
    .parseClassStaticBlock = jsp_parseClassStaticBlock,
    .parseClassId = jsp_parseClassId,
    .parseClassSuper = jsp_parseClassSuper,
    .parseExportAllDeclaration = jsp_parseExportAllDeclaration,
    .parseExport = jsp_parseExport,
    .parseExportDeclaration = jsp_parseExportDeclaration,
    .parseExportDefaultDeclaration = jsp_parseExportDefaultDeclaration,
    .shouldParseExportStatement = jsp_shouldParseExportStatement,
    .parseExportSpecifier = jsp_parseExportSpecifier,
    .parseImport = jsp_parseImport,
    .parseImportSpecifier = jsp_parseImportSpecifier,
    .parseImportDefaultSpecifier = jsp_parseImportDefaultSpecifier,
    .parseImportNamespaceSpecifier = jsp_parseImportNamespaceSpecifier,
    .parseImportAttribute = jsp_parseImportAttribute,
    .parseModuleExportName = jsp_parseModuleExportName,
    .toAssignable = jsp_toAssignable,
    .toAssignableList = jsp_toAssignableList,
    .parseSpread = jsp_parseSpread,
    .parseRestBinding = jsp_parseRestBinding,
    .parseBindingAtom = jsp_parseBindingAtom,
    .parseBindingList = jsp_parseBindingList,
    .parseAssignableListItem = jsp_parseAssignableListItem,
    .parseBindingListItem = jsp_parseBindingListItem,
    .parseMaybeDefault = jsp_parseMaybeDefault,
    .checkLValSimple = jsp_checkLValSimple,
    .checkLValPattern = jsp_checkLValPattern,
    .checkLValInnerPattern = jsp_checkLValInnerPattern,
    .parseExpression = jsp_parseExpression,
    .parseMaybeAssign = jsp_parseMaybeAssign,
    .parseMaybeConditional = jsp_parseMaybeConditional,
    .parseExprOps = jsp_parseExprOps,
    .parseExprOp = jsp_parseExprOp,
    .parseMaybeUnary = jsp_parseMaybeUnary,
    .parseExprSubscripts = jsp_parseExprSubscripts,
    .parseSubscripts = jsp_parseSubscripts,
    .shouldParseAsyncArrow = jsp_shouldParseAsyncArrow,
    .parseSubscriptAsyncArrow = jsp_parseSubscriptAsyncArrow,
    .parseSubscript = jsp_parseSubscript,
    .parseExprAtom = jsxp_parseExprAtom,
    .parseExprAtomDefault = jsp_parseExprAtomDefault,
    .parseExprImport = jsp_parseExprImport,
    .parseDynamicImport = jsp_parseDynamicImport,
    .parseImportMeta = jsp_parseImportMeta,
    .parseLiteral = jsp_parseLiteral,
    .parseParenExpression = jsp_parseParenExpression,
    .shouldParseArrow = jsp_shouldParseArrow,
    .parseParenAndDistinguishExpression = jsp_parseParenAndDistinguishExpression,
    .parseParenItem = jsp_parseParenItem,
    .parseParenArrowList = jsp_parseParenArrowList,
    .parseNew = jsp_parseNew,
    .parseTemplateElement = jsp_parseTemplateElement,
    .parseTemplate = jsp_parseTemplate,
    .parseObj = jsp_parseObj,
    .parseProperty = jsp_parseProperty,
    .parseGetterSetter = jsp_parseGetterSetter,
    .parsePropertyValue = jsp_parsePropertyValue,
    .parsePropertyName = jsp_parsePropertyName,
    .parseMethod = jsp_parseMethod,
    .parseArrowExpression = jsp_parseArrowExpression,
    .parseFunctionBody = jsp_parseFunctionBody,
    .parseExprList = jsp_parseExprList,
    .checkUnreserved = jsp_checkUnreserved,
    .parseIdent = jsp_parseIdent,
    .parseIdentNode = jsp_parseIdentNode,
    .parsePrivateIdent = jsp_parsePrivateIdent,
    .parseYield = jsp_parseYield,
    .parseAwait = jsp_parseAwait,
    .jsx_parseAttributeValue = jsxp_jsx_parseAttributeValue,
    .jsx_parseExpressionContainer = jsxp_jsx_parseExpressionContainer,
    .jsx_parseOpeningElementAt = jsxp_jsx_parseOpeningElementAt,
};

const JspVt jsp_vt_ts = {
    .raiseRecoverable = tsp_raiseRecoverable,
    .checkPatternErrors = tsp_checkPatternErrors,
    .checkExpressionErrors = tsp_checkExpressionErrors,
    .checkYieldAwaitInDefaultParams = tsp_checkYieldAwaitInDefaultParams,
    .next = jsp_next,
    .nextToken = jsp_nextToken,
    .readToken = tsp_readToken,
    .getTokenFromCode = tsp_getTokenFromCode,
    .updateContext = tsp_updateContext,
    .parseStatement = tsp_parseStatement,
    .parseBreakContinueStatement = tsp_parseBreakContinueStatement,
    .parseDebuggerStatement = jsp_parseDebuggerStatement,
    .parseDoStatement = jsp_parseDoStatement,
    .parseForStatement = tsp_parseForStatement,
    .parseForAfterInit = jsp_parseForAfterInit,
    .parseFunctionStatement = jsp_parseFunctionStatement,
    .parseIfStatement = jsp_parseIfStatement,
    .parseReturnStatement = jsp_parseReturnStatement,
    .parseSwitchStatement = jsp_parseSwitchStatement,
    .parseThrowStatement = tsp_parseThrowStatement,
    .parseCatchClauseParam = tsp_parseCatchClauseParam,
    .parseTryStatement = jsp_parseTryStatement,
    .parseVarStatement = jsp_parseVarStatement,
    .parseWhileStatement = jsp_parseWhileStatement,
    .parseWithStatement = jsp_parseWithStatement,
    .parseEmptyStatement = jsp_parseEmptyStatement,
    .parseLabeledStatement = tsp_parseLabeledStatement,
    .parseExpressionStatement = tsp_parseExpressionStatement,
    .parseBlock = jsp_parseBlock,
    .parseFor = jsp_parseFor,
    .parseForIn = tsp_parseForIn,
    .parseVar = tsp_parseVar,
    .parseVarId = tsp_parseVarId,
    .parseFunction = tsp_parseFunction,
    .parseFunctionParams = tsp_parseFunctionParams,
    .parseClass = tsp_parseClass,
    .parseClassElement = jsp_parseClassElement,
    .isClassElementNameStart = jsp_isClassElementNameStart,
    .parseClassElementName = jsp_parseClassElementName,
    .parseClassMethod = jsp_parseClassMethod,
    .parseClassField = jsp_parseClassField,
    .parseClassStaticBlock = jsp_parseClassStaticBlock,
    .parseClassId = jsp_parseClassId,
    .parseClassSuper = jsp_parseClassSuper,
    .parseExportAllDeclaration = jsp_parseExportAllDeclaration,
    .parseExport = tsp_parseExport,
    .parseExportDeclaration = jsp_parseExportDeclaration,
    .parseExportDefaultDeclaration = jsp_parseExportDefaultDeclaration,
    .shouldParseExportStatement = jsp_shouldParseExportStatement,
    .parseExportSpecifier = jsp_parseExportSpecifier,
    .parseImport = tsp_parseImport,
    .parseImportSpecifier = jsp_parseImportSpecifier,
    .parseImportDefaultSpecifier = jsp_parseImportDefaultSpecifier,
    .parseImportNamespaceSpecifier = jsp_parseImportNamespaceSpecifier,
    .parseImportAttribute = jsp_parseImportAttribute,
    .parseModuleExportName = jsp_parseModuleExportName,
    .toAssignable = tsp_toAssignable,
    .toAssignableList = tsp_toAssignableList,
    .parseSpread = jsp_parseSpread,
    .parseRestBinding = jsp_parseRestBinding,
    .parseBindingAtom = tsp_parseBindingAtom,
    .parseBindingList = tsp_parseBindingList,
    .parseAssignableListItem = tsp_parseAssignableListItem,
    .parseBindingListItem = tsp_parseBindingListItem,
    .parseMaybeDefault = jsp_parseMaybeDefault,
    .checkLValSimple = tsp_checkLValSimple,
    .checkLValPattern = tsp_checkLValPattern,
    .checkLValInnerPattern = tsp_checkLValInnerPattern,
    .parseExpression = jsp_parseExpression,
    .parseMaybeAssign = tsp_parseMaybeAssign,
    .parseMaybeConditional = tsp_parseMaybeConditional,
    .parseExprOps = jsp_parseExprOps,
    .parseExprOp = tsp_parseExprOp,
    .parseMaybeUnary = tsp_parseMaybeUnary,
    .parseExprSubscripts = jsp_parseExprSubscripts,
    .parseSubscripts = jsp_parseSubscripts,
    .shouldParseAsyncArrow = tsp_shouldParseAsyncArrow,
    .parseSubscriptAsyncArrow = jsp_parseSubscriptAsyncArrow,
    .parseSubscript = tsp_parseSubscript,
    .parseExprAtom = tsp_parseExprAtom,
    .parseExprAtomDefault = jsp_parseExprAtomDefault,
    .parseExprImport = tsp_parseExprImport,
    .parseDynamicImport = jsp_parseDynamicImport,
    .parseImportMeta = jsp_parseImportMeta,
    .parseLiteral = jsp_parseLiteral,
    .parseParenExpression = jsp_parseParenExpression,
    .shouldParseArrow = tsp_shouldParseArrow,
    .parseParenAndDistinguishExpression = jsp_parseParenAndDistinguishExpression,
    .parseParenItem = tsp_parseParenItem,
    .parseParenArrowList = jsp_parseParenArrowList,
    .parseNew = tsp_parseNew,
    .parseTemplateElement = jsp_parseTemplateElement,
    .parseTemplate = jsp_parseTemplate,
    .parseObj = jsp_parseObj,
    .parseProperty = tsp_parseProperty,
    .parseGetterSetter = jsp_parseGetterSetter,
    .parsePropertyValue = tsp_parsePropertyValue,
    .parsePropertyName = tsp_parsePropertyName,
    .parseMethod = tsp_parseMethod,
    .parseArrowExpression = jsp_parseArrowExpression,
    .parseFunctionBody = jsp_parseFunctionBody,
    .parseExprList = jsp_parseExprList,
    .checkUnreserved = tsp_checkUnreserved,
    .parseIdent = jsp_parseIdent,
    .parseIdentNode = jsp_parseIdentNode,
    .parsePrivateIdent = jsp_parsePrivateIdent,
    .parseYield = tsp_parseYield,
    .parseAwait = jsp_parseAwait,
    .jsx_parseAttributeValue = tsp_jsx_parseAttributeValue,
    .jsx_parseExpressionContainer = tsp_jsx_parseExpressionContainer,
    .jsx_parseOpeningElementAt = tsp_jsx_parseOpeningElementAt,
};
