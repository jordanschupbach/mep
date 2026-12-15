#include "pascal_lsp_decl.h"

typedef struct Extractor {
    const PascalTokens *tokens;
    const PascalTokenIndices *code;
    PascalExtractResult *out;
    size_t pos;
    bool want_locals, in_interface;
} Extractor;

typedef struct Container {
    StrView key, display;
    int depth;
} Container;

static const Container top_level = {{"", 0}, {"", 0}, 0};

static const PascalToken *token_at(const Extractor *ex, size_t position) {
    if (position >= ex->code->len) position = ex->code->len - 1;
    return &ex->tokens->items[ex->code->items[position]];
}

static bool text_is(const Extractor *ex, size_t pos, const char *text) {
    return pos < ex->code->len && sv_eq_cstr(token_at(ex, pos)->text, text);
}

static Str take_str(Str *source) {
    Str result = *source;
    *source = (Str)STR_INIT;
    return result;
}

static PascalDeclaration declaration(const Extractor *ex, size_t at, PascalDeclKind kind, Container container) {
    const PascalToken *token = token_at(ex, at);
    StrView name = token->text;
    if (name.len && name.ptr[0] == '&') name = sv_tail(name, 1);
    PascalDeclaration out = {
        .kind = kind,
        .name = str_from(name),
        .container = str_from(container.key),
        .display_container = str_from(container.display),
        .in_interface = ex->in_interface,
        .line = token->line,
        .col = token->col,
        .end_col = token->col + (int)token->text.len,
        .end_line = token->line,
        .depth = container.depth,
    };
    pascal_lower(name, &out.lname);
    return out;
}

static void declaration_free(PascalDeclaration *d) {
    str_free(&d->name);
    str_free(&d->lname);
    str_free(&d->container);
    str_free(&d->display_container);
    str_free(&d->signature);
    str_free(&d->type);
    str_free(&d->helper_for);
    str_free(&d->doc);
    pascal_lsp_decl_params_free(&d->params);
    strlist_free(&d->parents);
}

static size_t add(Extractor *ex, PascalDeclaration d) {
    array_push(&ex->out->declarations, d);
    return ex->out->declarations.len - 1;
}

static Str joined(StrView prefix, StrView name) {
    Str out = str_from(prefix);
    if (prefix.len) str_push(&out, '.');
    str_append(&out, name);
    return out;
}

static void type_section(Extractor *ex, Container container);
static void members(Extractor *ex, Container container, bool record);
static void routine(Extractor *ex, Container container, bool in_class, bool is_static);

static void field_signature(PascalDeclaration *d) {
    if (d->kind == PASCAL_DECL_CONST) str_append_cstr(&d->signature, "const ");
    if (d->kind == PASCAL_DECL_VAR) str_append_cstr(&d->signature, "var ");
    str_append(&d->signature, str_view(&d->name));
    str_append_cstr(&d->signature, ": ");
    str_append(&d->signature, str_view(&d->type));
}

static void add_fields(Extractor *ex, const PascalDeclFieldList *fields, Container container, PascalDeclKind kind,
                       bool is_static, const PascalRoutineFrame *frame, const Str *signature) {
    for (size_t i = 0; i < fields->names.len; ++i) {
        const size_t at = fields->names.items[i];
        PascalDeclaration d = declaration(ex, at, kind, container);
        if (frame) {
            if (ex->want_locals) {
                pascal_decl_add_local(&ex->out->locals, str_view(&d.name), str_view(&d.lname),
                                      str_view(&fields->type), ex->code->items[at], frame->s, false);
            }
            declaration_free(&d);
            continue;
        }
        d.type = str_from(str_view(&fields->type));
        d.doc = str_from(str_view(&fields->doc));
        d.is_static = is_static;
        if (signature) d.signature = str_from(str_view(signature));
        else field_signature(&d);
        add(ex, d);
    }
}

static void field_list(Extractor *ex, Container container, bool is_static, size_t limit) {
    PascalDeclFieldList fields = pascal_decl_field_list(ex->tokens, ex->code, ex->pos, limit);
    ex->pos = fields.next;
    add_fields(ex, &fields, container, PASCAL_DECL_FIELD, is_static, NULL, NULL);
    pascal_decl_field_list_free(&fields);
}

static void var_section(Extractor *ex, Container container, PascalDeclKind kind, const PascalRoutineFrame *frame,
                        bool is_static) {
    while (ex->pos < ex->code->len) {
        const size_t before = ex->pos;
        PascalVarDecl decl = pascal_decl_var(ex->tokens, ex->code, ex->pos);
        const bool found = decl.found;
        ex->pos = decl.fields.next;
        if (found) {
            add_fields(ex, &decl.fields, container, decl.untyped_constant ? PASCAL_DECL_CONST : kind,
                       is_static && !decl.untyped_constant, frame,
                       decl.untyped_constant ? &decl.constant_signature : NULL);
        }
        pascal_decl_var_free(&decl);
        if (!found) return;
        if (ex->pos == before) ++ex->pos;
    }
}

static void type_decl(Extractor *ex, size_t name, size_t value, Container container) {
    PascalTypeHeader header = pascal_decl_type_header(ex->tokens, ex->code, name, value);
    ex->pos = header.next;
    if (!header.emit) {
        pascal_decl_type_header_free(&header);
        return;
    }
    PascalDeclaration d = declaration(ex, name, header.kind, container);
    d.doc = take_str(&header.doc);
    d.type = take_str(&header.type);
    d.signature = str_from(str_view(&d.name));
    str_append_cstr(&d.signature, " = ");
    str_append(&d.signature, str_view(&header.spelling));
    d.helper_for = take_str(&header.helper_for);
    d.parents = header.parents;
    header.parents = (StrList){0};
    if (d.kind == PASCAL_DECL_ENUM) d.end_line = token_at(ex, header.enum_close)->line;
    const size_t index = add(ex, d);
    if (header.has_body || d.kind == PASCAL_DECL_ENUM) {
        Str key = joined(container.key, str_view(&d.lname));
        Str display = joined(container.display, str_view(&d.name));
        const Container child = {str_view(&key), str_view(&display), container.depth + 1};
        if (header.has_body) {
            members(ex, child, d.kind == PASCAL_DECL_RECORD);
            ex->out->declarations.items[index].end_line = token_at(ex, ex->pos)->line;
            ex->pos = pascal_lsp_skip_to(ex->tokens, ex->code, ex->pos, SV_LIT(";")) + 1;
        } else {
            PascalDeclEnumValues values = pascal_decl_enum_values(ex->tokens, ex->code, header.enum_open,
                                                                  header.enum_close);
            for (size_t i = 0; i < values.len; ++i) {
                PascalDeclEnumValue *value_row = &values.items[i];
                PascalDeclaration member = declaration(ex, value_row->position, PASCAL_DECL_VALUE, child);
                member.type = str_from(str_view(&d.name));
                member.doc = take_str(&value_row->doc);
                member.signature = take_str(&value_row->signature);
                add(ex, member);
            }
            pascal_decl_enum_values_free(&values);
        }
        str_free(&display);
        str_free(&key);
    }
    pascal_decl_type_header_free(&header);
}

static void type_section(Extractor *ex, Container container) {
    while (ex->pos < ex->code->len) {
        const size_t before = ex->pos;
        size_t name, value;
        if (!pascal_decl_type_start(ex->tokens, ex->code, ex->pos, &name, &value)) return;
        type_decl(ex, name, value, container);
        if (ex->pos == before) ++ex->pos;
    }
}

static void record_variant(Extractor *ex, Container container) {
    PascalRecordVariant variant = pascal_decl_record_variant(ex->tokens, ex->code, ex->pos);
    if (variant.tag != SV_NPOS) {
        PascalDeclaration field = declaration(ex, variant.tag, PASCAL_DECL_FIELD, container);
        field.type = take_str(&variant.tag_type);
        field_signature(&field);
        add(ex, field);
    }
    for (size_t i = 0; i < variant.branches.len; ++i) {
        const PascalVariantFieldRange branch = variant.branches.items[i];
        ex->pos = branch.start;
        while (ex->pos < branch.end) {
            const size_t before = ex->pos;
            if (token_at(ex, ex->pos)->kind == PASCAL_IDENTIFIER &&
                (text_is(ex, ex->pos + 1, ":") || text_is(ex, ex->pos + 1, ","))) {
                field_list(ex, container, false, branch.end);
            }
            if (ex->pos == before) ++ex->pos;
        }
    }
    ex->pos = variant.next;
    pascal_decl_record_variant_free(&variant);
}

static void apply_header(PascalDeclaration *d, PascalDeclHeader *header) {
    d->type = take_str(&header->type);
    d->signature = take_str(&header->signature);
    d->doc = take_str(&header->doc);
    d->has_params = header->has_params;
    d->params = header->params;
    header->params = (PascalDeclParams){0};
}

static void property(Extractor *ex, Container container, bool is_static) {
    PascalDeclHeader header = pascal_decl_property_header(ex->tokens, ex->code, ex->pos);
    PascalDeclaration d = declaration(ex, header.name, header.kind, container);
    d.is_static = is_static;
    apply_header(&d, &header);
    add(ex, d);
    ex->pos = header.next;
    pascal_decl_header_free(&header);
}

static void members(Extractor *ex, Container container, bool record) {
    bool is_static = false;
    while (ex->pos < ex->code->len) {
        const size_t before = ex->pos;
        size_t next;
        const PascalMemberKind kind = pascal_decl_member_kind(ex->tokens, ex->code, ex->pos, record, &next);
        switch (kind) {
        case PASCAL_MEMBER_END: return;
        case PASCAL_MEMBER_STATIC: is_static = true; ex->pos = next; continue;
        case PASCAL_MEMBER_VAR:
        case PASCAL_MEMBER_CONST:
            ex->pos = next;
            var_section(ex, container, kind == PASCAL_MEMBER_VAR ? PASCAL_DECL_FIELD : PASCAL_DECL_CONST,
                        NULL, kind == PASCAL_MEMBER_VAR && is_static);
            break;
        case PASCAL_MEMBER_TYPE: ex->pos = next; type_section(ex, container); break;
        case PASCAL_MEMBER_ROUTINE: routine(ex, container, true, is_static); break;
        case PASCAL_MEMBER_PROPERTY: property(ex, container, is_static); break;
        case PASCAL_MEMBER_VARIANT: record_variant(ex, container); return;
        case PASCAL_MEMBER_FIELD: field_list(ex, container, is_static, ex->code->len); break;
        case PASCAL_MEMBER_SKIP: ex->pos = next; break;
        }
        is_static = false;
        if (ex->pos == before) ++ex->pos;
    }
}

static void routine(Extractor *ex, Container container, bool in_class, bool is_static) {
    const size_t start = ex->pos;
    PascalDeclHeader header = pascal_decl_routine_header(ex->tokens, ex->code, start);
    ex->pos = header.next;
    if (header.name == SV_NPOS) {
        pascal_decl_header_free(&header);
        return;
    }
    PascalDeclaration d = declaration(ex, header.name, header.kind, container);
    d.is_static = is_static || header.is_static;
    if (!in_class && header.owner.len) {
        str_free(&d.display_container);
        d.display_container = take_str(&header.owner);
        pascal_lower(str_view(&d.display_container), &d.container);
        d.impl = true;
    }
    apply_header(&d, &header);
    const size_t index = add(ex, d);
    const bool bodyless = in_class || ex->in_interface || header.bodyless;
    const size_t signature_end = header.signature_end;
    pascal_decl_header_free(&header);
    if (bodyless) return;
    PascalRoutineFrame frame = {
        .s = ex->code->items[start],
        .result = str_from(str_view(&d.type)),
        .decl = (int)index,
    };
    if (d.impl) frame.cls = str_from(str_view(&d.container));
    const size_t first_param = ex->out->locals.len;
    if (ex->want_locals) {
        for (size_t i = 0; i < d.params.len; ++i) {
            const PascalDeclParam *param = &d.params.items[i];
            Str lower = STR_INIT;
            pascal_lower(str_view(&param->name), &lower);
            pascal_decl_add_local(&ex->out->locals, str_view(&param->name), str_view(&lower), str_view(&param->type),
                                  frame.s, frame.s, true);
            str_free(&lower);
        }
        pascal_decl_locate_params(&ex->out->locals, first_param, ex->tokens, ex->code, start, signature_end);
    }
    Container local = top_level;
    local.depth = container.depth + 1;
    while (ex->pos < ex->code->len) {
        const size_t before = ex->pos;
        const PascalSection section = pascal_decl_section(ex->tokens, ex->code, ex->pos, true);
        if (section.kind == PASCAL_SECTION_BODY) {
            const size_t end = section.end < ex->code->len ? section.end : ex->code->len - 1;
            frame.e = ex->code->items[end];
            ex->out->declarations.items[index].end_line = token_at(ex, end)->line;
            ex->pos = section.next;
            break;
        }
        if (section.kind == PASCAL_SECTION_OTHER) {
            frame.e = ex->code->items[ex->pos];
            break;
        }
        if (section.kind == PASCAL_SECTION_ROUTINE) {
            routine(ex, local, false, false);
        } else {
            ex->pos = section.next;
            if (section.kind == PASCAL_SECTION_TYPE) type_section(ex, local);
            if (section.kind == PASCAL_SECTION_VAR || section.kind == PASCAL_SECTION_CONST) {
                var_section(ex, local, section.kind == PASCAL_SECTION_VAR ? PASCAL_DECL_VAR : PASCAL_DECL_CONST,
                            &frame, false);
            }
        }
        if (ex->pos == before) ++ex->pos;
    }
    if (!frame.e) frame.e = ex->code->items[ex->pos < ex->code->len ? ex->pos : ex->code->len - 1];
    pascal_decl_finish_scope(&ex->out->locals, first_param, frame.e);
    pascal_decl_add_frame(&ex->out->frames, frame);
}

PascalExtractResult pascal_decl_extract(const PascalTokens *tokens, const PascalTokenIndices *code, bool want_locals) {
    PascalExtractResult out = {0};
    Extractor ex = {.tokens = tokens, .code = code, .out = &out, .want_locals = want_locals};
    while (ex.pos < code->len) {
        const size_t before = ex.pos;
        const PascalSection section = pascal_decl_section(tokens, code, ex.pos, false);
        switch (section.kind) {
        case PASCAL_SECTION_UNIT: {
            PascalDeclHeader header = pascal_decl_unit_header(tokens, code, ex.pos);
            PascalDeclaration d = declaration(&ex, header.name, header.kind, top_level);
            str_free(&d.name);
            d.name = take_str(&header.owner);
            pascal_lower(str_view(&d.name), &d.lname);
            d.signature = take_str(&header.signature);
            str_set(&out.unit, str_view(&d.lname));
            add(&ex, d);
            ex.pos = header.next;
            pascal_decl_header_free(&header);
            break;
        }
        case PASCAL_SECTION_INTERFACE: ex.in_interface = true; ex.pos = section.next; break;
        case PASCAL_SECTION_IMPLEMENTATION: ex.in_interface = false; ex.pos = section.next; break;
        case PASCAL_SECTION_TYPE: ex.pos = section.next; type_section(&ex, top_level); break;
        case PASCAL_SECTION_VAR:
        case PASCAL_SECTION_CONST:
            ex.pos = section.next;
            var_section(&ex, top_level, section.kind == PASCAL_SECTION_VAR ? PASCAL_DECL_VAR : PASCAL_DECL_CONST,
                        NULL, false);
            break;
        case PASCAL_SECTION_ROUTINE: routine(&ex, top_level, false, false); break;
        case PASCAL_SECTION_BODY: {
            const size_t end = section.end < code->len ? section.end : code->len - 1;
            const PascalRoutineFrame frame = {.s = code->items[ex.pos], .e = code->items[end], .decl = -1};
            pascal_decl_add_frame(&out.frames, frame);
            ex.pos = section.next;
            break;
        }
        default: ex.pos = section.next; break;
        }
        if (ex.pos == before) ++ex.pos;
    }
    return out;
}

void pascal_decl_extract_free(PascalExtractResult *result) {
    for (size_t i = 0; i < result->declarations.len; ++i) declaration_free(&result->declarations.items[i]);
    array_free(&result->declarations);
    pascal_decl_locals_free(&result->locals);
    pascal_decl_frames_free(&result->frames);
    str_free(&result->unit);
}
