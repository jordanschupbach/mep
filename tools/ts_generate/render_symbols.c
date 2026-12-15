#include "render_symbols.h"

#include "base/map.h"
#include "base/sort.h"

#include <inttypes.h>

static uint32_t next_codepoint(StrView name, size_t *offset) {
    const size_t start = *offset;
    const uint32_t first = (unsigned char)name.ptr[start];
    const size_t width = first < 0x80 ? 1 : first >> 5 == 6 ? 2 : first >> 4 == 14 ? 3 : 4;
    uint32_t value = first & (width == 1 ? 0x7f : width == 2 ? 0x1f : width == 3 ? 0x0f : 0x07);
    for (size_t i = 1; i < width && i < name.len - start; ++i)
        value = (value << 6) | ((unsigned char)name.ptr[start + i] & 0x3f);
    *offset = start + width;
    return value;
}

static const char *identifier_replacement(uint32_t code, size_t length) {
    if (code == ' ') return length == 1 ? "SPACE" : NULL;
    static const struct Replacement { uint32_t code; const char *text; } special[] = {
        {'~', "TILDE"},   {'`', "BQUOTE"},  {'!', "BANG"},    {'@', "AT"},     {'#', "POUND"},  {'$', "DOLLAR"},
        {'%', "PERCENT"}, {'^', "CARET"},   {'&', "AMP"},     {'*', "STAR"},   {'(', "LPAREN"}, {')', "RPAREN"},
        {'-', "DASH"},    {'+', "PLUS"},    {'=', "EQ"},      {'{', "LBRACE"}, {'}', "RBRACE"}, {'[', "LBRACK"},
        {']', "RBRACK"},  {'\\', "BSLASH"}, {'|', "PIPE"},    {':', "COLON"},  {';', "SEMI"},   {'"', "DQUOTE"},
        {'\'', "SQUOTE"}, {'<', "LT"},      {'>', "GT"},      {',', "COMMA"},  {'.', "DOT"},    {'?', "QMARK"},
        {'/', "SLASH"},   {'\n', "LF"},     {'\r', "CR"},     {'\t', "TAB"},   {0, "NULL"},     {1, "SOH"},
        {2, "STX"},       {3, "ETX"},       {4, "EOT"},       {5, "ENQ"},      {6, "ACK"},      {7, "BEL"},
        {8, "BS"},        {0x0b, "VTAB"},   {0x0c, "FF"},     {0x0e, "SO"},    {0x0f, "SI"},    {0x10, "DLE"},
        {0x11, "DC1"},    {0x12, "DC2"},    {0x13, "DC3"},    {0x14, "DC4"},   {0x15, "NAK"},   {0x16, "SYN"},
        {0x17, "ETB"},    {0x18, "CAN"},    {0x19, "EM"},     {0x1a, "SUB"},   {0x1b, "ESC"},   {0x1c, "FS"},
        {0x1d, "GS"},     {0x1e, "RS"},     {0x1f, "US"},     {0x7f, "DEL"},   {0xfeff, "BOM"}};
    for (size_t i = 0; i < sizeof(special) / sizeof(*special); ++i)
        if (special[i].code == code) return special[i].text;
    return NULL;
}

void ts_render_identifier(StrView name, Str *out) {
    const size_t start = out->len;
    for (size_t i = 0; i < name.len;) {
        const uint32_t code = next_codepoint(name, &i);
        if ((code >= '0' && code <= '9') || (code >= 'A' && code <= 'Z') ||
            (code >= 'a' && code <= 'z') || code == '_') {
            str_push(out, (char)code);
            continue;
        }
        const char *replacement = identifier_replacement(code, name.len);
        if (replacement) {
            if (out->len > start && out->ptr[out->len - 1] != '_') str_push(out, '_');
            str_append(out, sv_from_cstr(replacement));
        } else if (code >= 0x10000) {
            str_appendf(out, "U%08" PRIx32, code);
        } else if (code >= 0x80) {
            str_appendf(out, "u%04" PRIx32, code);
        }
    }
}

static void string_character(uint32_t code, Str *out) {
    switch (code) {
    case '"': str_append(out, SV_LIT("\\\"")); return;
    case '?': str_append(out, SV_LIT("\\?")); return;
    case '\\': str_append(out, SV_LIT("\\\\")); return;
    case '\a': str_append(out, SV_LIT("\\a")); return;
    case '\b': str_append(out, SV_LIT("\\b")); return;
    case '\v': str_append(out, SV_LIT("\\v")); return;
    case '\f': str_append(out, SV_LIT("\\f")); return;
    case '\n': str_append(out, SV_LIT("\\n")); return;
    case '\r': str_append(out, SV_LIT("\\r")); return;
    case '\t': str_append(out, SV_LIT("\\t")); return;
    case 0: str_append(out, SV_LIT("\\0")); return;
    default: break;
    }
    if (code <= 0x1f) str_appendf(out, "\\x%02" PRIx32, code);
    else if (code >= 0x10000) str_appendf(out, "\\U%08" PRIx32, code);
    else if (code >= 0x7f) str_appendf(out, "\\u%04" PRIx32, code);
    else str_push(out, (char)code);
}

void ts_render_string_contents(StrView name, Str *out) {
    for (size_t i = 0; i < name.len;) string_character(next_codepoint(name, &i), out);
}

static void designated(StrView id, Str *out) {
    str_append(out, SV_LIT("  ["));
    str_append(out, id);
    str_append(out, SV_LIT("] = "));
}

void ts_render_symbols(const TsRenderSymbol *symbols, size_t count, Str *out) {
    str_append(out, SV_LIT("enum ts_symbol_identifiers {\n"));
    size_t number = 1;
    for (size_t i = 0; i < count; ++i) {
        if (symbols[i].builtin) continue;
        str_append(out, SV_LIT("  "));
        str_append(out, symbols[i].id);
        str_appendf(out, " = %zu,\n", number++);
    }
    str_append(out, SV_LIT("};\n\nstatic const char * const ts_symbol_names[] = {\n"));
    for (size_t i = 0; i < count; ++i) {
        designated(symbols[i].id, out);
        str_push(out, '"');
        ts_render_string_contents(symbols[i].name, out);
        str_append(out, SV_LIT("\",\n"));
    }
    str_append(out, SV_LIT("};\n\nstatic const TSSymbol ts_symbol_map[] = {\n"));
    for (size_t i = 0; i < count; ++i) {
        designated(symbols[i].id, out);
        str_append(out, symbols[i].public_id);
        str_append(out, SV_LIT(",\n"));
    }
    str_append(out, SV_LIT("};\n\nstatic const TSSymbolMetadata ts_symbol_metadata[] = {\n"));
    for (size_t i = 0; i < count; ++i) {
        const TsRenderSymbol symbol = symbols[i];
        designated(symbol.id, out);
        str_append(out, SV_LIT("{\n"));
        str_appendf(out, "    .visible = %s,\n    .named = %s,\n", symbol.visible ? "true" : "false",
                    symbol.named ? "true" : "false");
        if (symbol.supertype) str_append(out, SV_LIT("    .supertype = true,\n"));
        str_append(out, SV_LIT("  },\n"));
    }
    str_append(out, SV_LIT("};\n\n"));
}

bool ts_render_matches_alias(const TsRenderSymbolInput *symbol, StrView name, bool named) {
    if (symbol->has_alias) return symbol->alias_named == named && sv_eq(symbol->alias, name);
    return symbol->kind == (named ? TS_RENDER_NAMED : TS_RENDER_ANONYMOUS) && sv_eq(symbol->name, name);
}

static bool symbol_less(TsRuleSymbol a, TsRuleSymbol b) {
    return a.kind == b.kind ? a.index < b.index : a.kind < b.kind;
}

static size_t public_symbol(const TsRenderSymbolInput *symbols, size_t count, const size_t *assigned, size_t i) {
    const TsRenderSymbolInput *symbol = &symbols[i];
    size_t mapping = i;
    if (symbol->has_alias) {
        for (size_t j = 0; j < count; ++j) {
            const TsRenderSymbolInput *other = &symbols[j];
            if (!ts_render_matches_alias(other, symbol->alias, symbol->alias_named)) continue;
            if (!other->has_alias) return j;
            if (symbol_less(other->symbol, symbols[mapping].symbol)) mapping = j;
        }
    } else if (symbol->symbol.kind == TS_RULE_TERMINAL) {
        for (size_t j = 0; j < count; ++j) {
            if (symbol->kind == symbols[j].kind && sv_eq(symbol->name, symbols[j].name)) {
                if (j < i && assigned[j] == i) break;
                return j;
            }
        }
    }
    return mapping;
}

static void assign_identifier(const TsRenderSymbolInput *symbol, StrMap *used, Str *id) {
    if (symbol->symbol.kind == TS_RULE_END) {
        str_append(id, SV_LIT("ts_builtin_sym_end"));
    } else {
        switch (symbol->kind) {
        case TS_RENDER_AUXILIARY: str_append(id, SV_LIT("aux_sym_")); break;
        case TS_RENDER_ANONYMOUS: str_append(id, SV_LIT("anon_sym_")); break;
        default: str_append(id, SV_LIT("sym_")); break;
        }
        ts_render_identifier(symbol->name, id);
        const size_t base = id->len;
        for (size_t suffix = 2; strmap_has(used, str_view(id)); ++suffix) {
            str_truncate(id, base);
            str_appendf(id, "%zu", suffix);
        }
    }
    strmap_put(used, str_view(id), NULL);
}

void ts_render_symbol_identity(const TsRenderSymbolInput *symbols, size_t count, Str *identifiers, size_t *public_ids) {
    StrMap used;
    strmap_init(&used, sizeof(bool));
    for (size_t i = 0; i < count; ++i) {
        assign_identifier(&symbols[i], &used, &identifiers[i]);
        public_ids[i] = public_symbol(symbols, count, public_ids, i);
    }
    strmap_free(&used);
}

static int order_alias_key(const void *a, const void *b, void *context) {
    (void)context;
    const TsRenderAliasKey *left = a, *right = b;
    const int order = sv_cmp(left->name, right->name);
    return order ? order : (int)left->named - (int)right->named;
}

void ts_render_resolve_aliases(const TsRenderSymbolInput *symbols, size_t count, TsRenderAliasKey *aliases,
                               size_t alias_count, TsRenderResolvedAliases *out) {
    sort_stable(aliases, alias_count, sizeof(*aliases), order_alias_key, NULL);
    for (size_t i = 0; i < alias_count; ++i) {
        if (i && !order_alias_key(&aliases[i - 1], &aliases[i], NULL)) continue;
        const TsRenderAliasKey alias = aliases[i];
        size_t j = 0;
        while (j < count && !ts_render_matches_alias(&symbols[j], alias.name, alias.named)) ++j;
        TsRenderResolvedAlias resolved = {.key = alias, .matched_symbol = j < count ? j : SIZE_MAX};
        if (j == count) {
            str_append(&resolved.generated_id, alias.named ? SV_LIT("alias_sym_") : SV_LIT("anon_alias_sym_"));
            ts_render_identifier(alias.name, &resolved.generated_id);
        }
        array_push(out, resolved);
    }
}

void ts_render_resolved_aliases_free(TsRenderResolvedAliases *aliases) {
    for (size_t i = 0; i < aliases->len; ++i) str_free(&aliases->items[i].generated_id);
    array_free(aliases);
}

static int order_field(const void *a, const void *b, void *context) {
    (void)context;
    return sv_cmp(*(const StrView *)a, *(const StrView *)b);
}

size_t ts_render_collect_field_names(StrView *fields, size_t count) {
    sort_stable(fields, count, sizeof(*fields), order_field, NULL);
    size_t unique = 0;
    for (size_t i = 0; i < count; ++i)
        if (!unique || !sv_eq(fields[unique - 1], fields[i])) fields[unique++] = fields[i];
    return unique;
}
