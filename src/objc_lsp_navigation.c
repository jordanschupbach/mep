#include "objc_lsp_navigation.h"

#include "base/map.h"
#include "base/sort.h"

static const ObjcToken *at(ObjcExpr expr, int index) {
    if (index < 0 || (size_t)index >= expr.lex->significant.len) return NULL;
    return &expr.lex->tokens.items[expr.lex->significant.items[index]];
}

static ObjcNavRange token_range(const ObjcToken *token) {
    return (ObjcNavRange){token->line, token->col, token->end_line, token->end_col};
}

void objc_nav_target_free(ObjcNavTarget *target) {
    for (size_t i = 0; i < target->hits.len; ++i) str_free(&target->hits.items[i].location.path);
    array_free(&target->hits);
    str_free(&target->name);
    str_free(&target->class_name);
}

ObjcNavLocations objc_nav_definitions(ObjcExpr expr, ObjcNavLookup lookup, int token) {
    ObjcNavLocations out = ARRAY_INIT;
    if (!at(expr, token)) return out;
    ObjcNavTarget target = lookup.resolve(lookup.context, token, true);
    if (target.kind == OBJC_NAV_LOCAL) {
        const ObjcLocal *local = target.local;
        const ObjcNavLocation location = {.range = {
            local->line, local->col, local->line, local->col + (int)local->name.len,
        }};
        array_push(&out, location);
    } else {
        StrMap seen;
        strmap_init(&seen, sizeof(bool));
        Str key = STR_INIT;
        for (size_t i = 0; i < target.hits.len; ++i) {
            ObjcNavHit *hit = &target.hits.items[i];
            if (hit->builtin) continue;
            str_set(&key, str_view(&hit->location.path));
            str_appendf(&key, ":%d:%d", hit->location.range.line, hit->location.range.col);
            bool added;
            strmap_put(&seen, str_view(&key), &added);
            if (added) {
                array_push(&out, hit->location);
                str_init(&hit->location.path);
            }
        }
        str_free(&key);
        strmap_free(&seen);
    }
    objc_nav_target_free(&target);
    return out;
}

static bool member_target(const ObjcNavTarget *target) {
    return target->kind == OBJC_NAV_SELECTOR || target->kind == OBJC_NAV_MEMBER;
}

static bool same_target(const ObjcNavTarget *a, const ObjcNavTarget *b) {
    if (a->kind == OBJC_NAV_LOCAL || b->kind == OBJC_NAV_LOCAL) return a->local && a->local == b->local;
    const bool member = member_target(a);
    if (member != member_target(b) || !sv_eq(str_view(&a->name), str_view(&b->name))) return false;
    if (member && a->class_name.len && b->class_name.len &&
        !sv_eq(str_view(&a->class_name), str_view(&b->class_name))) {
        // Different receiver classes can share the same declaring method.
        for (size_t i = 0; i < a->hits.len; ++i) {
            for (size_t j = 0; j < b->hits.len; ++j) {
                if (a->hits.items[i].declaration == b->hits.items[j].declaration) return true;
            }
        }
        return false;
    }
    return true;
}

ObjcNavReferences objc_nav_references(ObjcExpr expr, ObjcNavLookup lookup, int token) {
    ObjcNavReferences out = ARRAY_INIT;
    const ObjcToken *start = at(expr, token);
    if (!start || start->kind != OBJC_TOKEN_IDENT) return out;
    const StrView name = objc_expr_token_text(expr, token);
    ObjcNavTarget target = lookup.resolve(lookup.context, token, false);
    if (target.kind != OBJC_NAV_NONE) {
        const int end = target.kind == OBJC_NAV_LOCAL ? target.local->scope_end : (int)expr.lex->significant.len - 1;
        for (int i = 0; i <= end; ++i) {
            const ObjcToken *current = at(expr, i);
            if (!current) break;
            if (current->kind != OBJC_TOKEN_IDENT || !sv_eq(name, objc_expr_token_text(expr, i))) continue;
            if (i != token) {
                ObjcNavTarget other = lookup.resolve(lookup.context, i, false);
                const bool matches = same_target(&target, &other);
                objc_nav_target_free(&other);
                if (!matches) continue;
            }
            const bool declaration = target.kind == OBJC_NAV_LOCAL ?
                current->line == target.local->line && current->col == target.local->col :
                lookup.is_declaration(lookup.context, current->line, current->col);
            const ObjcNavReference reference = {token_range(current), declaration};
            array_push(&out, reference);
        }
    }
    objc_nav_target_free(&target);
    return out;
}

ObjcNavRename objc_nav_prepare_rename(ObjcExpr expr, ObjcNavLookup lookup, int token) {
    ObjcNavRename out = {0};
    const ObjcToken *item = at(expr, token);
    if (!item || item->kind != OBJC_TOKEN_IDENT) return out;
    const StrView text = objc_expr_token_text(expr, token);
    if (objc_is_reserved(text) || objc_is_completion_keyword(text)) return out;
    ObjcNavTarget target = lookup.resolve(lookup.context, token, false);
    bool allowed = target.kind == OBJC_NAV_LOCAL || (target.kind != OBJC_NAV_NONE && target.hits.len);
    if (allowed && target.kind != OBJC_NAV_LOCAL) {
        for (size_t i = 0; i < target.hits.len; ++i) {
            if (target.hits.items[i].builtin) {
                allowed = false;
                break;
            }
        }
    }
    if (allowed) out = (ObjcNavRename){true, token_range(item), text};
    objc_nav_target_free(&target);
    return out;
}

static bool valid_name(StrView name) {
    if (!name.len || !objc_ident_start((unsigned char)name.ptr[0])) return false;
    for (size_t i = 1; i < name.len; ++i) {
        if (!objc_ident_char((unsigned char)name.ptr[i])) return false;
    }
    return !objc_is_reserved(name);
}

ObjcNavReferences objc_nav_rename(ObjcExpr expr, ObjcNavLookup lookup, int token, StrView name, Str *error) {
    if (!objc_nav_prepare_rename(expr, lookup, token).found) {
        str_set(error, SV_LIT("nothing to rename here"));
        return (ObjcNavReferences){0};
    }
    if (!valid_name(name)) {
        str_set(error, SV_LIT("`"));
        str_append(error, name);
        str_append_cstr(error, "` is not a valid identifier");
        return (ObjcNavReferences){0};
    }
    return objc_nav_references(expr, lookup, token);
}

void objc_nav_locations_free(ObjcNavLocations *locations) {
    for (size_t i = 0; i < locations->len; ++i) str_free(&locations->items[i].path);
    array_free(locations);
}

void objc_nav_references_free(ObjcNavReferences *references) {
    array_free(references);
}

static bool position_le(int line, int col, int other_line, int other_col) {
    return line < other_line || (line == other_line && col <= other_col);
}

typedef struct MethodHeader {
    ObjcResolveDecl match;
    const ObjcToken *token;
    StrView name;
    bool followed_by_colon;
    bool (*has_selector_part)(const void *decl, StrView name);
} MethodHeader;

static bool check_method_header(ObjcResolveDecl decl, void *context) {
    MethodHeader *header = context;
    const ObjcToken *token = header->token;
    if (decl.kind != OBJC_COMPLETE_METHOD ||
        !position_le(decl.extent.line, decl.extent.col, token->line, token->col) ||
        !position_le(token->line, token->col, decl.extent.end_line, decl.extent.end_col)) return true;
    if ((decl.range.line == token->line && decl.range.col == token->col) ||
        (header->followed_by_colon && header->has_selector_part(decl.identity, header->name))) {
        header->match = decl;
        return false;
    }
    return true;
}

static unsigned kind_bit(ObjcCompletionDeclKind kind) {
    return 1u << (unsigned)kind;
}

typedef struct ResolveSearch {
    ObjcNavTarget *target;
    StrView name, container;
    unsigned kinds;
    int class_side;  // -1 accepts both.
    bool first_only, deduplicate, locations;
    const void *exclude;
    ObjcResolveDecl first;
} ResolveSearch;

static bool collect_match(ObjcResolveDecl decl, void *context) {
    ResolveSearch *search = context;
    if (search->first_only && search->first.identity) return false;
    if (!(search->kinds & kind_bit(decl.kind)) || !sv_eq(decl.name, search->name) ||
        (search->container.ptr && !sv_eq(decl.container, search->container)) ||
        (search->class_side >= 0 && decl.class_side != (search->class_side != 0)) ||
        decl.identity == search->exclude) return true;
    if (search->deduplicate) {
        for (size_t i = 0; i < search->target->hits.len; ++i) {
            if (search->target->hits.items[i].declaration == decl.identity) return true;
        }
    }
    ObjcNavHit hit = {
        .declaration = decl.identity,
        .builtin = decl.builtin && !search->first_only,
        .rank = decl.kind == OBJC_COMPLETE_CLASS && !decl.definition ? 0 :
                decl.kind == OBJC_COMPLETE_CATEGORY ? 2 : 1,
    };
    if (search->locations) {
        hit.location.path = str_from(decl.path);
        hit.location.range = decl.range;
    }
    array_push(&search->target->hits, hit);
    if (!search->first.identity) {
        search->first = decl;
        search->first.path = (StrView){0};
    }
    return !search->first_only;
}

static void collect_named(ObjcResolveIndex index, ResolveSearch *search) {
    index.named(index.context, search->name, collect_match, search);
}

static ObjcResolveDecl find_member(ObjcResolveIndex index, ObjcNavTarget *target, StrView cls, StrView name,
                                   ObjcCompletionDeclKind kind, bool class_side, bool locations) {
    ResolveSearch search = {.target = target, .name = name, .kinds = kind_bit(kind),
                            .class_side = kind == OBJC_COMPLETE_METHOD ? (int)class_side : -1,
                            .first_only = true, .locations = locations};
    index.members(index.context, cls, collect_match, &search);
    return search.first;
}

static void resolve_header(ObjcResolveIndex index, ObjcNavTarget *target, ObjcResolveDecl method, bool locations) {
    target->kind = OBJC_NAV_SELECTOR;
    str_set(&target->name, method.name);
    target->class_name = str_from(method.container);
    ResolveSearch search = {
        .target = target, .name = method.name, .kinds = kind_bit(OBJC_COMPLETE_METHOD),
        .class_side = (int)method.class_side, .locations = locations,
    };
    index.members(index.context, method.container, collect_match, &search);
    search.container = method.container;
    search.deduplicate = true;
    collect_named(index, &search);
}

static bool resolve_message(ObjcExpr expr, ObjcTypeLookup types, ObjcResolveIndex index,
                            ObjcNavTarget *target, int token, bool locations) {
    const ObjcMessagePosition message = objc_message_position(expr, token + 1);
    if (message.receiver_end < 0 || token <= message.receiver_end) return false;
    const int close = objc_expr_partner(expr, message.open);
    const int limit = close > token ? close : (int)expr.lex->significant.len;
    ObjcSelectorParts parts = objc_selector_parts(expr, message.receiver_end, limit);
    bool selected = false;
    for (size_t i = 0; i < parts.len; ++i) {
        if (parts.items[i] == token) selected = true;
    }
    if (!selected) {
        array_free(&parts);
        return false;
    }

    const bool keyword = objc_expr_token_is(expr, parts.items[0] + 1, ":");
    target->kind = OBJC_NAV_SELECTOR;
    str_clear(&target->name);
    for (size_t i = 0; i < parts.len; ++i) {
        const StrView part = objc_expr_token_text(expr, parts.items[i]);
        if (!sv_eq_cstr(part, ":")) str_append(&target->name, part);
        if (keyword || parts.len != 1) str_push(&target->name, ':');
    }
    array_free(&parts);

    ObjcType receiver = objc_type_of_end(expr, types, message.receiver_end, 0);
    target->class_name = receiver.class_name;
    str_init(&receiver.class_name);
    const StrView cls = str_view(&target->class_name), name = str_view(&target->name);
    if (cls.len) {
        ObjcResolveDecl method = find_member(index, target, cls, name, OBJC_COMPLETE_METHOD, receiver.is_class, locations);
        if (!method.identity && receiver.is_class)
            method = find_member(index, target, cls, name, OBJC_COMPLETE_METHOD, false, locations);
        if (!method.identity && !keyword)
            method = find_member(index, target, cls, name, OBJC_COMPLETE_PROPERTY, receiver.is_class, locations);
        if (method.identity) {
            ResolveSearch search = {.target = target, .name = method.name, .container = method.container,
                                    .kinds = kind_bit(method.kind), .class_side = (int)method.class_side,
                                    .exclude = method.identity, .locations = locations};
            collect_named(index, &search);
        }
    }
    objc_type_free(&receiver);
    if (!target->hits.len) {
        const unsigned kinds = kind_bit(OBJC_COMPLETE_METHOD) | (keyword ? 0 : kind_bit(OBJC_COMPLETE_PROPERTY));
        ResolveSearch search = {.target = target, .name = name, .kinds = kinds, .class_side = -1, .locations = locations};
        collect_named(index, &search);
    }
    return true;
}

static void resolve_member(ObjcExpr expr, ObjcTypeLookup types, ObjcResolveIndex index, ObjcNavTarget *target,
                           int token, bool locations) {
    ObjcType base = objc_type_of_end(expr, types, token - 2, 0);
    target->kind = OBJC_NAV_MEMBER;
    target->class_name = base.class_name;
    str_init(&base.class_name);
    const StrView cls = str_view(&target->class_name), name = str_view(&target->name);
    if (cls.len) {
        static const ObjcCompletionDeclKind kinds[] = {OBJC_COMPLETE_PROPERTY, OBJC_COMPLETE_METHOD, OBJC_COMPLETE_IVAR};
        for (size_t i = 0; i < sizeof(kinds) / sizeof(*kinds); ++i) {
            if (find_member(index, target, cls, name, kinds[i], base.is_class, locations).identity) break;
        }
    }
    if (!target->hits.len) {
        const unsigned kinds = kind_bit(OBJC_COMPLETE_FIELD) | (cls.len ? 0 : kind_bit(OBJC_COMPLETE_PROPERTY));
        ResolveSearch search = {.target = target, .name = name, .kinds = kinds, .class_side = -1, .locations = locations};
        collect_named(index, &search);
    }
    objc_type_free(&base);
}

static int global_order(const void *a, const void *b, void *context) {
    (void)context;
    const ObjcNavHit *left = a, *right = b;
    return left->rank - right->rank;
}

ObjcNavTarget objc_resolve_target(ObjcExpr expr, ObjcTypeLookup types, ObjcResolveIndex index, int token, bool locations) {
    ObjcNavTarget target = {0};
    const ObjcToken *item = at(expr, token);
    if (!item || item->kind != OBJC_TOKEN_IDENT) return target;
    const StrView name = objc_expr_token_text(expr, token);
    target.name = str_from(name);
    MethodHeader header = {.token = item, .name = name, .followed_by_colon = objc_expr_token_is(expr, token + 1, ":"),
                           .has_selector_part = index.has_selector_part};
    index.document(index.context, check_method_header, &header);
    if (header.match.identity) {
        resolve_header(index, &target, header.match, locations);
        return target;
    }
    if (resolve_message(expr, types, index, &target, token, locations)) return target;
    if (token >= 2 && (objc_expr_token_is(expr, token - 1, ".") || objc_expr_token_is(expr, token - 1, "->"))) {
        resolve_member(expr, types, index, &target, token, locations);
        return target;
    }

    target.local = objc_local_at(index.locals, name, token);
    if (target.local) {
        target.kind = OBJC_NAV_LOCAL;
        return target;
    }
    const StrView cls = index.enclosing_class(index.context, item->line, item->col);
    if (cls.len && (find_member(index, &target, cls, name, OBJC_COMPLETE_IVAR, false, locations).identity ||
                    find_member(index, &target, cls, name, OBJC_COMPLETE_PROPERTY, false, locations).identity)) {
        target.kind = OBJC_NAV_MEMBER;
        target.class_name = str_from(cls);
        return target;
    }

    target.kind = OBJC_NAV_GLOBAL;
    ResolveSearch search = {
        .target = &target, .name = name, .class_side = -1, .locations = locations,
        .kinds = ~(kind_bit(OBJC_COMPLETE_METHOD) | kind_bit(OBJC_COMPLETE_PROPERTY) | kind_bit(OBJC_COMPLETE_IVAR)),
    };
    collect_named(index, &search);
    sort_stable(target.hits.items, target.hits.len, sizeof(*target.hits.items), global_order, NULL);
    return target;
}
