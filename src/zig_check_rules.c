#include "zig_check_rules.h"

#include "zig_check_literals.h"
#include "zig_ast_diagnostics.h"
#include "zig_ast_records.h"
#include "zig_ast_metadata.h"
#include "zig_lsp_vocab.h"

ZigCheckBuiltinAction zig_check_builtin_action(StrView name, size_t arguments, bool in_function,
                                               bool in_c_import, Str *error) {
    const ZigBuiltinInfo *info = zig_vocab_find_builtin(name);
    if (!info) {
        str_append_cstr(error, "invalid builtin function: '");
        str_append(error, name);
        str_push(error, '\'');
        return ZIG_CHECK_BUILTIN_ERROR;
    }
    if (info->param_count >= 0 && (size_t)info->param_count != arguments) {
        str_appendf(error, "expected %d argument%s, found %zu",
                    info->param_count, info->param_count == 1 ? "" : "s", arguments);
        return ZIG_CHECK_BUILTIN_ERROR;
    }
    if (!in_function && info->illegal_outside_function) {
        str_push(error, '\'');
        str_append(error, name);
        str_append_cstr(error, "' outside function scope");
        return ZIG_CHECK_BUILTIN_ERROR;
    }
    if (sv_eq_cstr(name, "@import")) return ZIG_CHECK_BUILTIN_IMPORT;
    if (sv_eq_cstr(name, "@field")) return ZIG_CHECK_BUILTIN_FIELD;
    if (sv_eq_cstr(name, "@TypeOf")) {
        if (arguments) return ZIG_CHECK_BUILTIN_TYPEOF;
        str_set(error, SV_LIT("expected at least 1 argument, found 0"));
        return ZIG_CHECK_BUILTIN_ERROR;
    }
    if (sv_eq_cstr(name, "@cImport")) return ZIG_CHECK_BUILTIN_C_IMPORT;
    if (sv_eq_cstr(name, "@cDefine") && !in_c_import) {
        str_set(error, SV_LIT("C define valid only inside C import block"));
        return ZIG_CHECK_BUILTIN_ERROR;
    }
    return ZIG_CHECK_BUILTIN_NORMAL;
}

const char *zig_check_import_path_error(StrView literal) {
    Str path = zig_check_decode_string(literal);
    const char *error = NULL;
    if (!path.len) error = "import path cannot be empty";
    else if (sv_find(str_view(&path), sv_make("\0", 1), 0) != SV_NPOS)
        error = "import path cannot contain null bytes";
    str_free(&path);
    return error;
}

ZigCheckComptimeAction zig_check_comptime_action(ZigNodeTag tag) {
    switch (tag) {
        case ZIG_NODE_identifier: return ZIG_CHECK_COMPTIME_IDENTIFIER;
        case ZIG_NODE_number_literal:
        case ZIG_NODE_char_literal:
        case ZIG_NODE_string_literal:
        case ZIG_NODE_multiline_string_literal:
        case ZIG_NODE_enum_literal:
        case ZIG_NODE_error_value:
        case ZIG_NODE_anyframe_literal:
        case ZIG_NODE_error_set_decl:
        case ZIG_NODE_error_union:
        case ZIG_NODE_merge_error_sets:
        case ZIG_NODE_optional_type:
        case ZIG_NODE_anyframe_type:
        case ZIG_NODE_ptr_type_aligned:
        case ZIG_NODE_ptr_type_sentinel:
        case ZIG_NODE_ptr_type:
        case ZIG_NODE_ptr_type_bit_range:
        case ZIG_NODE_array_type:
        case ZIG_NODE_array_type_sentinel:
        case ZIG_NODE_fn_proto_simple:
        case ZIG_NODE_fn_proto_multi:
        case ZIG_NODE_fn_proto_one:
        case ZIG_NODE_fn_proto:
        case ZIG_NODE_container_decl:
        case ZIG_NODE_container_decl_trailing:
        case ZIG_NODE_container_decl_arg:
        case ZIG_NODE_container_decl_arg_trailing:
        case ZIG_NODE_container_decl_two:
        case ZIG_NODE_container_decl_two_trailing:
        case ZIG_NODE_tagged_union:
        case ZIG_NODE_tagged_union_trailing:
        case ZIG_NODE_tagged_union_enum_tag:
        case ZIG_NODE_tagged_union_enum_tag_trailing:
        case ZIG_NODE_tagged_union_two:
        case ZIG_NODE_tagged_union_two_trailing: return ZIG_CHECK_COMPTIME_DIRECT;
        case ZIG_NODE_block_two:
        case ZIG_NODE_block_two_semicolon:
        case ZIG_NODE_block:
        case ZIG_NODE_block_semicolon: return ZIG_CHECK_COMPTIME_BLOCK;
        default: return ZIG_CHECK_COMPTIME_WRAP;
    }
}

bool zig_check_is_noreturn(ZigAstView tree, StrView source, ZigNodeIndex node) {
    while (tree.nodes[node].tag == ZIG_NODE_grouped_expression) node = tree.nodes[node].data.lhs;
    switch (tree.nodes[node].tag) {
        case ZIG_NODE_return_:
        case ZIG_NODE_break_:
        case ZIG_NODE_continue_:
        case ZIG_NODE_unreachable_literal: return true;
        case ZIG_NODE_builtin_call_two:
        case ZIG_NODE_builtin_call_two_comma:
        case ZIG_NODE_builtin_call:
        case ZIG_NODE_builtin_call_comma: {
            StrView name = zig_ast_token_slice(source, tree, tree.nodes[node].main_token);
            return sv_eq_cstr(name, "@compileError") || sv_eq_cstr(name, "@panic") || sv_eq_cstr(name, "@trap");
        }
        default: return false;
    }
}

bool zig_check_valid_lvalue(ZigAstView tree, StrView source, ZigNodeIndex index) {
    const ZigAstNode *node = &tree.nodes[index];
    switch (node->tag) {
        case ZIG_NODE_unwrap_optional:
        case ZIG_NODE_deref:
        case ZIG_NODE_field_access:
        case ZIG_NODE_array_access:
        case ZIG_NODE_identifier:
        case ZIG_NODE_grouped_expression:
        case ZIG_NODE_orelse_: return true;
        case ZIG_NODE_builtin_call:
        case ZIG_NODE_builtin_call_comma:
        case ZIG_NODE_builtin_call_two:
        case ZIG_NODE_builtin_call_two_comma: {
            const ZigBuiltinInfo *info = zig_vocab_find_builtin(zig_ast_token_slice(source, tree, node->main_token));
            return !info || info->allows_lvalue;
        }
        default: return false;
    }
}

static ZigCheckStatementAction statement_action(ZigNodeTag tag) {
    switch (tag) {
        case ZIG_NODE_global_var_decl:
        case ZIG_NODE_local_var_decl:
        case ZIG_NODE_simple_var_decl:
        case ZIG_NODE_aligned_var_decl: return ZIG_CHECK_STMT_VARIABLE;
        case ZIG_NODE_assign_destructure: return ZIG_CHECK_STMT_DESTRUCTURE;
        case ZIG_NODE_defer_: return ZIG_CHECK_STMT_DEFER;
        case ZIG_NODE_errdefer_: return ZIG_CHECK_STMT_ERRDEFER;
        case ZIG_NODE_assign: return ZIG_CHECK_STMT_ASSIGN;
        case ZIG_NODE_assign_shl:
        case ZIG_NODE_assign_shr:
        case ZIG_NODE_assign_bit_and:
        case ZIG_NODE_assign_bit_or:
        case ZIG_NODE_assign_bit_xor:
        case ZIG_NODE_assign_div:
        case ZIG_NODE_assign_sub:
        case ZIG_NODE_assign_sub_wrap:
        case ZIG_NODE_assign_mod:
        case ZIG_NODE_assign_add:
        case ZIG_NODE_assign_add_wrap:
        case ZIG_NODE_assign_mul:
        case ZIG_NODE_assign_mul_wrap: return ZIG_CHECK_STMT_ASSIGN_OP;
        case ZIG_NODE_while_simple:
        case ZIG_NODE_while_cont:
        case ZIG_NODE_while_: return ZIG_CHECK_STMT_WHILE;
        case ZIG_NODE_for_simple:
        case ZIG_NODE_for_: return ZIG_CHECK_STMT_FOR;
        default: return ZIG_CHECK_STMT_EXPRESSION;
    }
}

bool zig_check_visit_statements(ZigAstView tree, StrView source, ZigNodeSlice statements,
                                ZigCheckVisitStatementFn *visit, ZigCheckUnreachableFn *unreachable,
                                void *context) {
    ZigNodeIndex diverges = ZIG_INDEX_NONE;
    for (size_t i = 0; i < statements.len; ++i) {
        ZigNodeIndex statement = statements.items[i];
        if (diverges != ZIG_INDEX_NONE) unreachable(context, statement, diverges);
        ZigNodeIndex inner = statement;
        while (tree.nodes[inner].tag == ZIG_NODE_grouped_expression) inner = tree.nodes[inner].data.lhs;
        ZigCheckStatementAction action = statement_action(tree.nodes[inner].tag);
        ZigNodeIndex visited = statement;
        if (action == ZIG_CHECK_STMT_EXPRESSION || action == ZIG_CHECK_STMT_WHILE || action == ZIG_CHECK_STMT_FOR)
            visited = inner;
        if (!visit(context, action, visited)) return false;
        if (action == ZIG_CHECK_STMT_EXPRESSION)
            diverges = zig_check_is_noreturn(tree, source, inner) ? inner : ZIG_INDEX_NONE;
    }
    return true;
}

static void add_operand(ZigCheckOperands *operands, ZigNodeIndex node, ZigCheckResultInfo info,
                        ZigCheckOperandMode mode) {
    if (node != ZIG_INDEX_NONE)
        operands->items[operands->count++] = (ZigCheckOperand){node, info, mode};
}

bool zig_check_expression_operands(ZigAstView tree, StrView source, ZigNodeIndex index,
                                   ZigCheckResultInfo info, ZigCheckOperands *operands) {
    const ZigAstNode *node = &tree.nodes[index];
    ZigNodeIndex lhs = node->data.lhs, rhs = node->data.rhs;
    const ZigCheckResultInfo neutral = {0};
    const ZigCheckResultInfo reference = {ZIG_RL_REF, ZIG_CTX_NONE};
    ZigCheckResultInfo access = {info.rl == ZIG_RL_REF ? ZIG_RL_REF : ZIG_RL_REF_CONST, ZIG_CTX_NONE};
    operands->count = 0;
    operands->unknown_array_length = ZIG_INDEX_NONE;
    switch (node->tag) {
        case ZIG_NODE_shl:
        case ZIG_NODE_shr:
        case ZIG_NODE_add:
        case ZIG_NODE_add_wrap:
        case ZIG_NODE_add_sat:
        case ZIG_NODE_sub:
        case ZIG_NODE_sub_wrap:
        case ZIG_NODE_sub_sat:
        case ZIG_NODE_mul:
        case ZIG_NODE_mul_wrap:
        case ZIG_NODE_mul_sat:
        case ZIG_NODE_div:
        case ZIG_NODE_mod:
        case ZIG_NODE_shl_sat:
        case ZIG_NODE_bit_and:
        case ZIG_NODE_bit_or:
        case ZIG_NODE_bit_xor:
        case ZIG_NODE_bang_equal:
        case ZIG_NODE_equal_equal:
        case ZIG_NODE_greater_than:
        case ZIG_NODE_greater_or_equal:
        case ZIG_NODE_less_than:
        case ZIG_NODE_less_or_equal:
        case ZIG_NODE_array_cat:
        case ZIG_NODE_bool_and:
        case ZIG_NODE_bool_or:
            add_operand(operands, lhs, neutral, ZIG_CHECK_OPERAND_EXPRESSION);
            add_operand(operands, rhs, neutral, ZIG_CHECK_OPERAND_EXPRESSION);
            return true;
        case ZIG_NODE_array_mult:
            add_operand(operands, lhs, neutral, ZIG_CHECK_OPERAND_EXPRESSION);
            add_operand(operands, rhs, neutral, ZIG_CHECK_OPERAND_COMPTIME);
            return true;
        case ZIG_NODE_error_union:
        case ZIG_NODE_merge_error_sets:
            add_operand(operands, lhs, neutral, ZIG_CHECK_OPERAND_REACHABLE_COMPTIME);
            add_operand(operands, rhs, neutral, ZIG_CHECK_OPERAND_REACHABLE_COMPTIME);
            return true;
        case ZIG_NODE_bool_not:
        case ZIG_NODE_bit_not:
        case ZIG_NODE_negation:
        case ZIG_NODE_negation_wrap:
        case ZIG_NODE_deref:
            add_operand(operands, lhs, neutral, ZIG_CHECK_OPERAND_EXPRESSION);
            return true;
        case ZIG_NODE_string_literal:
        case ZIG_NODE_multiline_string_literal:
        case ZIG_NODE_number_literal:
        case ZIG_NODE_char_literal:
        case ZIG_NODE_unreachable_literal:
        case ZIG_NODE_enum_literal:
        case ZIG_NODE_error_value:
        case ZIG_NODE_anyframe_literal: return true;
        case ZIG_NODE_field_access:
            add_operand(operands, lhs, access, ZIG_CHECK_OPERAND_EXPRESSION);
            return true;
        case ZIG_NODE_array_access:
            add_operand(operands, lhs, access, ZIG_CHECK_OPERAND_EXPRESSION);
            add_operand(operands, rhs, neutral, ZIG_CHECK_OPERAND_EXPRESSION);
            return true;
        case ZIG_NODE_slice_open:
        case ZIG_NODE_slice:
        case ZIG_NODE_slice_sentinel: {
            ZigSliceRecord slice;
            if (!zig_ast_slice_record(tree, index, &slice)) return false;
            add_operand(operands, slice.sliced, reference, ZIG_CHECK_OPERAND_EXPRESSION);
            add_operand(operands, slice.start, neutral, ZIG_CHECK_OPERAND_EXPRESSION);
            add_operand(operands, slice.end, neutral, ZIG_CHECK_OPERAND_EXPRESSION);
            add_operand(operands, slice.sentinel, neutral, ZIG_CHECK_OPERAND_EXPRESSION);
            return true;
        }
        case ZIG_NODE_address_of: {
            ZigCheckResultInfo address = {ZIG_RL_REF, info.ctx == ZIG_CTX_RETURN ? ZIG_CTX_RETURN_ADDROF : ZIG_CTX_NONE};
            add_operand(operands, lhs, address, ZIG_CHECK_OPERAND_EXPRESSION);
            return true;
        }
        case ZIG_NODE_optional_type:
            add_operand(operands, lhs, neutral, ZIG_CHECK_OPERAND_COMPTIME);
            return true;
        case ZIG_NODE_anyframe_type:
            add_operand(operands, rhs, neutral, ZIG_CHECK_OPERAND_COMPTIME);
            return true;
        case ZIG_NODE_unwrap_optional:
            if (info.rl != ZIG_RL_REF && info.rl != ZIG_RL_REF_CONST) access.rl = ZIG_RL_NONE;
            add_operand(operands, lhs, access, ZIG_CHECK_OPERAND_EXPRESSION);
            return true;
        case ZIG_NODE_ptr_type_aligned:
        case ZIG_NODE_ptr_type_sentinel:
        case ZIG_NODE_ptr_type:
        case ZIG_NODE_ptr_type_bit_range: {
            ZigPtrRecord pointer;
            if (!zig_ast_ptr_record(tree, index, &pointer)) return false;
            add_operand(operands, pointer.child, neutral, ZIG_CHECK_OPERAND_COMPTIME);
            add_operand(operands, pointer.sentinel, neutral, ZIG_CHECK_OPERAND_COMPTIME);
            add_operand(operands, pointer.addrspace, neutral, ZIG_CHECK_OPERAND_COMPTIME);
            add_operand(operands, pointer.align, neutral, ZIG_CHECK_OPERAND_COMPTIME);
            add_operand(operands, pointer.bit_start, neutral, ZIG_CHECK_OPERAND_COMPTIME);
            if (pointer.bit_start != ZIG_INDEX_NONE) {
                add_operand(operands, pointer.bit_end, neutral, ZIG_CHECK_OPERAND_COMPTIME);
            }
            return true;
        }
        case ZIG_NODE_array_type:
        case ZIG_NODE_array_type_sentinel: {
            ZigArrayTypeRecord array;
            if (!zig_ast_array_type_record(tree, index, &array)) return false;
            const ZigAstNode *length = &tree.nodes[array.count];
            if (length->tag == ZIG_NODE_identifier &&
                sv_eq_cstr(zig_ast_token_slice(source, tree, length->main_token), "_")) {
                operands->unknown_array_length = array.count;
                return true;
            }
            add_operand(operands, array.count, neutral, ZIG_CHECK_OPERAND_COMPTIME);
            add_operand(operands, array.element, neutral, ZIG_CHECK_OPERAND_COMPTIME);
            add_operand(operands, array.sentinel, neutral, ZIG_CHECK_OPERAND_COMPTIME);
            return true;
        }
        case ZIG_NODE_grouped_expression:
        case ZIG_NODE_nosuspend_:
            add_operand(operands, lhs, info, ZIG_CHECK_OPERAND_EXPRESSION);
            return true;
        case ZIG_NODE_resume_:
            add_operand(operands, lhs, reference, ZIG_CHECK_OPERAND_EXPRESSION);
            return true;
        default: return false;
    }
}

ZigCheckSwitchValidation zig_check_switch_prongs(ZigAstView tree, StrView source, ZigNodeSlice cases,
                                                bool error_switch) {
    ZigCheckSwitchValidation result = {0};
    ZigTokenIndex previous_else = ZIG_INDEX_NONE;
    ZigNodeIndex underscore = ZIG_INDEX_NONE;
    for (size_t i = 0; i < cases.len; ++i) {
        ZigNodeIndex index = cases.items[i];
        ZigSwitchCaseRecord prong;
        if (!zig_ast_switch_case_record(tree, index, &prong)) continue;
        ZigTokenIndex payload = zig_ast_capture_after(tree, prong.arrow);
        if (payload != ZIG_INDEX_NONE && tree.tokens[payload].tag == ZIG_TOKEN_asterisk)
            result.reference_payload = true;
        if (!prong.values.len) {
            if (previous_else != ZIG_INDEX_NONE)
                return (ZigCheckSwitchValidation){
                    .error = "multiple else prongs in switch expression",
                    .error_index = prong.arrow - 1, .error_is_token = true,
                    .note = "previous else prong here", .note_index = previous_else, .note_is_token = true,
                };
            previous_else = prong.arrow - 1;
            continue;
        }
        for (size_t j = 0; j < prong.values.len; ++j) {
            ZigNodeIndex value = prong.values.items[j];
            const ZigAstNode *node = &tree.nodes[value];
            if (node->tag == ZIG_NODE_string_literal)
                return (ZigCheckSwitchValidation){.error = "cannot switch on strings", .error_index = value};
            if (node->tag != ZIG_NODE_identifier ||
                !sv_eq_cstr(zig_ast_token_slice(source, tree, node->main_token), "_")) continue;
            if (error_switch)
                return (ZigCheckSwitchValidation){
                    .error = "'_' prong is not allowed when switching on errors",
                    .error_index = prong.arrow - 1, .error_is_token = true,
                    .note = "consider using 'else'", .note_index = prong.arrow - 1, .note_is_token = true,
                };
            if (underscore != ZIG_INDEX_NONE)
                return (ZigCheckSwitchValidation){
                    .error = "multiple '_' prongs in switch expression", .error_index = value,
                    .note = "previous '_' prong here", .note_index = underscore,
                };
            if (zig_ast_case_inline(tree, index, prong.arrow, prong.values) != ZIG_INDEX_NONE)
                return (ZigCheckSwitchValidation){.error = "cannot inline '_' prong", .error_index = value};
            underscore = value;
        }
    }
    return result;
}

static ZigCheckDeclValidation decl_error(const char *message, uint32_t index, bool token) {
    return (ZigCheckDeclValidation){.error = message, .error_index = index, .error_is_token = token};
}

static void decl_operand(ZigCheckDeclValidation *decl, ZigNodeIndex node) {
    if (node != ZIG_INDEX_NONE) decl->operands[decl->operand_count++] = node;
}

ZigCheckDeclValidation zig_check_global_declaration(ZigAstView tree, StrView source, ZigNodeIndex node) {
    ZigVarRecord var;
    if (!zig_ast_var_record(tree, node, &var)) return (ZigCheckDeclValidation){0};
    ZigDeclModifiers modifiers = zig_ast_decl_modifiers(tree, var.token, false);
    bool is_extern = modifiers.linkage != ZIG_INDEX_NONE &&
        tree.tokens[modifiers.linkage].tag == ZIG_TOKEN_keyword_extern;
    if (modifiers.threadlocal_token != ZIG_INDEX_NONE && tree.tokens[var.token].tag != ZIG_TOKEN_keyword_var)
        return decl_error("threadlocal variable cannot be constant", modifiers.threadlocal_token, true);
    if (modifiers.library != ZIG_INDEX_NONE) {
        const char *error = zig_check_library_name_error(zig_ast_token_slice(source, tree, modifiers.library));
        if (error) return decl_error(error, modifiers.library, true);
    }
    if (var.init != ZIG_INDEX_NONE && is_extern)
        return decl_error("extern variables have no initializers", var.init, false);
    if (var.init == ZIG_INDEX_NONE && !is_extern)
        return decl_error("variables must be initialized", node, false);
    if (is_extern && var.type == ZIG_INDEX_NONE)
        return decl_error("unable to infer variable type", node, false);
    ZigCheckDeclValidation result = {.is_extern = is_extern};
    decl_operand(&result, var.type);
    decl_operand(&result, var.align);
    decl_operand(&result, var.section);
    decl_operand(&result, var.addrspace);
    decl_operand(&result, var.init);
    return result;
}

ZigCheckDeclValidation zig_check_function_declaration(ZigAstView tree, StrView source, ZigNodeIndex node,
                                                     bool is_type, bool has_body) {
    ZigNodeIndex buffer[1];
    ZigFnRecord fn;
    if (!zig_ast_fn_record(tree, node, buffer, &fn)) return (ZigCheckDeclValidation){0};
    if (is_type) {
        ZigTokenIndex lparen;
        ZigTokenIndex name = zig_ast_fn_name(tree, fn.token, &lparen);
        if (name != ZIG_INDEX_NONE) return decl_error("function type cannot have a name", name, true);
        if (fn.align != ZIG_INDEX_NONE) return decl_error("function type cannot have an alignment", fn.align, false);
        if (fn.addrspace != ZIG_INDEX_NONE)
            return decl_error("function type cannot have an addrspace", fn.addrspace, false);
        if (fn.section != ZIG_INDEX_NONE)
            return decl_error("function type cannot have a linksection", fn.section, false);
        ZigTokenIndex marker = zig_ast_first_token(tree, fn.result) - 1;
        if (tree.tokens[marker].tag == ZIG_TOKEN_bang)
            return decl_error("function type cannot have an inferred error set", marker, true);
        return (ZigCheckDeclValidation){0};
    }

    ZigDeclModifiers modifiers = zig_ast_decl_modifiers(tree, fn.token, true);
    ZigTokenTag linkage = modifiers.linkage == ZIG_INDEX_NONE ? ZIG_TOKEN_invalid : tree.tokens[modifiers.linkage].tag;
    bool is_extern = linkage == ZIG_TOKEN_keyword_extern;
    if (modifiers.library != ZIG_INDEX_NONE) {
        const char *error = zig_check_library_name_error(zig_ast_token_slice(source, tree, modifiers.library));
        if (error) return decl_error(error, modifiers.library, true);
    }
    if (fn.callconv != ZIG_INDEX_NONE && linkage == ZIG_TOKEN_keyword_inline)
        return decl_error("explicit callconv incompatible with inline keyword", fn.callconv, false);
    if (!has_body) {
        if (!is_extern) return decl_error("non-extern function has no body", fn.token, true);
        ZigTokenIndex marker = zig_ast_first_token(tree, fn.result) - 1;
        if (tree.tokens[marker].tag == ZIG_TOKEN_bang)
            return decl_error("function prototype may not have inferred error set", marker, true);
    }
    ZigCheckDeclValidation result = {.is_extern = is_extern};
    decl_operand(&result, fn.align);
    decl_operand(&result, fn.section);
    decl_operand(&result, fn.addrspace);
    return result;
}

ZigParameterIterator zig_check_parameters(ZigAstView tree, const ZigFnRecord *function) {
    ZigTokenIndex lparen;
    zig_ast_fn_name(tree, function->token, &lparen);
    return (ZigParameterIterator){tree, function->params, 0, lparen + 1, true};
}

ZigCheckParameter zig_check_parameter_next(ZigParameterIterator *iterator, StrView source, bool named) {
    ZigParameter raw;
    ZigAstView tree = iterator->ast;
    while (zig_ast_parameter_next(iterator, &raw)) {
        if (raw.anytype_ellipsis != ZIG_INDEX_NONE &&
            tree.tokens[raw.anytype_ellipsis].tag == ZIG_TOKEN_ellipsis3) break;
        if (!named && raw.anytype_ellipsis != ZIG_INDEX_NONE) continue;
        ZigCheckParameter result = {
            .kind = ZIG_CHECK_PARAM_VISIT,
            .name = ZIG_INDEX_NONE,
            .type = raw.anytype_ellipsis == ZIG_INDEX_NONE ? raw.type : ZIG_INDEX_NONE,
        };
        if (!named) return result;
        if (raw.name_token != ZIG_INDEX_NONE) {
            if (!sv_eq_cstr(zig_ast_token_slice(source, tree, raw.name_token), "_")) result.name = raw.name_token;
            return result;
        }
        if (raw.anytype_ellipsis != ZIG_INDEX_NONE)
            return (ZigCheckParameter){.kind = ZIG_CHECK_PARAM_MISSING_TOKEN, .error_index = raw.anytype_ellipsis};
        result.kind = ZIG_CHECK_PARAM_MISSING_NODE;
        result.error_index = raw.type;
        const ZigAstNode *type = &tree.nodes[raw.type];
        if (type->tag == ZIG_NODE_identifier &&
            !zig_check_is_primitive(zig_ast_token_slice(source, tree, type->main_token)))
            result.kind = ZIG_CHECK_PARAM_AMBIGUOUS;
        return result;
    }
    return (ZigCheckParameter){.kind = ZIG_CHECK_PARAM_END};
}

ZigNodeIndex zig_check_first_tuple_field(ZigAstView tree, ZigNodeSlice members) {
    for (size_t i = 0; i < members.len; ++i) {
        ZigFieldRecord field;
        if (zig_ast_field_record(tree, members.items[i], &field) && field.tuple_like)
            return members.items[i];
    }
    return ZIG_INDEX_NONE;
}

static ZigCheckFieldValidation field_error(ZigCheckFieldValidation result, const char *message,
                                           uint32_t index, bool token) {
    result.checks.error = message;
    result.checks.error_index = index;
    result.checks.error_is_token = token;
    return result;
}

ZigCheckFieldValidation zig_check_container_field(ZigAstView tree, ZigNodeIndex member,
                                                 ZigCheckFieldKind kind, ZigTokenTag layout, bool tagged) {
    ZigCheckFieldValidation result = {.type = ZIG_INDEX_NONE};
    ZigFieldRecord field;
    if (!zig_ast_field_record(tree, member, &field)) return result;
    ZigTokenIndex comptime = zig_ast_field_comptime(tree, field.token);
    bool packed = layout == ZIG_TOKEN_keyword_packed;
    bool external = layout == ZIG_TOKEN_keyword_extern;
    if ((kind == ZIG_CHECK_FIELD_UNION || kind == ZIG_CHECK_FIELD_ENUM) &&
        zig_ast_tuple_to_named(tree, field.type, field.tuple_like)) {
        field.type = ZIG_INDEX_NONE;
        field.tuple_like = false;
    }
    switch (kind) {
        case ZIG_CHECK_FIELD_TUPLE:
            if (!field.tuple_like) return field_error(result, "tuple field has a name", field.token, true);
            if (field.align != ZIG_INDEX_NONE) return field_error(result, "tuple field has alignment", field.token, true);
            if (field.value != ZIG_INDEX_NONE && comptime == ZIG_INDEX_NONE)
                return field_error(result, "non-comptime tuple field has default initialization value", field.token, true);
            if (field.value == ZIG_INDEX_NONE && comptime != ZIG_INDEX_NONE)
                return field_error(result, "comptime field without default initialization value", comptime, true);
            break;
        case ZIG_CHECK_FIELD_ENUM:
            if (field.tuple_like) return field_error(result, "enum field missing name", field.token, true);
            if (comptime != ZIG_INDEX_NONE)
                return field_error(result, "enum fields cannot be marked comptime", comptime, true);
            if (field.type != ZIG_INDEX_NONE) {
                result.suggest_tagged_union = true;
                return field_error(result, "enum fields do not have types", field.type, false);
            }
            if (field.align != ZIG_INDEX_NONE)
                return field_error(result, "enum fields cannot be aligned", field.align, false);
            break;
        case ZIG_CHECK_FIELD_UNION:
            if (field.tuple_like) return field_error(result, "union field missing name", field.token, true);
            if (comptime != ZIG_INDEX_NONE)
                return field_error(result, "union fields cannot be marked comptime", comptime, true);
            if (field.type == ZIG_INDEX_NONE && !tagged)
                return field_error(result, "union field missing type", member, false);
            break;
        case ZIG_CHECK_FIELD_STRUCT:
            if (field.type == ZIG_INDEX_NONE) return field_error(result, "struct field missing type", field.token, true);
            break;
    }
    result.type = field.type;
    if (field.align != ZIG_INDEX_NONE && packed) {
        if (kind == ZIG_CHECK_FIELD_STRUCT)
            return field_error(result, "unable to override alignment of packed struct fields", field.align, false);
        if (kind == ZIG_CHECK_FIELD_UNION)
            return field_error(result, "unable to override alignment of packed union fields", field.align, false);
    }
    decl_operand(&result.checks, field.align);
    decl_operand(&result.checks, field.value);
    if (kind == ZIG_CHECK_FIELD_STRUCT && comptime != ZIG_INDEX_NONE) {
        if (packed || external)
            return field_error(result, packed ? "packed struct fields cannot be marked comptime" :
                "extern struct fields cannot be marked comptime", comptime, true);
        if (field.value == ZIG_INDEX_NONE)
            return field_error(result, "comptime field without default initialization value", field.token, true);
    }
    return result;
}

ZigCheckContainerKind zig_check_container_kind(ZigAstView tree, ZigTokenIndex token) {
    switch (tree.tokens[token].tag) {
        case ZIG_TOKEN_keyword_struct: return ZIG_CHECK_CONTAINER_STRUCT;
        case ZIG_TOKEN_keyword_union: return ZIG_CHECK_CONTAINER_UNION;
        case ZIG_TOKEN_keyword_enum: return ZIG_CHECK_CONTAINER_ENUM;
        case ZIG_TOKEN_keyword_opaque: return ZIG_CHECK_CONTAINER_OPAQUE;
        default: return ZIG_CHECK_CONTAINER_UNKNOWN;
    }
}

const char *zig_check_container_name(ZigCheckContainerKind kind) {
    switch (kind) {
        case ZIG_CHECK_CONTAINER_STRUCT: return "struct";
        case ZIG_CHECK_CONTAINER_UNION: return "union";
        case ZIG_CHECK_CONTAINER_ENUM: return "enum";
        case ZIG_CHECK_CONTAINER_OPAQUE: return "opaque";
        case ZIG_CHECK_CONTAINER_UNKNOWN: return "";
    }
    return "";
}

ZigCheckMember zig_check_container_member(ZigAstView tree, ZigNodeIndex node, ZigCheckContainerKind container) {
    ZigAstNode member = tree.nodes[node];
    ZigCheckMember result = {.name = member.main_token + 1};
    switch (member.tag) {
        case ZIG_NODE_container_field:
        case ZIG_NODE_container_field_init:
        case ZIG_NODE_container_field_align: {
            ZigFieldRecord field;
            if (!zig_ast_field_record(tree, node, &field)) return result;
            bool named = !field.tuple_like ||
                ((container == ZIG_CHECK_CONTAINER_UNION || container == ZIG_CHECK_CONTAINER_ENUM) &&
                 zig_ast_tuple_to_named(tree, field.type, field.tuple_like));
            result.kind = ZIG_CHECK_MEMBER_FIELD;
            result.name = named ? field.token : ZIG_INDEX_NONE;
            break;
        }
        case ZIG_NODE_global_var_decl:
        case ZIG_NODE_local_var_decl:
        case ZIG_NODE_simple_var_decl:
        case ZIG_NODE_aligned_var_decl:
            result.kind = ZIG_CHECK_MEMBER_VARIABLE;
            result.is_mutable = tree.tokens[member.main_token].tag == ZIG_TOKEN_keyword_var;
            break;
        case ZIG_NODE_fn_proto_simple:
        case ZIG_NODE_fn_proto_multi:
        case ZIG_NODE_fn_proto_one:
        case ZIG_NODE_fn_proto:
        case ZIG_NODE_fn_decl:
            result.kind = ZIG_CHECK_MEMBER_FUNCTION;
            if (tree.tokens[result.name].tag != ZIG_TOKEN_identifier) result.name = ZIG_INDEX_NONE;
            break;
        case ZIG_NODE_comptime_: result.kind = ZIG_CHECK_MEMBER_COMPTIME; break;
        case ZIG_NODE_test_decl: result.kind = ZIG_CHECK_MEMBER_TEST; break;
        default: break;
    }
    return result;
}

ZigCheckCapture zig_check_capture(ZigAstView tree, StrView source, ZigTokenIndex token) {
    if (token == ZIG_INDEX_NONE)
        return (ZigCheckCapture){.name = ZIG_INDEX_NONE, .next = ZIG_INDEX_NONE, .tag_name = ZIG_INDEX_NONE};
    bool by_reference = tree.tokens[token].tag == ZIG_TOKEN_asterisk;
    ZigTokenIndex name = token + (by_reference ? 1u : 0u);
    ZigTokenIndex tag = tree.tokens[name + 1].tag == ZIG_TOKEN_comma ? name + 2 : ZIG_INDEX_NONE;
    return (ZigCheckCapture){
        .name = name, .next = name + 2, .tag_name = tag, .by_reference = by_reference,
        .discarded = sv_eq_cstr(zig_ast_token_slice(source, tree, name), "_"),
    };
}

ZigCheckForInput zig_check_for_input(ZigAstView tree, StrView source, ZigNodeIndex input, ZigTokenIndex token) {
    ZigCheckForInput result = {
        .capture = zig_check_capture(tree, source, token),
        .first = input, .second = ZIG_INDEX_NONE, .bounded = true,
    };
    if (result.capture.discarded && result.capture.by_reference) {
        result.error = "pointer modifier invalid on discard";
        result.error_token = token;
    } else if (tree.nodes[input].tag == ZIG_NODE_for_range) {
        if (result.capture.by_reference) {
            result.error = "cannot capture reference to range";
            result.error_token = result.capture.name;
        }
        result.first = tree.nodes[input].data.lhs;
        result.second = tree.nodes[input].data.rhs;
        result.bounded = result.second != ZIG_INDEX_NONE;
    }
    return result;
}

bool zig_check_error_switch(ZigAstView tree, StrView source, ZigNodeIndex node,
                            ZigTokenIndex capture, bool needs_label, ZigSwitchRecord *out) {
    if (node == ZIG_INDEX_NONE || capture == ZIG_INDEX_NONE) return false;
    ZigSwitchRecord candidate;
    if (!zig_ast_switch_record(tree, node, &candidate) ||
        (candidate.label != ZIG_INDEX_NONE) != needs_label ||
        tree.nodes[candidate.cond].tag != ZIG_NODE_identifier) return false;
    StrView condition = zig_ast_token_slice(source, tree, tree.nodes[candidate.cond].main_token);
    if (!zig_check_identifiers_equal(zig_ast_token_slice(source, tree, capture), condition)) return false;
    *out = candidate;
    return true;
}

bool zig_check_is_discard(ZigAstView tree, StrView source, ZigNodeIndex node) {
    return tree.nodes[node].tag == ZIG_NODE_identifier &&
        sv_eq_cstr(zig_ast_token_slice(source, tree, tree.nodes[node].main_token), "_");
}

ZigCheckLocal zig_check_local_declaration(ZigAstView tree, StrView source, ZigNodeIndex node,
                                         bool destructure, bool in_comptime) {
    ZigCheckLocal result = {0};
    ZigVarRecord decl;
    if (!zig_ast_var_record(tree, node, &decl)) {
        if (zig_check_is_discard(tree, source, node)) result.kind = ZIG_CHECK_LOCAL_DISCARD;
        return result;
    }
    result.kind = ZIG_CHECK_LOCAL_DECLARATION;
    result.name = decl.token + 1;
    result.invalid_name = sv_eq_cstr(zig_ast_token_slice(source, tree, result.name), "_");
    result.comptime = zig_ast_decl_modifiers(tree, decl.token, false).comptime_token;
    result.constant = tree.tokens[decl.token].tag == ZIG_TOKEN_keyword_const;
    result.introduces_binding = !destructure || tree.nodes[node].tag != ZIG_NODE_global_var_decl;
    result.type = decl.type;
    result.align = decl.align;
    result.initializer = decl.init;
    if (!destructure && decl.init == ZIG_INDEX_NONE)
        result.restrictions = decl_error("variables must be initialized", node, false);
    else if (decl.addrspace != ZIG_INDEX_NONE)
        result.restrictions = decl_error("cannot set address space of local variable '", tree.nodes[decl.addrspace].main_token, true);
    else if (decl.section != ZIG_INDEX_NONE)
        result.restrictions = decl_error("cannot set section of local variable '", tree.nodes[decl.section].main_token, true);
    if (!destructure && result.comptime != ZIG_INDEX_NONE) {
        if (result.constant)
            result.comptime_warning = "'comptime const' is redundant; instead wrap the initialization expression with 'comptime'";
        else if (in_comptime)
            result.comptime_error = "'comptime var' is redundant in comptime scope";
    }
    return result;
}
