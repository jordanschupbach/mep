// mep's D server's analysis: see d_lsp_index.h.
#include "d_lsp_index.h"

#include <stdlib.h>
#include <string.h>

#include <tree_sitter/api.h>

#include "base/mem.h"

const TSLanguage *tree_sitter_d(void);

enum { MAX_DEPTH = 4000, MAX_ERRORS = 50 };

typedef struct Ctx {
    int scope;
    int parent;    // enclosing declaration
    int function;  // enclosing function declaration
    bool in_function;
    bool in_aggregate;  // directly in an aggregate's body (members are fields/methods)
    int depth;
} Ctx;

typedef struct Builder {
    StrView text;
    DIndex *ix;
} Builder;

static bool is(TSNode n, const char *type) { return !ts_node_is_null(n) && strcmp(ts_node_type(n), type) == 0; }

static StrView node_text(const Builder *b, TSNode n) {
    const uint32_t s = ts_node_start_byte(n), e = ts_node_end_byte(n);
    return sv_make(b->text.ptr + s, e > s ? e - s : 0);
}

static TSNode first_child_of(TSNode n, const char *type) {
    const uint32_t count = ts_node_child_count(n);
    for (uint32_t i = 0; i < count; ++i) {
        TSNode c = ts_node_child(n, i);
        if (is(c, type)) return c;
    }
    return (TSNode){0};
}

static bool has_child(TSNode n, const char *type) { return !ts_node_is_null(first_child_of(n, type)); }

// Whitespace runs collapsed to one space, the ends trimmed.
static void append_collapsed(Str *out, StrView s) {
    bool space = out->len > 0 && out->ptr[out->len - 1] != ' ' && out->ptr[out->len - 1] != '(';
    bool pending = false;
    for (size_t i = 0; i < s.len; ++i) {
        const char c = s.ptr[i];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            pending = true;
            continue;
        }
        if (pending && space && c != ')' && c != ',') str_push(out, ' ');
        pending = false;
        space = c != '(' && c != '[';
        str_push(out, c);
    }
}

// --- Doc comments ------------------------------------------------------------------

static bool is_doc_comment(StrView c) {
    return sv_starts_with(c, SV_LIT("///")) || (sv_starts_with(c, SV_LIT("/**")) && !sv_eq(c, SV_LIT("/**/"))) ||
           (sv_starts_with(c, SV_LIT("/++")) && !sv_eq(c, SV_LIT("/++/")));
}

static void clean_doc_line(Str *out, StrView line) {
    line = sv_trim(line);
    while (line.len && (line.ptr[0] == '*' || line.ptr[0] == '+')) line = sv_tail(line, 1);
    if (line.len && line.ptr[0] == ' ') line = sv_tail(line, 1);
    line = sv_trim_right(line);
    if (out->len) str_push(out, '\n');
    str_append(out, line);
}

static void append_doc(Str *out, StrView c) {
    if (sv_starts_with(c, SV_LIT("///"))) {
        clean_doc_line(out, sv_tail(c, 3));
        return;
    }
    StrView body = sv_sub(c, 3, c.len >= 5 ? c.len - 5 : 0);
    while (body.len && (body.ptr[body.len - 1] == '*' || body.ptr[body.len - 1] == '+')) --body.len;
    StrView line;
    while (sv_split_next(&body, '\n', &line)) clean_doc_line(out, line);
}

// The ddoc comment right before `decl` (no blank line in between).
static Str doc_before(const Builder *b, TSNode decl) {
    Str doc = STR_INIT;
    TSNode comments[64];
    size_t n = 0;
    TSNode prev = ts_node_prev_sibling(decl);
    uint32_t next_row = ts_node_start_point(decl).row;
    while (!ts_node_is_null(prev) && is(prev, "comment") && n < 64) {
        const StrView c = node_text(b, prev);
        if (!is_doc_comment(c) || ts_node_end_point(prev).row + 1 < next_row) break;
        comments[n++] = prev;
        next_row = ts_node_start_point(prev).row;
        if (!sv_starts_with(c, SV_LIT("///"))) break;
        prev = ts_node_prev_sibling(prev);
    }
    while (n > 0) append_doc(&doc, node_text(b, comments[--n]));
    // Trim leading/trailing blank lines.
    StrView v = sv_trim(str_view(&doc));
    Str trimmed = str_from(v);
    str_free(&doc);
    return trimmed;
}

// --- Building ----------------------------------------------------------------------

static int new_scope(Builder *b, TSNode n, int parent, int owner, bool function) {
    DScope s = {.start = ts_node_start_byte(n), .end = ts_node_end_byte(n), .parent = parent, .owner = owner,
                .function = function};
    array_push(&b->ix->scopes, s);
    return (int)b->ix->scopes.len - 1;
}

static int add_decl(Builder *b, const Ctx *ctx, DDeclKind kind, TSNode name, TSNode whole) {
    DDecl d = {
        .kind = kind,
        .name_start = ts_node_start_byte(name),
        .name_end = ts_node_end_byte(name),
        .start = ts_node_start_byte(whole),
        .end = ts_node_end_byte(whole),
        .scope = ctx->scope,
        .parent = ctx->parent,
        .body_scope = -1,
        .function = ctx->function,
        .local = ctx->in_function,
    };
    d.name = str_from(node_text(b, name));
    DIndex *ix = b->ix;
    const int index = (int)ix->decls.len;
    array_push(&ix->decls, d);
    array_push(&ix->function_flags, 0);
    bool added = false;
    int *head = strmap_put(&ix->by_name, str_view(&ix->decls.items[index].name), &added);
    array_push(&ix->same_name, added ? -1 : *head);
    *head = index;
    return index;
}

static void add_ref(Builder *b, const Ctx *ctx, TSNode id, bool member, int left) {
    DRef r = {.start = ts_node_start_byte(id), .end = ts_node_end_byte(id), .scope = ctx->scope, .decl = -1,
              .left = left, .member = member};
    array_push(&b->ix->refs, r);
}

static void walk(Builder *b, TSNode n, Ctx ctx);

static void walk_children(Builder *b, TSNode n, Ctx ctx);

static void walk_named_except(Builder *b, TSNode n, Ctx ctx, TSNode skip) {
    const uint32_t count = ts_node_named_child_count(n);
    for (uint32_t i = 0; i < count; ++i) {
        TSNode c = ts_node_named_child(n, i);
        if (!ts_node_is_null(skip) && ts_node_eq(c, skip)) continue;
        walk(b, c, ctx);
    }
}

static void mark_function_flag(Builder *b, int function, unsigned char flag) {
    DIndex *ix = b->ix;
    for (int f = function; f >= 0; f = ix->decls.items[f].function) ix->function_flags.items[f] |= flag;
}

static bool protection_private(TSNode n) {
    return has_child(n, "private") || has_child(n, "package");
}

static void set_signature_until(Builder *b, int decl, TSNode whole, TSNode stop, TSNode skip) {
    Str *sig = &b->ix->decls.items[decl].signature;
    const uint32_t count = ts_node_child_count(whole);
    for (uint32_t i = 0; i < count; ++i) {
        TSNode c = ts_node_child(whole, i);
        if (!ts_node_is_null(stop) && ts_node_eq(c, stop)) break;
        if (!ts_node_is_null(skip) && ts_node_eq(c, skip)) continue;
        if (is(c, "comment")) continue;
        if (sig->len && !is(c, "parameters") && !is(c, "template_parameters")) str_push(sig, ' ');
        append_collapsed(sig, node_text(b, c));
    }
}

static void add_template_parameters(Builder *b, TSNode tparams, Ctx *ctx) {
    if (ts_node_is_null(tparams)) return;
    const uint32_t count = ts_node_named_child_count(tparams);
    for (uint32_t i = 0; i < count; ++i) {
        TSNode p = ts_node_named_child(tparams, i);
        TSNode id = first_child_of(p, "identifier");
        if (!ts_node_is_null(id)) add_decl(b, ctx, DK_TEMPLATE_PARAMETER, id, p);
        walk_named_except(b, p, *ctx, id);
    }
}

static void add_parameters(Builder *b, TSNode params, Ctx *ctx) {
    if (ts_node_is_null(params)) return;
    const uint32_t count = ts_node_named_child_count(params);
    for (uint32_t i = 0; i < count; ++i) {
        TSNode p = ts_node_named_child(params, i);
        if (!is(p, "parameter")) {
            walk(b, p, *ctx);
            continue;
        }
        TSNode id = first_child_of(p, "identifier");
        if (!ts_node_is_null(id)) {
            const int d = add_decl(b, ctx, DK_PARAMETER, id, p);
            TSNode type = first_child_of(p, "type");
            if (!ts_node_is_null(type)) str_set(&b->ix->decls.items[d].type, node_text(b, type));
            append_collapsed(&b->ix->decls.items[d].signature, node_text(b, p));
        }
        walk_named_except(b, p, *ctx, id);
    }
}

static bool aggregate_kind(DDeclKind k) {
    return k == DK_STRUCT || k == DK_CLASS || k == DK_INTERFACE || k == DK_UNION || k == DK_ENUM ||
           k == DK_TEMPLATE || k == DK_MIXIN_TEMPLATE;
}

static void visit_function(Builder *b, TSNode n, Ctx ctx, DDeclKind kind, TSNode name) {
    int d = -1;
    if (!ts_node_is_null(name)) {
        d = add_decl(b, &ctx, kind, name, n);
        DDecl *decl = &b->ix->decls.items[d];
        decl->is_private = protection_private(n);
        str_free(&decl->doc);
        decl->doc = doc_before(b, n);
        TSNode body = first_child_of(n, "function_body");
        set_signature_until(b, d, n, body, first_child_of(n, "constraint"));
    }
    Ctx inner = ctx;
    inner.scope = new_scope(b, n, ctx.scope, d, true);
    inner.parent = d;
    inner.function = d >= 0 ? d : ctx.function;
    inner.in_function = true;
    inner.in_aggregate = false;
    if (d >= 0) b->ix->decls.items[d].body_scope = inner.scope;
    add_template_parameters(b, first_child_of(n, "template_parameters"), &inner);
    add_parameters(b, first_child_of(n, "parameters"), &inner);
    const uint32_t count = ts_node_named_child_count(n);
    for (uint32_t i = 0; i < count; ++i) {
        TSNode c = ts_node_named_child(n, i);
        if (is(c, "template_parameters") || is(c, "parameters") || (!ts_node_is_null(name) && ts_node_eq(c, name)))
            continue;
        if (is(c, "type") || is(c, "at_attribute") || is(c, "member_function_attribute"))
            walk(b, c, ctx);  // the return type and attributes belong outside
        else
            walk(b, c, inner);
    }
}

static void visit_ctor(Builder *b, TSNode n, Ctx ctx) {
    TSNode this_tok = first_child_of(n, "this");
    int d = -1;
    if (!ts_node_is_null(this_tok)) {
        d = add_decl(b, &ctx, DK_CTOR, this_tok, n);
        DDecl *decl = &b->ix->decls.items[d];
        str_clear(&decl->name);
        if (is(n, "destructor")) str_push(&decl->name, '~');
        str_append_cstr(&decl->name, "this");
        decl->doc = doc_before(b, n);
        set_signature_until(b, d, n, first_child_of(n, "function_body"), first_child_of(n, "constraint"));
    }
    Ctx inner = ctx;
    inner.scope = new_scope(b, n, ctx.scope, d, true);
    inner.parent = d;
    inner.function = d >= 0 ? d : ctx.function;
    inner.in_function = true;
    inner.in_aggregate = false;
    if (d >= 0) b->ix->decls.items[d].body_scope = inner.scope;
    add_template_parameters(b, first_child_of(n, "template_parameters"), &inner);
    add_parameters(b, first_child_of(n, "parameters"), &inner);
    const uint32_t count = ts_node_named_child_count(n);
    for (uint32_t i = 0; i < count; ++i) {
        TSNode c = ts_node_named_child(n, i);
        if (is(c, "template_parameters") || is(c, "parameters")) continue;
        walk(b, c, inner);
    }
}

static void visit_aggregate(Builder *b, TSNode n, Ctx ctx, DDeclKind kind) {
    TSNode name = first_child_of(n, "identifier");
    int d = -1;
    if (!ts_node_is_null(name)) {
        d = add_decl(b, &ctx, kind, name, n);
        DDecl *decl = &b->ix->decls.items[d];
        decl->is_private = protection_private(n);
        decl->local = false;
        decl->doc = doc_before(b, n);
        TSNode body = first_child_of(n, "aggregate_body");
        if (ts_node_is_null(body)) body = first_child_of(n, "{");
        set_signature_until(b, d, n, body, first_child_of(n, "constraint"));
    }
    Ctx inner = ctx;
    if (d >= 0) {
        inner.scope = new_scope(b, n, ctx.scope, d, false);
        b->ix->decls.items[d].body_scope = inner.scope;
        inner.parent = d;
    }
    inner.in_function = false;
    inner.in_aggregate = kind != DK_TEMPLATE && kind != DK_MIXIN_TEMPLATE;
    add_template_parameters(b, first_child_of(n, "template_parameters"), &inner);
    const uint32_t count = ts_node_named_child_count(n);
    for (uint32_t i = 0; i < count; ++i) {
        TSNode c = ts_node_named_child(n, i);
        if (is(c, "template_parameters") || (!ts_node_is_null(name) && ts_node_eq(c, name))) continue;
        if (is(c, "aggregate_body"))
            walk_children(b, c, inner);
        else if (is(c, "base_class") || is(c, "constraint"))
            walk(b, c, inner);
        else if (is(c, "comment"))
            continue;
        else
            walk(b, c, inner);  // a template's members
    }
}

static void visit_enum(Builder *b, TSNode n, Ctx ctx) {
    TSNode name = first_child_of(n, "identifier");
    Ctx inner = ctx;
    if (!ts_node_is_null(name)) {
        const int d = add_decl(b, &ctx, DK_ENUM, name, n);
        DDecl *decl = &b->ix->decls.items[d];
        decl->is_private = protection_private(n);
        decl->local = false;
        decl->doc = doc_before(b, n);
        set_signature_until(b, d, n, first_child_of(n, "{"), (TSNode){0});
        inner.scope = new_scope(b, n, ctx.scope, d, false);
        decl->body_scope = inner.scope;
        inner.parent = d;
        inner.in_function = false;
    }
    const uint32_t count = ts_node_named_child_count(n);
    for (uint32_t i = 0; i < count; ++i) {
        TSNode c = ts_node_named_child(n, i);
        if (!ts_node_is_null(name) && ts_node_eq(c, name)) continue;
        if (is(c, "enum_member")) {
            TSNode id = first_child_of(c, "identifier");
            if (!ts_node_is_null(id)) {
                const int m = add_decl(b, &inner, DK_ENUM_MEMBER, id, c);
                b->ix->decls.items[m].local = false;
                b->ix->decls.items[m].doc = doc_before(b, c);
                append_collapsed(&b->ix->decls.items[m].signature, node_text(b, c));
            }
            walk_named_except(b, c, inner, id);
        } else if (!is(c, "comment")) {
            walk(b, c, ctx);
        }
    }
}

// libdparse's (and the D spec's) reading of `T* x;` / `T** x = e;` where
// tree-sitter-d sees a product: the product's mul_expression, or null.
static TSNode product_declaration(TSNode e) {
    if (is(e, "assignment_expression")) {
        if (!is(ts_node_child(e, 1), "=")) return (TSNode){0};
        e = ts_node_child(e, 0);
    }
    if (is(e, "binary_expression") && ts_node_named_child_count(e) == 1) e = ts_node_named_child(e, 0);
    if (!is(e, "mul_expression") || ts_node_child_count(e) != 3 || !is(ts_node_child(e, 1), "*")) return (TSNode){0};
    TSNode left = ts_node_child(e, 0), right = ts_node_child(e, 2);
    if (!is(left, "identifier") && !is(left, "template_instance") && !is(left, "property_expression") &&
        !is(left, "type") && !is(left, "typeof_expression"))
        return (TSNode){0};
    while (is(right, "unary_expression") && is(ts_node_child(right, 0), "*")) right = ts_node_child(right, 1);
    if (!is(right, "identifier")) return (TSNode){0};
    return e;
}

static TSNode product_name(TSNode mul) {
    TSNode right = ts_node_child(mul, 2);
    while (is(right, "unary_expression")) right = ts_node_child(right, 1);
    return right;
}

static void declare_product(Builder *b, TSNode whole, TSNode expr, Ctx ctx) {
    TSNode mul = product_declaration(expr);
    TSNode name = product_name(mul);
    const int d = add_decl(b, &ctx, ctx.in_aggregate ? DK_FIELD : DK_VARIABLE, name, whole);
    DDecl *decl = &b->ix->decls.items[d];
    Str type = STR_INIT;
    append_collapsed(&type, node_text(b, ts_node_child(mul, 0)));
    str_append(&type, SV_LIT("*"));
    decl->type = type;
    append_collapsed(&decl->signature, node_text(b, whole));
    walk(b, ts_node_child(mul, 0), ctx);
    if (is(expr, "assignment_expression")) walk(b, ts_node_child(expr, 2), ctx);
}

static TSNode expression_statement_product(TSNode stmt) {
    if (ts_node_named_child_count(stmt) != 1) return (TSNode){0};
    TSNode list = ts_node_named_child(stmt, 0);
    if (!is(list, "expression_list") || ts_node_named_child_count(list) != 1) return (TSNode){0};
    TSNode e = ts_node_named_child(list, 0);
    return ts_node_is_null(product_declaration(e)) ? (TSNode){0} : e;
}

static void variable_signature(Builder *b, int d, TSNode whole, TSNode declarator) {
    Str *sig = &b->ix->decls.items[d].signature;
    const uint32_t count = ts_node_child_count(whole);
    for (uint32_t i = 0; i < count; ++i) {
        TSNode c = ts_node_child(whole, i);
        if (is(c, "declarator")) {
            if (sig->len) str_push(sig, ' ');
            append_collapsed(sig, node_text(b, declarator));
            break;
        }
        if (is(c, "comment")) continue;
        if (sig->len) str_push(sig, ' ');
        append_collapsed(sig, node_text(b, c));
    }
}

static void visit_variables(Builder *b, TSNode n, Ctx ctx) {
    TSNode type = first_child_of(n, "type");
    const bool is_private = protection_private(n);
    const uint32_t count = ts_node_named_child_count(n);
    for (uint32_t i = 0; i < count; ++i) {
        TSNode c = ts_node_named_child(n, i);
        if (!is(c, "declarator")) {
            walk(b, c, ctx);
            continue;
        }
        TSNode id = first_child_of(c, "identifier");
        if (ts_node_is_null(id)) {
            walk(b, c, ctx);
            continue;
        }
        const int d = add_decl(b, &ctx, ctx.in_aggregate ? DK_FIELD : DK_VARIABLE, id, n);
        DDecl *decl = &b->ix->decls.items[d];
        decl->is_private = is_private;
        if (!ts_node_is_null(type)) append_collapsed(&decl->type, node_text(b, type));
        decl->doc = doc_before(b, n);
        variable_signature(b, d, n, c);
        walk_named_except(b, c, ctx, id);
    }
}

// What an `auto x = value` holds, when the value names its type.
static void infer_type(Builder *b, TSNode value, Str *out) {
    if (is(value, "new_expression")) {
        TSNode type = first_child_of(value, "type");
        if (!ts_node_is_null(type)) append_collapsed(out, node_text(b, type));
        return;
    }
    if (is(value, "call_expression")) {
        TSNode callee = ts_node_child(value, 0);
        if (is(callee, "new_expression")) {
            infer_type(b, callee, out);
        } else if (is(callee, "identifier") || is(callee, "template_instance") ||
                   (is(callee, "type") && ts_node_named_child_count(callee) == 1)) {
            append_collapsed(out, node_text(b, callee));
        }
    }
}

static void visit_auto(Builder *b, TSNode n, Ctx ctx) {
    const bool is_private = protection_private(n);
    const uint32_t count = ts_node_child_count(n);
    for (uint32_t i = 0; i < count; ++i) {
        TSNode c = ts_node_child(n, i);
        const char *field = ts_node_field_name_for_child(n, i);
        if (field && strcmp(field, "variable") == 0 && is(c, "identifier")) {
            const int d = add_decl(b, &ctx, ctx.in_aggregate ? DK_FIELD : DK_VARIABLE, c, n);
            DDecl *decl = &b->ix->decls.items[d];
            decl->is_private = is_private;
            decl->doc = doc_before(b, n);
            append_collapsed(&decl->signature, node_text(b, n));
            if (i + 2 < count) {
                const char *vf = ts_node_field_name_for_child(n, i + 2);
                if (vf && strcmp(vf, "value") == 0) infer_type(b, ts_node_child(n, i + 2), &decl->type);
            }
        } else if (ts_node_is_named(c)) {
            walk(b, c, ctx);
        }
    }
}

static void visit_manifest(Builder *b, TSNode n, Ctx ctx) {
    const uint32_t count = ts_node_named_child_count(n);
    for (uint32_t i = 0; i < count; ++i) {
        TSNode c = ts_node_named_child(n, i);
        if (!is(c, "manifest_declarator")) {
            walk(b, c, ctx);
            continue;
        }
        TSNode id = first_child_of(c, "identifier");
        if (!ts_node_is_null(id)) {
            const int d = add_decl(b, &ctx, DK_CONSTANT, id, n);
            b->ix->decls.items[d].is_private = protection_private(n);
            b->ix->decls.items[d].doc = doc_before(b, n);
            append_collapsed(&b->ix->decls.items[d].signature, node_text(b, n));
        }
        walk_named_except(b, c, ctx, id);
    }
}

static void visit_alias(Builder *b, TSNode n, Ctx ctx) {
    const uint32_t count = ts_node_named_child_count(n);
    for (uint32_t i = 0; i < count; ++i) {
        TSNode c = ts_node_named_child(n, i);
        if (!is(c, "alias_initializer")) {
            walk(b, c, ctx);
            continue;
        }
        TSNode id = first_child_of(c, "identifier");
        if (!ts_node_is_null(id)) {
            const int d = add_decl(b, &ctx, DK_ALIAS, id, n);
            b->ix->decls.items[d].is_private = protection_private(n);
            b->ix->decls.items[d].doc = doc_before(b, n);
            append_collapsed(&b->ix->decls.items[d].signature, node_text(b, n));
        }
        walk_named_except(b, c, ctx, id);
    }
}

static void visit_import(Builder *b, TSNode n, Ctx ctx) {
    DSpan span = {ts_node_start_byte(n), ts_node_end_byte(n)};
    array_push(&b->ix->import_spans, span);
    const bool exported = has_child(n, "public") || has_child(n, "package") || has_child(n, "export");
    const uint32_t count = ts_node_named_child_count(n);
    for (uint32_t i = 0; i < count; ++i) {
        TSNode c = ts_node_named_child(n, i);
        if (is(c, "imported")) {
            TSNode fqn = first_child_of(c, "module_fqn");
            if (!ts_node_is_null(fqn)) {
                Str name = STR_INIT;
                append_collapsed(&name, node_text(b, fqn));
                strlist_push(&b->ix->imports, str_view(&name));
                str_free(&name);
            }
        } else if (is(c, "import_bind")) {
            TSNode id = first_child_of(c, "identifier");
            if (!ts_node_is_null(id)) {
                const int d = add_decl(b, &ctx, DK_IMPORT_BIND, id, c);
                b->ix->decls.items[d].exported = exported;
                append_collapsed(&b->ix->decls.items[d].signature, node_text(b, n));
            }
        }
    }
}

// `foreach (i, ref T v; e)`, `catch (E e)`: the loop or catch variables.
static void declare_foreach_type(Builder *b, TSNode ft, Ctx *ctx) {
    TSNode id = (TSNode){0};
    const uint32_t count = ts_node_child_count(ft);
    for (uint32_t i = 0; i < count; ++i)
        if (is(ts_node_child(ft, i), "identifier")) id = ts_node_child(ft, i);
    if (!ts_node_is_null(id)) {
        const int d = add_decl(b, ctx, DK_VARIABLE, id, ft);
        b->ix->decls.items[d].loop_or_catch = true;
        TSNode type = first_child_of(ft, "type");
        if (!ts_node_is_null(type)) append_collapsed(&b->ix->decls.items[d].type, node_text(b, type));
        append_collapsed(&b->ix->decls.items[d].signature, node_text(b, ft));
    }
    walk_named_except(b, ft, *ctx, id);
}

static void visit_statement_scope(Builder *b, TSNode n, Ctx ctx) {
    Ctx inner = ctx;
    inner.scope = new_scope(b, n, ctx.scope, -1, ctx.in_function);
    inner.in_aggregate = false;
    const uint32_t count = ts_node_named_child_count(n);
    for (uint32_t i = 0; i < count; ++i) {
        TSNode c = ts_node_named_child(n, i);
        if (is(c, "foreach_type")) {
            declare_foreach_type(b, c, &inner);
        } else if (is(n, "catch_statement") && is(c, "identifier")) {
            const int d = add_decl(b, &inner, DK_VARIABLE, c, n);
            b->ix->decls.items[d].loop_or_catch = true;
            TSNode type = first_child_of(n, "type");
            if (!ts_node_is_null(type)) append_collapsed(&b->ix->decls.items[d].type, node_text(b, type));
        } else if (is(c, "if_condition")) {
            walk(b, c, inner);
        } else {
            walk(b, c, inner);
        }
    }
}

static void visit_if_condition(Builder *b, TSNode n, Ctx ctx) {
    // `(auto x = e)`, `(T x = e)`, `(T* x = e)`.
    if (ts_node_named_child_count(n) == 1 &&
        !ts_node_is_null(product_declaration(ts_node_named_child(n, 0)))) {
        declare_product(b, n, ts_node_named_child(n, 0), ctx);
        return;
    }
    const uint32_t count = ts_node_child_count(n);
    TSNode name = (TSNode){0}, type = (TSNode){0};
    for (uint32_t i = 1; i < count; ++i) {
        if (!is(ts_node_child(n, i), "=")) continue;
        TSNode before = ts_node_child(n, i - 1);
        if (is(before, "identifier")) {
            name = before;
            if (i >= 2 && is(ts_node_child(n, i - 2), "type")) type = ts_node_child(n, i - 2);
        }
        break;
    }
    if (!ts_node_is_null(name)) {
        const int d = add_decl(b, &ctx, DK_VARIABLE, name, n);
        if (!ts_node_is_null(type)) append_collapsed(&b->ix->decls.items[d].type, node_text(b, type));
        b->ix->decls.items[d].loop_or_catch = true;  // its use is the test
    }
    walk_named_except(b, n, ctx, name);
}

static bool single_identifier_type(TSNode t) {
    return is(t, "type") && ts_node_child_count(t) == 1 && is(ts_node_child(t, 0), "identifier");
}

static void visit_function_literal(Builder *b, TSNode n, Ctx ctx) {
    Ctx inner = ctx;
    inner.scope = new_scope(b, n, ctx.scope, -1, true);
    inner.in_function = true;
    inner.in_aggregate = false;
    const uint32_t count = ts_node_child_count(n);
    bool has_paren = has_child(n, "(");
    bool in_params = !has_paren;
    bool params_done = false;
    TSNode pending = (TSNode){0};
    for (uint32_t i = 0; i < count; ++i) {
        TSNode c = ts_node_child(n, i);
        if (!params_done) {
            if (is(c, "(")) {
                in_params = true;
                continue;
            }
            if (is(c, "=>") || is(c, "block_statement") || is(c, "function_body") || (has_paren && is(c, ")"))) {
                if (!ts_node_is_null(pending) && single_identifier_type(pending))
                    add_decl(b, &inner, DK_PARAMETER, ts_node_child(pending, 0), pending);
                pending = (TSNode){0};
                if (!is(c, ")")) {
                    params_done = true;
                    if (ts_node_is_named(c)) walk(b, c, inner);
                } else {
                    params_done = true;
                }
                continue;
            }
            if (!in_params) {
                if (ts_node_is_named(c)) walk(b, c, ctx);
                continue;
            }
            if (is(c, ",")) {
                if (!ts_node_is_null(pending) && single_identifier_type(pending))
                    add_decl(b, &inner, DK_PARAMETER, ts_node_child(pending, 0), pending);
                pending = (TSNode){0};
                continue;
            }
            if (is(c, "type")) {
                if (!ts_node_is_null(pending)) walk(b, pending, ctx);
                pending = c;
                continue;
            }
            if (is(c, "identifier")) {
                const int d = add_decl(b, &inner, DK_PARAMETER, c, c);
                if (!ts_node_is_null(pending)) {
                    append_collapsed(&b->ix->decls.items[d].type, node_text(b, pending));
                    walk(b, pending, ctx);
                }
                pending = (TSNode){0};
                continue;
            }
            if (ts_node_is_named(c)) walk(b, c, inner);
            continue;
        }
        if (ts_node_is_named(c)) walk(b, c, inner);
    }
}

// `a.b`: `a` an ordinary reference, `b` a member of whatever `a` is.
static void visit_property(Builder *b, TSNode n, Ctx ctx) {
    TSNode left = ts_node_child(n, 0);
    const uint32_t count = ts_node_child_count(n);
    int left_ref = -1;
    if (is(left, "identifier")) {
        add_ref(b, &ctx, left, false, -1);
        left_ref = (int)b->ix->refs.len - 1;
    } else if (is(left, "this")) {
        left_ref = -2;
    } else {
        walk(b, left, ctx);
    }
    for (uint32_t i = 1; i < count; ++i) {
        TSNode c = ts_node_child(n, i);
        if (is(c, "identifier")) {
            add_ref(b, &ctx, c, true, left_ref);
        } else if (is(c, "template_instance")) {
            TSNode id = first_child_of(c, "identifier");
            if (!ts_node_is_null(id)) add_ref(b, &ctx, id, true, left_ref);
            walk_named_except(b, c, ctx, id);
        } else if (ts_node_is_named(c)) {
            walk(b, c, ctx);
        }
    }
}

// A dotted type or callee `a.b!c.d`: the first part looked up, the rest members.
static void visit_type(Builder *b, TSNode n, Ctx ctx) {
    const uint32_t count = ts_node_child_count(n);
    int prev = -1;
    bool after_dot = false, any = false;
    for (uint32_t i = 0; i < count; ++i) {
        TSNode c = ts_node_child(n, i);
        if (is(c, ".")) {
            after_dot = any;
            continue;
        }
        if (is(c, "identifier") || is(c, "template_instance")) {
            TSNode id = is(c, "identifier") ? c : first_child_of(c, "identifier");
            if (!ts_node_is_null(id)) {
                add_ref(b, &ctx, id, after_dot, after_dot ? prev : -1);
                prev = (int)b->ix->refs.len - 1;
            } else {
                prev = -1;
            }
            if (is(c, "template_instance")) walk_named_except(b, c, ctx, id);
            any = true;
            after_dot = false;
            continue;
        }
        if (ts_node_is_named(c)) {
            walk(b, c, ctx);
            prev = -1;
            any = true;
        }
        after_dot = false;
    }
}

static bool is_token_string(const Builder *b, TSNode n) {
    const StrView t = node_text(b, n);
    return t.len >= 2 && t.ptr[0] == 'q' && t.ptr[1] == '{';
}

static void walk(Builder *b, TSNode n, Ctx ctx) {
    if (ts_node_is_null(n) || !ts_node_is_named(n)) return;
    if (++ctx.depth > MAX_DEPTH) return;
    const char *type = ts_node_type(n);
    if (strcmp(type, "identifier") == 0) {
        add_ref(b, &ctx, n, false, -1);
        return;
    }
    if (strcmp(type, "comment") == 0) {
        DSpan span = {ts_node_start_byte(n), ts_node_end_byte(n)};
        array_push(&b->ix->comments, span);
        return;
    }
    if (strcmp(type, "module_declaration") == 0) {
        TSNode fqn = first_child_of(n, "module_fqn");
        if (!ts_node_is_null(fqn)) append_collapsed(&b->ix->module_name, node_text(b, fqn));
        return;
    }
    if (strcmp(type, "version_condition") == 0 || strcmp(type, "debug_condition") == 0 ||
        strcmp(type, "label") == 0 || strcmp(type, "goto_statement") == 0 || strcmp(type, "break_statement") == 0 ||
        strcmp(type, "continue_statement") == 0 || strcmp(type, "module_fqn") == 0)
        return;
    if (strcmp(type, "string_literal") == 0) {
        if (is_token_string(b, n)) {
            b->ix->file_has_mixin = true;
            mark_function_flag(b, ctx.function, D_FN_MIXIN);
        }
        return;
    }
    if (strcmp(type, "function_declaration") == 0) {
        visit_function(b, n, ctx, ctx.in_aggregate ? DK_METHOD : DK_FUNCTION, first_child_of(n, "identifier"));
    } else if (strcmp(type, "constructor") == 0 || strcmp(type, "destructor") == 0 ||
               strcmp(type, "postblit") == 0) {
        visit_ctor(b, n, ctx);
    } else if (strcmp(type, "struct_declaration") == 0) {
        visit_aggregate(b, n, ctx, DK_STRUCT);
    } else if (strcmp(type, "class_declaration") == 0) {
        visit_aggregate(b, n, ctx, DK_CLASS);
    } else if (strcmp(type, "interface_declaration") == 0) {
        visit_aggregate(b, n, ctx, DK_INTERFACE);
    } else if (strcmp(type, "union_declaration") == 0) {
        visit_aggregate(b, n, ctx, DK_UNION);
    } else if (strcmp(type, "template_declaration") == 0) {
        visit_aggregate(b, n, ctx, DK_TEMPLATE);
    } else if (strcmp(type, "mixin_template_declaration") == 0) {
        TSNode inner = first_child_of(n, "template_declaration");
        if (!ts_node_is_null(inner))
            visit_aggregate(b, inner, ctx, DK_MIXIN_TEMPLATE);
        else
            walk_children(b, n, ctx);
    } else if (strcmp(type, "enum_declaration") == 0 || strcmp(type, "anonymous_enum_declaration") == 0) {
        visit_enum(b, n, ctx);
    } else if (strcmp(type, "variable_declaration") == 0) {
        visit_variables(b, n, ctx);
    } else if (strcmp(type, "auto_declaration") == 0) {
        visit_auto(b, n, ctx);
    } else if (strcmp(type, "manifest_constant") == 0) {
        visit_manifest(b, n, ctx);
    } else if (strcmp(type, "alias_declaration") == 0) {
        visit_alias(b, n, ctx);
    } else if (strcmp(type, "import_declaration") == 0) {
        visit_import(b, n, ctx);
    } else if (strcmp(type, "expression_statement") == 0) {
        TSNode e = expression_statement_product(n);
        if (!ts_node_is_null(e))
            declare_product(b, n, e, ctx);
        else
            walk_children(b, n, ctx);
    } else if (strcmp(type, "block_statement") == 0) {
        Ctx inner = ctx;
        inner.scope = new_scope(b, n, ctx.scope, -1, ctx.in_function);
        inner.in_aggregate = false;
        walk_children(b, n, inner);
    } else if (strcmp(type, "if_statement") == 0 || strcmp(type, "foreach_statement") == 0 ||
               strcmp(type, "foreach_reverse_statement") == 0 || strcmp(type, "for_statement") == 0 ||
               strcmp(type, "while_statement") == 0 || strcmp(type, "catch_statement") == 0 ||
               strcmp(type, "static_foreach_declaration") == 0 || strcmp(type, "static_foreach_statement") == 0) {
        visit_statement_scope(b, n, ctx);
    } else if (strcmp(type, "if_condition") == 0) {
        visit_if_condition(b, n, ctx);
    } else if (strcmp(type, "function_literal") == 0) {
        visit_function_literal(b, n, ctx);
    } else if (strcmp(type, "property_expression") == 0) {
        visit_property(b, n, ctx);
    } else if (strcmp(type, "type") == 0) {
        visit_type(b, n, ctx);
    } else if (strcmp(type, "named_argument") == 0 || strcmp(type, "member_initializer") == 0) {
        TSNode first = ts_node_child(n, 0);
        const bool labelled = is(first, "identifier") && is(ts_node_child(n, 1), ":");
        walk_named_except(b, n, ctx, labelled ? first : (TSNode){0});
    } else if (strcmp(type, "mixin_expression") == 0 || strcmp(type, "mixin_declaration") == 0) {
        b->ix->file_has_mixin = true;
        mark_function_flag(b, ctx.function, D_FN_MIXIN);
        walk_children(b, n, ctx);
    } else if (strcmp(type, "asm_statement") == 0) {
        mark_function_flag(b, ctx.function, D_FN_ASM);
    } else if (strcmp(type, "with_statement") == 0) {
        mark_function_flag(b, ctx.function, D_FN_WITH);
        walk_children(b, n, ctx);
    } else {
        walk_children(b, n, ctx);
    }
}

static void walk_children(Builder *b, TSNode n, Ctx ctx) {
    // Protection labels (`private:`) and blocks (`private { ... }`) among the
    // members: the declarations they cover are private.
    const uint32_t count = ts_node_child_count(n);
    bool label_private = false, label_public = false;
    int block_depth = 0, private_block_depth = -1, public_block_depth = -1;
    for (uint32_t i = 0; i < count; ++i) {
        TSNode c = ts_node_child(n, i);
        if (!ts_node_is_named(c)) {
            if (is(c, "{")) {
                ++block_depth;
            } else if (is(c, "}")) {
                if (private_block_depth == block_depth) private_block_depth = -1;
                if (public_block_depth == block_depth) public_block_depth = -1;
                --block_depth;
            } else if ((is(c, "private") || is(c, "package")) && i + 1 < count && is(ts_node_child(n, i + 1), "{")) {
                private_block_depth = block_depth + 1;
            } else if ((is(c, "public") || is(c, "export")) && i + 1 < count && is(ts_node_child(n, i + 1), "{")) {
                public_block_depth = block_depth + 1;
            }
            continue;
        }
        if (is(c, "attribute_declaration")) {
            if (protection_private(c)) {
                label_private = true;
                label_public = has_child(c, "package");
            } else if (has_child(c, "public") || has_child(c, "protected") || has_child(c, "export")) {
                label_private = false;
                label_public = !has_child(c, "protected");
            }
        }
        const size_t before = b->ix->decls.len;
        walk(b, c, ctx);
        for (size_t k = before; k < b->ix->decls.len; ++k) {
            DDecl *d = &b->ix->decls.items[k];
            if (d->parent != ctx.parent) continue;
            if (label_private || private_block_depth >= 0) d->is_private = true;
            if (d->kind == DK_IMPORT_BIND && (label_public || public_block_depth >= 0)) d->exported = true;
        }
    }
}

// --- Resolution --------------------------------------------------------------------

static bool ordered_scope(const DIndex *ix, int scope) { return ix->scopes.items[scope].function; }

int d_index_lookup(const DIndex *ix, StrView name, int scope, uint32_t offset) {
    const int *head = strmap_get(&ix->by_name, name);
    if (!head) return -1;
    for (int s = scope; s >= 0; s = ix->scopes.items[s].parent) {
        const bool ordered = ordered_scope(ix, s);
        int best = -1;
        for (int d = *head; d >= 0; d = ix->same_name.items[d]) {
            const DDecl *decl = &ix->decls.items[d];
            if (decl->scope != s) continue;
            if (ordered && decl->name_start > offset && decl->kind != DK_FUNCTION) continue;
            if (best < 0 || (ordered && decl->name_start > ix->decls.items[best].name_start)) best = d;
            if (!ordered) break;
        }
        if (best >= 0) return best;
    }
    return -1;
}

static int member_of(const DIndex *ix, int aggregate, StrView name) {
    if (aggregate < 0) return -1;
    const int body = ix->decls.items[aggregate].body_scope;
    if (body < 0) return -1;
    const int *head = strmap_get(&ix->by_name, name);
    if (!head) return -1;
    for (int d = *head; d >= 0; d = ix->same_name.items[d])
        if (ix->decls.items[d].scope == body) return d;
    return -1;
}

int d_index_type_decl(const DIndex *ix, StrView type, int scope, uint32_t offset) {
    // Strip qualifiers, pointers, arrays and template arguments down to a name.
    StrView t = sv_trim(type);
    for (;;) {
        bool changed = false;
        static const char *const qualifiers[] = {"const(", "immutable(", "shared(", "inout(", "scope ", "ref ",
                                                 "const ",  "immutable ", "shared ", "inout "};
        for (size_t i = 0; i < sizeof qualifiers / sizeof *qualifiers; ++i) {
            const StrView q = sv_from_cstr(qualifiers[i]);
            if (sv_starts_with(t, q)) {
                t = sv_trim(sv_tail(t, q.len));
                changed = true;
            }
        }
        if (!changed) break;
    }
    size_t end = 0;
    while (end < t.len) {
        const char c = t.ptr[end];
        if (!(c == '_' || c == '.' || (c >= '0' && c <= '9') || ((c | 0x20) >= 'a' && (c | 0x20) <= 'z') ||
              (unsigned char)c >= 0x80))
            break;
        ++end;
    }
    t = sv_sub(t, 0, end);
    const size_t dot = sv_rfind_char(t, '.');
    if (dot != SIZE_MAX) t = sv_tail(t, dot + 1);
    if (t.len == 0) return -1;
    int d = d_index_lookup(ix, t, scope, offset);
    for (int hops = 0; d >= 0 && ix->decls.items[d].kind == DK_ALIAS && hops < 4; ++hops) {
        // `alias A = S;`: what it names.
        const StrView sig = str_view(&ix->decls.items[d].signature);
        const size_t eq = sv_find_char(sig, '=', 0);
        if (eq == SIZE_MAX) return -1;
        StrView target = sv_trim(sv_tail(sig, eq + 1));
        if (target.len && target.ptr[target.len - 1] == ';') target = sv_trim(sv_sub(target, 0, target.len - 1));
        if (sv_eq(target, t)) return -1;
        const int next = d_index_type_decl(ix, target, ix->decls.items[d].scope, ix->decls.items[d].start);
        return next;
    }
    if (d >= 0 && aggregate_kind(ix->decls.items[d].kind)) return d;
    return -1;
}

static int enclosing_aggregate(const DIndex *ix, int scope) {
    for (int s = scope; s >= 0; s = ix->scopes.items[s].parent) {
        const int owner = ix->scopes.items[s].owner;
        if (owner >= 0 && aggregate_kind(ix->decls.items[owner].kind)) return owner;
    }
    return -1;
}

static StrView ref_name(StrView text, const DRef *r) { return sv_make(text.ptr + r->start, r->end - r->start); }

static void resolve(DIndex *ix, StrView text) {
    for (size_t i = 0; i < ix->refs.len; ++i) {
        DRef *r = &ix->refs.items[i];
        const StrView name = ref_name(text, r);
        if (!r->member) {
            r->decl = d_index_lookup(ix, name, r->scope, r->start);
            continue;
        }
        int aggregate = -1;
        if (r->left == -2) {
            aggregate = enclosing_aggregate(ix, r->scope);
        } else if (r->left >= 0) {
            const DRef *left = &ix->refs.items[r->left];
            const int ld = left->decl;
            if (ld >= 0) {
                const DDecl *l = &ix->decls.items[ld];
                if (aggregate_kind(l->kind))
                    aggregate = ld;
                else if (l->type.len)
                    aggregate = d_index_type_decl(ix, str_view(&l->type), l->scope, l->start);
            }
        }
        r->decl = member_of(ix, aggregate, name);
    }
}

static int cmp_ref(const void *a, const void *b) {
    const uint32_t x = ((const DRef *)a)->start, y = ((const DRef *)b)->start;
    return x < y ? -1 : x > y;
}

// --- Syntax errors -----------------------------------------------------------------

static void collect_errors(const Builder *b, TSNode root) {
    DIndex *ix = b->ix;
    if (!ts_node_has_error(root)) return;
    TSTreeCursor cursor = ts_tree_cursor_new(root);
    for (;;) {
        TSNode n = ts_tree_cursor_current_node(&cursor);
        bool descend = ts_node_has_error(n);
        if (ts_node_is_missing(n)) {
            DSyntaxError e = {.start = ts_node_start_byte(n), .end = ts_node_start_byte(n)};
            str_appendf(&e.message, "syntax error: missing `%s`", ts_node_type(n));
            array_push(&ix->errors, e);
            descend = false;
        } else if (ts_node_is_error(n)) {
            DSyntaxError e = {.start = ts_node_start_byte(n), .end = ts_node_end_byte(n)};
            // The first token of the error: what was unexpected.
            uint32_t s = e.start, t = s;
            while (t < e.end && t < b->text.len && b->text.ptr[t] != ' ' && b->text.ptr[t] != '\n' &&
                   b->text.ptr[t] != '\t' && b->text.ptr[t] != '\r' && t - s < 40)
                ++t;
            if (t > s)
                str_appendf(&e.message, "syntax error: unexpected `%.*s`", (int)(t - s), b->text.ptr + s);
            else
                str_append_cstr(&e.message, "syntax error");
            if (e.end > e.start && b->text.ptr[e.end - 1] == '\n') --e.end;
            const char *nl = memchr(b->text.ptr + s, '\n', b->text.len - s);
            const uint32_t line_end = nl ? (uint32_t)(nl - b->text.ptr) : (uint32_t)b->text.len;
            if (e.end > line_end) e.end = line_end;
            array_push(&ix->errors, e);
            descend = false;
        }
        if (ix->errors.len >= MAX_ERRORS) break;
        if (descend && ts_tree_cursor_goto_first_child(&cursor)) continue;
        bool done = false;
        while (!ts_tree_cursor_goto_next_sibling(&cursor)) {
            if (!ts_tree_cursor_goto_parent(&cursor)) {
                done = true;
                break;
            }
        }
        if (done) break;
    }
    ts_tree_cursor_delete(&cursor);
}

DIndex d_index_build(StrView text) {
    DIndex ix = {0};
    strmap_init(&ix.by_name, sizeof(int));
    DScope module = {.start = 0, .end = (uint32_t)text.len, .parent = -1, .owner = -1};
    array_push(&ix.scopes, module);
    if (text.len >= UINT32_MAX) return ix;
    TSParser *parser = ts_parser_new();
    ts_parser_set_language(parser, tree_sitter_d());
    TSTree *tree = ts_parser_parse_string(parser, NULL, text.ptr, (uint32_t)text.len);
    TSNode root = ts_tree_root_node(tree);
    Builder b = {.text = text, .ix = &ix};
    collect_errors(&b, root);
    Ctx ctx = {.scope = 0, .parent = -1, .function = -1};
    TSNode top = root;
    if (ts_node_named_child_count(root) == 1 && is(ts_node_named_child(root, 0), "module_def"))
        top = ts_node_named_child(root, 0);
    walk_children(&b, top, ctx);
    resolve(&ix, text);
    if (ix.refs.len > 1) qsort(ix.refs.items, ix.refs.len, sizeof *ix.refs.items, cmp_ref);
    ts_tree_delete(tree);
    ts_parser_delete(parser);
    return ix;
}

void d_index_free(DIndex *ix) {
    for (size_t i = 0; i < ix->decls.len; ++i) {
        DDecl *d = &ix->decls.items[i];
        str_free(&d->name);
        str_free(&d->signature);
        str_free(&d->type);
        str_free(&d->doc);
    }
    array_free(&ix->decls);
    array_free(&ix->scopes);
    array_free(&ix->refs);
    for (size_t i = 0; i < ix->errors.len; ++i) str_free(&ix->errors.items[i].message);
    array_free(&ix->errors);
    strlist_free(&ix->imports);
    str_free(&ix->module_name);
    array_free(&ix->comments);
    array_free(&ix->import_spans);
    array_free(&ix->function_flags);
    strmap_free(&ix->by_name);
    array_free(&ix->same_name);
}

int d_index_scope_at(const DIndex *ix, uint32_t offset) {
    int best = 0;
    for (size_t i = 1; i < ix->scopes.len; ++i) {
        const DScope *s = &ix->scopes.items[i];
        if (s->start <= offset && offset <= s->end) {
            const DScope *cur = &ix->scopes.items[best];
            if (s->end - s->start <= cur->end - cur->start) best = (int)i;
        }
    }
    return best;
}

int d_index_ref_at(const DIndex *ix, uint32_t offset) {
    size_t lo = 0, hi = ix->refs.len;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (ix->refs.items[mid].end < offset)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (lo < ix->refs.len && ix->refs.items[lo].start <= offset && offset <= ix->refs.items[lo].end) return (int)lo;
    return -1;
}

int d_index_decl_name_at(const DIndex *ix, uint32_t offset) {
    for (size_t i = 0; i < ix->decls.len; ++i) {
        const DDecl *d = &ix->decls.items[i];
        if (d->kind == DK_CTOR) continue;
        if (d->name_start <= offset && offset <= d->name_end) return (int)i;
    }
    return -1;
}

static const char *const keywords[] = {
    "__FILE__", "__FILE_FULL_PATH__", "__FUNCTION__", "__LINE__", "__MODULE__", "__PRETTY_FUNCTION__", "__gshared",
    "__parameters", "__traits", "__vector", "abstract", "alias", "align", "asm", "assert", "auto", "bool", "break",
    "byte", "case", "cast", "catch", "cdouble", "cent", "cfloat", "char", "class", "const", "continue", "creal",
    "dchar", "debug", "default", "delegate", "delete", "deprecated", "do", "double", "else", "enum", "export",
    "extern", "false", "final", "finally", "float", "for", "foreach", "foreach_reverse", "function", "goto",
    "idouble", "if", "ifloat", "immutable", "import", "in", "inout", "int", "interface", "invariant", "ireal", "is",
    "lazy", "long", "macro", "mixin", "module", "new", "nothrow", "null", "out", "override", "package", "pragma",
    "private", "protected", "public", "pure", "real", "ref", "return", "scope", "shared", "short", "static",
    "struct", "super", "switch", "synchronized", "template", "this", "throw", "true", "try", "typeid", "typeof",
    "ubyte", "ucent", "uint", "ulong", "union", "unittest", "ushort", "version", "void", "wchar", "while", "with",
};

bool d_is_keyword(StrView word) {
    for (size_t i = 0; i < sizeof keywords / sizeof *keywords; ++i)
        if (sv_eq_cstr(word, keywords[i])) return true;
    return false;
}

const char *const *d_keywords(size_t *count) {
    *count = sizeof keywords / sizeof *keywords;
    return keywords;
}
