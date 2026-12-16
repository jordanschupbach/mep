// Crystal 1.19 syntax/parser.cr. Apache-2.0, Manas Technology Solutions.
// Each parser owns its lexer. Syntax errors stop the current production
// and are reported at the outer parse boundary.
#include "crystal_parser.h"

typedef struct {
    CrNodes args;
    bool has_args;
    CrNode *block, *block_arg;
    CrNodes named_args;
    bool has_named_args, stopped_on_do_after_space;
    CrLocation end_location;
    bool has_parentheses;
} CrCallArgs;
typedef struct {
    CrNode *block_arg;
    bool default_value, splat, double_splat;
} CrArgExtras;
typedef struct {
    bool is_string;
    StrView str;
    CrNode *node;
    int line_number;
} CrPiece;
typedef ARRAY(CrPiece) CrPieces;
typedef struct {
    StrView param_name;
    bool has_external_name;
    StrView external_name;
    bool found_space, uses_param;
} CrParamName;
typedef struct {
    CrNode *var;
    bool found_splat, has_unpack;
    CrNodes unpack_expressions;
} CrBlockParam;
typedef struct {
    CrNode *first;
    CrLocation second;
} CrLocated;
typedef struct {
    bool first;
    CrLocation second;
} CrEquals;
typedef struct {
    const CrystalTokenKind *items;
    size_t len;
} CrTokens;
typedef CrNode *(*CrOperand)(CrParser *);
static CrNode *at(CrNode *n, CrLocation l) {
    if (n)
        n->location = l;
    return n;
}
static CrNode *at_node(CrNode *n, const CrNode *o) {
    if (n) {
        n->location = cr_loc(o);
        n->end_location = cr_end_loc(o);
    }
    return n;
}
static CrNode *at_end(CrNode *n, CrLocation l) {
    if (n)
        n->end_location = l;
    return n;
}
static CrNode *at_end_node(CrNode *n, const CrNode *o) { return at_end(n, cr_end_loc(o)); }
static CrNode *make(CrParser *p, CrystalNodeKind kind) { return cr_make(p->ast, kind); }
static CrNode *nop(CrParser *p) { return make(p, CRYSTAL_NODE_Nop); }
static bool tok_kw(CrParser *p, CrystalKeyword k) { return cr_is_keyword(p->lex.token, k); }
static bool value_is(CrParser *p, CrystalKeyword k) { return p->lex.token.vkind == CR_KEYWORD && p->lex.token.kw == k; }
static bool value_is_str(const CrParser *p, const char *s) {
    return p->lex.token.vkind == CR_STRING && sv_eq_cstr(p->lex.token.str, s);
}
static StrView value_s(CrParser *p) { return cr_value(p->lex.arena, p->lex.token); }
static bool string_literal_start(CrParser *p) {
    return p->lex.token.type == CRYSTAL_TOK_DELIMITER_START &&
           p->lex.token.delimiter_state.delimiter_kind == CRYSTAL_DELIMITER_STRING;
}
static bool needs_heredoc_indent_removed(CrParser *p, CrystalDelimiterState d) {
    (void)p;
    return cr_heredoc(d) && d.heredoc_indent >= 0;
}
static bool inside_def(CrParser *p) { return p->def_nest > 0; }
static bool inside_fun(CrParser *p) { return p->fun_nest > 0; }
static StrView doc_or_empty(CrParser *p, bool *has) {
    *has = p->lex.token.has_doc;
    return *has ? p->lex.token.doc : SV_LIT("");
}
static bool contains(CrStrings names, StrView name) {
    for (size_t i = 0; i < names.len; i++)
        if (sv_eq(names.items[i], name))
            return true;
    return false;
}
static bool var_in_scope(CrParser *p, StrView name) { return contains(array_last(&p->var_scopes), name); }
static void push_var_name(CrParser *p, StrView name) {
    CrStrings *scope = &array_last(&p->var_scopes);
    if (!contains(*scope, name))
        arena_push(p->lex.arena, scope, name);
}
static void push_scope(CrParser *p, bool lexical) {
    CrStrings vars = {0};
    if (lexical) {
        vars = array_last(&p->var_scopes);
        vars.cap = vars.len;
    }
    arena_push(p->lex.arena, &p->var_scopes, vars);
}
static void warn(CrParser *p, CrLocation loc, StrView message) {
    Str msg = str_printf("%d:%d: ", loc.line, loc.column);
    str_append(&msg, message);
    arena_push(p->lex.arena, &p->lex.warnings, cr_take(p->lex.arena, &msg));
}
static void fail_here(CrParser *p, StrView msg) {
    cr_fail(&p->lex, msg, p->lex.cursor.line_number, p->lex.cursor.column_number, 0);
}
static void fail_at(CrParser *p, StrView msg, CrLocation loc) { cr_fail(&p->lex, msg, loc.line, loc.column, 0); }
static void fail_token(CrParser *p, StrView msg, CrToken t, int size) {
    cr_fail(&p->lex, msg, t.line_number, t.column_number, size);
}
static StrView integer(Arena *a, long long n) {
    Str s = str_printf("%lld", n);
    return cr_take(a, &s);
}
static CrNodes nodes(Arena *a, CrNode *const *list, size_t count) {
    CrNodes result = {0};
    for (size_t i = 0; i < count; i++)
        arena_push(a, &result, list[i]);
    return result;
}
static CrCallArgs *save_args(CrParser *p, CrCallArgs args) {
    CrCallArgs *saved = arena_alloc(p->lex.arena, sizeof(*saved));
    *saved = args;
    return saved;
}

static CrNode *colon_declaration(CrParser *self);
static void require_outer(CrParser *self, StrView message);
static CrNode *splat_type(CrParser *self, bool argument);
static CrNode *parse(CrParser *self);
CrNode *cr_parse_mode(CrParser *self, CrParseMode mode);
static CrNode *expressions_from(CrParser *self, CrNodes v);
static CrNode *new_expressions(CrParser *self, CrNodes v);
static CrNode *var_node(CrParser *self, StrView name);
static CrNode *call_node(CrParser *self, CrNode *obj, StrView name, CrNodes args, CrNode *block, CrNode *block_arg,
                         const CrNodes *named_args, bool global);
static CrNode *path_global(CrParser *self, StrView name);
static CrNode *string_literal(CrParser *self, StrView s);
static CrNode *number_literal(CrParser *self, long long v);
static CrNode *unary(CrParser *self, CrystalNodeKind k, CrNode *exp);
static CrNode *concat_expressions(CrParser *self, CrNode *x, CrNode *y);
static CrNode *parse_expressions(CrParser *self);
static CrNode *parse_expressions_internal(CrParser *self);
static CrNode *parse_multi_assign(CrParser *self);
static bool multi_assign_target(CrParser *self, CrNode *exp);
static bool multi_assign_middle(CrParser *self, CrNode *exp);
static CrNode *multi_assign_left_hand(CrParser *self, CrNode *exp);
static CrNode *parse_expression(CrParser *self);
static CrNode *parse_expression_suffix(CrParser *self, CrNode *atomic, CrLocation location);
static CrNode *parse_op_assign_no_control(CrParser *self, bool allow_ops, bool allow_suffix);
static CrNode *parse_op_assign(CrParser *self, bool allow_ops, bool allow_suffix);
static CrNode *parse_question_colon(CrParser *self);
static CrNode *parse_range(CrParser *self);
static CrNode *new_range(CrParser *self, CrNode *exp, CrLocation location, bool exclusive);
static CrNode *parse_binary(CrParser *self, CrystalPrecedence precedence, CrOperand operand);
static CrNode *parse_or(CrParser *self);
static CrNode *parse_and(CrParser *self);
static CrNode *parse_equality(CrParser *self);
static CrNode *parse_cmp(CrParser *self);
static CrNode *parse_logical_or(CrParser *self);
static CrNode *parse_logical_and(CrParser *self);
static CrNode *parse_shift(CrParser *self);
static CrNode *parse_mul_or_div(CrParser *self);
static CrNode *parse_pow(CrParser *self);
static CrNode *parse_add_or_sub(CrParser *self);
static CrNode *parse_prefix(CrParser *self);
static CrNode *parse_atomic_with_method(CrParser *self);
static CrNode *parse_atomic_method_suffix(CrParser *self, CrNode *atomic, CrLocation location);
static CrNode *parse_index_suffix(CrParser *self, CrNode *receiver, CrLocation location, bool empty);
static CrNode *parse_atomic_method_suffix_special(CrParser *self, CrNode *call, CrLocation location);
static CrNode *parse_setter_argument(CrParser *self, CrLocation *end);
static CrNode *parse_single_arg(CrParser *self);
static CrNode *parse_is_a(CrParser *self, CrNode *atomic);
static CrNode *parse_as(CrParser *self, CrNode *atomic, CrystalNodeKind klass);
static CrNode *parse_responds_to(CrParser *self, CrNode *atomic);
static StrView parse_responds_to_name(CrParser *self);
static CrNode *parse_nil_q(CrParser *self, CrNode *atomic);
static CrNode *parse_negation_suffix(CrParser *self, CrNode *atomic);
static CrNode *parse_read_instance_var(CrParser *self, CrNode *atomic);
static CrNode *parse_atomic(CrParser *self);
static CrNode *parse_atomic_without_location(CrParser *self);
static CrNode *parse_type_declaration(CrParser *self, CrNode *var);
static bool next_comes_colon_space(CrParser *self);
static CrNode *new_node_check_type_declaration(CrParser *self, CrystalNodeKind klass);
static CrNode *parse_generic_or_custom_literal(CrParser *self);
static CrNode *parse_custom_literal(CrParser *self, CrNode *type);
static CrNode *parse_annotation(CrParser *self);
static CrNode *parse_begin(CrParser *self);
static CrLocated parse_exception_handler(CrParser *self, CrNode *exp, bool implicit, CrLocation begin_location);
static CrNode *parse_rescue(CrParser *self);
static CrNode *parse_while_or_until(CrParser *self, CrystalNodeKind klass);
static bool call_block_arg_follows(CrParser *self);
static CrCallArgs parse_call_block_arg(CrParser *self, CrNodes args, bool check_paren, const CrNodes *named_args);
static CrystalSpecialMethod special_receiver_method(CrParser *self, bool honor_macro_context);
static CrNode *parse_special_receiver_method(CrParser *self, CrNode *obj, CrystalSpecialMethod method);
static CrNode *parse_call_block_arg_after_dot(CrParser *self, CrNode *obj);
static CrNode *parse_class_def(CrParser *self, bool is_abstract, bool is_struct, const CrToken *doc_token);
static void parse_type_vars(CrParser *self, bool *has, CrStrings *type_vars, int *splat_index);
static CrNode *parse_module_def(CrParser *self);
static CrNode *parse_annotation_def(CrParser *self);
static CrNode *parse_type_declaration_kind(CrParser *self, CrystalNodeKind kind, bool has_doc, StrView doc);
static CrNode *parse_parenthesized_expression(CrParser *self);
static CrNode *parse_fun_literal(CrParser *self);
static void check_not_pipe_before_proc_literal_body(CrParser *self);
static CrNode *parse_fun_literal_param(CrParser *self);
static CrNode *parse_fun_pointer(CrParser *self);
static CrNode *parse_delimiter(CrParser *self, bool want_skip_space);
static CrystalHeredocInput read_literal_piece(void *data, size_t index);
static void assemble_heredoc(CrParser *self, CrPieces *pieces, int indent, CrystalHeredocPieces *out);
static CrNodes combine_interpolation_pieces(CrParser *self, CrPieces *pieces, CrystalDelimiterState ds);
static StrView combine_pieces(CrParser *self, CrPieces *pieces, CrystalDelimiterState ds);
static void consume_delimiter(CrParser *self, CrPieces *pieces, CrystalDelimiterState *delimiter_state,
                              bool *has_interpolation, unsigned int *options, CrLocation *end_location);
static unsigned int consume_regex_options(CrParser *self);
static void consume_heredocs(CrParser *self);
static void consume_heredoc(CrParser *self, CrystalDelimiterState ds_in, CrNode *node);
static StrView parse_string_without_interpolation(CrParser *self, StrView context, bool want_skip_space);
static CrNode *parse_string_literal_without_interpolation(CrParser *self, StrView context, bool want_skip_space);
static CrNode *parse_string_or_symbol_array(CrParser *self, CrystalNodeKind klass, const char *elements_type);
static CrNode *parse_empty_array_literal(CrParser *self);
static CrEntry parse_collection_types(CrParser *self, bool hash, bool allow_types, bool empty, int line, int column);
static CrNode *parse_collection_expression(CrParser *self, bool splat);
static CrNode *parse_array_literal(CrParser *self);
static CrNode *parse_hash_or_tuple_literal(CrParser *self, bool allow_of);
static CrNode *parse_hash_literal(CrParser *self, CrNode *first_key, CrLocation location, bool allow_of);
static bool named_tuple_start(CrParser *self);
static CrNode *parse_tuple(CrParser *self, CrNode *first_exp, CrLocation location);
static CrNode *new_hash_literal(CrParser *self, CrEntries entries, int line, int column, CrLocation end_location,
                                bool allow_of);
static CrNode *parse_named_tuple(CrParser *self, CrLocation location, StrView first_key);
static CrNode *parse_require(CrParser *self);
static CrNode *parse_case(CrParser *self);
static void check_valid_exhaustive_expression(CrParser *self, CrNode *exp);
static void add_when_exp(CrParser *self, CrNodes *when_exps, CrNode *exp);
static bool when_expression_end(CrParser *self);
static CrNode *parse_when_expression(CrParser *self, CrNode *cond, bool single, bool exhaustive);
static CrNode *parse_select(CrParser *self);
static bool valid_select_when(CrParser *self, CrNode *node);
static CrNode *parse_include_or_extend(CrParser *self, CrystalNodeKind klass);
static CrNode *parse_def(CrParser *self, bool is_abstract, const CrToken *doc_token);
static void prepare_parse_def(CrParser *self);
static CrNode *parse_macro(CrParser *self);
static CrLocated parse_macro_body(CrParser *self, CrLocation start_location, CrMacro macro_state);
static CrNodes parse_macro_var_exps(CrParser *self);
static bool check_macro_skip_whitespace(CrParser *self);
static CrNode *parse_percent_macro_expression(CrParser *self);
static CrNode *parse_macro_expression(CrParser *self);
static void check_macro_expression_end(CrParser *self);
static CrNode *parse_percent_macro_control(CrParser *self);
static CrNode *parse_macro_control(CrParser *self, CrLocation start_location, CrMacro macro_state);
static CrNode *parse_nested_macro_body(CrParser *self, CrLocation start_location, CrMacro state);
static CrNode *parse_macro_if(CrParser *self, CrLocation start_location, CrMacro macro_state, bool check_end,
                              bool is_unless);
static CrNode *parse_expression_inside_macro(CrParser *self);
static CrNode *parse_def_helper(CrParser *self, bool is_abstract);
static void check_valid_def_name(CrParser *self);
static void check_valid_def_op_name(CrParser *self);
static CrStrings parse_def_free_vars(CrParser *self);
static void compute_block_arg_yields(CrParser *self, CrNode *block_arg);
static int parse_declared_parameters(CrParser *self, CrNodes *params, CrNodes *extra_assigns, CrNode **double_splat,
                                     CrNode **block_param);
static void check_declared_parameters(CrParser *self, StrView name, CrNodes params, int splat_index,
                                      const CrNode *double_splat, const CrNode *block_param, bool method);
static CrArgExtras parse_param(CrParser *self, CrNodes *params, CrNodes *extra_assigns, bool unused2,
                               bool found_default_value, bool found_splat, CrNode *found_double_splat,
                               bool allow_restrictions);
static CrNode *parse_def_block_param(CrParser *self, CrNodes *extra_assigns, bool has_annotations, CrNodes annotations);
static CrParamName parse_param_name(CrParser *self, CrLocation location, CrNodes *extra_assigns,
                                    bool allow_external_name);
static bool invalid_internal_name_kw(CrystalKeyword keyword);
static bool invalid_internal_name_str(StrView name);
static void check_valid_param_name(CrParser *self, CrToken token);
static CrNode *parse_control_condition(CrParser *self);
static CrNode *parse_if(CrParser *self, bool check_end);
static CrNode *parse_if_after_condition(CrParser *self, CrNode *cond, CrLocation location, bool check_end);
static CrNode *parse_unless(CrParser *self);
static CrNode *parse_unless_after_condition(CrParser *self, CrNode *cond, CrLocation location);
static CrNode *parse_conditional_body(CrParser *self, CrystalNodeKind kind, CrNode *cond, CrLocation location,
                                      bool check_end);
static CrNode *set_visibility(CrParser *self, CrNode *node);
static CrNode *parse_var_or_call(CrParser *self, bool global, bool force_call, CrLocation location_opt);
static bool next_comes_plus_or_minus(CrParser *self);
static CrNode *parse_block(CrParser *self, CrNode *block, bool stop_on_do);
static CrNode *parse_curly_block(CrParser *self, CrNode *block);
static CrNode *parse_block_start(CrParser *self, CrNode *block, CrystalBlockStart start);
static CrNode *parse_block_body(CrParser *self, bool curly);
static void parse_block_params(CrParser *self, CrLocation unused0, CrNodes *block_params, int *splat_index,
                               CrUnpacks *unpacks, bool *has_unpacks);
static CrBlockParam parse_block_param(CrParser *self, bool found_splat, StrList *all_names);
static void push_block_vars(CrParser *self, CrNode *node);
static CrCallArgs *parse_call_args(CrParser *self, bool stop_on_do_after_space, bool allow_curly, bool control);
static CrCallArgs parse_call_list(CrParser *self, bool parenthesized, CrystalTokenKind end_token);
static CrCallArgs *parse_call_args_space_consumed(CrParser *self, bool check_plus_and_minus, bool allow_curly,
                                                  bool control, CrystalTokenKind end_tok, bool allow_beginless_range);
static CrCallArgs parse_call_args_named_args(CrParser *self, CrLocation location, CrNodes args,
                                             const StrView *first_name, bool allow_newline);
static StrView argument_name_at(void *data, size_t index);
static CrNodes parse_named_args(CrParser *self, CrLocation location, const StrView *first_name_in, bool allow_newline);
static CrNode *parse_call_arg(CrParser *self, bool found_double_splat);
static CrNode *parse_out(CrParser *self);
static CrNode *parse_generic_or_global_call(CrParser *self);
static bool parse_type_list_tail(CrParser *self, CrNodes *types, bool proc);
static CrNode *parse_bare_proc_type(CrParser *self);
static CrNode *parse_union_type(CrParser *self);
static CrNode *parse_atomic_type_with_suffix(CrParser *self);
static CrNode *parse_atomic_type(CrParser *self);
static CrNode *parse_grouped_type(CrParser *self, CrLocation location);
static CrNodes parse_union_types(CrParser *self, CrystalTokenKind end_tok, bool allow_splats);
static CrNode *parse_generic(CrParser *self, bool expression);
static CrNode *parse_generic_at(CrParser *self, bool global, CrLocation location, bool expression);
static CrNode *parse_path(CrParser *self);
static CrNode *parse_path_at(CrParser *self, bool global, CrLocation location);
static CrNode *parse_type_args(CrParser *self, CrNode *name);
static CrNodes parse_named_type_args(CrParser *self, CrystalTokenKind end_tok);
static CrNode *parse_type_arg(CrParser *self);
static CrNode *parse_type_suffix(CrParser *self, CrNode *type);
static CrNode *parse_proc_type_output(CrParser *self, const CrNodes *input_types, CrLocation location);
static CrNode *make_nilable_type(CrParser *self, CrNode *type);
static CrNode *make_nilable_expression(CrParser *self, CrNode *type);
static CrNode *make_pointer_type(CrParser *self, CrNode *type);
static CrNode *make_static_array_type(CrParser *self, CrNode *type, CrNode *size);
static CrNode *make_tuple_type(CrParser *self, CrNodes types);
static CrNode *make_named_tuple_type(CrParser *self, CrNodes named_args);
static bool type_start(CrParser *self, bool consume_newlines);
static bool type_start_here(CrParser *self);
static CrNode *parse_typeof(CrParser *self);
static CrNode *parse_visibility_modifier(CrParser *self, CrVisibility modifier);
static CrNode *parse_asm(CrParser *self);
static CrNodes parse_asm_operands(CrParser *self);
static CrNode *parse_asm_operand(CrParser *self);
static CrStrings parse_asm_clobbers(CrParser *self);
static void parse_asm_options(CrParser *self, bool *volatile_, bool *alignstack, bool *intel, bool *can_throw);
static CrNode *parse_yield_with_scope(CrParser *self);
static CrNode *parse_yield(CrParser *self, CrNode *scope, CrLocation location_opt);
static CrNode *parse_control_expression(CrParser *self, CrystalNodeKind klass);
static CrNode *parse_lib(CrParser *self);
static CrNode *parse_member_declaration(CrParser *self, bool library);
static CrNode *parse_lib_body(CrParser *self);
static CrNodes parse_lib_body_expressions(CrParser *self);
static CrNodes parse_declaration_members(CrParser *self, bool library);
static CrystalDeclarationMember declaration_member(CrParser *self, bool library);
static CrNode *parse_lib_body_exp(CrParser *self);
static CrNode *parse_lib_body_exp_without_location(CrParser *self);
static CrNode *parse_external_var(CrParser *self);
static CrNode *parse_fun_def(CrParser *self, bool top_level, bool require_body);
static CrNode *parse_alias(CrParser *self);
static CrNode *parse_pointerof(CrParser *self);
static CrNode *parse_sizeof(CrParser *self, CrystalNodeKind kind);
static CrNode *parse_offsetof(CrParser *self);
static CrNode *parse_type_intrinsic(CrParser *self, CrystalNodeKind kind);
static CrNode *parse_type_def(CrParser *self);
static CrNode *parse_c_struct_or_union(CrParser *self, bool is_union);
static CrNodes parse_c_struct_or_union_body_expressions(CrParser *self);
static void parse_c_struct_or_union_fields(CrParser *self, CrNodes *exps);
static CrNode *parse_enum_def(CrParser *self);
static CrNodes parse_enum_body_expressions(CrParser *self);
static CrNode *parse_enum_member(CrParser *self);
static CrNode *node_and_next_token(CrParser *self, CrNode *node);
static bool end_token(CrParser *self);
static bool can_be_assigned(CrParser *self, CrNode *node);
static StrView consume_def_or_macro_name(CrParser *self);
static CrEquals consume_def_equals_sign_skip_space(CrParser *self);
static CrEquals consume_def_equals_sign(CrParser *self);
static void push_var(CrParser *self, CrNode *var);
static void check_void_value(CrParser *self, CrNode *exp, CrLocation location);
static void check_void_expression_keyword(CrParser *self);
static void check_any(CrParser *self, CrTokens types);
static void check(CrParser *self, CrystalTokenKind type);
static void expect_keyword(CrParser *self, CrystalKeyword k);
static StrView check_ident(CrParser *self);
static StrView check_const(CrParser *self);
static void unexpected_token(CrParser *self, StrView msg, const CrToken *token);
static void unexpected_token_in_atomic(CrParser *self);
static bool is_var(CrParser *self, StrView name);
static StrView temp_arg_name(CrParser *self);
static size_t cr_length(StrView s) { return crystal_utf8_length(s.ptr, s.len); }
static void prepend_node(Arena *a, CrNodes *out, CrNode *n) {
    arena_push(a, out, NULL);
    memmove(out->items + 1, out->items, (out->len - 1) * sizeof(*out->items));
    out->items[0] = n;
}
static void append_nodes(Arena *a, CrNodes *out, CrNodes src) {
    for (size_t i = 0; i < src.len; i++)
        arena_push(a, out, src.items[i]);
}
static CrStrings strings(Arena *a, const StrView *items, size_t len) {
    CrStrings out = {0};
    for (size_t i = 0; i < len; i++)
        arena_push(a, &out, items[i]);
    return out;
}
static bool call_start(CrParser *p, CrLocation loc) {
    for (size_t i = 0; i < p->call_args_start_locations.len; i++) {
        CrLocation x = p->call_args_start_locations.items[i];
        if (x.line == loc.line && x.column == loc.column)
            return true;
    }
    return false;
}
static bool probe_token(CrParser *p, bool lines, CrystalTokenKind kind, bool commit) {
    CrLexer *l = &p->lex;
    CrystalLexCursor saved = l->cursor;
    cr_copy_token(&l->temp_token, l->token);
    cr_next_skip(l, lines ? CRYSTAL_LEX_SKIP_LINES : CRYSTAL_LEX_SKIP_SPACE);
    bool ok = l->token.type == kind;
    if (!ok || !commit) {
        l->cursor = saved;
        cr_copy_token(&l->token, l->temp_token);
    }
    return ok;
}
static bool probe_type(CrParser *p, bool lines) {
    CrLexer *l = &p->lex;
    CrystalLexCursor saved = l->cursor;
    cr_copy_token(&l->temp_token, l->token);
    cr_next_skip(l, lines ? CRYSTAL_LEX_SKIP_LINES : CRYSTAL_LEX_SKIP_SPACE);
    bool ok = !l->error.message.len && type_start_here(p);
    if (l->error.message.len) {
        l->error = (CrError){0};
        ok = false;
    }
    l->cursor = saved;
    cr_copy_token(&l->token, l->temp_token);
    return ok;
}
static void heredoc_newline(CrLexer *l) {
    CrParser *p = (CrParser *)l;
    if (!p->consuming_heredocs && l->heredocs.len)
        consume_heredocs(p);
}
void cr_parser_init(CrParser *p, CrAst *ast, StrView src) {
    *p = (CrParser){.ast = ast, .block_arity = -1};
    cr_lexer_init(&p->lex, &ast->arena, src);
    p->lex.on_newline = heredoc_newline;
    push_scope(p, false);
}
CrParseResult cr_parse(CrAst *ast, StrView src, StrView filename) {
    CrParser p;
    cr_parser_init(&p, ast, src);
    p.filename = filename;
    CrNode *root = p.lex.error.message.len ? NULL : parse(&p);
    CrError error = p.lex.error;
    return (CrParseResult){
        error.message.len ? NULL : root, !error.message.len, error.message, error.line, error.column, p.lex.warnings};
}

static bool failed(const CrParser *p) { return p->lex.error.message.len != 0; }
static CrNode *colon_declaration(CrParser *self) {
    const StrView name = value_s(self);
    CrNode *var = at_end(at(var_node(self, name), cr_location(self->lex.token)), cr_token_end(&self->lex));
    cr_next(&self->lex);
    if (failed(self))
        return NULL;
    if (self->lex.token.type != CRYSTAL_TOK_SPACE) {
        warn(self, cr_location(self->lex.token),
             SV_LIT("space required before colon in type declaration (run `crystal tool format` to fix this)"));
    }
    cr_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(self))
        return NULL;
    check(self, CRYSTAL_TOK_OP_COLON);
    if (failed(self))
        return NULL;
    CrNode *type_declaration = parse_type_declaration(self, var);
    if (failed(self))
        return NULL;
    return set_visibility(self, type_declaration);
}
static void require_outer(CrParser *self, StrView message) {
    if (self->def_nest || self->fun_nest) {
        cr_fail(&self->lex,
                cr_concat(self->lex.arena, message, sv_from_cstr((self->def_nest > 0 ? " inside def" : " inside fun"))),
                self->lex.token.line_number, self->lex.token.column_number, 0);
        return;
    }
}
static CrNode *splat_type(CrParser *self, bool argument) {
    const CrLocation location = cr_location(self->lex.token);
    bool splat = false;
    if (self->lex.token.type == CRYSTAL_TOK_OP_STAR) {
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(self))
            return NULL;
        splat = true;
    }
    CrNode *type = argument ? parse_type_arg(self) : parse_union_type(self);
    if (failed(self))
        return NULL;
    if (splat)
        type = at(unary(self, CRYSTAL_NODE_Splat, type), location);
    return type;
}
static CrNode *parse(CrParser *self) {
    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_STATEMENT);
    if (failed(self))
        return NULL;
    CrNode *n = parse_expressions(self);
    if (failed(self))
        return NULL;
    check(self, CRYSTAL_TOK_EOF_);
    if (failed(self))
        return NULL;
    return n;
}
CrNode *cr_parse_mode(CrParser *self, CrParseMode mode) {
    switch (mode) {
    case CR_MODE_Normal:
        return parse(self);
    case CR_MODE_Lib:
        return parse_lib_body(self);
    case CR_MODE_LibStructOrUnion:
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_STATEMENT);
        if (failed(self))
            return NULL;
        return expressions_from(self, parse_c_struct_or_union_body_expressions(self));
    case CR_MODE_Enum:
        break;
    }
    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_STATEMENT);
    if (failed(self))
        return NULL;
    return expressions_from(self, parse_enum_body_expressions(self));
}
static CrNode *expressions_from(CrParser *self, CrNodes v) {
    if ((!v.len))
        return nop(self);
    if (v.len == 1)
        return v.items[0];
    CrNode *e = make(self, CRYSTAL_NODE_Expressions);
    e->exps = v;
    return e;
}
static CrNode *new_expressions(CrParser *self, CrNodes v) {
    CrNode *e = make(self, CRYSTAL_NODE_Expressions);
    e->exps = v;
    return e;
}
static CrNode *var_node(CrParser *self, StrView name) {
    CrNode *n = make(self, CRYSTAL_NODE_Var);
    n->name = name;
    return n;
}
static CrNode *call_node(CrParser *self, CrNode *obj, StrView name, CrNodes args, CrNode *block, CrNode *block_arg,
                         const CrNodes *named_args, bool global) {
    CrNode *n = make(self, CRYSTAL_NODE_Call);
    n->obj = obj;
    n->name = name;
    n->args = args;
    n->block = block;
    n->block_arg = block_arg;
    if (named_args) {
        n->named_args = (*named_args);
        n->has_named_args = true;
    }
    n->global = global;
    return n;
}
static CrNode *path_global(CrParser *self, StrView name) {
    CrNode *n = make(self, CRYSTAL_NODE_Path);
    n->names = strings(self->lex.arena, (StrView[]){name}, 1);
    n->global = true;
    return n;
}
static CrNode *string_literal(CrParser *self, StrView s) {
    CrNode *n = make(self, CRYSTAL_NODE_StringLiteral);
    n->value = s;
    return n;
}
static CrNode *number_literal(CrParser *self, long long v) {
    CrNode *n = make(self, CRYSTAL_NODE_NumberLiteral);
    n->value = integer(self->lex.arena, (long long)(v));
    n->number_kind = CRYSTAL_NUM_I32;
    return n;
}
static CrNode *unary(CrParser *self, CrystalNodeKind k, CrNode *exp) {
    CrNode *n = make(self, k);
    n->exp = exp;
    return n;
}
static CrNode *concat_expressions(CrParser *self, CrNode *x, CrNode *y) {
    if (y->kind == CRYSTAL_NODE_Nop)
        return x;
    if (x->kind == CRYSTAL_NODE_Nop)
        return y;
    if ((x->kind == CRYSTAL_NODE_Expressions) && x->keyword == CR_EXP_NONE) {
        if ((y->kind == CRYSTAL_NODE_Expressions) && y->keyword == CR_EXP_NONE) {
            append_nodes(self->lex.arena, &x->exps, y->exps);
        } else {
            arena_push(self->lex.arena, &x->exps, (y));
        }
        return at_end(x, cr_end_loc(y));
    } else if ((y->kind == CRYSTAL_NODE_Expressions) && y->keyword == CR_EXP_NONE) {
        prepend_node(self->lex.arena, &y->exps, x);
        return at(y, cr_loc(x));
    }
    CrNode *e = new_expressions(self, nodes(self->lex.arena, (CrNode *[]){x, y}, 2));
    return at_end(at(e, cr_loc(x)), cr_end_loc(y));
}
static CrNode *parse_expressions(CrParser *self) {
    if (failed(self))
        return NULL;
    bool saved_stop = self->stop_on_do;
    self->stop_on_do = false;
    CrNode *result = parse_expressions_internal(self);
    if (failed(self))
        return NULL;
    self->stop_on_do = saved_stop;
    return result;
}
typedef struct {
    CrParser *parser;
    CrNodes nodes;
} CrParseExpressionsInternalList;
static bool parse_expressions_internal_end(void *data) {
    if (failed(((CrParseExpressionsInternalList *)data)->parser))
        return true;
    return end_token(((CrParseExpressionsInternalList *)data)->parser);
}
static void *parse_expressions_internal_empty(void *data) {
    if (failed(((CrParseExpressionsInternalList *)data)->parser))
        return NULL;
    return nop(((CrParseExpressionsInternalList *)data)->parser);
}
static void *parse_expressions_internal_parse(void *data) {
    if (failed(((CrParseExpressionsInternalList *)data)->parser))
        return NULL;
    return parse_multi_assign(((CrParseExpressionsInternalList *)data)->parser);
}
static void parse_expressions_internal_separator(void *data, bool first) {
    if (failed(((CrParseExpressionsInternalList *)data)->parser))
        return;
    CrParser *parser = ((CrParseExpressionsInternalList *)data)->parser;
    if (first)
        parser->lex.slash_is_regex = true;
    cr_skip(&parser->lex, CRYSTAL_LEX_SKIP_STATEMENT);
    if (failed(((CrParseExpressionsInternalList *)data)->parser))
        return;
}
static void parse_expressions_internal_append(void *data, void *expression) {
    if (failed(((CrParseExpressionsInternalList *)data)->parser))
        return;
    arena_push(((CrParseExpressionsInternalList *)data)->parser->lex.arena,
               &((CrParseExpressionsInternalList *)data)->nodes, (((CrNode *)expression)));
}
static void *parse_expressions_internal_finish(void *data) {
    if (failed(((CrParseExpressionsInternalList *)data)->parser))
        return NULL;
    CrParseExpressionsInternalList *state = ((CrParseExpressionsInternalList *)data);
    return expressions_from(state->parser, state->nodes);
}
static CrNode *parse_expressions_internal(CrParser *self) {
    ;
    CrParseExpressionsInternalList list = (CrParseExpressionsInternalList){.parser = self, .nodes = (CrNodes){0}};
    static const CrystalParseExpressionListOps ops = {
        parse_expressions_internal_end,       parse_expressions_internal_empty,  parse_expressions_internal_parse,
        parse_expressions_internal_separator, parse_expressions_internal_append, parse_expressions_internal_finish,
    };
    return ((CrNode *)crystal_parse_expression_list(&ops, &list));
}
static CrNode *parse_multi_assign(CrParser *self) {
    const CrLocation location = cr_location(self->lex.token);
    bool has_lhs_splat = false;
    int lhs_splat_index = 0;
    CrLocation lhs_splat_location = (CrLocation){0};
    if (self->lex.token.type == CRYSTAL_TOK_OP_STAR) {
        has_lhs_splat = true;
        lhs_splat_index = 0;
        lhs_splat_location = cr_location(self->lex.token);
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return NULL;
    }

    CrNode *last = parse_expression(self);
    if (failed(self))
        return NULL;
    cr_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(self))
        return NULL;

    const bool last_is_target = multi_assign_target(self, last) || multi_assign_middle(self, last);

    switch (self->lex.token.type) {
    case CRYSTAL_TOK_OP_COMMA:
        if (!last_is_target) {
            if (has_lhs_splat) {
                unexpected_token(self, SV_LIT(""), NULL);
                return NULL;
            }
            if (last->kind == CRYSTAL_NODE_Path) {
                fail_here(self, SV_LIT("Multiple assignment is not allowed for constants"));
                return NULL;
            }
            unexpected_token(self, SV_LIT(""), NULL);
            return NULL;
        }
        break;
    case CRYSTAL_TOK_NEWLINE:
    case CRYSTAL_TOK_OP_SEMICOLON:
        if (has_lhs_splat && !multi_assign_middle(self, last)) {
            unexpected_token(self, SV_LIT(""), NULL);
            return NULL;
        }
        if (!has_lhs_splat)
            return last;
        break;
    default:
        if (end_token(self)) {
            if (has_lhs_splat && !multi_assign_middle(self, last)) {
                unexpected_token(self, SV_LIT(""), NULL);
                return NULL;
            }
            if (!has_lhs_splat)
                return last;
        } else {
            unexpected_token(self, SV_LIT(""), NULL);
            return NULL;
        }
    }

    CrNodes exps = (CrNodes){0};
    arena_push(self->lex.arena, &exps, (last));
    int i = 0;
    int assign_index = -1;

    while (self->lex.token.type == CRYSTAL_TOK_OP_COMMA) {
        if (assign_index == -1 && multi_assign_middle(self, last))
            assign_index = i;
        i++;
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(self))
            return NULL;
        if (self->lex.token.type == CRYSTAL_TOK_OP_STAR) {
            if (assign_index == -1) {
                if (has_lhs_splat) {
                    fail_here(self, SV_LIT("splat assignment already specified"));
                    return NULL;
                }
                has_lhs_splat = true;
                lhs_splat_index = i;
                lhs_splat_location = cr_location(self->lex.token);
            } else {
                unexpected_token(self, SV_LIT(""), NULL);
                return NULL;
            }
            cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
            if (failed(self))
                return NULL;
        }
        last = parse_op_assign(self, false, true);
        if (failed(self))
            return NULL;
        if (assign_index == -1 && !multi_assign_target(self, last) && !multi_assign_middle(self, last)) {
            unexpected_token(self, SV_LIT(""), NULL);
            return NULL;
        }
        arena_push(self->lex.arena, &exps, (last));
        cr_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return NULL;
    }

    if (assign_index == -1 && multi_assign_middle(self, last))
        assign_index = i;
    if (assign_index == -1) {
        unexpected_token(self, SV_LIT(""), NULL);
        return NULL;
    }

    CrNodes targets = (CrNodes){0};
    for (int k = 0; k < assign_index; k++) {
        arena_push(self->lex.arena, &targets, (multi_assign_left_hand(self, exps.items[((size_t)k)])));
        if (failed(self))
            return NULL;
    }

    CrNode *assign = exps.items[((size_t)assign_index)];
    CrNodes values = (CrNodes){0};
    if (assign->kind == CRYSTAL_NODE_Assign) {
        arena_push(self->lex.arena, &targets, (multi_assign_left_hand(self, assign->target)));
        if (failed(self))
            return NULL;
        arena_push(self->lex.arena, &values, (assign->value_node));
    } else if (assign->kind == CRYSTAL_NODE_Call) {
        assign->name = sv_sub(assign->name, 0, assign->name.len - 1);
        arena_push(self->lex.arena, &targets, (assign));
        arena_push(self->lex.arena, &values, (assign->args.items[assign->args.len - 1]));
        --assign->args.len;
    } else {
        fail_here(self, SV_LIT("BUG: multi_assign index expression can only be Assign or Call"));
        return NULL;
    }

    if (has_lhs_splat) {
        CrNode *t = targets.items[((size_t)lhs_splat_index)];
        targets.items[((size_t)lhs_splat_index)] = at(unary(self, CRYSTAL_NODE_Splat, t), lhs_splat_location);
    }

    for (size_t k = ((size_t)assign_index) + 1; k < exps.len; k++)
        arena_push(self->lex.arena, &values, (exps.items[k]));
    if (values.len != 1) {
        if (has_lhs_splat) {
            if (targets.len - 1 > values.len) {
                fail_at(self, SV_LIT("Multiple assignment count mismatch"), location);
                return NULL;
            }
        } else {
            if (targets.len != values.len) {
                fail_at(self, SV_LIT("Multiple assignment count mismatch"), location);
                return NULL;
            }
        }
    }

    CrNode *multi = make(self, CRYSTAL_NODE_MultiAssign);
    multi->exps = targets;
    multi->exps2 = values;
    at(multi, location);
    return parse_expression_suffix(self, multi, location);
}
static bool multi_assign_target(CrParser *self, CrNode *exp) {
    (void)self;
    switch (exp->kind) {
    case CRYSTAL_NODE_Underscore:
    case CRYSTAL_NODE_Var:
    case CRYSTAL_NODE_InstanceVar:
    case CRYSTAL_NODE_ClassVar:
    case CRYSTAL_NODE_Global:
        return true;
    case CRYSTAL_NODE_Call:
        return !exp->has_parentheses && !exp->block && (!cr_has_args(exp) || sv_eq(exp->name, SV_LIT("[]")));
    default:
        return false;
    }
}
static bool multi_assign_middle(CrParser *self, CrNode *exp) {
    (void)self;
    if (exp->kind == CRYSTAL_NODE_Assign)
        return true;
    if (exp->kind == CRYSTAL_NODE_Call)
        return crystal_name_is_setter(exp->name.ptr, exp->name.len) || sv_eq(exp->name, SV_LIT("[]="));
    return false;
}
static CrNode *multi_assign_left_hand(CrParser *self, CrNode *exp) {
    if (exp->kind == CRYSTAL_NODE_Path) {
        fail_at(self, SV_LIT("can't assign to constant in multiple assignment"), cr_loc(exp));
        return NULL;
    }
    if (exp->kind == CRYSTAL_NODE_Call) {
        CrNode *obj = exp->obj;
        if (!obj) {
            if ((!exp->args.len))
                exp = at_node(var_node(self, exp->name), exp);
        } else if (obj->kind == CRYSTAL_NODE_Global) {
            if (sv_eq(obj->name, SV_LIT("$~")) && sv_eq(exp->name, SV_LIT("[]"))) {
                fail_at(self, SV_LIT("global match data cannot be assigned to"), cr_loc(obj));
                return NULL;
            }
        }
    }
    if (exp->kind == CRYSTAL_NODE_Var) {
        if (sv_eq(exp->name, SV_LIT("self"))) {
            fail_at(self, SV_LIT("can't change the value of self"), cr_loc(exp));
            return NULL;
        }
        push_var(self, exp);
        if (failed(self))
            return NULL;
    }
    return exp;
}
static CrNode *parse_expression(CrParser *self) {
    const CrLocation location = cr_location(self->lex.token);
    CrNode *atomic = parse_op_assign(self, true, true);
    if (failed(self))
        return NULL;
    return parse_expression_suffix(self, atomic, location);
}
static CrNode *parse_expression_suffix(CrParser *self, CrNode *atomic, CrLocation location) {

    while (true) {
        const CrystalKeyword keyword = self->lex.token.vkind == CR_KEYWORD ? self->lex.token.kw : CRYSTAL_KW_None;
        switch (crystal_parse_suffix(self->lex.token.type, keyword)) {
        case CRYSTAL_SUFFIX_SPACE:
            cr_next(&self->lex);
            if (failed(self))
                return NULL;
            break;
        case CRYSTAL_SUFFIX_IF: {
            self->lex.slash_is_regex = true;
            cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_STATEMENT);
            if (failed(self))
                return NULL;
            CrNode *exp = parse_op_assign_no_control(self, true, true);
            if (failed(self))
                return NULL;
            CrNode *n = make(self, CRYSTAL_NODE_If);
            n->cond = exp;
            n->then_ = atomic;
            n->else_ = nop(self);
            atomic = at_end_node(at(n, location), exp);
        } break;
        case CRYSTAL_SUFFIX_UNLESS: {
            self->lex.slash_is_regex = true;
            cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_STATEMENT);
            if (failed(self))
                return NULL;
            CrNode *exp = parse_op_assign_no_control(self, true, true);
            if (failed(self))
                return NULL;
            CrNode *n = make(self, CRYSTAL_NODE_Unless);
            n->cond = exp;
            n->then_ = atomic;
            n->else_ = nop(self);
            atomic = at_end_node(at(n, location), exp);
        } break;
        case CRYSTAL_SUFFIX_WHILE:
            fail_token(self, SV_LIT("trailing `while` is not supported"), self->lex.token, 0);
            return NULL;
            break;
        case CRYSTAL_SUFFIX_UNTIL:
            fail_token(self, SV_LIT("trailing `until` is not supported"), self->lex.token, 0);
            return NULL;
            break;
        case CRYSTAL_SUFFIX_RESCUE: {
            const CrLocation rescue_location = cr_location(self->lex.token);
            cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
            if (failed(self))
                return NULL;
            CrNode *rescue_body = parse_op_assign(self, true, true);
            if (failed(self))
                return NULL;
            CrNode *r = make(self, CRYSTAL_NODE_Rescue);
            r->body = rescue_body;
            at_end_node(at(r, rescue_location), rescue_body);
            CrNode *ex = make(self, CRYSTAL_NODE_ExceptionHandler);
            ex->exps = nodes(self->lex.arena, (CrNode *[]){r}, 1);
            ex->has_exps = true;
            if (atomic->kind == CRYSTAL_NODE_Assign) {
                ex->body = atomic->value_node;
                atomic->value_node = ex;
            } else {
                ex->body = atomic;
                atomic = ex;
            }
            at_end_node(at(ex, location), rescue_body);
            ex->suffix_ = true;
            break;
        }
        case CRYSTAL_SUFFIX_ENSURE: {
            const CrLocation ensure_location = cr_location(self->lex.token);
            cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
            if (failed(self))
                return NULL;
            CrNode *ensure_body = parse_op_assign(self, true, true);
            if (failed(self))
                return NULL;
            CrNode *ex = make(self, CRYSTAL_NODE_ExceptionHandler);
            ex->ensure_ = ensure_body;
            if (atomic->kind == CRYSTAL_NODE_Assign) {
                ex->body = atomic->value_node;
                atomic->value_node = ex;
            } else {
                ex->body = atomic;
                atomic = ex;
            }
            at_end_node(at(ex, location), ensure_body);
            ex->ensure_location = ensure_location;
            ex->suffix_ = true;
            break;
        }
        case CRYSTAL_SUFFIX_STOP:
            return atomic;
        case CRYSTAL_SUFFIX_CHECK_END:
            if (end_token(self))
                return atomic;
            unexpected_token(self, SV_LIT(""), NULL);
            return NULL;
        }
    }
}
static CrNode *parse_op_assign_no_control(CrParser *self, bool allow_ops, bool allow_suffix) {
    check_void_expression_keyword(self);
    if (failed(self))
        return NULL;
    return parse_op_assign(self, allow_ops, allow_suffix);
}
static CrNode *parse_op_assign(CrParser *self, bool allow_ops, bool allow_suffix) {
    if (failed(self))
        return NULL;
    const bool has_doc = self->lex.token.has_doc;
    const StrView doc = self->lex.token.doc;
    const CrLocation location = cr_location(self->lex.token);

    CrNode *atomic = parse_question_colon(self);
    if (failed(self))
        return NULL;

    while (true) {
        const CrLocation name_location = cr_location(self->lex.token);
        const CrystalParseAssignment action = crystal_parse_assignment(self->lex.token.type, allow_ops, allow_suffix);
        if (action == CRYSTAL_ASSIGN_STOP)
            break;
        if (action == CRYSTAL_ASSIGN_UNEXPECTED) {
            unexpected_token(self, SV_LIT(""), NULL);
            return NULL;
        }
        if (action == CRYSTAL_ASSIGN_SPACE) {
            cr_next(&self->lex);
            if (failed(self))
                return NULL;
            continue;
        }
        if (action == CRYSTAL_ASSIGN_SIMPLE) {
            self->lex.slash_is_regex = true;
            if (!can_be_assigned(self, atomic))
                break;

            if ((atomic->kind == CRYSTAL_NODE_Call) && sv_eq(atomic->name, SV_LIT("[]"))) {
                cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
                if (failed(self))
                    return NULL;
                atomic->name = SV_LIT("[]=");
                atomic->name_size_ = 0;
                CrNode *arg = parse_op_assign_no_control(self, true, true);
                if (failed(self))
                    return NULL;
                arena_push(self->lex.arena, &atomic->args, (arg));
                atomic->end_location = cr_end_loc(arg);
            } else {
                if ((atomic->kind == CRYSTAL_NODE_Path) &&
                    (inside_def(self) || inside_fun(self) || self->is_constant_assignment)) {
                    fail_here(
                        self,
                        SV_LIT("dynamic constant assignment. Constants can only be declared at the top level or inside "
                               "other types."));
                    return NULL;
                }
                if (atomic->kind == CRYSTAL_NODE_Path)
                    self->is_constant_assignment = true;
                if ((atomic->kind == CRYSTAL_NODE_Var) && sv_eq(atomic->name, SV_LIT("self"))) {
                    fail_at(self, SV_LIT("can't change the value of self"), location);
                    return NULL;
                }
                if ((atomic->kind == CRYSTAL_NODE_Call) && !(!atomic->name.len) &&
                    (atomic->name.ptr[atomic->name.len - 1] == '?' || atomic->name.ptr[atomic->name.len - 1] == '!')) {
                    // `start_token` aliases the live token in the original.
                    unexpected_token(self, SV_LIT(""), NULL);
                    return NULL;
                }
                if (atomic->kind == CRYSTAL_NODE_Call)
                    atomic = at_node(var_node(self, atomic->name), atomic);

                cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
                if (failed(self))
                    return NULL;

                const bool needs_new_scope = crystal_parse_assignment_scope(atomic->kind, self->def_nest != 0);
                if ((atomic->kind == CRYSTAL_NODE_Var) && cr_special(atomic))
                    self->assigns_special_var = true;

                bool returned_uninitialized = false;
                if (needs_new_scope)
                    push_scope(self, false);
                CrNode *atomic_value = NULL;
                if (tok_kw(self, CRYSTAL_KW_UNINITIALIZED) &&
                    ((atomic->kind == CRYSTAL_NODE_Var) || (atomic->kind == CRYSTAL_NODE_InstanceVar) ||
                     (atomic->kind == CRYSTAL_NODE_ClassVar) || (atomic->kind == CRYSTAL_NODE_Global))) {
                    push_var(self, atomic);
                    if (failed(self))
                        return NULL;
                    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
                    if (failed(self))
                        return NULL;
                    CrNode *type = parse_bare_proc_type(self);
                    if (failed(self))
                        return NULL;
                    CrNode *u = make(self, CRYSTAL_NODE_UninitializedVar);
                    u->var = atomic;
                    u->declared_type = type;
                    atomic = at_end_node(at(u, location), type);
                    returned_uninitialized = true;
                    atomic_value = atomic;
                } else if ((atomic->kind == CRYSTAL_NODE_Var) && !is_var(self, atomic->name)) {
                    arena_push(self->lex.arena, &self->assigned_vars, (atomic->name));
                    CrNode *value = parse_op_assign_no_control(self, true, true);
                    if (failed(self))
                        return NULL;
                    --self->assigned_vars.len;
                    atomic_value = value;
                } else {
                    atomic_value = parse_op_assign_no_control(self, true, true);
                    if (failed(self))
                        return NULL;
                }
                if (needs_new_scope)
                    --self->var_scopes.len;
                if (returned_uninitialized)
                    return atomic;

                if (atomic->kind == CRYSTAL_NODE_Path)
                    self->is_constant_assignment = false;
                push_var(self, atomic);
                if (failed(self))
                    return NULL;

                CrNode *a = make(self, CRYSTAL_NODE_Assign);
                a->target = atomic;
                a->value_node = atomic_value;
                at(a, location);
                cr_assign_doc(a, has_doc, doc);
                atomic = a;
            }
        } else {
            if (!can_be_assigned(self, atomic))
                break;
            if (atomic->kind == CRYSTAL_NODE_Path) {
                fail_here(self, SV_LIT("can't reassign to constant"));
                return NULL;
            }
            if ((atomic->kind == CRYSTAL_NODE_Var) && sv_eq(atomic->name, SV_LIT("self"))) {
                fail_at(self, SV_LIT("can't change the value of self"), location);
                return NULL;
            }
            if ((atomic->kind == CRYSTAL_NODE_Call) && !sv_eq(atomic->name, SV_LIT("[]")) &&
                !var_in_scope(self, atomic->name)) {
                fail_here(
                    self,
                    cr_concat(self->lex.arena,
                              cr_concat(self->lex.arena,
                                        cr_concat(self->lex.arena,
                                                  cr_concat(self->lex.arena, SV_LIT("'"),
                                                            sv_from_cstr(crystal_token_name(self->lex.token.type))),
                                                  SV_LIT("' before definition of '")),
                                        atomic->name),
                              SV_LIT("'")));
                return NULL;
            }
            push_var(self, atomic);
            if (failed(self))
                return NULL;
            StrView method = sv_from_cstr(crystal_token_name(self->lex.token.type));
            const StrView tos = cr_spelling(self->lex.arena, self->lex.token);
            method = sv_sub(method, 0, tos.len - 1);
            cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
            if (failed(self))
                return NULL;
            CrNode *value = parse_op_assign_no_control(self, true, true);
            if (failed(self))
                return NULL;
            CrNode *op = make(self, CRYSTAL_NODE_OpAssign);
            op->target = atomic;
            op->value = method;
            op->value_node = value;
            at(op, location);
            op->name_location = name_location;
            atomic = op;
        }
        allow_ops = true;
    }
    return atomic;
}
static CrystalTokenKind parse_question_colon_token(const void *data) {
    if (failed(((const CrParser *)data)))
        return CRYSTAL_TOK_EOF_;
    return ((const CrParser *)data)->lex.token.type;
}
static void *parse_question_colon_condition(void *data) {
    if (failed(((CrParser *)data)))
        return NULL;
    return parse_range(((CrParser *)data));
}
static void parse_question_colon_before_true(void *data, void *condition) {
    if (failed(((CrParser *)data)))
        return;
    CrParser *parser = ((CrParser *)data);
    check_void_value(parser, ((CrNode *)condition), cr_location(parser->lex.token));
    if (failed(((CrParser *)data)))
        return;
    cr_next_skip(&parser->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(((CrParser *)data)))
        return;
    ++parser->no_type_declaration;
}
static void parse_question_colon_before_false(void *data) {
    if (failed(((CrParser *)data)))
        return;
    CrParser *parser = ((CrParser *)data);
    cr_skip(&parser->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(((CrParser *)data)))
        return;
    check(parser, CRYSTAL_TOK_OP_COLON);
    if (failed(((CrParser *)data)))
        return;
    cr_next_skip(&parser->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(((CrParser *)data)))
        return;
}
static void *parse_question_colon_combine(void *data, void *condition, void *true_value, void *false_value) {
    if (failed(((CrParser *)data)))
        return NULL;
    CrParser *parser = ((CrParser *)data);
    --parser->no_type_declaration;
    CrNode *n = make(parser, CRYSTAL_NODE_If);
    n->cond = ((CrNode *)condition);
    n->then_ = ((CrNode *)true_value);
    n->else_ = ((CrNode *)false_value);
    n->ternary = true;
    return at_end_node(at_node(n, n->cond), n->else_);
}
static CrNode *parse_question_colon(CrParser *self) {
    static const CrystalParseTernaryOps ops = {
        parse_question_colon_token,        parse_question_colon_condition, parse_question_colon_before_true,
        parse_question_colon_before_false, parse_question_colon_combine,
    };
    return ((CrNode *)crystal_parse_ternary(&ops, self));
}
typedef struct {
    CrParser *parser;
    CrLocation location;
} CrParseRangeRange;
static CrystalTokenKind parse_range_token(const void *data) {
    if (failed(((const CrParseRangeRange *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    return ((const CrParseRangeRange *)data)->parser->lex.token.type;
}
static void *parse_range_start(void *data, bool omitted) {
    if (failed(((CrParseRangeRange *)data)->parser))
        return NULL;
    CrParser *parser = ((CrParseRangeRange *)data)->parser;
    return omitted ? nop(parser) : parse_or(parser);
}
static void *parse_range_append(void *data, void *lhs, bool exclusive) {
    if (failed(((CrParseRangeRange *)data)->parser))
        return NULL;
    CrParseRangeRange *state = ((CrParseRangeRange *)data);
    return new_range(state->parser, ((CrNode *)lhs), state->location, exclusive);
}
static CrNode *parse_range(CrParser *self) {
    ;
    CrParseRangeRange range = (CrParseRangeRange){.parser = self, .location = cr_location(self->lex.token)};
    static const CrystalParseRangeOps ops = {
        parse_range_token,
        parse_range_start,
        parse_range_append,
    };
    return ((CrNode *)crystal_parse_range(&ops, &range));
}
static CrNode *new_range(CrParser *self, CrNode *exp, CrLocation location, bool exclusive) {
    CrLocation end_location = cr_token_end(&self->lex);
    check_void_value(self, exp, location);
    if (failed(self))
        return NULL;
    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(self))
        return NULL;
    check_void_expression_keyword(self);
    if (failed(self))
        return NULL;
    CrNode *right = NULL;
    const bool at_end_token = end_token(self);
    if (failed(self))
        return NULL;
    if (crystal_parse_omits_range_end(self->lex.token.type, at_end_token)) {
        right = nop(self);
    } else {
        right = parse_or(self);
        if (failed(self))
            return NULL;
        end_location = cr_end_loc(right);
    }
    CrNode *r = make(self, CRYSTAL_NODE_RangeLiteral);
    r->left = exp;
    r->right = right;
    r->exclusive = exclusive;
    return at_end(at(r, location), end_location);
}
typedef struct {
    CrParser *parser;
    CrOperand operand;
    CrLocation location;
    CrystalPrecedence precedence;
} CrParseBinaryBinary;
static CrystalTokenKind parse_binary_token(const void *data) {
    if (failed(((const CrParseBinaryBinary *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    return ((const CrParseBinaryBinary *)data)->parser->lex.token.type;
}
static void parse_binary_space(void *data) {
    if (failed(((CrParseBinaryBinary *)data)->parser))
        return;
    cr_next(&((CrParseBinaryBinary *)data)->parser->lex);
    if (failed(((CrParseBinaryBinary *)data)->parser))
        return;
}
static void *parse_binary_operand(void *data) {
    if (failed(((CrParseBinaryBinary *)data)->parser))
        return NULL;
    CrParseBinaryBinary *state = ((CrParseBinaryBinary *)data);
    return state->operand(state->parser);
}
static char parse_binary_number_prefix(const void *data) {
    if (failed(((const CrParseBinaryBinary *)data)->parser))
        return 0;
    const StrView value = cr_value(((const CrParseBinaryBinary *)data)->parser->lex.arena,
                                   ((const CrParseBinaryBinary *)data)->parser->lex.token);
    return (!value.len) ? '\0' : value.ptr[0];
}
static void *parse_binary_combine(void *data, void *lhs, CrystalNodeKind kind, bool right_associative,
                                  char signed_prefix) {
    if (failed(((CrParseBinaryBinary *)data)->parser))
        return NULL;
    CrParseBinaryBinary *state = ((CrParseBinaryBinary *)data);
    CrParser *parser = state->parser;
    CrNode *left = ((CrNode *)lhs);
    if (!signed_prefix) {
        check_void_value(parser, left, state->location);
        if (failed(((CrParseBinaryBinary *)data)->parser))
            return NULL;
    }
    const StrView method = (signed_prefix ? cr_keep(parser->lex.arena, sv_make(&signed_prefix, 1))
                                          : sv_from_cstr(crystal_token_name(parser->lex.token.type)));
    const CrLocation name_location = cr_location(parser->lex.token);
    if (signed_prefix) {
        // Resume immediately after the sign so the right operand sees an unsigned token.
        cr_decode(&parser->lex, parser->lex.token.start + 1);
        if (failed(((CrParseBinaryBinary *)data)->parser))
            return NULL;
        cr_next(&parser->lex);
        if (failed(((CrParseBinaryBinary *)data)->parser))
            return NULL;
    } else {
        if (state->precedence != CRYSTAL_PREC_ADD)
            parser->lex.slash_is_regex = true;
        cr_next_skip(&parser->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(((CrParseBinaryBinary *)data)->parser))
            return NULL;
    }
    CrNode *right = right_associative ? parse_pow(parser) : state->operand(parser);
    if (failed(((CrParseBinaryBinary *)data)->parser))
        return NULL;
    CrNode *n = NULL;
    if (kind == CRYSTAL_NODE_Call) {
        n = call_node(parser, left, method, nodes(parser->lex.arena, (CrNode *[]){right}, 1), NULL, NULL, NULL, false);
    } else {
        n = make(parser, kind);
        n->left = left;
        n->right = right;
    }
    n = at_end_node(at(n, state->location), right);
    if (n->kind == CRYSTAL_NODE_Call)
        n->name_location = name_location;
    return n;
}
static CrNode *parse_binary(CrParser *self, CrystalPrecedence precedence, CrOperand operand) {
    ;
    CrParseBinaryBinary context = (CrParseBinaryBinary){
        .parser = self, .operand = operand, .location = cr_location(self->lex.token), .precedence = precedence};
    static const CrystalParseBinaryOps ops = {
        parse_binary_token, parse_binary_space, parse_binary_operand, parse_binary_number_prefix, parse_binary_combine,
    };
    return ((CrNode *)crystal_parse_binary(precedence, &ops, &context));
}
static CrNode *parse_or(CrParser *self) { return parse_binary(self, CRYSTAL_PREC_OR, parse_and); }
static CrNode *parse_and(CrParser *self) { return parse_binary(self, CRYSTAL_PREC_AND, parse_equality); }
static CrNode *parse_equality(CrParser *self) { return parse_binary(self, CRYSTAL_PREC_ORDER, parse_cmp); }
static CrNode *parse_cmp(CrParser *self) { return parse_binary(self, CRYSTAL_PREC_COMPARE, parse_logical_or); }
static CrNode *parse_logical_or(CrParser *self) { return parse_binary(self, CRYSTAL_PREC_BIT_OR, parse_logical_and); }
static CrNode *parse_logical_and(CrParser *self) { return parse_binary(self, CRYSTAL_PREC_BIT_AND, parse_shift); }
static CrNode *parse_shift(CrParser *self) { return parse_binary(self, CRYSTAL_PREC_SHIFT, parse_add_or_sub); }
static CrNode *parse_mul_or_div(CrParser *self) { return parse_binary(self, CRYSTAL_PREC_MULTIPLY, parse_pow); }
static CrNode *parse_pow(CrParser *self) { return parse_binary(self, CRYSTAL_PREC_POWER, parse_prefix); }
static CrNode *parse_add_or_sub(CrParser *self) { return parse_binary(self, CRYSTAL_PREC_ADD, parse_mul_or_div); }
static CrystalParseToken parse_prefix_token(const void *data) {
    if (failed(((const CrParser *)data)))
        return (CrystalParseToken){0};
    CrToken token = ((const CrParser *)data)->lex.token;
    const CrLocation loc = cr_location(token);
    return (CrystalParseToken){token.type, {loc.line, loc.column}};
}
static void parse_prefix_advance(void *data) {
    if (failed(((CrParser *)data)))
        return;
    CrParser *parser = ((CrParser *)data);
    cr_next_skip(&parser->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(((CrParser *)data)))
        return;
    check_void_expression_keyword(parser);
    if (failed(((CrParser *)data)))
        return;
}
static void *parse_prefix_atomic(void *data) {
    if (failed(((CrParser *)data)))
        return NULL;
    return parse_atomic_with_method(((CrParser *)data));
}
static void *parse_prefix_wrap(void *data, CrystalParseToken token, CrystalNodeKind kind, void *operand) {
    if (failed(((CrParser *)data)))
        return NULL;
    CrParser *parser = ((CrParser *)data);
    CrLocation location = (CrLocation){token.location.line, token.location.column};
    CrNode *arg = ((CrNode *)operand);
    if (kind == CRYSTAL_NODE_Not)
        return at_end_node(at(unary(parser, CRYSTAL_NODE_Not, arg), location), arg);
    CrNode *call = at_end_node(
        at(call_node(parser, arg, sv_from_cstr(crystal_token_name(token.kind)), (CrNodes){0}, NULL, NULL, NULL, false),
           location),
        arg);
    call->name_location = location;
    return call;
}
static CrNode *parse_prefix(CrParser *self) {
    static const CrystalParsePrefixOps ops = {
        parse_prefix_token,
        parse_prefix_advance,
        parse_prefix_atomic,
        parse_prefix_wrap,
    };
    return ((CrNode *)crystal_parse_prefix(&ops, self));
}
const CrTokens kAtomicWithMethodCheck = (CrTokens){(CrystalTokenKind[]){CRYSTAL_TOK_IDENT,
                                                                        CRYSTAL_TOK_CONST,
                                                                        CRYSTAL_TOK_OP_PLUS,
                                                                        CRYSTAL_TOK_OP_MINUS,
                                                                        CRYSTAL_TOK_OP_STAR,
                                                                        CRYSTAL_TOK_OP_SLASH,
                                                                        CRYSTAL_TOK_OP_SLASH_SLASH,
                                                                        CRYSTAL_TOK_OP_PERCENT,
                                                                        CRYSTAL_TOK_OP_BAR,
                                                                        CRYSTAL_TOK_OP_AMP,
                                                                        CRYSTAL_TOK_OP_CARET,
                                                                        CRYSTAL_TOK_OP_TILDE,
                                                                        CRYSTAL_TOK_OP_BANG,
                                                                        CRYSTAL_TOK_OP_STAR_STAR,
                                                                        CRYSTAL_TOK_OP_LT_LT,
                                                                        CRYSTAL_TOK_OP_LT,
                                                                        CRYSTAL_TOK_OP_LT_EQ,
                                                                        CRYSTAL_TOK_OP_EQ_EQ,
                                                                        CRYSTAL_TOK_OP_BANG_EQ,
                                                                        CRYSTAL_TOK_OP_EQ_TILDE,
                                                                        CRYSTAL_TOK_OP_BANG_TILDE,
                                                                        CRYSTAL_TOK_OP_GT_GT,
                                                                        CRYSTAL_TOK_OP_GT,
                                                                        CRYSTAL_TOK_OP_GT_EQ,
                                                                        CRYSTAL_TOK_OP_LT_EQ_GT,
                                                                        CRYSTAL_TOK_OP_EQ_EQ_EQ,
                                                                        CRYSTAL_TOK_OP_LSQUARE_RSQUARE,
                                                                        CRYSTAL_TOK_OP_LSQUARE_RSQUARE_EQ,
                                                                        CRYSTAL_TOK_OP_LSQUARE_RSQUARE_QUESTION,
                                                                        CRYSTAL_TOK_OP_LSQUARE,
                                                                        CRYSTAL_TOK_OP_AMP_PLUS,
                                                                        CRYSTAL_TOK_OP_AMP_MINUS,
                                                                        CRYSTAL_TOK_OP_AMP_STAR,
                                                                        CRYSTAL_TOK_OP_AMP_STAR_STAR},
                                                   34};
static CrNode *parse_atomic_with_method(CrParser *self) {
    const CrLocation location = cr_location(self->lex.token);
    CrNode *atomic = parse_atomic(self);
    if (failed(self))
        return NULL;
    return parse_atomic_method_suffix(self, atomic, location);
}
static CrNode *parse_atomic_method_suffix(CrParser *self, CrNode *atomic, CrLocation location) {
    while (true) {
        switch (crystal_receiver_suffix(self->lex.token.type, atomic->kind, false)) {
        case CRYSTAL_RECEIVER_SPACE:
            cr_next(&self->lex);
            if (failed(self))
                return NULL;
            break;
        case CRYSTAL_RECEIVER_NEWLINE: {
            // Allow '.' after newline for chaining calls.
            const bool ok = probe_token(self, true, CRYSTAL_TOK_OP_PERIOD, true);
            if (failed(self))
                return NULL;
            if (!ok)
                return atomic;
            break;
        }
        case CRYSTAL_RECEIVER_DOT: {
            check_void_value(self, atomic, location);
            if (failed(self))
                return NULL;
            self->lex.wants_regex = false;
            self->lex.wants_def_or_macro_name = true;

            cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
            if (failed(self))
                return NULL;

            self->lex.wants_def_or_macro_name = false;

            if (self->lex.token.type == CRYSTAL_TOK_INSTANCE_VAR) {
                atomic = at(parse_read_instance_var(self, atomic), location);
                if (failed(self))
                    return NULL;
                break;
            }

            check_any(self, kAtomicWithMethodCheck);
            if (failed(self))
                return NULL;

            {
                CrNode *special = parse_special_receiver_method(self, atomic, special_receiver_method(self, true));
                if (failed(self))
                    return NULL;
                if (special) {
                    atomic = at(special, location);
                } else if (self->lex.token.type == CRYSTAL_TOK_OP_BANG) {
                    atomic = at(parse_negation_suffix(self, atomic), location);
                    if (failed(self))
                        return NULL;
                    atomic = parse_atomic_method_suffix_special(self, atomic, location);
                    if (failed(self))
                        return NULL;
                } else if (self->lex.token.type == CRYSTAL_TOK_OP_LSQUARE) {
                    return parse_atomic_method_suffix(self, atomic, location);
                } else {
                    StrView name =
                        ((self->lex.token.type == CRYSTAL_TOK_IDENT || self->lex.token.type == CRYSTAL_TOK_CONST)
                             ? value_s(self)
                             : sv_from_cstr(crystal_token_name(self->lex.token.type)));
                    const CrLocation name_location = cr_location(self->lex.token);
                    CrLocation end_location = cr_token_end(&self->lex);

                    self->lex.wants_regex = false;
                    cr_next(&self->lex);
                    if (failed(self))
                        return NULL;

                    bool space_consumed = false;
                    if (self->lex.token.type == CRYSTAL_TOK_SPACE) {
                        self->lex.wants_regex = true;
                        cr_next(&self->lex);
                        if (failed(self))
                            return NULL;
                        space_consumed = true;
                    }

                    const CrystalMethodAssignment assignment = crystal_method_assignment(self->lex.token.type);
                    if (assignment == CRYSTAL_METHOD_SETTER) {
                        CrNode *call = call_node(self, atomic, name, (CrNodes){0}, NULL, NULL, NULL, false);
                        if (!can_be_assigned(self, call)) {
                            unexpected_token(self, SV_LIT(""), NULL);
                            return NULL;
                        }
                        CrNode *arg = parse_setter_argument(self, &end_location);
                        if (failed(self))
                            return NULL;
                        at_end(at(call, location), end_location);
                        call->name = cr_concat(self->lex.arena, name, SV_LIT("="));
                        call->args = nodes(self->lex.arena, (CrNode *[]){arg}, 1);
                        call->name_location = name_location;
                        atomic = call;
                        break;
                    } else if (assignment == CRYSTAL_METHOD_COMPOUND_ASSIGN) {
                        CrNode *call = call_node(self, atomic, name, (CrNodes){0}, NULL, NULL, NULL, false);
                        if (!can_be_assigned(self, call)) {
                            unexpected_token(self, SV_LIT(""), NULL);
                            return NULL;
                        }
                        const CrLocation op_name_location = cr_location(self->lex.token);
                        StrView method = sv_from_cstr(crystal_token_name(self->lex.token.type));
                        method = sv_sub(method, 0, method.len - 1);
                        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
                        if (failed(self))
                            return NULL;
                        CrNode *value = parse_op_assign(self, true, true);
                        if (failed(self))
                            return NULL;
                        at(call, location);
                        call->name_location = name_location;
                        CrNode *op = make(self, CRYSTAL_NODE_OpAssign);
                        op->target = call;
                        op->value = method;
                        op->value_node = value;
                        at(op, location);
                        op->name_location = op_name_location;
                        atomic = op;
                        break;
                    }

                    bool saved_stop = self->stop_on_do;
                    self->stop_on_do = false;
                    CrCallArgs *call_args =
                        space_consumed
                            ? parse_call_args_space_consumed(self, true, false, false, CRYSTAL_TOK_OP_RPAREN, false)
                            : parse_call_args(self, false, false, false);
                    if (failed(self))
                        return NULL;
                    self->stop_on_do = saved_stop;
                    CrNodes args = (CrNodes){0};
                    CrNode *block = NULL;
                    CrNode *block_arg = NULL;
                    CrNodes named_args = (CrNodes){0};
                    bool has_named = false;
                    bool has_parentheses = false;
                    if (call_args) {
                        args = call_args->args;
                        block = call_args->block;
                        block_arg = call_args->block_arg;
                        named_args = call_args->named_args;
                        has_named = call_args->has_named_args;
                        has_parentheses = call_args->has_parentheses;
                    }
                    block = parse_block(self, block, self->stop_on_do);
                    if (failed(self))
                        return NULL;
                    CrNode *call =
                        call_node(self, atomic, name, args, block, block_arg, has_named ? &named_args : NULL, false);
                    call->has_parentheses = has_parentheses;
                    call->name_location = name_location;
                    if (block && (cr_end_loc(block).line > 0)) {
                        call->end_location = cr_end_loc(block);
                    } else if (call_args && (call_args->end_location.line > 0)) {
                        call->end_location = call_args->end_location;
                    } else {
                        call->end_location = end_location;
                    }
                    at(call, location);
                    atomic = call;
                }
            }
            break;
        }
        case CRYSTAL_RECEIVER_EMPTY_INDEX:
            atomic = parse_index_suffix(self, atomic, location, true);
            if (failed(self))
                return NULL;
            break;
        case CRYSTAL_RECEIVER_INDEX:
            atomic = parse_index_suffix(self, atomic, location, false);
            if (failed(self))
                return NULL;
            break;
        default:
            return atomic;
        }
    }
}
typedef struct {
    CrParser *parser;
    CrCallArgs *args;
    CrLocation end;
} CrParseIndexSuffixContext;
static void parse_index_suffix_empty(void *data) {
    if (failed(((CrParseIndexSuffixContext *)data)->parser))
        return;
    CrParseIndexSuffixContext *c = ((CrParseIndexSuffixContext *)data);
    CrParser *p = c->parser;
    c->end = cr_token_end(&p->lex);
    p->lex.wants_regex = false;
    cr_next_skip(&p->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(((CrParseIndexSuffixContext *)data)->parser))
        return;
}
static void parse_index_suffix_arguments(void *data) {
    if (failed(((CrParseIndexSuffixContext *)data)->parser))
        return;
    CrParseIndexSuffixContext *c = ((CrParseIndexSuffixContext *)data);
    CrParser *p = c->parser;
    cr_next_skip(&p->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(((CrParseIndexSuffixContext *)data)->parser))
        return;
    bool saved_stop = p->stop_on_do;
    p->stop_on_do = false;
    c->args = parse_call_args_space_consumed(p, false, true, true, CRYSTAL_TOK_OP_RSQUARE, true);
    if (failed(((CrParseIndexSuffixContext *)data)->parser))
        return;
    p->stop_on_do = saved_stop;
}
static CrystalTokenKind parse_index_suffix_close(void *data) {
    if (failed(((CrParseIndexSuffixContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    CrParseIndexSuffixContext *c = ((CrParseIndexSuffixContext *)data);
    CrParser *p = c->parser;
    cr_skip(&p->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(((CrParseIndexSuffixContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    check(p, CRYSTAL_TOK_OP_RSQUARE);
    if (failed(((CrParseIndexSuffixContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    c->end = cr_token_end(&p->lex);
    p->lex.wants_regex = false;
    cr_next(&p->lex);
    if (failed(((CrParseIndexSuffixContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    return p->lex.token.type;
}
static void parse_index_suffix_finish(void *data, bool question) {
    if (failed(((CrParseIndexSuffixContext *)data)->parser))
        return;
    CrParseIndexSuffixContext *c = ((CrParseIndexSuffixContext *)data);
    CrParser *p = c->parser;
    if (question) {
        c->end = cr_token_end(&p->lex);
        cr_next_skip(&p->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(((CrParseIndexSuffixContext *)data)->parser))
            return;
    } else {
        cr_skip(&p->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(((CrParseIndexSuffixContext *)data)->parser))
            return;
    }
}
static CrNode *parse_index_suffix(CrParser *self, CrNode *receiver, CrLocation location, bool empty) {
    check_void_value(self, receiver, location);
    if (failed(self))
        return NULL;
    const CrLocation name_location = cr_location(self->lex.token);
    CrParseIndexSuffixContext context = (CrParseIndexSuffixContext){.parser = self};
    static const CrystalIndexSuffixParseOps ops = {
        parse_index_suffix_empty,
        parse_index_suffix_arguments,
        parse_index_suffix_close,
        parse_index_suffix_finish,
    };
    const bool question = crystal_parse_index_suffix(&ops, &context, empty);
    if (failed(self))
        return NULL;
    const CrCallArgs args = context.args ? (*context.args) : (CrCallArgs){0};
    CrNode *call = at(call_node(self, receiver, (question ? SV_LIT("[]?") : SV_LIT("[]")), args.args, args.block,
                                args.block_arg, args.has_named_args ? &args.named_args : NULL, false),
                      location);
    call->name_location = name_location;
    call->end_location = context.end;
    call->name_size_ = 0;
    if (!empty)
        call->args_in_brackets = true;
    return call;
}
static CrNode *parse_atomic_method_suffix_special(CrParser *self, CrNode *call, CrLocation location) {
    if (crystal_receiver_suffix(self->lex.token.type, call->kind, true) != CRYSTAL_RECEIVER_STOP) {
        return parse_atomic_method_suffix(self, call, location);
    }
    return call;
}
typedef struct {
    CrParser *parser;
    CrLocation *end;
} CrParseSetterArgumentContext;
static CrystalTokenKind parse_setter_argument_advance(void *data, bool skip_space) {
    if (failed(((CrParseSetterArgumentContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    CrParser *p = ((CrParseSetterArgumentContext *)data)->parser;
    if (skip_space) {
        cr_next_skip(&p->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(((CrParseSetterArgumentContext *)data)->parser))
            return CRYSTAL_TOK_EOF_;
    } else {
        cr_next(&p->lex);
        if (failed(((CrParseSetterArgumentContext *)data)->parser))
            return CRYSTAL_TOK_EOF_;
    }
    return p->lex.token.type;
}
static uint32_t parse_setter_argument_next_char(void *data) {
    if (failed(((CrParseSetterArgumentContext *)data)->parser))
        return 0;
    return ((CrParseSetterArgumentContext *)data)->parser->lex.cursor.cur_;
}
static void parse_setter_argument_skip_newlines(void *data) {
    if (failed(((CrParseSetterArgumentContext *)data)->parser))
        return;
    cr_skip(&((CrParseSetterArgumentContext *)data)->parser->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(((CrParseSetterArgumentContext *)data)->parser))
        return;
}
static void *parse_setter_argument_argument(void *data, bool allow_splat) {
    if (failed(((CrParseSetterArgumentContext *)data)->parser))
        return NULL;
    CrParseSetterArgumentContext *c = ((CrParseSetterArgumentContext *)data);
    CrParser *p = c->parser;
    CrNode *argument = allow_splat ? parse_single_arg(p) : parse_op_assign_no_control(p, true, true);
    if (failed(((CrParseSetterArgumentContext *)data)->parser))
        return NULL;
    (*c->end) = cr_end_loc(argument);
    return argument;
}
static void parse_setter_argument_close(void *data) {
    if (failed(((CrParseSetterArgumentContext *)data)->parser))
        return;
    CrParseSetterArgumentContext *c = ((CrParseSetterArgumentContext *)data);
    CrParser *p = c->parser;
    check(p, CRYSTAL_TOK_OP_RPAREN);
    if (failed(((CrParseSetterArgumentContext *)data)->parser))
        return;
    (*c->end) = cr_token_end(&p->lex);
    cr_next(&p->lex);
    if (failed(((CrParseSetterArgumentContext *)data)->parser))
        return;
}
static CrNode *parse_setter_argument(CrParser *self, CrLocation *end) {
    CrParseSetterArgumentContext context = (CrParseSetterArgumentContext){.parser = self, .end = end};
    static const CrystalSetterArgParseOps ops = {
        parse_setter_argument_advance,  parse_setter_argument_next_char, parse_setter_argument_skip_newlines,
        parse_setter_argument_argument, parse_setter_argument_close,
    };
    return ((CrNode *)crystal_parse_setter_argument(&ops, &context));
}
static CrNode *parse_single_arg(CrParser *self) {
    if (self->lex.token.type == CRYSTAL_TOK_OP_STAR) {
        const CrLocation location = cr_location(self->lex.token);
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return NULL;
        CrNode *arg = parse_op_assign_no_control(self, true, true);
        if (failed(self))
            return NULL;
        return at_end_node(at(unary(self, CRYSTAL_NODE_Splat, arg), location), arg);
    }
    return parse_op_assign_no_control(self, true, true);
}
static CrNode *parse_is_a(CrParser *self, CrNode *atomic) {
    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(self))
        return NULL;
    CrNode *type = NULL;
    CrLocation end_location = (CrLocation){0};
    if (self->lex.token.type == CRYSTAL_TOK_OP_LPAREN) {
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(self))
            return NULL;
        type = parse_bare_proc_type(self);
        if (failed(self))
            return NULL;
        cr_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(self))
            return NULL;
        check(self, CRYSTAL_TOK_OP_RPAREN);
        if (failed(self))
            return NULL;
        end_location = cr_token_end(&self->lex);
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return NULL;
    } else {
        type = parse_union_type(self);
        if (failed(self))
            return NULL;
        end_location = cr_end_loc(type);
    }
    CrNode *n = make(self, CRYSTAL_NODE_IsA);
    n->obj = atomic;
    n->right = type;
    return at_end(n, end_location);
}
static CrNode *parse_as(CrParser *self, CrNode *atomic, CrystalNodeKind klass) {
    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(self))
        return NULL;
    CrNode *type = NULL;
    CrLocation end_location = (CrLocation){0};
    if (self->lex.token.type == CRYSTAL_TOK_OP_LPAREN) {
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(self))
            return NULL;
        type = parse_bare_proc_type(self);
        if (failed(self))
            return NULL;
        cr_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(self))
            return NULL;
        check(self, CRYSTAL_TOK_OP_RPAREN);
        if (failed(self))
            return NULL;
        end_location = cr_token_end(&self->lex);
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return NULL;
    } else {
        type = parse_union_type(self);
        if (failed(self))
            return NULL;
        end_location = cr_token_end(&self->lex);
    }
    CrNode *n = make(self, klass);
    n->obj = atomic;
    n->right = type;
    return at_end(n, end_location);
}
static CrNode *parse_responds_to(CrParser *self, CrNode *atomic) {
    cr_next(&self->lex);
    if (failed(self))
        return NULL;
    StrView name = SV_LIT("");
    CrLocation end_location = (CrLocation){0};
    if (self->lex.token.type == CRYSTAL_TOK_OP_LPAREN) {
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(self))
            return NULL;
        name = parse_responds_to_name(self);
        if (failed(self))
            return NULL;
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(self))
            return NULL;
        check(self, CRYSTAL_TOK_OP_RPAREN);
        if (failed(self))
            return NULL;
        end_location = cr_token_end(&self->lex);
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return NULL;
    } else if (self->lex.token.type == CRYSTAL_TOK_SPACE) {
        cr_next(&self->lex);
        if (failed(self))
            return NULL;
        name = parse_responds_to_name(self);
        if (failed(self))
            return NULL;
        end_location = cr_token_end(&self->lex);
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return NULL;
    } else {
        unexpected_token(self, SV_LIT("expected space or '('"), NULL);
        return NULL;
    }
    CrNode *n = make(self, CRYSTAL_NODE_RespondsTo);
    n->obj = atomic;
    n->name = name;
    return at_end(n, end_location);
}
static StrView parse_responds_to_name(CrParser *self) {
    if (self->lex.token.type != CRYSTAL_TOK_SYMBOL) {
        unexpected_token(self, SV_LIT("expected symbol"), NULL);
        return (StrView){0};
    }
    return value_s(self);
}
static CrNode *parse_nil_q(CrParser *self, CrNode *atomic) {
    CrLocation end_location = cr_token_end(&self->lex);
    cr_next(&self->lex);
    if (failed(self))
        return NULL;
    if (self->lex.token.type == CRYSTAL_TOK_OP_LPAREN) {
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(self))
            return NULL;
        check(self, CRYSTAL_TOK_OP_RPAREN);
        if (failed(self))
            return NULL;
        end_location = cr_token_end(&self->lex);
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return NULL;
    }
    CrNode *n = make(self, CRYSTAL_NODE_IsA);
    n->obj = atomic;
    n->right = path_global(self, SV_LIT("Nil"));
    n->nil_check = true;
    return at_end(n, end_location);
}
static CrNode *parse_negation_suffix(CrParser *self, CrNode *atomic) {
    CrLocation end_location = cr_token_end(&self->lex);
    cr_next(&self->lex);
    if (failed(self))
        return NULL;
    if (self->lex.token.type == CRYSTAL_TOK_OP_LPAREN) {
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(self))
            return NULL;
        check(self, CRYSTAL_TOK_OP_RPAREN);
        if (failed(self))
            return NULL;
        end_location = cr_token_end(&self->lex);
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return NULL;
    }
    return at_end(unary(self, CRYSTAL_NODE_Not, atomic), end_location);
}
static CrNode *parse_read_instance_var(CrParser *self, CrNode *atomic) {
    const StrView ivar_name = value_s(self);
    const CrLocation end_location = cr_token_end(&self->lex);
    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(self))
        return NULL;
    CrNode *n = make(self, CRYSTAL_NODE_ReadInstanceVar);
    n->obj = atomic;
    n->name = ivar_name;
    n->end_location = end_location;
    return n;
}
static CrNode *parse_atomic(CrParser *self) {
    if (failed(self))
        return NULL;
    const CrLocation location = cr_location(self->lex.token);
    CrNode *atomic = parse_atomic_without_location(self);
    if (failed(self))
        return NULL;
    if (!(cr_loc(atomic).line > 0))
        atomic->location = location;
    return atomic;
}
static CrNode *parse_atomic_without_location(CrParser *self) {
    switch (self->lex.token.type) {
    case CRYSTAL_TOK_OP_LPAREN:
        return parse_parenthesized_expression(self);
    case CRYSTAL_TOK_OP_LSQUARE_RSQUARE:
        return parse_empty_array_literal(self);
    case CRYSTAL_TOK_OP_LSQUARE:
        return parse_array_literal(self);
    case CRYSTAL_TOK_OP_LCURLY:
        return parse_hash_or_tuple_literal(self, true);
    case CRYSTAL_TOK_OP_LCURLY_LCURLY:
        return parse_percent_macro_expression(self);
    case CRYSTAL_TOK_OP_LCURLY_PERCENT:
        return parse_percent_macro_control(self);
    case CRYSTAL_TOK_OP_COLON_COLON:
        return parse_generic_or_global_call(self);
    case CRYSTAL_TOK_OP_MINUS_GT:
        return parse_fun_literal(self);
    case CRYSTAL_TOK_OP_AT_LSQUARE:
        return parse_annotation(self);
    case CRYSTAL_TOK_NUMBER: {
        self->lex.wants_regex = false;
        CrNode *n = make(self, CRYSTAL_NODE_NumberLiteral);
        n->value = value_s(self);
        n->number_kind = self->lex.token.number_kind;
        return node_and_next_token(self, n);
    }
    case CRYSTAL_TOK_CHAR: {
        CrNode *n = make(self, CRYSTAL_NODE_CharLiteral);
        n->ch = self->lex.token.ch;
        return node_and_next_token(self, n);
    }
    case CRYSTAL_TOK_STRING:
    case CRYSTAL_TOK_DELIMITER_START:
        return parse_delimiter(self, true);
    case CRYSTAL_TOK_STRING_ARRAY_START:
        return parse_string_or_symbol_array(self, CRYSTAL_NODE_StringLiteral, "String");
    case CRYSTAL_TOK_SYMBOL_ARRAY_START:
        return parse_string_or_symbol_array(self, CRYSTAL_NODE_SymbolLiteral, "Symbol");
    case CRYSTAL_TOK_SYMBOL: {
        CrNode *n = make(self, CRYSTAL_NODE_SymbolLiteral);
        n->value = value_s(self);
        return node_and_next_token(self, n);
    }
    case CRYSTAL_TOK_GLOBAL:
        fail_here(self, SV_LIT("$global_variables are not supported, use @@class_variables instead"));
        return NULL;
    case CRYSTAL_TOK_OP_DOLLAR_TILDE:
    case CRYSTAL_TOK_OP_DOLLAR_QUESTION: {
        const CrLocation location = cr_location(self->lex.token);
        CrNode *var = at(var_node(self, cr_spelling(self->lex.arena, self->lex.token)), location);
        bool eq = false;
        eq = probe_token(self, false, CRYSTAL_TOK_OP_EQ, false);
        if (failed(self))
            return NULL;
        if (eq) {
            push_var(self, var);
            if (failed(self))
                return NULL;
            return node_and_next_token(self, var);
        }
        CrNode *g = make(self, CRYSTAL_NODE_Global);
        g->name = var->name;
        return node_and_next_token(self, at(g, location));
    }
    case CRYSTAL_TOK_GLOBAL_MATCH_DATA_INDEX: {
        bool eq = false;
        eq = probe_token(self, false, CRYSTAL_TOK_OP_EQ, false);
        if (failed(self))
            return NULL;
        if (eq) {
            fail_here(self, SV_LIT("global match data cannot be assigned to"));
            return NULL;
        }
        const StrView value = value_s(self);
        const CrystalMatchIndex index = crystal_parse_match_index(sv_make(value.ptr, value.len));
        if (!index.valid) {
            fail_here(self, cr_concat(self->lex.arena,
                                      cr_concat(self->lex.arena, SV_LIT("Index $"),
                                                cr_keep(self->lex.arena, sv_make(index.digits.ptr, index.digits.len))),
                                      SV_LIT(" doesn't fit in an Int32")));
            return NULL;
        }
        const CrLocation location = cr_location(self->lex.token);
        CrNode *g = make(self, CRYSTAL_NODE_Global);
        g->name = SV_LIT("$~");
        at(g, location);
        return node_and_next_token(self,
                                   call_node(self, g, (index.question ? SV_LIT("[]?") : SV_LIT("[]")),
                                             nodes(self->lex.arena, (CrNode *[]){number_literal(self, index.value)}, 1),
                                             NULL, NULL, NULL, false));
    }
    case CRYSTAL_TOK_MAGIC_LINE:
        return node_and_next_token(self, number_literal(self, cr_location(self->lex.token).line));
    case CRYSTAL_TOK_MAGIC_END_LINE:
        fail_token(self, SV_LIT("__END_LINE__ can only be used in default parameter value"), self->lex.token, 0);
        return NULL;
    case CRYSTAL_TOK_MAGIC_FILE:
        return node_and_next_token(self, string_literal(self, ((!self->filename.len) ? SV_LIT("?") : self->filename)));
    case CRYSTAL_TOK_MAGIC_DIR: {
        const StrView dir = crystal_magic_directory(sv_make(self->filename.ptr, self->filename.len));
        return node_and_next_token(self, string_literal(self, cr_keep(self->lex.arena, sv_make(dir.ptr, dir.len))));
    }
    case CRYSTAL_TOK_IDENT:
        if (self->lex.token.vkind == CR_KEYWORD) {
            switch (self->lex.token.kw) {
            case CRYSTAL_KW_BEGIN: {
                if (next_comes_colon_space(self))
                    return colon_declaration(self);
                return parse_begin(self);
            }
            case CRYSTAL_KW_NIL: {
                if (next_comes_colon_space(self))
                    return colon_declaration(self);
                return node_and_next_token(self, make(self, CRYSTAL_NODE_NilLiteral));
            }
            case CRYSTAL_KW_TRUE: {
                if (next_comes_colon_space(self))
                    return colon_declaration(self);
                CrNode *n = make(self, CRYSTAL_NODE_BoolLiteral);
                n->bool_value = true;
                return node_and_next_token(self, n);
            }
            case CRYSTAL_KW_FALSE: {
                if (next_comes_colon_space(self))
                    return colon_declaration(self);
                CrNode *n = make(self, CRYSTAL_NODE_BoolLiteral);
                n->bool_value = false;
                return node_and_next_token(self, n);
            }
            case CRYSTAL_KW_YIELD: {
                if (next_comes_colon_space(self))
                    return colon_declaration(self);
                return parse_yield(self, NULL, (CrLocation){0});
            }
            case CRYSTAL_KW_WITH: {
                if (next_comes_colon_space(self))
                    return colon_declaration(self);
                return parse_yield_with_scope(self);
            }
            case CRYSTAL_KW_ABSTRACT: {
                if (next_comes_colon_space(self))
                    return colon_declaration(self);
                {
                    require_outer(self, SV_LIT("can't use abstract"));
                    if (failed(self))
                        return NULL;
                    const CrToken doc_token = self->lex.token;
                    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
                    if (failed(self))
                        return NULL;
                    if (value_is(self, CRYSTAL_KW_DEF))
                        return parse_def(self, true, &doc_token);
                    if (value_is(self, CRYSTAL_KW_CLASS))
                        return parse_class_def(self, true, false, &doc_token);
                    if (value_is(self, CRYSTAL_KW_STRUCT))
                        return parse_class_def(self, true, true, &doc_token);
                    unexpected_token(self, SV_LIT(""), NULL);
                    return NULL;
                }
            }
            case CRYSTAL_KW_DEF: {
                if (next_comes_colon_space(self))
                    return colon_declaration(self);
                {
                    require_outer(self, SV_LIT("can't define def"));
                    if (failed(self))
                        return NULL;
                    return parse_def(self, false, NULL);
                }
            }
            case CRYSTAL_KW_MACRO: {
                if (next_comes_colon_space(self))
                    return colon_declaration(self);
                {
                    require_outer(self, SV_LIT("can't define macro"));
                    if (failed(self))
                        return NULL;
                    return parse_macro(self);
                }
            }
            case CRYSTAL_KW_REQUIRE: {
                if (next_comes_colon_space(self))
                    return colon_declaration(self);
                {
                    require_outer(self, SV_LIT("can't require"));
                    if (failed(self))
                        return NULL;
                    return parse_require(self);
                }
            }
            case CRYSTAL_KW_CASE: {
                if (next_comes_colon_space(self))
                    return colon_declaration(self);
                return parse_case(self);
            }
            case CRYSTAL_KW_SELECT: {
                if (next_comes_colon_space(self))
                    return colon_declaration(self);
                return parse_select(self);
            }
            case CRYSTAL_KW_IF: {
                if (next_comes_colon_space(self))
                    return colon_declaration(self);
                return parse_if(self, true);
            }
            case CRYSTAL_KW_UNLESS: {
                if (next_comes_colon_space(self))
                    return colon_declaration(self);
                return parse_unless(self);
            }
            case CRYSTAL_KW_INCLUDE: {
                if (next_comes_colon_space(self))
                    return colon_declaration(self);
                {
                    require_outer(self, SV_LIT("can't include"));
                    if (failed(self))
                        return NULL;
                    return parse_include_or_extend(self, CRYSTAL_NODE_Include);
                }
            }
            case CRYSTAL_KW_EXTEND: {
                if (next_comes_colon_space(self))
                    return colon_declaration(self);
                {
                    require_outer(self, SV_LIT("can't extend"));
                    if (failed(self))
                        return NULL;
                    return parse_include_or_extend(self, CRYSTAL_NODE_Extend);
                }
            }
            case CRYSTAL_KW_CLASS: {
                if (next_comes_colon_space(self))
                    return colon_declaration(self);
                {
                    require_outer(self, SV_LIT("can't define class"));
                    if (failed(self))
                        return NULL;
                    return parse_class_def(self, false, false, NULL);
                }
            }
            case CRYSTAL_KW_STRUCT: {
                if (next_comes_colon_space(self))
                    return colon_declaration(self);
                {
                    require_outer(self, SV_LIT("can't define struct"));
                    if (failed(self))
                        return NULL;
                    return parse_class_def(self, false, true, NULL);
                }
            }
            case CRYSTAL_KW_MODULE: {
                if (next_comes_colon_space(self))
                    return colon_declaration(self);
                {
                    require_outer(self, SV_LIT("can't define module"));
                    if (failed(self))
                        return NULL;
                    return parse_module_def(self);
                }
            }
            case CRYSTAL_KW_ENUM: {
                if (next_comes_colon_space(self))
                    return colon_declaration(self);
                {
                    require_outer(self, SV_LIT("can't define enum"));
                    if (failed(self))
                        return NULL;
                    return parse_enum_def(self);
                }
            }
            case CRYSTAL_KW_WHILE: {
                if (next_comes_colon_space(self))
                    return colon_declaration(self);
                return parse_while_or_until(self, CRYSTAL_NODE_While);
            }
            case CRYSTAL_KW_UNTIL: {
                if (next_comes_colon_space(self))
                    return colon_declaration(self);
                return parse_while_or_until(self, CRYSTAL_NODE_Until);
            }
            case CRYSTAL_KW_RETURN: {
                if (next_comes_colon_space(self))
                    return colon_declaration(self);
                return parse_control_expression(self, CRYSTAL_NODE_Return);
            }
            case CRYSTAL_KW_NEXT: {
                if (next_comes_colon_space(self))
                    return colon_declaration(self);
                return parse_control_expression(self, CRYSTAL_NODE_Next);
            }
            case CRYSTAL_KW_BREAK: {
                if (next_comes_colon_space(self))
                    return colon_declaration(self);
                return parse_control_expression(self, CRYSTAL_NODE_Break);
            }
            case CRYSTAL_KW_LIB: {
                if (next_comes_colon_space(self))
                    return colon_declaration(self);
                {
                    require_outer(self, SV_LIT("can't define lib"));
                    if (failed(self))
                        return NULL;
                    return parse_lib(self);
                }
            }
            case CRYSTAL_KW_FUN: {
                if (next_comes_colon_space(self))
                    return colon_declaration(self);
                {
                    require_outer(self, SV_LIT("can't define fun"));
                    if (failed(self))
                        return NULL;
                    return parse_fun_def(self, true, true);
                }
            }
            case CRYSTAL_KW_ALIAS: {
                if (next_comes_colon_space(self))
                    return colon_declaration(self);
                {
                    require_outer(self, SV_LIT("can't define alias"));
                    if (failed(self))
                        return NULL;
                    return parse_alias(self);
                }
            }
            case CRYSTAL_KW_POINTEROF: {
                if (next_comes_colon_space(self))
                    return colon_declaration(self);
                return parse_pointerof(self);
            }
            case CRYSTAL_KW_SIZEOF: {
                if (next_comes_colon_space(self))
                    return colon_declaration(self);
                return parse_sizeof(self, CRYSTAL_NODE_SizeOf);
            }
            case CRYSTAL_KW_INSTANCE_SIZEOF: {
                if (next_comes_colon_space(self))
                    return colon_declaration(self);
                return parse_sizeof(self, CRYSTAL_NODE_InstanceSizeOf);
            }
            case CRYSTAL_KW_ALIGNOF: {
                if (next_comes_colon_space(self))
                    return colon_declaration(self);
                return parse_sizeof(self, CRYSTAL_NODE_AlignOf);
            }
            case CRYSTAL_KW_INSTANCE_ALIGNOF: {
                if (next_comes_colon_space(self))
                    return colon_declaration(self);
                return parse_sizeof(self, CRYSTAL_NODE_InstanceAlignOf);
            }
            case CRYSTAL_KW_OFFSETOF: {
                if (next_comes_colon_space(self))
                    return colon_declaration(self);
                return parse_offsetof(self);
            }
            case CRYSTAL_KW_TYPEOF: {
                if (next_comes_colon_space(self))
                    return colon_declaration(self);
                return parse_typeof(self);
            }
            case CRYSTAL_KW_PRIVATE: {
                if (next_comes_colon_space(self))
                    return colon_declaration(self);
                return parse_visibility_modifier(self, CR_PRIVATE);
            }
            case CRYSTAL_KW_PROTECTED: {
                if (next_comes_colon_space(self))
                    return colon_declaration(self);
                return parse_visibility_modifier(self, CR_PROTECTED);
            }
            case CRYSTAL_KW_ASM: {
                if (next_comes_colon_space(self))
                    return colon_declaration(self);
                return parse_asm(self);
            }
            case CRYSTAL_KW_ANNOTATION: {
                if (next_comes_colon_space(self))
                    return colon_declaration(self);
                {
                    require_outer(self, SV_LIT("can't define annotation"));
                    if (failed(self))
                        return NULL;
                    return parse_annotation_def(self);
                }
            }
            default:
                return set_visibility(self, parse_var_or_call(self, false, false, (CrLocation){0}));
            }
        }
        return set_visibility(self, parse_var_or_call(self, false, false, (CrLocation){0}));
    case CRYSTAL_TOK_CONST:
        return parse_generic_or_custom_literal(self);
    case CRYSTAL_TOK_INSTANCE_VAR:
        if (self->in_macro_expression && value_is_str(self, "@type"))
            self->is_macro_def = true;
        return new_node_check_type_declaration(self, CRYSTAL_NODE_InstanceVar);
    case CRYSTAL_TOK_CLASS_VAR:
        return new_node_check_type_declaration(self, CRYSTAL_NODE_ClassVar);
    case CRYSTAL_TOK_UNDERSCORE:
        return node_and_next_token(self, make(self, CRYSTAL_NODE_Underscore));
    default:
        unexpected_token_in_atomic(self);
        return NULL;
    }
}
typedef struct {
    CrParser *parser;
    CrNode *type;
    CrNode *value;
} CrParseTypeDeclarationContext;
static void parse_type_declaration_advance(void *data) {
    if (failed(((CrParseTypeDeclarationContext *)data)->parser))
        return;
    cr_next_skip(&((CrParseTypeDeclarationContext *)data)->parser->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(((CrParseTypeDeclarationContext *)data)->parser))
        return;
}
static CrystalTokenKind parse_type_declaration_type(void *data) {
    if (failed(((CrParseTypeDeclarationContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    CrParseTypeDeclarationContext *c = ((CrParseTypeDeclarationContext *)data);
    CrParser *p = c->parser;
    c->type = parse_bare_proc_type(p);
    if (failed(((CrParseTypeDeclarationContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    cr_skip(&p->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(((CrParseTypeDeclarationContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    return p->lex.token.type;
}
static void parse_type_declaration_initializer(void *data) {
    if (failed(((CrParseTypeDeclarationContext *)data)->parser))
        return;
    CrParseTypeDeclarationContext *c = ((CrParseTypeDeclarationContext *)data);
    c->value = parse_op_assign_no_control(c->parser, true, true);
    if (failed(((CrParseTypeDeclarationContext *)data)->parser))
        return;
}
static CrNode *parse_type_declaration(CrParser *self, CrNode *var) {
    CrParseTypeDeclarationContext context = (CrParseTypeDeclarationContext){.parser = self};
    static const CrystalVariableDeclarationParseOps ops = {
        parse_type_declaration_advance,
        parse_type_declaration_type,
        parse_type_declaration_initializer,
    };
    crystal_parse_variable_declaration(&ops, &context);
    if (failed(self))
        return NULL;
    CrNode *node = make(self, CRYSTAL_NODE_TypeDeclaration);
    node->var = var;
    node->declared_type = context.type;
    node->value_node = context.value;
    at_node(node, var);
    return at_end_node(node, context.value ? context.value : context.type);
}
static uint32_t next_comes_colon_space_callback(void *data) {
    if (failed(((CrParser *)data)))
        return 0;
    return cr_advance_raw(&((CrParser *)data)->lex);
}
static bool next_comes_colon_space(CrParser *self) {
    if (self->no_type_declaration != 0)
        return false;
    const int position = self->lex.cursor.pos_;
    const bool matches = crystal_lookahead_colon_space(self->lex.cursor.cur_, next_comes_colon_space_callback, self);
    cr_decode(&self->lex, position);
    if (failed(self))
        return false;
    return matches;
}
static CrNode *new_node_check_type_declaration(CrParser *self, CrystalNodeKind klass) {
    const StrView name = value_s(self);
    CrNode *var = make(self, klass);
    var->name = name;
    at(var, cr_location(self->lex.token));
    var->end_location = cr_token_end(&self->lex);
    self->lex.wants_regex = false;
    cr_next(&self->lex);
    if (failed(self))
        return NULL;
    const bool space_after_name = self->lex.token.type == CRYSTAL_TOK_SPACE;
    cr_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(self))
        return NULL;
    if (self->no_type_declaration == 0 && self->lex.token.type == CRYSTAL_TOK_OP_COLON) {
        if (!space_after_name) {
            warn(self, cr_location(self->lex.token),
                 SV_LIT("space required before colon in type declaration (run `crystal tool format` to fix this)"));
        }
        return parse_type_declaration(self, var);
    }
    return var;
}
static CrNode *parse_generic_or_custom_literal(CrParser *self) {
    CrNode *type = parse_generic(self, true);
    if (failed(self))
        return NULL;
    cr_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(self))
        return NULL;
    return parse_custom_literal(self, type);
}
typedef struct {
    CrParser *parser;
    CrNode *body;
} CrParseCustomLiteralContext;
static CrystalNodeKind parse_custom_literal_body(void *data) {
    if (failed(((CrParseCustomLiteralContext *)data)->parser))
        return 0;
    CrParseCustomLiteralContext *c = ((CrParseCustomLiteralContext *)data);
    c->body = parse_hash_or_tuple_literal(c->parser, false);
    if (failed(((CrParseCustomLiteralContext *)data)->parser))
        return 0;
    return c->body->kind;
}
static bool parse_custom_literal_of_after_space(void *data) {
    if (failed(((CrParseCustomLiteralContext *)data)->parser))
        return false;
    CrParser *p = ((CrParseCustomLiteralContext *)data)->parser;
    cr_skip(&p->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(((CrParseCustomLiteralContext *)data)->parser))
        return false;
    return tok_kw(p, CRYSTAL_KW_OF);
}
static void parse_custom_literal_error(void *data, bool has_of) {
    if (failed(((CrParseCustomLiteralContext *)data)->parser))
        return;
    CrParser *p = ((CrParseCustomLiteralContext *)data)->parser;
    if (has_of) {
        unexpected_token(p, SV_LIT(""), NULL);
        return;
    }
    fail_here(p, SV_LIT("BUG: tuple_or_hash should be tuple or hash"));
    return;
}
static CrNode *parse_custom_literal(CrParser *self, CrNode *type) {
    CrParseCustomLiteralContext context = (CrParseCustomLiteralContext){.parser = self};
    static const CrystalTypedLiteralParseOps ops = {
        parse_custom_literal_body,
        parse_custom_literal_of_after_space,
        parse_custom_literal_error,
    };
    const CrystalNodeKind kind = crystal_typed_literal(&ops, &context, self->lex.token.type);
    if (failed(self))
        return NULL;
    if (kind == CRYSTAL_NODE_Nop)
        return type;
    CrNode *literal = context.body;
    if (kind == CRYSTAL_NODE_ArrayLiteral) {
        literal = make(self, kind);
        literal->exps = context.body->exps;
        at_node(literal, context.body);
    }
    literal->name_node = type;
    return literal;
}
static CrNode *parse_annotation(CrParser *self) {
    bool has_doc = 0;
    const StrView doc = doc_or_empty(self, &has_doc);
    const CrLocation location = cr_location(self->lex.token);
    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(self))
        return NULL;
    CrNode *name = parse_path(self);
    if (failed(self))
        return NULL;
    cr_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(self))
        return NULL;

    CrNodes args = (CrNodes){0};
    CrNodes named_args = (CrNodes){0};
    bool has_named = false;

    if (self->lex.token.type == CRYSTAL_TOK_OP_LPAREN) {
        {
            arena_push(self->lex.arena, &self->unclosed_stack,
                       ((CrUnclosed){SV_LIT("annotation"), cr_location(self->lex.token)}));
            cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
            if (failed(self))
                return NULL;
            while (self->lex.token.type != CRYSTAL_TOK_OP_RPAREN) {
                if (self->lex.token.type == CRYSTAL_TOK_IDENT && self->lex.cursor.cur_ == ':') {
                    named_args = parse_named_args(self, cr_location(self->lex.token), NULL, true);
                    if (failed(self))
                        return NULL;
                    has_named = true;
                    check(self, CRYSTAL_TOK_OP_RPAREN);
                    if (failed(self))
                        return NULL;
                    break;
                } else {
                    arena_push(self->lex.arena, &args, (parse_call_arg(self, false)));
                    if (failed(self))
                        return NULL;
                }
                cr_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
                if (failed(self))
                    return NULL;
                if (self->lex.token.type == CRYSTAL_TOK_OP_COMMA) {
                    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
                    if (failed(self))
                        return NULL;
                }
            }
            cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
            if (failed(self))
                return NULL;
            --self->unclosed_stack.len;
        }
    }
    check(self, CRYSTAL_TOK_OP_RSQUARE);
    if (failed(self))
        return NULL;
    const CrLocation end_location = cr_token_end(&self->lex);
    self->lex.wants_regex = false;
    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(self))
        return NULL;

    CrNode *ann = make(self, CRYSTAL_NODE_Annotation);
    ann->name_node = name;
    ann->args = args;
    if (has_named) {
        ann->named_args = named_args;
        ann->has_named_args = true;
    }
    at_end(at(ann, location), end_location);
    cr_assign_doc(ann, has_doc, doc);
    return ann;
}
static CrNode *parse_begin(CrParser *self) {
    const CrLocation begin_location = cr_location(self->lex.token);
    self->lex.slash_is_regex = true;
    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_STATEMENT);
    if (failed(self))
        return NULL;
    CrNode *exps = parse_expressions(self);
    if (failed(self))
        return NULL;
    CrLocated pair_node = parse_exception_handler(self, exps, false, begin_location);
    if (failed(self))
        return NULL;
    CrNode *node = pair_node.first;
    CrLocation end_location = pair_node.second;
    if (!(node->kind == CRYSTAL_NODE_ExceptionHandler) &&
        (!(node->kind == CRYSTAL_NODE_Expressions) || node->keyword != CR_EXP_NONE)) {
        node = new_expressions(self, nodes(self->lex.arena, (CrNode *[]){node}, 1));
    }
    at_end(at(node, begin_location), end_location);
    if (node->kind == CRYSTAL_NODE_Expressions)
        node->keyword = CR_EXP_BEGIN;
    return node;
}
typedef struct {
    CrParser *parser;
    CrLocation begin;
    CrLocation rescue_location;
    CrLocation else_location;
    CrLocation ensure_location;
    CrLocation end_location;
    CrNodes rescues;
    CrNode *else_body;
    CrNode *ensure_body;
} CrParseExceptionHandlerContext;
static CrystalKeyword parse_exception_handler_keyword(void *data) {
    if (failed(((CrParseExceptionHandlerContext *)data)->parser))
        return 0;
    CrToken token = ((CrParseExceptionHandlerContext *)data)->parser->lex.token;
    return token.type == CRYSTAL_TOK_IDENT && token.vkind == CR_KEYWORD ? token.kw : CRYSTAL_KW_None;
}
static bool parse_exception_handler_rescue(void *data) {
    if (failed(((CrParseExceptionHandlerContext *)data)->parser))
        return false;
    CrParseExceptionHandlerContext *c = ((CrParseExceptionHandlerContext *)data);
    CrParser *p = c->parser;
    c->rescue_location = cr_location(p->lex.token);
    if (!(c->begin.line > 0))
        c->begin = c->rescue_location;
    CrNode *rescue = parse_rescue(p);
    if (failed(((CrParseExceptionHandlerContext *)data)->parser))
        return false;
    arena_push(p->lex.arena, &c->rescues, (rescue));
    return rescue->has_exps;
}
static void parse_exception_handler_clause(void *data, CrystalKeyword keyword) {
    if (failed(((CrParseExceptionHandlerContext *)data)->parser))
        return;
    CrParseExceptionHandlerContext *c = ((CrParseExceptionHandlerContext *)data);
    CrParser *p = c->parser;
    const bool is_else = keyword == CRYSTAL_KW_ELSE;
    CrLocation *location = is_else ? &c->else_location : &c->ensure_location;
    CrNode **body = is_else ? &c->else_body : &c->ensure_body;
    (*location) = cr_location(p->lex.token);
    if (!(c->begin.line > 0))
        c->begin = (*location);
    cr_next_skip(&p->lex, CRYSTAL_LEX_SKIP_STATEMENT);
    if (failed(((CrParseExceptionHandlerContext *)data)->parser))
        return;
    (*body) = parse_expressions(p);
    if (failed(((CrParseExceptionHandlerContext *)data)->parser))
        return;
    cr_skip(&p->lex, CRYSTAL_LEX_SKIP_STATEMENT);
    if (failed(((CrParseExceptionHandlerContext *)data)->parser))
        return;
}
static void parse_exception_handler_finish(void *data) {
    if (failed(((CrParseExceptionHandlerContext *)data)->parser))
        return;
    CrParseExceptionHandlerContext *c = ((CrParseExceptionHandlerContext *)data);
    CrParser *p = c->parser;
    c->end_location = cr_token_end(&p->lex);
    expect_keyword(p, CRYSTAL_KW_END);
    if (failed(((CrParseExceptionHandlerContext *)data)->parser))
        return;
    p->lex.slash_is_regex = false;
    cr_next_skip(&p->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(((CrParseExceptionHandlerContext *)data)->parser))
        return;
}
static void parse_exception_handler_error(void *data, const char *message, bool at_else) {
    if (failed(((CrParseExceptionHandlerContext *)data)->parser))
        return;
    CrParseExceptionHandlerContext *c = ((CrParseExceptionHandlerContext *)data);
    if (at_else) {
        fail_token(c->parser, sv_from_cstr(message), c->parser->lex.token, 4);
        return;
    }
    fail_at(c->parser, sv_from_cstr(message), c->rescue_location);
    return;
}
static CrLocated parse_exception_handler(CrParser *self, CrNode *exp, bool implicit, CrLocation begin_location) {
    CrParseExceptionHandlerContext context = (CrParseExceptionHandlerContext){
        .parser = self, .begin = (begin_location.line > 0) ? begin_location : cr_loc(exp)};
    static const CrystalExceptionParseOps ops = {
        parse_exception_handler_keyword, parse_exception_handler_rescue, parse_exception_handler_clause,
        parse_exception_handler_finish,  parse_exception_handler_error,
    };
    const bool has_rescues = crystal_parse_exception_clauses(&ops, &context);
    if (failed(self))
        return (CrLocated){0};
    if (!has_rescues && !context.ensure_body)
        return (CrLocated){exp, context.end_location};

    CrNode *handler = make(self, CRYSTAL_NODE_ExceptionHandler);
    handler->body = exp;
    if (has_rescues) {
        handler->exps = context.rescues;
        handler->has_exps = true;
    }
    handler->else_ = context.else_body;
    handler->ensure_ = context.ensure_body;
    at_end(at(handler, context.begin), context.end_location);
    if (implicit)
        handler->implicit = true;
    handler->else_location = context.else_location;
    handler->ensure_location = context.ensure_location;
    return (CrLocated){handler, context.end_location};
}
typedef struct {
    CrParser *parser;
    CrLocation *end;
    bool has_name;
    StrView name;
    CrNodes types;
} CrParseRescueContext;
static CrystalTokenKind parse_rescue_token(void *data) {
    if (failed(((CrParseRescueContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    return ((CrParseRescueContext *)data)->parser->lex.token.type;
}
static void parse_rescue_name(void *data) {
    if (failed(((CrParseRescueContext *)data)->parser))
        return;
    CrParseRescueContext *c = ((CrParseRescueContext *)data);
    CrParser *p = c->parser;
    c->name = value_s(p);
    c->has_name = true;
    push_var_name(p, c->name);
    (*c->end) = cr_token_end(&p->lex);
    cr_next_skip(&p->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(((CrParseRescueContext *)data)->parser))
        return;
}
static void parse_rescue_typed_name(void *data) {
    if (failed(((CrParseRescueContext *)data)->parser))
        return;
    CrParser *p = ((CrParseRescueContext *)data)->parser;
    cr_next_skip(&p->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(((CrParseRescueContext *)data)->parser))
        return;
    check_any(p, (CrTokens){(CrystalTokenKind[]){CRYSTAL_TOK_CONST, CRYSTAL_TOK_OP_COLON_COLON}, 2});
    if (failed(((CrParseRescueContext *)data)->parser))
        return;
}
static void parse_rescue_type(void *data) {
    if (failed(((CrParseRescueContext *)data)->parser))
        return;
    CrParseRescueContext *c = ((CrParseRescueContext *)data);
    arena_push(c->parser->lex.arena, &c->types, (parse_generic(c->parser, false)));
    if (failed(((CrParseRescueContext *)data)->parser))
        return;
    cr_skip(&c->parser->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(((CrParseRescueContext *)data)->parser))
        return;
}
static void parse_rescue_next_type(void *data) {
    if (failed(((CrParseRescueContext *)data)->parser))
        return;
    cr_next_skip(&((CrParseRescueContext *)data)->parser->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(((CrParseRescueContext *)data)->parser))
        return;
}
static void parse_rescue_finish_types(void *data) {
    if (failed(((CrParseRescueContext *)data)->parser))
        return;
    CrParseRescueContext *c = ((CrParseRescueContext *)data);
    cr_skip(&c->parser->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(((CrParseRescueContext *)data)->parser))
        return;
    (*c->end) = cr_end_loc(c->types.items[c->types.len - 1]);
}
static CrNode *parse_rescue(CrParser *self) {
    const CrLocation location = cr_location(self->lex.token);
    CrLocation end_location = cr_token_end(&self->lex);
    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(self))
        return NULL;

    CrParseRescueContext context = (CrParseRescueContext){.parser = self, .end = &end_location};
    static const CrystalRescueHeaderOps ops = {
        parse_rescue_token, parse_rescue_name,      parse_rescue_typed_name,
        parse_rescue_type,  parse_rescue_next_type, parse_rescue_finish_types,
    };
    crystal_parse_rescue_header(&ops, &context);
    if (failed(self))
        return NULL;

    check_any(self, (CrTokens){(CrystalTokenKind[]){CRYSTAL_TOK_OP_SEMICOLON, CRYSTAL_TOK_NEWLINE}, 2});
    if (failed(self))
        return NULL;
    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(self))
        return NULL;

    CrNode *body = NULL;
    if (!tok_kw(self, CRYSTAL_KW_END)) {
        body = parse_expressions(self);
        if (failed(self))
            return NULL;
        end_location = cr_end_loc(body);
        cr_skip(&self->lex, CRYSTAL_LEX_SKIP_STATEMENT);
        if (failed(self))
            return NULL;
    }

    CrNode *r = make(self, CRYSTAL_NODE_Rescue);
    r->body = body ? body : nop(self);
    if (!(!context.types.len)) {
        r->exps = context.types;
        r->has_exps = true;
    }
    if (context.has_name) {
        r->name = context.name;
        r->has_name = true;
    }
    return at_end(at(r, location), end_location);
}
static CrNode *parse_while_or_until(CrParser *self, CrystalNodeKind klass) {
    CrNode *cond = parse_control_condition(self);
    if (failed(self))
        return NULL;
    return parse_conditional_body(self, klass, cond, (CrLocation){0}, true);
}
static bool call_block_arg_follows(CrParser *self) {
    return crystal_call_block_arg_follows(self->lex.token.type, self->lex.cursor.cur_);
}
typedef struct {
    CrParser *parser;
    CrLocation location;
    CrLocation end;
    CrNode *block;
    CrNode *block_arg;
} CrParseCallBlockArgContext;
static CrystalTokenKind parse_call_block_arg_advance(void *data) {
    if (failed(((CrParseCallBlockArgContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    CrParser *p = ((CrParseCallBlockArgContext *)data)->parser;
    cr_next_skip(&p->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(((CrParseCallBlockArgContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    return p->lex.token.type;
}
static uint32_t parse_call_block_arg_next_char(void *data) {
    if (failed(((CrParseCallBlockArgContext *)data)->parser))
        return 0;
    return ((CrParseCallBlockArgContext *)data)->parser->lex.cursor.cur_;
}
static void parse_call_block_arg_shorthand(void *data, bool percent) {
    if (failed(((CrParseCallBlockArgContext *)data)->parser))
        return;
    CrParseCallBlockArgContext *c = ((CrParseCallBlockArgContext *)data);
    CrParser *p = c->parser;
    const StrView name = temp_arg_name(p);
    CrNode *obj = var_node(p, name);
    p->lex.wants_regex = false;
    if (percent) {
        cr_next_char(&p->lex);
        if (failed(((CrParseCallBlockArgContext *)data)->parser))
            return;
        p->lex.token.type = CRYSTAL_TOK_OP_PERCENT;
        p->lex.token.column_number += 1;
        cr_skip(&p->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(((CrParseCallBlockArgContext *)data)->parser))
            return;
    } else {
        cr_next_skip(&p->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(((CrParseCallBlockArgContext *)data)->parser))
            return;
    }
    CrNode *call = parse_call_block_arg_after_dot(p, obj);
    if (failed(((CrParseCallBlockArgContext *)data)->parser))
        return;
    c->block = make(p, CRYSTAL_NODE_Block);
    c->block->exps = nodes(p->lex.arena, (CrNode *[]){var_node(p, name)}, 1);
    c->block->body = call;
    at(c->block, c->location);
    c->end = cr_end_loc(call);
}
static void parse_call_block_arg_expression(void *data) {
    if (failed(((CrParseCallBlockArgContext *)data)->parser))
        return;
    CrParseCallBlockArgContext *c = ((CrParseCallBlockArgContext *)data);
    c->block_arg = parse_op_assign(c->parser, true, true);
    if (failed(((CrParseCallBlockArgContext *)data)->parser))
        return;
    c->end = cr_end_loc(c->block_arg);
}
static void parse_call_block_arg_finish(void *data, bool parenthesized) {
    if (failed(((CrParseCallBlockArgContext *)data)->parser))
        return;
    CrParseCallBlockArgContext *c = ((CrParseCallBlockArgContext *)data);
    CrParser *p = c->parser;
    if (parenthesized) {
        cr_skip(&p->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(((CrParseCallBlockArgContext *)data)->parser))
            return;
        check(p, CRYSTAL_TOK_OP_RPAREN);
        if (failed(((CrParseCallBlockArgContext *)data)->parser))
            return;
        c->end = cr_token_end(&p->lex);
        cr_next_skip(&p->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(((CrParseCallBlockArgContext *)data)->parser))
            return;
    } else {
        cr_skip(&p->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(((CrParseCallBlockArgContext *)data)->parser))
            return;
    }
}
static CrCallArgs parse_call_block_arg(CrParser *self, CrNodes args, bool check_paren, const CrNodes *named_args) {
    CrParseCallBlockArgContext context =
        (CrParseCallBlockArgContext){.parser = self, .location = cr_location(self->lex.token)};
    static const CrystalBlockArgParseOps ops = {
        parse_call_block_arg_advance,    parse_call_block_arg_next_char, parse_call_block_arg_shorthand,
        parse_call_block_arg_expression, parse_call_block_arg_finish,
    };
    crystal_parse_block_arg(&ops, &context, check_paren);
    if (failed(self))
        return (CrCallArgs){0};

    CrCallArgs ca = (CrCallArgs){0};
    ca.args = args;
    ca.has_args = true;
    ca.block = context.block;
    ca.block_arg = context.block_arg;
    if (named_args) {
        ca.named_args = (*named_args);
        ca.has_named_args = true;
    }
    ca.end_location = context.end;
    ca.has_parentheses = check_paren;
    return ca;
}
static CrystalSpecialMethod special_receiver_method(CrParser *self, bool honor_macro_context) {
    const CrystalKeyword keyword =
        self->lex.token.vkind == CR_KEYWORD ? self->lex.token.kw : ((CrystalKeyword)CRYSTAL_KW_None);
    return crystal_special_method(keyword, honor_macro_context && self->in_macro_expression);
}
static CrNode *parse_special_receiver_method(CrParser *self, CrNode *obj, CrystalSpecialMethod method) {
    if (failed(self))
        return NULL;
    switch (method) {
    case CRYSTAL_SPECIAL_METHOD_IS_A:
        return parse_is_a(self, obj);
    case CRYSTAL_SPECIAL_METHOD_AS:
        return parse_as(self, obj, CRYSTAL_NODE_Cast);
    case CRYSTAL_SPECIAL_METHOD_NILABLE_AS:
        return parse_as(self, obj, CRYSTAL_NODE_NilableCast);
    case CRYSTAL_SPECIAL_METHOD_RESPONDS_TO:
        return parse_responds_to(self, obj);
    case CRYSTAL_SPECIAL_METHOD_NIL:
        return parse_nil_q(self, obj);
    default:
        return NULL;
    }
}
static CrNode *parse_call_block_arg_after_dot(CrParser *self, CrNode *obj) {
    const CrLocation location = cr_location(self->lex.token);

    if (self->lex.token.type == CRYSTAL_TOK_INSTANCE_VAR) {
        CrNode *call = at(parse_read_instance_var(self, obj), location);
        if (failed(self))
            return NULL;
        return parse_atomic_method_suffix_special(self, call, location);
    }

    check_any(self, kAtomicWithMethodCheck);
    if (failed(self))
        return NULL;

    {
        CrNode *special = parse_special_receiver_method(self, obj, special_receiver_method(self, true));
        if (failed(self))
            return NULL;
        if (special) {
            return parse_atomic_method_suffix_special(self, at(special, location), location);
        }
    }
    if (self->lex.token.type == CRYSTAL_TOK_OP_BANG) {
        return parse_atomic_method_suffix_special(self, at(parse_negation_suffix(self, obj), location), location);
    }
    CrNode *call = NULL;
    if (self->lex.token.type == CRYSTAL_TOK_OP_LSQUARE) {
        call = parse_atomic_method_suffix(self, obj, location);
        if (failed(self))
            return NULL;
        if (self->lex.token.type == CRYSTAL_TOK_OP_EQ && (call->kind == CRYSTAL_NODE_Call) &&
            can_be_assigned(self, call)) {
            cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
            if (failed(self))
                return NULL;
            CrNode *exp = parse_op_assign(self, true, true);
            if (failed(self))
                return NULL;
            call->name = cr_concat(self->lex.arena, call->name, SV_LIT("="));
            arena_push(self->lex.arena, &call->args, (exp));
        }
    } else {
        // At this point we want to attach the "do" to the next call.
        const bool old_stop_on_do = self->stop_on_do;
        self->stop_on_do = false;
        call = at(parse_var_or_call(self, false, true, (CrLocation){0}), location);
        if (failed(self))
            return NULL;
        if (call->kind == CRYSTAL_NODE_Call) {
            call->obj = obj;
        } else {
            fail_here(self, SV_LIT("BUG: should be a call"));
            return NULL;
        }
        if (self->lex.token.type == CRYSTAL_TOK_OP_EQ) {
            if (!can_be_assigned(self, call)) {
                unexpected_token(self, SV_LIT(""), NULL);
                return NULL;
            }
            cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
            if (failed(self))
                return NULL;
            if (self->lex.token.type == CRYSTAL_TOK_OP_LPAREN) {
                cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
                if (failed(self))
                    return NULL;
                CrNode *exp = parse_op_assign(self, true, true);
                if (failed(self))
                    return NULL;
                check(self, CRYSTAL_TOK_OP_RPAREN);
                if (failed(self))
                    return NULL;
                cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
                if (failed(self))
                    return NULL;
                call->name = cr_concat(self->lex.arena, call->name, SV_LIT("="));
                call->args = nodes(self->lex.arena, (CrNode *[]){exp}, 1);
                call = parse_atomic_method_suffix(self, call, location);
                if (failed(self))
                    return NULL;
            } else {
                CrNode *exp = parse_op_assign(self, true, true);
                if (failed(self))
                    return NULL;
                call->name = cr_concat(self->lex.arena, call->name, SV_LIT("="));
                call->args = nodes(self->lex.arena, (CrNode *[]){exp}, 1);
            }
        } else {
            call = parse_atomic_method_suffix(self, call, location);
            if (failed(self))
                return NULL;
            if (self->lex.token.type == CRYSTAL_TOK_OP_EQ && (call->kind == CRYSTAL_NODE_Call) &&
                can_be_assigned(self, call)) {
                cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
                if (failed(self))
                    return NULL;
                CrNode *exp = parse_op_assign(self, true, true);
                if (failed(self))
                    return NULL;
                call->name = cr_concat(self->lex.arena, call->name, SV_LIT("="));
                arena_push(self->lex.arena, &call->args, (exp));
            }
        }
        self->stop_on_do = old_stop_on_do;
    }
    return call;
}
const CrTokens kStatementEnd =
    (CrTokens){(CrystalTokenKind[]){CRYSTAL_TOK_OP_SEMICOLON, CRYSTAL_TOK_NEWLINE, CRYSTAL_TOK_SPACE}, 3};
static CrNode *parse_class_def(CrParser *self, bool is_abstract, bool is_struct, const CrToken *doc_token) {
    self->type_nest++;
    bool has_doc = doc_token ? doc_token->has_doc : false;
    StrView doc = (doc_token ? doc_token->doc : SV_LIT(""));
    if (!has_doc) {
        has_doc = self->lex.token.has_doc;
        doc = self->lex.token.doc;
    }

    CrNode *node = parse_type_declaration_kind(self, CRYSTAL_NODE_ClassDef, has_doc, doc);
    if (failed(self))
        return NULL;
    node->is_abstract = is_abstract;
    node->is_struct = is_struct;
    return node;
}
typedef struct {
    CrParser *parser;
    StrView name;
    StrList names;
} CrParseTypeVarsContext;
static CrystalTokenKind parse_type_vars_token(void *data) {
    if (failed(((CrParseTypeVarsContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    return ((CrParseTypeVarsContext *)data)->parser->lex.token.type;
}
static StrView parse_type_vars_name(void *data) {
    if (failed(((CrParseTypeVarsContext *)data)->parser))
        return (StrView){0};
    CrParseTypeVarsContext *c = ((CrParseTypeVarsContext *)data);
    c->name = check_const(c->parser);
    if (failed(((CrParseTypeVarsContext *)data)->parser))
        return (StrView){0};
    return sv_make(c->name.ptr, c->name.len);
}
static void parse_type_vars_advance(void *data) {
    if (failed(((CrParseTypeVarsContext *)data)->parser))
        return;
    cr_next(&((CrParseTypeVarsContext *)data)->parser->lex);
    if (failed(((CrParseTypeVarsContext *)data)->parser))
        return;
}
static void parse_type_vars_advance_space(void *data, bool newline) {
    if (failed(((CrParseTypeVarsContext *)data)->parser))
        return;
    CrParser *p = ((CrParseTypeVarsContext *)data)->parser;
    if (newline) {
        cr_next_skip(&p->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(((CrParseTypeVarsContext *)data)->parser))
            return;
    } else {
        cr_next_skip(&p->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(((CrParseTypeVarsContext *)data)->parser))
            return;
    }
}
static void parse_type_vars_check_close(void *data) {
    if (failed(((CrParseTypeVarsContext *)data)->parser))
        return;
    CrParser *p = ((CrParseTypeVarsContext *)data)->parser;
    cr_skip(&p->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(((CrParseTypeVarsContext *)data)->parser))
        return;
    check(p, CRYSTAL_TOK_OP_RPAREN);
    if (failed(((CrParseTypeVarsContext *)data)->parser))
        return;
}
static void parse_type_vars(CrParser *self, bool *has, CrStrings *type_vars, int *splat_index) {
    CrParseTypeVarsContext context = (CrParseTypeVarsContext){.parser = self};
    static const CrystalTypeVarsParseOps ops = {
        parse_type_vars_token,         parse_type_vars_name,        parse_type_vars_advance,
        parse_type_vars_advance_space, parse_type_vars_check_close,
    };
    const CrystalTypeVarsResult result = crystal_parse_type_vars(&ops, &context, &context.names, splat_index);
    if (failed(self)) {
        strlist_free(&context.names);
        return;
    }
    switch (result) {
    case CRYSTAL_TYPE_VARS_DUPLICATE_SPLAT:
        fail_token(self, SV_LIT("splat type parameter already specified"), self->lex.token, 0);
        strlist_free(&context.names);
        return;
    case CRYSTAL_TYPE_VARS_DUPLICATE_NAME:
        fail_token(self, cr_concat(self->lex.arena, SV_LIT("duplicated type parameter name: "), context.name),
                   self->lex.token, 0);
        strlist_free(&context.names);
        return;
    case CRYSTAL_TYPE_VARS_EMPTY:
        fail_here(self, SV_LIT("must specify at least one type var"));
        strlist_free(&context.names);
        return;
    case CRYSTAL_TYPE_VARS_ABSENT:
    case CRYSTAL_TYPE_VARS_PRESENT:
        break;
    }
    (*has) = result == CRYSTAL_TYPE_VARS_PRESENT;
    for (size_t i = 0; i < context.names.len; ++i) {
        Str name = context.names.items[i];
        arena_push(self->lex.arena, type_vars, cr_keep(self->lex.arena, sv_make(str_cstr(&name), name.len)));
    }
    strlist_free(&context.names);
}
static CrNode *parse_module_def(CrParser *self) {
    self->type_nest++;
    bool has_doc = 0;
    const StrView doc = doc_or_empty(self, &has_doc);
    return parse_type_declaration_kind(self, CRYSTAL_NODE_ModuleDef, has_doc, doc);
}
static CrNode *parse_annotation_def(CrParser *self) {
    bool has_doc = 0;
    const StrView doc = doc_or_empty(self, &has_doc);
    return parse_type_declaration_kind(self, CRYSTAL_NODE_AnnotationDef, has_doc, doc);
}
typedef struct {
    CrParser *parser;
    CrNode *name;
    CrNode *superclass;
    CrNode *body;
    CrLocation name_location;
    CrLocation end_location;
    bool has_type_vars;
    int splat_index;
    CrStrings type_vars;
} CrParseTypeDeclarationKindContext;
static void parse_type_declaration_kind_name(void *data) {
    if (failed(((CrParseTypeDeclarationKindContext *)data)->parser))
        return;
    CrParseTypeDeclarationKindContext *c = ((CrParseTypeDeclarationKindContext *)data);
    CrParser *p = c->parser;
    cr_next_skip(&p->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(((CrParseTypeDeclarationKindContext *)data)->parser))
        return;
    c->name_location = cr_location(p->lex.token);
    c->name = parse_path(p);
    if (failed(((CrParseTypeDeclarationKindContext *)data)->parser))
        return;
}
static bool parse_type_declaration_kind_space(void *data) {
    if (failed(((CrParseTypeDeclarationKindContext *)data)->parser))
        return false;
    CrParser *p = ((CrParseTypeDeclarationKindContext *)data)->parser;
    const bool found_space = p->lex.token.type == CRYSTAL_TOK_SPACE;
    cr_skip(&p->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(((CrParseTypeDeclarationKindContext *)data)->parser))
        return false;
    return found_space;
}
static bool parse_type_declaration_kind_type_vars(void *data) {
    if (failed(((CrParseTypeDeclarationKindContext *)data)->parser))
        return false;
    CrParseTypeDeclarationKindContext *c = ((CrParseTypeDeclarationKindContext *)data);
    parse_type_vars(c->parser, &c->has_type_vars, &c->type_vars, &c->splat_index);
    if (failed(((CrParseTypeDeclarationKindContext *)data)->parser))
        return false;
    return c->has_type_vars;
}
static bool parse_type_declaration_kind_superclass(void *data) {
    if (failed(((CrParseTypeDeclarationKindContext *)data)->parser))
        return false;
    CrParseTypeDeclarationKindContext *c = ((CrParseTypeDeclarationKindContext *)data);
    CrParser *p = c->parser;
    if (p->lex.token.type != CRYSTAL_TOK_OP_LT)
        return false;
    cr_next_skip(&p->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(((CrParseTypeDeclarationKindContext *)data)->parser))
        return false;
    if (tok_kw(p, CRYSTAL_KW_SELF)) {
        c->superclass = at(make(p, CRYSTAL_NODE_Self), cr_location(p->lex.token));
        cr_next(&p->lex);
        if (failed(((CrParseTypeDeclarationKindContext *)data)->parser))
            return false;
    } else {
        c->superclass = parse_generic(p, false);
        if (failed(((CrParseTypeDeclarationKindContext *)data)->parser))
            return false;
    }
    return c->superclass != NULL;
}
static void parse_type_declaration_kind_statement_end(void *data, bool required) {
    if (failed(((CrParseTypeDeclarationKindContext *)data)->parser))
        return;
    CrParser *p = ((CrParseTypeDeclarationKindContext *)data)->parser;
    if (required) {
        check_any(p, kStatementEnd);
        if (failed(((CrParseTypeDeclarationKindContext *)data)->parser))
            return;
    }
    cr_skip(&p->lex, CRYSTAL_LEX_SKIP_STATEMENT);
    if (failed(((CrParseTypeDeclarationKindContext *)data)->parser))
        return;
}
static void parse_type_declaration_kind_body(void *data) {
    if (failed(((CrParseTypeDeclarationKindContext *)data)->parser))
        return;
    CrParseTypeDeclarationKindContext *c = ((CrParseTypeDeclarationKindContext *)data);
    CrParser *p = c->parser;
    bool old_has = p->has_visibility;
    CrVisibility old = p->visibility;
    p->has_visibility = false;
    c->body = parse_expressions(p);
    if (failed(((CrParseTypeDeclarationKindContext *)data)->parser))
        return;
    p->has_visibility = old_has;
    p->visibility = old;
}
static void parse_type_declaration_kind_finish(void *data) {
    if (failed(((CrParseTypeDeclarationKindContext *)data)->parser))
        return;
    CrParseTypeDeclarationKindContext *c = ((CrParseTypeDeclarationKindContext *)data);
    CrParser *p = c->parser;
    c->end_location = cr_token_end(&p->lex);
    expect_keyword(p, CRYSTAL_KW_END);
    if (failed(((CrParseTypeDeclarationKindContext *)data)->parser))
        return;
    cr_next_skip(&p->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(((CrParseTypeDeclarationKindContext *)data)->parser))
        return;
}
static CrNode *parse_type_declaration_kind(CrParser *self, CrystalNodeKind kind, bool has_doc, StrView doc) {
    CrParseTypeDeclarationKindContext context = (CrParseTypeDeclarationKindContext){.parser = self};
    static const CrystalTypeDeclarationParseOps ops = {
        parse_type_declaration_kind_name,          parse_type_declaration_kind_space,
        parse_type_declaration_kind_type_vars,     parse_type_declaration_kind_superclass,
        parse_type_declaration_kind_statement_end, parse_type_declaration_kind_body,
        parse_type_declaration_kind_finish,
    };
    crystal_parse_type_declaration(&ops, &context, kind);
    if (failed(self))
        return NULL;
    if (kind != CRYSTAL_NODE_AnnotationDef)
        self->type_nest--;

    CrNode *node = make(self, kind);
    node->name_node = context.name;
    cr_assign_doc(node, has_doc, doc);
    node->name_location = context.name_location;
    node->end_location = context.end_location;
    if (kind != CRYSTAL_NODE_AnnotationDef) {
        node->body = context.body ? context.body : nop(self);
        if (kind == CRYSTAL_NODE_ClassDef)
            node->superclass = context.superclass;
        if (context.has_type_vars) {
            node->names = context.type_vars;
            node->has_names = true;
        }
        node->splat_index = context.splat_index;
        set_visibility(self, node);
    }
    return node;
}
typedef struct {
    CrParser *parser;
    CrLocation start;
    CrNodes expressions;
    CrNode *result;
} CrParseParenthesizedExpressionContext;
static CrystalTokenKind parse_parenthesized_expression_open(void *data) {
    if (failed(((CrParseParenthesizedExpressionContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    CrParser *p = ((CrParseParenthesizedExpressionContext *)data)->parser;
    p->lex.slash_is_regex = true;
    cr_next_skip(&p->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(((CrParseParenthesizedExpressionContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    return p->lex.token.type;
}
static void parse_parenthesized_expression_before_expression(void *data) {
    if (failed(((CrParseParenthesizedExpressionContext *)data)->parser))
        return;
    ((CrParseParenthesizedExpressionContext *)data)->parser->stop_on_do = false;
}
static CrystalTokenKind parse_parenthesized_expression_expression(void *data) {
    if (failed(((CrParseParenthesizedExpressionContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    CrParseParenthesizedExpressionContext *c = ((CrParseParenthesizedExpressionContext *)data);
    arena_push(c->parser->lex.arena, &c->expressions, (parse_expression(c->parser)));
    if (failed(((CrParseParenthesizedExpressionContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    return c->parser->lex.token.type;
}
static CrystalTokenKind parse_parenthesized_expression_statement_end(void *data) {
    if (failed(((CrParseParenthesizedExpressionContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    CrParser *p = ((CrParseParenthesizedExpressionContext *)data)->parser;
    cr_next_skip(&p->lex, CRYSTAL_LEX_SKIP_STATEMENT);
    if (failed(((CrParseParenthesizedExpressionContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    return p->lex.token.type;
}
static void parse_parenthesized_expression_close(void *data, bool empty) {
    if (failed(((CrParseParenthesizedExpressionContext *)data)->parser))
        return;
    CrParseParenthesizedExpressionContext *c = ((CrParseParenthesizedExpressionContext *)data);
    CrParser *p = c->parser;
    if (empty) {
        const CrLocation end = cr_token_end(&p->lex);
        CrNode *node = at_end(at(new_expressions(p, nodes(p->lex.arena, (CrNode *[]){nop(p)}, 1)), c->start), end);
        node->keyword = CR_EXP_PAREN;
        c->result = node_and_next_token(p, node);
        if (failed(((CrParseParenthesizedExpressionContext *)data)->parser))
            return;
        return;
    }
    p->lex.wants_regex = false;
    const CrLocation end = cr_token_end(&p->lex);
    cr_next_skip(&p->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(((CrParseParenthesizedExpressionContext *)data)->parser))
        return;
    if (p->lex.token.type == CRYSTAL_TOK_OP_LPAREN) {
        unexpected_token(p, SV_LIT(""), NULL);
        return;
    }
    c->result = at_end(at(new_expressions(p, c->expressions), c->start), end);
    c->result->keyword = CR_EXP_PAREN;
}
static void parse_parenthesized_expression_error(void *data) {
    if (failed(((CrParseParenthesizedExpressionContext *)data)->parser))
        return;
    CrParseParenthesizedExpressionContext *c = ((CrParseParenthesizedExpressionContext *)data);
    fail_at(c->parser, SV_LIT("unterminated parenthesized expression"), c->start);
    return;
}
static CrNode *parse_parenthesized_expression(CrParser *self) {
    CrParseParenthesizedExpressionContext context =
        (CrParseParenthesizedExpressionContext){.parser = self, .start = cr_location(self->lex.token)};
    static const CrystalParenExpressionParseOps ops = {
        parse_parenthesized_expression_open,       parse_parenthesized_expression_before_expression,
        parse_parenthesized_expression_expression, parse_parenthesized_expression_statement_end,
        parse_parenthesized_expression_close,      parse_parenthesized_expression_error,
    };
    crystal_parse_paren_expression(&ops, &context);
    if (failed(self))
        return NULL;
    return context.result;
}
static CrNode *parse_fun_literal(CrParser *self) {
    const CrLocation location = cr_location(self->lex.token);
    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(self))
        return NULL;

    if (self->lex.token.type == CRYSTAL_TOK_SYMBOL) {
        fail_token(self, SV_LIT("a space is mandatory between ':' and return type"), self->lex.token, 0);
        return NULL;
    } else if (self->lex.token.type == CRYSTAL_TOK_OP_LPAREN || self->lex.token.type == CRYSTAL_TOK_OP_LCURLY ||
               self->lex.token.type == CRYSTAL_TOK_OP_COLON) {
        // do nothing
    } else {
        if (!tok_kw(self, CRYSTAL_KW_DO))
            return parse_fun_pointer(self);
    }

    CrNodes params = (CrNodes){0};
    if (self->lex.token.type == CRYSTAL_TOK_OP_LPAREN) {
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(self))
            return NULL;
        while (self->lex.token.type != CRYSTAL_TOK_OP_RPAREN) {
            CrNode *param = parse_fun_literal_param(self);
            if (failed(self))
                return NULL;
            for (size_t item1 = 0; item1 < params.len; ++item1) {
                CrNode *p = params.items[item1];
                {
                    if (sv_eq(p->name, param->name)) {
                        fail_at(
                            self,
                            cr_concat(self->lex.arena, SV_LIT("duplicated proc literal parameter name: "), param->name),
                            cr_loc(param));
                        return NULL;
                    }
                }
            }
            arena_push(self->lex.arena, &params, (param));
        }
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(self))
            return NULL;
    }

    CrNode *return_type = NULL;
    if (self->lex.token.type == CRYSTAL_TOK_SYMBOL) {
        fail_token(self, SV_LIT("a space is mandatory between ':' and return type"), self->lex.token, 0);
        return NULL;
    } else if (self->lex.token.type == CRYSTAL_TOK_OP_COLON) {
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(self))
            return NULL;
        return_type = parse_bare_proc_type(self);
        if (failed(self))
            return NULL;
        cr_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(self))
            return NULL;
    }

    if (true)
        push_scope(self, true);
    for (size_t item2 = 0; item2 < params.len; ++item2) {
        CrNode *p = params.items[item2];
        push_var(self, p);
        if (failed(self))
            return NULL;
    }
    CrLocation end_location = (CrLocation){0};
    CrNode *body = NULL;
    if (tok_kw(self, CRYSTAL_KW_DO)) {
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_STATEMENT);
        if (failed(self))
            return NULL;
        check_not_pipe_before_proc_literal_body(self);
        if (failed(self))
            return NULL;
        body = parse_expressions(self);
        if (failed(self))
            return NULL;
        CrLocated r = parse_exception_handler(self, body, true, (CrLocation){0});
        if (failed(self))
            return NULL;
        body = r.first;
        end_location = r.second;
    } else if (self->lex.token.type == CRYSTAL_TOK_OP_LCURLY) {
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_STATEMENT);
        if (failed(self))
            return NULL;
        check_not_pipe_before_proc_literal_body(self);
        if (failed(self))
            return NULL;
        bool saved_stop = self->stop_on_do;
        self->stop_on_do = false;
        body = parse_expressions(self);
        if (failed(self))
            return NULL;
        self->stop_on_do = saved_stop;
        end_location = cr_token_end(&self->lex);
        check(self, CRYSTAL_TOK_OP_RCURLY);
        if (failed(self))
            return NULL;
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return NULL;
    } else {
        unexpected_token(self, SV_LIT(""), NULL);
        return NULL;
    }
    CrNode *a_def = make(self, CRYSTAL_NODE_Def);
    a_def->name = SV_LIT("->");
    a_def->args = params;
    a_def->body = body ? body : nop(self);
    a_def->return_type = return_type;
    at_end(at(a_def, location), end_location);
    CrNode *proc = make(self, CRYSTAL_NODE_ProcLiteral);
    proc->def_ = a_def;
    CrNode *scope_result = at_end(at(proc, location), end_location);
    if (true)
        --self->var_scopes.len;
    return scope_result;
}
static void check_not_pipe_before_proc_literal_body(CrParser *self) {
    if (self->lex.token.type == CRYSTAL_TOK_OP_BAR) {
        const CrLocation location = cr_location(self->lex.token);
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return;
        StrView msg = SV_LIT("unexpected token: \"|\", proc literals specify their parameters like this: ->(");
        if (self->lex.token.type == CRYSTAL_TOK_IDENT) {
            msg = cr_concat(self->lex.arena, msg, cr_concat(self->lex.arena, value_s(self), SV_LIT(" : Type")));
            cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
            if (failed(self))
                return;
            if (self->lex.token.type == CRYSTAL_TOK_OP_COMMA)
                msg = cr_concat(self->lex.arena, msg, SV_LIT(", ..."));
        } else {
            msg = cr_concat(self->lex.arena, msg, SV_LIT("param : Type"));
        }
        msg = cr_concat(self->lex.arena, msg, SV_LIT(") { ... }"));
        fail_at(self, msg, location);
        return;
    }
}
static CrNode *parse_fun_literal_param(CrParser *self) {
    const StrView name = check_ident(self);
    if (failed(self))
        return NULL;
    const CrLocation location = cr_location(self->lex.token);
    CrLocation end_location = cr_token_end(&self->lex);
    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(self))
        return NULL;

    CrNode *type = NULL;
    if (self->lex.token.type == CRYSTAL_TOK_OP_COLON) {
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(self))
            return NULL;
        type = parse_bare_proc_type(self);
        if (failed(self))
            return NULL;
        end_location = cr_end_loc(type);
    }

    if (self->lex.token.type == CRYSTAL_TOK_OP_COMMA) {
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(self))
            return NULL;
    } else {
        cr_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(self))
            return NULL;
        check(self, CRYSTAL_TOK_OP_RPAREN);
        if (failed(self))
            return NULL;
    }

    CrNode *arg = make(self, CRYSTAL_NODE_Arg);
    arg->name = name;
    arg->external_name = name;
    arg->restriction = type;
    return at_end(at(arg, location), end_location);
}
static CrNode *parse_fun_pointer(CrParser *self) {
    const CrLocation location = cr_location(self->lex.token);
    bool global = false;
    if (self->lex.token.type == CRYSTAL_TOK_OP_COLON_COLON) {
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(self))
            return NULL;
        global = true;
    }

    CrNode *obj = NULL;
    StrView name = SV_LIT("");
    CrLocation end_location = (CrLocation){0};
    bool global_call = false;

    switch (self->lex.token.type) {
    case CRYSTAL_TOK_IDENT: {
        name = value_s(self);
        const CrLocation var_location = cr_location(self->lex.token);
        const CrLocation var_end_location = cr_token_end(&self->lex);
        global_call = global;
        CrEquals pair_equals_sign = consume_def_equals_sign_skip_space(self);
        if (failed(self))
            return NULL;
        bool equals_sign = pair_equals_sign.first;
        CrLocation el = pair_equals_sign.second;
        end_location = el;
        if (equals_sign) {
            name = cr_concat(self->lex.arena, name, SV_LIT("="));
        } else if (self->lex.token.type == CRYSTAL_TOK_OP_PERIOD) {
            if (global) {
                fail_at(self, SV_LIT("ProcPointer of local variable cannot be global"), location);
                return NULL;
            }
            if (!sv_eq(name, SV_LIT("self")) && !var_in_scope(self, name)) {
                fail_at(self,
                        cr_concat(self->lex.arena, cr_concat(self->lex.arena, SV_LIT("undefined variable '"), name),
                                  SV_LIT("'")),
                        location);
                return NULL;
            }
            obj = at_end(at(var_node(self, name), var_location), var_end_location);
            name = consume_def_or_macro_name(self);
            if (failed(self))
                return NULL;
            CrEquals pair_eq2 = consume_def_equals_sign_skip_space(self);
            if (failed(self))
                return NULL;
            bool eq2 = pair_eq2.first;
            CrLocation el2 = pair_eq2.second;
            end_location = el2;
            if (eq2)
                name = cr_concat(self->lex.arena, name, SV_LIT("="));
        }
        break;
    }
    case CRYSTAL_TOK_CONST: {
        obj = parse_generic_at(self, global, location, false);
        if (failed(self))
            return NULL;
        cr_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return NULL;
        check(self, CRYSTAL_TOK_OP_PERIOD);
        if (failed(self))
            return NULL;
        name = consume_def_or_macro_name(self);
        if (failed(self))
            return NULL;
        CrEquals pair_eq = consume_def_equals_sign_skip_space(self);
        if (failed(self))
            return NULL;
        bool eq = pair_eq.first;
        CrLocation el = pair_eq.second;
        end_location = el;
        if (eq)
            name = cr_concat(self->lex.arena, name, SV_LIT("="));
        break;
    }
    case CRYSTAL_TOK_INSTANCE_VAR: {
        if (global) {
            fail_at(self, SV_LIT("ProcPointer of instance variable cannot be global"), location);
            return NULL;
        }
        obj = make(self, CRYSTAL_NODE_InstanceVar);
        obj->name = value_s(self);
        at_end(at(obj, location), cr_token_end(&self->lex));
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return NULL;
        check(self, CRYSTAL_TOK_OP_PERIOD);
        if (failed(self))
            return NULL;
        name = consume_def_or_macro_name(self);
        if (failed(self))
            return NULL;
        CrEquals pair_eq = consume_def_equals_sign_skip_space(self);
        if (failed(self))
            return NULL;
        bool eq = pair_eq.first;
        CrLocation el = pair_eq.second;
        end_location = el;
        if (eq)
            name = cr_concat(self->lex.arena, name, SV_LIT("="));
        break;
    }
    case CRYSTAL_TOK_CLASS_VAR: {
        if (global) {
            fail_at(self, SV_LIT("ProcPointer of class variable cannot be global"), location);
            return NULL;
        }
        obj = make(self, CRYSTAL_NODE_ClassVar);
        obj->name = value_s(self);
        at_end(at(obj, location), cr_token_end(&self->lex));
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return NULL;
        check(self, CRYSTAL_TOK_OP_PERIOD);
        if (failed(self))
            return NULL;
        name = consume_def_or_macro_name(self);
        if (failed(self))
            return NULL;
        CrEquals pair_eq = consume_def_equals_sign_skip_space(self);
        if (failed(self))
            return NULL;
        bool eq = pair_eq.first;
        CrLocation el = pair_eq.second;
        end_location = el;
        if (eq)
            name = cr_concat(self->lex.arena, name, SV_LIT("="));
        break;
    }
    default:
        unexpected_token(self, SV_LIT(""), NULL);
        return NULL;
    }

    if (self->lex.token.type == CRYSTAL_TOK_OP_PERIOD) {
        unexpected_token(self, SV_LIT(""), NULL);
        return NULL;
    }

    CrNodes types = (CrNodes){0};
    if (self->lex.token.type == CRYSTAL_TOK_OP_LPAREN) {
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return NULL;
        types = parse_union_types(self, CRYSTAL_TOK_OP_RPAREN, false);
        if (failed(self))
            return NULL;
        check(self, CRYSTAL_TOK_OP_RPAREN);
        if (failed(self))
            return NULL;
        end_location = cr_token_end(&self->lex);
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return NULL;
    }

    CrNode *pp = make(self, CRYSTAL_NODE_ProcPointer);
    pp->obj = obj;
    pp->name = name;
    pp->args = types;
    pp->global = global_call;
    return at_end(pp, end_location);
}
static CrNode *parse_delimiter(CrParser *self, bool want_skip_space) {
    if (self->lex.token.type == CRYSTAL_TOK_STRING) {
        return node_and_next_token(self, at(string_literal(self, value_s(self)), cr_location(self->lex.token)));
    }

    const CrLocation location = cr_location(self->lex.token);
    CrystalDelimiterState delimiter_state = self->lex.token.delimiter_state;

    check(self, CRYSTAL_TOK_DELIMITER_START);
    if (failed(self))
        return NULL;

    if (cr_heredoc(delimiter_state)) {
        if (self->inside_interpolation) {
            fail_at(self, SV_LIT("heredoc cannot be used inside interpolation"), location);
            return NULL;
        }
        CrNode *node = at(make(self, CRYSTAL_NODE_StringInterpolation), location);
        arena_push(self->lex.arena, &self->lex.heredocs, ((CrystalQueuedHeredoc){delimiter_state, node}));
        cr_next(&self->lex);
        if (failed(self))
            return NULL;
        return node;
    }

    cr_next_string(&self->lex, delimiter_state);
    if (failed(self))
        return NULL;
    delimiter_state = self->lex.token.delimiter_state;

    CrPieces pieces = (CrPieces){0};
    bool has_interpolation = false;
    unsigned int options = 0;
    CrLocation end_location = (CrLocation){0};

    consume_delimiter(self, &pieces, &delimiter_state, &has_interpolation, &options, &end_location);
    if (failed(self))
        return NULL;

    if (want_skip_space && delimiter_state.delimiter_kind == CRYSTAL_DELIMITER_STRING) {
        while (true) {
            const bool passed_backslash_newline = self->lex.token.passed_backslash_newline;
            cr_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
            if (failed(self))
                return NULL;
            if (passed_backslash_newline && self->lex.token.type == CRYSTAL_TOK_DELIMITER_START &&
                self->lex.token.delimiter_state.delimiter_kind == CRYSTAL_DELIMITER_STRING) {
                cr_next_string(&self->lex, delimiter_state);
                if (failed(self))
                    return NULL;
                delimiter_state = self->lex.token.delimiter_state;
                consume_delimiter(self, &pieces, &delimiter_state, &has_interpolation, &options, &end_location);
                if (failed(self))
                    return NULL;
            } else {
                break;
            }
        }
    }

    CrNode *result = NULL;
    if (has_interpolation) {
        CrNodes combined = combine_interpolation_pieces(self, &pieces, delimiter_state);
        if (failed(self))
            return NULL;
        result = at(make(self, CRYSTAL_NODE_StringInterpolation), location);
        result->exps = combined;
    } else {
        result = string_literal(self, combine_pieces(self, &pieces, delimiter_state));
        if (failed(self))
            return NULL;
    }

    if (delimiter_state.delimiter_kind == CRYSTAL_DELIMITER_COMMAND) {
        result = at(call_node(self, NULL, SV_LIT("`"), nodes(self->lex.arena, (CrNode *[]){result}, 1), NULL, NULL,
                              NULL, false),
                    location);
    } else if (delimiter_state.delimiter_kind == CRYSTAL_DELIMITER_REGEX) {
        // The compiler compiles the regex here to report "invalid regex";
        // mep does not check regex syntax.
        CrNode *r = make(self, CRYSTAL_NODE_RegexLiteral);
        r->value_node = result;
        r->regex_options = options;
        result = at(r, location);
    }

    result->end_location = end_location;
    return result;
}
static CrystalHeredocInput read_literal_piece(void *data, size_t index) {
    CrPiece piece = ((const CrPieces *)data)->items[index];
    return (CrystalHeredocInput){sv_make(piece.str.ptr, piece.str.len), piece.node, piece.line_number, piece.is_string};
}
static void assemble_heredoc(CrParser *self, CrPieces *pieces, int indent, CrystalHeredocPieces *out) {
    int error_line = 0;
    if (!crystal_assemble_heredoc(pieces->len, ((size_t)indent), read_literal_piece, pieces, out, &error_line)) {
        cr_fail(&self->lex,
                cr_concat(self->lex.arena, SV_LIT("heredoc line must have an indent greater than or equal to "),
                          integer(self->lex.arena, (long long)(indent))),
                error_line, 1, 0);
        return;
    }
}
static CrNodes combine_interpolation_pieces(CrParser *self, CrPieces *pieces, CrystalDelimiterState ds) {
    CrNodes out = (CrNodes){0};
    if (needs_heredoc_indent_removed(self, ds)) {
        CrystalHeredocPieces assembled = {0};
        assemble_heredoc(self, pieces, ds.heredoc_indent, &assembled);

        for (size_t i = 0; i < assembled.len; ++i) {
            CrystalHeredocPiece piece = assembled.items[i];
            if (piece.is_string)
                arena_push(
                    self->lex.arena, &out,
                    (string_literal(self, cr_keep(self->lex.arena, sv_make(str_cstr(&piece.text), piece.text.len)))));
            else
                arena_push(self->lex.arena, &out, (((CrNode *)piece.node)));
        }
        crystal_free_heredoc_pieces(&assembled);
    } else {

        for (size_t item1 = 0; item1 < pieces->len; ++item1) {
            CrPiece piece = pieces->items[item1];
            arena_push(self->lex.arena, &out, (piece.is_string ? string_literal(self, piece.str) : piece.node));
        }
    }
    return out;
}
typedef struct {
    Str value;
} CrCombinePiecesText;
static StrView combine_pieces(CrParser *self, CrPieces *pieces, CrystalDelimiterState ds) {
    CrCombinePiecesText text = {0};
    if (needs_heredoc_indent_removed(self, ds)) {
        CrystalHeredocPieces assembled = {0};
        assemble_heredoc(self, pieces, ds.heredoc_indent, &assembled);
        crystal_collect_heredoc_text(&text.value, &assembled);
        crystal_free_heredoc_pieces(&assembled);
    } else {
        crystal_collect_literal_text(&text.value, pieces->len, read_literal_piece, pieces);
    }
    return cr_take(self->lex.arena, &text.value);
}
typedef struct {
    CrParser *parser;
    CrPieces *pieces;
    CrystalDelimiterState *delimiter;
    bool *has_interpolation;
    unsigned *options;
    CrLocation *end;
} CrConsumeDelimiterContext;
static CrystalTokenKind consume_delimiter_token(void *data) {
    if (failed(((CrConsumeDelimiterContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    return ((CrConsumeDelimiterContext *)data)->parser->lex.token.type;
}
static void consume_delimiter_text(void *data) {
    if (failed(((CrConsumeDelimiterContext *)data)->parser))
        return;
    CrConsumeDelimiterContext *c = ((CrConsumeDelimiterContext *)data);
    CrParser *p = c->parser;
    arena_push(p->lex.arena, c->pieces, ((CrPiece){true, value_s(p), NULL, p->lex.token.line_number}));
    cr_next_string(&p->lex, (*c->delimiter));
    if (failed(((CrConsumeDelimiterContext *)data)->parser))
        return;
    (*c->delimiter) = p->lex.token.delimiter_state;
}
static void consume_delimiter_interpolation(void *data) {
    if (failed(((CrConsumeDelimiterContext *)data)->parser))
        return;
    CrConsumeDelimiterContext *c = ((CrConsumeDelimiterContext *)data);
    CrParser *p = c->parser;
    const int line_number = p->lex.token.line_number;
    (*c->delimiter) = p->lex.token.delimiter_state;
    cr_next_skip(&p->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(((CrConsumeDelimiterContext *)data)->parser))
        return;
    const bool old_inside_interpolation = p->inside_interpolation;
    p->inside_interpolation = true;
    bool saved_stop = p->stop_on_do;
    p->stop_on_do = false;
    CrNode *exp = parse_expression(p);
    if (failed(((CrConsumeDelimiterContext *)data)->parser))
        return;
    p->stop_on_do = saved_stop;

    if ((exp->kind == CRYSTAL_NODE_StringLiteral) && !cr_heredoc((*c->delimiter))) {
        arena_push(p->lex.arena, c->pieces, ((CrPiece){true, exp->value, NULL, line_number}));
    } else {
        arena_push(p->lex.arena, c->pieces, ((CrPiece){false, SV_LIT(""), exp, line_number}));
        (*c->has_interpolation) = true;
    }

    cr_skip(&p->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(((CrConsumeDelimiterContext *)data)->parser))
        return;
    if (p->lex.token.type != CRYSTAL_TOK_OP_RCURLY) {
        fail_here(p, SV_LIT("Unterminated string interpolation"));
        return;
    }

    p->lex.token.delimiter_state = (*c->delimiter);
    cr_next_string(&p->lex, (*c->delimiter));
    if (failed(((CrConsumeDelimiterContext *)data)->parser))
        return;
    p->inside_interpolation = old_inside_interpolation;
    (*c->delimiter) = p->lex.token.delimiter_state;
}
static void consume_delimiter_finish(void *data) {
    if (failed(((CrConsumeDelimiterContext *)data)->parser))
        return;
    CrConsumeDelimiterContext *c = ((CrConsumeDelimiterContext *)data);
    CrParser *p = c->parser;
    if (c->delimiter->delimiter_kind == CRYSTAL_DELIMITER_REGEX) {
        (*c->options) = consume_regex_options(p);
        if (failed(((CrConsumeDelimiterContext *)data)->parser))
            return;
    }
    (*c->end) = cr_token_end(&p->lex);
    cr_next(&p->lex);
    if (failed(((CrConsumeDelimiterContext *)data)->parser))
        return;
}
static void consume_delimiter(CrParser *self, CrPieces *pieces, CrystalDelimiterState *delimiter_state,
                              bool *has_interpolation, unsigned int *options, CrLocation *end_location) {
    (*options) = 0;
    (*end_location) = (CrLocation){0};
    CrConsumeDelimiterContext context = (CrConsumeDelimiterContext){.parser = self,
                                                                    .pieces = pieces,
                                                                    .delimiter = delimiter_state,
                                                                    .has_interpolation = has_interpolation,
                                                                    .options = options,
                                                                    .end = end_location};
    static const CrystalDelimiterParseOps ops = {
        consume_delimiter_token,
        consume_delimiter_text,
        consume_delimiter_interpolation,
        consume_delimiter_finish,
    };
    if (!crystal_parse_delimiter_parts(&ops, &context)) {
        fail_here(self, sv_from_cstr(crystal_unterminated_delimiter(delimiter_state->delimiter_kind)));
        return;
    }
}
static uint32_t consume_regex_options_callback(void *context) { return cr_next_char(&((CrParser *)context)->lex); }
static unsigned int consume_regex_options(CrParser *self) {
    uint32_t bad_option = 0;
    unsigned int options =
        crystal_regex_options(self->lex.cursor.cur_, consume_regex_options_callback, self, &bad_option);
    if (bad_option) {
        fail_here(self,
                  cr_concat(self->lex.arena, SV_LIT("unknown regex option: "), cr_encode(self->lex.arena, bad_option)));
        return 0;
    }
    return options;
}
static void consume_heredocs(CrParser *self) {
    self->consuming_heredocs = true;
    CrystalHeredocQueue pending = self->lex.heredocs;
    self->lex.heredocs = (CrystalHeredocQueue){0};

    for (size_t i = 0; i < pending.len; i++) {
        consume_heredoc(self, pending.items[i].delimiter, pending.items[i].item);
        if (failed(self))
            return;
    }
    self->consuming_heredocs = false;
}
static void consume_heredoc(CrParser *self, CrystalDelimiterState ds_in, CrNode *node) {
    cr_next_string(&self->lex, ds_in);
    if (failed(self))
        return;
    CrystalDelimiterState delimiter_state = self->lex.token.delimiter_state;
    CrPieces pieces = (CrPieces){0};
    bool has_interpolation = false;
    unsigned int options = 0;
    CrLocation end_location = (CrLocation){0};
    consume_delimiter(self, &pieces, &delimiter_state, &has_interpolation, &options, &end_location);
    if (failed(self))
        return;

    if (has_interpolation) {
        CrNodes combined = combine_interpolation_pieces(self, &pieces, delimiter_state);
        if (failed(self))
            return;
        append_nodes(self->lex.arena, &node->exps, combined);
    } else {
        CrNode *s = string_literal(self, combine_pieces(self, &pieces, delimiter_state));
        if (failed(self))
            return;
        at_node(s, node);
        at_end(s, end_location);
        arena_push(self->lex.arena, &node->exps, (s));
    }
    node->heredoc_indent = delimiter_state.heredoc_indent;
    node->end_location = end_location;
}
static StrView parse_string_without_interpolation(CrParser *self, StrView context, bool want_skip_space) {
    CrNode *literal = parse_string_literal_without_interpolation(self, context, want_skip_space);
    if (failed(self))
        return (StrView){0};
    return literal->value;
}
static CrNode *parse_string_literal_without_interpolation(CrParser *self, StrView context, bool want_skip_space) {
    const CrLocation location = cr_location(self->lex.token);
    if (!string_literal_start(self)) {
        fail_here(self, cr_concat(self->lex.arena,
                                  cr_concat(self->lex.arena,
                                            cr_concat(self->lex.arena, SV_LIT("expected string literal for "), context),
                                            SV_LIT(", not ")),
                                  cr_spelling(self->lex.arena, self->lex.token)));
        return NULL;
    }
    CrNode *string = parse_delimiter(self, want_skip_space);
    if (failed(self))
        return NULL;
    if (string->kind == CRYSTAL_NODE_StringLiteral)
        return string;
    fail_at(self, cr_concat(self->lex.arena, SV_LIT("interpolation not allowed in "), context), location);
    return NULL;
}
typedef struct {
    CrParser *parser;
    CrNodes *elements;
    CrystalNodeKind kind;
} CrParseStringOrSymbolArrayContext;
static CrystalTokenKind parse_string_or_symbol_array_advance(void *data) {
    if (failed(((CrParseStringOrSymbolArrayContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    CrParser *p = ((CrParseStringOrSymbolArrayContext *)data)->parser;
    cr_next_array(&p->lex);
    if (failed(((CrParseStringOrSymbolArrayContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    return p->lex.token.type;
}
static void parse_string_or_symbol_array_element(void *data) {
    if (failed(((CrParseStringOrSymbolArrayContext *)data)->parser))
        return;
    CrParseStringOrSymbolArrayContext *c = ((CrParseStringOrSymbolArrayContext *)data);
    CrParser *p = c->parser;
    CrNode *element = make(p, c->kind);
    element->value = value_s(p);
    arena_push(p->lex.arena, c->elements, (at_end(at(element, cr_location(p->lex.token)), cr_token_end(&p->lex))));
}
static CrNode *parse_string_or_symbol_array(CrParser *self, CrystalNodeKind klass, const char *elements_type) {
    CrNodes strings = (CrNodes){0};
    CrParseStringOrSymbolArrayContext context =
        (CrParseStringOrSymbolArrayContext){.parser = self, .elements = &strings, .kind = klass};
    static const CrystalPercentArrayParseOps ops = {
        parse_string_or_symbol_array_advance,
        parse_string_or_symbol_array_element,
    };
    if (!crystal_parse_percent_array(&ops, &context)) {
        fail_here(self, (klass == CRYSTAL_NODE_StringLiteral ? SV_LIT("Unterminated string array literal")
                                                             : SV_LIT("Unterminated symbol array literal")));
        return NULL;
    }
    const CrLocation end_location = cr_token_end(&self->lex);
    cr_next(&self->lex);
    if (failed(self))
        return NULL;
    CrNode *a = make(self, CRYSTAL_NODE_ArrayLiteral);
    a->exps = strings;
    a->of = path_global(self, sv_from_cstr(elements_type));
    return at_end(a, end_location);
}
static CrNode *parse_empty_array_literal(CrParser *self) {
    const int line = self->lex.cursor.line_number;
    const int column = self->lex.token.column_number;
    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(self))
        return NULL;
    CrNode *of = parse_collection_types(self, false, true, true, line, column).first;
    if (failed(self))
        return NULL;
    CrNode *array = make(self, CRYSTAL_NODE_ArrayLiteral);
    array->of = of;
    return at_end_node(array, of);
}
typedef struct {
    CrParser *parser;
    CrNode *element;
    CrNode *value;
} CrParseCollectionTypesContext;
static void parse_collection_types_advance(void *data) {
    if (failed(((CrParseCollectionTypesContext *)data)->parser))
        return;
    cr_next_skip(&((CrParseCollectionTypesContext *)data)->parser->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(((CrParseCollectionTypesContext *)data)->parser))
        return;
}
static void parse_collection_types_type(void *data, bool value) {
    if (failed(((CrParseCollectionTypesContext *)data)->parser))
        return;
    CrParseCollectionTypesContext *c = ((CrParseCollectionTypesContext *)data);
    CrNode **type = value ? &c->value : &c->element;
    (*type) = parse_bare_proc_type(c->parser);
    if (failed(((CrParseCollectionTypesContext *)data)->parser))
        return;
}
static void parse_collection_types_arrow(void *data) {
    if (failed(((CrParseCollectionTypesContext *)data)->parser))
        return;
    check(((CrParseCollectionTypesContext *)data)->parser, CRYSTAL_TOK_OP_EQ_GT);
    if (failed(((CrParseCollectionTypesContext *)data)->parser))
        return;
}
static CrEntry parse_collection_types(CrParser *self, bool hash, bool allow_types, bool empty, int line, int column) {
    CrParseCollectionTypesContext context = (CrParseCollectionTypesContext){.parser = self};
    static const CrystalCollectionTypesParseOps ops = {
        parse_collection_types_advance,
        parse_collection_types_type,
        parse_collection_types_arrow,
    };
    {
        const char *error =
            crystal_parse_collection_types(&ops, &context, hash, allow_types, tok_kw(self, CRYSTAL_KW_OF), empty);
        if (failed(self))
            return (CrEntry){0};
        if (error) {
            cr_fail(&self->lex, sv_from_cstr(error), line, column, 0);
            return (CrEntry){0};
        }
    }
    return (CrEntry){context.element, context.value};
}
static CrNode *parse_collection_expression(CrParser *self, bool splat) {
    const CrLocation location = cr_location(self->lex.token);
    if (splat) {
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(self))
            return NULL;
    }
    CrNode *element = parse_op_assign_no_control(self, true, true);
    if (failed(self))
        return NULL;
    return splat ? at(unary(self, CRYSTAL_NODE_Splat, element), location) : element;
}
static CrNode *parse_array_literal(CrParser *self) {
    const int line = self->lex.cursor.line_number;
    const int column = self->lex.token.column_number;
    self->lex.slash_is_regex = true;
    CrNodes exps = (CrNodes){0};
    CrLocation end_location = (CrLocation){0};

    {
        arena_push(self->lex.arena, &self->unclosed_stack,
                   ((CrUnclosed){SV_LIT("array literal"), cr_location(self->lex.token)}));
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(self))
            return NULL;
        while (self->lex.token.type != CRYSTAL_TOK_OP_RSQUARE) {
            bool splat = self->lex.token.type == CRYSTAL_TOK_OP_STAR;
            arena_push(self->lex.arena, &exps, (parse_collection_expression(self, splat)));
            if (failed(self))
                return NULL;
            cr_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
            if (failed(self))
                return NULL;
            if (self->lex.token.type != CRYSTAL_TOK_OP_COMMA) {
                cr_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
                if (failed(self))
                    return NULL;
                check(self, CRYSTAL_TOK_OP_RSQUARE);
                if (failed(self))
                    return NULL;
                break;
            }
            self->lex.slash_is_regex = true;
            cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
            if (failed(self))
                return NULL;
        }
        self->lex.wants_regex = false;
        end_location = cr_token_end(&self->lex);
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return NULL;
        --self->unclosed_stack.len;
    }

    CrNode *of = parse_collection_types(self, false, true, (!exps.len), line, column).first;
    if (failed(self))
        return NULL;
    if (of)
        end_location = cr_end_loc(of);

    CrNode *a = make(self, CRYSTAL_NODE_ArrayLiteral);
    a->exps = exps;
    a->of = of;
    return at_end(a, end_location);
}
static CrNode *parse_hash_or_tuple_literal(CrParser *self, bool allow_of) {
    const CrLocation location = cr_location(self->lex.token);
    const int line = self->lex.cursor.line_number;
    const int column = self->lex.token.column_number;

    self->lex.slash_is_regex = true;
    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(self))
        return NULL;

    if (self->lex.token.type == CRYSTAL_TOK_OP_RCURLY) {
        const CrLocation end_location = cr_token_end(&self->lex);
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return NULL;
        return new_hash_literal(self, (CrEntries){0}, line, column, end_location, true);
    }

    if (named_tuple_start(self)) {
        if (!allow_of) {
            fail_token(self, SV_LIT("can't use named tuple syntax for Hash-like literal, use '=>'"), self->lex.token,
                       0);
            return NULL;
        }
        return parse_named_tuple(self, location, value_s(self));
    }

    bool first_is_splat = false;
    if (self->lex.token.type == CRYSTAL_TOK_OP_STAR) {
        first_is_splat = true;
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(self))
            return NULL;
    }

    const CrLocation key_location = cr_location(self->lex.token);
    CrNode *first_key = parse_op_assign_no_control(self, true, true);
    if (failed(self))
        return NULL;
    if (first_is_splat)
        first_key = at(unary(self, CRYSTAL_NODE_Splat, first_key), location);

    const CrystalBraceLiteral form = crystal_brace_literal(
        self->lex.token.type, first_is_splat, self->lex.token.column_number == cr_end_loc(first_key).column + 1,
        (first_key->kind == CRYSTAL_NODE_StringLiteral), (!first_key->value.len), allow_of);
    switch (form) {
    case CRYSTAL_BRACE_INVALID_SPLAT:
        unexpected_token(self, SV_LIT(""), NULL);
        return NULL;
    case CRYSTAL_BRACE_INVALID_SPACE:
        fail_here(self, SV_LIT("space not allowed between named argument name and ':'"));
        return NULL;
    case CRYSTAL_BRACE_INVALID_NAMED:
        fail_token(self, SV_LIT("can't use named tuple syntax for Hash-like literal, use '=>'"), self->lex.token, 0);
        return NULL;
    case CRYSTAL_BRACE_EMPTY_KEY:
        fail_at(self, SV_LIT("named tuple name cannot be empty"), key_location);
        return NULL;
    case CRYSTAL_BRACE_NAMED_TUPLE:
        return parse_named_tuple(self, location, first_key->value);
    case CRYSTAL_BRACE_TUPLE_COMMA:
        self->lex.slash_is_regex = true;
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(self))
            return NULL;
        return parse_tuple(self, first_key, location);
    case CRYSTAL_BRACE_TUPLE:
        return parse_tuple(self, first_key, location);
    case CRYSTAL_BRACE_TUPLE_NEWLINE:
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return NULL;
        check(self, CRYSTAL_TOK_OP_RCURLY);
        if (failed(self))
            return NULL;
        return parse_tuple(self, first_key, location);
    case CRYSTAL_BRACE_HASH:
        check(self, CRYSTAL_TOK_OP_EQ_GT);
        if (failed(self))
            return NULL;
        break;
    }
    self->lex.slash_is_regex = true;
    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(self))
        return NULL;
    return parse_hash_literal(self, first_key, location, allow_of);
}
static CrNode *parse_hash_literal(CrParser *self, CrNode *first_key, CrLocation location, bool allow_of) {
    const int line = self->lex.cursor.line_number;
    const int column = self->lex.token.column_number;
    CrLocation end_location = (CrLocation){0};

    CrEntries entries = (CrEntries){0};
    arena_push(self->lex.arena, &entries, ((CrEntry){first_key, parse_op_assign(self, true, true)}));
    if (failed(self))
        return NULL;

    if (self->lex.token.type == CRYSTAL_TOK_NEWLINE) {
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(self))
            return NULL;
        check(self, CRYSTAL_TOK_OP_RCURLY);
        if (failed(self))
            return NULL;
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return NULL;
    } else {
        {
            arena_push(self->lex.arena, &self->unclosed_stack, ((CrUnclosed){SV_LIT("hash literal"), location}));
            cr_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
            if (failed(self))
                return NULL;
            if (self->lex.token.type == CRYSTAL_TOK_OP_COMMA) {
                self->lex.slash_is_regex = true;
                cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
                if (failed(self))
                    return NULL;
            } else {
                cr_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
                if (failed(self))
                    return NULL;
                check(self, CRYSTAL_TOK_OP_RCURLY);
                if (failed(self))
                    return NULL;
            }
            while (self->lex.token.type != CRYSTAL_TOK_OP_RCURLY) {
                const CrLocation key_loc = cr_location(self->lex.token);
                CrNode *key = parse_op_assign_no_control(self, true, true);
                if (failed(self))
                    return NULL;
                cr_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
                if (failed(self))
                    return NULL;
                if (self->lex.token.type == CRYSTAL_TOK_OP_COLON && (key->kind == CRYSTAL_NODE_StringLiteral)) {
                    fail_at(self, SV_LIT("can't use 'key: value' syntax in a hash literal"), key_loc);
                    return NULL;
                } else {
                    check(self, CRYSTAL_TOK_OP_EQ_GT);
                    if (failed(self))
                        return NULL;
                }
                self->lex.slash_is_regex = true;
                cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
                if (failed(self))
                    return NULL;
                arena_push(self->lex.arena, &entries, ((CrEntry){key, parse_op_assign(self, true, true)}));
                if (failed(self))
                    return NULL;
                cr_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
                if (failed(self))
                    return NULL;
                if (self->lex.token.type != CRYSTAL_TOK_OP_COMMA) {
                    cr_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
                    if (failed(self))
                        return NULL;
                    check(self, CRYSTAL_TOK_OP_RCURLY);
                    if (failed(self))
                        return NULL;
                    break;
                }
                self->lex.slash_is_regex = true;
                cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
                if (failed(self))
                    return NULL;
            }
            end_location = cr_token_end(&self->lex);
            cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
            if (failed(self))
                return NULL;
            --self->unclosed_stack.len;
        }
    }
    return new_hash_literal(self, entries, line, column, end_location, allow_of);
}
static bool named_tuple_start(CrParser *self) {
    return (self->lex.token.type == CRYSTAL_TOK_IDENT || self->lex.token.type == CRYSTAL_TOK_CONST) &&
           self->lex.cursor.cur_ == ':' && cr_peek(&self->lex) != ':';
}
static CrNode *parse_tuple(CrParser *self, CrNode *first_exp, CrLocation location) {
    CrNodes exps = (CrNodes){0};
    CrLocation end_location = (CrLocation){0};
    {
        arena_push(self->lex.arena, &self->unclosed_stack, ((CrUnclosed){SV_LIT("tuple literal"), location}));
        arena_push(self->lex.arena, &exps, (first_exp));
        while (self->lex.token.type != CRYSTAL_TOK_OP_RCURLY) {
            bool splat = self->lex.token.type == CRYSTAL_TOK_OP_STAR;
            arena_push(self->lex.arena, &exps, (parse_collection_expression(self, splat)));
            if (failed(self))
                return NULL;
            cr_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
            if (failed(self))
                return NULL;
            if (self->lex.token.type != CRYSTAL_TOK_OP_COMMA) {
                cr_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
                if (failed(self))
                    return NULL;
                check(self, CRYSTAL_TOK_OP_RCURLY);
                if (failed(self))
                    return NULL;
                break;
            }
            cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
            if (failed(self))
                return NULL;
        }
        end_location = cr_token_end(&self->lex);
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return NULL;
        --self->unclosed_stack.len;
    }
    CrNode *t = make(self, CRYSTAL_NODE_TupleLiteral);
    t->exps = exps;
    return at_end(t, end_location);
}
static CrNode *new_hash_literal(CrParser *self, CrEntries entries, int line, int column, CrLocation end_location,
                                bool allow_of) {
    CrNode *h = make(self, CRYSTAL_NODE_HashLiteral);
    CrEntry pair_key = parse_collection_types(self, true, allow_of, (!entries.len), line, column);
    if (failed(self))
        return NULL;
    CrNode *key = pair_key.first;
    CrNode *value = pair_key.second;
    if (key) {
        h->of_key = key;
        h->of_value = value;
        h->has_of = true;
        end_location = cr_end_loc(value);
    }
    h->entries = entries;
    return at_end(h, end_location);
}
static StrView parse_named_tuple_callback(void *data, size_t index) {
    StrView name = ((const CrNamedEntries *)data)->items[index].first;
    return sv_make(name.ptr, name.len);
}
static CrNode *parse_named_tuple(CrParser *self, CrLocation location, StrView first_key) {
    cr_next_no_symbol(&self->lex);
    if (failed(self))
        return NULL;
    self->lex.slash_is_regex = true;
    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(self))
        return NULL;

    CrNode *first_value = parse_op_assign(self, true, true);
    if (failed(self))
        return NULL;
    cr_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(self))
        return NULL;

    CrNamedEntries entries = (CrNamedEntries){0};
    arena_push(self->lex.arena, &entries, ((CrNamedEntry){first_key, first_value}));

    if (self->lex.token.type == CRYSTAL_TOK_OP_COMMA) {
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(self))
            return NULL;
        while (self->lex.token.type != CRYSTAL_TOK_OP_RCURLY) {
            const CrLocation key_location = cr_location(self->lex.token);
            StrView key = value_s(self);
            if (named_tuple_start(self)) {
                cr_next_no_symbol(&self->lex);
                if (failed(self))
                    return NULL;
            } else if (string_literal_start(self)) {
                key = parse_string_without_interpolation(self, SV_LIT("named tuple name"), false);
                if (failed(self))
                    return NULL;
            } else {
                fail_token(self,
                           cr_concat(self->lex.arena, SV_LIT("expected '}' or named tuple name, not "),
                                     cr_spelling(self->lex.arena, self->lex.token)),
                           self->lex.token, 0);
                return NULL;
            }
            if ((!key.len)) {
                fail_at(self, SV_LIT("named tuple name cannot be empty"), key_location);
                return NULL;
            }
            if (self->lex.token.type == CRYSTAL_TOK_SPACE) {
                fail_here(self, SV_LIT("space not allowed between named argument name and ':'"));
                return NULL;
            }
            check(self, CRYSTAL_TOK_OP_COLON);
            if (failed(self))
                return NULL;

            if (crystal_check_argument_name(sv_make(key.ptr, key.len), entries.len, parse_named_tuple_callback,
                                            &entries, false) == CRYSTAL_ARGUMENT_NAME_DUPLICATE) {
                fail_token(self, cr_concat(self->lex.arena, SV_LIT("duplicated key: "), key), self->lex.token, 0);
                return NULL;
            }
            self->lex.slash_is_regex = true;
            cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
            if (failed(self))
                return NULL;
            CrNode *value = parse_op_assign_no_control(self, true, true);
            if (failed(self))
                return NULL;
            arena_push(self->lex.arena, &entries, ((CrNamedEntry){key, value}));
            cr_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
            if (failed(self))
                return NULL;
            if (self->lex.token.type != CRYSTAL_TOK_OP_COMMA) {
                cr_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
                if (failed(self))
                    return NULL;
                check(self, CRYSTAL_TOK_OP_RCURLY);
                if (failed(self))
                    return NULL;
                break;
            }
            cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
            if (failed(self))
                return NULL;
        }
    }

    cr_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(self))
        return NULL;
    check(self, CRYSTAL_TOK_OP_RCURLY);
    if (failed(self))
        return NULL;
    const CrLocation end_location = cr_token_end(&self->lex);
    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(self))
        return NULL;

    CrNode *n = make(self, CRYSTAL_NODE_NamedTupleLiteral);
    n->named_entries = entries;
    return at_end(at(n, location), end_location);
}
static CrNode *parse_require(CrParser *self) {
    if (self->type_nest > 0) {
        fail_token(self, SV_LIT("can't require inside type declarations"), self->lex.token, 0);
        return NULL;
    }
    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(self))
        return NULL;
    CrNode *string_literal_node = parse_string_literal_without_interpolation(self, SV_LIT("require"), true);
    if (failed(self))
        return NULL;
    cr_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(self))
        return NULL;
    CrNode *r = make(self, CRYSTAL_NODE_Require);
    r->value = string_literal_node->value;
    return at_end_node(r, string_literal_node);
}
typedef struct {
    CrParser *parser;
    CrNode *cond;
    bool exhaustive;
    CrNodes *conditions;
    CrNodes *seen;
} CrParseCaseContext;
static bool parse_case_tuple_start(void *data) {
    if (failed(((CrParseCaseContext *)data)->parser))
        return false;
    return ((CrParseCaseContext *)data)->parser->lex.token.type == CRYSTAL_TOK_OP_LCURLY;
}
typedef struct {
    CrParseCaseContext *branch;
    CrNodes *elements;
} CrParseCaseTupleContext;
static void parse_case_callback(void *data) {
    if (failed(((CrParseCaseTupleContext *)data)->branch->parser))
        return;
    CrParseCaseTupleContext *tuple = ((CrParseCaseTupleContext *)data);
    CrParseCaseContext *branch = tuple->branch;
    CrParser *parser = branch->parser;
    CrNode *exp = parse_when_expression(parser, branch->cond, false, branch->exhaustive);
    if (failed(((CrParseCaseTupleContext *)data)->branch->parser))
        return;
    if (branch->exhaustive) {
        check_valid_exhaustive_expression(parser, exp);
        if (failed(((CrParseCaseTupleContext *)data)->branch->parser))
            return;
    }
    arena_push(parser->lex.arena, tuple->elements, (exp));
    cr_skip(&parser->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(((CrParseCaseTupleContext *)data)->branch->parser))
        return;
}
static bool parse_case_callback_2(void *data) {
    if (failed(((CrParseCaseTupleContext *)data)->branch->parser))
        return false;
    return ((CrParseCaseTupleContext *)data)->branch->parser->lex.token.type == CRYSTAL_TOK_OP_COMMA;
}
static void parse_case_callback_3(void *data) {
    if (failed(((CrParseCaseTupleContext *)data)->branch->parser))
        return;
    cr_next_skip(&((CrParseCaseTupleContext *)data)->branch->parser->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(((CrParseCaseTupleContext *)data)->branch->parser))
        return;
}
static void parse_case_tuple(void *data) {
    if (failed(((CrParseCaseContext *)data)->parser))
        return;
    CrParseCaseContext *c = ((CrParseCaseContext *)data);
    CrParser *p = c->parser;
    const CrLocation curly_location = cr_location(p->lex.token);
    cr_next_skip(&p->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(((CrParseCaseContext *)data)->parser))
        return;
    CrNodes tuple_elements = (CrNodes){0};
    CrParseCaseTupleContext tuple_context = (CrParseCaseTupleContext){.branch = c, .elements = &tuple_elements};
    static const CrystalWhenTupleOps tuple_ops = {
        parse_case_callback,
        parse_case_callback_2,
        parse_case_callback_3,
    };
    crystal_parse_when_tuple(&tuple_ops, &tuple_context);
    if (failed(((CrParseCaseContext *)data)->parser))
        return;
    if (tuple_elements.len != c->cond->exps.len) {
        fail_at(p,
                cr_concat(p->lex.arena,
                          cr_concat(p->lex.arena,
                                    cr_concat(p->lex.arena,
                                              cr_concat(p->lex.arena, SV_LIT("wrong number of tuple elements (given "),
                                                        integer(p->lex.arena, (long long)(tuple_elements.len))),
                                              SV_LIT(", expected ")),
                                    integer(p->lex.arena, (long long)(c->cond->exps.len))),
                          SV_LIT(")")),
                curly_location);
        return;
    }
    CrNode *tuple = make(p, CRYSTAL_NODE_TupleLiteral);
    tuple->exps = tuple_elements;
    at(tuple, curly_location);
    arena_push(p->lex.arena, c->conditions, (tuple));
    add_when_exp(p, c->seen, tuple);
    if (failed(((CrParseCaseContext *)data)->parser))
        return;
    check(p, CRYSTAL_TOK_OP_RCURLY);
    if (failed(((CrParseCaseContext *)data)->parser))
        return;
    cr_next_skip(&p->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(((CrParseCaseContext *)data)->parser))
        return;
}
static void parse_case_condition(void *data, bool validate) {
    if (failed(((CrParseCaseContext *)data)->parser))
        return;
    CrParseCaseContext *c = ((CrParseCaseContext *)data);
    CrParser *p = c->parser;
    CrNode *exp = parse_when_expression(p, c->cond, true, c->exhaustive);
    if (failed(((CrParseCaseContext *)data)->parser))
        return;
    if (validate) {
        check_valid_exhaustive_expression(p, exp);
        if (failed(((CrParseCaseContext *)data)->parser))
            return;
    }
    arena_push(p->lex.arena, c->conditions, (exp));
    add_when_exp(p, c->seen, exp);
    if (failed(((CrParseCaseContext *)data)->parser))
        return;
    cr_skip(&p->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(((CrParseCaseContext *)data)->parser))
        return;
}
static bool parse_case_end(void *data) {
    if (failed(((CrParseCaseContext *)data)->parser))
        return true;
    return when_expression_end(((CrParseCaseContext *)data)->parser);
}
static CrNode *parse_case(CrParser *self) {
    self->lex.slash_is_regex = true;
    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(self))
        return NULL;
    while (self->lex.token.type == CRYSTAL_TOK_OP_SEMICOLON) {
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return NULL;
    }

    CrNode *cond = NULL;
    if (!(value_is(self, CRYSTAL_KW_WHEN) || value_is(self, CRYSTAL_KW_ELSE) || value_is(self, CRYSTAL_KW_END))) {
        cond = parse_op_assign_no_control(self, true, true);
        if (failed(self))
            return NULL;
        cr_skip(&self->lex, CRYSTAL_LEX_SKIP_STATEMENT);
        if (failed(self))
            return NULL;
    }

    CrNodes whens = (CrNodes){0};
    CrNode *a_else = NULL;
    CrNodes when_exps = (CrNodes){0};
    CrLocation end_location = (CrLocation){0};

    bool has_clause = false;
    bool exhaustive = false;
    for (;;) {
        if (value_is(self, CRYSTAL_KW_WHEN) || value_is(self, CRYSTAL_KW_IN)) {
            bool in_clause = value_is(self, CRYSTAL_KW_IN);
            if (has_clause && exhaustive != in_clause) {
                fail_here(self,
                          (exhaustive ? SV_LIT("expected 'in', not 'when'") : SV_LIT("expected 'when', not 'in'")));
                return NULL;
            }
            if (in_clause && !cond) {
                fail_here(self, SV_LIT("exhaustive case (case ... in) requires a case expression (case exp; in ..)"));
                return NULL;
            }
            exhaustive = in_clause;
            has_clause = true;
            {
                const CrLocation location = cr_location(self->lex.token);
                self->lex.slash_is_regex = true;
                cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
                if (failed(self))
                    return NULL;
                CrNodes when_conds = (CrNodes){0};

                const bool tuple_case = cond && (cond->kind == CRYSTAL_NODE_TupleLiteral);
                if (tuple_case) {
                    for (size_t item1 = 0; item1 < cond->exps.len; ++item1) {
                        CrNode *element = cond->exps.items[item1];
                        {
                            if (element->kind == CRYSTAL_NODE_Splat) {
                                fail_here(self, SV_LIT("splat is not allowed inside case expression"));
                                return NULL;
                            }
                        }
                    }
                }
                CrParseCaseContext context = (CrParseCaseContext){.parser = self,
                                                                  .cond = cond,
                                                                  .exhaustive = exhaustive,
                                                                  .conditions = &when_conds,
                                                                  .seen = &when_exps};
                static const CrystalWhenParseOps ops = {
                    parse_case_tuple_start,
                    parse_case_tuple,
                    parse_case_condition,
                    parse_case_end,
                };
                crystal_parse_when_conditions(&ops, &context, tuple_case, exhaustive);
                if (failed(self))
                    return NULL;

                CrNode *when_body = parse_expressions(self);
                if (failed(self))
                    return NULL;
                cr_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
                if (failed(self))
                    return NULL;
                CrNode *w = make(self, CRYSTAL_NODE_When);
                w->exps = when_conds;
                w->body = when_body ? when_body : nop(self);
                at_end(at(w, location), cr_end_loc(when_conds.items[when_conds.len - 1]));
                arena_push(self->lex.arena, &whens, (w));
            }
            continue;
        }
        if (value_is(self, CRYSTAL_KW_ELSE)) {
            if (exhaustive) {
                fail_here(self, SV_LIT("exhaustive case (case ... in) doesn't allow an 'else'"));
                return NULL;
            }
            cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_STATEMENT);
            if (failed(self))
                return NULL;
            a_else = parse_expressions(self);
            if (failed(self))
                return NULL;
            cr_skip(&self->lex, CRYSTAL_LEX_SKIP_STATEMENT);
            if (failed(self))
                return NULL;
            expect_keyword(self, CRYSTAL_KW_END);
            if (failed(self))
                return NULL;
        } else if (!value_is(self, CRYSTAL_KW_END)) {
            unexpected_token(self, SV_LIT("expecting when, else or end"), NULL);
            return NULL;
        }
        end_location = cr_token_end(&self->lex);
        cr_next(&self->lex);
        if (failed(self))
            return NULL;
        break;
    }
    bool is_exhaustive = exhaustive;

    CrNode *c = make(self, CRYSTAL_NODE_Case);
    c->cond = cond;
    c->exps = whens;
    c->else_ = a_else;
    c->exhaustive = is_exhaustive;
    for (size_t item2 = 0; item2 < c->exps.len; ++item2) {
        CrNode *w = c->exps.items[item2];
        w->exhaustive = c->exhaustive;
    }
    return at_end(c, end_location);
}
static void check_valid_exhaustive_expression(CrParser *self, CrNode *exp) {
    if (failed(self))
        return;
    const CrystalNodeKind receiver = exp->obj ? exp->obj->kind : CRYSTAL_NODE_Nop;
    if (crystal_valid_exhaustive_expression(exp->kind, receiver, sv_make(exp->name.ptr, exp->name.len),
                                            !(!exp->args.len) || exp->has_named_args || exp->block))
        return;
    fail_at(
        self,
        SV_LIT(
            "expression of exhaustive case (case ... in) must be a constant (like `IO::Memory`), a generic (like "
            "`Array(Int32)`), a bool literal (true or false), a nil literal (nil) or a question method (like `.red?`)"),
        cr_loc(exp));
    return;
}
static CrystalWhenNode when_node_read(const void *data) {
    CrNode node = (*((const CrNode *)data));
    CrystalWhenNode view = (CrystalWhenNode){0};
    view.kind = node.kind;
    switch (node.kind) {
    case CRYSTAL_NODE_BoolLiteral:
        view.flag = node.bool_value;
        break;
    case CRYSTAL_NODE_CharLiteral:
        view.detail = node.ch;
        break;
    case CRYSTAL_NODE_NumberLiteral:
        view.detail = ((unsigned)node.number_kind);
        view.text = node.value;
        break;
    case CRYSTAL_NODE_StringLiteral:
    case CRYSTAL_NODE_SymbolLiteral:
        view.text = sv_make(node.value.ptr, node.value.len);
        break;
    case CRYSTAL_NODE_Path:
        view.count = node.names.len;
        view.flag = node.global;
        break;
    case CRYSTAL_NODE_ArrayLiteral:
        view.left = node.of;
        view.right = node.name_node;
        view.count = node.exps.len;
        break;
    case CRYSTAL_NODE_TupleLiteral:
        view.count = node.exps.len;
        break;
    case CRYSTAL_NODE_RegexLiteral:
        view.left = node.value_node;
        view.detail = node.regex_options;
        break;
    case CRYSTAL_NODE_RangeLiteral:
        view.left = node.left;
        view.right = node.right;
        view.flag = node.exclusive;
        break;
    default:
        break;
    }
    return view;
}
static const void *when_node_element(const void *data, size_t index) {
    return ((const CrNode *)data)->exps.items[index];
}
static StrView when_node_name(const void *data, size_t index) {
    StrView name = ((const CrNode *)data)->names.items[index];
    return sv_make(name.ptr, name.len);
}
const CrystalWhenNodeOps when_node_ops = {
    when_node_read,
    when_node_element,
    when_node_name,
};
typedef struct {
    Str text;
} CrAddWhenExpMessage;
static void add_when_exp(CrParser *self, CrNodes *when_exps, CrNode *exp) {
    if (!crystal_when_constant(&when_node_ops, exp))
        return;
    for (size_t item1 = 0; item1 < when_exps->len; ++item1) {
        CrNode *w = when_exps->items[item1];
        {
            if (!crystal_when_equal(&when_node_ops, w, exp))
                continue;
            CrAddWhenExpMessage message = {0};
            crystal_render_duplicate_when(&message.text, &when_node_ops, exp);
            fail_at(self, cr_take(self->lex.arena, &message.text), cr_loc(exp));
            return;
        }
    }
    arena_push(self->lex.arena, when_exps, (exp));
}
static bool when_expression_end(CrParser *self) {
    self->lex.slash_is_regex = true;
    switch (crystal_when_separator(self->lex.token.type, tok_kw(self, CRYSTAL_KW_THEN))) {
    case CRYSTAL_WHEN_THEN:
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(self))
            return false;
        return true;
    case CRYSTAL_WHEN_COMMA:
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(self))
            return false;
        return false;
    case CRYSTAL_WHEN_NEWLINE:
        cr_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(self))
            return false;
        return true;
    case CRYSTAL_WHEN_SEMICOLON:
        cr_skip(&self->lex, CRYSTAL_LEX_SKIP_STATEMENT);
        if (failed(self))
            return false;
        return true;
    default:
        unexpected_token(self, SV_LIT("expecting ',', ';' or '\\n'"), NULL);
        return false;
    }
}
static CrNode *parse_when_expression(CrParser *self, CrNode *cond, bool single, bool exhaustive) {
    if (cond && self->lex.token.type == CRYSTAL_TOK_OP_PERIOD) {
        const CrLocation location = cr_location(self->lex.token);
        cr_next(&self->lex);
        if (failed(self))
            return NULL;
        CrNode *call = at(parse_var_or_call(self, false, true, (CrLocation){0}), location);
        if (failed(self))
            return NULL;
        switch (call->kind) {
        case CRYSTAL_NODE_Call:
        case CRYSTAL_NODE_RespondsTo:
        case CRYSTAL_NODE_IsA:
        case CRYSTAL_NODE_Cast:
        case CRYSTAL_NODE_NilableCast:
            call->obj = make(self, CRYSTAL_NODE_ImplicitObj);
            break;
        case CRYSTAL_NODE_Not:
            call->exp = make(self, CRYSTAL_NODE_ImplicitObj);
            break;
        default:
            fail_here(self, SV_LIT("BUG: expected Call, RespondsTo, IsA, Cast or NilableCast"));
            return NULL;
        }
        return call;
    }
    {
        const char *error = crystal_when_underscore_error(self->lex.token.type, single, exhaustive);
        if (error) {
            fail_here(self, sv_from_cstr(error));
            return NULL;
        }
    }
    return parse_op_assign_no_control(self, true, true);
}
static CrNode *parse_select(CrParser *self) {
    self->lex.slash_is_regex = true;
    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(self))
        return NULL;
    cr_skip(&self->lex, CRYSTAL_LEX_SKIP_STATEMENT);
    if (failed(self))
        return NULL;

    CrNodes whens = (CrNodes){0};
    CrNode *a_else = NULL;
    CrLocation end_location = (CrLocation){0};

    bool has_clause = false;
    bool exhaustive = false;
    for (;;) {
        if (value_is(self, CRYSTAL_KW_WHEN)) {
            bool in_clause = value_is(self, CRYSTAL_KW_IN);
            if (has_clause && exhaustive != in_clause) {
                fail_here(self,
                          (exhaustive ? SV_LIT("expected 'in', not 'when'") : SV_LIT("expected 'when', not 'in'")));
                return NULL;
            }

            exhaustive = in_clause;
            has_clause = true;
            {
                self->lex.slash_is_regex = true;
                cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
                if (failed(self))
                    return NULL;
                const CrLocation location = cr_location(self->lex.token);
                CrNode *condition = parse_op_assign_no_control(self, true, true);
                if (failed(self))
                    return NULL;
                if (!valid_select_when(self, condition)) {
                    fail_at(self, SV_LIT("invalid select when expression: must be an assignment or call"), location);
                    return NULL;
                }
                cr_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
                if (failed(self))
                    return NULL;
                if (!when_expression_end(self)) {
                    unexpected_token(self, SV_LIT("expecting then, ';' or newline"), NULL);
                    return NULL;
                }
                cr_skip(&self->lex, CRYSTAL_LEX_SKIP_STATEMENT);
                if (failed(self))
                    return NULL;
                CrNode *body = parse_expressions(self);
                if (failed(self))
                    return NULL;
                cr_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
                if (failed(self))
                    return NULL;
                CrNode *w = make(self, CRYSTAL_NODE_When);
                w->exps = nodes(self->lex.arena, (CrNode *[]){condition}, 1);
                w->body = body ? body : nop(self);
                at_end(at(w, location), cr_end_loc(condition));
                arena_push(self->lex.arena, &whens, (w));
            }
            continue;
        }
        if (value_is(self, CRYSTAL_KW_ELSE)) {
            if (!has_clause) {
                unexpected_token(self, SV_LIT("expecting when"), NULL);
                return NULL;
            }
            if (exhaustive) {
                fail_here(self, SV_LIT("exhaustive case (case ... in) doesn't allow an 'else'"));
                return NULL;
            }
            self->lex.slash_is_regex = true;
            cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_STATEMENT);
            if (failed(self))
                return NULL;
            a_else = parse_expressions(self);
            if (failed(self))
                return NULL;
            cr_skip(&self->lex, CRYSTAL_LEX_SKIP_STATEMENT);
            if (failed(self))
                return NULL;
            expect_keyword(self, CRYSTAL_KW_END);
            if (failed(self))
                return NULL;
        } else if (!value_is(self, CRYSTAL_KW_END) || !has_clause) {
            unexpected_token(self, SV_LIT("expecting when, else or end"), NULL);
            return NULL;
        }
        end_location = cr_token_end(&self->lex);
        cr_next(&self->lex);
        if (failed(self))
            return NULL;
        break;
    }

    CrNode *s = make(self, CRYSTAL_NODE_Select);
    s->exps = whens;
    s->else_ = a_else;
    return at_end(s, end_location);
}
static bool valid_select_when(CrParser *self, CrNode *node) {
    (void)self;
    const CrystalNodeKind value = (node->kind == CRYSTAL_NODE_Assign) ? node->value_node->kind : CRYSTAL_NODE_Nop;
    return crystal_valid_select_when(node->kind, value);
}
static CrNode *parse_include_or_extend(CrParser *self, CrystalNodeKind klass) {
    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(self))
        return NULL;
    CrNode *name = NULL;
    if (tok_kw(self, CRYSTAL_KW_SELF)) {
        name = at(make(self, CRYSTAL_NODE_Self), cr_location(self->lex.token));
        name->end_location = cr_token_end(&self->lex);
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return NULL;
    } else {
        name = parse_generic(self, false);
        if (failed(self))
            return NULL;
        cr_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return NULL;
    }
    CrNode *n = make(self, klass);
    n->name_node = name;
    return n;
}
static CrNode *parse_def(CrParser *self, bool is_abstract, const CrToken *doc_token) {
    bool has_doc = doc_token ? doc_token->has_doc : false;
    StrView doc = (doc_token ? doc_token->doc : SV_LIT(""));
    if (!has_doc) {
        has_doc = self->lex.token.has_doc;
        doc = self->lex.token.doc;
    }

    prepare_parse_def(self);
    if (true)
        push_scope(self, false);
    CrNode *a_def = parse_def_helper(self, is_abstract);
    if (failed(self))
        return NULL;
    if (true)
        --self->var_scopes.len;

    a_def->calls_super = self->calls_super;
    a_def->calls_initialize = self->calls_initialize;
    a_def->calls_previous_def = self->calls_previous_def;
    a_def->uses_block_arg = self->uses_block_arg;
    a_def->assigns_special_var = self->assigns_special_var;
    cr_assign_doc(a_def, has_doc, doc);
    self->calls_super = false;
    self->calls_initialize = false;
    self->calls_previous_def = false;
    self->uses_block_arg = false;
    self->assigns_special_var = false;
    self->has_block_arg_name = false;
    self->is_macro_def = false;
    return a_def;
}
static void prepare_parse_def(CrParser *self) {
    self->calls_super = false;
    self->calls_initialize = false;
    self->calls_previous_def = false;
    self->uses_block_arg = false;
    self->has_block_arg_name = false;
    self->assigns_special_var = false;
    self->is_macro_def = false;
}
static CrNode *parse_macro(CrParser *self) {
    bool has_doc = 0;
    const StrView doc = doc_or_empty(self, &has_doc);

    StrView name = consume_def_or_macro_name(self);
    if (failed(self))
        return NULL;

    if (true)
        push_scope(self, false);
    const CrLocation name_location = cr_location(self->lex.token);

    if (self->lex.token.type == CRYSTAL_TOK_CONST) {
        fail_here(self, SV_LIT("macro can't have a receiver"));
        return NULL;
    } else if (self->lex.token.type == CRYSTAL_TOK_IDENT) {
        check_valid_def_name(self);
        if (failed(self))
            return NULL;
        CrEquals pair_equals_sign = consume_def_equals_sign_skip_space(self);
        if (failed(self))
            return NULL;
        bool equals_sign = pair_equals_sign.first;
        CrLocation el = pair_equals_sign.second;
        (void)el;
        if (equals_sign)
            name = cr_concat(self->lex.arena, name, SV_LIT("="));
    } else {
        check_valid_def_op_name(self);
        if (failed(self))
            return NULL;
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return NULL;
    }

    CrNodes params = (CrNodes){0};
    int splat_index = -1;
    CrNode *double_splat = NULL;
    CrNode *block_param = NULL;

    switch (self->lex.token.type) {
    case CRYSTAL_TOK_OP_LPAREN:
        splat_index = parse_declared_parameters(self, &params, NULL, &double_splat, &block_param);
        if (failed(self))
            return NULL;
        check_declared_parameters(self, name, params, splat_index, double_splat, block_param, false);
        if (failed(self))
            return NULL;
        cr_next(&self->lex);
        if (failed(self))
            return NULL;
        break;
    case CRYSTAL_TOK_IDENT:
    case CRYSTAL_TOK_OP_STAR:
        if (tok_kw(self, CRYSTAL_KW_END)) {
            unexpected_token(self, SV_LIT("expected ';' or newline"), NULL);
            return NULL;
        }
        unexpected_token(self, SV_LIT("parentheses are mandatory for macro parameters"), NULL);
        return NULL;
    case CRYSTAL_TOK_OP_SEMICOLON:
    case CRYSTAL_TOK_NEWLINE:
        break;
    case CRYSTAL_TOK_OP_PERIOD:
        fail_here(self, SV_LIT("macro can't have a receiver"));
        return NULL;
    default:
        unexpected_token(self, SV_LIT(""), NULL);
        return NULL;
    }

    CrLocation end_location = (CrLocation){0};
    CrNode *body = NULL;
    if (tok_kw(self, CRYSTAL_KW_END)) {
        end_location = cr_token_end(&self->lex);
        body = new_expressions(self, (CrNodes){0});
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return NULL;
    } else {
        CrLocated r = parse_macro_body(self, name_location, cr_macro());
        if (failed(self))
            return NULL;
        body = r.first;
        end_location = r.second;
    }

    CrNode *node = make(self, CRYSTAL_NODE_Macro);
    node->name = name;
    node->args = params;
    node->body = body;
    node->block_arg = block_param;
    node->splat_index = splat_index;
    node->double_splat = double_splat;
    node->name_location = name_location;
    cr_assign_doc(node, has_doc, doc);
    node->end_location = end_location;
    set_visibility(self, node);
    CrNode *scope_result = node;
    if (true)
        --self->var_scopes.len;
    return scope_result;
}
typedef struct {
    CrParser *parser;
    CrLocation start;
    CrMacro state;
    CrNodes pieces;
} CrParseMacroBodyContext;
static bool parse_macro_body_begin(void *data) {
    if (failed(((CrParseMacroBodyContext *)data)->parser))
        return false;
    CrParseMacroBodyContext *c = ((CrParseMacroBodyContext *)data);
    CrParser *p = c->parser;
    const bool trim = check_macro_skip_whitespace(p);
    if (failed(((CrParseMacroBodyContext *)data)->parser))
        return false;
    p->lex.slash_is_regex = true;
    return trim;
}
static CrystalTokenKind parse_macro_body_advance(void *data, bool trim) {
    if (failed(((CrParseMacroBodyContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    CrParseMacroBodyContext *c = ((CrParseMacroBodyContext *)data);
    CrParser *p = c->parser;
    cr_next_macro(&p->lex, c->state, trim);
    if (failed(((CrParseMacroBodyContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    c->state = p->lex.token.macro_state;
    if (c->state.state.yields && p->block_arity < 0)
        p->block_arity = 0;
    return p->lex.token.type;
}
static void parse_macro_body_literal(void *data) {
    if (failed(((CrParseMacroBodyContext *)data)->parser))
        return;
    CrParseMacroBodyContext *c = ((CrParseMacroBodyContext *)data);
    CrParser *p = c->parser;
    CrNode *literal = make(p, CRYSTAL_NODE_MacroLiteral);
    literal->value = value_s(p);
    arena_push(p->lex.arena, &c->pieces, (at_end(at(literal, cr_location(p->lex.token)), cr_token_end(&p->lex))));
}
static bool parse_macro_body_expression(void *data) {
    if (failed(((CrParseMacroBodyContext *)data)->parser))
        return false;
    CrParseMacroBodyContext *c = ((CrParseMacroBodyContext *)data);
    CrParser *p = c->parser;
    const CrLocation location = cr_location(p->lex.token);
    CrNode *expression = make(p, CRYSTAL_NODE_MacroExpression);
    expression->exp = parse_macro_expression(p);
    if (failed(((CrParseMacroBodyContext *)data)->parser))
        return false;
    at(expression, location);
    check_macro_expression_end(p);
    if (failed(((CrParseMacroBodyContext *)data)->parser))
        return false;
    const bool trim = check_macro_skip_whitespace(p);
    if (failed(((CrParseMacroBodyContext *)data)->parser))
        return false;
    arena_push(p->lex.arena, &c->pieces, (at_end(expression, cr_token_end(&p->lex))));
    return trim;
}
static bool parse_macro_body_control(void *data, bool *trim) {
    if (failed(((CrParseMacroBodyContext *)data)->parser))
        return false;
    CrParseMacroBodyContext *c = ((CrParseMacroBodyContext *)data);
    CrParser *p = c->parser;
    CrNode *control = parse_macro_control(p, c->start, c->state);
    if (failed(((CrParseMacroBodyContext *)data)->parser))
        return false;
    if (!control)
        return false;
    cr_skip(&p->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(((CrParseMacroBodyContext *)data)->parser))
        return false;
    check(p, CRYSTAL_TOK_OP_PERCENT_RCURLY);
    if (failed(((CrParseMacroBodyContext *)data)->parser))
        return false;
    arena_push(p->lex.arena, &c->pieces, (control));
    (*trim) = check_macro_skip_whitespace(p);
    if (failed(((CrParseMacroBodyContext *)data)->parser))
        return false;
    return true;
}
static void parse_macro_body_variable(void *data) {
    if (failed(((CrParseMacroBodyContext *)data)->parser))
        return;
    CrParseMacroBodyContext *c = ((CrParseMacroBodyContext *)data);
    CrParser *p = c->parser;
    const StrView name = value_s(p);
    const CrLocation location = cr_location(p->lex.token);
    if (!(!name.len) && name.ptr[0] >= 'A' && name.ptr[0] <= 'Z') {
        warn(p, location, SV_LIT("macro fresh variables with constant names are deprecated"));
    }
    CrNode *variable = make(p, CRYSTAL_NODE_MacroVar);
    variable->name = name;
    if (p->lex.cursor.cur_ == '{') {
        if (cr_length(name) == 1) {
            warn(p, location, SV_LIT("single-letter macro fresh variables with indices are deprecated"));
        }
        variable->exps = parse_macro_var_exps(p);
        if (failed(((CrParseMacroBodyContext *)data)->parser))
            return;
        variable->has_exps = true;
    }
    arena_push(p->lex.arena, &c->pieces, (at_end(at(variable, location), cr_token_end(&p->lex))));
}
static void parse_macro_body_error(void *data, bool eof) {
    if (failed(((CrParseMacroBodyContext *)data)->parser))
        return;
    CrParseMacroBodyContext *c = ((CrParseMacroBodyContext *)data);
    if (eof) {
        fail_at(c->parser, SV_LIT("unterminated macro"), c->start);
        return;
    }
    unexpected_token(c->parser, SV_LIT(""), NULL);
    return;
}
static CrLocated parse_macro_body(CrParser *self, CrLocation start_location, CrMacro macro_state) {
    CrParseMacroBodyContext context =
        (CrParseMacroBodyContext){.parser = self, .start = start_location, .state = macro_state};
    static const CrystalMacroBodyParseOps ops = {
        parse_macro_body_begin,   parse_macro_body_advance,  parse_macro_body_literal, parse_macro_body_expression,
        parse_macro_body_control, parse_macro_body_variable, parse_macro_body_error,
    };
    const bool closed = crystal_parse_macro_body(&ops, &context);
    if (failed(self))
        return (CrLocated){0};
    CrLocation end_location = (CrLocation){0};
    if (closed) {
        end_location = cr_token_end(&self->lex);
        cr_next(&self->lex);
        if (failed(self))
            return (CrLocated){0};
    }
    CrNode *body = (!context.pieces.len) ? new_expressions(self, (CrNodes){0}) : expressions_from(self, context.pieces);
    return (CrLocated){body, end_location};
}
typedef struct {
    CrParser *parser;
    CrNodes expressions;
} CrParseMacroVarExpsContext;
static CrystalTokenKind parse_macro_var_exps_token(void *data) {
    if (failed(((CrParseMacroVarExpsContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    return ((CrParseMacroVarExpsContext *)data)->parser->lex.token.type;
}
static void parse_macro_var_exps_advance(void *data) {
    if (failed(((CrParseMacroVarExpsContext *)data)->parser))
        return;
    cr_next_skip(&((CrParseMacroVarExpsContext *)data)->parser->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(((CrParseMacroVarExpsContext *)data)->parser))
        return;
}
static void parse_macro_var_exps_element(void *data) {
    if (failed(((CrParseMacroVarExpsContext *)data)->parser))
        return;
    CrParseMacroVarExpsContext *c = ((CrParseMacroVarExpsContext *)data);
    arena_push(c->parser->lex.arena, &c->expressions, (parse_expression_inside_macro(c->parser)));
    if (failed(((CrParseMacroVarExpsContext *)data)->parser))
        return;
    cr_skip(&c->parser->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(((CrParseMacroVarExpsContext *)data)->parser))
        return;
}
static CrNodes parse_macro_var_exps(CrParser *self) {
    cr_next(&self->lex);
    if (failed(self))
        return (CrNodes){0}; // '{'
    cr_next(&self->lex);
    if (failed(self))
        return (CrNodes){0};
    CrParseMacroVarExpsContext context = (CrParseMacroVarExpsContext){.parser = self};
    static const CrystalCommaListParseOps ops = {
        parse_macro_var_exps_token,
        parse_macro_var_exps_advance,
        parse_macro_var_exps_element,
    };
    crystal_parse_comma_list(&ops, &context, CRYSTAL_TOK_OP_RCURLY, true);
    if (failed(self))
        return (CrNodes){0};
    if (self->lex.token.type != CRYSTAL_TOK_OP_RCURLY) {
        unexpected_token(self, SV_LIT("expecting \",\" or \"}\""), NULL);
        return (CrNodes){0};
    }
    return context.expressions;
}
static bool check_macro_skip_whitespace(CrParser *self) {
    const uint32_t p = cr_peek(&self->lex);
    if (crystal_macro_trim_marker(self->lex.cursor.cur_, p)) {
        cr_next_char(&self->lex);
        if (failed(self))
            return false;
        return true;
    }
    return false;
}
static CrNode *parse_percent_macro_expression(CrParser *self) {
    if (self->in_macro_expression) {
        fail_token(self, SV_LIT("can't nest macro expressions"), self->lex.token, 0);
        return NULL;
    }
    self->lex.slash_is_regex = true;
    const CrLocation location = cr_location(self->lex.token);
    CrNode *macro_exp = parse_macro_expression(self);
    if (failed(self))
        return NULL;
    check_macro_expression_end(self);
    if (failed(self))
        return NULL;
    const CrLocation end_location = cr_token_end(&self->lex);
    cr_next(&self->lex);
    if (failed(self))
        return NULL;
    CrNode *e = make(self, CRYSTAL_NODE_MacroExpression);
    e->exp = macro_exp;
    return at_end(at(e, location), end_location);
}
static CrNode *parse_macro_expression(CrParser *self) {
    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(self))
        return NULL;
    return parse_expression_inside_macro(self);
}
static void check_macro_expression_end(CrParser *self) {
    if (self->lex.token.type == CRYSTAL_TOK_OP_COMMA) {
        fail_here(
            self,
            SV_LIT(
                "expecting token ',', not '}'\n\nIf you are nesting tuples or hashes you must write them like this:\n\n"
                "    { {x, y}, {z, w} } # Note the space after the first curly brace\n\nbecause {{...}} is parsed as a "
                "macro expression."));
        return;
    }
    check(self, CRYSTAL_TOK_OP_RCURLY);
    if (failed(self))
        return;
    cr_next(&self->lex);
    if (failed(self))
        return;
    check(self, CRYSTAL_TOK_OP_RCURLY);
    if (failed(self))
        return;
}
static CrNode *parse_percent_macro_control(CrParser *self) {
    if (self->in_macro_expression) {
        fail_token(self, SV_LIT("can't nest macro expressions"), self->lex.token, 0);
        return NULL;
    }
    CrNode *macro_control = parse_macro_control(self, cr_location(self->lex.token), cr_macro());
    if (failed(self))
        return NULL;
    if (macro_control) {
        cr_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(self))
            return NULL;
        check(self, CRYSTAL_TOK_OP_PERCENT_RCURLY);
        if (failed(self))
            return NULL;
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return NULL;
        return macro_control;
    }
    unexpected_token_in_atomic(self);
    return NULL;
}
typedef struct {
    CrParser *parser;
    CrNodes vars;
} CrParseMacroControlContext;
static CrystalTokenKind parse_macro_control_token(void *data) {
    if (failed(((CrParseMacroControlContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    return ((CrParseMacroControlContext *)data)->parser->lex.token.type;
}
static void parse_macro_control_advance(void *data) {
    if (failed(((CrParseMacroControlContext *)data)->parser))
        return;
    cr_next_skip(&((CrParseMacroControlContext *)data)->parser->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(((CrParseMacroControlContext *)data)->parser))
        return;
}
static void parse_macro_control_element(void *data) {
    if (failed(((CrParseMacroControlContext *)data)->parser))
        return;
    CrParseMacroControlContext *c = ((CrParseMacroControlContext *)data);
    CrParser *p = c->parser;
    StrView var = SV_LIT("");
    if (p->lex.token.type == CRYSTAL_TOK_UNDERSCORE)
        var = SV_LIT("_");
    else if (p->lex.token.type == CRYSTAL_TOK_IDENT)
        var = value_s(p);
    else {
        unexpected_token(p, SV_LIT("expecting ident or underscore"), NULL);
        return;
    }
    arena_push(p->lex.arena, &c->vars,
               (at_end(at(var_node(p, var), cr_location(p->lex.token)), cr_token_end(&p->lex))));
    cr_next_skip(&p->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(((CrParseMacroControlContext *)data)->parser))
        return;
}
static CrNode *parse_macro_control(CrParser *self, CrLocation start_location, CrMacro macro_state) {
    const CrLocation location = cr_location(self->lex.token);
    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(self))
        return NULL;

    const CrystalKeyword keyword =
        self->lex.token.vkind == CR_KEYWORD ? self->lex.token.kw : ((CrystalKeyword)CRYSTAL_KW_None);
    switch (crystal_macro_control(keyword)) {
    case CRYSTAL_MACRO_CONTROL_FOR: {
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return NULL;
        CrParseMacroControlContext context = (CrParseMacroControlContext){.parser = self};
        static const CrystalCommaListParseOps ops = {
            parse_macro_control_token,
            parse_macro_control_advance,
            parse_macro_control_element,
        };
        crystal_parse_comma_list(&ops, &context, CRYSTAL_TOK_IDENT, false);
        if (failed(self))
            return NULL;
        expect_keyword(self, CRYSTAL_KW_IN);
        if (failed(self))
            return NULL;
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return NULL;
        CrNode *exp = parse_expression_inside_macro(self);
        if (failed(self))
            return NULL;
        CrNode *body = parse_nested_macro_body(self, start_location, macro_state);
        if (failed(self))
            return NULL;
        CrNode *f = make(self, CRYSTAL_NODE_MacroFor);
        f->exps = context.vars;
        f->exp = exp;
        f->body = body;
        return at_end(f, cr_token_end(&self->lex));
    }
    case CRYSTAL_MACRO_CONTROL_IF:
        return at(parse_macro_if(self, start_location, macro_state, true, false), location);
    case CRYSTAL_MACRO_CONTROL_UNLESS:
        return at(parse_macro_if(self, start_location, macro_state, true, true), location);
    case CRYSTAL_MACRO_CONTROL_BEGIN: {
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return NULL;
        CrNode *body = parse_nested_macro_body(self, start_location, macro_state);
        if (failed(self))
            return NULL;
        CrNode *mi = make(self, CRYSTAL_NODE_MacroIf);
        CrNode *t = make(self, CRYSTAL_NODE_BoolLiteral);
        t->bool_value = true;
        mi->cond = t;
        mi->then_ = body ? body : nop(self);
        mi->else_ = nop(self);
        return at_end(at(mi, location), cr_token_end(&self->lex));
    }
    case CRYSTAL_MACRO_CONTROL_STOP:
        return NULL;
    case CRYSTAL_MACRO_CONTROL_VERBATIM: {
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return NULL;
        if (!tok_kw(self, CRYSTAL_KW_DO)) {
            unexpected_token(self, SV_LIT("expecting 'do'"), NULL);
            return NULL;
        }
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return NULL;
        CrNode *body = parse_nested_macro_body(self, start_location, macro_state);
        if (failed(self))
            return NULL;
        return at_end(unary(self, CRYSTAL_NODE_MacroVerbatim, body), cr_token_end(&self->lex));
    }
    case CRYSTAL_MACRO_CONTROL_EXPRESSION:
        break;
    }

    self->in_macro_expression = true;
    CrNode *exps = parse_expressions(self);
    if (failed(self))
        return NULL;
    self->in_macro_expression = false;
    CrNode *e = make(self, CRYSTAL_NODE_MacroExpression);
    e->exp = exps;
    e->output = false;
    return at_end(at(e, location), cr_token_end(&self->lex));
}
static CrNode *parse_nested_macro_body(CrParser *self, CrLocation start_location, CrMacro state) {
    check(self, CRYSTAL_TOK_OP_PERCENT_RCURLY);
    if (failed(self))
        return NULL;
    ++state.state.control_nest;
    CrNode *body = parse_macro_body(self, start_location, state).first;
    if (failed(self))
        return NULL;
    expect_keyword(self, CRYSTAL_KW_END);
    if (failed(self))
        return NULL;
    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(self))
        return NULL;
    check(self, CRYSTAL_TOK_OP_PERCENT_RCURLY);
    if (failed(self))
        return NULL;
    return body;
}
typedef struct {
    CrParser *parser;
    CrLocation start;
    CrLocation location;
    CrMacro state;
    bool is_unless;
    CrNode *condition;
    CrNode *then_body;
    CrNode *else_body;
} CrParseMacroIfContext;
static CrystalTokenKind parse_macro_if_condition(void *data) {
    if (failed(((CrParseMacroIfContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    CrParseMacroIfContext *c = ((CrParseMacroIfContext *)data);
    CrParser *p = c->parser;
    cr_next_skip(&p->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(((CrParseMacroIfContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    p->in_macro_expression = true;
    c->condition = parse_op_assign(p, true, true);
    if (failed(((CrParseMacroIfContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    p->in_macro_expression = false;
    return p->lex.token.type;
}
static void *parse_macro_if_inline_expression(void *data) {
    if (failed(((CrParseMacroIfContext *)data)->parser))
        return NULL;
    CrParseMacroIfContext *c = ((CrParseMacroIfContext *)data);
    CrParser *p = c->parser;
    p->in_macro_expression = true;
    CrNode *branch = c->is_unless ? parse_unless_after_condition(p, c->condition, c->location)
                                  : parse_if_after_condition(p, c->condition, c->location, true);
    if (failed(((CrParseMacroIfContext *)data)->parser))
        return NULL;
    cr_skip(&p->lex, CRYSTAL_LEX_SKIP_STATEMENT);
    if (failed(((CrParseMacroIfContext *)data)->parser))
        return NULL;
    CrNode *expressions = parse_expressions(p);
    if (failed(((CrParseMacroIfContext *)data)->parser))
        return NULL;
    p->in_macro_expression = false;
    check(p, CRYSTAL_TOK_OP_PERCENT_RCURLY);
    if (failed(((CrParseMacroIfContext *)data)->parser))
        return NULL;
    CrNode *expression = make(p, CRYSTAL_NODE_MacroExpression);
    expression->exp = concat_expressions(p, branch, expressions);
    expression->output = false;
    return at_end(expression, cr_token_end(&p->lex));
}
static CrystalKeyword parse_macro_if_then_body(void *data) {
    if (failed(((CrParseMacroIfContext *)data)->parser))
        return 0;
    CrParseMacroIfContext *c = ((CrParseMacroIfContext *)data);
    CrParser *p = c->parser;
    check(p, CRYSTAL_TOK_OP_PERCENT_RCURLY);
    if (failed(((CrParseMacroIfContext *)data)->parser))
        return 0;
    CrMacro nested = c->state;
    ++nested.state.control_nest;
    c->then_body = parse_macro_body(p, c->start, nested).first;
    if (failed(((CrParseMacroIfContext *)data)->parser))
        return 0;
    return p->lex.token.vkind == CR_KEYWORD ? p->lex.token.kw : CRYSTAL_KW_None;
}
static void parse_macro_if_else_body(void *data, bool elsif) {
    if (failed(((CrParseMacroIfContext *)data)->parser))
        return;
    CrParseMacroIfContext *c = ((CrParseMacroIfContext *)data);
    CrParser *p = c->parser;
    if (elsif) {
        const CrLocation location = cr_location(p->lex.token);
        c->else_body = at(parse_macro_if(p, c->start, c->state, false, false), location);
        if (failed(((CrParseMacroIfContext *)data)->parser))
            return;
    } else {
        cr_next_skip(&p->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(((CrParseMacroIfContext *)data)->parser))
            return;
        check(p, CRYSTAL_TOK_OP_PERCENT_RCURLY);
        if (failed(((CrParseMacroIfContext *)data)->parser))
            return;
        CrMacro nested = c->state;
        ++nested.state.control_nest;
        c->else_body = parse_macro_body(p, c->start, nested).first;
        if (failed(((CrParseMacroIfContext *)data)->parser))
            return;
    }
}
static void parse_macro_if_finish(void *data, bool check_keyword) {
    if (failed(((CrParseMacroIfContext *)data)->parser))
        return;
    CrParser *p = ((CrParseMacroIfContext *)data)->parser;
    if (check_keyword) {
        expect_keyword(p, CRYSTAL_KW_END);
        if (failed(((CrParseMacroIfContext *)data)->parser))
            return;
    }
    cr_next_skip(&p->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(((CrParseMacroIfContext *)data)->parser))
        return;
    check(p, CRYSTAL_TOK_OP_PERCENT_RCURLY);
    if (failed(((CrParseMacroIfContext *)data)->parser))
        return;
}
static void *parse_macro_if_result(void *data) {
    if (failed(((CrParseMacroIfContext *)data)->parser))
        return NULL;
    CrParseMacroIfContext *c = ((CrParseMacroIfContext *)data);
    CrParser *p = c->parser;
    if (c->is_unless) {
        CrNode *swap = c->then_body;
        c->then_body = c->else_body;
        c->else_body = swap;
    };
    CrNode *branch = make(p, CRYSTAL_NODE_MacroIf);
    branch->cond = c->condition;
    branch->then_ = c->then_body ? c->then_body : nop(p);
    branch->else_ = c->else_body ? c->else_body : nop(p);
    branch->is_unless = c->is_unless;
    return at_end(branch, cr_token_end(&p->lex));
}
static void parse_macro_if_error(void *data) {
    if (failed(((CrParseMacroIfContext *)data)->parser))
        return;
    unexpected_token(((CrParseMacroIfContext *)data)->parser, SV_LIT(""), NULL);
    return;
}
static CrNode *parse_macro_if(CrParser *self, CrLocation start_location, CrMacro macro_state, bool check_end,
                              bool is_unless) {
    CrParseMacroIfContext context = (CrParseMacroIfContext){.parser = self,
                                                            .start = start_location,
                                                            .location = cr_location(self->lex.token),
                                                            .state = macro_state,
                                                            .is_unless = is_unless};
    static const CrystalMacroIfParseOps ops = {
        parse_macro_if_condition, parse_macro_if_inline_expression,
        parse_macro_if_then_body, parse_macro_if_else_body,
        parse_macro_if_finish,    parse_macro_if_result,
        parse_macro_if_error,
    };
    return ((CrNode *)crystal_parse_macro_if(&ops, &context, check_end, is_unless));
}
static CrNode *parse_expression_inside_macro(CrParser *self) {
    self->in_macro_expression = true;
    const CrystalNodeKind splat = crystal_macro_splat(self->lex.token.type);
    if (splat != CRYSTAL_NODE_Nop) {
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return NULL;
    }
    CrNode *exp = parse_expression(self);
    if (failed(self))
        return NULL;
    if (splat != CRYSTAL_NODE_Nop)
        exp = at_node(unary(self, splat, exp), exp);
    cr_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(self))
        return NULL;
    self->in_macro_expression = false;
    return exp;
}
const CrTokens kDefOrMacroCheck2 = (CrTokens){(CrystalTokenKind[]){CRYSTAL_TOK_OP_LT_LT,
                                                                   CRYSTAL_TOK_OP_LT,
                                                                   CRYSTAL_TOK_OP_LT_EQ,
                                                                   CRYSTAL_TOK_OP_EQ_EQ,
                                                                   CRYSTAL_TOK_OP_EQ_EQ_EQ,
                                                                   CRYSTAL_TOK_OP_BANG_EQ,
                                                                   CRYSTAL_TOK_OP_EQ_TILDE,
                                                                   CRYSTAL_TOK_OP_BANG_TILDE,
                                                                   CRYSTAL_TOK_OP_GT_GT,
                                                                   CRYSTAL_TOK_OP_GT,
                                                                   CRYSTAL_TOK_OP_GT_EQ,
                                                                   CRYSTAL_TOK_OP_PLUS,
                                                                   CRYSTAL_TOK_OP_MINUS,
                                                                   CRYSTAL_TOK_OP_STAR,
                                                                   CRYSTAL_TOK_OP_SLASH,
                                                                   CRYSTAL_TOK_OP_SLASH_SLASH,
                                                                   CRYSTAL_TOK_OP_BANG,
                                                                   CRYSTAL_TOK_OP_TILDE,
                                                                   CRYSTAL_TOK_OP_PERCENT,
                                                                   CRYSTAL_TOK_OP_AMP,
                                                                   CRYSTAL_TOK_OP_BAR,
                                                                   CRYSTAL_TOK_OP_CARET,
                                                                   CRYSTAL_TOK_OP_STAR_STAR,
                                                                   CRYSTAL_TOK_OP_LSQUARE_RSQUARE,
                                                                   CRYSTAL_TOK_OP_LSQUARE_RSQUARE_EQ,
                                                                   CRYSTAL_TOK_OP_LSQUARE_RSQUARE_QUESTION,
                                                                   CRYSTAL_TOK_OP_LT_EQ_GT,
                                                                   CRYSTAL_TOK_OP_AMP_PLUS,
                                                                   CRYSTAL_TOK_OP_AMP_MINUS,
                                                                   CRYSTAL_TOK_OP_AMP_STAR,
                                                                   CRYSTAL_TOK_OP_AMP_STAR_STAR},
                                              31};
const CrTokens kDefOrMacroCheck1 = (CrTokens){(CrystalTokenKind[]){CRYSTAL_TOK_IDENT,
                                                                   CRYSTAL_TOK_CONST,
                                                                   CRYSTAL_TOK_OP_GRAVE,
                                                                   CRYSTAL_TOK_OP_LT_LT,
                                                                   CRYSTAL_TOK_OP_LT,
                                                                   CRYSTAL_TOK_OP_LT_EQ,
                                                                   CRYSTAL_TOK_OP_EQ_EQ,
                                                                   CRYSTAL_TOK_OP_EQ_EQ_EQ,
                                                                   CRYSTAL_TOK_OP_BANG_EQ,
                                                                   CRYSTAL_TOK_OP_EQ_TILDE,
                                                                   CRYSTAL_TOK_OP_BANG_TILDE,
                                                                   CRYSTAL_TOK_OP_GT_GT,
                                                                   CRYSTAL_TOK_OP_GT,
                                                                   CRYSTAL_TOK_OP_GT_EQ,
                                                                   CRYSTAL_TOK_OP_PLUS,
                                                                   CRYSTAL_TOK_OP_MINUS,
                                                                   CRYSTAL_TOK_OP_STAR,
                                                                   CRYSTAL_TOK_OP_SLASH,
                                                                   CRYSTAL_TOK_OP_SLASH_SLASH,
                                                                   CRYSTAL_TOK_OP_BANG,
                                                                   CRYSTAL_TOK_OP_TILDE,
                                                                   CRYSTAL_TOK_OP_PERCENT,
                                                                   CRYSTAL_TOK_OP_AMP,
                                                                   CRYSTAL_TOK_OP_BAR,
                                                                   CRYSTAL_TOK_OP_CARET,
                                                                   CRYSTAL_TOK_OP_STAR_STAR,
                                                                   CRYSTAL_TOK_OP_LSQUARE_RSQUARE,
                                                                   CRYSTAL_TOK_OP_LSQUARE_RSQUARE_EQ,
                                                                   CRYSTAL_TOK_OP_LSQUARE_RSQUARE_QUESTION,
                                                                   CRYSTAL_TOK_OP_LT_EQ_GT,
                                                                   CRYSTAL_TOK_OP_AMP_PLUS,
                                                                   CRYSTAL_TOK_OP_AMP_MINUS,
                                                                   CRYSTAL_TOK_OP_AMP_STAR,
                                                                   CRYSTAL_TOK_OP_AMP_STAR_STAR},
                                              34};
typedef struct {
    CrParser *parser;
    bool last_was_space;
    CrLocation *end;
    CrNodes extra_assigns;
    CrNode *return_type;
    CrNode *body;
    bool has_free_vars;
    CrStrings free_vars;
} CrParseDefHelperTail;
static CrystalTokenKind parse_def_helper_token(void *data) {
    if (failed(((CrParseDefHelperTail *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    return ((CrParseDefHelperTail *)data)->parser->lex.token.type;
}
static void parse_def_helper_return_type(void *data) {
    if (failed(((CrParseDefHelperTail *)data)->parser))
        return;
    CrParseDefHelperTail *c = ((CrParseDefHelperTail *)data);
    CrParser *p = c->parser;
    if (!c->last_was_space) {
        warn(p, cr_location(p->lex.token),
             SV_LIT("space required before colon in return type restriction (run `crystal tool format` to fix this)"));
    }
    cr_next_skip(&p->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(((CrParseDefHelperTail *)data)->parser))
        return;
    c->return_type = parse_bare_proc_type(p);
    if (failed(((CrParseDefHelperTail *)data)->parser))
        return;
    (*c->end) = cr_end_loc(c->return_type);
}
static bool parse_def_helper_after_space_forall(void *data) {
    if (failed(((CrParseDefHelperTail *)data)->parser))
        return false;
    CrParser *p = ((CrParseDefHelperTail *)data)->parser;
    cr_skip(&p->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(((CrParseDefHelperTail *)data)->parser))
        return false;
    return p->lex.token.type == CRYSTAL_TOK_IDENT && value_is_str(p, "forall");
}
static void parse_def_helper_free_vars(void *data) {
    if (failed(((CrParseDefHelperTail *)data)->parser))
        return;
    CrParseDefHelperTail *c = ((CrParseDefHelperTail *)data);
    cr_next_skip(&c->parser->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(((CrParseDefHelperTail *)data)->parser))
        return;
    c->free_vars = parse_def_free_vars(c->parser);
    if (failed(((CrParseDefHelperTail *)data)->parser))
        return;
    c->has_free_vars = true;
}
static bool parse_def_helper_start_body(void *data) {
    if (failed(((CrParseDefHelperTail *)data)->parser))
        return false;
    CrParseDefHelperTail *c = ((CrParseDefHelperTail *)data);
    CrParser *p = c->parser;
    p->lex.slash_is_regex = true;
    cr_skip(&p->lex, CRYSTAL_LEX_SKIP_STATEMENT);
    if (failed(((CrParseDefHelperTail *)data)->parser))
        return false;
    (*c->end) = cr_token_end(&p->lex);
    return tok_kw(p, CRYSTAL_KW_END);
}
static void parse_def_helper_body(void *data, bool empty) {
    if (failed(((CrParseDefHelperTail *)data)->parser))
        return;
    CrParseDefHelperTail *c = ((CrParseDefHelperTail *)data);
    CrParser *p = c->parser;
    if (empty) {
        c->body = at(expressions_from(p, c->extra_assigns), cr_location(p->lex.token));
        cr_next_skip(&p->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(((CrParseDefHelperTail *)data)->parser))
            return;
        return;
    }
    CrNode *body = parse_expressions(p);
    if (failed(((CrParseDefHelperTail *)data)->parser))
        return;
    if (!(!c->extra_assigns.len)) {
        CrNodes exps = c->extra_assigns;
        if (body->kind == CRYSTAL_NODE_Expressions) {
            append_nodes(p->lex.arena, &exps, body->exps);
        } else {
            arena_push(p->lex.arena, &exps, (body));
        }
        body = at_node(expressions_from(p, exps), body);
    }
    const CrLocated handled = parse_exception_handler(p, body, true, (CrLocation){0});
    if (failed(((CrParseDefHelperTail *)data)->parser))
        return;
    c->body = handled.first;
    (*c->end) = handled.second;
}
static CrNode *parse_def_helper(CrParser *self, bool is_abstract) {
    self->lex.doc_enabled = false;
    self->def_nest++;
    self->stop_on_do = false;

    cr_next(&self->lex);
    if (failed(self))
        return NULL;
    consume_def_or_macro_name(self);
    if (failed(self))
        return NULL;

    CrNode *receiver = NULL;
    self->block_arity = -1;
    CrLocation name_location = cr_location(self->lex.token);
    const CrLocation receiver_location = cr_location(self->lex.token);
    CrLocation end_location = cr_token_end(&self->lex);
    StrView name = SV_LIT("");
    bool has_name = false;
    bool last_was_space = false;

    if (self->lex.token.type == CRYSTAL_TOK_CONST) {
        receiver = parse_path(self);
        if (failed(self))
            return NULL;
        cr_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return NULL;
        last_was_space = false;
    } else if (self->lex.token.type == CRYSTAL_TOK_IDENT) {
        check_valid_def_name(self);
        if (failed(self))
            return NULL;
        name = value_s(self);
        has_name = true;
        CrEquals pair_equals_sign = consume_def_equals_sign(self);
        if (failed(self))
            return NULL;
        bool equals_sign = pair_equals_sign.first;
        CrLocation el = pair_equals_sign.second;
        (void)el;
        if (equals_sign)
            name = cr_concat(self->lex.arena, name, SV_LIT("="));
        last_was_space = self->lex.token.type == CRYSTAL_TOK_SPACE;
        cr_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return NULL;
    } else {
        check_valid_def_op_name(self);
        if (failed(self))
            return NULL;
        name = sv_from_cstr(crystal_token_name(self->lex.token.type));
        has_name = true;
        cr_next(&self->lex);
        if (failed(self))
            return NULL;
        last_was_space = self->lex.token.type == CRYSTAL_TOK_SPACE;
        cr_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return NULL;
    }

    CrNodes params = (CrNodes){0};
    CrNodes extra_assigns = (CrNodes){0};

    if (self->lex.token.type == CRYSTAL_TOK_OP_PERIOD) {
        if (!receiver) {
            if (has_name) {
                receiver = at_end(at(var_node(self, name), receiver_location), end_location);
            } else {
                fail_here(self, SV_LIT("shouldn't reach this line"));
                return NULL;
            }
        }
        consume_def_or_macro_name(self);
        if (failed(self))
            return NULL;
        if (self->lex.token.type == CRYSTAL_TOK_IDENT) {
            check_valid_def_name(self);
            if (failed(self))
                return NULL;
            name = value_s(self);
            name_location = cr_location(self->lex.token);
            CrEquals pair_equals_sign = consume_def_equals_sign(self);
            if (failed(self))
                return NULL;
            bool equals_sign = pair_equals_sign.first;
            CrLocation el = pair_equals_sign.second;
            (void)el;
            if (equals_sign)
                name = cr_concat(self->lex.arena, name, SV_LIT("="));
            last_was_space = self->lex.token.type == CRYSTAL_TOK_SPACE;
            cr_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
            if (failed(self))
                return NULL;
        } else {
            check_any(self, kDefOrMacroCheck2);
            if (failed(self))
                return NULL;
            check_valid_def_op_name(self);
            if (failed(self))
                return NULL;
            name = sv_from_cstr(crystal_token_name(self->lex.token.type));
            name_location = cr_location(self->lex.token);
            cr_next(&self->lex);
            if (failed(self))
                return NULL;
            last_was_space = self->lex.token.type == CRYSTAL_TOK_SPACE;
            cr_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
            if (failed(self))
                return NULL;
        }
    } else {
        if (receiver) {
            unexpected_token(self, SV_LIT(""), NULL);
            return NULL;
        } else if (!has_name) {
            fail_here(self, SV_LIT("shouldn't reach this line"));
            return NULL;
        }
    }

    int splat_index = -1;
    CrNode *double_splat = NULL;
    CrNode *block_param = NULL;

    switch (self->lex.token.type) {
    case CRYSTAL_TOK_OP_LPAREN: {
        splat_index = parse_declared_parameters(self, &params, &extra_assigns, &double_splat, &block_param);
        if (failed(self))
            return NULL;

        end_location = cr_token_end(&self->lex);

        check_declared_parameters(self, name, params, splat_index, double_splat, block_param, true);
        if (failed(self))
            return NULL;

        cr_next(&self->lex);
        if (failed(self))
            return NULL;
        last_was_space = self->lex.token.type == CRYSTAL_TOK_SPACE;
        cr_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return NULL;
        if (self->lex.token.type == CRYSTAL_TOK_SYMBOL) {
            fail_token(self, SV_LIT("a space is mandatory between ':' and return type"), self->lex.token, 0);
            return NULL;
        }
        break;
    }
    case CRYSTAL_TOK_IDENT:
    case CRYSTAL_TOK_INSTANCE_VAR:
    case CRYSTAL_TOK_CLASS_VAR:
    case CRYSTAL_TOK_OP_STAR:
    case CRYSTAL_TOK_OP_STAR_STAR:
        if (tok_kw(self, CRYSTAL_KW_END)) {
            unexpected_token(self, SV_LIT("expected \";\" or newline"), NULL);
            return NULL;
        }
        unexpected_token(self, SV_LIT("parentheses are mandatory for def parameters"), NULL);
        return NULL;
    case CRYSTAL_TOK_OP_SEMICOLON:
    case CRYSTAL_TOK_NEWLINE:
    case CRYSTAL_TOK_OP_COLON:
        break;
    case CRYSTAL_TOK_OP_AMP:
        unexpected_token(self, SV_LIT("parentheses are mandatory for def parameters"), NULL);
        return NULL;
    case CRYSTAL_TOK_SYMBOL:
        fail_token(self, SV_LIT("a space is mandatory between ':' and return type"), self->lex.token, 0);
        return NULL;
    default:
        if (!(is_abstract && self->lex.token.type == CRYSTAL_TOK_EOF_)) {
            unexpected_token(self, SV_LIT(""), NULL);
            return NULL;
        }
    }

    CrParseDefHelperTail tail = (CrParseDefHelperTail){
        .parser = self, .last_was_space = last_was_space, .end = &end_location, .extra_assigns = extra_assigns};
    static const CrystalMethodTailParseOps ops = {
        parse_def_helper_token,     parse_def_helper_return_type, parse_def_helper_after_space_forall,
        parse_def_helper_free_vars, parse_def_helper_start_body,  parse_def_helper_body,
    };
    crystal_parse_method_tail(&ops, &tail, is_abstract);
    if (failed(self))
        return NULL;
    if (is_abstract)
        tail.body = nop(self);

    self->def_nest--;
    self->lex.doc_enabled = self->wants_doc;

    CrNode *node = make(self, CRYSTAL_NODE_Def);
    node->name = name;
    node->args = params;
    node->body = tail.body ? tail.body : nop(self);
    node->receiver = receiver;
    node->block_arg = block_param;
    node->return_type = tail.return_type;
    node->macro_def = self->is_macro_def;
    node->block_arity = self->block_arity;
    node->is_abstract = is_abstract;
    node->splat_index = splat_index;
    node->double_splat = double_splat;
    if (tail.has_free_vars) {
        node->names = tail.free_vars;
        node->has_names = true;
    }
    node->name_location = name_location;
    set_visibility(self, node);
    node->end_location = end_location;
    return node;
}
static void check_valid_def_name(CrParser *self) {
    if (special_receiver_method(self, false) != CRYSTAL_SPECIAL_METHOD_NONE) {
        fail_token(self,
                   cr_concat(self->lex.arena, cr_concat(self->lex.arena, SV_LIT("'"), value_s(self)),
                             SV_LIT("' is a pseudo-method and can't be redefined")),
                   self->lex.token, 0);
        return;
    }
}
static void check_valid_def_op_name(CrParser *self) {
    if (self->lex.token.type == CRYSTAL_TOK_OP_BANG) {
        fail_token(self, SV_LIT("'!' is a pseudo-method and can't be redefined"), self->lex.token, 0);
        return;
    }
}
typedef struct {
    CrParser *parser;
    StrView current;
    StrList names;
} CrParseDefFreeVarsContext;
static StrView parse_def_free_vars_name(void *data) {
    if (failed(((CrParseDefFreeVarsContext *)data)->parser))
        return (StrView){0};
    CrParseDefFreeVarsContext *c = ((CrParseDefFreeVarsContext *)data);
    c->current = check_const(c->parser);
    if (failed(((CrParseDefFreeVarsContext *)data)->parser))
        return (StrView){0};
    return sv_make(c->current.ptr, c->current.len);
}
static CrystalTokenKind parse_def_free_vars_advance(void *data) {
    if (failed(((CrParseDefFreeVarsContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    CrParser *p = ((CrParseDefFreeVarsContext *)data)->parser;
    cr_next_skip(&p->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(((CrParseDefFreeVarsContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    return p->lex.token.type;
}
static void parse_def_free_vars_duplicate(void *data) {
    if (failed(((CrParseDefFreeVarsContext *)data)->parser))
        return;
    CrParseDefFreeVarsContext *c = ((CrParseDefFreeVarsContext *)data);
    fail_token(c->parser, cr_concat(c->parser->lex.arena, SV_LIT("duplicated free variable name: "), c->current),
               c->parser->lex.token, 0);
    return;
}
static CrStrings parse_def_free_vars(CrParser *self) {
    CrParseDefFreeVarsContext context = (CrParseDefFreeVarsContext){.parser = self};
    static const CrystalFreeVarsParseOps ops = {
        parse_def_free_vars_name,
        parse_def_free_vars_advance,
        parse_def_free_vars_duplicate,
    };
    crystal_parse_free_vars(&ops, &context, &context.names);
    if (failed(self)) {
        strlist_free(&context.names);
        return (CrStrings){0};
    }
    CrStrings free_vars = (CrStrings){0};

    for (size_t i = 0; i < context.names.len; ++i) {
        Str name = context.names.items[i];
        arena_push(self->lex.arena, &free_vars, cr_keep(self->lex.arena, sv_make(str_cstr(&name), name.len)));
    }
    strlist_free(&context.names);
    return free_vars;
}
static void compute_block_arg_yields(CrParser *self, CrNode *block_arg) {
    CrNode *r = block_arg->restriction;
    if (r && (r->kind == CRYSTAL_NODE_ProcNotation)) {
        self->block_arity = r->has_exps ? ((int)r->exps.len) : 0;
    } else {
        self->block_arity = 0;
    }
}
typedef struct {
    CrParser *parser;
    CrNodes *params;
    CrNodes *extra_assigns;
    CrNode **double_splat;
    CrNode **block_param;
} CrParseDeclaredParametersContext;
static CrystalTokenKind parse_declared_parameters_token(void *data) {
    if (failed(((CrParseDeclaredParametersContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    return ((CrParseDeclaredParametersContext *)data)->parser->lex.token.type;
}
static void parse_declared_parameters_advance(void *data) {
    if (failed(((CrParseDeclaredParametersContext *)data)->parser))
        return;
    cr_next_skip(&((CrParseDeclaredParametersContext *)data)->parser->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(((CrParseDeclaredParametersContext *)data)->parser))
        return;
}
static CrystalDeclaredParam parse_declared_parameters_parameter(void *data, bool found_default, bool found_splat) {
    if (failed(((CrParseDeclaredParametersContext *)data)->parser))
        return (CrystalDeclaredParam){0};
    CrParseDeclaredParametersContext *c = ((CrParseDeclaredParametersContext *)data);
    CrParser *p = c->parser;
    const bool method = c->extra_assigns != NULL;
    const CrArgExtras extras =
        parse_param(p, c->params, c->extra_assigns, true, found_default, found_splat, (*c->double_splat), method);
    if (failed(((CrParseDeclaredParametersContext *)data)->parser))
        return (CrystalDeclaredParam){0};
    if (extras.double_splat) {
        (*c->double_splat) = c->params->items[c->params->len - 1];
        --c->params->len;
    }
    if (extras.block_arg) {
        (*c->block_param) = extras.block_arg;
        if (method)
            compute_block_arg_yields(p, (*c->block_param));
    }
    return (CrystalDeclaredParam){extras.default_value, extras.splat, extras.block_arg != NULL};
}
static void parse_declared_parameters_check_close(void *data, bool skip_space) {
    if (failed(((CrParseDeclaredParametersContext *)data)->parser))
        return;
    CrParser *p = ((CrParseDeclaredParametersContext *)data)->parser;
    if (skip_space) {
        cr_skip(&p->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(((CrParseDeclaredParametersContext *)data)->parser))
            return;
    }
    check(p, CRYSTAL_TOK_OP_RPAREN);
    if (failed(((CrParseDeclaredParametersContext *)data)->parser))
        return;
}
static int parse_declared_parameters(CrParser *self, CrNodes *params, CrNodes *extra_assigns, CrNode **double_splat,
                                     CrNode **block_param) {
    CrParseDeclaredParametersContext context = (CrParseDeclaredParametersContext){.parser = self,
                                                                                  .params = params,
                                                                                  .extra_assigns = extra_assigns,
                                                                                  .double_splat = double_splat,
                                                                                  .block_param = block_param};
    static const CrystalDeclaredParamsParseOps ops = {
        parse_declared_parameters_token,
        parse_declared_parameters_advance,
        parse_declared_parameters_parameter,
        parse_declared_parameters_check_close,
    };
    return crystal_parse_declared_parameters(&ops, &context);
}
static void check_declared_parameters(CrParser *self, StrView name, CrNodes params, int splat_index,
                                      const CrNode *double_splat, const CrNode *block_param, bool method) {
    const CrystalDeclaredParamsResult result = crystal_check_declared_parameters(
        sv_make(name.ptr, name.len), params.len, splat_index,
        !(!params.len) && (!params.items[params.len - 1]->name.len), double_splat != NULL, block_param != NULL, method);
    switch (result) {
    case CRYSTAL_DECLARED_PARAMS_SETTER_ARITY:
        fail_here(self, cr_concat(self->lex.arena, cr_concat(self->lex.arena, SV_LIT("setter method '"), name),
                                  SV_LIT("' cannot have more than one parameter")));
        return;
    case CRYSTAL_DECLARED_PARAMS_SETTER_BLOCK:
        fail_here(self, cr_concat(self->lex.arena, cr_concat(self->lex.arena, SV_LIT("setter method '"), name),
                                  SV_LIT("' cannot have a block")));
        return;
    case CRYSTAL_DECLARED_PARAMS_BARE_SPLAT:
        fail_at(self, SV_LIT("named parameters must follow bare *"), cr_loc(params.items[params.len - 1]));
        return;
    case CRYSTAL_DECLARED_PARAMS_OK:
        break;
    }
}
static CrystalParameterNames parse_param_callback(void *data, size_t index) {
    CrNode param = (*((const CrNodes *)data)->items[index]);
    return (CrystalParameterNames){sv_make(param.name.ptr, param.name.len),
                                   sv_make(param.external_name.ptr, param.external_name.len)};
}
static CrArgExtras parse_param(CrParser *self, CrNodes *params, CrNodes *extra_assigns, bool unused2,
                               bool found_default_value, bool found_splat, CrNode *found_double_splat,
                               bool allow_restrictions) {
    (void)unused2;
    bool has_annotations = false;
    CrNodes annotations = (CrNodes){0};

    while (self->lex.token.type == CRYSTAL_TOK_OP_AT_LSQUARE) {
        has_annotations = true;
        arena_push(self->lex.arena, &annotations, (parse_annotation(self)));
        if (failed(self))
            return (CrArgExtras){0};
        cr_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(self))
            return (CrArgExtras){0};
    }

    const CrystalParameterPrefix prefix =
        crystal_parameter_prefix(self->lex.token.type, found_splat, found_double_splat != NULL);
    if (prefix == CRYSTAL_PARAM_PREFIX_BLOCK) {
        cr_next(&self->lex);
        if (failed(self))
            return (CrArgExtras){0};
        const bool space_after_amp = self->lex.token.type == CRYSTAL_TOK_SPACE;
        cr_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(self))
            return (CrArgExtras){0};
        if (self->lex.token.type == CRYSTAL_TOK_OP_COLON && !space_after_amp) {
            warn(self, cr_location(self->lex.token),
                 SV_LIT("space required before colon in type restriction (run `crystal tool format` to fix this)"));
        }
        CrNode *block_param = parse_def_block_param(self, extra_assigns, has_annotations, annotations);
        if (failed(self))
            return (CrArgExtras){0};
        cr_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(self))
            return (CrArgExtras){0};
        if (!(!block_param->name.len)) {
            bool conflict = false;
            for (size_t item1 = 0; item1 < params->len; ++item1) {
                CrNode *p = params->items[item1];
                {
                    if (sv_eq(p->name, block_param->name))
                        conflict = true;
                }
            }
            if (found_double_splat && sv_eq(found_double_splat->name, block_param->name))
                conflict = true;
            if (conflict) {
                fail_at(self, cr_concat(self->lex.arena, SV_LIT("duplicated def parameter name: "), block_param->name),
                        cr_loc(block_param));
                return (CrArgExtras){0};
            }
        }
        CrArgExtras e = (CrArgExtras){0};
        e.block_arg = block_param;
        return e;
    }

    if (prefix == CRYSTAL_PARAM_PREFIX_AFTER_DOUBLE_SPLAT) {
        fail_here(self, SV_LIT("only block parameter is allowed after double splat"));
        return (CrArgExtras){0};
    }
    if (prefix == CRYSTAL_PARAM_PREFIX_DUPLICATE_SPLAT) {
        unexpected_token(self, SV_LIT(""), NULL);
        return (CrArgExtras){0};
    }

    const bool splat = prefix == CRYSTAL_PARAM_PREFIX_SPLAT;
    const bool double_splat = prefix == CRYSTAL_PARAM_PREFIX_DOUBLE_SPLAT;
    CrLocation param_location = cr_location(self->lex.token);
    const bool allow_external_name = !splat && !double_splat;
    if (!allow_external_name) {
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return (CrArgExtras){0};
    }

    bool found_space = false;
    StrView param_name = SV_LIT("");
    bool has_external_name = false;
    StrView external_name = SV_LIT("");

    if (splat && (self->lex.token.type == CRYSTAL_TOK_OP_COMMA || self->lex.token.type == CRYSTAL_TOK_OP_RPAREN)) {
        param_name = SV_LIT("");
        allow_restrictions = false;
    } else {
        param_location = cr_location(self->lex.token);
        CrParamName pn = parse_param_name(self, param_location, extra_assigns, allow_external_name);
        if (failed(self))
            return (CrArgExtras){0};
        param_name = pn.param_name;
        has_external_name = pn.has_external_name;
        external_name = pn.external_name;
        found_space = pn.found_space;

        const CrystalParameterNames names = (CrystalParameterNames){sv_make(param_name.ptr, param_name.len),
                                                                    sv_make(external_name.ptr, external_name.len)};

        switch (crystal_check_parameter_names(names, has_external_name, params->len, parse_param_callback, params)) {
        case CRYSTAL_PARAM_DUPLICATE_INTERNAL:
            fail_at(self, cr_concat(self->lex.arena, SV_LIT("duplicated def parameter name: "), param_name),
                    param_location);
            return (CrArgExtras){0};
        case CRYSTAL_PARAM_DUPLICATE_EXTERNAL:
            fail_at(self, cr_concat(self->lex.arena, SV_LIT("duplicated def parameter external name: "), external_name),
                    param_location);
            return (CrArgExtras){0};
        case CRYSTAL_PARAM_NAMES_OK:
            break;
        }

        if (self->lex.token.type == CRYSTAL_TOK_SYMBOL) {
            fail_token(self, SV_LIT("space required after colon in type restriction"), self->lex.token, 0);
            return (CrArgExtras){0};
        }
    }

    CrNode *default_value = NULL;
    CrNode *restriction = NULL;
    bool found_colon = false;

    if (allow_restrictions && self->lex.token.type == CRYSTAL_TOK_OP_COLON) {
        if (!default_value && !found_space) {
            fail_token(self, SV_LIT("space required before colon in type restriction"), self->lex.token, 0);
            return (CrArgExtras){0};
        }
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(self))
            return (CrArgExtras){0};
        const CrLocation location = cr_location(self->lex.token);
        bool splat_restriction = false;
        if ((splat && self->lex.token.type == CRYSTAL_TOK_OP_STAR) ||
            (double_splat && self->lex.token.type == CRYSTAL_TOK_OP_STAR_STAR)) {
            splat_restriction = true;
            cr_next(&self->lex);
            if (failed(self))
                return (CrArgExtras){0};
        }
        restriction = parse_bare_proc_type(self);
        if (failed(self))
            return (CrArgExtras){0};
        if (splat_restriction) {
            restriction = unary(self, splat ? CRYSTAL_NODE_Splat : CRYSTAL_NODE_DoubleSplat, restriction);
            at(restriction, location);
        }
        found_colon = true;
    }

    const bool has_default = self->lex.token.type == CRYSTAL_TOK_OP_EQ;
    {
        const char *error = crystal_parameter_default_error(prefix, has_default, found_default_value, found_splat);
        if (error) {
            if (has_default) {
                fail_token(self, sv_from_cstr(error), self->lex.token, 0);
                return (CrArgExtras){0};
            }
            fail_at(self, sv_from_cstr(error), param_location);
            return (CrArgExtras){0};
        }
    }
    if (has_default) {
        self->lex.slash_is_regex = true;
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(self))
            return (CrArgExtras){0};
        if (crystal_token_is_magic(self->lex.token.type)) {
            CrNode *m = make(self, CRYSTAL_NODE_MagicConstant);
            m->magic = self->lex.token.type;
            default_value = at(m, cr_location(self->lex.token));
            cr_next(&self->lex);
            if (failed(self))
                return (CrArgExtras){0};
        } else {
            self->no_type_declaration++;
            default_value = parse_op_assign(self, true, true);
            if (failed(self))
                return (CrArgExtras){0};
            self->no_type_declaration--;
        }
        cr_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return (CrArgExtras){0};
    }

    if (!found_colon) {
        if (self->lex.token.type == CRYSTAL_TOK_SYMBOL) {
            fail_token(self, SV_LIT("the syntax for a parameter with a default value V and type T is `param : T = V`"),
                       self->lex.token, 0);
            return (CrArgExtras){0};
        }
        if (allow_restrictions && self->lex.token.type == CRYSTAL_TOK_OP_COLON) {
            fail_token(self, SV_LIT("the syntax for a parameter with a default value V and type T is `param : T = V`"),
                       self->lex.token, 0);
            return (CrArgExtras){0};
        }
    }

    CrNode *param = make(self, CRYSTAL_NODE_Arg);
    param->name = param_name;
    param->external_name = (has_external_name ? external_name : param_name);
    param->default_value = default_value;
    param->restriction = restriction;
    if (has_annotations) {
        param->annotations = annotations;
        param->has_annotations = true;
    }
    at(param, param_location);
    arena_push(self->lex.arena, params, (param));
    push_var(self, param);
    if (failed(self))
        return (CrArgExtras){0};

    CrArgExtras e = (CrArgExtras){0};
    e.default_value = default_value != NULL;
    e.splat = splat;
    e.double_splat = double_splat;
    return e;
}
static CrNode *parse_def_block_param(CrParser *self, CrNodes *extra_assigns, bool has_annotations,
                                     CrNodes annotations) {
    const CrLocation name_location = cr_location(self->lex.token);
    StrView param_name = SV_LIT("");
    bool found_space = false;
    if (self->lex.token.type == CRYSTAL_TOK_OP_RPAREN || self->lex.token.type == CRYSTAL_TOK_NEWLINE ||
        self->lex.token.type == CRYSTAL_TOK_OP_COLON) {
        param_name = SV_LIT("");
    } else {
        CrParamName pn = parse_param_name(self, name_location, extra_assigns, false);
        if (failed(self))
            return NULL;
        param_name = pn.param_name;
        found_space = pn.found_space;
        if (pn.uses_param)
            self->uses_block_arg = true;
    }

    CrNode *type_spec = NULL;
    if (self->lex.token.type == CRYSTAL_TOK_OP_COLON) {
        if (!((!param_name.len) || found_space)) {
            warn(self, cr_location(self->lex.token),
                 SV_LIT("space required before colon in type restriction (run `crystal tool format` to fix this)"));
        }
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(self))
            return NULL;
        type_spec = parse_bare_proc_type(self);
        if (failed(self))
            return NULL;
    }

    CrNode *block_param = make(self, CRYSTAL_NODE_Arg);
    block_param->name = param_name;
    block_param->external_name = param_name;
    block_param->restriction = type_spec;
    if (has_annotations) {
        block_param->annotations = annotations;
        block_param->has_annotations = true;
    }
    at(block_param, name_location);
    push_var(self, block_param);
    if (failed(self))
        return NULL;
    self->has_block_arg_name = true;
    self->block_arg_name = block_param->name;
    return block_param;
}
static CrParamName parse_param_name(CrParser *self, CrLocation location, CrNodes *extra_assigns,
                                    bool allow_external_name) {
    bool do_next_token = true;
    bool found_string_literal = false;
    bool has_invalid_internal_name = false;
    CrToken invalid_internal_name = (CrToken){0};
    bool has_external_name_token = false;
    CrToken external_name_token = (CrToken){0};
    CrParamName r = (CrParamName){0};

    if (allow_external_name && (self->lex.token.type == CRYSTAL_TOK_IDENT || string_literal_start(self))) {
        const CrLocation name_location = cr_location(self->lex.token);
        external_name_token = self->lex.token;
        has_external_name_token = true;
        if (self->lex.token.type == CRYSTAL_TOK_IDENT) {
            if (cr_keyword(self->lex.token) && invalid_internal_name_kw(self->lex.token.kw)) {
                invalid_internal_name = self->lex.token;
                has_invalid_internal_name = true;
            }
            r.external_name = value_s(self);
            r.has_external_name = true;
            cr_next(&self->lex);
            if (failed(self))
                return (CrParamName){0};
        } else {
            r.external_name = parse_string_without_interpolation(self, SV_LIT("external name"), true);
            if (failed(self))
                return (CrParamName){0};
            r.has_external_name = true;
            found_string_literal = true;
        }
        if ((!r.external_name.len)) {
            fail_at(self, SV_LIT("external parameter name cannot be empty"), name_location);
            return (CrParamName){0};
        }
        r.found_space = self->lex.token.type == CRYSTAL_TOK_SPACE || self->lex.token.type == CRYSTAL_TOK_NEWLINE;
        cr_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return (CrParamName){0};
        do_next_token = false;
    }

    switch (self->lex.token.type) {
    case CRYSTAL_TOK_IDENT: {
        if (cr_keyword(self->lex.token) && invalid_internal_name_kw(self->lex.token.kw)) {
            fail_token(self,
                       cr_concat(self->lex.arena,
                                 cr_concat(self->lex.arena, SV_LIT("cannot use '"),
                                           cr_spelling(self->lex.arena, self->lex.token)),
                                 SV_LIT("' as a parameter name")),
                       self->lex.token, 0);
            return (CrParamName){0};
        }
        r.param_name = value_s(self);
        if (r.has_external_name && sv_eq(r.param_name, r.external_name)) {
            fail_token(self, SV_LIT("when specified, external name must be different than internal name"),
                       self->lex.token, 0);
            return (CrParamName){0};
        }
        check_valid_param_name(self, self->lex.token);
        r.uses_param = false;
        do_next_token = true;
        break;
    }
    case CRYSTAL_TOK_INSTANCE_VAR: {
        r.param_name = sv_sub(value_s(self), 1, SV_NPOS);
        if (r.has_external_name && sv_eq(r.param_name, r.external_name)) {
            fail_token(self, SV_LIT("when specified, external name must be different than internal name"),
                       self->lex.token, 0);
            return (CrParamName){0};
        }
        if (invalid_internal_name_str(r.param_name)) {
            if (!r.has_external_name) {
                r.external_name = r.param_name;
                r.has_external_name = true;
            }
            r.param_name = temp_arg_name(self);
        }
        CrNode *ivar = make(self, CRYSTAL_NODE_InstanceVar);
        ivar->name = value_s(self);
        at(ivar, location);
        CrNode *var = at(var_node(self, r.param_name), location);
        CrNode *assign = make(self, CRYSTAL_NODE_Assign);
        assign->target = ivar;
        assign->value_node = var;
        at(assign, location);
        if (extra_assigns) {
            arena_push(self->lex.arena, extra_assigns, (assign));
        } else {
            fail_here(self, SV_LIT("can't use @instance_variable here"));
            return (CrParamName){0};
        }
        r.uses_param = true;
        do_next_token = true;
        break;
    }
    case CRYSTAL_TOK_CLASS_VAR: {
        r.param_name = sv_sub(value_s(self), 2, SV_NPOS);
        if (r.has_external_name && sv_eq(r.param_name, r.external_name)) {
            fail_token(self, SV_LIT("when specified, external name must be different than internal name"),
                       self->lex.token, 0);
            return (CrParamName){0};
        }
        if (invalid_internal_name_str(r.param_name)) {
            if (!r.has_external_name) {
                r.external_name = r.param_name;
                r.has_external_name = true;
            }
            r.param_name = temp_arg_name(self);
        }
        CrNode *cvar = make(self, CRYSTAL_NODE_ClassVar);
        cvar->name = value_s(self);
        at(cvar, location);
        CrNode *var = at(var_node(self, r.param_name), location);
        CrNode *assign = make(self, CRYSTAL_NODE_Assign);
        assign->target = cvar;
        assign->value_node = var;
        at(assign, location);
        if (extra_assigns) {
            arena_push(self->lex.arena, extra_assigns, (assign));
        } else {
            fail_here(self, SV_LIT("can't use @@class_var here"));
            return (CrParamName){0};
        }
        r.uses_param = true;
        do_next_token = true;
        break;
    }
    default:
        if (r.has_external_name) {
            if (found_string_literal) {
                unexpected_token(self, SV_LIT("expected parameter internal name"), NULL);
                return (CrParamName){0};
            }
            if (has_invalid_internal_name) {
                fail_token(self,
                           cr_concat(self->lex.arena,
                                     cr_concat(self->lex.arena, SV_LIT("cannot use '"),
                                               cr_spelling(self->lex.arena, invalid_internal_name)),
                                     SV_LIT("' as a parameter name")),
                           invalid_internal_name, 0);
                return (CrParamName){0};
            }
            r.param_name = r.external_name;
            if (!has_external_name_token) {
                fail_here(self, SV_LIT("missing external name token"));
                return (CrParamName){0};
            }
            check_valid_param_name(self, external_name_token);
        } else {
            unexpected_token(self, SV_LIT(""), NULL);
            return (CrParamName){0};
        }
    }

    if (do_next_token) {
        cr_next(&self->lex);
        if (failed(self))
            return (CrParamName){0};
        r.found_space = self->lex.token.type == CRYSTAL_TOK_SPACE || self->lex.token.type == CRYSTAL_TOK_NEWLINE;
    }
    cr_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(self))
        return (CrParamName){0};
    return r;
}
static bool invalid_internal_name_kw(CrystalKeyword keyword) { return crystal_invalid_parameter_keyword(keyword); }
static bool invalid_internal_name_str(StrView name) {
    return crystal_invalid_parameter_keyword(crystal_keyword_lookup(name.ptr, name.len));
}
static void check_valid_param_name(CrParser *self, CrToken token) {
    if (failed(self))
        return;
    const StrView param_name = cr_value(self->lex.arena, token);
    if (!(!param_name.len) &&
        (param_name.ptr[param_name.len - 1] == '?' || param_name.ptr[param_name.len - 1] == '!')) {
        warn(self, cr_location(token), cr_concat(self->lex.arena, SV_LIT("invalid parameter name: "), param_name));
    }
}
static CrNode *parse_control_condition(CrParser *self) {
    self->lex.slash_is_regex = true;
    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(self))
        return NULL;
    return parse_op_assign_no_control(self, true, false);
}
static CrNode *parse_if(CrParser *self, bool check_end) {
    const CrLocation location = cr_location(self->lex.token);
    CrNode *cond = parse_control_condition(self);
    if (failed(self))
        return NULL;
    return parse_if_after_condition(self, cond, location, check_end);
}
static CrNode *parse_if_after_condition(CrParser *self, CrNode *cond, CrLocation location, bool check_end) {
    return parse_conditional_body(self, CRYSTAL_NODE_If, cond, location, check_end);
}
static CrNode *parse_unless(CrParser *self) {
    const CrLocation location = cr_location(self->lex.token);
    CrNode *cond = parse_control_condition(self);
    if (failed(self))
        return NULL;
    return parse_unless_after_condition(self, cond, location);
}
static CrNode *parse_unless_after_condition(CrParser *self, CrNode *cond, CrLocation location) {
    return parse_conditional_body(self, CRYSTAL_NODE_Unless, cond, location, true);
}
typedef struct {
    CrParser *parser;
    CrNode *then_body;
    CrNode *else_body;
    CrLocation else_location;
    CrLocation end_location;
} CrParseConditionalBodyContext;
static void parse_conditional_body_start_body(void *data) {
    if (failed(((CrParseConditionalBodyContext *)data)->parser))
        return;
    CrParser *p = ((CrParseConditionalBodyContext *)data)->parser;
    p->lex.slash_is_regex = true;
    cr_skip(&p->lex, CRYSTAL_LEX_SKIP_STATEMENT);
    if (failed(((CrParseConditionalBodyContext *)data)->parser))
        return;
}
static void parse_conditional_body_body(void *data) {
    if (failed(((CrParseConditionalBodyContext *)data)->parser))
        return;
    CrParseConditionalBodyContext *c = ((CrParseConditionalBodyContext *)data);
    c->then_body = parse_expressions(c->parser);
    if (failed(((CrParseConditionalBodyContext *)data)->parser))
        return;
    cr_skip(&c->parser->lex, CRYSTAL_LEX_SKIP_STATEMENT);
    if (failed(((CrParseConditionalBodyContext *)data)->parser))
        return;
}
static CrystalKeyword parse_conditional_body_keyword(void *data) {
    if (failed(((CrParseConditionalBodyContext *)data)->parser))
        return 0;
    CrToken token = ((CrParseConditionalBodyContext *)data)->parser->lex.token;
    return token.type == CRYSTAL_TOK_IDENT && token.vkind == CR_KEYWORD ? token.kw : CRYSTAL_KW_None;
}
static void parse_conditional_body_otherwise(void *data, bool elsif) {
    if (failed(((CrParseConditionalBodyContext *)data)->parser))
        return;
    CrParseConditionalBodyContext *c = ((CrParseConditionalBodyContext *)data);
    CrParser *p = c->parser;
    c->else_location = cr_location(p->lex.token);
    if (elsif) {
        c->else_body = parse_if(p, false);
        if (failed(((CrParseConditionalBodyContext *)data)->parser))
            return;
    } else {
        cr_next_skip(&p->lex, CRYSTAL_LEX_SKIP_STATEMENT);
        if (failed(((CrParseConditionalBodyContext *)data)->parser))
            return;
        c->else_body = parse_expressions(p);
        if (failed(((CrParseConditionalBodyContext *)data)->parser))
            return;
    }
}
static void parse_conditional_body_check_end(void *data) {
    if (failed(((CrParseConditionalBodyContext *)data)->parser))
        return;
    expect_keyword(((CrParseConditionalBodyContext *)data)->parser, CRYSTAL_KW_END);
    if (failed(((CrParseConditionalBodyContext *)data)->parser))
        return;
}
static void parse_conditional_body_record_end(void *data) {
    if (failed(((CrParseConditionalBodyContext *)data)->parser))
        return;
    CrParseConditionalBodyContext *c = ((CrParseConditionalBodyContext *)data);
    c->end_location = cr_token_end(&c->parser->lex);
}
static void parse_conditional_body_advance(void *data) {
    if (failed(((CrParseConditionalBodyContext *)data)->parser))
        return;
    cr_next_skip(&((CrParseConditionalBodyContext *)data)->parser->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(((CrParseConditionalBodyContext *)data)->parser))
        return;
}
static CrNode *parse_conditional_body(CrParser *self, CrystalNodeKind kind, CrNode *cond, CrLocation location,
                                      bool check_end) {
    CrParseConditionalBodyContext context = (CrParseConditionalBodyContext){.parser = self};
    static const CrystalConditionalParseOps ops = {
        parse_conditional_body_start_body, parse_conditional_body_body,      parse_conditional_body_keyword,
        parse_conditional_body_otherwise,  parse_conditional_body_check_end, parse_conditional_body_record_end,
        parse_conditional_body_advance,
    };
    crystal_parse_conditional(&ops, &context, kind, check_end);
    if (failed(self))
        return NULL;
    CrNode *node = make(self, kind);
    node->cond = cond;
    if (kind == CRYSTAL_NODE_While || kind == CRYSTAL_NODE_Until) {
        node->body = context.then_body;
        return at_end(node, context.end_location);
    }
    node->then_ = context.then_body ? context.then_body : nop(self);
    node->else_ = context.else_body ? context.else_body : nop(self);
    at_end(at(node, location), context.end_location);
    node->else_location = context.else_location;
    return node;
}
static CrNode *set_visibility(CrParser *self, CrNode *node) {
    if (failed(self))
        return NULL;
    if (self->has_visibility)
        cr_set_visibility(node, self->visibility);
    return node;
}
static CrNode *parse_var_or_call(CrParser *self, bool global, bool force_call, CrLocation location_opt) {
    const CrLocation location = location_opt.line ? location_opt : cr_location(self->lex.token);
    CrLocation end_location = cr_token_end(&self->lex);
    const bool has_doc = self->lex.token.has_doc;
    const StrView doc = self->lex.token.doc;

    check_any(self, kAtomicWithMethodCheck);
    if (failed(self))
        return NULL;

    if (self->lex.token.type == CRYSTAL_TOK_OP_BANG) {
        CrNode *obj = at(var_node(self, SV_LIT("self")), location);
        return parse_negation_suffix(self, obj);
    }

    const CrystalSpecialMethod special = special_receiver_method(self, true);
    if (special != CRYSTAL_SPECIAL_METHOD_NONE) {
        return parse_special_receiver_method(self, at(var_node(self, SV_LIT("self")), location), special);
    }

    StrView name = value_s(self);
    const CrLocation name_location = cr_location(self->lex.token);

    if (force_call && self->lex.token.vkind == CR_NONE)
        name = sv_from_cstr(crystal_token_name(self->lex.token.type));

    const bool is_var_name = is_var(self, name);

    // If the name is a var and '+' or '-' follow, never treat the name as a call.
    if (is_var_name && next_comes_plus_or_minus(self)) {
        CrNode *var = var_node(self, name);
        cr_assign_doc(var, has_doc, doc);
        var->location = name_location;
        var->end_location = end_location;
        cr_next(&self->lex);
        if (failed(self))
            return NULL;
        return var;
    }

    self->lex.wants_regex = false;
    cr_next(&self->lex);
    if (failed(self))
        return NULL;

    const bool name_followed_by_space = self->lex.token.type == CRYSTAL_TOK_SPACE;
    if (name_followed_by_space)
        self->lex.wants_regex = !is_var_name;

    if (sv_eq(name, SV_LIT("super"))) {
        self->calls_super = true;
    } else if (sv_eq(name, SV_LIT("initialize"))) {
        self->calls_initialize = true;
    } else if (sv_eq(name, SV_LIT("previous_def"))) {
        self->calls_previous_def = true;
    }

    bool saved_stop = self->stop_on_do;
    self->stop_on_do = self->stop_on_do;
    CrCallArgs *call_args = parse_call_args(self, self->stop_on_do, false, false);
    if (failed(self))
        return NULL;
    self->stop_on_do = saved_stop;

    CrNodes args = (CrNodes){0};
    bool has_args = false;
    CrNode *block = NULL;
    CrNode *block_arg = NULL;
    CrNodes named_args = (CrNodes){0};
    bool has_named = false;
    bool has_parentheses = false;
    if (call_args) {
        args = call_args->args;
        has_args = call_args->has_args;
        block = call_args->block;
        block_arg = call_args->block_arg;
        named_args = call_args->named_args;
        has_named = call_args->has_named_args;
        has_parentheses = call_args->has_parentheses;
        force_call = force_call || has_parentheses || (has_args && !(!args.len)) || (has_named && !(!named_args.len));
    }

    if (call_args && call_args->stopped_on_do_after_space) {
        block = parse_curly_block(self, block);
        if (failed(self))
            return NULL;
    } else if (self->stop_on_do && call_args && call_args->has_parentheses) {
        block = parse_curly_block(self, block);
        if (failed(self))
            return NULL;
    } else {
        block = parse_block(self, block, false);
        if (failed(self))
            return NULL;
    }

    if (block && block_arg) {
        fail_at(self, SV_LIT("can't use captured and non-captured blocks together"), location);
        return NULL;
    }

    CrNode *node = NULL;
    if (block || block_arg || global) {
        node = call_node(self, NULL, name, args, block, block_arg, has_named ? &named_args : NULL, global);
        node->name_location = name_location;
        node->has_parentheses = has_parentheses;
    } else if (has_args) {
        const bool maybe_var = !force_call && is_var_name;
        if (maybe_var) {
            node = var_node(self, name);
        } else {
            node = call_node(self, NULL, name, args, NULL, NULL, has_named ? &named_args : NULL, global);
            node->name_location = name_location;
            node->has_parentheses = has_parentheses;
        }
    } else {
        if (self->no_type_declaration == 0 && self->lex.token.type == CRYSTAL_TOK_OP_COLON) {
            if (!name_followed_by_space) {
                warn(self, cr_location(self->lex.token),
                     SV_LIT("space required before colon in type declaration (run `crystal tool format` to fix this)"));
            }
            CrNode *declare_var =
                parse_type_declaration(self, at_end(at(var_node(self, name), location), end_location));
            if (failed(self))
                return NULL;
            end_location = cr_end_loc(declare_var);
            if (!call_start(self, location)) {
                push_var(self, declare_var);
                if (failed(self))
                    return NULL;
            }
            node = declare_var;
        } else if (!force_call && is_var_name) {
            if (self->has_block_arg_name && !self->uses_block_arg && sv_eq(name, self->block_arg_name))
                self->uses_block_arg = true;
            node = var_node(self, name);
        } else {
            if (!force_call && !has_named && !global && contains(self->assigned_vars, name)) {
                fail_at(
                    self,
                    cr_concat(self->lex.arena,
                              cr_concat(self->lex.arena,
                                        cr_concat(self->lex.arena,
                                                  cr_concat(self->lex.arena, SV_LIT("can't use variable name '"), name),
                                                  SV_LIT("' inside assignment to variable '")),
                                        name),
                              SV_LIT("'")),
                    location);
                return NULL;
            }
            node = call_node(self, NULL, name, (CrNodes){0}, NULL, NULL, has_named ? &named_args : NULL, global);
            node->name_location = name_location;
            node->has_parentheses = has_parentheses;
        }
    }
    cr_assign_doc(node, has_doc, doc);
    node->location = location;
    if (block && (cr_end_loc(block).line > 0)) {
        node->end_location = cr_end_loc(block);
    } else if (call_args && (call_args->end_location.line > 0)) {
        node->end_location = call_args->end_location;
    } else {
        node->end_location = end_location;
    }
    return node;
}
static uint32_t next_comes_plus_or_minus_callback(void *data) {
    if (failed(((CrParser *)data)))
        return 0;
    return cr_advance_raw(&((CrParser *)data)->lex);
}
static bool next_comes_plus_or_minus(CrParser *self) {
    const int position = self->lex.cursor.pos_;
    const bool matches = crystal_lookahead_sign(self->lex.cursor.cur_, next_comes_plus_or_minus_callback, self);
    cr_decode(&self->lex, position);
    if (failed(self))
        return false;
    return matches;
}
static CrNode *parse_block(CrParser *self, CrNode *block, bool stop_on_do) {
    const CrystalBlockStart start =
        crystal_block_start(self->lex.token.type, tok_kw(self, CRYSTAL_KW_DO), stop_on_do, block != NULL);
    return parse_block_start(self, block, start);
}
static CrNode *parse_curly_block(CrParser *self, CrNode *block) {
    const CrystalBlockStart start = crystal_block_start(self->lex.token.type, false, false, block != NULL);
    return parse_block_start(self, block, start);
}
static CrNode *parse_block_start(CrParser *self, CrNode *block, CrystalBlockStart start) {
    switch (start) {
    case CRYSTAL_BLOCK_DUPLICATE:
        fail_here(self, SV_LIT("block already specified with &"));
        return NULL;
    case CRYSTAL_BLOCK_DO:
        return parse_block_body(self, false);
    case CRYSTAL_BLOCK_CURLY:
        return parse_block_body(self, true);
    default:
        return block;
    }
}
static CrNode *parse_block_body(CrParser *self, bool curly) {
    const CrLocation location = cr_location(self->lex.token);
    CrNodes block_params = (CrNodes){0};
    int splat_index = -1;
    CrUnpacks unpacks = (CrUnpacks){0};
    bool has_unpacks = false;
    parse_block_params(self, location, &block_params, &splat_index, &unpacks, &has_unpacks);
    if (failed(self))
        return NULL;

    if (true)
        push_scope(self, true);
    for (size_t item1 = 0; item1 < block_params.len; ++item1) {
        CrNode *p = block_params.items[item1];
        push_var(self, p);
        if (failed(self))
            return NULL;
    }
    for (size_t item2 = 0; item2 < unpacks.len; ++item2) {
        CrUnpack *kv = &unpacks.items[item2];
        push_block_vars(self, kv->second);
        if (failed(self))
            return NULL;
    }
    CrNode *block_body = parse_expressions(self);
    if (failed(self))
        return NULL;
    CrNode *body = block_body;
    CrLocation end_location = (CrLocation){0};
    if (curly) {
        check(self, CRYSTAL_TOK_OP_RCURLY);
        if (failed(self))
            return NULL;
        end_location = cr_token_end(&self->lex);
        self->lex.slash_is_regex = false;
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return NULL;
    } else {
        CrLocated pair = parse_exception_handler(self, block_body, true, (CrLocation){0});
        if (failed(self))
            return NULL;
        body = pair.first;
        end_location = pair.second;
    }
    CrNode *b = make(self, CRYSTAL_NODE_Block);
    b->exps = block_params;
    b->body = body ? body : nop(self);
    b->splat_index = splat_index;
    b->unpacks = unpacks;
    b->has_unpacks = has_unpacks;
    CrNode *scope_result = at_end(at(b, location), end_location);
    if (true)
        --self->var_scopes.len;
    return scope_result;
}
typedef struct {
    StrList list;
} CrParseBlockParamsNames;
static void parse_block_params(CrParser *self, CrLocation unused0, CrNodes *block_params, int *splat_index,
                               CrUnpacks *unpacks, bool *has_unpacks) {
    (void)unused0;
    CrParseBlockParamsNames all_names = {0};
    self->lex.slash_is_regex = true;
    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(self)) {
        strlist_free(&all_names.list);
        return;
    }
    if (self->lex.token.type == CRYSTAL_TOK_OP_BAR) {
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(self)) {
            strlist_free(&all_names.list);
            return;
        }
        {
            bool found_splat = false;
            for (int index = 0;; index++) {
                CrBlockParam bp = parse_block_param(self, found_splat, &all_names.list);
                if (failed(self)) {
                    strlist_free(&all_names.list);
                    return;
                }
                if (!found_splat && bp.found_splat)
                    (*splat_index) = index;
                arena_push(self->lex.arena, block_params, (bp.var));
                if (bp.has_unpack) {
                    (*has_unpacks) = true;
                    arena_push(self->lex.arena, unpacks,
                               ((CrUnpack){index, new_expressions(self, bp.unpack_expressions)}));
                }
                found_splat = bp.found_splat;
                cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
                if (failed(self)) {
                    strlist_free(&all_names.list);
                    return;
                }
                if (self->lex.token.type == CRYSTAL_TOK_OP_BAR)
                    break;
                if (self->lex.token.type != CRYSTAL_TOK_OP_COMMA) {
                    fail_token(self,
                               cr_concat(self->lex.arena,
                                         cr_concat(self->lex.arena,
                                                   cr_concat(self->lex.arena, SV_LIT("expecting ',' or '"),
                                                             sv_from_cstr(crystal_token_name(CRYSTAL_TOK_OP_BAR))),
                                                   SV_LIT("', not ")),
                                         cr_spelling(self->lex.arena, self->lex.token)),
                               self->lex.token, 0);
                    strlist_free(&all_names.list);
                    return;
                }
                cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
                if (failed(self)) {
                    strlist_free(&all_names.list);
                    return;
                }
                if (self->lex.token.type == CRYSTAL_TOK_OP_BAR)
                    break;
            }
        }
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_STATEMENT);
        if (failed(self)) {
            strlist_free(&all_names.list);
            return;
        }
    } else {
        cr_skip(&self->lex, CRYSTAL_LEX_SKIP_STATEMENT);
        if (failed(self)) {
            strlist_free(&all_names.list);
            return;
        }
    }
    strlist_free(&all_names.list);
}
static CrBlockParam parse_block_param(CrParser *self, bool found_splat, StrList *all_names) {
    if (self->lex.token.type == CRYSTAL_TOK_OP_STAR) {
        if (found_splat) {
            fail_token(self, SV_LIT("splat block parameter already specified"), self->lex.token, 0);
            return (CrBlockParam){0};
        }
        found_splat = true;
        cr_next(&self->lex);
        if (failed(self))
            return (CrBlockParam){0};
    }

    const CrLocation location = cr_location(self->lex.token);
    CrBlockParam r = (CrBlockParam){0};
    StrView param_name = SV_LIT("");

    if (self->lex.token.type == CRYSTAL_TOK_IDENT) {
        if (cr_keyword(self->lex.token) && invalid_internal_name_kw(self->lex.token.kw)) {
            fail_token(self,
                       cr_concat(self->lex.arena,
                                 cr_concat(self->lex.arena, SV_LIT("cannot use '"),
                                           cr_spelling(self->lex.arena, self->lex.token)),
                                 SV_LIT("' as a block parameter name")),
                       self->lex.token, 0);
            return (CrBlockParam){0};
        }
        param_name = value_s(self);
        check_valid_param_name(self, self->lex.token);
        if (!crystal_record_unique_parameter_name(all_names, sv_make(param_name.ptr, param_name.len))) {
            fail_token(self, cr_concat(self->lex.arena, SV_LIT("duplicated block parameter name: "), param_name),
                       self->lex.token, 0);
            return (CrBlockParam){0};
        }
    } else if (self->lex.token.type == CRYSTAL_TOK_UNDERSCORE) {
        param_name = SV_LIT("_");
    } else if (self->lex.token.type == CRYSTAL_TOK_OP_LPAREN) {
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(self))
            return (CrBlockParam){0};
        CrNodes unpack_expressions = (CrNodes){0};
        {
            bool nested_splat = false;
            for (;;) {
                const CrLocation sub_location = cr_location(self->lex.token);
                CrBlockParam sub = parse_block_param(self, nested_splat, all_names);
                if (failed(self))
                    return (CrBlockParam){0};
                CrNode *unpack_expression = NULL;
                if (sub.has_unpack) {
                    unpack_expression = at(new_expressions(self, sub.unpack_expressions), sub_location);
                } else if (sv_eq(sub.var->name, SV_LIT("_"))) {
                    unpack_expression = at(make(self, CRYSTAL_NODE_Underscore), sub_location);
                } else {
                    unpack_expression = sub.var;
                }
                if (sub.found_splat && !nested_splat) {
                    unpack_expression = at(unary(self, CRYSTAL_NODE_Splat, unpack_expression), sub_location);
                }
                arena_push(self->lex.arena, &unpack_expressions, (unpack_expression));
                nested_splat = sub.found_splat;
                cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
                if (failed(self))
                    return (CrBlockParam){0};
                if (self->lex.token.type == CRYSTAL_TOK_OP_RPAREN)
                    break;
                if (self->lex.token.type != CRYSTAL_TOK_OP_COMMA) {
                    fail_token(self,
                               cr_concat(self->lex.arena,
                                         cr_concat(self->lex.arena,
                                                   cr_concat(self->lex.arena, SV_LIT("expecting ',' or '"),
                                                             sv_from_cstr(crystal_token_name(CRYSTAL_TOK_OP_RPAREN))),
                                                   SV_LIT("', not ")),
                                         cr_spelling(self->lex.arena, self->lex.token)),
                               self->lex.token, 0);
                    return (CrBlockParam){0};
                }
                cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
                if (failed(self))
                    return (CrBlockParam){0};
                if (self->lex.token.type == CRYSTAL_TOK_OP_RPAREN)
                    break;
            }
        }
        param_name = SV_LIT("");
        r.has_unpack = true;
        r.unpack_expressions = unpack_expressions;
    } else {
        fail_token(self,
                   cr_concat(self->lex.arena, SV_LIT("expecting block parameter name, not "),
                             sv_from_cstr(crystal_token_name(self->lex.token.type))),
                   self->lex.token, 0);
        return (CrBlockParam){0};
    }

    r.var = at(var_node(self, param_name), location);
    r.found_splat = found_splat;
    return r;
}
static void push_block_vars(CrParser *self, CrNode *node) {
    switch (node->kind) {
    case CRYSTAL_NODE_Expressions:
        for (size_t item1 = 0; item1 < node->exps.len; ++item1) {
            CrNode *e = node->exps.items[item1];
            push_block_vars(self, e);
            if (failed(self))
                return;
        }
        break;
    case CRYSTAL_NODE_Var:
        push_var(self, node);
        if (failed(self))
            return;
        break;
    case CRYSTAL_NODE_Underscore:
        break;
    case CRYSTAL_NODE_Splat:
        push_block_vars(self, node->exp);
        if (failed(self))
            return;
        break;
    default:
        fail_here(self, SV_LIT("BUG: unexpected block var"));
        return;
    }
}
typedef struct {
    CrParser *parser;
    CrLocation end;
} CrParseCallArgsContext;
static bool parse_call_args_callback(void *data) {
    if (failed(((CrParseCallArgsContext *)data)->parser))
        return false;
    CrParseCallArgsContext *c = ((CrParseCallArgsContext *)data);
    CrParser *p = c->parser;
    p->lex.slash_is_regex = false;
    c->end = cr_token_end(&p->lex);
    cr_next(&p->lex);
    if (failed(((CrParseCallArgsContext *)data)->parser))
        return false;
    return tok_kw(p, CRYSTAL_KW_DO);
}
static CrCallArgs *parse_call_args(CrParser *self, bool stop_on_do_after_space, bool allow_curly, bool control) {
    CrParseCallArgsContext context = (CrParseCallArgsContext){.parser = self};
    const CrystalCallEntry entry =
        crystal_call_entry(self->lex.token.type, stop_on_do_after_space, control, parse_call_args_callback, &context);
    if (failed(self))
        return NULL;
    switch (entry) {
    case CRYSTAL_CALL_ENTRY_PAREN:
        self->lex.slash_is_regex = true;
        return save_args(self, parse_call_list(self, true, CRYSTAL_TOK_OP_RPAREN));
    case CRYSTAL_CALL_ENTRY_COMMAND:
        return parse_call_args_space_consumed(self, true, allow_curly, control, CRYSTAL_TOK_OP_RPAREN, false);
    case CRYSTAL_CALL_ENTRY_STOPPED_DO: {
        CrCallArgs result = (CrCallArgs){0};
        result.stopped_on_do_after_space = true;
        result.end_location = context.end;
        return save_args(self, result);
    }
    case CRYSTAL_CALL_ENTRY_INVALID_DO:
        unexpected_token(self, SV_LIT(""), NULL);
        return NULL;
    default:
        return NULL;
    }
}
typedef struct {
    CrParser *parser;
    bool parenthesized;
    CrystalTokenKind end_token;
    CrNodes args;
    CrLocation end;
    CrCallArgs *early;
} CrParseCallListContext;
static CrystalTokenKind parse_call_list_token(void *data) {
    if (failed(((CrParseCallListContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    return ((CrParseCallListContext *)data)->parser->lex.token.type;
}
static void parse_call_list_advance(void *data, bool comma) {
    if (failed(((CrParseCallListContext *)data)->parser))
        return;
    CrParseCallListContext *c = ((CrParseCallListContext *)data);
    CrParser *p = c->parser;
    const CrLocation location = comma && !c->parenthesized ? cr_location(p->lex.token) : (CrLocation){0};
    if (comma)
        p->lex.slash_is_regex = true;
    cr_next_skip(&p->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(((CrParseCallListContext *)data)->parser))
        return;
    if (comma && !c->parenthesized &&
        ((tok_kw(p, CRYSTAL_KW_END) && !next_comes_colon_space(p)) || p->lex.token.type == CRYSTAL_TOK_EOF_)) {
        fail_at(p, SV_LIT("invalid trailing comma in call"), location);
        return;
    }
}
static bool parse_call_list_command_end(void *data, CrystalTokenKind token) {
    if (failed(((CrParseCallListContext *)data)->parser))
        return false;
    CrParseCallListContext *c = ((CrParseCallListContext *)data);
    return token == CRYSTAL_TOK_NEWLINE || token == CRYSTAL_TOK_OP_SEMICOLON || token == CRYSTAL_TOK_EOF_ ||
           token == c->end_token || token == CRYSTAL_TOK_OP_COLON || end_token(c->parser);
}
static bool parse_call_list_block(void *data) {
    if (failed(((CrParseCallListContext *)data)->parser))
        return false;
    CrParseCallListContext *c = ((CrParseCallListContext *)data);
    if (!call_block_arg_follows(c->parser))
        return false;
    c->early = save_args(c->parser, parse_call_block_arg(c->parser, c->args, c->parenthesized, NULL));
    if (failed(((CrParseCallListContext *)data)->parser))
        return false;
    return true;
}
static bool parse_call_list_named(void *data) {
    if (failed(((CrParseCallListContext *)data)->parser))
        return false;
    CrParseCallListContext *c = ((CrParseCallListContext *)data);
    CrParser *p = c->parser;
    const bool named =
        c->parenthesized ? named_tuple_start(p) : p->lex.token.type == CRYSTAL_TOK_IDENT && p->lex.cursor.cur_ == ':';
    if (!named)
        return false;
    c->early =
        save_args(c->parser, parse_call_args_named_args(p, cr_location(p->lex.token), c->args, NULL, c->parenthesized));
    if (failed(((CrParseCallListContext *)data)->parser))
        return false;
    return true;
}
static CrystalCallArgumentResult parse_call_list_argument(void *data, bool after_double_splat) {
    if (failed(((CrParseCallListContext *)data)->parser))
        return 0;
    CrParseCallListContext *c = ((CrParseCallListContext *)data);
    CrParser *p = c->parser;
    CrNode *arg = parse_call_arg(p, after_double_splat);
    if (failed(((CrParseCallListContext *)data)->parser))
        return 0;
    if (p->lex.token.type == CRYSTAL_TOK_OP_COLON && (arg->kind == CRYSTAL_NODE_StringLiteral)) {
        c->early =
            save_args(c->parser, parse_call_args_named_args(p, cr_loc(arg), c->args, &arg->value, c->parenthesized));
        if (failed(((CrParseCallListContext *)data)->parser))
            return 0;
        return CRYSTAL_CALL_NAMED;
    }
    arena_push(p->lex.arena, &c->args, (arg));
    if (!c->parenthesized)
        c->end = cr_end_loc(arg);
    return (arg->kind == CRYSTAL_NODE_DoubleSplat) ? CRYSTAL_CALL_DOUBLE_SPLAT : CRYSTAL_CALL_POSITIONAL;
}
static void parse_call_list_skip_space(void *data) {
    if (failed(((CrParseCallListContext *)data)->parser))
        return;
    cr_skip(&((CrParseCallListContext *)data)->parser->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(((CrParseCallListContext *)data)->parser))
        return;
}
static void parse_call_list_check_close(void *data) {
    if (failed(((CrParseCallListContext *)data)->parser))
        return;
    CrParser *p = ((CrParseCallListContext *)data)->parser;
    cr_skip(&p->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(((CrParseCallListContext *)data)->parser))
        return;
    check(p, CRYSTAL_TOK_OP_RPAREN);
    if (failed(((CrParseCallListContext *)data)->parser))
        return;
}
static void parse_call_list_finish(void *data) {
    if (failed(((CrParseCallListContext *)data)->parser))
        return;
    CrParseCallListContext *c = ((CrParseCallListContext *)data);
    CrParser *p = c->parser;
    c->end = cr_token_end(&p->lex);
    p->lex.wants_regex = false;
    cr_next_skip(&p->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(((CrParseCallListContext *)data)->parser))
        return;
}
static CrCallArgs parse_call_list(CrParser *self, bool parenthesized, CrystalTokenKind end_token) {
    CrParseCallListContext context =
        (CrParseCallListContext){.parser = self, .parenthesized = parenthesized, .end_token = end_token};
    static const CrystalCallListParseOps ops = {
        parse_call_list_token,      parse_call_list_advance,     parse_call_list_command_end,
        parse_call_list_block,      parse_call_list_named,       parse_call_list_argument,
        parse_call_list_skip_space, parse_call_list_check_close, parse_call_list_finish,
    };
    if (parenthesized) {
        {
            arena_push(self->lex.arena, &self->unclosed_stack,
                       ((CrUnclosed){SV_LIT("call"), cr_location(self->lex.token)}));
            self->stop_on_do = false;
            crystal_parse_call_list(&ops, &context, true);
            if (failed(self))
                return (CrCallArgs){0};
            --self->unclosed_stack.len;
        }
    } else {
        crystal_parse_call_list(&ops, &context, false);
        if (failed(self))
            return (CrCallArgs){0};
    }
    if (context.early)
        return (*context.early);
    CrCallArgs result = (CrCallArgs){0};
    result.args = context.args;
    result.has_args = true;
    result.end_location = context.end;
    result.has_parentheses = parenthesized;
    return result;
}
static bool parse_call_args_space_consumed_callback(void *data) {
    if (failed(((CrParser *)data)))
        return false;
    return next_comes_colon_space(((CrParser *)data));
}
static CrCallArgs *parse_call_args_space_consumed(CrParser *self, bool check_plus_and_minus, bool allow_curly,
                                                  bool control, CrystalTokenKind end_tok, bool allow_beginless_range) {
    const CrystalKeyword keyword =
        self->lex.token.vkind == CR_KEYWORD ? self->lex.token.kw : ((CrystalKeyword)CRYSTAL_KW_None);
    if (!crystal_command_argument_start(self->lex.token.type, keyword, self->lex.cursor.cur_, check_plus_and_minus,
                                        allow_curly, allow_beginless_range, self->stop_on_yield > 0,
                                        parse_call_args_space_consumed_callback, self)) {
        return NULL;
    }

    if (!control)
        self->stop_on_do = true;
    return save_args(self, parse_call_list(self, false, end_tok));
}
static CrCallArgs parse_call_args_named_args(CrParser *self, CrLocation location, CrNodes args,
                                             const StrView *first_name, bool allow_newline) {
    CrNodes named_args = parse_named_args(self, location, first_name, allow_newline);
    if (failed(self))
        return (CrCallArgs){0};

    if (call_block_arg_follows(self))
        return parse_call_block_arg(self, args, allow_newline, &named_args);

    if (allow_newline) {
        check(self, CRYSTAL_TOK_OP_RPAREN);
        if (failed(self))
            return (CrCallArgs){0};
    }

    CrLocation end_location = (CrLocation){0};
    if (!allow_newline && !(!named_args.len))
        end_location = cr_end_loc(named_args.items[named_args.len - 1]);
    if (!(end_location.line > 0))
        end_location = cr_token_end(&self->lex);

    if (allow_newline) {
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return (CrCallArgs){0};
    } else {
        cr_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return (CrCallArgs){0};
    }
    CrCallArgs ca = (CrCallArgs){0};
    ca.args = args;
    ca.has_args = true;
    ca.named_args = named_args;
    ca.has_named_args = true;
    ca.end_location = end_location;
    ca.has_parentheses = allow_newline;
    return ca;
}
static StrView argument_name_at(void *data, size_t index) {
    StrView name = ((const CrNodes *)data)->items[index]->name;
    return sv_make(name.ptr, name.len);
}
typedef struct {
    CrParser *parser;
    CrLocation location;
    const StrView *first_name;
    CrNodes args;
} CrParseNamedArgsContext;
static CrystalTokenKind parse_named_args_argument(void *data, bool first) {
    if (failed(((CrParseNamedArgsContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    CrParseNamedArgsContext *c = ((CrParseNamedArgsContext *)data);
    CrParser *p = c->parser;
    if (!first)
        c->location = cr_location(p->lex.token);
    StrView name = SV_LIT("");
    if (first && c->first_name) {
        name = (*c->first_name);
    } else if (named_tuple_start(p)) {
        name = value_s(p);
        cr_next_no_symbol(&p->lex);
        if (failed(((CrParseNamedArgsContext *)data)->parser))
            return CRYSTAL_TOK_EOF_;
    } else if (string_literal_start(p)) {
        name = parse_string_without_interpolation(p, SV_LIT("named argument"), true);
        if (failed(((CrParseNamedArgsContext *)data)->parser))
            return CRYSTAL_TOK_EOF_;
    } else {
        fail_at(
            p,
            cr_concat(p->lex.arena, SV_LIT("expected named argument, not "), cr_spelling(p->lex.arena, p->lex.token)),
            c->location);
        return CRYSTAL_TOK_EOF_;
    }

    switch (crystal_check_argument_name(sv_make(name.ptr, name.len), c->args.len, argument_name_at, &c->args, true)) {
    case CRYSTAL_ARGUMENT_NAME_EMPTY:
        fail_at(p, SV_LIT("named argument cannot have an empty name"), c->location);
        return CRYSTAL_TOK_EOF_;
    case CRYSTAL_ARGUMENT_NAME_DUPLICATE:
        fail_at(p, cr_concat(p->lex.arena, SV_LIT("duplicated named argument: "), name), c->location);
        return CRYSTAL_TOK_EOF_;
    case CRYSTAL_ARGUMENT_NAME_OK:
        break;
    }

    check(p, CRYSTAL_TOK_OP_COLON);
    if (failed(((CrParseNamedArgsContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    p->lex.slash_is_regex = true;
    cr_next_skip(&p->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(((CrParseNamedArgsContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;

    CrNode *value = NULL;
    if (tok_kw(p, CRYSTAL_KW_OUT)) {
        value = parse_out(p);
        if (failed(((CrParseNamedArgsContext *)data)->parser))
            return CRYSTAL_TOK_EOF_;
    } else {
        arena_push(p->lex.arena, &p->call_args_start_locations, (cr_location(p->lex.token)));

        value = parse_op_assign(p, true, true);
        if (failed(((CrParseNamedArgsContext *)data)->parser))
            return CRYSTAL_TOK_EOF_;

        --p->call_args_start_locations.len;
    }

    CrNode *na = make(p, CRYSTAL_NODE_NamedArgument);
    na->name = name;
    na->value_node = value;
    arena_push(p->lex.arena, &c->args, (at(na, c->location)));
    cr_skip(&p->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(((CrParseNamedArgsContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    return p->lex.token.type;
}
static CrystalTokenKind parse_named_args_comma(void *data) {
    if (failed(((CrParseNamedArgsContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    CrParser *p = ((CrParseNamedArgsContext *)data)->parser;
    cr_next_skip(&p->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(((CrParseNamedArgsContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    return p->lex.token.type;
}
static void parse_named_args_newline(void *data) {
    if (failed(((CrParseNamedArgsContext *)data)->parser))
        return;
    cr_skip(&((CrParseNamedArgsContext *)data)->parser->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(((CrParseNamedArgsContext *)data)->parser))
        return;
}
static CrNodes parse_named_args(CrParser *self, CrLocation location, const StrView *first_name_in, bool allow_newline) {
    CrParseNamedArgsContext context =
        (CrParseNamedArgsContext){.parser = self, .location = location, .first_name = first_name_in};
    static const CrystalNamedCallParseOps ops = {
        parse_named_args_argument,
        parse_named_args_comma,
        parse_named_args_newline,
    };
    crystal_parse_named_call_args(&ops, &context, allow_newline);
    if (failed(self))
        return (CrNodes){0};
    return context.args;
}
typedef struct {
    CrParser *parser;
    CrLocation location;
} CrParseCallArgContext;
static void parse_call_arg_advance(void *data) {
    if (failed(((CrParseCallArgContext *)data)->parser))
        return;
    cr_next(&((CrParseCallArgContext *)data)->parser->lex);
    if (failed(((CrParseCallArgContext *)data)->parser))
        return;
}
static void *parse_call_arg_out_argument(void *data) {
    if (failed(((CrParseCallArgContext *)data)->parser))
        return NULL;
    return parse_out(((CrParseCallArgContext *)data)->parser);
}
static void *parse_call_arg_expression(void *data) {
    if (failed(((CrParseCallArgContext *)data)->parser))
        return NULL;
    return parse_op_assign_no_control(((CrParseCallArgContext *)data)->parser, true, true);
}
static void *parse_call_arg_splat(void *data, void *node, CrystalNodeKind kind) {
    if (failed(((CrParseCallArgContext *)data)->parser))
        return NULL;
    CrParseCallArgContext *c = ((CrParseCallArgContext *)data);
    CrParser *p = c->parser;
    CrNode *argument = ((CrNode *)node);
    return at_end_node(at(unary(p, kind, argument), c->location), argument);
}
static void parse_call_arg_error(void *data, const char *message, void *node) {
    if (failed(((CrParseCallArgContext *)data)->parser))
        return;
    CrParser *p = ((CrParseCallArgContext *)data)->parser;
    if (node) {
        fail_at(p, sv_from_cstr(message), cr_loc(((CrNode *)node)));
        return;
    }
    fail_here(p, sv_from_cstr(message));
    return;
}
static CrNode *parse_call_arg(CrParser *self, bool found_double_splat) {
    arena_push(self->lex.arena, &self->call_args_start_locations, (cr_location(self->lex.token)));

    CrParseCallArgContext context = (CrParseCallArgContext){.parser = self, .location = cr_location(self->lex.token)};
    static const CrystalCallArgumentParseOps ops = {
        parse_call_arg_advance, parse_call_arg_out_argument, parse_call_arg_expression,
        parse_call_arg_splat,   parse_call_arg_error,
    };
    CrNode *result = ((CrNode *)crystal_parse_call_argument(
        &ops, &context, self->lex.token.type, tok_kw(self, CRYSTAL_KW_OUT), self->lex.cursor.cur_, found_double_splat));
    if (failed(self))
        return NULL;
    --self->call_args_start_locations.len;
    return result;
}
static CrNode *parse_out(CrParser *self) {
    const CrLocation location = cr_location(self->lex.token);
    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(self))
        return NULL;
    const StrView name = value_s(self);
    CrNode *var = NULL;
    switch (self->lex.token.type) {
    case CRYSTAL_TOK_IDENT:
        var = var_node(self, name);
        push_var(self, var);
        if (failed(self))
            return NULL;
        break;
    case CRYSTAL_TOK_INSTANCE_VAR:
        var = make(self, CRYSTAL_NODE_InstanceVar);
        var->name = name;
        break;
    case CRYSTAL_TOK_UNDERSCORE:
        var = make(self, CRYSTAL_NODE_Underscore);
        break;
    default:
        fail_here(self, SV_LIT("expecting variable or instance variable after out"));
        return NULL;
    }
    at_end(at(var, cr_location(self->lex.token)), cr_token_end(&self->lex));
    cr_next(&self->lex);
    if (failed(self))
        return NULL;
    return at_end_node(at(unary(self, CRYSTAL_NODE_Out, var), location), var);
}
static CrNode *parse_generic_or_global_call(CrParser *self) {
    const CrLocation location = cr_location(self->lex.token);
    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(self))
        return NULL;
    if (self->lex.token.type == CRYSTAL_TOK_IDENT) {
        return set_visibility(self, parse_var_or_call(self, true, false, location));
    } else if (self->lex.token.type == CRYSTAL_TOK_CONST) {
        CrNode *ident = parse_generic_at(self, true, location, true);
        if (failed(self))
            return NULL;
        cr_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return NULL;
        return parse_custom_literal(self, ident);
    }
    unexpected_token(self, SV_LIT(""), NULL);
    return NULL;
}
typedef struct {
    CrParser *parser;
    CrNodes *types;
    bool proc;
} CrParseTypeListTailContext;
static CrystalTokenKind parse_type_list_tail_token(void *data) {
    if (failed(((CrParseTypeListTailContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    return ((CrParseTypeListTailContext *)data)->parser->lex.token.type;
}
static bool parse_type_list_tail_type_start(void *data) {
    if (failed(((CrParseTypeListTailContext *)data)->parser))
        return false;
    return type_start(((CrParseTypeListTailContext *)data)->parser, true);
}
static void parse_type_list_tail_next_type(void *data) {
    if (failed(((CrParseTypeListTailContext *)data)->parser))
        return;
    CrParseTypeListTailContext *c = ((CrParseTypeListTailContext *)data);
    CrParser *p = c->parser;
    cr_next_skip(&p->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(((CrParseTypeListTailContext *)data)->parser))
        return;
    CrNode *type = c->proc ? splat_type(p, false) : parse_atomic_type_with_suffix(p);
    if (failed(((CrParseTypeListTailContext *)data)->parser))
        return;
    arena_push(p->lex.arena, c->types, (type));
}
static bool parse_type_list_tail(CrParser *self, CrNodes *types, bool proc) {
    CrParseTypeListTailContext context = (CrParseTypeListTailContext){.parser = self, .types = types, .proc = proc};
    static const CrystalTypeListParseOps ops = {
        parse_type_list_tail_token,
        parse_type_list_tail_type_start,
        parse_type_list_tail_next_type,
    };
    return crystal_parse_type_list_tail(&ops, &context, proc);
}
static CrNode *parse_bare_proc_type(CrParser *self) {
    if (failed(self))
        return NULL;
    CrNode *type = splat_type(self, false);
    if (failed(self))
        return NULL;
    if (self->lex.token.type == CRYSTAL_TOK_OP_COMMA || self->lex.token.type == CRYSTAL_TOK_OP_MINUS_GT) {
        CrNodes input_types = nodes(self->lex.arena, (CrNode *[]){type}, 1);
        if (parse_type_list_tail(self, &input_types, true))
            return parse_proc_type_output(self, &input_types, cr_loc(type));
    }
    if (type->kind == CRYSTAL_NODE_Splat) {
        fail_at(self, SV_LIT("invalid type splat"), cr_loc(type));
        return NULL;
    }
    return type;
}
static CrNode *parse_union_type(CrParser *self) {
    CrNode *type = parse_atomic_type_with_suffix(self);
    if (failed(self))
        return NULL;
    if (self->lex.token.type != CRYSTAL_TOK_OP_BAR)
        return type;
    CrNodes types = nodes(self->lex.arena, (CrNode *[]){type}, 1);
    parse_type_list_tail(self, &types, false);
    if (failed(self))
        return NULL;
    CrNode *u = make(self, CRYSTAL_NODE_Union);
    CrNode *last = types.items[types.len - 1];
    u->exps = types;
    at_node(u, type);
    return at_end_node(u, last);
}
static CrNode *parse_atomic_type_with_suffix(CrParser *self) {
    CrNode *type = parse_atomic_type(self);
    if (failed(self))
        return NULL;
    return parse_type_suffix(self, type);
}
static CrNode *parse_atomic_type(CrParser *self) {
    const CrLocation location = cr_location(self->lex.token);
    const CrystalKeyword keyword =
        self->lex.token.vkind == CR_KEYWORD ? self->lex.token.kw : ((CrystalKeyword)CRYSTAL_KW_None);
    const StrView identifier = (self->lex.token.vkind == CR_STRING ? self->lex.token.str : SV_LIT(""));
    switch (crystal_atomic_type(self->lex.token.type, keyword, sv_make(identifier.ptr, identifier.len))) {
    case CRYSTAL_ATOMIC_TYPE_SELF:
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return NULL;
        return at(make(self, CRYSTAL_NODE_Self), location);
    case CRYSTAL_ATOMIC_TYPE_NILABLE_SELF:
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return NULL;
        return make_nilable_type(self, at(make(self, CRYSTAL_NODE_Self), location));
    case CRYSTAL_ATOMIC_TYPE_TYPEOF:
        return parse_typeof(self);
    case CRYSTAL_ATOMIC_TYPE_UNDERSCORE:
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return NULL;
        return at(make(self, CRYSTAL_NODE_Underscore), location);
    case CRYSTAL_ATOMIC_TYPE_GENERIC: {
        CrNode *type = parse_generic(self, false);
        if (failed(self))
            return NULL;
        cr_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return NULL;
        return type;
    }
    case CRYSTAL_ATOMIC_TYPE_TUPLE: {
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(self))
            return NULL;
        CrNode *type = NULL;
        if (named_tuple_start(self) || self->lex.token.type == CRYSTAL_TOK_DELIMITER_START) {
            type = make_named_tuple_type(self, parse_named_type_args(self, CRYSTAL_TOK_OP_RCURLY));
            if (failed(self))
                return NULL;
        } else {
            type = make_tuple_type(self, parse_union_types(self, CRYSTAL_TOK_OP_RCURLY, true));
            if (failed(self))
                return NULL;
        }
        check(self, CRYSTAL_TOK_OP_RCURLY);
        if (failed(self))
            return NULL;
        const CrLocation end_location = cr_token_end(&self->lex);
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return NULL;
        return at_end(at(type, location), end_location);
    }
    case CRYSTAL_ATOMIC_TYPE_PROC:
        return parse_proc_type_output(self, NULL, location);
    case CRYSTAL_ATOMIC_TYPE_GROUP:
        return parse_grouped_type(self, location);
    default:
        unexpected_token(self, SV_LIT(""), NULL);
        return NULL;
    }
}
typedef struct {
    CrParser *parser;
    CrLocation location;
    CrNodes inputs;
    CrNode *type;
} CrParseGroupedTypeContext;
static CrystalTokenKind parse_grouped_type_token(void *data) {
    if (failed(((CrParseGroupedTypeContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    return ((CrParseGroupedTypeContext *)data)->parser->lex.token.type;
}
static void parse_grouped_type_advance(void *data) {
    if (failed(((CrParseGroupedTypeContext *)data)->parser))
        return;
    cr_next_skip(&((CrParseGroupedTypeContext *)data)->parser->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(((CrParseGroupedTypeContext *)data)->parser))
        return;
}
static void parse_grouped_type_input(void *data, bool first) {
    if (failed(((CrParseGroupedTypeContext *)data)->parser))
        return;
    CrParseGroupedTypeContext *c = ((CrParseGroupedTypeContext *)data);
    CrParser *p = c->parser;
    CrNode *input = splat_type(p, false);
    if (failed(((CrParseGroupedTypeContext *)data)->parser))
        return;
    if (first && (input->kind == CRYSTAL_NODE_Union))
        at_end(at(input, c->location), cr_location(p->lex.token));
    arena_push(p->lex.arena, &c->inputs, (input));
}
static void parse_grouped_type_close(void *data) {
    if (failed(((CrParseGroupedTypeContext *)data)->parser))
        return;
    CrParser *p = ((CrParseGroupedTypeContext *)data)->parser;
    check(p, CRYSTAL_TOK_OP_RPAREN);
    if (failed(((CrParseGroupedTypeContext *)data)->parser))
        return;
    cr_next_skip(&p->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(((CrParseGroupedTypeContext *)data)->parser))
        return;
}
static void parse_grouped_type_output(void *data, bool arrow_inside) {
    if (failed(((CrParseGroupedTypeContext *)data)->parser))
        return;
    CrParseGroupedTypeContext *c = ((CrParseGroupedTypeContext *)data);
    const CrLocation start = arrow_inside ? cr_loc(c->inputs.items[0]) : c->location;
    c->type = parse_proc_type_output(c->parser, &c->inputs, start);
    if (failed(((CrParseGroupedTypeContext *)data)->parser))
        return;
}
static void parse_grouped_type_group(void *data) {
    if (failed(((CrParseGroupedTypeContext *)data)->parser))
        return;
    CrParseGroupedTypeContext *c = ((CrParseGroupedTypeContext *)data);
    c->type = c->inputs.items[0];
    if (c->type->kind == CRYSTAL_NODE_Splat) {
        fail_at(c->parser, SV_LIT("invalid type splat"), cr_loc(c->type));
        return;
    }
}
static CrNode *parse_grouped_type(CrParser *self, CrLocation location) {
    CrParseGroupedTypeContext context = (CrParseGroupedTypeContext){.parser = self, .location = location};
    static const CrystalGroupedTypeParseOps ops = {
        parse_grouped_type_token, parse_grouped_type_advance, parse_grouped_type_input,
        parse_grouped_type_close, parse_grouped_type_output,  parse_grouped_type_group,
    };
    crystal_parse_grouped_type(&ops, &context);
    if (failed(self))
        return NULL;
    return context.type;
}
typedef struct {
    CrParser *parser;
    bool allow_splats;
    CrNodes types;
} CrParseUnionTypesContext;
static CrystalTokenKind parse_union_types_token(void *data) {
    if (failed(((CrParseUnionTypesContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    return ((CrParseUnionTypesContext *)data)->parser->lex.token.type;
}
static void parse_union_types_advance(void *data) {
    if (failed(((CrParseUnionTypesContext *)data)->parser))
        return;
    cr_next_skip(&((CrParseUnionTypesContext *)data)->parser->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(((CrParseUnionTypesContext *)data)->parser))
        return;
}
static void parse_union_types_element(void *data) {
    if (failed(((CrParseUnionTypesContext *)data)->parser))
        return;
    CrParseUnionTypesContext *c = ((CrParseUnionTypesContext *)data);
    CrParser *p = c->parser;
    arena_push(p->lex.arena, &c->types, (c->allow_splats ? splat_type(p, false) : parse_union_type(p)));
    if (failed(((CrParseUnionTypesContext *)data)->parser))
        return;
}
static CrNodes parse_union_types(CrParser *self, CrystalTokenKind end_tok, bool allow_splats) {
    CrParseUnionTypesContext context = (CrParseUnionTypesContext){.parser = self, .allow_splats = allow_splats};
    static const CrystalCommaListParseOps ops = {
        parse_union_types_token,
        parse_union_types_advance,
        parse_union_types_element,
    };
    crystal_parse_comma_list(&ops, &context, end_tok, true);
    if (failed(self))
        return (CrNodes){0};
    return context.types;
}
static CrNode *parse_generic(CrParser *self, bool expression) {
    const CrLocation location = cr_location(self->lex.token);
    bool global = false;
    if (self->lex.token.type == CRYSTAL_TOK_OP_COLON_COLON) {
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(self))
            return NULL;
        global = true;
    }
    return parse_generic_at(self, global, location, expression);
}
static CrNode *parse_generic_at(CrParser *self, bool global, CrLocation location, bool expression) {
    CrNode *path = parse_path_at(self, global, location);
    if (failed(self))
        return NULL;
    CrNode *type = parse_type_args(self, path);
    if (failed(self))
        return NULL;
    while (expression && self->lex.token.type == CRYSTAL_TOK_OP_QUESTION) {
        const CrLocation end_location = cr_token_end(&self->lex);
        cr_next(&self->lex);
        if (failed(self))
            return NULL;
        type = at_end(make_nilable_expression(self, type), end_location);
    }
    return type;
}
static CrNode *parse_path(CrParser *self) {
    const CrLocation location = cr_location(self->lex.token);
    bool global = false;
    if (self->lex.token.type == CRYSTAL_TOK_OP_COLON_COLON) {
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(self))
            return NULL;
        global = true;
    }
    return parse_path_at(self, global, location);
}
typedef struct {
    CrParser *parser;
    CrStrings names;
    CrLocation end;
} CrParsePathAtContext;
static CrystalTokenKind parse_path_at_segment(void *data) {
    if (failed(((CrParsePathAtContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    CrParsePathAtContext *c = ((CrParsePathAtContext *)data);
    CrParser *p = c->parser;
    arena_push(p->lex.arena, &c->names, (check_const(p)));
    if (failed(((CrParsePathAtContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    c->end = cr_token_end(&p->lex);
    p->lex.wants_regex = false;
    cr_next(&p->lex);
    if (failed(((CrParsePathAtContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    return p->lex.token.type;
}
static void parse_path_at_separator(void *data) {
    if (failed(((CrParsePathAtContext *)data)->parser))
        return;
    cr_next_skip(&((CrParsePathAtContext *)data)->parser->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(((CrParsePathAtContext *)data)->parser))
        return;
}
static CrNode *parse_path_at(CrParser *self, bool global, CrLocation location) {
    CrParsePathAtContext context = (CrParsePathAtContext){.parser = self};
    static const CrystalPathParseOps ops = {
        parse_path_at_segment,
        parse_path_at_separator,
    };
    crystal_parse_path_segments(&ops, &context);
    if (failed(self))
        return NULL;
    CrNode *path = make(self, CRYSTAL_NODE_Path);
    path->names = context.names;
    path->global = global;
    return at_end(at(path, location), context.end);
}
typedef struct {
    CrParser *parser;
    CrNodes *args;
} CrParseTypeArgsContext;
static CrystalTokenKind parse_type_args_token(void *data) {
    if (failed(((CrParseTypeArgsContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    return ((CrParseTypeArgsContext *)data)->parser->lex.token.type;
}
static void parse_type_args_advance(void *data) {
    if (failed(((CrParseTypeArgsContext *)data)->parser))
        return;
    cr_next_skip(&((CrParseTypeArgsContext *)data)->parser->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(((CrParseTypeArgsContext *)data)->parser))
        return;
}
static CrystalNodeKind parse_type_args_argument(void *data) {
    if (failed(((CrParseTypeArgsContext *)data)->parser))
        return 0;
    CrParseTypeArgsContext *c = ((CrParseTypeArgsContext *)data);
    CrParser *p = c->parser;
    CrNode *argument = splat_type(p, true);
    if (failed(((CrParseTypeArgsContext *)data)->parser))
        return 0;
    arena_push(p->lex.arena, c->args, (argument));
    return argument->kind;
}
static CrNode *parse_type_args(CrParser *self, CrNode *name) {
    if (self->lex.token.type != CRYSTAL_TOK_OP_LPAREN)
        return name;

    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(self))
        return NULL;
    CrNodes args = (CrNodes){0};
    CrNodes named_args = (CrNodes){0};
    bool has_named = false;
    if (named_tuple_start(self) || string_literal_start(self)) {
        named_args = parse_named_type_args(self, CRYSTAL_TOK_OP_RPAREN);
        if (failed(self))
            return NULL;
        has_named = true;
    } else {
        CrParseTypeArgsContext context = (CrParseTypeArgsContext){.parser = self, .args = &args};
        static const CrystalGenericArgsParseOps ops = {
            parse_type_args_token,
            parse_type_args_advance,
            parse_type_args_argument,
        };
        if (crystal_parse_generic_arguments(&ops, &context)) {
            args = nodes(self->lex.arena, (CrNode *[]){parse_proc_type_output(self, &args, cr_loc(args.items[0]))}, 1);
            if (failed(self))
                return NULL;
        }
    }

    cr_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(self))
        return NULL;
    check(self, CRYSTAL_TOK_OP_RPAREN);
    if (failed(self))
        return NULL;
    const CrLocation end_location = cr_token_end(&self->lex);
    cr_next(&self->lex);
    if (failed(self))
        return NULL;

    CrNode *g = make(self, CRYSTAL_NODE_Generic);
    g->name_node = name;
    g->exps = args;
    if (has_named) {
        g->named_args = named_args;
        g->has_named_args = true;
    }
    at_node(g, name);
    return at_end(g, end_location);
}
static CrNodes parse_named_type_args(CrParser *self, CrystalTokenKind end_tok) {
    CrNodes named_args = (CrNodes){0};
    while (self->lex.token.type != end_tok) {
        const CrLocation name_location = cr_location(self->lex.token);
        StrView name = SV_LIT("");
        if (named_tuple_start(self)) {
            name = value_s(self);
            cr_next(&self->lex);
            if (failed(self))
                return (CrNodes){0};
        } else if (string_literal_start(self)) {
            name = parse_string_without_interpolation(self, SV_LIT("named argument"), true);
            if (failed(self))
                return (CrNodes){0};
        } else {
            fail_token(self,
                       cr_concat(self->lex.arena,
                                 cr_concat(self->lex.arena,
                                           cr_concat(self->lex.arena, SV_LIT("expected '"),
                                                     sv_from_cstr(crystal_token_name(end_tok))),
                                           SV_LIT("' or named argument, not ")),
                                 cr_spelling(self->lex.arena, self->lex.token)),
                       self->lex.token, 0);
            return (CrNodes){0};
        }
        switch (crystal_check_argument_name(sv_make(name.ptr, name.len), named_args.len, argument_name_at, &named_args,
                                            true)) {
        case CRYSTAL_ARGUMENT_NAME_EMPTY:
            fail_at(self, SV_LIT("named argument cannot have an empty name"), name_location);
            return (CrNodes){0};
        case CRYSTAL_ARGUMENT_NAME_DUPLICATE:
            fail_token(self, cr_concat(self->lex.arena, SV_LIT("duplicated key: "), name), self->lex.token, 0);
            return (CrNodes){0};
        case CRYSTAL_ARGUMENT_NAME_OK:
            break;
        }
        check(self, CRYSTAL_TOK_OP_COLON);
        if (failed(self))
            return (CrNodes){0};
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(self))
            return (CrNodes){0};
        CrNode *type = parse_bare_proc_type(self);
        if (failed(self))
            return (CrNodes){0};
        CrNode *na = make(self, CRYSTAL_NODE_NamedArgument);
        na->name = name;
        na->value_node = type;
        arena_push(self->lex.arena, &named_args, (at(na, name_location)));
        cr_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return (CrNodes){0};
        if (self->lex.token.type != CRYSTAL_TOK_OP_COMMA) {
            cr_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
            if (failed(self))
                return (CrNodes){0};
            check(self, end_tok);
            if (failed(self))
                return (CrNodes){0};
            break;
        }
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(self))
            return (CrNodes){0};
    }
    return named_args;
}
static CrNode *parse_type_arg(CrParser *self) {
    const CrystalKeyword keyword =
        self->lex.token.vkind == CR_KEYWORD ? self->lex.token.kw : ((CrystalKeyword)CRYSTAL_KW_None);
    const CrystalNodeKind kind = crystal_type_argument_kind(self->lex.token.type, keyword);
    switch (kind) {
    case CRYSTAL_NODE_NumberLiteral: {
        CrNode *num = make(self, kind);
        num->value = value_s(self);
        num->number_kind = self->lex.token.number_kind;
        at(num, cr_location(self->lex.token));
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return NULL;
        return num;
    }
    case CRYSTAL_NODE_SizeOf:
    case CRYSTAL_NODE_InstanceSizeOf:
    case CRYSTAL_NODE_AlignOf:
    case CRYSTAL_NODE_InstanceAlignOf:
        return parse_sizeof(self, kind);
    case CRYSTAL_NODE_OffsetOf:
        return parse_offsetof(self);
    default:
        return parse_union_type(self);
    }
}
typedef struct {
    CrParser *parser;
    CrNode *type;
    CrNode *size;
    CrLocation end;
} CrParseTypeSuffixContext;
static CrystalTokenKind parse_type_suffix_token(void *data) {
    if (failed(((CrParseTypeSuffixContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    CrParseTypeSuffixContext *c = ((CrParseTypeSuffixContext *)data);
    c->end = cr_token_end(&c->parser->lex);
    return c->parser->lex.token.type;
}
static void parse_type_suffix_advance(void *data, bool newline) {
    if (failed(((CrParseTypeSuffixContext *)data)->parser))
        return;
    CrParser *p = ((CrParseTypeSuffixContext *)data)->parser;
    if (newline) {
        cr_next_skip(&p->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(((CrParseTypeSuffixContext *)data)->parser))
            return;
    } else {
        cr_next_skip(&p->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(((CrParseTypeSuffixContext *)data)->parser))
            return;
    }
}
static void parse_type_suffix_metaclass_end(void *data) {
    if (failed(((CrParseTypeSuffixContext *)data)->parser))
        return;
    CrParseTypeSuffixContext *c = ((CrParseTypeSuffixContext *)data);
    expect_keyword(c->parser, CRYSTAL_KW_CLASS);
    if (failed(((CrParseTypeSuffixContext *)data)->parser))
        return;
    c->end = cr_token_end(&c->parser->lex);
}
static void parse_type_suffix_array_size(void *data) {
    if (failed(((CrParseTypeSuffixContext *)data)->parser))
        return;
    CrParseTypeSuffixContext *c = ((CrParseTypeSuffixContext *)data);
    c->size = parse_type_arg(c->parser);
    if (failed(((CrParseTypeSuffixContext *)data)->parser))
        return;
}
static void parse_type_suffix_array_end(void *data) {
    if (failed(((CrParseTypeSuffixContext *)data)->parser))
        return;
    CrParseTypeSuffixContext *c = ((CrParseTypeSuffixContext *)data);
    cr_skip(&c->parser->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(((CrParseTypeSuffixContext *)data)->parser))
        return;
    check(c->parser, CRYSTAL_TOK_OP_RSQUARE);
    if (failed(((CrParseTypeSuffixContext *)data)->parser))
        return;
    c->end = cr_token_end(&c->parser->lex);
}
static void parse_type_suffix_apply(void *data, CrystalTokenKind suffix) {
    if (failed(((CrParseTypeSuffixContext *)data)->parser))
        return;
    CrParseTypeSuffixContext *c = ((CrParseTypeSuffixContext *)data);
    CrParser *p = c->parser;
    CrNode *wrapped = NULL;
    switch (suffix) {
    case CRYSTAL_TOK_OP_PERIOD:
        wrapped = make(p, CRYSTAL_NODE_Metaclass);
        wrapped->name_node = c->type;
        at_node(wrapped, c->type);
        break;
    case CRYSTAL_TOK_OP_QUESTION:
        wrapped = make_nilable_type(p, c->type);
        break;
    case CRYSTAL_TOK_OP_STAR:
        wrapped = make_pointer_type(p, c->type);
        break;
    case CRYSTAL_TOK_OP_STAR_STAR:
        wrapped = make_pointer_type(p, make_pointer_type(p, c->type));
        break;
    case CRYSTAL_TOK_OP_LSQUARE:
        wrapped = make_static_array_type(p, c->type, c->size);
        break;
    default:
        return;
    }
    c->type = at_end(wrapped, c->end);
}
static CrNode *parse_type_suffix(CrParser *self, CrNode *type) {
    if (failed(self))
        return NULL;
    CrParseTypeSuffixContext context = (CrParseTypeSuffixContext){.parser = self, .type = type};
    static const CrystalTypeSuffixParseOps ops = {
        parse_type_suffix_token,      parse_type_suffix_advance,   parse_type_suffix_metaclass_end,
        parse_type_suffix_array_size, parse_type_suffix_array_end, parse_type_suffix_apply,
    };
    crystal_parse_type_suffixes(&ops, &context);
    if (failed(self))
        return NULL;
    return context.type;
}
static CrNode *parse_proc_type_output(CrParser *self, const CrNodes *input_types, CrLocation location) {
    const bool has_output_type = type_start(self, false);
    check(self, CRYSTAL_TOK_OP_MINUS_GT);
    if (failed(self))
        return NULL;
    CrLocation end_location = cr_token_end(&self->lex);
    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(self))
        return NULL;
    CrNode *output_type = NULL;
    if (has_output_type) {
        cr_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(self))
            return NULL;
        output_type = parse_union_type(self);
        if (failed(self))
            return NULL;
        end_location = cr_end_loc(output_type);
    }
    CrNode *p = make(self, CRYSTAL_NODE_ProcNotation);
    if (input_types) {
        p->exps = (*input_types);
        p->has_exps = true;
    }
    p->right = output_type;
    return at_end(at(p, location), end_location);
}
static CrNode *make_nilable_type(CrParser *self, CrNode *type) {
    CrNode *nil = at_node(path_global(self, SV_LIT("Nil")), type);
    CrNode *u = make(self, CRYSTAL_NODE_Union);
    u->exps = nodes(self->lex.arena, (CrNode *[]){type, nil}, 2);
    return at_node(u, type);
}
static CrNode *make_nilable_expression(CrParser *self, CrNode *type) {
    CrNode *g = make(self, CRYSTAL_NODE_Generic);
    g->name_node = at_node(path_global(self, SV_LIT("Union")), type);
    g->exps = nodes(self->lex.arena, (CrNode *[]){type, at_node(path_global(self, SV_LIT("Nil")), type)}, 2);
    at_node(g, type);
    g->suffix = CR_SUFFIX_QUESTION;
    return g;
}
static CrNode *make_pointer_type(CrParser *self, CrNode *type) {
    CrNode *g = make(self, CRYSTAL_NODE_Generic);
    g->name_node = at_node(path_global(self, SV_LIT("Pointer")), type);
    g->exps = nodes(self->lex.arena, (CrNode *[]){type}, 1);
    at_node(g, type);
    g->suffix = CR_SUFFIX_ASTERISK;
    return g;
}
static CrNode *make_static_array_type(CrParser *self, CrNode *type, CrNode *size) {
    CrNode *g = make(self, CRYSTAL_NODE_Generic);
    g->name_node = at_node(path_global(self, SV_LIT("StaticArray")), type);
    g->exps = nodes(self->lex.arena, (CrNode *[]){type, size}, 2);
    at_node(g, type);
    g->suffix = CR_SUFFIX_BRACKET;
    return g;
}
static CrNode *make_tuple_type(CrParser *self, CrNodes types) {
    CrNode *g = make(self, CRYSTAL_NODE_Generic);
    g->name_node = path_global(self, SV_LIT("Tuple"));
    g->exps = types;
    return g;
}
static CrNode *make_named_tuple_type(CrParser *self, CrNodes named_args) {
    CrNode *g = make(self, CRYSTAL_NODE_Generic);
    g->name_node = path_global(self, SV_LIT("NamedTuple"));
    g->named_args = named_args;
    g->has_named_args = true;
    return g;
}
static bool type_start(CrParser *self, bool consume_newlines) { return probe_type(self, consume_newlines); }
static CrystalTokenKind type_start_here_token(const void *data) {
    if (failed(((const CrParser *)data)))
        return CRYSTAL_TOK_EOF_;
    return ((const CrParser *)data)->lex.token.type;
}
static CrystalKeyword type_start_here_keyword(const void *data) {
    if (failed(((const CrParser *)data)))
        return 0;
    CrToken token = ((const CrParser *)data)->lex.token;
    return token.vkind == CR_KEYWORD ? token.kw : CRYSTAL_KW_None;
}
static bool type_start_here_named_tuple(void *data) {
    if (failed(((CrParser *)data)))
        return false;
    return named_tuple_start(((CrParser *)data));
}
static bool type_start_here_nullable_self(const void *data) {
    if (failed(((const CrParser *)data)))
        return false;
    return value_is_str(((const CrParser *)data), "self?");
}
static void type_start_here_move(void *data, CrystalParseTypeMove move) {
    if (failed(((CrParser *)data)))
        return;
    CrParser *parser = ((CrParser *)data);
    switch (move) {
    case CRYSTAL_TYPE_NEXT:
        cr_next(&parser->lex);
        if (failed(((CrParser *)data)))
            return;
        break;
    case CRYSTAL_TYPE_NEXT_SPACE:
        cr_next_skip(&parser->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(((CrParser *)data)))
            return;
        break;
    case CRYSTAL_TYPE_NEXT_LINE:
        cr_next_skip(&parser->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(((CrParser *)data)))
            return;
        break;
    case CRYSTAL_TYPE_SKIP_SPACE:
        cr_skip(&parser->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(((CrParser *)data)))
            return;
        break;
    }
}
static bool type_start_here(CrParser *self) {
    static const CrystalParseTypeOps ops = {
        type_start_here_token,         type_start_here_keyword, type_start_here_named_tuple,
        type_start_here_nullable_self, type_start_here_move,
    };
    return crystal_parse_type_start(&ops, self);
}
typedef struct {
    CrParser *parser;
    CrNodes expressions;
} CrParseTypeofContext;
static CrystalTokenKind parse_typeof_token(void *data) {
    if (failed(((CrParseTypeofContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    return ((CrParseTypeofContext *)data)->parser->lex.token.type;
}
static void parse_typeof_advance(void *data) {
    if (failed(((CrParseTypeofContext *)data)->parser))
        return;
    cr_next_skip(&((CrParseTypeofContext *)data)->parser->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(((CrParseTypeofContext *)data)->parser))
        return;
}
static void parse_typeof_element(void *data) {
    if (failed(((CrParseTypeofContext *)data)->parser))
        return;
    CrParseTypeofContext *c = ((CrParseTypeofContext *)data);
    arena_push(c->parser->lex.arena, &c->expressions, (parse_op_assign(c->parser, true, true)));
    if (failed(((CrParseTypeofContext *)data)->parser))
        return;
}
static CrNode *parse_typeof(CrParser *self) {
    const CrLocation location = cr_location(self->lex.token);
    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(self))
        return NULL;
    check(self, CRYSTAL_TOK_OP_LPAREN);
    if (failed(self))
        return NULL;
    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(self))
        return NULL;
    if (self->lex.token.type == CRYSTAL_TOK_OP_RPAREN) {
        fail_here(self, SV_LIT("missing typeof argument"));
        return NULL;
    }
    if (true)
        push_scope(self, true);
    CrParseTypeofContext context = (CrParseTypeofContext){.parser = self};
    static const CrystalCommaListParseOps ops = {
        parse_typeof_token,
        parse_typeof_advance,
        parse_typeof_element,
    };
    crystal_parse_comma_list(&ops, &context, CRYSTAL_TOK_OP_RPAREN, true);
    if (failed(self))
        return NULL;
    if (self->lex.token.type != CRYSTAL_TOK_OP_RPAREN) {
        cr_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(self))
            return NULL;
        check(self, CRYSTAL_TOK_OP_RPAREN);
        if (failed(self))
            return NULL;
    }
    const CrLocation end_location = cr_token_end(&self->lex);
    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(self))
        return NULL;
    CrNode *t = make(self, CRYSTAL_NODE_TypeOf);
    t->exps = context.expressions;
    CrNode *scope_result = at_end(at(t, location), end_location);
    if (true)
        --self->var_scopes.len;
    return scope_result;
}
static CrNode *parse_visibility_modifier(CrParser *self, CrVisibility modifier) {
    bool has_doc = 0;
    const StrView doc = doc_or_empty(self, &has_doc);
    const CrLocation location = cr_location(self->lex.token);
    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(self))
        return NULL;
    CrNode *exp = parse_op_assign(self, true, true);
    if (failed(self))
        return NULL;
    CrNode *m = make(self, CRYSTAL_NODE_VisibilityModifier);
    m->modifier = modifier;
    m->exp = exp;
    at(m, location);
    cr_assign_doc(m, has_doc, doc);
    cr_assign_doc(exp, has_doc, doc);
    return m;
}
static CrNode *parse_asm(CrParser *self) {
    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(self))
        return NULL;
    check(self, CRYSTAL_TOK_OP_LPAREN);
    if (failed(self))
        return NULL;
    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(self))
        return NULL;
    const StrView text = parse_string_without_interpolation(self, SV_LIT("asm"), true);
    if (failed(self))
        return NULL;
    cr_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(self))
        return NULL;

    bool volatile_ = false, alignstack = false, intel = false, can_throw = false;
    CrNodes outputs = {0}, inputs = {0};
    bool has_outputs = false, has_inputs = false, has_clobbers = false;
    CrStrings clobbers = (CrStrings){0};

    int part_index = 0;
    while (self->lex.token.type != CRYSTAL_TOK_OP_RPAREN) {
        if (self->lex.token.type == CRYSTAL_TOK_OP_COLON_COLON) {
            cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
            if (failed(self))
                return NULL;
            part_index += 2;
        } else if (self->lex.token.type == CRYSTAL_TOK_OP_COLON) {
            cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
            if (failed(self))
                return NULL;
            part_index += 1;
        } else {
            unexpected_token(self, SV_LIT(""), NULL);
            return NULL;
        }
        bool stop = false;
        switch (part_index) {
        case 1:
            if (self->lex.token.type == CRYSTAL_TOK_DELIMITER_START) {
                outputs = parse_asm_operands(self);
                if (failed(self))
                    return NULL;
                has_outputs = true;
            }
            break;
        case 2:
            if (self->lex.token.type == CRYSTAL_TOK_DELIMITER_START) {
                inputs = parse_asm_operands(self);
                if (failed(self))
                    return NULL;
                has_inputs = true;
            }
            break;
        case 3:
            if (self->lex.token.type == CRYSTAL_TOK_DELIMITER_START) {
                clobbers = parse_asm_clobbers(self);
                if (failed(self))
                    return NULL;
                has_clobbers = true;
            }
            break;
        case 4:
            if (self->lex.token.type == CRYSTAL_TOK_DELIMITER_START) {
                parse_asm_options(self, &volatile_, &alignstack, &intel, &can_throw);
                if (failed(self))
                    return NULL;
            }
            break;
        default:
            stop = true;
        }
        if (stop)
            break;
    }

    check(self, CRYSTAL_TOK_OP_RPAREN);
    if (failed(self))
        return NULL;
    const CrLocation end_location = cr_token_end(&self->lex);
    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(self))
        return NULL;

    CrNode *a = make(self, CRYSTAL_NODE_Asm);
    a->value = text;
    if (has_outputs) {
        a->exps = outputs;
        a->has_exps = true;
    }
    if (has_inputs) {
        a->exps2 = inputs;
        a->has_exps2 = true;
    }
    if (has_clobbers) {
        a->names = clobbers;
        a->has_names = true;
    }
    a->volatile_ = volatile_;
    a->alignstack = alignstack;
    a->intel = intel;
    a->can_throw = can_throw;
    return at_end(a, end_location);
}
static CrNodes parse_asm_operands(CrParser *self) {
    CrNodes operands = (CrNodes){0};
    while (true) {
        arena_push(self->lex.arena, &operands, (parse_asm_operand(self)));
        if (failed(self))
            return (CrNodes){0};
        if (self->lex.token.type == CRYSTAL_TOK_OP_COMMA) {
            cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
            if (failed(self))
                return (CrNodes){0};
        }
        if (self->lex.token.type != CRYSTAL_TOK_DELIMITER_START)
            break;
    }
    return operands;
}
static CrNode *parse_asm_operand(CrParser *self) {
    const StrView text = parse_string_without_interpolation(self, SV_LIT("constraint"), true);
    if (failed(self))
        return NULL;
    check(self, CRYSTAL_TOK_OP_LPAREN);
    if (failed(self))
        return NULL;
    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(self))
        return NULL;
    CrNode *exp = parse_expression(self);
    if (failed(self))
        return NULL;
    check(self, CRYSTAL_TOK_OP_RPAREN);
    if (failed(self))
        return NULL;
    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(self))
        return NULL;
    CrNode *o = make(self, CRYSTAL_NODE_AsmOperand);
    o->value = text;
    o->exp = exp;
    return o;
}
static CrStrings parse_asm_clobbers(CrParser *self) {
    CrStrings clobbers = (CrStrings){0};
    while (true) {
        arena_push(self->lex.arena, &clobbers, (parse_string_without_interpolation(self, SV_LIT("asm clobber"), true)));
        if (failed(self))
            return (CrStrings){0};
        cr_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(self))
            return (CrStrings){0};
        if (self->lex.token.type == CRYSTAL_TOK_OP_COMMA) {
            cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
            if (failed(self))
                return (CrStrings){0};
        }
        if (self->lex.token.type != CRYSTAL_TOK_DELIMITER_START)
            break;
    }
    return clobbers;
}
static void parse_asm_options(CrParser *self, bool *volatile_, bool *alignstack, bool *intel, bool *can_throw) {
    while (true) {
        const CrLocation location = cr_location(self->lex.token);
        const StrView option = parse_string_without_interpolation(self, SV_LIT("asm option"), true);
        if (failed(self))
            return;
        cr_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(self))
            return;
        if (sv_eq(option, SV_LIT("volatile"))) {
            (*volatile_) = true;
        } else if (sv_eq(option, SV_LIT("alignstack"))) {
            (*alignstack) = true;
        } else if (sv_eq(option, SV_LIT("intel"))) {
            (*intel) = true;
        } else if (sv_eq(option, SV_LIT("unwind"))) {
            (*can_throw) = true;
        } else {
            fail_at(self, cr_concat(self->lex.arena, SV_LIT("unknown asm option: "), option), location);
            return;
        }
        if (self->lex.token.type == CRYSTAL_TOK_OP_COMMA) {
            cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
            if (failed(self))
                return;
        }
        if (self->lex.token.type != CRYSTAL_TOK_DELIMITER_START)
            break;
    }
}
static CrNode *parse_yield_with_scope(CrParser *self) {
    const CrLocation location = cr_location(self->lex.token);
    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(self))
        return NULL;
    self->stop_on_yield++;
    if (self->block_arity < 0)
        self->block_arity = 1;
    CrNode *scope = parse_op_assign(self, true, true);
    if (failed(self))
        return NULL;
    self->stop_on_yield--;
    cr_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(self))
        return NULL;
    expect_keyword(self, CRYSTAL_KW_YIELD);
    if (failed(self))
        return NULL;
    return parse_yield(self, scope, location);
}
static CrNode *parse_yield(CrParser *self, CrNode *scope, CrLocation location_opt) {
    const CrLocation location = location_opt.line ? location_opt : cr_location(self->lex.token);
    CrLocation end_location = cr_token_end(&self->lex);
    cr_next(&self->lex);
    if (failed(self))
        return NULL;

    bool saved_stop = self->stop_on_do;
    self->stop_on_do = false;
    CrCallArgs *call_args = parse_call_args(self, false, false, true);
    if (failed(self))
        return NULL;
    self->stop_on_do = saved_stop;
    CrNodes args = (CrNodes){0};
    bool has_args = false;
    if (call_args) {
        args = call_args->args;
        has_args = call_args->has_args;
        end_location = (CrLocation){0};
    }

    self->block_arity = crystal_yield_arity(self->block_arity, has_args, args.len);

    CrNode *y = make(self, CRYSTAL_NODE_Yield);
    y->exps = args;
    y->scope = scope;
    y->has_parentheses = call_args && call_args->has_parentheses;
    return at_end(at(y, location), end_location);
}
static CrNode *parse_control_expression(CrParser *self, CrystalNodeKind klass) {
    const CrLocation end_location = cr_token_end(&self->lex);
    cr_next(&self->lex);
    if (failed(self))
        return NULL;

    bool saved_stop = self->stop_on_do;
    self->stop_on_do = false;
    CrCallArgs *call_args = parse_call_args(self, false, true, true);
    if (failed(self))
        return NULL;
    self->stop_on_do = saved_stop;
    CrNodes args = (CrNodes){0};
    if (call_args)
        args = call_args->args;

    const CrystalNodeKind first_kind = (!args.len) ? CRYSTAL_NODE_Nop : args.items[0]->kind;
    switch (crystal_control_value(args.len, first_kind)) {
    case CRYSTAL_CONTROL_SINGLE_VALUE:
        return unary(self, klass, args.items[0]);
    case CRYSTAL_CONTROL_TUPLE_VALUE: {
        CrNode *tuple = make(self, CRYSTAL_NODE_TupleLiteral);
        CrNode *first = args.items[0];
        CrNode *last = args.items[args.len - 1];
        tuple->exps = args;
        at_node(tuple, first);
        at_end_node(tuple, last);
        return unary(self, klass, tuple);
    }
    default:
        return at_end(unary(self, klass, NULL), end_location);
    }
}
static CrNode *parse_lib(CrParser *self) { return parse_member_declaration(self, true); }
typedef struct {
    CrParser *parser;
    CrNode *name;
    CrNode *restriction;
    CrNode *body;
    CrNodes members;
    CrLocation name_location;
    CrLocation end_location;
} CrParseMemberDeclarationContext;
static void parse_member_declaration_name(void *data) {
    if (failed(((CrParseMemberDeclarationContext *)data)->parser))
        return;
    CrParseMemberDeclarationContext *c = ((CrParseMemberDeclarationContext *)data);
    CrParser *p = c->parser;
    cr_next_skip(&p->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(((CrParseMemberDeclarationContext *)data)->parser))
        return;
    c->name_location = cr_location(p->lex.token);
    c->name = parse_path(p);
    if (failed(((CrParseMemberDeclarationContext *)data)->parser))
        return;
}
static CrystalTokenKind parse_member_declaration_after_name(void *data) {
    if (failed(((CrParseMemberDeclarationContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    CrParser *p = ((CrParseMemberDeclarationContext *)data)->parser;
    cr_skip(&p->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(((CrParseMemberDeclarationContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    return p->lex.token.type;
}
static void parse_member_declaration_base_type(void *data) {
    if (failed(((CrParseMemberDeclarationContext *)data)->parser))
        return;
    CrParseMemberDeclarationContext *c = ((CrParseMemberDeclarationContext *)data);
    CrParser *p = c->parser;
    cr_next_skip(&p->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(((CrParseMemberDeclarationContext *)data)->parser))
        return;
    c->restriction = parse_path(p);
    if (failed(((CrParseMemberDeclarationContext *)data)->parser))
        return;
    cr_skip(&p->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(((CrParseMemberDeclarationContext *)data)->parser))
        return;
}
static void parse_member_declaration_statement_end(void *data, bool library) {
    if (failed(((CrParseMemberDeclarationContext *)data)->parser))
        return;
    CrParser *p = ((CrParseMemberDeclarationContext *)data)->parser;
    if (library) {
        check_any(p, kStatementEnd);
        if (failed(((CrParseMemberDeclarationContext *)data)->parser))
            return;
    } else {
        check_any(p, (CrTokens){(CrystalTokenKind[]){CRYSTAL_TOK_OP_SEMICOLON, CRYSTAL_TOK_NEWLINE}, 2});
        if (failed(((CrParseMemberDeclarationContext *)data)->parser))
            return;
    }
    cr_skip(&p->lex, CRYSTAL_LEX_SKIP_STATEMENT);
    if (failed(((CrParseMemberDeclarationContext *)data)->parser))
        return;
}
static void parse_member_declaration_body(void *data, bool library) {
    if (failed(((CrParseMemberDeclarationContext *)data)->parser))
        return;
    CrParseMemberDeclarationContext *c = ((CrParseMemberDeclarationContext *)data);
    CrParser *p = c->parser;
    if (library) {
        bool old_has = p->has_visibility;
        CrVisibility old = p->visibility;
        p->has_visibility = false;
        c->body = expressions_from(p, parse_lib_body_expressions(p));
        if (failed(((CrParseMemberDeclarationContext *)data)->parser))
            return;
        p->has_visibility = old_has;
        p->visibility = old;
    } else {
        c->members = parse_enum_body_expressions(p);
        if (failed(((CrParseMemberDeclarationContext *)data)->parser))
            return;
    }
}
static void parse_member_declaration_finish(void *data) {
    if (failed(((CrParseMemberDeclarationContext *)data)->parser))
        return;
    CrParseMemberDeclarationContext *c = ((CrParseMemberDeclarationContext *)data);
    CrParser *p = c->parser;
    expect_keyword(p, CRYSTAL_KW_END);
    if (failed(((CrParseMemberDeclarationContext *)data)->parser))
        return;
    c->end_location = cr_token_end(&p->lex);
    cr_next_skip(&p->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(((CrParseMemberDeclarationContext *)data)->parser))
        return;
}
static CrNode *parse_member_declaration(CrParser *self, bool library) {
    const CrLocation location = cr_location(self->lex.token);
    bool has_doc = 0;
    const StrView doc = doc_or_empty(self, &has_doc);
    CrParseMemberDeclarationContext context = (CrParseMemberDeclarationContext){.parser = self};
    static const CrystalMemberDeclarationParseOps ops = {
        parse_member_declaration_name,          parse_member_declaration_after_name, parse_member_declaration_base_type,
        parse_member_declaration_statement_end, parse_member_declaration_body,       parse_member_declaration_finish,
    };
    crystal_parse_member_declaration(&ops, &context, library);
    if (failed(self))
        return NULL;
    CrNode *node = make(self, library ? CRYSTAL_NODE_LibDef : CRYSTAL_NODE_EnumDef);
    node->name_node = context.name;
    if (library) {
        node->body = context.body;
        node->name_location = context.name_location;
    } else {
        node->exps = context.members;
        node->restriction = context.restriction;
    }
    cr_assign_doc(node, has_doc, doc);
    return at_end(at(node, location), context.end_location);
}
static CrNode *parse_lib_body(CrParser *self) {
    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_STATEMENT);
    if (failed(self))
        return NULL;
    return expressions_from(self, parse_lib_body_expressions(self));
}
static CrNodes parse_lib_body_expressions(CrParser *self) { return parse_declaration_members(self, true); }
typedef struct {
    CrParser *parser;
    bool library;
    CrNodes members;
} CrParseDeclarationMembersContext;
static void parse_declaration_members_skip(void *data) {
    if (failed(((CrParseDeclarationMembersContext *)data)->parser))
        return;
    cr_skip(&((CrParseDeclarationMembersContext *)data)->parser->lex, CRYSTAL_LEX_SKIP_STATEMENT);
    if (failed(((CrParseDeclarationMembersContext *)data)->parser))
        return;
}
static bool parse_declaration_members_end(void *data) {
    if (failed(((CrParseDeclarationMembersContext *)data)->parser))
        return true;
    return end_token(((CrParseDeclarationMembersContext *)data)->parser);
}
static void parse_declaration_members_member(void *data) {
    if (failed(((CrParseDeclarationMembersContext *)data)->parser))
        return;
    CrParseDeclarationMembersContext *c = ((CrParseDeclarationMembersContext *)data);
    CrNode *member = c->library ? parse_lib_body_exp(c->parser) : parse_enum_member(c->parser);
    if (failed(((CrParseDeclarationMembersContext *)data)->parser))
        return;
    if (member)
        arena_push(c->parser->lex.arena, &c->members, (member));
}
static CrNodes parse_declaration_members(CrParser *self, bool library) {
    CrParseDeclarationMembersContext context = (CrParseDeclarationMembersContext){.parser = self, .library = library};
    static const CrystalDeclarationBodyOps ops = {
        parse_declaration_members_skip,
        parse_declaration_members_end,
        parse_declaration_members_member,
    };
    crystal_parse_declaration_body(&ops, &context, library);
    if (failed(self))
        return (CrNodes){0};
    return context.members;
}
static CrystalDeclarationMember declaration_member(CrParser *self, bool library) {
    const CrystalKeyword keyword =
        self->lex.token.vkind == CR_KEYWORD ? self->lex.token.kw : ((CrystalKeyword)CRYSTAL_KW_None);
    return crystal_declaration_member(library, self->lex.token.type, keyword);
}
static CrNode *parse_lib_body_exp(CrParser *self) {
    const CrLocation location = cr_location(self->lex.token);
    return at(parse_lib_body_exp_without_location(self), location);
}
static CrNode *parse_lib_body_exp_without_location(CrParser *self) {
    switch (declaration_member(self, true)) {
    case CRYSTAL_MEMBER_ANNOTATION:
        return parse_annotation(self);
    case CRYSTAL_MEMBER_ALIAS:
        return parse_alias(self);
    case CRYSTAL_MEMBER_FUN:
        return parse_fun_def(self, false, false);
    case CRYSTAL_MEMBER_TYPE:
        return parse_type_def(self);
    case CRYSTAL_MEMBER_STRUCT: {
        self->inside_c_struct = true;
        CrNode *node = parse_c_struct_or_union(self, false);
        if (failed(self))
            return NULL;
        self->inside_c_struct = false;
        return node;
    }
    case CRYSTAL_MEMBER_UNION:
        return parse_c_struct_or_union(self, true);
    case CRYSTAL_MEMBER_ENUM:
        return parse_enum_def(self);
    case CRYSTAL_MEMBER_CONSTANT: {
        CrNode *ident = parse_path_at(self, false, cr_location(self->lex.token));
        if (failed(self))
            return NULL;
        cr_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return NULL;
        check(self, CRYSTAL_TOK_OP_EQ);
        if (failed(self))
            return NULL;
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(self))
            return NULL;
        CrNode *value = parse_expression(self);
        if (failed(self))
            return NULL;
        cr_skip(&self->lex, CRYSTAL_LEX_SKIP_STATEMENT);
        if (failed(self))
            return NULL;
        CrNode *a = make(self, CRYSTAL_NODE_Assign);
        a->target = ident;
        a->value_node = value;
        return a;
    }
    case CRYSTAL_MEMBER_EXTERNAL_VAR:
        return parse_external_var(self);
    case CRYSTAL_MEMBER_MACRO_EXPRESSION:
        return parse_percent_macro_expression(self);
    case CRYSTAL_MEMBER_MACRO_CONTROL:
        return parse_percent_macro_control(self);
    default:
        unexpected_token(self, SV_LIT(""), NULL);
        return NULL;
    }
}
typedef struct {
    CrParser *parser;
    StrView name;
    CrLocation location;
    StrView external_name;
    CrNode *type;
    bool has_external_name;
} CrParseExternalVarContext;
static CrystalTokenKind parse_external_var_advance(void *data, bool newline) {
    if (failed(((CrParseExternalVarContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    CrParser *p = ((CrParseExternalVarContext *)data)->parser;
    if (newline) {
        cr_next_skip(&p->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(((CrParseExternalVarContext *)data)->parser))
            return CRYSTAL_TOK_EOF_;
    } else {
        cr_next_skip(&p->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(((CrParseExternalVarContext *)data)->parser))
            return CRYSTAL_TOK_EOF_;
    }
    return p->lex.token.type;
}
static void parse_external_var_alias(void *data) {
    if (failed(((CrParseExternalVarContext *)data)->parser))
        return;
    CrParseExternalVarContext *c = ((CrParseExternalVarContext *)data);
    check_any(c->parser, (CrTokens){(CrystalTokenKind[]){CRYSTAL_TOK_IDENT, CRYSTAL_TOK_CONST}, 2});
    if (failed(((CrParseExternalVarContext *)data)->parser))
        return;
    c->external_name = value_s(c->parser);
    c->has_external_name = true;
}
static void parse_external_var_type(void *data) {
    if (failed(((CrParseExternalVarContext *)data)->parser))
        return;
    CrParseExternalVarContext *c = ((CrParseExternalVarContext *)data);
    CrParser *p = c->parser;
    check(p, CRYSTAL_TOK_OP_COLON);
    if (failed(((CrParseExternalVarContext *)data)->parser))
        return;
    cr_next_skip(&p->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(((CrParseExternalVarContext *)data)->parser))
        return;
    c->type = parse_bare_proc_type(p);
    if (failed(((CrParseExternalVarContext *)data)->parser))
        return;
}
typedef struct {
    Str text;
} CrParseExternalVarMessage;
static void parse_external_var_invalid_name(void *data) {
    if (failed(((CrParseExternalVarContext *)data)->parser))
        return;
    CrParseExternalVarContext *c = ((CrParseExternalVarContext *)data);
    StrView type = SV_LIT("");
    if (c->type->kind == CRYSTAL_NODE_Path) {
        for (size_t i = 0; i < c->type->names.len; ++i)
            type = cr_concat(c->parser->lex.arena, type, (i ? SV_LIT("::") : SV_LIT("")), c->type->names.items[i]);
    } else {
        type = SV_LIT("?");
    }
    CrParseExternalVarMessage message = {0};
    crystal_render_external_var_error(&message.text, sv_make(c->name.ptr, c->name.len), sv_make(type.ptr, type.len));
    fail_at(c->parser, cr_take(c->parser->lex.arena, &message.text), c->location);
    return;
}
static void parse_external_var_finish(void *data) {
    if (failed(((CrParseExternalVarContext *)data)->parser))
        return;
    cr_skip(&((CrParseExternalVarContext *)data)->parser->lex, CRYSTAL_LEX_SKIP_STATEMENT);
    if (failed(((CrParseExternalVarContext *)data)->parser))
        return;
}
static CrNode *parse_external_var(CrParser *self) {
    bool has_doc = 0;
    const StrView doc = doc_or_empty(self, &has_doc);
    const CrLocation location = cr_location(self->lex.token);
    const StrView name = sv_sub(value_s(self), 1, SV_NPOS);
    CrParseExternalVarContext context = (CrParseExternalVarContext){.parser = self, .name = name, .location = location};
    static const CrystalExternalVarParseOps ops = {
        parse_external_var_advance,      parse_external_var_alias,  parse_external_var_type,
        parse_external_var_invalid_name, parse_external_var_finish,
    };
    crystal_parse_external_var(&ops, &context, sv_make(name.ptr, name.len));
    if (failed(self))
        return NULL;
    CrNode *var = make(self, CRYSTAL_NODE_ExternalVar);
    var->name = name;
    var->restriction = context.type;
    if (context.has_external_name) {
        var->value = context.external_name;
        var->has_real_name = true;
    }
    at(var, location);
    cr_assign_doc(var, has_doc, doc);
    return var;
}
typedef struct {
    CrParser *parser;
    bool require_body;
    CrNodes items;
    CrLocation end;
    CrLocation name_location;
    StrView name;
    StrView external_name;
    CrNode *return_type;
    CrNode *parameter_type;
    CrLocation parameter_location;
    StrView parameter_name;
} CrParseFunDefSignature;
static CrystalTokenKind parse_fun_def_token(void *data) {
    if (failed(((CrParseFunDefSignature *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    return ((CrParseFunDefSignature *)data)->parser->lex.token.type;
}
static void parse_fun_def_advance(void *data) {
    if (failed(((CrParseFunDefSignature *)data)->parser))
        return;
    cr_next_skip(&((CrParseFunDefSignature *)data)->parser->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(((CrParseFunDefSignature *)data)->parser))
        return;
}
static StrView parse_fun_def_parameter(void *data, bool named) {
    if (failed(((CrParseFunDefSignature *)data)->parser))
        return (StrView){0};
    CrParseFunDefSignature *c = ((CrParseFunDefSignature *)data);
    CrParser *p = c->parser;
    if (!named) {
        c->parameter_type = parse_union_type(p);
        if (failed(((CrParseFunDefSignature *)data)->parser))
            return (StrView){0};
        return sv_make("", 0);
    }
    c->parameter_name = value_s(p);
    c->parameter_location = cr_location(p->lex.token);
    cr_next_skip(&p->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(((CrParseFunDefSignature *)data)->parser))
        return (StrView){0};
    check(p, CRYSTAL_TOK_OP_COLON);
    if (failed(((CrParseFunDefSignature *)data)->parser))
        return (StrView){0};
    cr_next_skip(&p->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(((CrParseFunDefSignature *)data)->parser))
        return (StrView){0};
    c->parameter_type = parse_bare_proc_type(p);
    if (failed(((CrParseFunDefSignature *)data)->parser))
        return (StrView){0};
    cr_skip(&p->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(((CrParseFunDefSignature *)data)->parser))
        return (StrView){0};
    return sv_make(c->parameter_name.ptr, c->parameter_name.len);
}
static StrView parse_fun_def_accept_parameter(void *data, size_t index) {
    if (failed(((CrParseFunDefSignature *)data)->parser))
        return (StrView){0};
    return argument_name_at(&((CrParseFunDefSignature *)data)->items, index);
}
static void parse_fun_def_duplicate_parameter(void *data, bool named) {
    if (failed(((CrParseFunDefSignature *)data)->parser))
        return;
    CrParseFunDefSignature *c = ((CrParseFunDefSignature *)data);
    CrParser *p = c->parser;
    CrNode *arg = make(p, CRYSTAL_NODE_Arg);
    arg->restriction = c->parameter_type;
    if (!named) {
        arena_push(p->lex.arena, &c->items, (at_node(arg, c->parameter_type)));
        return;
    }
    arg->name = c->parameter_name;
    arg->external_name = c->parameter_name;
    arena_push(p->lex.arena, &c->items, (at(arg, c->parameter_location)));
    if (c->require_body)
        push_var_name(p, c->parameter_name);
}
static void parse_fun_def_missing_name(void *data) {
    if (failed(((CrParseFunDefSignature *)data)->parser))
        return;
    CrParseFunDefSignature *c = ((CrParseFunDefSignature *)data);
    fail_at(c->parser, cr_concat(c->parser->lex.arena, SV_LIT("duplicated fun parameter name: "), c->parameter_name),
            c->parameter_location);
    return;
}
static void parse_fun_def_close(void *data) {
    if (failed(((CrParseFunDefSignature *)data)->parser))
        return;
    CrParser *p = ((CrParseFunDefSignature *)data)->parser;
    fail_token(p, SV_LIT("top-level fun parameter must have a name"), p->lex.token, 0);
    return;
}
static void parse_fun_def_finish(void *data, bool skip_space) {
    if (failed(((CrParseFunDefSignature *)data)->parser))
        return;
    CrParser *p = ((CrParseFunDefSignature *)data)->parser;
    if (skip_space) {
        cr_skip(&p->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(((CrParseFunDefSignature *)data)->parser))
            return;
    }
    check(p, CRYSTAL_TOK_OP_RPAREN);
    if (failed(((CrParseFunDefSignature *)data)->parser))
        return;
}
static void parse_fun_def_name(void *data) {
    if (failed(((CrParseFunDefSignature *)data)->parser))
        return;
    CrParseFunDefSignature *c = ((CrParseFunDefSignature *)data);
    c->end = cr_token_end(&c->parser->lex);
    cr_next_skip(&c->parser->lex, CRYSTAL_LEX_SKIP_STATEMENT);
    if (failed(((CrParseFunDefSignature *)data)->parser))
        return;
}
static void parse_fun_def_external_name(void *data, bool top_level_name) {
    if (failed(((CrParseFunDefSignature *)data)->parser))
        return;
    CrParseFunDefSignature *c = ((CrParseFunDefSignature *)data);
    CrParser *p = c->parser;
    c->name_location = cr_location(p->lex.token);
    if (top_level_name) {
        c->name = check_ident(p);
        if (failed(((CrParseFunDefSignature *)data)->parser))
            return;
    } else {
        check_any(p, (CrTokens){(CrystalTokenKind[]){CRYSTAL_TOK_IDENT, CRYSTAL_TOK_CONST}, 2});
        if (failed(((CrParseFunDefSignature *)data)->parser))
            return;
        c->name = value_s(p);
    }
    c->external_name = c->name;
}
static void parse_fun_def_return_type(void *data, bool quoted) {
    if (failed(((CrParseFunDefSignature *)data)->parser))
        return;
    CrParseFunDefSignature *c = ((CrParseFunDefSignature *)data);
    CrParser *p = c->parser;
    if (quoted) {
        c->external_name = parse_string_without_interpolation(p, SV_LIT("fun name"), true);
        if (failed(((CrParseFunDefSignature *)data)->parser))
            return;
        cr_skip(&p->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(((CrParseFunDefSignature *)data)->parser))
            return;
    } else {
        c->external_name = value_s(p);
    }
}
static void parse_fun_def_statement_end(void *data) {
    if (failed(((CrParseFunDefSignature *)data)->parser))
        return;
    CrParseFunDefSignature *c = ((CrParseFunDefSignature *)data);
    c->end = cr_token_end(&c->parser->lex);
    c->return_type = parse_bare_proc_type(c->parser);
    if (failed(((CrParseFunDefSignature *)data)->parser))
        return;
}
static void parse_fun_def_invalid_external_name(void *data) {
    if (failed(((CrParseFunDefSignature *)data)->parser))
        return;
    cr_skip(&((CrParseFunDefSignature *)data)->parser->lex, CRYSTAL_LEX_SKIP_STATEMENT);
    if (failed(((CrParseFunDefSignature *)data)->parser))
        return;
}
static void parse_fun_def_callback(void *data) {
    if (failed(((CrParseFunDefSignature *)data)->parser))
        return;
    unexpected_token(((CrParseFunDefSignature *)data)->parser, SV_LIT(""), NULL);
    return;
}
static CrNode *parse_fun_def(CrParser *self, bool top_level, bool require_body) {
    const CrLocation location = cr_location(self->lex.token);
    bool has_doc = 0;
    const StrView doc = doc_or_empty(self, &has_doc);

    if (require_body)
        push_scope(self, false);
    CrParseFunDefSignature signature = (CrParseFunDefSignature){.parser = self, .require_body = require_body};
    static const CrystalFunParseOps ops = {
        parse_fun_def_token,
        parse_fun_def_advance,
        parse_fun_def_parameter,
        parse_fun_def_accept_parameter,
        parse_fun_def_duplicate_parameter,
        parse_fun_def_missing_name,
        parse_fun_def_close,
        parse_fun_def_finish,
        parse_fun_def_name,
        parse_fun_def_external_name,
        parse_fun_def_return_type,
        parse_fun_def_statement_end,
        parse_fun_def_invalid_external_name,
        parse_fun_def_callback,
    };
    const bool varargs = crystal_parse_fun_signature(&ops, &signature, top_level);
    if (failed(self))
        return NULL;
    CrLocation end_location = signature.end;

    CrNode *body = NULL;
    if (require_body) {
        self->fun_nest++;
        if (tok_kw(self, CRYSTAL_KW_END)) {
            body = nop(self);
            end_location = cr_token_end(&self->lex);
            cr_next(&self->lex);
            if (failed(self))
                return NULL;
        } else {
            body = parse_expressions(self);
            if (failed(self))
                return NULL;
            CrLocated r = parse_exception_handler(self, body, true, (CrLocation){0});
            if (failed(self))
                return NULL;
            body = r.first;
            end_location = r.second;
        }
        self->fun_nest--;
    }

    CrNode *fun_def = make(self, CRYSTAL_NODE_FunDef);
    fun_def->name = signature.name;
    fun_def->args = signature.items;
    fun_def->return_type = signature.return_type;
    fun_def->varargs = varargs;
    fun_def->body = body;
    fun_def->value = signature.external_name;
    fun_def->name_location = signature.name_location;
    cr_assign_doc(fun_def, has_doc, doc);
    CrNode *scope_result = at_end(at(fun_def, location), end_location);
    if (require_body)
        --self->var_scopes.len;
    return scope_result;
}
static CrNode *parse_alias(CrParser *self) {
    bool has_doc = 0;
    const StrView doc = doc_or_empty(self, &has_doc);
    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(self))
        return NULL;
    CrNode *name = parse_path(self);
    if (failed(self))
        return NULL;
    cr_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(self))
        return NULL;
    check(self, CRYSTAL_TOK_OP_EQ);
    if (failed(self))
        return NULL;
    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(self))
        return NULL;
    CrNode *value = parse_bare_proc_type(self);
    if (failed(self))
        return NULL;
    const CrLocation end_location = cr_end_loc(value);
    cr_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(self))
        return NULL;
    CrNode *a = make(self, CRYSTAL_NODE_Alias);
    a->name_node = name;
    a->value_node = value;
    at_end(a, end_location);
    cr_assign_doc(a, has_doc, doc);
    return a;
}
static CrNode *parse_pointerof(CrParser *self) { return parse_type_intrinsic(self, CRYSTAL_NODE_PointerOf); }
static CrNode *parse_sizeof(CrParser *self, CrystalNodeKind kind) { return parse_type_intrinsic(self, kind); }
static CrNode *parse_offsetof(CrParser *self) { return parse_type_intrinsic(self, CRYSTAL_NODE_OffsetOf); }
typedef struct {
    CrParser *parser;
    CrNode *type;
    CrNode *offset;
    CrLocation end;
} CrParseTypeIntrinsicContext;
static void parse_type_intrinsic_advance(void *data, bool newline) {
    if (failed(((CrParseTypeIntrinsicContext *)data)->parser))
        return;
    CrParser *p = ((CrParseTypeIntrinsicContext *)data)->parser;
    if (newline) {
        cr_next_skip(&p->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(((CrParseTypeIntrinsicContext *)data)->parser))
            return;
    } else {
        cr_next_skip(&p->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(((CrParseTypeIntrinsicContext *)data)->parser))
            return;
    }
}
static void parse_type_intrinsic_check(void *data, CrystalTokenKind token) {
    if (failed(((CrParseTypeIntrinsicContext *)data)->parser))
        return;
    check(((CrParseTypeIntrinsicContext *)data)->parser, token);
    if (failed(((CrParseTypeIntrinsicContext *)data)->parser))
        return;
}
static void parse_type_intrinsic_operand(void *data, CrystalNodeKind intrinsic) {
    if (failed(((CrParseTypeIntrinsicContext *)data)->parser))
        return;
    CrParseTypeIntrinsicContext *c = ((CrParseTypeIntrinsicContext *)data);
    CrParser *p = c->parser;
    if (intrinsic == CRYSTAL_NODE_PointerOf) {
        if (tok_kw(p, CRYSTAL_KW_SELF)) {
            cr_fail(&p->lex, SV_LIT("can't take address of self"), p->lex.token.line_number, p->lex.token.column_number,
                    0);
            return;
        }
        c->type = parse_op_assign(p, true, true);
        if (failed(((CrParseTypeIntrinsicContext *)data)->parser))
            return;
    } else {
        const CrLocation type_location = cr_location(p->lex.token);
        c->type = at(parse_bare_proc_type(p), type_location);
        if (failed(((CrParseTypeIntrinsicContext *)data)->parser))
            return;
    }
}
static void parse_type_intrinsic_offset(void *data) {
    if (failed(((CrParseTypeIntrinsicContext *)data)->parser))
        return;
    CrParseTypeIntrinsicContext *c = ((CrParseTypeIntrinsicContext *)data);
    CrParser *p = c->parser;
    const CrystalTokenKind token = p->lex.token.type;
    const CrystalNumberKind number = p->lex.token.number_kind;
    {
        const char *error = crystal_offset_operand_error(token, number);
        if (error) {
            fail_token(p,
                       cr_concat(p->lex.arena,
                                 cr_concat(p->lex.arena, sv_from_cstr(error), cr_spelling(p->lex.arena, p->lex.token)),
                                 SV_LIT("'")),
                       p->lex.token, 0);
            return;
        }
    }
    if (p->lex.token.type == CRYSTAL_TOK_INSTANCE_VAR) {
        c->offset = make(p, CRYSTAL_NODE_InstanceVar);
        c->offset->name = value_s(p);
    } else {
        c->offset = make(p, CRYSTAL_NODE_NumberLiteral);
        c->offset->value = value_s(p);
        c->offset->number_kind = p->lex.token.number_kind;
    }
    at(c->offset, cr_location(p->lex.token));
}
static void parse_type_intrinsic_skip(void *data, bool newline) {
    if (failed(((CrParseTypeIntrinsicContext *)data)->parser))
        return;
    CrParser *p = ((CrParseTypeIntrinsicContext *)data)->parser;
    if (newline) {
        cr_skip(&p->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(((CrParseTypeIntrinsicContext *)data)->parser))
            return;
    } else {
        cr_skip(&p->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(((CrParseTypeIntrinsicContext *)data)->parser))
            return;
    }
}
static void parse_type_intrinsic_record_end(void *data) {
    if (failed(((CrParseTypeIntrinsicContext *)data)->parser))
        return;
    CrParseTypeIntrinsicContext *c = ((CrParseTypeIntrinsicContext *)data);
    c->end = cr_token_end(&c->parser->lex);
}
static CrNode *parse_type_intrinsic(CrParser *self, CrystalNodeKind kind) {
    const CrLocation location = cr_location(self->lex.token);
    CrParseTypeIntrinsicContext context = (CrParseTypeIntrinsicContext){.parser = self};
    static const CrystalIntrinsicParseOps ops = {
        parse_type_intrinsic_advance, parse_type_intrinsic_check, parse_type_intrinsic_operand,
        parse_type_intrinsic_offset,  parse_type_intrinsic_skip,  parse_type_intrinsic_record_end,
    };
    const bool has_offset = kind == CRYSTAL_NODE_OffsetOf;
    crystal_parse_intrinsic(&ops, &context, kind);
    if (failed(self))
        return NULL;
    CrNode *node = NULL;
    if (has_offset) {
        node = make(self, kind);
        node->left = context.type;
        node->right = context.offset;
    } else {
        node = unary(self, kind, context.type);
    }
    if (kind != CRYSTAL_NODE_PointerOf)
        at(node, location);
    return at_end(node, context.end);
}
static CrNode *parse_type_def(CrParser *self) {
    bool has_doc = 0;
    const StrView doc = doc_or_empty(self, &has_doc);
    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(self))
        return NULL;
    const StrView name = check_const(self);
    if (failed(self))
        return NULL;
    const CrLocation name_location = cr_location(self->lex.token);
    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(self))
        return NULL;
    check(self, CRYSTAL_TOK_OP_EQ);
    if (failed(self))
        return NULL;
    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(self))
        return NULL;
    CrNode *type = parse_bare_proc_type(self);
    if (failed(self))
        return NULL;
    cr_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(self))
        return NULL;
    CrNode *t = make(self, CRYSTAL_NODE_TypeDef);
    t->name = name;
    t->restriction = type;
    t->name_location = name_location;
    cr_assign_doc(t, has_doc, doc);
    return t;
}
static CrNode *parse_c_struct_or_union(CrParser *self, bool is_union) {
    bool has_doc = 0;
    const StrView doc = doc_or_empty(self, &has_doc);
    const CrLocation location = cr_location(self->lex.token);
    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(self))
        return NULL;
    const StrView name = check_const(self);
    if (failed(self))
        return NULL;
    cr_next(&self->lex);
    if (failed(self))
        return NULL;
    check_any(self, kStatementEnd);
    if (failed(self))
        return NULL;
    cr_skip(&self->lex, CRYSTAL_LEX_SKIP_STATEMENT);
    if (failed(self))
        return NULL;
    CrNodes body = parse_c_struct_or_union_body_expressions(self);
    if (failed(self))
        return NULL;
    expect_keyword(self, CRYSTAL_KW_END);
    if (failed(self))
        return NULL;
    const CrLocation end_location = cr_token_end(&self->lex);
    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(self))
        return NULL;
    CrNode *c = make(self, CRYSTAL_NODE_CStructOrUnionDef);
    c->name = name;
    c->body = expressions_from(self, body);
    c->is_union = is_union;
    at_end(at(c, location), end_location);
    cr_assign_doc(c, has_doc, doc);
    return c;
}
typedef struct {
    CrParser *parser;
    CrNodes expressions;
} CrParseCStructOrUnionBodyExpressionsContext;
static CrystalTokenKind parse_c_struct_or_union_body_expressions_token(void *data) {
    if (failed(((CrParseCStructOrUnionBodyExpressionsContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    return ((CrParseCStructOrUnionBodyExpressionsContext *)data)->parser->lex.token.type;
}
static CrystalKeyword parse_c_struct_or_union_body_expressions_keyword(void *data) {
    if (failed(((CrParseCStructOrUnionBodyExpressionsContext *)data)->parser))
        return 0;
    CrToken token = ((CrParseCStructOrUnionBodyExpressionsContext *)data)->parser->lex.token;
    return token.vkind == CR_KEYWORD ? token.kw : CRYSTAL_KW_None;
}
static void parse_c_struct_or_union_body_expressions_member(void *data, CrystalCFieldAction action) {
    if (failed(((CrParseCStructOrUnionBodyExpressionsContext *)data)->parser))
        return;
    CrParseCStructOrUnionBodyExpressionsContext *c = ((CrParseCStructOrUnionBodyExpressionsContext *)data);
    CrParser *p = c->parser;
    switch (action) {
    case CRYSTAL_C_FIELD_INCLUDE: {
        const CrLocation location = cr_location(p->lex.token);
        arena_push(p->lex.arena, &c->expressions, (at(parse_include_or_extend(p, CRYSTAL_NODE_Include), location)));
        if (failed(((CrParseCStructOrUnionBodyExpressionsContext *)data)->parser))
            return;
        break;
    }
    case CRYSTAL_C_FIELD_GROUP:
        parse_c_struct_or_union_fields(p, &c->expressions);
        if (failed(((CrParseCStructOrUnionBodyExpressionsContext *)data)->parser))
            return;
        break;
    case CRYSTAL_C_FIELD_MACRO_EXPRESSION:
        arena_push(p->lex.arena, &c->expressions, (parse_percent_macro_expression(p)));
        if (failed(((CrParseCStructOrUnionBodyExpressionsContext *)data)->parser))
            return;
        break;
    case CRYSTAL_C_FIELD_MACRO_CONTROL:
        arena_push(p->lex.arena, &c->expressions, (parse_percent_macro_control(p)));
        if (failed(((CrParseCStructOrUnionBodyExpressionsContext *)data)->parser))
            return;
        break;
    case CRYSTAL_C_FIELD_SEPARATOR:
        cr_skip(&p->lex, CRYSTAL_LEX_SKIP_STATEMENT);
        if (failed(((CrParseCStructOrUnionBodyExpressionsContext *)data)->parser))
            return;
        break;
    }
}
static CrNodes parse_c_struct_or_union_body_expressions(CrParser *self) {
    CrParseCStructOrUnionBodyExpressionsContext context = (CrParseCStructOrUnionBodyExpressionsContext){.parser = self};
    static const CrystalCFieldsParseOps ops = {
        parse_c_struct_or_union_body_expressions_token,
        parse_c_struct_or_union_body_expressions_keyword,
        parse_c_struct_or_union_body_expressions_member,
    };
    crystal_parse_c_fields(&ops, &context, self->inside_c_struct);
    if (failed(self))
        return (CrNodes){0};
    return context.expressions;
}
typedef struct {
    CrParser *parser;
    CrNodes vars;
} CrParseCStructOrUnionFieldsContext;
static CrystalTokenKind parse_c_struct_or_union_fields_advance(void *data) {
    if (failed(((CrParseCStructOrUnionFieldsContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    CrParser *p = ((CrParseCStructOrUnionFieldsContext *)data)->parser;
    cr_next_skip(&p->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(((CrParseCStructOrUnionFieldsContext *)data)->parser))
        return CRYSTAL_TOK_EOF_;
    return p->lex.token.type;
}
static void parse_c_struct_or_union_fields_name(void *data, bool first) {
    if (failed(((CrParseCStructOrUnionFieldsContext *)data)->parser))
        return;
    CrParseCStructOrUnionFieldsContext *c = ((CrParseCStructOrUnionFieldsContext *)data);
    CrParser *p = c->parser;
    const StrView name = (first ? value_s(p) : check_ident(p));
    if (failed(((CrParseCStructOrUnionFieldsContext *)data)->parser))
        return;
    arena_push(p->lex.arena, &c->vars,
               (at_end(at(var_node(p, name), cr_location(p->lex.token)), cr_token_end(&p->lex))));
}
static void parse_c_struct_or_union_fields(CrParser *self, CrNodes *exps) {
    bool has_doc = 0;
    const StrView doc = doc_or_empty(self, &has_doc);
    CrParseCStructOrUnionFieldsContext context = (CrParseCStructOrUnionFieldsContext){.parser = self};
    static const CrystalCFieldNamesOps ops = {
        parse_c_struct_or_union_fields_advance,
        parse_c_struct_or_union_fields_name,
    };
    crystal_parse_c_field_names(&ops, &context);
    if (failed(self))
        return;
    check(self, CRYSTAL_TOK_OP_COLON);
    if (failed(self))
        return;
    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(self))
        return;
    CrNode *type = parse_bare_proc_type(self);
    if (failed(self))
        return;
    cr_skip(&self->lex, CRYSTAL_LEX_SKIP_STATEMENT);
    if (failed(self))
        return;
    for (size_t item1 = 0; item1 < context.vars.len; ++item1) {
        CrNode *var = context.vars.items[item1];
        {
            cr_assign_doc(var, has_doc, doc);
            CrNode *td = make(self, CRYSTAL_NODE_TypeDeclaration);
            td->var = var;
            td->declared_type = type;
            at_node(td, var);
            arena_push(self->lex.arena, exps, (at_end_node(td, type)));
        }
    }
}
static CrNode *parse_enum_def(CrParser *self) { return parse_member_declaration(self, false); }
static CrNodes parse_enum_body_expressions(CrParser *self) { return parse_declaration_members(self, false); }
static CrNode *parse_enum_member(CrParser *self) {
    const CrLocation location = cr_location(self->lex.token);
    switch (declaration_member(self, false)) {
    case CRYSTAL_MEMBER_CONSTANT: {
        const StrView constant_name = value_s(self);
        const bool member_has_doc = self->lex.token.has_doc;
        const StrView member_doc = self->lex.token.doc;
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return NULL;
        CrNode *constant_value = NULL;
        if (self->lex.token.type == CRYSTAL_TOK_OP_EQ) {
            cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
            if (failed(self))
                return NULL;
            constant_value = parse_logical_or(self);
            if (failed(self))
                return NULL;
        }
        cr_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return NULL;
        if (self->lex.token.type == CRYSTAL_TOK_NEWLINE || self->lex.token.type == CRYSTAL_TOK_OP_SEMICOLON ||
            self->lex.token.type == CRYSTAL_TOK_EOF_) {
            cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_STATEMENT);
            if (failed(self))
                return NULL;
        } else {
            if (!tok_kw(self, CRYSTAL_KW_END)) {
                fail_at(self, SV_LIT("expecting ';', 'end' or newline after enum member"), location);
                return NULL;
            }
        }
        CrNode *arg = make(self, CRYSTAL_NODE_Arg);
        arg->name = constant_name;
        arg->external_name = constant_name;
        arg->default_value = constant_value;
        at(arg, location);
        if (constant_value) {
            at_end_node(arg, constant_value);
        } else {
            at_end(arg, location);
        }
        cr_assign_doc(arg, member_has_doc, member_doc);
        return arg;
    }
    case CRYSTAL_MEMBER_METHOD: {
        bool has_vis = false;
        CrVisibility visibility = CR_PUBLIC;
        if (value_is(self, CRYSTAL_KW_PRIVATE)) {
            has_vis = true;
            visibility = CR_PRIVATE;
            cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
            if (failed(self))
                return NULL;
        } else if (value_is(self, CRYSTAL_KW_PROTECTED)) {
            has_vis = true;
            visibility = CR_PROTECTED;
            cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
            if (failed(self))
                return NULL;
        }
        const CrLocation def_location = cr_location(self->lex.token);
        CrNode *member = NULL;
        if (value_is(self, CRYSTAL_KW_DEF)) {
            member = at(parse_def(self, false, NULL), def_location);
            if (failed(self))
                return NULL;
        } else if (value_is(self, CRYSTAL_KW_MACRO)) {
            member = at(parse_macro(self), def_location);
            if (failed(self))
                return NULL;
        } else {
            unexpected_token(self, SV_LIT(""), NULL);
            return NULL;
        }
        if (has_vis) {
            CrNode *m = make(self, CRYSTAL_NODE_VisibilityModifier);
            m->modifier = visibility;
            m->exp = member;
            member = at(m, location);
        }
        return member;
    }
    case CRYSTAL_MEMBER_CLASS_VAR: {
        CrNode *class_var = make(self, CRYSTAL_NODE_ClassVar);
        class_var->name = value_s(self);
        at(class_var, location);
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
        if (failed(self))
            return NULL;
        check(self, CRYSTAL_TOK_OP_EQ);
        if (failed(self))
            return NULL;
        cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
        if (failed(self))
            return NULL;
        CrNode *value = parse_op_assign(self, true, true);
        if (failed(self))
            return NULL;
        CrNode *a = make(self, CRYSTAL_NODE_Assign);
        a->target = class_var;
        a->value_node = value;
        return at_node(a, class_var);
    }
    case CRYSTAL_MEMBER_MACRO_EXPRESSION:
        return parse_percent_macro_expression(self);
    case CRYSTAL_MEMBER_MACRO_CONTROL:
        return at(parse_percent_macro_control(self), location);
    case CRYSTAL_MEMBER_ANNOTATION:
        return parse_annotation(self);
    case CRYSTAL_MEMBER_SEPARATOR:
        cr_skip(&self->lex, CRYSTAL_LEX_SKIP_STATEMENT);
        if (failed(self))
            return NULL;
        return NULL;
    default:
        unexpected_token(self, SV_LIT(""), NULL);
        return NULL;
    }
}
static CrNode *node_and_next_token(CrParser *self, CrNode *node) {
    node->end_location = cr_token_end(&self->lex);
    cr_next(&self->lex);
    if (failed(self))
        return NULL;
    return node;
}
static bool end_token(CrParser *self) {
    CrystalKeyword keyword =
        self->lex.token.vkind == CR_KEYWORD ? self->lex.token.kw : ((CrystalKeyword)CRYSTAL_KW_None);
    switch (crystal_parse_end_token(self->lex.token.type, keyword)) {
    case CRYSTAL_IS_END:
        return true;
    case CRYSTAL_END_UNLESS_COLON:
        return !next_comes_colon_space(self);
    case CRYSTAL_NOT_END:
        return false;
    }
    return false;
}
static bool can_be_assigned(CrParser *self, CrNode *node) {
    (void)self;
    bool assignable_call = false;
    if ((node->kind == CRYSTAL_NODE_Call) && !node->has_parentheses) {
        const bool no_args = (!node->args.len) && !node->has_named_args && !node->block;
        assignable_call = (no_args && crystal_name_is_ident(node->name.ptr, node->name.len)) ||
                          (sv_eq(node->name, SV_LIT("[]")) && (node->args_in_brackets || no_args));
    }
    return crystal_parse_assignable(node->kind, assignable_call);
}
static StrView consume_def_or_macro_name(CrParser *self) {
    self->lex.wants_def_or_macro_name = true;

    cr_next_skip(&self->lex, CRYSTAL_LEX_SKIP_LINES);
    if (failed(self))
        return (StrView){0};
    check_any(self, kDefOrMacroCheck1);
    if (failed(self))
        return (StrView){0};

    self->lex.wants_def_or_macro_name = false;
    return cr_spelling(self->lex.arena, self->lex.token);
}
static CrEquals consume_def_equals_sign_skip_space(CrParser *self) {
    CrEquals r = consume_def_equals_sign(self);
    if (failed(self))
        return (CrEquals){0};
    cr_skip(&self->lex, CRYSTAL_LEX_SKIP_SPACE);
    if (failed(self))
        return (CrEquals){0};
    return r;
}
static CrEquals consume_def_equals_sign(CrParser *self) {
    CrLocation end_location = cr_token_end(&self->lex);
    cr_next(&self->lex);
    if (failed(self))
        return (CrEquals){0};
    if (self->lex.token.type == CRYSTAL_TOK_OP_EQ) {
        end_location = cr_token_end(&self->lex);
        cr_next(&self->lex);
        if (failed(self))
            return (CrEquals){0};
        return (CrEquals){true, end_location};
    }
    return (CrEquals){false, end_location};
}
static void push_var(CrParser *self, CrNode *var) {
    if (failed(self))
        return;
    switch (var->kind) {
    case CRYSTAL_NODE_Var:
    case CRYSTAL_NODE_Arg:
        push_var_name(self, var->name);
        break;
    case CRYSTAL_NODE_TypeDeclaration: {
        CrNode *v = var->var;
        if ((v->kind == CRYSTAL_NODE_Var) || (v->kind == CRYSTAL_NODE_InstanceVar)) {
            push_var_name(self, v->name);
        } else {
            fail_here(self, SV_LIT("can't happen"));
            return;
        }
        break;
    }
    default:
        break;
    }
}
static void check_void_value(CrParser *self, CrNode *exp, CrLocation location) {
    if (failed(self))
        return;
    if (cr_control(exp)) {
        fail_at(self, SV_LIT("void value expression"), location);
        return;
    }
}
static void check_void_expression_keyword(CrParser *self) {
    if (value_is(self, CRYSTAL_KW_BREAK) || value_is(self, CRYSTAL_KW_NEXT) || value_is(self, CRYSTAL_KW_RETURN)) {
        if (!next_comes_colon_space(self)) {
            fail_token(self, SV_LIT("void value expression"), self->lex.token, ((int)cr_length(value_s(self))));
            return;
        }
    }
}
static void check_any(CrParser *self, CrTokens types) {
    for (size_t item1 = 0; item1 < types.len; ++item1) {
        CrystalTokenKind t = types.items[item1];
        {
            if (self->lex.token.type == t)
                return;
        }
    }
    StrView list = SV_LIT("");
    bool first = true;
    for (size_t item2 = 0; item2 < types.len; ++item2) {
        CrystalTokenKind t = types.items[item2];
        {
            if (!first)
                list = cr_concat(self->lex.arena, list, SV_LIT(", "));
            list = cr_concat(self->lex.arena, list, sv_from_cstr(crystal_token_name(t)));
            first = false;
        }
    }
    fail_token(
        self,
        cr_concat(self->lex.arena,
                  cr_concat(self->lex.arena,
                            cr_concat(self->lex.arena,
                                      cr_concat(self->lex.arena, SV_LIT("expecting any of these tokens: "), list),
                                      SV_LIT(" (not '")),
                            cr_spelling(self->lex.arena, self->lex.token)),
                  SV_LIT("')")),
        self->lex.token, 0);
    return;
}
static void check(CrParser *self, CrystalTokenKind type) {
    if (type != self->lex.token.type) {
        fail_token(self,
                   cr_concat(self->lex.arena,
                             cr_concat(self->lex.arena,
                                       cr_concat(self->lex.arena,
                                                 cr_concat(self->lex.arena, SV_LIT("expecting token '"),
                                                           sv_from_cstr(crystal_token_name(type))),
                                                 SV_LIT("', not '")),
                                       cr_spelling(self->lex.arena, self->lex.token)),
                             SV_LIT("'")),
                   self->lex.token, 0);
        return;
    }
}
static void expect_keyword(CrParser *self, CrystalKeyword k) {
    if (!tok_kw(self, k)) {
        fail_token(self,
                   cr_concat(self->lex.arena,
                             cr_concat(self->lex.arena,
                                       cr_concat(self->lex.arena,
                                                 cr_concat(self->lex.arena, SV_LIT("expecting identifier '"),
                                                           sv_from_cstr(crystal_keyword_name(k))),
                                                 SV_LIT("', not '")),
                                       cr_spelling(self->lex.arena, self->lex.token)),
                             SV_LIT("'")),
                   self->lex.token, 0);
        return;
    }
}
static StrView check_ident(CrParser *self) {
    check(self, CRYSTAL_TOK_IDENT);
    if (failed(self))
        return (StrView){0};
    return value_s(self);
}
static StrView check_const(CrParser *self) {
    check(self, CRYSTAL_TOK_CONST);
    if (failed(self))
        return (StrView){0};
    return value_s(self);
}
static void unexpected_token(CrParser *self, StrView msg, const CrToken *token) {
    CrToken t = token ? (*token) : self->lex.token;
    const StrView token_str =
        (t.type == CRYSTAL_TOK_EOF_ ? SV_LIT("EOF")
                                    : cr_string_inspect(self->lex.arena, cr_spelling(self->lex.arena, t)));
    if (!(!msg.len)) {
        fail_token(self,
                   cr_concat(self->lex.arena,
                             cr_concat(self->lex.arena,
                                       cr_concat(self->lex.arena,
                                                 cr_concat(self->lex.arena, SV_LIT("unexpected token: "), token_str),
                                                 SV_LIT(" (")),
                                       msg),
                             SV_LIT(")")),
                   self->lex.token, 0);
        return;
    }
    fail_token(self, cr_concat(self->lex.arena, SV_LIT("unexpected token: "), token_str), self->lex.token, 0);
    return;
}
static void unexpected_token_in_atomic(CrParser *self) {
    if (!(!self->unclosed_stack.len)) {
        CrUnclosed u = self->unclosed_stack.items[self->unclosed_stack.len - 1];
        fail_at(self, cr_concat(self->lex.arena, SV_LIT("unterminated "), u.name), u.location);
        return;
    }
    unexpected_token(self, SV_LIT(""), NULL);
    return;
}
static bool is_var(CrParser *self, StrView name) {
    if (self->in_macro_expression)
        return true;
    return sv_eq(name, SV_LIT("self")) || var_in_scope(self, name);
}
static StrView temp_arg_name(CrParser *self) {
    return cr_concat(self->lex.arena, SV_LIT("__arg"), integer(self->lex.arena, (long long)(self->temp_arg_count++)));
}