#include "pascal_lsp_resolve.h"
#include "pascal_lsp_doc.h"

#include <ctype.h>

static const PascalDeclaration *resolve_decl(PascalResolveRef ref) {
    return &ref.file->declarations->items[ref.index];
}

static StrView last_segment(StrView name) {
    const size_t dot = sv_rfind_char(name, '.');
    return dot == SV_NPOS ? name : sv_tail(name, dot + 1);
}

static bool lower_prefix(StrView text, StrView prefix) {
    if (text.len < prefix.len) return false;
    for (size_t i = 0; i < prefix.len; ++i) {
        if (tolower((unsigned char)text.ptr[i]) != tolower((unsigned char)prefix.ptr[i])) return false;
    }
    return true;
}

static Str decl_key(const PascalDeclaration *decl) {
    Str key = str_from(str_view(&decl->container));
    if (key.len) str_push(&key, '.');
    str_append(&key, str_view(&decl->lname));
    return key;
}

static PascalResolveRef find_type(PascalResolveFiles files, StrView name, int depth) {
    PascalResolveRef alias = {0};
    if (!name.len || depth > 8) return alias;
    name = last_segment(name);
    for (size_t f = 0; f < files.len; ++f) {
        const PascalResolveFile *file = files.items[f];
        const PascalDeclMatches *matches = pascal_decl_index_named(file->index, name);
        if (!matches) continue;
        for (size_t i = 0; i < matches->len; ++i) {
            const PascalResolveRef ref = {file, matches->items[i]};
            const PascalDeclKind kind = resolve_decl(ref)->kind;
            if (!pascal_decl_is_type(kind)) continue;
            if (kind != PASCAL_DECL_TYPE) return ref;
            if (!alias.file) alias = ref;
        }
    }
    if (alias.file) {
        const StrView type = str_view(&resolve_decl(alias)->type);
        Str target = pascal_decl_nominal_name(type);
        if (target.len && target.ptr[0] != '^' && !sv_eq(str_view(&target), name) &&
            !lower_prefix(type, SV_LIT("array"))) {
            const PascalResolveRef ref = find_type(files, str_view(&target), depth + 1);
            if (ref.file) alias = ref;
        }
        str_free(&target);
    }
    return alias;
}

PascalResolveRef pascal_resolve_type(PascalResolveFiles files, StrView name) {
    return find_type(files, name, 0);
}

static StrView expand_type(PascalResolveFiles files, StrView type, int depth) {
    if (depth > 8) return type;
    Str name = pascal_decl_nominal_name(type);
    if (!name.len || name.ptr[0] == '^' || lower_prefix(sv_trim(type), SV_LIT("array"))) {
        str_free(&name);
        return type;
    }
    for (size_t f = 0; f < files.len; ++f) {
        const PascalResolveFile *file = files.items[f];
        const PascalDeclMatches *matches = pascal_decl_index_named(file->index, str_view(&name));
        if (!matches) continue;
        for (size_t i = 0; i < matches->len; ++i) {
            const PascalResolveRef ref = {file, matches->items[i]};
            const PascalDeclaration *decl = resolve_decl(ref);
            if (decl->kind != PASCAL_DECL_TYPE || !decl->type.len) continue;
            const StrView next = str_view(&decl->type);
            Str target = pascal_decl_nominal_name(next);
            const bool same = sv_eq(str_view(&target), str_view(&name));
            str_free(&target);
            if (!same) {
                str_free(&name);
                return expand_type(files, next, depth + 1);
            }
        }
    }
    str_free(&name);
    return type;
}

StrView pascal_resolve_expand_type(PascalResolveFiles files, StrView type) {
    return expand_type(files, type, 0);
}

static void collect_members(PascalResolveFiles files, StrView key, StrView root, StrMap *names, PascalResolveRefs *out) {
    for (size_t f = 0; f < files.len; ++f) {
        const PascalResolveFile *file = files.items[f];
        const PascalDeclMatches *matches = pascal_decl_index_members(file->index, key);
        if (!matches) continue;
        for (size_t i = 0; i < matches->len; ++i) {
            const PascalResolveRef ref = {file, matches->items[i]};
            const PascalDeclaration *decl = resolve_decl(ref);
            if (decl->impl) continue;
            Str id = str_from(str_view(&decl->lname));
            str_appendf(&id, "/%zu", decl->params.len);
            bool added;
            strmap_put(names, str_view(&id), &added);
            str_free(&id);
            if (added || sv_eq(key, root)) array_push(out, ref);
        }
    }
}

static void queue_ancestors(PascalResolveFiles files, StrView key, StrList *queue) {
    const StrView bare = last_segment(key);
    const PascalResolveRef type = pascal_resolve_type(files, bare);
    if (!type.file) return;
    const PascalDeclaration *decl = resolve_decl(type);
    bool class_parent = false;
    for (size_t i = 0; i < decl->parents.len; ++i) {
        Str name = pascal_decl_nominal_name(str_view(&decl->parents.items[i]));
        const PascalResolveRef parent = pascal_resolve_type(files, str_view(&name));
        str_free(&name);
        if (!parent.file) continue;
        const PascalDeclaration *base = resolve_decl(parent);
        if (base->kind == PASCAL_DECL_CLASS || base->kind == PASCAL_DECL_OBJECT) class_parent = true;
        Str parent_key = decl_key(base);
        array_push(queue, parent_key);
    }
    if (decl->kind == PASCAL_DECL_CLASS && !class_parent && !sv_eq_cstr(bare, "tobject")) {
        strlist_push_cstr(queue, "tobject");
    }
    if (decl->kind == PASCAL_DECL_HELPER && decl->helper_for.len) strlist_push(queue, str_view(&decl->helper_for));
}

static void collect_helpers(PascalResolveFiles files, StrView bare, PascalResolveRefs *out) {
    for (size_t f = 0; f < files.len; ++f) {
        const PascalResolveFile *file = files.items[f];
        const PascalDeclMatches *top = pascal_decl_index_members(file->index, SV_LIT(""));
        if (!top) continue;
        for (size_t i = 0; i < top->len; ++i) {
            const PascalResolveRef ref = {file, top->items[i]};
            const PascalDeclaration *decl = resolve_decl(ref);
            if (decl->kind != PASCAL_DECL_HELPER || !sv_eq(str_view(&decl->helper_for), bare)) continue;
            Str key = decl_key(decl);
            const PascalDeclMatches *members = pascal_decl_index_members(file->index, str_view(&key));
            str_free(&key);
            if (!members) continue;
            for (size_t j = 0; j < members->len; ++j) {
                const PascalResolveRef member = {file, members->items[j]};
                if (!resolve_decl(member)->impl) array_push(out, member);
            }
        }
    }
}

PascalResolveRefs pascal_resolve_members(PascalResolveFiles files, StrView key) {
    PascalResolveRefs out = {0};
    StrMap types, names;
    strmap_init(&types, 1);
    strmap_init(&names, 1);
    StrList queue = {0};
    strlist_push(&queue, key);
    for (size_t i = 0; i < queue.len; ++i) {
        const StrView current = str_view(&queue.items[i]);
        bool added;
        strmap_put(&types, current, &added);
        if (!added || strmap_len(&types) > 32) continue;
        collect_members(files, current, key, &names, &out);
        queue_ancestors(files, current, &queue);
    }
    collect_helpers(files, last_segment(key), &out);
    strlist_free(&queue);
    strmap_free(&types);
    strmap_free(&names);
    return out;
}

PascalResolveRefs pascal_resolve_unit_members(const PascalResolveFile *file) {
    PascalResolveRefs out = {0};
    const PascalDeclMatches *matches = pascal_decl_index_members(file->index, SV_LIT(""));
    if (!matches) return out;
    for (size_t i = 0; i < matches->len; ++i) {
        const PascalResolveRef ref = {file, matches->items[i]};
        const PascalDeclaration *decl = resolve_decl(ref);
        if (!decl->impl && decl->kind != PASCAL_DECL_UNIT && decl->kind != PASCAL_DECL_PROGRAM) array_push(&out, ref);
    }
    return out;
}

Str pascal_resolve_element_type(PascalResolveFiles files, StrView type) {
    type = pascal_resolve_expand_type(files, type);
    Str lower = STR_INIT;
    pascal_lower(type, &lower);
    const StrView text = str_view(&lower);
    const size_t of = sv_starts_with(text, SV_LIT("array")) ? sv_find(text, SV_LIT(" of "), 0) : SV_NPOS;
    if (of != SV_NPOS) {
        str_free(&lower);
        return str_from(sv_trim(sv_tail(type, of + 4)));
    }
    const bool string_type = sv_eq_cstr(text, "string") || sv_eq_cstr(text, "ansistring") ||
                             sv_eq_cstr(text, "unicodestring") || sv_eq_cstr(text, "shortstring") ||
                             sv_eq_cstr(text, "rawbytestring") || sv_eq_cstr(text, "utf8string");
    str_free(&lower);
    if (string_type) return str_from_cstr("Char");
    Str name = pascal_decl_nominal_name(type);
    const PascalResolveRef ref = pascal_resolve_type(files, str_view(&name));
    str_free(&name);
    Str result = STR_INIT;
    if (ref.file) {
        Str key = decl_key(resolve_decl(ref));
        PascalResolveRefs members = pascal_resolve_members(files, str_view(&key));
        str_free(&key);
        for (size_t i = 0; i < members.len; ++i) {
            const PascalDeclaration *member = resolve_decl(members.items[i]);
            if (member->kind == PASCAL_DECL_PROPERTY && member->has_params) {
                result = str_from(str_view(&member->type));
                break;
            }
        }
        array_free(&members);
    }
    return result;
}

static const char *const builtin_types[] = {
    "Integer", "Cardinal", "ShortInt", "SmallInt", "LongInt", "Int64", "Byte", "Word", "LongWord", "DWord",
    "QWord", "NativeInt", "NativeUInt", "PtrInt", "PtrUInt", "SizeInt", "SizeUInt", "Int8", "Int16", "Int32",
    "UInt8", "UInt16", "UInt32", "UInt64", "Real", "Single", "Double", "Extended", "Comp", "Currency",
    "Boolean", "ByteBool", "WordBool", "LongBool", "Char", "AnsiChar", "WideChar", "UnicodeChar", "String",
    "AnsiString", "WideString", "UnicodeString", "ShortString", "RawByteString", "UTF8String", "PChar",
    "PAnsiChar", "Pointer", "TClass", "Variant", "Text", "TextFile", "TBytes",
};

const char *const *pascal_resolve_builtin_types(size_t *count) {
    *count = sizeof(builtin_types) / sizeof(builtin_types[0]);
    return builtin_types;
}

static const PascalToken *at_token(const PascalResolveContext *ctx, int position) {
    return position >= 0 && (size_t)position < ctx->code->len
        ? &ctx->tokens->items[ctx->code->items[position]] : NULL;
}

static StrView at_text(const PascalResolveContext *ctx, int position) {
    const PascalToken *token = at_token(ctx, position);
    return token ? token->text : SV_LIT("");
}

static bool at_name(const PascalResolveContext *ctx, int position) {
    const PascalToken *token = at_token(ctx, position);
    return token && token->kind == PASCAL_IDENTIFIER;
}

static StrView identifier(const PascalResolveContext *ctx, int position) {
    if (!at_name(ctx, position)) return SV_LIT("");
    StrView name = at_text(ctx, position);
    if (name.len && name.ptr[0] == '&') name = sv_tail(name, 1);
    return name;
}

static bool word_at(const PascalResolveContext *ctx, int position, StrView name) {
    return sv_eq_ignore_ascii_case(identifier(ctx, position), name);
}

static PascalResolveRefs matching_members(PascalResolveRefs refs, StrView name) {
    size_t count = 0;
    for (size_t i = 0; i < refs.len; ++i) {
        const PascalResolveRef ref = refs.items[i];
        if (sv_eq_ignore_ascii_case(str_view(&resolve_decl(ref)->lname), name)) refs.items[count++] = ref;
    }
    refs.len = count;
    return refs;
}

PascalResolvedName pascal_resolve_name(const PascalResolveContext *ctx, int position) {
    PascalResolvedName result = {0};
    if (!at_token(ctx, position)) return result;
    const StrView ident = identifier(ctx, position);
    const size_t token = ctx->code->items[position];
    const PascalRoutineFrame *frame = pascal_decl_frame_at(ctx->frames, token);
    if (frame && frame->cls.len && sv_eq_ignore_ascii_case(ident, SV_LIT("self"))) {
        const PascalResolveRef type = pascal_resolve_type(ctx->files, str_view(&frame->cls));
        result.self = true;
        result.type = type.file ? str_view(&resolve_decl(type)->name) : str_view(&frame->cls);
        return result;
    }
    if (frame && frame->result.len && sv_eq_ignore_ascii_case(ident, SV_LIT("result"))) {
        result.self = true;
        result.type = str_view(&frame->result);
        return result;
    }
    Str lower = STR_INIT;
    pascal_lower(ident, &lower);
    const StrView name = str_view(&lower);
    result.local = pascal_decl_local_at(ctx->locals, token, name);
    if (result.local) {
        result.type = str_view(&result.local->type);
        str_free(&lower);
        return result;
    }
    if (frame && frame->cls.len) {
        result.declarations = matching_members(pascal_resolve_members(ctx->files, str_view(&frame->cls)), name);
        if (result.declarations.len) {
            str_free(&lower);
            return result;
        }
    }
    PascalResolveRefs nested = {0}, bodies = {0};
    for (size_t f = 0; f < ctx->files.len; ++f) {
        const PascalResolveFile *file = ctx->files.items[f];
        const PascalDeclMatches *matches = pascal_decl_index_named(file->index, name);
        if (!matches) continue;
        for (size_t i = 0; i < matches->len; ++i) {
            const PascalResolveRef ref = {file, matches->items[i]};
            const PascalDeclaration *decl = resolve_decl(ref);
            if (decl->impl) {
                if (!decl->container.len) array_push(&bodies, ref);
            } else if (!decl->container.len) {
                array_push(&result.declarations, ref);
            } else if (decl->kind == PASCAL_DECL_VALUE || pascal_decl_is_type(decl->kind)) {
                array_push(&nested, ref);
            }
        }
    }
    str_free(&lower);
    if (!result.declarations.len) {
        array_free(&result.declarations);
        if (nested.len) {
            result.declarations = nested;
            nested = (PascalResolveRefs){0};
        } else {
            result.declarations = bodies;
            bodies = (PascalResolveRefs){0};
        }
    }
    array_free(&nested);
    array_free(&bodies);
    return result;
}

bool pascal_resolve_accepts_arity(const PascalDeclaration *decl, int count) {
    if (!pascal_decl_is_routine(decl->kind)) return true;
    if (count < 0 || (size_t)count > decl->params.len) return false;
    size_t required = 0;
    for (size_t i = 0; i < decl->params.len; ++i) {
        if (!decl->params.items[i].default_value.len) ++required;
    }
    return (size_t)count >= required;
}

static PascalResolveRef best_overload(PascalResolveRefs refs, int count) {
    if (!refs.len) return (PascalResolveRef){0};
    if (count >= 0) {
        for (size_t i = 0; i < refs.len; ++i) {
            if (pascal_resolve_accepts_arity(resolve_decl(refs.items[i]), count)) return refs.items[i];
        }
    }
    return refs.items[0];
}

static PascalExpressionType expression(const PascalResolveContext *ctx, int position, int depth);

static PascalResolveRefs members_of_type(PascalResolveFiles files, const PascalExpressionType *type) {
    if (type->unit) return pascal_resolve_unit_members(type->unit);
    Str name = pascal_decl_nominal_name(str_view(&type->name));
    const PascalResolveRef type_ref = pascal_resolve_type(files, str_view(&name));
    str_free(&name);
    if (!type_ref.file) return (PascalResolveRefs){0};
    Str key = decl_key(resolve_decl(type_ref));
    PascalResolveRefs refs = pascal_resolve_members(files, str_view(&key));
    str_free(&key);
    return refs;
}

static PascalResolveRefs declarations_at(const PascalResolveContext *ctx, int position, int depth) {
    if (position >= 2 && sv_eq_cstr(at_text(ctx, position - 1), ".")) {
        PascalExpressionType receiver = expression(ctx, position - 2, depth);
        PascalResolveRefs refs = {0};
        if (receiver.name.len || receiver.unit) {
            refs = matching_members(members_of_type(ctx->files, &receiver), identifier(ctx, position));
        }
        str_free(&receiver.name);
        return refs;
    }
    return pascal_resolve_name(ctx, position).declarations;
}

PascalResolveRefs pascal_resolve_declarations_at(const PascalResolveContext *ctx, int position) {
    return declarations_at(ctx, position, 0);
}

static PascalExpressionType value_of(const PascalDeclaration *decl, const PascalExpressionType *receiver) {
    PascalExpressionType out = {0};
    if (decl->kind == PASCAL_DECL_CONSTRUCTOR) {
        out.name = str_from(str_view(receiver && receiver->name.len && !receiver->unit
                                     ? &receiver->name : &decl->container));
    } else if (pascal_decl_is_type(decl->kind)) {
        out.name = str_from(str_view(&decl->lname));
        out.meta = true;
    } else if (decl->kind == PASCAL_DECL_VALUE) {
        pascal_lower(str_view(&decl->type), &out.name);
    } else if (decl->kind != PASCAL_DECL_UNIT && decl->kind != PASCAL_DECL_PROGRAM) {
        out.name = str_from(str_view(&decl->type));
    }
    return out;
}

static PascalExpressionType parenthesized(const PascalResolveContext *ctx, int position, int depth) {
    const int open = pascal_lsp_match_open(ctx->tokens, ctx->code, position);
    PascalExpressionType out = {0};
    if (open < 0) return out;
    const int callee = open - 1;
    const StrView text = at_text(ctx, callee);
    const bool name = at_name(ctx, callee);
    if (callee < 0 || (!name && !sv_eq_cstr(text, ")") && !sv_eq_cstr(text, "]")) ||
        (name && pascal_is_reserved(text) && !word_at(ctx, callee, SV_LIT("string")))) {
        out = expression(ctx, position - 1, depth + 1);
        if (position - 2 > open && word_at(ctx, position - 2, SV_LIT("as"))) out.meta = false;
        return out;
    }
    if (!name) return expression(ctx, callee, depth + 1);
    PascalResolveRefs refs = declarations_at(ctx, callee, depth + 1);
    const PascalResolveRef target = best_overload(refs, pascal_lsp_arg_count(ctx->tokens, ctx->code, open));
    array_free(&refs);
    if (target.file) {
        const PascalDeclaration *decl = resolve_decl(target);
        if (pascal_decl_is_type(decl->kind)) {
            out.name = str_from(str_view(&decl->lname));
        } else {
            PascalExpressionType receiver = {0};
            if (callee >= 2 && sv_eq_cstr(at_text(ctx, callee - 1), ".")) {
                receiver = expression(ctx, callee - 2, depth + 1);
            }
            out = value_of(decl, &receiver);
            str_free(&receiver.name);
        }
    } else if (!sv_eq_cstr(at_text(ctx, callee - 1), ".")) {
        PascalResolvedName name_result = pascal_resolve_name(ctx, callee);
        if (name_result.local || name_result.self) out.name = str_from(name_result.type);
        array_free(&name_result.declarations);
    }
    return out;
}

static PascalExpressionType name_type(const PascalResolveContext *ctx, int position, int depth) {
    PascalExpressionType out = {0};
    const StrView name = identifier(ctx, position);
    if (position >= 1 && word_at(ctx, position - 1, SV_LIT("as"))) {
        pascal_lower(name, &out.name);
        return out;
    }
    if (sv_eq_ignore_ascii_case(name, SV_LIT("inherited"))) return out;
    const int count = sv_eq_cstr(at_text(ctx, position + 1), "(")
        ? pascal_lsp_arg_count(ctx->tokens, ctx->code, position + 1) : 0;
    if (position >= 2 && sv_eq_cstr(at_text(ctx, position - 1), ".")) {
        PascalExpressionType receiver = expression(ctx, position - 2, depth + 1);
        if (receiver.name.len || receiver.unit) {
            PascalResolveRefs refs = matching_members(members_of_type(ctx->files, &receiver), name);
            const PascalResolveRef ref = best_overload(refs, count);
            if (ref.file) out = value_of(resolve_decl(ref), &receiver);
            array_free(&refs);
        }
        str_free(&receiver.name);
        return out;
    }
    PascalResolvedName resolved = pascal_resolve_name(ctx, position);
    const PascalResolveRef ref = best_overload(resolved.declarations, count);
    array_free(&resolved.declarations);
    if (resolved.self || resolved.local) {
        out.name = str_from(resolved.type);
        return out;
    }
    if (ref.file) {
        const PascalDeclaration *decl = resolve_decl(ref);
        if (decl->kind == PASCAL_DECL_UNIT || decl->kind == PASCAL_DECL_PROGRAM) out.unit = ref.file;
        else out = value_of(decl, NULL);
        return out;
    }
    for (size_t i = 0; i < ctx->files.len; ++i) {
        const PascalResolveFile *file = ctx->files.items[i];
        if (!file->builtin && file->unit.len && sv_eq_ignore_ascii_case(name, file->unit)) {
            out.unit = file;
            return out;
        }
    }
    size_t builtins;
    const char *const *words = pascal_resolve_builtin_types(&builtins);
    for (size_t i = 0; i < builtins; ++i) {
        if (sv_eq_ignore_ascii_case(name, sv_from_cstr(words[i]))) {
            pascal_lower(name, &out.name);
            out.meta = true;
            break;
        }
    }
    return out;
}

static PascalExpressionType expression(const PascalResolveContext *ctx, int position, int depth) {
    PascalExpressionType out = {0};
    if (position < 0 || depth > 40) return out;
    const StrView text = at_text(ctx, position);
    if (sv_eq_cstr(text, ")")) return parenthesized(ctx, position, depth);
    if (sv_eq_cstr(text, "]")) {
        const int open = pascal_lsp_match_open(ctx->tokens, ctx->code, position);
        if (open <= 0) return out;
        PascalExpressionType base = expression(ctx, open - 1, depth + 1);
        if ((base.name.len || base.unit) && !base.meta) {
            out.name = pascal_resolve_element_type(ctx->files, str_view(&base.name));
        }
        str_free(&base.name);
        return out;
    }
    if (sv_eq_cstr(text, "^")) {
        PascalExpressionType base = expression(ctx, position - 1, depth + 1);
        const StrView expanded = pascal_resolve_expand_type(ctx->files, str_view(&base.name));
        if (expanded.len && expanded.ptr[0] == '^') out.name = str_from(sv_trim(sv_tail(expanded, 1)));
        str_free(&base.name);
        return out;
    }
    if (at_name(ctx, position)) return name_type(ctx, position, depth);
    return out;
}

PascalExpressionType pascal_resolve_expression(const PascalResolveContext *ctx, int position) {
    return expression(ctx, position, 0);
}

static bool is_member_site(const PascalResolveContext *ctx, int position) {
    return position >= 2 && sv_eq_cstr(at_text(ctx, position - 1), ".");
}

static PascalResolveRef declaration_site(const PascalResolveContext *ctx, int position) {
    const PascalToken *token = at_token(ctx, position);
    if (!token) return (PascalResolveRef){0};
    Str name = STR_INIT;
    pascal_lower(identifier(ctx, position), &name);
    const PascalDeclMatches *matches = pascal_decl_index_named(ctx->document->index, str_view(&name));
    str_free(&name);
    if (matches) {
        for (size_t i = 0; i < matches->len; ++i) {
            const PascalResolveRef ref = {ctx->document, matches->items[i]};
            const PascalDeclaration *decl = resolve_decl(ref);
            if (decl->line == token->line && decl->col == token->col) return ref;
        }
    }
    return (PascalResolveRef){0};
}

static PascalResolveRefs counterparts(PascalResolveFiles files, PascalResolveRef here) {
    PascalResolveRefs result = {0}, same_arity = {0};
    const PascalDeclaration *decl = resolve_decl(here);
    if (!pascal_decl_is_routine(decl->kind)) return result;
    const StrView container = str_view(&decl->container);
    for (size_t f = 0; f < files.len; ++f) {
        const PascalResolveFile *file = files.items[f];
        if (!container.len && file != here.file) continue;
        const PascalDeclMatches *matches = pascal_decl_index_named(file->index, str_view(&decl->lname));
        if (!matches) continue;
        for (size_t i = 0; i < matches->len; ++i) {
            const PascalResolveRef ref = {file, matches->items[i]};
            const PascalDeclaration *other = resolve_decl(ref);
            if (other == decl || !pascal_decl_is_routine(other->kind)) continue;
            const bool pair = container.len
                ? sv_eq(str_view(&other->container), container) && other->impl != decl->impl
                : !other->container.len && other->in_interface != decl->in_interface;
            if (!pair) continue;
            if (other->params.len == decl->params.len) array_push(&same_arity, ref);
            else array_push(&result, ref);
        }
    }
    if (same_arity.len) {
        array_free(&result);
        return same_arity;
    }
    array_free(&same_arity);
    return result;
}

PascalResolvedName pascal_resolve_at(const PascalResolveContext *ctx, int position) {
    PascalResolvedName result = {0};
    const PascalResolveRef here = declaration_site(ctx, position);
    if (here.file) {
        const PascalDeclaration *decl = resolve_decl(here);
        if (decl->impl || (!decl->container.len && !decl->in_interface)) {
            result.declarations = counterparts(ctx->files, here);
        }
        array_push(&result.declarations, here);
        return result;
    }
    if (is_member_site(ctx, position)) {
        result.declarations = pascal_resolve_declarations_at(ctx, position);
        return result;
    }
    return pascal_resolve_name(ctx, position);
}

static PascalLspRange token_range(const PascalToken *token) {
    return (PascalLspRange){token->line, token->col, token->line, token->col + (int)token->text.len};
}

static void append_location(PascalNavigationLocations *out, PascalResolveRef ref) {
    const PascalDeclaration *decl = resolve_decl(ref);
    const PascalNavigationLocation loc = {ref.file, {decl->line, decl->col, decl->line, decl->end_col}};
    array_push(out, loc);
}

PascalNavigationLocations pascal_resolve_definition(const PascalResolveContext *ctx, int position) {
    PascalNavigationLocations out = {0};
    const PascalResolveRef here = declaration_site(ctx, position);
    if (here.file) {
        PascalResolveRefs pairs = counterparts(ctx->files, here);
        for (size_t i = 0; i < pairs.len; ++i) append_location(&out, pairs.items[i]);
        array_free(&pairs);
        return out;
    }
    PascalResolvedName result = pascal_resolve_at(ctx, position);
    const PascalResolveRefs refs = result.declarations;
    if (result.local) {
        const PascalNavigationLocation loc = {ctx->document, token_range(&ctx->tokens->items[result.local->decl_tok])};
        array_push(&out, loc);
    } else if (!result.self) {
        const int count = sv_eq_cstr(at_text(ctx, position + 1), "(")
            ? pascal_lsp_arg_count(ctx->tokens, ctx->code, position + 1) : -1;
        const int passes = count >= 0 ? 2 : 1;
        for (int pass = 0; pass < passes && out.len < 12; ++pass) {
            for (size_t i = 0; i < refs.len && out.len < 12; ++i) {
                const PascalResolveRef ref = refs.items[i];
                if (ref.file->builtin) continue;
                if (passes == 2 && pascal_resolve_accepts_arity(resolve_decl(ref), count) != (pass == 0)) continue;
                append_location(&out, ref);
            }
        }
    }
    array_free(&result.declarations);
    return out;
}

PascalNavigationReferences pascal_resolve_references(const PascalResolveContext *ctx, int position) {
    PascalNavigationReferences out = {0};
    if (!at_name(ctx, position)) return out;
    PascalResolvedName target = pascal_resolve_at(ctx, position);
    array_free(&target.declarations);
    Str lower = STR_INIT;
    pascal_lower(identifier(ctx, position), &lower);
    const StrView name = str_view(&lower);
    const PascalDeclMatches *decls = pascal_decl_index_named(ctx->document->index, name);
    for (size_t i = 0; i < ctx->code->len; ++i) {
        if (!sv_eq_ignore_ascii_case(identifier(ctx, (int)i), name)) continue;
        const size_t tok = ctx->code->items[i];
        const bool member = is_member_site(ctx, (int)i);
        if (target.local) {
            if (member || tok < target.local->scope_s || tok > target.local->scope_e ||
                pascal_decl_local_at(ctx->locals, tok, name) != target.local) continue;
        } else if (!member && pascal_decl_local_at(ctx->locals, tok, name)) {
            continue;
        }
        const PascalToken *token = &ctx->tokens->items[tok];
        bool definition = target.local && tok == target.local->decl_tok;
        for (size_t j = 0; decls && j < decls->len && !definition; ++j) {
            const PascalResolveRef ref = {ctx->document, decls->items[j]};
            const PascalDeclaration *decl = resolve_decl(ref);
            definition = decl->line == token->line && decl->col == token->col;
        }
        const PascalNavigationReference reference = {token_range(token), definition};
        array_push(&out, reference);
    }
    str_free(&lower);
    return out;
}

bool pascal_resolve_prepare_rename(const PascalResolveContext *ctx, int position, PascalLspRange *range,
                                   StrView *placeholder) {
    const PascalToken *token = at_token(ctx, position);
    if (!token || token->kind != PASCAL_IDENTIFIER || pascal_is_reserved(token->text)) return false;
    PascalResolvedName result = pascal_resolve_at(ctx, position);
    bool own = result.local != NULL;
    for (size_t i = 0; i < result.declarations.len && !own; ++i) {
        own = result.declarations.items[i].file == ctx->document;
    }
    array_free(&result.declarations);
    if (!own) return false;
    *range = token_range(token);
    *placeholder = token->text;
    return true;
}

static const char *const keywords[] = {
    "and", "array", "as", "asm", "begin", "case", "class", "const", "constructor", "destructor", "div", "do",
    "downto", "else", "end", "except", "exit", "false", "file", "finalization", "finally", "for", "function",
    "goto", "if", "implementation", "in", "inherited", "initialization", "interface", "is", "label", "mod",
    "nil", "not", "object", "of", "on", "or", "out", "overload", "override", "packed", "private", "procedure",
    "program", "property", "protected", "public", "published", "raise", "record", "repeat", "result", "self",
    "set", "shl", "shr", "specialize", "string", "then", "to", "true", "try", "type", "unit", "until", "uses",
    "var", "virtual", "while", "with", "xor",
};

typedef struct CompletionBuilder {
    PascalNativeCompletions out;
    StrMap seen;
    StrView prefix;
} CompletionBuilder;

static void add_completion(CompletionBuilder *builder, StrView label, PascalCompletionKind kind,
                           StrView detail, const Str *raw_doc) {
    if (builder->out.len >= 400 ||
        !pascal_lsp_completion_candidate(&builder->seen, builder->prefix, label, detail)) return;
    PascalNativeCompletion item = {.label = label, .detail = detail, .kind = kind};
    if (raw_doc && raw_doc->len) item.documentation = pascal_lsp_render_doc(str_view(raw_doc));
    array_push(&builder->out, item);
}

static void add_completion_decl(CompletionBuilder *builder, const PascalDeclaration *decl) {
    add_completion(builder, str_view(&decl->name), pascal_decl_completion_kind(decl->kind, decl->container.len != 0),
                   str_view(&decl->signature), &decl->doc);
}

static bool receiver_accepts(const PascalExpressionType *receiver, const PascalDeclaration *decl) {
    if (receiver->unit) return true;
    const PascalDeclKind kind = decl->kind;
    if (receiver->meta) {
        return decl->is_static || kind == PASCAL_DECL_CONSTRUCTOR || kind == PASCAL_DECL_VALUE ||
               kind == PASCAL_DECL_CONST || pascal_decl_is_type(kind);
    }
    return kind != PASCAL_DECL_CONSTRUCTOR && kind != PASCAL_DECL_VALUE && !pascal_decl_is_type(kind);
}

static void add_scope_completions(const PascalResolveContext *ctx, size_t token, CompletionBuilder *builder) {
    const PascalRoutineFrame *frame = pascal_decl_frame_at(ctx->frames, token);
    for (size_t i = 0; i < ctx->locals->len; ++i) {
        const PascalLocal *local = &ctx->locals->items[i];
        if (token < local->scope_s || token > local->scope_e) continue;
        add_completion(builder, str_view(&local->name), PASCAL_COMPLETION_VARIABLE, str_view(&local->type), NULL);
    }
    if (frame && frame->result.len) {
        add_completion(builder, SV_LIT("Result"), PASCAL_COMPLETION_VARIABLE, str_view(&frame->result), NULL);
    }
    if (frame && frame->cls.len) {
        add_completion(builder, SV_LIT("Self"), PASCAL_COMPLETION_VARIABLE, str_view(&frame->cls), NULL);
        PascalResolveRefs refs = pascal_resolve_members(ctx->files, str_view(&frame->cls));
        for (size_t i = 0; i < refs.len; ++i) add_completion_decl(builder, resolve_decl(refs.items[i]));
        array_free(&refs);
    }
}

PascalNativeCompletions pascal_resolve_completions(const PascalResolveContext *ctx,
                                                  PascalCompletionCursor cursor, int receiver) {
    CompletionBuilder builder = {.prefix = cursor.prefix};
    if (cursor.suppressed || (cursor.member_access && receiver < 0)) return builder.out;
    strmap_init(&builder.seen, 1);
    if (cursor.member_access) {
        PascalExpressionType type = pascal_resolve_expression(ctx, receiver);
        if (type.name.len || type.unit) {
            PascalResolveRefs refs = members_of_type(ctx->files, &type);
            for (size_t i = 0; i < refs.len; ++i) {
                const PascalDeclaration *decl = resolve_decl(refs.items[i]);
                if (receiver_accepts(&type, decl)) add_completion_decl(&builder, decl);
            }
            array_free(&refs);
        }
        str_free(&type.name);
    } else {
        add_scope_completions(ctx, cursor.token, &builder);
        for (size_t f = 0; f < ctx->files.len; ++f) {
            const PascalResolveFile *file = ctx->files.items[f];
            const bool own = file == ctx->document;
            if (!own && !cursor.prefix.len) continue;
            for (size_t i = 0; i < file->declarations->len; ++i) {
                const PascalDeclaration *decl = &file->declarations->items[i];
                if (decl->impl && (!own || decl->container.len)) continue;
                if (decl->container.len && !pascal_decl_is_type(decl->kind)) continue;
                add_completion_decl(&builder, decl);
            }
        }
        for (size_t i = 0; i < sizeof(keywords) / sizeof(keywords[0]); ++i) {
            add_completion(&builder, sv_from_cstr(keywords[i]), PASCAL_COMPLETION_KEYWORD, SV_LIT(""), NULL);
        }
        for (size_t i = 0; i < sizeof(builtin_types) / sizeof(builtin_types[0]); ++i) {
            add_completion(&builder, sv_from_cstr(builtin_types[i]), PASCAL_COMPLETION_STRUCT, SV_LIT(""), NULL);
        }
    }
    strmap_free(&builder.seen);
    return builder.out;
}

void pascal_resolve_completions_free(PascalNativeCompletions *items) {
    for (size_t i = 0; i < items->len; ++i) str_free(&items->items[i].documentation);
    array_free(items);
}

Str pascal_resolve_decl_markdown(const PascalDeclaration *decl) {
    Str result = str_from_cstr("```pascal\n");
    str_append(&result, str_view(&decl->signature));
    str_append_cstr(&result, "\n```");
    if (decl->display_container.len && decl->kind != PASCAL_DECL_VALUE) {
        str_append_cstr(&result, "\n\n*");
        str_append_cstr(&result, pascal_decl_kind_word(decl->kind));
        str_append_cstr(&result, " of* `");
        str_append(&result, str_view(&decl->display_container));
        str_push(&result, '`');
    }
    Str doc = pascal_lsp_render_doc(str_view(&decl->doc));
    if (doc.len) {
        str_append_cstr(&result, "\n\n");
        str_append(&result, str_view(&doc));
    }
    str_free(&doc);
    return result;
}

static void hover_declarations(Str *text, PascalResolveRefs refs, int count) {
    size_t shown = 0;
    const int passes = count >= 0 ? 2 : 1;
    for (int pass = 0; pass < passes && shown < 3; ++pass) {
        for (size_t i = 0; i < refs.len && shown < 3; ++i) {
            const PascalDeclaration *decl = resolve_decl(refs.items[i]);
            if (passes == 2 && pascal_resolve_accepts_arity(decl, count) != (pass == 0)) continue;
            if (text->len) str_append_cstr(text, "\n\n---\n\n");
            Str markdown = pascal_resolve_decl_markdown(decl);
            str_append(text, str_view(&markdown));
            str_free(&markdown);
            if (++shown == 1 && refs.len > 1 && pascal_decl_is_routine(decl->kind)) {
                const size_t more = refs.len - 1;
                str_appendf(text, "\n\n(+%zu more overload%s)", more, more == 1 ? "" : "s");
                return;
            }
        }
    }
}

void pascal_resolve_hover(const PascalResolveContext *ctx, int position, PascalNativeHover *result) {
    *result = (PascalNativeHover){0};
    const PascalToken *token = at_token(ctx, position);
    if (!token) return;
    result->range = token_range(token);
    PascalResolvedName resolved = pascal_resolve_at(ctx, position);
    if (resolved.self || resolved.local) {
        str_append_cstr(&result->text, "```pascal\n");
        if (resolved.self) {
            str_append(&result->text, token->text);
        } else {
            str_append_cstr(&result->text, resolved.local->param ? "(parameter) " : "var ");
            str_append(&result->text, str_view(&resolved.local->name));
        }
        if (resolved.type.len || resolved.self) {
            str_append_cstr(&result->text, ": ");
            str_append(&result->text, resolved.type);
        }
        str_append_cstr(&result->text, "\n```");
    } else if (resolved.declarations.len) {
        const int count = sv_eq_cstr(at_text(ctx, position + 1), "(")
            ? pascal_lsp_arg_count(ctx->tokens, ctx->code, position + 1) : 0;
        hover_declarations(&result->text, resolved.declarations, count);
    } else {
        for (size_t i = 0; i < sizeof(builtin_types) / sizeof(builtin_types[0]); ++i) {
            if (word_at(ctx, position, sv_from_cstr(builtin_types[i]))) {
                str_appendf(&result->text, "```pascal\ntype %s\n```\n\nA built-in type.", builtin_types[i]);
                break;
            }
        }
    }
    result->found = result->text.len != 0;
    array_free(&resolved.declarations);
}

PascalNativeSignature pascal_resolve_signature(const PascalResolveContext *ctx, PascalCallSite call) {
    PascalNativeSignature result = {0};
    if (call.open < 1 || !at_name(ctx, call.open - 1)) return result;
    PascalResolveRefs refs = pascal_resolve_declarations_at(ctx, call.open - 1);
    const PascalDeclaration *first = NULL, *best = NULL;
    size_t count = 0;
    for (size_t i = 0; i < refs.len; ++i) {
        const PascalDeclaration *decl = resolve_decl(refs.items[i]);
        if (!pascal_decl_is_routine(decl->kind) && (decl->kind != PASCAL_DECL_PROPERTY || !decl->has_params)) continue;
        ++count;
        if (!first) first = decl;
        if (!best && decl->params.len > (size_t)call.commas) best = decl;
    }
    array_free(&refs);
    if (!best) best = first;
    if (!best) return result;
    result.label = str_from(str_view(&best->name));
    str_push(&result.label, '(');
    for (size_t i = 0; i < best->params.len; ++i) {
        const PascalDeclParam *param = &best->params.items[i];
        Str text = pascal_decl_param_text(str_view(&param->name), str_view(&param->type), str_view(&param->modifier),
                                          str_view(&param->default_value));
        if (i) str_append_cstr(&result.label, "; ");
        str_append(&result.label, str_view(&text));
        array_push(&result.params, text);
    }
    str_push(&result.label, ')');
    if (best->type.len) {
        str_append_cstr(&result.label, ": ");
        str_append(&result.label, str_view(&best->type));
    }
    result.documentation = pascal_lsp_render_doc(str_view(&best->doc));
    if (count > 1) {
        if (result.documentation.len) str_append_cstr(&result.documentation, "\n\n");
        str_appendf(&result.documentation, "(%zu overloads)", count);
    }
    const int last = best->params.len ? (int)(best->params.len - 1) : 0;
    result.active_param = call.commas < last ? call.commas : last;
    result.found = true;
    return result;
}

void pascal_resolve_signature_free(PascalNativeSignature *signature) {
    str_free(&signature->label);
    str_free(&signature->documentation);
    strlist_free(&signature->params);
}

static bool container_matches(StrView container, StrView prefix) {
    if (!prefix.len || sv_eq(container, prefix)) return true;
    if (container.len <= prefix.len) return false;
    const size_t offset = container.len - prefix.len;
    if (!sv_eq(sv_tail(container, offset), prefix)) return false;
    return container.ptr[offset - 1] == '.' || (offset == 1 && container.ptr[0] == 't');
}

static void collect_doc_hits(PascalResolveFiles files, StrView prefix, StrView name, PascalResolveRefs *hits) {
    Str alternate = str_from_cstr("t");
    str_append(&alternate, name);
    for (size_t f = 0; f < files.len; ++f) {
        const PascalResolveFile *file = files.items[f];
        const bool unit = prefix.len && sv_eq(file->unit, prefix);
        const StrView keys[] = {name, str_view(&alternate)};
        for (size_t k = 0; k < sizeof(keys) / sizeof(keys[0]); ++k) {
            const PascalDeclMatches *matches = pascal_decl_index_named(file->index, keys[k]);
            if (!matches) continue;
            for (size_t i = 0; i < matches->len; ++i) {
                const PascalResolveRef ref = {file, matches->items[i]};
                const PascalDeclaration *decl = resolve_decl(ref);
                if (decl->impl || decl->kind == PASCAL_DECL_UNIT || decl->kind == PASCAL_DECL_PROGRAM) continue;
                if (k && !pascal_decl_is_type(decl->kind)) continue;
                if (unit ? decl->container.len != 0 : !container_matches(str_view(&decl->container), prefix)) continue;
                array_push(hits, ref);
            }
            if (hits->len) break;
        }
    }
    str_free(&alternate);
}

static StrView doc_receiver_type(const PascalResolveFile *document, const PascalLocals *locals, StrView prefix) {
    StrView type = SV_LIT("");
    for (size_t i = 0; locals && i < locals->len; ++i) {
        const PascalLocal *local = &locals->items[i];
        if (local->type.len && sv_eq(str_view(&local->lname), prefix)) type = str_view(&local->type);
    }
    if (type.len) return type;
    const PascalDeclMatches *matches = pascal_decl_index_named(document->index, prefix);
    for (size_t i = 0; matches && i < matches->len; ++i) {
        const PascalResolveRef ref = {document, matches->items[i]};
        const PascalDeclaration *decl = resolve_decl(ref);
        if (decl->type.len) type = str_view(&decl->type);
    }
    return type;
}

static void append_doc_members(Str *out, PascalResolveFiles files, const PascalDeclaration *decl) {
    Str key = decl_key(decl);
    size_t count = 0;
    for (size_t f = 0; f < files.len && count < 300; ++f) {
        const PascalResolveFile *file = files.items[f];
        const PascalDeclMatches *matches = pascal_decl_index_members(file->index, str_view(&key));
        for (size_t i = 0; matches && i < matches->len && count < 300; ++i) {
            const PascalResolveRef ref = {file, matches->items[i]};
            const PascalDeclaration *member = resolve_decl(ref);
            if (member->impl) continue;
            if (!count++) str_append_cstr(out, "\n\n**Members**\n\n");
            str_append_cstr(out, "- `");
            str_append(out, str_view(&member->signature));
            str_push(out, '`');
            Str summary = pascal_lsp_doc_summary(str_view(&member->doc));
            if (summary.len) {
                str_append_cstr(out, " — ");
                str_append(out, str_view(&summary));
            }
            str_free(&summary);
            str_push(out, '\n');
        }
    }
    str_free(&key);
}

Str pascal_resolve_documentation(PascalResolveFiles files, const PascalResolveFile *document,
                                  const PascalLocals *locals, StrView name) {
    Str out = STR_INIT;
    name = sv_trim(name);
    name = sv_sub(name, 0, sv_find_char(name, '(', 0));
    if (!name.len) return out;
    Str lower = STR_INIT;
    pascal_lower(name, &lower);
    const StrView full = str_view(&lower);
    const StrView last = last_segment(full);
    StrView prefix = last.len < full.len ? sv_sub(full, 0, full.len - last.len - 1) : SV_LIT("");
    PascalResolveRefs hits = {0};
    StrMap visited;
    strmap_init(&visited, 1);
    Str receiver = STR_INIT;
    for (;;) {
        collect_doc_hits(files, prefix, last, &hits);
        if (hits.len || !document || !prefix.len || sv_find_char(prefix, '.', 0) != SV_NPOS) break;
        bool added;
        strmap_put(&visited, prefix, &added);
        if (!added) break;
        const StrView type = doc_receiver_type(document, locals, prefix);
        if (!type.len) break;
        Str next = pascal_decl_nominal_name(type);
        str_free(&receiver);
        receiver = next;
        prefix = str_view(&receiver);
    }
    size_t shown = 0;
    for (int pass = 0; pass < 2 && shown < 12; ++pass) {
        for (size_t i = 0; i < hits.len && shown < 12; ++i) {
            const PascalDeclaration *decl = resolve_decl(hits.items[i]);
            if (pascal_decl_is_type(decl->kind) != (pass == 0)) continue;
            if (out.len) str_append_cstr(&out, "\n\n---\n\n");
            Str markdown = pascal_resolve_decl_markdown(decl);
            str_append(&out, str_view(&markdown));
            str_free(&markdown);
            ++shown;
            if (pascal_decl_is_nominal(decl->kind)) append_doc_members(&out, files, decl);
        }
    }
    size_t end = out.len;
    while (end && out.ptr[end - 1] == '\n') --end;
    str_truncate(&out, end);
    str_free(&receiver);
    strmap_free(&visited);
    array_free(&hits);
    str_free(&lower);
    return out;
}

static Str qualified(const PascalDeclaration *decl) {
    Str name = str_from(str_view(&decl->display_container));
    if (name.len) str_push(&name, '.');
    str_append(&name, str_view(&decl->name));
    return name;
}

PascalNativeOutline pascal_resolve_outline(const PascalResolveFile *file) {
    PascalNativeOutline out = {0};
    array_reserve(&out, file->declarations->len);
    for (size_t i = 0; i < file->declarations->len; ++i) {
        const PascalDeclaration *decl = &file->declarations->items[i];
        Str full = qualified(decl);
        const PascalNativeOutlineRow row = {
            .kind = pascal_decl_kind_word(decl->kind),
            .name = str_from(decl->impl ? str_view(&full) : str_view(&decl->name)),
            .qualified = full,
            .summary = pascal_lsp_doc_summary(str_view(&decl->doc)),
            .signature = str_view(&decl->signature),
            .line = decl->line,
            .depth = decl->depth,
        };
        array_push(&out, row);
    }
    return out;
}

void pascal_resolve_outline_free(PascalNativeOutline *outline) {
    for (size_t i = 0; i < outline->len; ++i) {
        PascalNativeOutlineRow *row = &outline->items[i];
        str_free(&row->name);
        str_free(&row->qualified);
        str_free(&row->summary);
    }
    array_free(outline);
}

PascalNativeSymbols pascal_resolve_symbols(const PascalResolveFile *file, const StrView *lines, size_t count) {
    PascalNativeSymbols out = {0};
    StrMap types;
    strmap_init(&types, sizeof(int));
    array_reserve(&out, file->declarations->len);
    for (size_t i = 0; i < file->declarations->len; ++i) {
        const PascalDeclaration *decl = &file->declarations->items[i];
        const int end = decl->end_line > decl->line ? decl->end_line : decl->line;
        int end_col = (size_t)end < count ? (int)lines[end].len : decl->end_col;
        if (end == decl->line && end_col < decl->end_col) end_col = decl->end_col;
        PascalNativeSymbol symbol = {
            .name = decl->impl ? qualified(decl) : str_from(str_view(&decl->name)),
            .detail = str_view(&decl->signature),
            .kind = pascal_decl_symbol_kind(decl->kind, decl->container.len != 0),
            .range = {decl->line, 0, end, end_col},
            .selection = {decl->line, decl->col, decl->line, decl->end_col},
            .parent = -1,
        };
        if (!decl->impl && decl->container.len) {
            const int *parent = strmap_get(&types, str_view(&decl->container));
            if (parent) symbol.parent = *parent;
        }
        if (pascal_decl_is_type(decl->kind)) {
            Str key = decl_key(decl);
            int *index = strmap_put(&types, str_view(&key), NULL);
            *index = (int)out.len;
            str_free(&key);
        }
        array_push(&out, symbol);
    }
    strmap_free(&types);
    return out;
}

void pascal_resolve_symbols_free(PascalNativeSymbols *symbols) {
    for (size_t i = 0; i < symbols->len; ++i) str_free(&symbols->items[i].name);
    array_free(symbols);
}
