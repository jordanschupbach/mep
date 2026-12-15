#include "csharp_lsp_type_name.h"
#include "csharp_lsp_bcl_index.h"
#include "base/map.h"

#include <ctype.h>
#include <limits.h>

typedef struct {
    StrView text;
    size_t pos;
} TypeParser;

static void skip_space(TypeParser* parser) {
    while (parser->pos < parser->text.len && isspace((unsigned char)parser->text.ptr[parser->pos])) ++parser->pos;
}

static char peek(const TypeParser* parser) {
    return parser->pos < parser->text.len ? parser->text.ptr[parser->pos] : '\0';
}

static bool eat(TypeParser* parser, char ch) {
    skip_space(parser);
    if (peek(parser) != ch) return false;
    ++parser->pos;
    return true;
}

static StrView identifier(TypeParser* parser) {
    skip_space(parser);
    if (peek(parser) == '@') ++parser->pos;
    size_t start = parser->pos;
    while (parser->pos < parser->text.len) {
        unsigned char ch = (unsigned char)peek(parser);
        if (!isalnum(ch) && ch != '_' && ch < 0x80) break;
        ++parser->pos;
    }
    return sv_sub(parser->text, start, parser->pos - start);
}

static bool prefix_modifier(StrView word) {
    return sv_eq_cstr(word, "ref") || sv_eq_cstr(word, "out") || sv_eq_cstr(word, "in") ||
           sv_eq_cstr(word, "params") || sv_eq_cstr(word, "this") || sv_eq_cstr(word, "scoped") ||
           sv_eq_cstr(word, "readonly");
}

static bool alias_separator(const TypeParser* parser) {
    return parser->text.len - parser->pos >= 2 &&
           parser->text.ptr[parser->pos] == ':' && parser->text.ptr[parser->pos + 1] == ':';
}

static CsLspTypeName parse(TypeParser* parser, int depth);

static void parse_tuple(TypeParser* parser, int depth, CsLspTypeName* type) {
    for (;;) {
        CsLspTypeName element = parse(parser, depth + 1);
        array_push(&type->tuple, element);
        skip_space(parser);
        size_t saved = parser->pos;
        StrView name = identifier(parser);
        if (!name.len) parser->pos = saved;
        strlist_push(&type->tuple_names, name);
        if (!eat(parser, ',')) {
            eat(parser, ')');
            return;
        }
    }
}

static void parse_named(TypeParser* parser, int depth, CsLspTypeName* type) {
    for (;;) {
        StrView name = identifier(parser);
        if (!name.len) break;
        if (sv_eq_cstr(name, "global") && alias_separator(parser)) {
            parser->pos += 2;
            continue;
        }
        size_t args = type->args.len;
        if (eat(parser, '<')) {
            if (eat(parser, '>')) {
                array_push(&type->args, ((CsLspTypeName){0}));  // An unbound generic such as List<>.
            } else {
                do {
                    CsLspTypeName argument = parse(parser, depth + 1);
                    array_push(&type->args, argument);
                } while (eat(parser, ','));
                eat(parser, '>');
            }
        }
        if (type->name.len) str_append_cstr(&type->name, ".");
        str_append(&type->name, name);
        if (type->args.len != args) str_appendf(&type->name, "`%zu", type->args.len - args);
        skip_space(parser);
        if (peek(parser) == '.') {
            ++parser->pos;
            continue;
        }
        if (alias_separator(parser)) {
            parser->pos += 2;
            str_truncate(&type->name, 0);
            continue;
        }
        break;
    }
}

static void parse_suffix(TypeParser* parser, CsLspTypeName* type) {
    for (;;) {
        skip_space(parser);
        switch (peek(parser)) {
        case '?':
            ++parser->pos;
            type->nullable = true;
            break;
        case '*':
            ++parser->pos;
            ++type->pointer;
            break;
        case '[': {
            size_t saved = parser->pos++;
            int rank = 1;
            while (eat(parser, ',')) ++rank;
            if (!eat(parser, ']')) {
                parser->pos = saved;
                return;
            }
            array_push(&type->ranks, rank);
            break;
        }
        default:
            return;
        }
    }
}

static CsLspTypeName parse(TypeParser* parser, int depth) {
    CsLspTypeName type = {0};
    if (depth > 32) return type;
    skip_space(parser);
    for (;;) {
        size_t saved = parser->pos;
        if (prefix_modifier(identifier(parser))) continue;
        parser->pos = saved;
        break;
    }
    if (eat(parser, '(')) parse_tuple(parser, depth, &type);
    else parse_named(parser, depth, &type);
    parse_suffix(parser, &type);
    return type;
}

void cs_lsp_parse_type_name(StrView text, CsLspTypeName* type) {
    TypeParser parser = {.text = text};
    *type = parse(&parser, 0);
}

void cs_lsp_free_type_name(CsLspTypeName* type) {
    for (size_t i = 0; i < type->args.len; ++i) cs_lsp_free_type_name(&type->args.items[i]);
    for (size_t i = 0; i < type->tuple.len; ++i) cs_lsp_free_type_name(&type->tuple.items[i]);
    array_free(&type->args);
    array_free(&type->tuple);
    array_free(&type->ranks);
    strlist_free(&type->tuple_names);
    str_free(&type->name);
}

static const struct {
    const char* keyword;
    const char* full;
    bool display;
} keyword_types[] = {
    {"bool", "System.Boolean", true}, {"byte", "System.Byte", true}, {"sbyte", "System.SByte", true},
    {"char", "System.Char", true}, {"decimal", "System.Decimal", true}, {"double", "System.Double", true},
    {"float", "System.Single", true}, {"int", "System.Int32", true}, {"uint", "System.UInt32", true},
    {"long", "System.Int64", true}, {"ulong", "System.UInt64", true}, {"short", "System.Int16", true},
    {"ushort", "System.UInt16", true}, {"object", "System.Object", true}, {"string", "System.String", true},
    {"nint", "System.IntPtr", false}, {"nuint", "System.UIntPtr", false}, {"void", "System.Void", true},
    {"dynamic", "System.Object", false},
};

StrView cs_lsp_keyword_type_full_name(StrView name) {
    for (size_t i = 0; i < sizeof(keyword_types) / sizeof(keyword_types[0]); ++i) {
        if (sv_eq_cstr(name, keyword_types[i].keyword)) return sv_from_cstr(keyword_types[i].full);
    }
    return name;
}

StrView cs_lsp_full_name_keyword(StrView name) {
    for (size_t i = 0; i < sizeof(keyword_types) / sizeof(keyword_types[0]); ++i) {
        if (keyword_types[i].display && sv_eq_cstr(name, keyword_types[i].full)) return sv_from_cstr(keyword_types[i].keyword);
    }
    return name;
}

static StrView segment_at(StrView name, size_t start, size_t* next) {
    size_t dot = sv_find_char(name, '.', start);
    if (dot == SV_NPOS) {
        *next = name.len + 1;
        return sv_tail(name, start);
    }
    *next = dot + 1;
    return sv_sub(name, start, dot - start);
}

static int segment_arity(StrView segment, size_t tick) {
    StrView digits = sv_tail(segment, tick + 1);
    size_t i = 0;
    while (i < digits.len && isspace((unsigned char)digits.ptr[i])) ++i;
    if (i < digits.len && digits.ptr[i] == '+') ++i;
    int arity = 0;
    while (i < digits.len && isdigit((unsigned char)digits.ptr[i])) {
        int digit = digits.ptr[i++] - '0';
        if (arity > (INT_MAX - digit) / 10) return 0;
        arity = arity * 10 + digit;
    }
    return arity;
}

static void show_named(const CsLspTypeViewOps* ops, const void* node, CsLspTypeView type, Str* output) {
    StrView name = cs_lsp_full_name_keyword(type.name);
    size_t first = 0;
    size_t next;
    // Keep the last segment and any generic owners, dropping leading namespaces.
    while (first <= name.len) {
        StrView segment = segment_at(name, first, &next);
        if (next > name.len || sv_find_char(segment, '`', 0) != SV_NPOS) break;
        first = next;
    }
    size_t argument = 0;
    for (size_t start = first; start <= name.len; start = next) {
        StrView segment = segment_at(name, start, &next);
        size_t tick = sv_find_char(segment, '`', 0);
        if (start != first) str_append_cstr(output, ".");
        str_append(output, sv_sub(segment, 0, tick));
        int arity = tick == SV_NPOS ? 0 : segment_arity(segment, tick);
        if (arity <= 0) continue;
        str_append_cstr(output, "<");
        for (int i = 0; i < arity; ++i) {
            if (i) str_append_cstr(output, ", ");
            if (argument < type.arguments) {
                cs_lsp_show_type(ops, ops->child(node, false, argument++), output);
            }
        }
        str_append_cstr(output, ">");
    }
}

void cs_lsp_show_type(const CsLspTypeViewOps* ops, const void* node, Str* output) {
    CsLspTypeView type = ops->view(node);
    if (type.tuple_count) {
        str_append_cstr(output, "(");
        for (size_t i = 0; i < type.tuple_count; ++i) {
            if (i) str_append_cstr(output, ", ");
            cs_lsp_show_type(ops, ops->child(node, true, i), output);
            if (i < type.tuple_names) {
                StrView name = ops->tuple_name(node, i);
                if (name.len) {
                    str_append_cstr(output, " ");
                    str_append(output, name);
                }
            }
        }
        str_append_cstr(output, ")");
    } else {
        show_named(ops, node, type, output);
    }
    if (type.nullable) str_append_cstr(output, "?");
    for (int i = 0; i < type.pointer; ++i) str_append_cstr(output, "*");
    for (size_t i = 0; i < type.rank_count; ++i) {
        str_append_cstr(output, "[");
        for (int rank = 1; rank < type.ranks[i]; ++rank) str_append_cstr(output, ",");
        str_append_cstr(output, "]");
    }
}

static size_t last_period(StrView name) {
    for (size_t i = name.len; i > 0; --i) {
        if (name.ptr[i - 1] == '.') return i - 1;
    }
    return SV_NPOS;
}

StrView cs_lsp_simple_type_name(StrView full_name) {
    size_t dot = last_period(full_name);
    return dot == SV_NPOS ? full_name : sv_tail(full_name, dot + 1);
}

static void append_qualified(Str* output, StrView segment) {
    if (output->len) str_append_cstr(output, ".");
    str_append(output, segment);
}

void cs_lsp_source_type_full_name(const CsLspSourceTypeCandidate* candidate, Str* output) {
    str_append(output, candidate->namespace_name);
    if (candidate->owner.len) append_qualified(output, candidate->owner);
    append_qualified(output, candidate->name);
    if (candidate->arity) str_appendf(output, "`%zu", candidate->arity);
}

static bool qualified_prefix(StrView full, StrView prefix) {
    return full.len > prefix.len && full.ptr[prefix.len] == '.' && sv_starts_with(full, prefix);
}

static bool imported(StrView ns, const StrView* imports, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        if (sv_eq(ns, imports[i])) return true;
    }
    return false;
}

static bool qualified_match(StrView full, StrView prefix, StrView name) {
    return qualified_prefix(full, prefix) && sv_eq(sv_tail(full, prefix.len + 1), name);
}

static int score_candidate(const CsLspSourceTypeCandidate* candidate, StrView name, bool qualified, StrView ns,
                           const StrView* imports, size_t import_count, StrView enclosing, Str* scratch) {
    if (qualified) {
        str_truncate(scratch, 0);
        cs_lsp_source_type_full_name(candidate, scratch);
        StrView full = str_view(scratch);
        if (sv_eq(full, name)) return 100;
        for (size_t i = 0; i < import_count; ++i) {
            if (qualified_match(full, imports[i], name)) return 90;
        }
        return ns.len && qualified_match(full, ns, name) ? 95 : -1;
    }
    if (candidate->owner.len) {
        return enclosing.len && (sv_eq(enclosing, candidate->owner) || qualified_prefix(enclosing, candidate->owner))
            ? 80 : -1;
    }
    for (;;) {
        if (sv_eq(candidate->namespace_name, ns)) return ns.len ? 71 : 70;
        if (!ns.len) break;
        size_t dot = last_period(ns);
        ns.len = dot == SV_NPOS ? 0 : dot;
    }
    return imported(candidate->namespace_name, imports, import_count) ? 60 : -1;
}

const void* cs_lsp_choose_source_type(StrView name, StrView namespace_name, const StrView* imports, size_t import_count,
                                      const StrView* enclosing, size_t enclosing_count,
                                      const CsLspSourceTypeCandidate* candidates, size_t candidate_count) {
    const void* best = NULL;
    int score = -1;
    bool qualified = last_period(name) != SV_NPOS;
    Str owners = STR_INIT;
    Str scratch = STR_INIT;
    if (!qualified) {
        for (size_t i = 0; i < enclosing_count; ++i) append_qualified(&owners, enclosing[i]);
    }
    for (size_t i = 0; i < candidate_count; ++i) {
        int candidate_score = score_candidate(&candidates[i], name, qualified, namespace_name,
            imports, import_count, str_view(&owners), &scratch);
        if (candidate_score > score) {
            score = candidate_score;
            best = candidates[i].source;
        }
    }
    str_free(&scratch);
    str_free(&owners);
    return best;
}

size_t cs_lsp_resolve_bcl_type(StrView name, StrView namespace_name, const StrView* imports, size_t import_count) {
    size_t exact = cs_bcl_type_by_full_name(name);
    if (exact != SV_NPOS) return exact;

    StrView simple = cs_lsp_simple_type_name(name);
    bool qualified = simple.len != name.len;
    CsBclRange range = cs_bcl_types_by_simple_name(simple);
    for (size_t i = range.first; i < range.end; ++i) {
        size_t index = cs_bcl_simple_type_at(i);
        StrView full = cs_bcl_normalized_type_name(index);
        if (qualified) {
            for (size_t j = 0; j < import_count; ++j) {
                if (qualified_match(full, imports[j], name)) return index;
            }
        } else {
            size_t dot = last_period(full);
            StrView ns = sv_sub(full, 0, dot == SV_NPOS ? 0 : dot);
            if (imported(ns, imports, import_count)) return index;
            if (namespace_name.len && (sv_eq(ns, namespace_name) || qualified_prefix(namespace_name, ns))) return index;
        }
    }
    return SV_NPOS;
}

bool cs_lsp_bcl_type_in_namespace(StrView full_name, StrView namespace_name) {
    if (full_name.len <= namespace_name.len + 1) return false;
    if (!namespace_name.len) return last_period(full_name) == SV_NPOS;
    return qualified_prefix(full_name, namespace_name) &&
           last_period(sv_tail(full_name, namespace_name.len + 1)) == SV_NPOS;
}

static void append_parameter(StrList* output, StrView name) {
    const StrView variance[] = {SV_LIT("in"), SV_LIT("out")};
    for (size_t i = 0; i < sizeof(variance) / sizeof(variance[0]); ++i) {
        size_t prefix = variance[i].len;
        if (name.len > prefix && sv_starts_with(name, variance[i]) && isupper((unsigned char)name.ptr[prefix])) {
            name = sv_tail(name, prefix);
        }
    }
    strlist_push(output, name);
}

void cs_lsp_method_type_params(StrView signature, StrView name, StrList* output) {
    Str needle = STR_INIT;
    str_append(&needle, name);
    str_append_cstr(&needle, "<");
    size_t position = sv_find(signature, str_view(&needle), 0);
    str_free(&needle);
    if (position == SV_NPOS) return;

    Str parameter = STR_INIT;
    int depth = 0;
    for (size_t i = position + name.len + 1; i < signature.len; ++i) {
        char ch = signature.ptr[i];
        if (ch == '<') ++depth;
        if (ch == '>') {
            if (!depth) break;
            --depth;
        }
        if (ch == ',' && depth == 0) {
            append_parameter(output, str_view(&parameter));
            str_truncate(&parameter, 0);
        } else if (!isspace((unsigned char)ch)) {
            str_append_n(&parameter, &ch, 1);
        }
    }
    if (parameter.len) append_parameter(output, str_view(&parameter));
    str_free(&parameter);
}

bool cs_lsp_extension_receiver(StrView parameters, bool from_bcl, StrView* receiver) {
    size_t qualifier = sv_find(parameters, SV_LIT("this "), 0);
    if (!from_bcl && qualifier == SV_NPOS) return false;
    size_t start = qualifier == SV_NPOS ? 1 : qualifier + 5;
    if (start > parameters.len) return false;

    size_t end = start;
    int depth = 0;
    for (; end < parameters.len; ++end) {
        char ch = parameters.ptr[end];
        if (!from_bcl) {
            if (ch == ',' || ch == ')') break;
        } else {
            if (ch == '<' || ch == '(' || ch == '[') ++depth;
            if (ch == '>' || ch == ')' || ch == ']') {
                if (!depth) break;
                --depth;
            }
            if (ch == ',' && !depth) break;
        }
    }
    *receiver = sv_sub(parameters, start, end - start);
    for (size_t i = receiver->len; i > 0; --i) {
        if (receiver->ptr[i - 1] == ' ') {
            receiver->len = i - 1;
            break;
        }
    }
    return true;
}

void cs_lsp_visible_namespaces(StrView namespace_name, const StrView* imports, size_t count, StrList* output) {
    StrMap seen;
    strmap_init(&seen, sizeof(bool));
    for (size_t i = 0; i < count; ++i) strmap_put(&seen, imports[i], NULL);
    for (;;) {
        strmap_put(&seen, namespace_name, NULL);
        if (!namespace_name.len) break;
        size_t dot = last_period(namespace_name);
        namespace_name.len = dot == SV_NPOS ? 0 : dot;
    }
    for (size_t i = 0; i < strmap_len(&seen); ++i) strlist_push(output, strmap_key_at(&seen, i));
    strlist_sort(output);
    strmap_free(&seen);
}

typedef const void* (*TypeLookup)(const void*, StrView);

static void copy_type(const CsLspTypeViewOps* ops, const void* node, const void* context, TypeLookup lookup,
                      CsLspTypeName* output) {
    CsLspTypeView type = ops->view(node);
    if (lookup && !type.arguments && !type.tuple_count) {
        const void* match = lookup(context, type.name);
        if (match) {
            CsLspTypeView replacement = ops->view(match);
            if (replacement.name.len || replacement.tuple_count) {
                copy_type(ops, match, NULL, NULL, output);
                for (size_t i = 0; i < type.rank_count; ++i) array_push(&output->ranks, type.ranks[i]);
                output->nullable |= type.nullable;
                output->pointer += type.pointer;
                return;
            }
        }
    }

    str_append(&output->name, type.name);
    output->nullable = type.nullable;
    output->pointer = type.pointer;
    for (size_t i = 0; i < type.rank_count; ++i) array_push(&output->ranks, type.ranks[i]);
    for (size_t i = 0; i < type.arguments; ++i) {
        CsLspTypeName child = {0};
        copy_type(ops, ops->child(node, false, i), context, lookup, &child);
        array_push(&output->args, child);
    }
    for (size_t i = 0; i < type.tuple_count; ++i) {
        CsLspTypeName child = {0};
        copy_type(ops, ops->child(node, true, i), context, lookup, &child);
        array_push(&output->tuple, child);
    }
    for (size_t i = 0; i < type.tuple_names; ++i) strlist_push(&output->tuple_names, ops->tuple_name(node, i));
}

void cs_lsp_substitute_type(const CsLspTypeViewOps* ops, const void* node, const void* context,
                            const void* (*lookup)(const void*, StrView), CsLspTypeName* output) {
    *output = (CsLspTypeName){0};
    copy_type(ops, node, context, lookup, output);
}

StrView cs_lsp_bcl_namespace(StrView normalized_name) {
    StrView prefix = normalized_name;
    for (;;) {
        size_t dot = last_period(prefix);
        if (dot == SV_NPOS) return (StrView){0};
        prefix.len = dot;
        if (cs_bcl_namespace_exists(prefix)) return prefix;
    }
}
