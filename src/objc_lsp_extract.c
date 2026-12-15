#include "objc_lsp_extract.h"

#include "objc_lsp_stream.h"

typedef struct Extractor {
    StrView source;
    const ObjcLex *lex;
    int count;
    bool want_locals;
    ObjcExtraction result;
} Extractor;

static const ObjcToken *token(const Extractor *e, int index) {
    return &e->lex->tokens.items[e->lex->significant.items[index]];
}

static StrView spelling(const Extractor *e, const ObjcToken *t) {
    return sv_sub(e->source, t->off, t->end_off - t->off);
}

static Str name_at(const Extractor *e, int index) {
    return index >= 0 ? str_from(spelling(e, token(e, index))) : (Str){0};
}

static bool at(const Extractor *e, int index, StrView word) {
    return index >= 0 && index < e->count && sv_eq(spelling(e, token(e, index)), word);
}

static int match(const Extractor *e, int index) {
    return index >= 0 && index < e->count ? e->lex->match.items[index] : -1;
}

static Str text(const Extractor *e, int start, int end) {
    return objc_token_text(e->source, e->lex, start, end);
}

static Str doc_above(const Extractor *e, int index) {
    return index >= 0 && index < e->count
           ? objc_doc_above_token(e->source, e->lex, e->lex->significant.items[index]) : (Str){0};
}

static Str member_doc(const Extractor *e, int first, int trailing) {
    Str doc = doc_above(e, first);
    if (doc.len) return doc;
    str_free(&doc);
    return objc_doc_after(e->source, e->lex, trailing);
}

static void set_name(ObjcExtractDecl *decl, const Extractor *e, int index) {
    const ObjcToken *name = token(e, index);
    decl->line = name->line;
    decl->col = name->col;
    decl->end_col = name->end_col;
}

static void set_range(ObjcExtractDecl *decl, const Extractor *e, int start, int end) {
    if (end >= e->count) end = e->count - 1;
    if (end < start) end = start;
    const ObjcToken *first = token(e, start);
    const ObjcToken *last = token(e, end);
    decl->start_line = first->line;
    decl->start_col = first->col;
    decl->last_line = last->end_line;
    decl->last_col = last->end_col;
}

static void import_file(void *context, StrView spec) {
    Extractor *e = context;
    strlist_push(&e->result.imports, spec);
}

static void add_macro(void *context, ObjcMacro macro) {
    Extractor *e = context;
    ObjcExtractDecl decl = {
        .kind = OBJC_COMPLETE_MACRO,
        .name = str_from(macro.name), .signature = str_from(macro.signature), .doc = str_from(macro.doc),
        .line = macro.range.line, .col = macro.name_col, .end_col = macro.name_col + (int)macro.name.len,
        .start_line = macro.range.line, .start_col = macro.range.col,
        .last_line = macro.range.end_line, .last_col = macro.range.end_col,
    };
    array_push(&e->result.declarations, decl);
}

static void add_local(Extractor *e, int name, StrView type, int position, int decl_token, int end) {
    const ObjcToken *t = position >= 0 ? token(e, position) : NULL;
    objc_local_add(&e->result.locals, spelling(e, token(e, name)), type, decl_token, end,
                   t ? t->line : 0, t ? t->col : 0);
}

static void fill_property_or_ivar(ObjcExtractDecl *decl, const Extractor *e, ObjcMemberDecl member) {
    decl->name = name_at(e, member.name);
    decl->type = text(e, member.type_start, member.type_end);
    decl->signature = text(e, member.start, member.end);
    decl->doc = member_doc(e, member.start, member.end);
    set_name(decl, e, member.name);
    set_range(decl, e, member.start, member.end);
}

static void parse_ivars(Extractor *e, int start, int end, StrView container) {
    for (int k = start; k < end;) {
        ObjcMemberDecl member = objc_next_ivar(e->source, e->lex, k, end);
        k = member.next;
        if (member.name < 0) continue;
        ObjcExtractDecl decl = {.kind = OBJC_COMPLETE_IVAR, .container = str_from(container), .depth = 1};
        fill_property_or_ivar(&decl, e, member);
        array_push(&e->result.declarations, decl);
    }
}

static int parse_property(Extractor *e, int start, StrView container, bool implementation) {
    ObjcMemberDecl member = objc_property(e->source, e->lex, start);
    if (member.name >= 0) {
        ObjcExtractDecl decl = {
            .kind = OBJC_COMPLETE_PROPERTY, .container = str_from(container), .definition = implementation,
            .class_member = member.class_member, .depth = 1,
        };
        fill_property_or_ivar(&decl, e, member);
        array_push(&e->result.declarations, decl);
    }
    return member.next;
}

static int parse_method(Extractor *e, int start, StrView container, StrView category) {
    ObjcMethodDecl method = objc_method(e->source, e->lex, start, e->want_locals);
    const ObjcMemberDecl member = method.member;
    if (member.name >= 0) {
        ObjcExtractDecl decl = {
            .kind = OBJC_COMPLETE_METHOD, .name = method.selector, .container = str_from(container),
            .category = str_from(category), .class_member = member.class_member, .doc = doc_above(e, start),
            .depth = 1, .type = member.type_start < 0 ? str_from_cstr("id") : text(e, member.type_start, member.type_end),
            .variadic = method.variadic, .signature = text(e, start, method.signature_end),
            .definition = method.body >= 0,
        };
        str_init(&method.selector);
        bool collect = e->want_locals && method.body >= 0 && member.end > method.body;
        for (size_t i = 0; i < method.params.len; ++i) {
            const ObjcMethodParam *param = &method.params.items[i];
            ObjcExtractParam p = {
                .keyword = name_at(e, param->keyword), .name = name_at(e, param->name),
                .type = param->type_start < 0 ? str_from_cstr("id") : text(e, param->type_start, param->type_end),
            };
            if (collect && p.name.len) {
                int position = param->local_token;
                add_local(e, param->name, str_view(&p.type), position, position >= 0 ? position : method.body, member.end);
            }
            array_push(&decl.params, p);
        }
        if (collect) objc_collect_locals(e->source, e->lex, method.body, member.end, &e->result.locals);
        set_name(&decl, e, member.name);
        set_range(&decl, e, start, member.end);
        array_push(&e->result.declarations, decl);
    }
    objc_method_free(&method);
    return member.next;
}

static void aggregate_members(Extractor *e, ObjcAggregateDecl aggregate, StrView owner) {
    bool enumeration = aggregate.kind == OBJC_AGGREGATE_ENUM;
    for (int k = aggregate.members_start; k < aggregate.members_end;) {
        ObjcAggregateMember member = objc_aggregate_member(e->source, e->lex, k, aggregate.members_end, aggregate.kind);
        ObjcMemberDecl span = member.declaration;
        k = span.next;
        if (span.name < 0) continue;
        ObjcExtractDecl decl = {
            .kind = enumeration ? OBJC_COMPLETE_ENUM_CONST : OBJC_COMPLETE_FIELD,
            .name = name_at(e, span.name), .container = str_from(owner),
            .type = enumeration ? str_from(owner) : text(e, span.type_start, span.type_end),
            .doc = member_doc(e, span.start, member.trailing_doc),
            .signature = text(e, span.start, member.signature_end), .depth = 1,
        };
        set_name(&decl, e, span.name);
        set_range(&decl, e, span.start, span.end);
        array_push(&e->result.declarations, decl);
    }
}

static void parse_function(Extractor *e, ObjcCDecl *parsed, int start, int end, int body, bool member) {
    ObjcExtractDecl decl = {
        .kind = OBJC_COMPLETE_FUNCTION, .name = name_at(e, parsed->function_name), .doc = doc_above(e, start),
        .definition = body >= 0, .type = parsed->return_type, .variadic = parsed->variadic,
        .signature = text(e, start, parsed->signature_end), .depth = member ? 1 : 0,
    };
    str_init(&parsed->return_type);
    int close = body >= 0 ? match(e, body) : end;
    for (size_t i = 0; i < parsed->declarators.len; ++i) {
        const ObjcCDeclarator *param = &parsed->declarators.items[i];
        ObjcExtractParam p = {.name = name_at(e, param->name), .type = text(e, param->type_start, param->type_end)};
        if (e->want_locals && body >= 0 && param->name >= 0) {
            add_local(e, param->name, str_view(&p.type), param->name, param->name, close);
        }
        array_push(&decl.params, p);
    }
    set_name(&decl, e, parsed->function_name);
    set_range(&decl, e, start, close);
    array_push(&e->result.declarations, decl);
    if (e->want_locals && body >= 0) objc_collect_locals(e->source, e->lex, body, close, &e->result.locals);
}

static void parse_variables(Extractor *e, const ObjcCDecl *parsed, int start, int end) {
    if (!parsed->declarators.len) return;
    const ObjcCDeclarator *first = &parsed->declarators.items[0];
    Str base = text(e, first->type_start, first->type_end);
    Str signature = text(e, start, end);
    Str doc = doc_above(e, start);
    for (size_t i = 0; i < parsed->declarators.len; ++i) {
        const ObjcCDeclarator *variable = &parsed->declarators.items[i];
        ObjcExtractDecl decl = {
            .kind = OBJC_COMPLETE_VARIABLE, .name = name_at(e, variable->name),
            .type = str_from(i ? objc_type_name(str_view(&base)) : str_view(&base)),
            .doc = str_from(str_view(&doc)), .signature = str_from(str_view(&signature)),
        };
        if (i) {
            Str extra = text(e, variable->type_start, variable->type_end);
            str_push(&decl.type, ' ');
            str_append(&decl.type, str_view(&extra));
            str_free(&extra);
        }
        set_name(&decl, e, variable->name);
        set_range(&decl, e, start, end);
        array_push(&e->result.declarations, decl);
    }
    str_free(&doc);
    str_free(&signature);
    str_free(&base);
}

static int parse_c_decl(Extractor *e, int start, bool member) {
    ObjcDeclExtent extent = objc_c_extent(e->source, e->lex, start, e->count);
    if (extent.standalone_macro) return extent.next;
    ObjcAggregateDecl aggregate = objc_aggregate_decl(e->source, e->lex, start, extent.end);
    if (aggregate.kind == OBJC_AGGREGATE_NONE) {
        ObjcCDecl parsed = objc_c_declarators(e->source, e->lex, start, extent.end, extent.body);
        if (parsed.function_name >= 0) parse_function(e, &parsed, start, extent.end, extent.body, member);
        else parse_variables(e, &parsed, start, extent.end);
        objc_c_decl_free(&parsed);
    } else if (aggregate.name >= 0) {
        ObjcExtractDecl decl = {
            .kind = aggregate.kind == OBJC_AGGREGATE_ENUM ? OBJC_COMPLETE_ENUM :
                    aggregate.kind == OBJC_AGGREGATE_STRUCT ? OBJC_COMPLETE_STRUCT : OBJC_COMPLETE_TYPEDEF,
            .name = name_at(e, aggregate.name), .doc = doc_above(e, start),
            .signature = text(e, start, aggregate.signature_end),
        };
        if (aggregate.type_start >= 0) decl.type = text(e, aggregate.type_start, aggregate.type_end);
        if (aggregate.abbreviated_signature) {
            str_append_cstr(&decl.signature, " { ... } ");
            str_append(&decl.signature, str_view(&decl.name));
        }
        set_name(&decl, e, aggregate.name);
        set_range(&decl, e, start, extent.end);
        array_push(&e->result.declarations, decl);
        if (aggregate.members_start >= 0) aggregate_members(e, aggregate, str_view(&decl.name));
    }
    return extent.next;
}

static int skip_statement(Extractor *e, int start) {
    return objc_skip_to(e->source, e->lex, start, e->count, SV_LIT(";"));
}

static int parse_members(Extractor *e, int k, StrView container, bool implementation, StrView category) {
    while (k < e->count) {
        const ObjcToken *t = token(e, k);
        StrView word = spelling(e, t);
        int before = k;
        if (t->kind == OBJC_TOKEN_AT_WORD) {
            if (sv_eq_cstr(word, "@end") || sv_eq_cstr(word, "@interface") ||
                sv_eq_cstr(word, "@implementation") || sv_eq_cstr(word, "@protocol")) return k;
            if (sv_eq_cstr(word, "@property")) k = parse_property(e, k, container, implementation);
            else if (sv_eq_cstr(word, "@synthesize") || sv_eq_cstr(word, "@dynamic")) k = skip_statement(e, k) + 1;
            else ++k;
        } else if (t->kind == OBJC_TOKEN_PUNCT && (sv_eq_cstr(word, "-") || sv_eq_cstr(word, "+"))) {
            k = parse_method(e, k, container, category);
        } else if (t->kind == OBJC_TOKEN_PUNCT && (sv_eq_cstr(word, ";") || sv_eq_cstr(word, "}") || sv_eq_cstr(word, ")"))) {
            ++k;
        } else {
            k = parse_c_decl(e, k, container.len != 0);
        }
        if (k <= before) k = before + 1;
    }
    return k;
}

static int parse_container(Extractor *e, int start, bool protocol) {
    ObjcClassHead head = protocol ? objc_protocol_head(e->source, e->lex, start)
                                  : objc_class_head(e->source, e->lex, start);
    int k = head.body;
    if (head.name < 0) {
        strlist_free(&head.protocols);
        return k;
    }
    ObjcExtractDecl decl = {
        .kind = protocol ? OBJC_COMPLETE_PROTOCOL : head.category ? OBJC_COMPLETE_CATEGORY : OBJC_COMPLETE_CLASS,
        .name = name_at(e, head.name), .doc = doc_above(e, start), .signature = text(e, start, head.body),
        .definition = head.implementation, .category = str_from(head.category_name),
        .super_name = str_from(head.superclass), .protocols = head.protocols,
    };
    set_name(&decl, e, head.name);
    size_t self = e->result.declarations.len;
    array_push(&e->result.declarations, decl);
    StrView name = str_view(&decl.name);
    if (!protocol && at(e, k, SV_LIT("{"))) {
        int close = match(e, k);
        if (close > k) {
            parse_ivars(e, k + 1, close, name);
            k = close + 1;
        }
    }
    k = parse_members(e, k, name, head.implementation, head.category ? str_view(&decl.category) : (StrView){0});
    bool ended = at(e, k, SV_LIT("@end"));
    set_range(&e->result.declarations.items[self], e, start, protocol || ended ? k : k - 1);
    return ended ? k + 1 : k;
}

ObjcExtraction objc_extract(StrView source, const ObjcLex *lex, bool collect_locals) {
    Extractor e = {.source = source, .lex = lex, .count = (int)lex->significant.len, .want_locals = collect_locals};
    objc_scan_preprocessor(source, lex, (ObjcPreprocessorVisitor){&e, import_file, add_macro});
    for (int k = 0; k < e.count;) {
        int before = k;
        const ObjcToken *t = token(&e, k);
        StrView word = spelling(&e, t);
        if (t->kind == OBJC_TOKEN_AT_WORD) {
            if (sv_eq_cstr(word, "@interface") || sv_eq_cstr(word, "@implementation")) k = parse_container(&e, k, false);
            else if (sv_eq_cstr(word, "@protocol")) k = parse_container(&e, k, true);
            else if (sv_eq_cstr(word, "@class") || sv_eq_cstr(word, "@compatibility_alias")) k = skip_statement(&e, k) + 1;
            else if (sv_eq_cstr(word, "@import")) {
                int end = skip_statement(&e, k);
                Str name = text(&e, k + 1, end);
                Str spec = str_from_cstr("@");
                str_append(&spec, str_view(&name));
                array_push(&e.result.imports, spec);
                str_free(&name);
                k = end + 1;
            } else ++k;
        } else if (t->kind == OBJC_TOKEN_PUNCT && (sv_eq_cstr(word, "}") || sv_eq_cstr(word, ")") ||
                   sv_eq_cstr(word, "]") || sv_eq_cstr(word, ";"))) {
            ++k;
        } else {
            k = parse_c_decl(&e, k, false);
        }
        if (k <= before) k = before + 1;
    }
    objc_decl_index_init(&e.result.index);
    for (size_t i = 0; i < e.result.declarations.len; ++i) {
        const ObjcExtractDecl *decl = &e.result.declarations.items[i];
        StrView container = decl->kind == OBJC_COMPLETE_CATEGORY ? SV_LIT("") : str_view(&decl->container);
        objc_decl_index_add(&e.result.index, (int)i, str_view(&decl->name), container);
    }
    return e.result;
}

ObjcExtraction objc_extract_file_text(StrView source) {
    ObjcLex lex = objc_lex(source);
    ObjcExtraction result = objc_extract(source, &lex, false);
    objc_lex_free(&lex);
    return result;
}

void objc_extraction_free(ObjcExtraction *extraction) {
    objc_decl_index_free(&extraction->index);
    for (size_t i = 0; i < extraction->declarations.len; ++i) {
        ObjcExtractDecl *decl = &extraction->declarations.items[i];
        str_free(&decl->name);
        str_free(&decl->container);
        str_free(&decl->category);
        str_free(&decl->super_name);
        str_free(&decl->type);
        str_free(&decl->signature);
        str_free(&decl->doc);
        strlist_free(&decl->protocols);
        for (size_t j = 0; j < decl->params.len; ++j) {
            ObjcExtractParam *param = &decl->params.items[j];
            str_free(&param->keyword);
            str_free(&param->type);
            str_free(&param->name);
        }
        array_free(&decl->params);
    }
    array_free(&extraction->declarations);
    strlist_free(&extraction->imports);
    objc_locals_free(&extraction->locals);
}
