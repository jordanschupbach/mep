// Crystal 1.19 formatter proof-reading. Compare syntax without source locations,
// allowing only the spelling changes made by the formatter.
#include "crystal_format_check.h"
#include "crystal_format_text.h"

CrChecked cr_parse_for_check(StrView source, bool comments) {
    CrChecked result = {.source = source};
    CrParser parser;
    cr_parser_init(&parser, &result.ast, source);
    if (comments)
        parser.lex.comment_sink = &result.comments;
    if (!parser.lex.error.message.len)
        result.root = cr_parse_mode(&parser, CR_MODE_Normal);
    result.error = parser.lex.error;
    if (result.error.message.len)
        result.root = NULL;
    return result;
}

typedef struct {
    StrView before, after;
    Arena scratch;
} Proof;
static bool same_tree(Proof *p, const CrNode *a, const CrNode *b);

static bool same_macro_text(StrView a, StrView b) {
    if (crystal_format_same_nonspace(a.ptr, a.len, b.ptr, b.len))
        return true;
    CrChecked left = cr_parse_for_check(a, false);
    CrChecked right = cr_parse_for_check(b, false);
    bool same = cr_same_program(&left, &right);
    arena_free(&left.ast.arena);
    arena_free(&right.ast.arena);
    return same;
}

static StrView literal_run(Proof *p, CrNodes list, size_t *index, CrystalNodeKind kind) {
    size_t start = *index;
    while (*index < list.len && list.items[*index]->kind == kind)
        (*index)++;
    if (*index == start + 1)
        return list.items[start]->value;
    Str text = {0};
    for (size_t i = start; i < *index; i++)
        str_append(&text, list.items[i]->value);
    return cr_take(&p->scratch, &text);
}

// Joining adjacent literal fragments accounts for macro spacing and escapes.
static bool same_list(Proof *p, CrNodes a, CrNodes b, CrystalNodeKind kind) {
    size_t i = 0, j = 0;
    while (i < a.len && j < b.len) {
        if (a.items[i]->kind == kind || b.items[j]->kind == kind) {
            if (a.items[i]->kind != b.items[j]->kind)
                return false;
            StrView x = literal_run(p, a, &i, kind), y = literal_run(p, b, &j, kind);
            if (kind == CRYSTAL_NODE_StringLiteral ? !sv_eq(x, y) : !same_macro_text(x, y))
                return false;
        } else if (!same_tree(p, a.items[i++], b.items[j++]))
            return false;
    }
    return i == a.len && j == b.len;
}

static bool macro_literal(Proof *p, const CrNode *node, StrView *text) {
    if (node->kind == CRYSTAL_NODE_MacroLiteral) {
        *text = node->value;
        return true;
    }
    if (node->kind != CRYSTAL_NODE_Expressions)
        return false;
    size_t i = 0;
    *text = literal_run(p, node->exps, &i, CRYSTAL_NODE_MacroLiteral);
    return i == node->exps.len;
}

static const CrNode *unwrap(const CrNode *n) {
    while (n && n->kind == CRYSTAL_NODE_Expressions && n->keyword == CR_EXP_PAREN && n->exps.len == 1 &&
           n->exps.items[0]->kind != CRYSTAL_NODE_Nop)
        n = n->exps.items[0];
    return n;
}

static bool magic_line(StrView src, const CrNode *node) {
    if (node->kind != CRYSTAL_NODE_NumberLiteral)
        return false;
    CrLocation loc = cr_loc(node);
    return loc.line > 0 && crystal_format_text_at(src.ptr, src.len, loc.line, loc.column, "__LINE__", 8);
}

static bool anonymous_block_arg(const CrNode *def, const CrNode *arg) {
    return def->kind == CRYSTAL_NODE_Def && def->block_arity >= 0 &&
           (!arg || (!arg->name.len && !arg->restriction && !arg->annotations.len));
}

static bool signed_literal(const CrNode *call, const CrNode *lit) {
    return call->kind == CRYSTAL_NODE_Call && (sv_eq_cstr(call->name, "-") || sv_eq_cstr(call->name, "+")) &&
           call->obj && call->obj->kind == CRYSTAL_NODE_NumberLiteral && !call->args.len && !call->block &&
           !call->block_arg && !call->has_named_args && lit->kind == CRYSTAL_NODE_NumberLiteral &&
           lit->number_kind == call->obj->number_kind && lit->value.len && lit->value.ptr[0] == call->name.ptr[0] &&
           sv_eq(sv_sub(lit->value, 1, SV_NPOS), call->obj->value);
}

static bool same_tree(Proof *p, const CrNode *a, const CrNode *b) {
    a = unwrap(a);
    b = unwrap(b);
    if (!a || !b)
        return !a && !b;
    if (signed_literal(a, b) || signed_literal(b, a))
        return true;
    if (magic_line(p->before, a) && magic_line(p->after, b))
        return true;
    if (a->kind != b->kind) {
        StrView x, y;
        return macro_literal(p, a, &x) && macro_literal(p, b, &y) && same_macro_text(x, y);
    }
    if (a->kind == CRYSTAL_NODE_MacroLiteral)
        return same_macro_text(a->value, b->value);
    if (a->names.len != b->names.len)
        return false;
    for (size_t i = 0; i < a->names.len; i++)
        if (!sv_eq(a->names.items[i], b->names.items[i]))
            return false;
    if (!sv_eq(a->name, b->name) || !sv_eq(a->value, b->value) || !sv_eq(a->external_name, b->external_name) ||
        a->ch != b->ch || a->number_kind != b->number_kind || a->bool_value != b->bool_value ||
        a->regex_options != b->regex_options || a->magic != b->magic || a->visibility != b->visibility ||
        a->modifier != b->modifier || a->suffix != b->suffix || a->splat_index != b->splat_index ||
        a->block_arity != b->block_arity)
        return false;
    if (a->global != b->global || a->exclusive != b->exclusive || a->ternary != b->ternary ||
        a->is_abstract != b->is_abstract || a->is_struct != b->is_struct || a->nil_check != b->nil_check ||
        a->exhaustive != b->exhaustive || a->args_in_brackets != b->args_in_brackets || a->varargs != b->varargs ||
        a->output != b->output || a->is_unless != b->is_unless || a->implicit != b->implicit ||
        a->suffix_ != b->suffix_ || a->is_union != b->is_union || a->volatile_ != b->volatile_ ||
        a->alignstack != b->alignstack || a->intel != b->intel || a->can_throw != b->can_throw ||
        a->has_exps != b->has_exps || a->has_exps2 != b->has_exps2 || a->has_names != b->has_names ||
        a->has_name != b->has_name || a->has_real_name != b->has_real_name || a->has_of != b->has_of)
        return false;
    if (a->kind == CRYSTAL_NODE_Expressions && a->keyword != b->keyword)
        return false;
    if (a->kind == CRYSTAL_NODE_StringInterpolation && !same_list(p, a->exps, b->exps, CRYSTAL_NODE_StringLiteral))
        return false;
    const CrNode *ca[] = {a->obj,         a->exp,         a->cond,          a->then_,      a->else_, a->body,
                          a->target,      a->value_node,  a->left,          a->right,      a->block, a->receiver,
                          a->return_type, a->restriction, a->default_value, a->superclass, a->of,    a->name_node,
                          a->scope,       a->ensure_,     a->double_splat,  a->def_,       a->var,   a->declared_type,
                          a->of_key,      a->of_value};
    const CrNode *cb[] = {b->obj,         b->exp,         b->cond,          b->then_,      b->else_, b->body,
                          b->target,      b->value_node,  b->left,          b->right,      b->block, b->receiver,
                          b->return_type, b->restriction, b->default_value, b->superclass, b->of,    b->name_node,
                          b->scope,       b->ensure_,     b->double_splat,  b->def_,       b->var,   b->declared_type,
                          b->of_key,      b->of_value};
    for (size_t i = 0; i < sizeof(ca) / sizeof(ca[0]); i++)
        if (!same_tree(p, ca[i], cb[i]))
            return false;
    if (!(anonymous_block_arg(a, a->block_arg) && anonymous_block_arg(b, b->block_arg)) &&
        !same_tree(p, a->block_arg, b->block_arg))
        return false;
    if ((a->kind != CRYSTAL_NODE_StringInterpolation && !same_list(p, a->exps, b->exps, CRYSTAL_NODE_MacroLiteral)) ||
        !same_list(p, a->exps2, b->exps2, CRYSTAL_NODE_MacroLiteral) ||
        !same_list(p, a->args, b->args, CRYSTAL_NODE_MacroLiteral) ||
        !same_list(p, a->named_args, b->named_args, CRYSTAL_NODE_MacroLiteral) ||
        !same_list(p, a->annotations, b->annotations, CRYSTAL_NODE_MacroLiteral))
        return false;
    if (a->entries.len != b->entries.len || a->named_entries.len != b->named_entries.len ||
        a->unpacks.len != b->unpacks.len)
        return false;
    for (size_t i = 0; i < a->entries.len; i++)
        if (!same_tree(p, a->entries.items[i].first, b->entries.items[i].first) ||
            !same_tree(p, a->entries.items[i].second, b->entries.items[i].second))
            return false;
    for (size_t i = 0; i < a->named_entries.len; i++)
        if (!sv_eq(a->named_entries.items[i].first, b->named_entries.items[i].first) ||
            !same_tree(p, a->named_entries.items[i].second, b->named_entries.items[i].second))
            return false;
    for (size_t i = 0; i < a->unpacks.len; i++) {
        CrUnpack x = a->unpacks.items[i], y = b->unpacks.items[i];
        if (x.first != y.first || !same_tree(p, x.second, y.second))
            return false;
    }
    return true;
}

bool cr_same_program(const CrChecked *before, const CrChecked *after) {
    Proof proof = {.before = before->source, .after = after->source};
    bool same = before->root && after->root && same_tree(&proof, before->root, after->root);
    arena_free(&proof.scratch);
    return same;
}

static void append_text(void *context, const char *text, size_t size) { str_append_n(context, text, size); }
static Str comment_text(CrStrings comments) {
    Str out = {0};
    bool fence = false;
    for (size_t i = 0; i < comments.len; i++) {
        StrView line = comments.items[i];
        crystal_format_proof_comment(line.ptr, line.len, &fence, append_text, &out);
    }
    return out;
}
bool cr_same_comments(CrStrings before, CrStrings after) {
    Str a = comment_text(before), b = comment_text(after);
    bool same = sv_eq(str_view(&a), str_view(&b));
    str_free(&a);
    str_free(&b);
    return same;
}
