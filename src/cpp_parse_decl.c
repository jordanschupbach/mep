#include "cpp_parse_decl.h"

static CppExprToken at(const CppExprParser *p, size_t index) {
    CppExprToken token;
    p->token_at(p->context, index, &token);
    return token;
}
static CppExprToken current(const CppExprParser *p) { return at(p, *p->index); }
static CppPos previous_end(const CppExprParser *p) { return at(p, *p->index ? *p->index - 1 : 0).end; }
static bool same(CppExprToken token, const char *text) { return sv_eq_cstr(token.token.text, text); }
static bool op(const CppExprParser *p, const char *text) {
    const CppExprToken token = current(p);
    return token.token.kind == CPP_LEX_OP && same(token, text);
}
static bool eat(const CppExprParser *p, CppLexKind kind, const char *text) {
    return cpp_scan_consume(p->index, current(p).token, kind, text);
}
static bool eat_op(const CppExprParser *p, const char *text) { return eat(p, CPP_LEX_OP, text); }
static bool end(const CppExprParser *p) { return current(p).token.kind == CPP_LEX_END; }
static void next(const CppExprParser *p) { cpp_scan_advance(p->index, current(p).token.kind); }
static void skip_group(const CppExprParser *p) { *p->index = cpp_scan_skip_balanced(p->scan, *p->index); }

static CppNodeFields *node(const CppExprParser *p, CppNodeKind kind, StrView name, CppPos start) {
    CppNodeFields *out = p->make_node(p->context, kind, name, (StrView){0}, NULL, 0);
    out->start = start;
    return out;
}

static void declarator_prefix(const CppStmtParser *s, CppDeclaratorFields *d) {
    const CppExprParser *p = s->expr;
    d->type_suffix_start = *p->index;
    for (;;) {
        cpp_parse_attributes(p, NULL, NULL);
        if (eat_op(p, "*")) {
            d->ptr_depth++;
            continue;
        }
        if (eat_op(p, "&") || eat_op(p, "&&")) {
            d->is_ref = true;
            continue;
        }
        if (eat(p, CPP_LEX_KEYWORD, "const") || eat(p, CPP_LEX_KEYWORD, "volatile") ||
            eat(p, CPP_LEX_KEYWORD, "__restrict") || eat(p, CPP_LEX_KEYWORD, "__restrict__"))
            continue;
        // The qualified-name scan may stop on either token of Class::*.
        const size_t after = cpp_scan_qualified_name(p->scan, p->template_names, *p->index);
        if (after > *p->index && same(at(p, after), "*")) {
            *p->index = after + 1;
            d->ptr_depth++;
            continue;
        }
        if (after > *p->index && same(at(p, after), "::") && same(at(p, after + 1), "*")) {
            *p->index = after + 2;
            d->ptr_depth++;
            continue;
        }
        break;
    }
    d->type_suffix_end = *p->index;
    if (eat_op(p, "...")) d->is_pack = true;
}

static bool parenthesized_declarator(const CppExprParser *p) {
    if (!op(p, "(")) return false;
    const CppExprToken following = at(p, *p->index + 1);
    return same(following, "*") || same(following, "&") || same(following, "(") ||
           (following.token.kind == CPP_LEX_IDENT && same(at(p, *p->index + 2), ")") &&
            same(at(p, *p->index + 3), "("));
}

static void structured_bindings(const CppExprParser *p, CppParserNodes *out) {
    next(p);
    while (!end(p) && !op(p, "]")) {
        const CppExprToken token = current(p);
        if (token.token.kind == CPP_LEX_IDENT) {
            CppNodeFields *binding = node(p, CPP_NODE_Variable, token.token.text, token.start);
            binding->name_pos = token.start;
            binding->name_end = token.end;
            binding->end = token.end;
            array_push(out, binding);
        }
        next(p);
    }
    eat_op(p, "]");
}

static void function_qualifiers(const CppStmtParser *s, CppDeclarator *decl) {
    const CppExprParser *p = s->expr;
    const size_t start = *p->index;
    for (;;) {
        if (eat(p, CPP_LEX_KEYWORD, "const")) {
            decl->fields.is_const_method = true;
        } else if (eat(p, CPP_LEX_KEYWORD, "volatile") || eat_op(p, "&") || eat_op(p, "&&")) {
            continue;
        } else if (eat(p, CPP_LEX_KEYWORD, "noexcept")) {
            decl->fields.is_noexcept = true;
            if (op(p, "(")) skip_group(p);
        } else if (eat(p, CPP_LEX_KEYWORD, "throw")) {
            if (op(p, "(")) skip_group(p);
        } else if (eat(p, CPP_LEX_IDENT, "override")) {
            decl->fields.is_override = true;
        } else if (eat(p, CPP_LEX_IDENT, "final")) {
            continue;
        } else if (current(p).token.kind == CPP_LEX_KEYWORD && same(current(p), "requires")) {
            cpp_parse_requires(p, false);
        } else if (!cpp_parse_attributes(p, NULL, NULL) && !cpp_parse_skip_macro(p)) {
            break;
        }
    }
    if (eat_op(p, "->")) {
        if (decl->trailing_return) s->discard(decl->trailing_return);
        decl->trailing_return = cpp_parse_type_id(s, false);
    }
    str_free(&decl->trailing);
    decl->trailing = cpp_scan_spell(p->scan, start, *p->index);
}

static void parse_declarator(const CppStmtParser *s, CppDeclarator *decl, bool abstract_ok, bool allow_suffix) {
    const CppExprParser *p = s->expr;
    CppDeclaratorFields *d = &decl->fields;
    d->start = current(p).start;
    declarator_prefix(s, d);
    if (allow_suffix && parenthesized_declarator(p)) {
        next(p);
        parse_declarator(s, decl, abstract_ok, true);
        if (!eat_op(p, ")")) cpp_parse_error(p, "expected-paren", SV_LIT("Expected ')' to close this declarator"));
    } else if (current(p).token.kind == CPP_LEX_KEYWORD && same(current(p), "operator")) {
        decl->name.spelled = cpp_parse_operator_name(p);
        decl->name.last = str_from(str_view(&decl->name.spelled));
        decl->name.name_pos = d->start;
        decl->name.name_end = previous_end(p);
        decl->name.valid = true;
    } else if (op(p, "[")) {
        structured_bindings(p, &decl->bindings);
        d->valid = true;
    } else if (cpp_scan_qualified_name(p->scan, p->template_names, *p->index) > *p->index) {
        cpp_parse_qualified_name(p, &decl->name);
        if (current(p).token.kind == CPP_LEX_KEYWORD && same(current(p), "operator")) {
            str_free(&decl->name.last);
            decl->name.last = cpp_parse_operator_name(p);
            str_append(&decl->name.spelled, str_view(&decl->name.last));
        }
    } else if (!abstract_ok) {
        return;
    }
    d->valid = d->valid || decl->name.valid || abstract_ok;
    for (;;) {
        if (allow_suffix && op(p, "(")) {
            if (!d->is_function && decl->name.valid &&
                cpp_scan_constructor_arguments(p->scan, p->template_names, *p->index)) {
                const CppPos start = current(p).start;
                next(p);
                CppNodeFields *init = node(p, CPP_NODE_Call, (StrView){0}, start);
                cpp_parse_call_arguments(p, init);
                if (!eat_op(p, ")"))
                    cpp_parse_error(p, "expected-paren", SV_LIT("Expected ')' to close these arguments"));
                init->end = previous_end(p);
                if (decl->initializer) s->discard(decl->initializer);
                decl->initializer = init;
                d->has_initializer = true;
                break;
            }
            d->is_function = true;
            next(p);
            cpp_parse_parameters(s, &decl->params);
            if (!eat_op(p, ")"))
                cpp_parse_error(p, "expected-paren", SV_LIT("Expected ')' to close this parameter list"));
            function_qualifiers(s, decl);
        } else if (op(p, "[")) {
            d->is_array = true;
            skip_group(p);
        } else if (!(decl->name.valid && cpp_parse_skip_macro(p)) && !cpp_parse_attributes(p, NULL, NULL)) {
            break;
        }
    }
    d->end = previous_end(p);
}

void cpp_parse_declarator(const CppStmtParser *s, CppDeclarator *out, bool abstract_ok, bool allow_suffix) {
    *out = (CppDeclarator){0};
    parse_declarator(s, out, abstract_ok, allow_suffix);
}

static void free_nodes(const CppStmtParser *s, CppParserNodes *nodes) {
    for (size_t i = 0; i < nodes->len; i++) s->discard(nodes->items[i]);
    array_free(nodes);
}

void cpp_declarator_free(const CppStmtParser *s, CppDeclarator *decl) {
    cpp_parsed_name_free(&decl->name);
    str_free(&decl->trailing);
    free_nodes(s, &decl->params);
    free_nodes(s, &decl->bindings);
    if (decl->trailing_return) s->discard(decl->trailing_return);
    if (decl->initializer) s->discard(decl->initializer);
}

static void trim_parameter_name(Str *type, const CppParsedName *name) {
    const size_t length = name->last.len;
    if (!name->valid || !length || type->len <= length) return;
    size_t i = type->len - length;
    if (!sv_eq(sv_make(type->ptr + i, length), str_view(&name->last))) return;
    while (i && type->ptr[i - 1] == ' ') i--;
    str_erase(type, i, type->len - i);
}

void cpp_parse_parameters(const CppStmtParser *s, CppParserNodes *out) {
    const CppExprParser *p = s->expr;
    while (!end(p) && !op(p, ")")) {
        if (op(p, "...")) {
            const CppExprToken dots = current(p);
            CppNodeFields *pack = node(p, CPP_NODE_Param, (StrView){0}, dots.start);
            pack->end = dots.end;
            pack->is_variadic = true;
            array_push(out, pack);
            next(p);
            eat_op(p, ",");
            continue;
        }
        const size_t start = *p->index;
        CppSpecifierFlags flags;
        CppNodeFields *type, *embedded;
        cpp_parse_specifiers(s, true, &flags, &type, &embedded, NULL, NULL);
        if (embedded) s->discard(embedded);
        CppDeclarator decl;
        cpp_parse_declarator(s, &decl, true, true);
        while (current(p).token.kind == CPP_LEX_IDENT) {
            if (!decl.name.valid) {
                const CppExprToken name = current(p);
                str_free(&decl.name.last);
                decl.name.last = str_from(name.token.text);
                decl.name.name_pos = name.start;
                decl.name.name_end = name.end;
                decl.name.valid = true;
            }
            next(p);
        }
        CppNodeFields *param = node(p, CPP_NODE_Param, str_view(&decl.name.last), at(p, start).start);
        param->name_pos = decl.name.name_pos;
        param->name_end = decl.name.name_end;
        param->is_variadic = decl.fields.is_pack;
        if (!type) type = p->make_node(p->context, CPP_NODE_Type, (StrView){0}, (StrView){0}, NULL, 0);
        type->ptr_depth = decl.fields.ptr_depth;
        type->is_ref = decl.fields.is_ref;
        Str spelling = cpp_scan_spell(p->scan, start, *p->index);
        trim_parameter_name(&spelling, &decl.name);
        s->type_spelling(type, str_view(&spelling));
        str_free(&spelling);
        p->insert_child(param, type, false);
        if (eat_op(p, "=")) p->insert_child(param, cpp_parse_assignment(p), false);
        param->end = previous_end(p);
        array_push(out, param);
        cpp_declarator_free(s, &decl);
        if (!eat_op(p, ",")) break;
    }
}

CppNodeFields *cpp_parse_type_id(const CppStmtParser *s, bool allocation) {
    const CppExprParser *p = s->expr;
    const size_t start = *p->index;
    CppSpecifierFlags flags;
    CppNodeFields *type, *embedded;
    cpp_parse_specifiers(s, true, &flags, &type, &embedded, NULL, NULL);
    if (!flags.have_type && !embedded) {
        if (type) s->discard(type);
        *p->index = start;
        return NULL;
    }
    if (embedded) s->discard(embedded);
    // A new-type-id stops before the allocation's argument list.
    CppDeclarator decl;
    cpp_parse_declarator(s, &decl, true, !allocation);
    if (!type) type = p->make_node(p->context, CPP_NODE_Type, (StrView){0}, (StrView){0}, NULL, 0);
    type->ptr_depth = decl.fields.ptr_depth;
    type->is_ref = decl.fields.is_ref;
    Str spelling = cpp_scan_spell(p->scan, start, *p->index);
    s->type_spelling(type, str_view(&spelling));
    str_free(&spelling);
    type->start = at(p, start).start;
    type->end = previous_end(p);
    cpp_declarator_free(s, &decl);
    return type;
}

static void lambda_captures(const CppStmtParser *s, CppParserNodes *params, CppParserNodes *kids) {
    const CppExprParser *p = s->expr;
    if (!eat_op(p, "[")) return;
    while (!end(p) && !op(p, "]")) {
        const CppExprToken capture = current(p);
        if (op(p, "*")) {
            const CppExprToken following = at(p, *p->index + 1);
            if (following.token.kind == CPP_LEX_KEYWORD && same(following, "this")) {
                next(p);
                next(p);
                continue;
            }
        }
        next(p);
        if (capture.token.kind != CPP_LEX_IDENT) continue;

        const bool init = op(p, "=") || op(p, "{");
        const StrView name = capture.token.text;
        CppNodeFields *binding =
            p->make_node(p->context, init ? CPP_NODE_Param : CPP_NODE_Id, name, init ? (StrView){0} : name, NULL, 0);
        binding->start = binding->name_pos = capture.start;
        binding->end = binding->name_end = capture.end;
        if (init) {
            CppNodeFields *type = p->make_node(p->context, CPP_NODE_Type, (StrView){0}, (StrView){0}, NULL, 0);
            p->insert_child(binding, type, false);
            array_push(params, binding);
            // The initializer is a use in the enclosing scope, while its binding is a lambda parameter.
            CppNodeFields *value = eat_op(p, "=") ? cpp_parse_assignment(p) : cpp_parse_braced_init(p);
            array_push(kids, value);
        } else {
            array_push(kids, binding);
        }
    }
    if (!eat_op(p, "]"))
        cpp_parse_error(p, "expected-bracket", SV_LIT("Expected ']' to close this lambda's capture list"));
}

CppNodeFields *cpp_parse_lambda(const CppStmtParser *s) {
    const CppExprParser *p = s->expr;
    const size_t start = *p->index;
    const CppPos start_pos = current(p).start;
    CppParserNodes params = {0}, kids = {0};
    lambda_captures(s, &params, &kids);
    Str capture_text = cpp_scan_spell(p->scan, start, *p->index);
    CppNodeFields *lambda =
        p->make_node(p->context, CPP_NODE_Lambda, (StrView){0}, str_view(&capture_text), kids.items, kids.len);
    array_free(&kids);
    str_free(&capture_text);
    lambda->start = start_pos;
    if (op(p, "<")) {
        ++*p->no_greater;
        int angle = 0;
        do {
            if (op(p, "<")) angle++;
            if (op(p, ">")) angle--;
            next(p);
        } while (!end(p) && angle > 0);
        --*p->no_greater;
    }
    cpp_parse_requires(p, false);
    if (eat_op(p, "(")) {
        cpp_parse_parameters(s, &params);
        if (!eat_op(p, ")"))
            cpp_parse_error(p, "expected-paren", SV_LIT("Expected ')' to close this lambda's parameters"));
    }
    s->template_parameters(lambda, params.items, params.len, true);
    array_free(&params);
    for (;;) {
        if (eat(p, CPP_LEX_KEYWORD, "mutable") || eat(p, CPP_LEX_KEYWORD, "constexpr") ||
            eat(p, CPP_LEX_KEYWORD, "consteval") || eat(p, CPP_LEX_KEYWORD, "static"))
            continue;
        if (eat(p, CPP_LEX_KEYWORD, "noexcept")) {
            if (op(p, "(")) skip_group(p);
            continue;
        }
        const CppExprToken token = current(p);
        if (token.token.kind == CPP_LEX_KEYWORD && same(token, "requires")) {
            cpp_parse_requires(p, false);
            continue;
        }
        if (!cpp_parse_attributes(p, NULL, NULL) && !cpp_parse_skip_macro(p)) break;
    }
    if (eat_op(p, "->")) p->insert_child(lambda, cpp_parse_type_id(s, false), false);
    if (op(p, "{")) cpp_parse_block_into(s, lambda);
    lambda->end = previous_end(p);
    return lambda;
}

static CppNodeFields *empty_type(const CppExprParser *p) {
    return p->make_node(p->context, CPP_NODE_Type, (StrView){0}, (StrView){0}, NULL, 0);
}

static void member_initializers(const CppStmtParser *s, CppNodeFields *function) {
    const CppExprParser *p = s->expr;
    if (!eat_op(p, ":")) return;
    while (!end(p) && !op(p, "{")) {
        const CppPos start = current(p).start;
        CppParsedName name;
        cpp_parse_qualified_name(p, &name);
        CppNodeFields *init = node(p, CPP_NODE_MemberInit, str_view(&name.last), start);
        init->name_pos = name.name_pos;
        init->name_end = name.name_end;
        if (eat_op(p, "(")) {
            cpp_parse_call_arguments(p, init);
            eat_op(p, ")");
        } else if (op(p, "{")) {
            p->insert_child(init, cpp_parse_braced_init(p), false);
        }
        eat_op(p, "...");
        init->end = previous_end(p);
        if (name.valid)
            p->insert_child(function, init, false);
        else {
            next(p);
            s->discard(init);
        }
        cpp_parsed_name_free(&name);
        if (!eat_op(p, ",")) break;
    }
}

static CppNodeFields *build_declaration(const CppStmtParser *s, const CppSpecifierFlags *spec,
                                        CppNodeFields **spec_type, CppDeclarator *d, bool in_class, StrView access,
                                        CppPos start) {
    const CppExprParser *p = s->expr;
    const bool function = d->fields.is_function;
    const CppNodeKind kind = function           ? CPP_NODE_Function
                             : spec->is_typedef ? CPP_NODE_Typedef
                             : in_class         ? CPP_NODE_Field
                                                : CPP_NODE_Variable;
    CppNodeFields *decl = p->make_node(p->context, kind, str_view(&d->name.last), access, NULL, 0);
    decl->start = start;
    decl->name_pos = d->name.name_pos;
    decl->name_end = d->name.name_end;
    decl->is_template = spec->is_template;
    decl->is_static = spec->is_static;
    decl->is_extern = spec->is_extern;
    decl->is_constexpr = spec->is_constexpr;
    decl->is_inline = spec->is_inline;
    s->tag_details(decl, str_view(&d->name.spelled), (StrView){0});

    CppNodeFields *type;
    if (function) {
        s->template_parameters(decl, d->params.items, d->params.len, true);
        d->params.len = 0;
        Str suffix = {0};
        for (size_t i = d->fields.type_suffix_start; i < d->fields.type_suffix_end && i < p->scan.count; i++) {
            const CppExprToken token = at(p, i);
            if (token.token.kind == CPP_LEX_END) break;
            if (!same(token, "*") && !same(token, "&") && !same(token, "&&") && !same(token, "const")) break;
            if (same(token, "const")) str_push(&suffix, ' ');
            str_append(&suffix, token.token.text);
        }
        s->function_details(decl, str_view(&d->trailing), str_view(&suffix));
        str_free(&suffix);
        decl->is_virtual = spec->is_virtual;
        decl->is_explicit = spec->is_explicit;
        decl->is_const = d->fields.is_const_method;
        decl->is_override = d->fields.is_override;
        decl->is_noexcept = d->fields.is_noexcept;
        if (d->trailing_return) {
            type = d->trailing_return;
            d->trailing_return = NULL;
        } else {
            type = *spec_type;
            *spec_type = NULL;
        }
        if (!type) type = empty_type(p);
    } else {
        decl->is_mutable = spec->is_mutable;
        type = *spec_type ? s->clone_type(*spec_type) : empty_type(p);
        type->is_const = spec->is_const;
        if (d->fields.is_array) s->array_type(type);
    }
    type->ptr_depth = d->fields.ptr_depth;
    type->is_ref = d->fields.is_ref;
    p->insert_child(decl, type, false);
    return decl;
}

static CppNodeFields *declaration_initializer(const CppExprParser *p, CppNodeFields *decl, CppDeclarator *d,
                                              bool in_class) {
    if (d->fields.has_initializer && d->initializer) {
        CppNodeFields *init = d->initializer;
        d->initializer = NULL;
        return init;
    }
    if (eat_op(p, "=")) {
        const CppExprToken token = current(p);
        if (eat(p, CPP_LEX_KEYWORD, "delete")) {
            decl->is_deleted = true;
            if (op(p, "(")) skip_group(p);
        } else if (eat(p, CPP_LEX_KEYWORD, "default")) {
            decl->is_defaulted = true;
        } else if (d->fields.is_function && token.token.kind == CPP_LEX_NUMBER && same(token, "0")) {
            decl->is_pure = true;
            next(p);
        } else {
            return op(p, "{") ? cpp_parse_braced_init(p) : cpp_parse_assignment(p);
        }
    } else if (!d->fields.is_function) {
        if (op(p, "{")) return cpp_parse_braced_init(p);
        if (in_class && eat_op(p, ":")) return cpp_parse_assignment(p);
    }
    return NULL;
}

static bool function_definition_ahead(const CppExprParser *p) {
    const CppExprToken token = current(p);
    return (token.token.kind == CPP_LEX_KEYWORD && same(token, "try")) || op(p, "{") || op(p, ":");
}

static void function_definition(const CppStmtParser *s, CppNodeFields *decl) {
    const CppExprParser *p = s->expr;
    if (op(p, ":")) member_initializers(s, decl);
    if (eat(p, CPP_LEX_KEYWORD, "try") && op(p, ":")) member_initializers(s, decl);
    if (op(p, "{")) {
        decl->is_definition = true;
        cpp_parse_block_into(s, decl);
        for (;;) {
            const CppExprToken handler = current(p);
            if (handler.token.kind != CPP_LEX_KEYWORD || !same(handler, "catch")) break;
            s->append(decl, cpp_parse_catch(s), CPP_STMT_HANDLER);
        }
    }
}

static void collect_attribute(void *context, CppNodeFields *attribute) {
    CppParserNodes *attributes = context;
    array_push(attributes, attribute);
}

CppNodeFields *cpp_parse_simple_declaration(const CppStmtParser *s, bool in_class, StrView access,
                                            CppNodeFields *const *attributes, size_t count) {
    const CppExprParser *p = s->expr;
    const size_t start = *p->index;
    CppSpecifierFlags spec;
    CppNodeFields *type, *embedded, *result = NULL;
    CppParserNodes extra = {0}, results = {0};
    cpp_parse_specifiers(s, false, &spec, &type, &embedded, &extra, collect_attribute);
    if (eat_op(p, ";")) {
        if (embedded) {
            if (access.len) s->set_value(embedded, access);
            result = embedded;
            embedded = NULL;
        } else if (!spec.have_type) {
            result = node(p, CPP_NODE_Empty, (StrView){0}, at(p, start).start);
        } else {
            result =
                p->make_node(p->context, CPP_NODE_Class, type ? p->name(type) : (StrView){0}, SV_LIT("class"), NULL, 0);
            result->start = at(p, start).start;
            result->end = previous_end(p);
        }
        goto done;
    }
    const CppExprToken following = current(p);
    if (*p->index == start && !spec.have_type && !spec.is_typedef && following.token.kind != CPP_LEX_IDENT &&
        !op(p, "~") && !op(p, "*") && !op(p, "&") && !op(p, "::") &&
        !(following.token.kind == CPP_LEX_KEYWORD && same(following, "operator")))
        goto done;

    for (;;) {
        const size_t before = *p->index;
        CppDeclarator d;
        cpp_parse_declarator(s, &d, false, true);
        if (!d.fields.valid && !d.bindings.len && *p->index == before) {
            cpp_parse_error(p, "syntax-error", SV_LIT("Expected a declarator here"));
            *p->index = cpp_scan_skip_declaration(p->scan, *p->index);
            cpp_declarator_free(s, &d);
            goto done;
        }
        CppNodeFields *decl = build_declaration(s, &spec, &type, &d, in_class, access, at(p, start).start);
        for (size_t i = 0; i < count; i++)
            if (attributes[i]) s->decorate(decl, attributes[i]);
        for (size_t i = 0; i < extra.len; i++) s->decorate(decl, extra.items[i]);
        CppNodeFields *init = declaration_initializer(p, decl, &d, in_class);
        const bool definition = d.fields.is_function && function_definition_ahead(p);
        if (definition) {
            if (init) p->insert_child(decl, init, false);
            init = NULL;
            function_definition(s, decl);
        }
        decl->end = previous_end(p);
        if (definition || (!d.bindings.len && (d.name.last.len || d.fields.is_function))) {
            if (init) p->insert_child(decl, init, false);
            array_push(&results, decl);
        } else {
            for (size_t i = 0; i < d.bindings.len; i++) {
                CppNodeFields *binding = d.bindings.items[i];
                p->insert_child(binding, empty_type(p), false);
                if (init) {
                    p->insert_child(binding, init, false);
                    init = NULL;
                }
                array_push(&results, binding);
            }
            d.bindings.len = 0;
            if (init) s->discard(init);
            s->discard(decl);
        }
        cpp_declarator_free(s, &d);
        if (definition && results.len == 1) {
            result = results.items[0];
            results.len = 0;
            goto done;
        }
        if (definition || !eat_op(p, ",")) break;
    }
    if (!op(p, ";") && !end(p) && !op(p, "}") && !op(p, ")")) {
        cpp_parse_error(p, "expected-semicolon", SV_LIT("Expected ';' after this declaration"));
        *p->index = cpp_scan_skip_declaration(p->scan, *p->index);
    } else {
        eat_op(p, ";");
    }
    if (embedded) {
        array_insert(&results, 0, embedded);
        embedded = NULL;
    }
    if (results.len == 1) {
        result = results.items[0];
        results.len = 0;
    } else if (results.len) {
        result = p->make_node(p->context, CPP_NODE_DeclStmt, (StrView){0}, (StrView){0}, results.items, results.len);
        result->start = at(p, start).start;
        result->end = previous_end(p);
        results.len = 0;
    }

done:
    if (type) s->discard(type);
    if (embedded) s->discard(embedded);
    free_nodes(s, &extra);
    free_nodes(s, &results);
    return result;
}

CppNodeFields *cpp_parse_binding_declaration(const CppStmtParser *s, bool catch_parameter) {
    const CppExprParser *p = s->expr;
    const size_t index = *p->index;
    const CppPos before = current(p).start;
    CppSpecifierFlags spec;
    CppNodeFields *type, *embedded;
    cpp_parse_specifiers(s, catch_parameter, &spec, &type, &embedded, NULL, NULL);
    if (embedded) s->discard(embedded);
    CppDeclarator d;
    cpp_parse_declarator(s, &d, true, true);
    CppNodeFields *result;
    if (!catch_parameter && d.bindings.len) {
        result = node(p, CPP_NODE_DeclStmt, (StrView){0}, at(p, index).start);
        for (size_t i = 0; i < d.bindings.len; i++) p->insert_child(d.bindings.items[i], empty_type(p), false);
        for (size_t i = 0; i < d.bindings.len; i++) p->insert_child(result, d.bindings.items[i], false);
        d.bindings.len = 0;
        if (type) s->discard(type);
    } else {
        result = node(p, catch_parameter ? CPP_NODE_Param : CPP_NODE_Variable, str_view(&d.name.last),
                      catch_parameter ? before : at(p, index).start);
        result->name_pos = d.name.name_pos;
        result->name_end = d.name.name_end;
        if (!type) type = empty_type(p);
        type->ptr_depth = d.fields.ptr_depth;
        type->is_ref = d.fields.is_ref;
        p->insert_child(result, type, false);
    }
    result->end = previous_end(p);
    cpp_declarator_free(s, &d);
    return result;
}
