#include "objc_lsp_presentation.h"

#include "base/fs.h"
#include "base/map.h"
#include "base/sort.h"
#include "objc_lsp_doc.h"

const char *objc_decl_kind_word(ObjcCompletionDeclKind kind) {
    switch (kind) {
    case OBJC_COMPLETE_CLASS: return "class";
    case OBJC_COMPLETE_CATEGORY: return "category";
    case OBJC_COMPLETE_PROTOCOL: return "protocol";
    case OBJC_COMPLETE_METHOD: return "method";
    case OBJC_COMPLETE_PROPERTY: return "property";
    case OBJC_COMPLETE_IVAR: return "ivar";
    case OBJC_COMPLETE_FUNCTION: return "function";
    case OBJC_COMPLETE_STRUCT: return "struct";
    case OBJC_COMPLETE_ENUM: return "enum";
    case OBJC_COMPLETE_ENUM_CONST: return "constant";
    case OBJC_COMPLETE_TYPEDEF: return "typedef";
    case OBJC_COMPLETE_MACRO: return "macro";
    case OBJC_COMPLETE_VARIABLE: return "variable";
    case OBJC_COMPLETE_FIELD: return "field";
    }
    return "";
}

static bool class_like(ObjcCompletionDeclKind kind) {
    return kind == OBJC_COMPLETE_CLASS || kind == OBJC_COMPLETE_CATEGORY || kind == OBJC_COMPLETE_PROTOCOL;
}

static bool member(ObjcCompletionDeclKind kind) {
    return kind == OBJC_COMPLETE_METHOD || kind == OBJC_COMPLETE_PROPERTY || kind == OBJC_COMPLETE_IVAR;
}

static Str display_name(ObjcPresentationDecl decl) {
    Str name = str_from(decl.name);
    if (decl.kind == OBJC_COMPLETE_CATEGORY) {
        str_push(&name, '(');
        str_append(&name, decl.category);
        str_push(&name, ')');
    }
    return name;
}

static void append_qualified(Str *out, ObjcPresentationDecl decl) {
    if (decl.kind == OBJC_COMPLETE_METHOD) {
        str_append_cstr(out, decl.class_side ? "+[" : "-[");
        str_append(out, decl.container);
        str_push(out, ' ');
        str_append(out, decl.name);
        str_push(out, ']');
        return;
    }
    if (decl.container.len) {
        str_append(out, decl.container);
        str_push(out, '.');
    }
    str_append(out, decl.name);
}

static void append_hover(Str *out, ObjcPresentationDecl decl) {
    str_append_cstr(out, "```objc\n");
    if (class_like(decl.kind) && !sv_starts_with(decl.signature, SV_LIT("@"))) {
        str_append_cstr(out, "@interface ");
        str_append(out, decl.name);
    } else {
        str_append(out, decl.signature);
    }
    str_append_cstr(out, "\n```");
    if (member(decl.kind)) {
        str_appendf(out, "\n\n%s of `", objc_decl_kind_word(decl.kind));
        str_append(out, decl.container);
        str_push(out, '`');
        if (decl.category.len) {
            str_append_cstr(out, " (");
            str_append(out, decl.category);
            str_push(out, ')');
        }
    } else if (decl.kind == OBJC_COMPLETE_ENUM_CONST || decl.kind == OBJC_COMPLETE_FIELD) {
        str_append_cstr(out, "\n\nin `");
        str_append(out, decl.container);
        str_push(out, '`');
    }
    Str doc = objc_doc_markdown(decl.doc);
    if (doc.len) {
        str_append_cstr(out, "\n\n");
        str_append(out, str_view(&doc));
    }
    str_free(&doc);
    if (decl.path.len) {
        str_append_cstr(out, "\n\n*");
        str_append(out, path_basename(decl.path));
        str_appendf(out, ":%d*", decl.selection.line + 1);
    }
}

Str objc_hover_text(const ObjcNavTarget *target, ObjcPresentationReader read) {
    Str out = STR_INIT;
    if (target->kind == OBJC_NAV_LOCAL) {
        const ObjcLocal *local = target->local;
        Str declaration = str_from(str_view(&local->type));
        if (declaration.len && declaration.ptr[declaration.len - 1] != '*') str_push(&declaration, ' ');
        str_append(&declaration, local->name);
        str_append_cstr(&out, "```objc\n");
        str_append(&out, objc_trim_whitespace(str_view(&declaration)));
        str_append_cstr(&out, "\n```\n\nlocal variable");
        str_free(&declaration);
    } else if (target->hits.len) {
        ObjcPresentationDecl best = {0};
        for (size_t i = 0; i < target->hits.len; ++i) {
            const ObjcNavHit *hit = &target->hits.items[i];
            const ObjcPresentationDecl decl = read(hit->declaration, str_view(&hit->location.path));
            if (i == 0 || decl.doc.len) best = decl;
            if (decl.doc.len) break;
        }
        append_hover(&out, best);
    }
    return out;
}

ObjcOutlineLine objc_outline_line(ObjcPresentationDecl decl) {
    ObjcOutlineLine line = {
        .kind = objc_decl_kind_word(decl.kind), .name = display_name(decl),
        .summary = objc_doc_first_sentence(decl.doc), .signature = decl.signature,
        .line = decl.selection.line, .depth = decl.depth,
    };
    append_qualified(&line.qualified, decl);
    return line;
}

void objc_outline_line_free(ObjcOutlineLine *line) {
    str_free(&line->name);
    str_free(&line->qualified);
    str_free(&line->summary);
}

static int symbol_kind(ObjcCompletionDeclKind kind) {
    switch (kind) {
    case OBJC_COMPLETE_CLASS:
    case OBJC_COMPLETE_CATEGORY: return 5;  // Class
    case OBJC_COMPLETE_METHOD: return 6;
    case OBJC_COMPLETE_PROPERTY: return 7;
    case OBJC_COMPLETE_IVAR:
    case OBJC_COMPLETE_FIELD: return 8;
    case OBJC_COMPLETE_ENUM: return 10;
    case OBJC_COMPLETE_PROTOCOL: return 11;  // Interface
    case OBJC_COMPLETE_FUNCTION: return 12;
    case OBJC_COMPLETE_MACRO: return 14;  // Constant
    case OBJC_COMPLETE_ENUM_CONST: return 22;
    case OBJC_COMPLETE_STRUCT: return 23;
    case OBJC_COMPLETE_TYPEDEF: return 26;  // TypeParameter
    default: return 13;  // Variable
    }
}

static bool position_le(int line, int col, int other_line, int other_col) {
    return line < other_line || (line == other_line && col <= other_col);
}

void objc_symbols_init(ObjcSymbols *symbols) {
    *symbols = (ObjcSymbols){.container = -1, .owner = -1};
}

void objc_symbols_add(ObjcSymbols *symbols, ObjcPresentationDecl decl) {
    if (decl.kind == OBJC_COMPLETE_MACRO) return;
    ObjcSymbol symbol = {.name = display_name(decl), .kind = symbol_kind(decl.kind), .parent = -1,
                         .range = decl.range, .selection = decl.selection};
    if (decl.kind == OBJC_COMPLETE_METHOD) str_insert(&symbol.name, 0, decl.class_side ? SV_LIT("+") : SV_LIT("-"));
    if (member(decl.kind) || decl.kind == OBJC_COMPLETE_VARIABLE) {
        symbol.detail = str_from(decl.type);
    } else if (decl.kind == OBJC_COMPLETE_CLASS) {
        if (decl.definition) {
            symbol.detail = str_from_cstr("implementation");
        } else if (decl.super_name.len) {
            symbol.detail = str_from_cstr(": ");
            str_append(&symbol.detail, decl.super_name);
        }
    }

    if (class_like(decl.kind)) {
        symbols->container = (int)symbols->items.len;
        symbols->owner = -1;
    } else if (decl.kind == OBJC_COMPLETE_ENUM || decl.kind == OBJC_COMPLETE_STRUCT) {
        symbols->owner = (int)symbols->items.len;
    }
    if ((decl.kind == OBJC_COMPLETE_ENUM_CONST || decl.kind == OBJC_COMPLETE_FIELD) && symbols->owner >= 0) {
        symbol.parent = symbols->owner;
    } else if (symbols->container >= 0 && member(decl.kind)) {
        const ObjcNavRange parent = symbols->items.items[symbols->container].range;
        if (position_le(parent.line, parent.col, decl.selection.line, decl.selection.col) &&
            position_le(decl.selection.line, decl.selection.col, parent.end_line, parent.end_col))
            symbol.parent = symbols->container;
    }
    array_push(&symbols->items, symbol);
}

void objc_symbols_free(ObjcSymbols *symbols) {
    for (size_t i = 0; i < symbols->items.len; ++i) {
        str_free(&symbols->items.items[i].name);
        str_free(&symbols->items.items[i].detail);
    }
    array_free(&symbols->items);
}

typedef struct DocHit {
    ObjcPresentationDecl decl;
    Str path;
} DocHit;

typedef struct DocSearch {
    ARRAY(DocHit) hits;
    StrView member, keyword;
    int side;
    bool qualified, exclude_members;
} DocSearch;

static void collect_doc(ObjcPresentationDecl decl, void *context) {
    DocSearch *search = context;
    if (search->exclude_members && member(decl.kind)) return;
    if (search->qualified && !sv_eq(decl.name, search->member) && !sv_eq(decl.name, search->keyword)) return;
    if ((search->side == 1 && decl.class_side) || (search->side == 2 && !decl.class_side)) return;
    DocHit hit = {decl, str_from(decl.path)};
    hit.decl.path = str_view(&hit.path);
    array_push(&search->hits, hit);
}

static int doc_order(const void *a, const void *b, void *context) {
    (void)context;
    const DocHit *left = a, *right = b;
    const int lhs = (!left->decl.doc.len ? 2 : 0) + (int)left->decl.definition;
    const int rhs = (!right->decl.doc.len ? 2 : 0) + (int)right->decl.definition;
    return lhs - rhs;
}

typedef struct MembersDoc {
    Str lines;
    StrMap seen;
    size_t count;
} MembersDoc;

static void collect_member_doc(ObjcPresentationDecl decl, void *context) {
    MembersDoc *members = context;
    if (decl.kind != OBJC_COMPLETE_PROPERTY && decl.kind != OBJC_COMPLETE_METHOD) return;
    Str label = str_from_cstr(decl.class_side ? "+ " : decl.kind == OBJC_COMPLETE_METHOD ? "- " : "");
    str_append(&label, decl.name);
    bool added;
    strmap_put(&members->seen, str_view(&label), &added);
    if (added && ++members->count <= 400) {
        str_append_cstr(&members->lines, "- `");
        str_append(&members->lines, str_view(&label));
        str_push(&members->lines, '`');
        Str summary = objc_doc_first_sentence(decl.doc);
        if (summary.len) {
            str_append_cstr(&members->lines, " — ");
            str_append(&members->lines, str_view(&summary));
        }
        str_push(&members->lines, '\n');
        str_free(&summary);
    }
    str_free(&label);
}

static void append_members(Str *out, ObjcDocLookup lookup, StrView name) {
    MembersDoc members = {0};
    strmap_init(&members.seen, sizeof(bool));
    lookup.members(lookup.context, name, false, collect_member_doc, &members);
    if (members.count > 400) str_appendf(&members.lines, "- ... (%zu more)\n", members.count - 400);
    if (members.lines.len) {
        str_append_cstr(out, "\n\n**Members**\n\n");
        str_append(out, str_view(&members.lines));
    }
    strmap_free(&members.seen);
    str_free(&members.lines);
}

Str objc_documentation(StrView query, ObjcDocLookup lookup) {
    StrView name = objc_trim_whitespace(query);
    StrView cls = {0}, item = {0};
    int side = 0;
    if ((sv_starts_with(name, SV_LIT("-[")) || sv_starts_with(name, SV_LIT("+["))) && sv_ends_with(name, SV_LIT("]"))) {
        side = name.ptr[0] == '-' ? 1 : 2;
        const StrView inner = objc_trim_whitespace(sv_sub(name, 2, name.len - 3));
        const size_t space = sv_find_char(inner, ' ', 0);
        if (space != SV_NPOS) {
            cls = sv_sub(inner, 0, space);
            item = objc_trim_whitespace(sv_tail(inner, space + 1));
        }
    } else {
        const size_t space = sv_find_char(name, ' ', 0);
        const size_t dot = sv_find_char(name, '.', 0);
        if (space != SV_NPOS) {
            cls = sv_sub(name, 0, space);
            item = objc_trim_whitespace(sv_tail(name, space + 1));
        } else if (dot != SV_NPOS && dot > 0) {
            cls = sv_sub(name, 0, dot);
            item = sv_tail(name, dot + 1);
        }
    }

    DocSearch search = {0};
    if (cls.len) {
        Str keyword = str_from(item);
        str_push(&keyword, ':');
        search.qualified = true;
        search.side = side;
        search.member = item;
        search.keyword = str_view(&keyword);
        lookup.members(lookup.context, cls, true, collect_doc, &search);
        str_free(&keyword);
    } else {
        search.exclude_members = true;
        lookup.named(lookup.context, name, collect_doc, &search);
        search.exclude_members = false;
        if (!search.hits.len) lookup.named(lookup.context, name, collect_doc, &search);
        if (!search.hits.len && !sv_ends_with(name, SV_LIT(":"))) {
            Str keyword = str_from(name);
            str_push(&keyword, ':');
            lookup.named(lookup.context, str_view(&keyword), collect_doc, &search);
            str_free(&keyword);
        }
    }

    sort_stable(search.hits.items, search.hits.len, sizeof(*search.hits.items), doc_order, NULL);
    StrMap shown;
    strmap_init(&shown, sizeof(bool));
    Str out = STR_INIT, key = STR_INIT;
    for (size_t i = 0; i < search.hits.len && strmap_len(&shown) < 12; ++i) {
        const DocHit *hit = &search.hits.items[i];
        const ObjcPresentationDecl decl = hit->decl;
        str_clear(&key);
        str_appendf(&key, "%s|", objc_decl_kind_word(decl.kind));
        append_qualified(&key, decl);
        if (decl.kind == OBJC_COMPLETE_CATEGORY) {
            str_push(&key, '|');
            str_append(&key, decl.category);
        }
        if (decl.kind == OBJC_COMPLETE_FUNCTION || decl.kind == OBJC_COMPLETE_VARIABLE) {
            str_push(&key, '|');
            str_append(&key, decl.signature);
        }
        bool added;
        strmap_put(&shown, str_view(&key), &added);
        if (!added) continue;
        if (out.len) str_append_cstr(&out, "\n\n---\n\n");
        append_hover(&out, decl);
        if (decl.kind == OBJC_COMPLETE_CLASS || decl.kind == OBJC_COMPLETE_PROTOCOL) append_members(&out, lookup, decl.name);
    }
    for (size_t i = 0; i < search.hits.len; ++i) str_free(&search.hits.items[i].path);
    array_free(&search.hits);
    strmap_free(&shown);
    str_free(&key);
    while (out.len && out.ptr[out.len - 1] == '\n') str_truncate(&out, out.len - 1);
    return out;
}
