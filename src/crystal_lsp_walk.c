#include "crystal_lsp_walk.h"

#include "base/sort.h"

static bool jumps(CrystalStatement statement) {
    switch (statement.kind) {
    case CRYSTAL_NODE_Return:
    case CRYSTAL_NODE_Break:
    case CRYSTAL_NODE_Next:
        return true;
    case CRYSTAL_NODE_Call:
        return !statement.has_receiver && !statement.has_block &&
               (sv_eq_cstr(statement.name, "raise") || sv_eq_cstr(statement.name, "exit") ||
                sv_eq_cstr(statement.name, "abort"));
    default:
        return false;
    }
}

void crystal_lsp_walk_statements(size_t count, const CrystalStatementOps* ops, void* context) {
    bool unreachable = false;
    for (size_t i = 0; i < count; ++i) {
        ops->visit(context, i, unreachable);
        unreachable = jumps(ops->read(context, i));
    }
}

void crystal_lsp_walk_unpack(void* node, const CrystalUnpackOps* ops, void* context) {
    if (!node) return;
    const CrystalUnpackNode unpack = ops->read(node);
    switch (unpack.kind) {
    case CRYSTAL_NODE_Expressions:
        for (size_t i = 0; i < unpack.elements; ++i) {
            crystal_lsp_walk_unpack(ops->element(node, i), ops, context);
        }
        break;
    case CRYSTAL_NODE_Splat:
        crystal_lsp_walk_unpack(unpack.operand, ops, context);
        break;
    case CRYSTAL_NODE_Var:
        if (unpack.name.len && !sv_eq_cstr(unpack.name, "_")) ops->bind(context, node, unpack.name);
        break;
    default: break;
    }
}

static void bind_parameter(void* arg, bool abstract_owner, const CrystalParameterOps* ops, void* context) {
    if (!arg) return;
    const CrystalParameter parameter = ops->read(arg);
    if (parameter.default_value) ops->visit(context, parameter.default_value);
    if (parameter.named) ops->bind(context, arg, abstract_owner);
}

void crystal_lsp_walk_parameters(const void* declaration, size_t count, void* double_splat, void* block,
                                 bool abstract, CrystalNodeKind body_kind, size_t body_count,
                                 const CrystalParameterOps* ops, void* context) {
    const bool abstract_owner = abstract || body_kind == CRYSTAL_NODE_Nop ||
                                (body_kind == CRYSTAL_NODE_Expressions && body_count == 0);
    for (size_t i = 0; i < count; ++i) {
        bind_parameter(ops->argument(declaration, i), abstract_owner, ops, context);
    }
    bind_parameter(double_splat, abstract_owner, ops, context);
    bind_parameter(block, abstract_owner, ops, context);
}

void crystal_lsp_walk_assignment(CrystalNodeKind kind, void* target, void* value, void* type,
                                 size_t targets, size_t values, bool type_scope,
                                 const CrystalAssignmentOps* ops, void* context) {
    if (kind == CRYSTAL_NODE_MultiAssign) {
        for (size_t i = 0; i < values; ++i) ops->visit(context, ops->item(context, true, i));
        for (size_t i = 0; i < targets; ++i) {
            void* item = ops->item(context, false, i);
            CrystalAssignmentTarget view = ops->target(item);
            if (view.kind == CRYSTAL_NODE_Splat) {
                item = view.operand;
                view = ops->target(item);
            }
            if (view.kind == CRYSTAL_NODE_Var) ops->local(context, item, true, NULL, NULL, 1);
            else ops->visit(context, item);
        }
        return;
    }

    const CrystalNodeKind target_kind = ops->target(target).kind;
    const bool local = target_kind == CRYSTAL_NODE_Var;
    const bool class_var = target_kind == CRYSTAL_NODE_ClassVar;
    const bool instance_var = target_kind == CRYSTAL_NODE_InstanceVar;
    switch (kind) {
    case CRYSTAL_NODE_Assign:
        ops->visit(context, value);
        if (local) ops->local(context, target, true, value, NULL, 0);
        else if (target_kind == CRYSTAL_NODE_Path) ops->constant(context, target);
        else if (instance_var || class_var) ops->member(context, target, class_var, false);
        else ops->visit(context, target);
        break;
    case CRYSTAL_NODE_OpAssign:
        if (local) ops->local(context, target, false, NULL, NULL, 0);
        else ops->visit(context, target);
        ops->visit(context, value);
        break;
    case CRYSTAL_NODE_TypeDeclaration:
        ops->visit(context, value);
        if (local && !type_scope) ops->local(context, target, true, value, type, 0);
        else if (instance_var || class_var) ops->member(context, target, class_var, true);
        break;
    case CRYSTAL_NODE_UninitializedVar:
        if (local) ops->local(context, target, true, NULL, type, 0);
        else if (instance_var) ops->member(context, target, false, true);
        break;
    case CRYSTAL_NODE_Out:
        if (local) ops->local(context, target, true, NULL, NULL, 3);
        else ops->visit(context, target);
        break;
    default: break;
    }
}

void crystal_lsp_mark_macro(int scope, CrystalAnalysisScope (*read)(const void*, int),
                            void (*mark)(void*, int), void* context) {
    while (scope >= 0) {
        const CrystalAnalysisScope current = read(context, scope);
        mark(context, scope);
        scope = current.closure ? current.parent : -1;
    }
}

void crystal_lsp_walk_call(CrystalAnalysisCall call, int scope, const CrystalAnalysisCallOps* ops, void* context) {
    if ((!call.receiver && (sv_eq_cstr(call.name, "render") || sv_eq_cstr(call.name, "templated") ||
                            sv_eq_cstr(call.name, "ecr") || sv_eq_cstr(call.name, "render_template"))) ||
        (call.receiver && sv_eq_cstr(call.receiver_root, "ECR"))) {
        crystal_lsp_mark_macro(scope, ops->scope, ops->mark_macro, context);
    }

    ops->visit(context, call.receiver);
    if (call.named) ops->name(context);
    const CrystalAnalysisScope current = ops->scope(context, scope);
    CrystalAnalysisScope isolated = current;
    while (isolated.closure && isolated.parent >= 0) isolated = ops->scope(context, isolated.parent);
    const bool macro_args = !call.receiver && (isolated.type_body || isolated.file_body);
    for (size_t i = 0; i < call.arguments; ++i) {
        const CrystalAnalysisArgument arg = ops->argument(context, i, false);
        ops->visit(context, macro_args && arg.macro_declaration ? arg.value : arg.node);
    }
    for (size_t i = 0; i < call.named_arguments; ++i) {
        ops->visit(context, ops->argument(context, i, true).value);
    }
    ops->visit(context, call.block_argument);
    ops->visit(context, call.block);
    if (!call.receiver) {
        if (current.type_body) ops->accessors(context);
        ops->record(context);
    }
}

void crystal_lsp_walk_block(size_t arguments, const CrystalBlockOps* ops, void* context) {
    for (size_t i = 0; i < arguments; ++i) {
        const StrView name = ops->argument(context, i);
        if (!name.len || sv_eq_cstr(name, "_")) continue;
        ops->bind(context, i, ops->shadows(context, name));
    }
    ops->unpack(context);
    ops->body(context);
}

void crystal_lsp_walk_callable(CrystalCallable callable, const CrystalCallableOps* ops, void* context) {
    const bool proc = callable.kind == CRYSTAL_NODE_ProcLiteral;
    const bool foreign = callable.kind == CRYSTAL_NODE_FunDef;
    if (!proc) {
        if (callable.kind == CRYSTAL_NODE_Macro) {
            ops->record(context, "macro", false, false);
            return;
        }
        ops->record(context, foreign ? "fun" : "def", !foreign && callable.receiver != NULL, true);
        if (foreign && !callable.body) return;
        if (!foreign) ops->visit(context, callable.receiver);
    }
    const int saved = ops->enter(context, proc);
    if (foreign) {
        for (size_t i = 0; i < callable.arguments; ++i) ops->foreign_parameter(context, i);
    } else {
        ops->parameters(context, callable.declaration);
    }
    ops->visit(context, callable.body);
    ops->leave(context, saved);
}

void crystal_lsp_walk_type_declaration(CrystalTypeDeclaration type, const CrystalTypeDeclarationOps* ops, void* context) {
    const char* kind;
    switch (type.kind) {
    case CRYSTAL_NODE_ClassDef: kind = type.is_struct ? "struct" : "class"; break;
    case CRYSTAL_NODE_ModuleDef: kind = "module"; break;
    case CRYSTAL_NODE_EnumDef: kind = "enum"; break;
    case CRYSTAL_NODE_LibDef: kind = "lib"; break;
    case CRYSTAL_NODE_CStructOrUnionDef: {
        const int def = ops->record(context, type.is_union ? "union" : "struct", false, false);
        ops->enter_owner(context, def, false);
        ops->visit(context, type.body);
        ops->leave_owner(context);
        return;
    }
    case CRYSTAL_NODE_Alias:
        ops->record(context, "alias", true, false);
        ops->visit(context, type.value);
        return;
    case CRYSTAL_NODE_TypeDef:
        ops->record(context, "alias", false, false);
        return;
    case CRYSTAL_NODE_AnnotationDef:
        ops->record(context, "annotation", true, false);
        return;
    default: return;
    }
    const int def = ops->record(context, kind, true, true);
    ops->enter_owner(context, def, true);
    const int saved = ops->enter_scope(context);
    ops->visit(context, type.body);
    for (size_t i = 0; i < type.members; ++i) ops->visit(context, ops->member(context, i));
    ops->leave_scope(context, saved);
    if (type.kind == CRYSTAL_NODE_EnumDef) {
        for (size_t i = 0; i < type.members; ++i) ops->enum_member(context, ops->member(context, i), def);
    }
    ops->leave_owner(context);
}

void crystal_lsp_walk_rescue(size_t types, void* body, bool named, StrView name, CrystalAstLocation location,
                             size_t lines, const CrystalRescueOps* ops, void* context) {
    for (size_t i = 0; i < types; ++i) ops->visit(context, ops->type(context, i));
    if (named) {
        CrystalDiagRange range = crystal_lsp_range_at(location, 0, lines, ops->line, context);
        if (range.start_line >= 0 && (size_t)range.start_line < lines) {
            const StrView line = ops->line(context, (size_t)range.start_line);
            const size_t offset = sv_find(line, name, (size_t)range.start_col + 6);
            if (offset != SV_NPOS) {
                range.start_col = (int)offset;
                range.end_col = (int)(offset + name.len);
            }
        }
        ops->bind(context, range);
    }
    ops->visit(context, body);
}

void crystal_lsp_walk_node(CrystalNodeKind kind, void* node, const CrystalAnalysisWalkOps* ops, void* context) {
    if (!node) return;
    switch (kind) {
    case CRYSTAL_NODE_Expressions: ops->statements(context, node); return;
    case CRYSTAL_NODE_Var: ops->local(context, node); return;
    case CRYSTAL_NODE_Assign: case CRYSTAL_NODE_OpAssign: case CRYSTAL_NODE_MultiAssign:
    case CRYSTAL_NODE_TypeDeclaration: case CRYSTAL_NODE_UninitializedVar: case CRYSTAL_NODE_Out:
        ops->assignment(context, node);
        return;
    case CRYSTAL_NODE_InstanceVar: ops->name(context, node, CRYSTAL_NAME_INSTANCE_VAR); return;
    case CRYSTAL_NODE_ClassVar: ops->name(context, node, CRYSTAL_NAME_CLASS_VAR); return;
    case CRYSTAL_NODE_Path: ops->name(context, node, CRYSTAL_NAME_PATH); return;
    case CRYSTAL_NODE_Call: ops->call(context, node); return;
    case CRYSTAL_NODE_Block: ops->block(context, node); return;
    case CRYSTAL_NODE_ProcLiteral: case CRYSTAL_NODE_Def: case CRYSTAL_NODE_Macro: case CRYSTAL_NODE_FunDef:
        ops->callable(context, node);
        return;
    case CRYSTAL_NODE_ClassDef: case CRYSTAL_NODE_ModuleDef: case CRYSTAL_NODE_EnumDef: case CRYSTAL_NODE_LibDef:
    case CRYSTAL_NODE_CStructOrUnionDef: case CRYSTAL_NODE_Alias: case CRYSTAL_NODE_TypeDef: case CRYSTAL_NODE_AnnotationDef:
        ops->type(context, node);
        return;
    case CRYSTAL_NODE_Rescue: ops->rescue(context, node); return;
    case CRYSTAL_NODE_Include: case CRYSTAL_NODE_Extend:
        ops->include_type(context, node, kind == CRYSTAL_NODE_Include);
        return;
    case CRYSTAL_NODE_MacroExpression: case CRYSTAL_NODE_MacroIf: case CRYSTAL_NODE_MacroFor:
    case CRYSTAL_NODE_MacroLiteral: case CRYSTAL_NODE_MacroVar: case CRYSTAL_NODE_MacroVerbatim:
        ops->macro(context);
        return;
    case CRYSTAL_NODE_Require: ops->require(context, node); return;
    default: ops->children(context, node); return;
    }
}

static int child_position(const void* left, const void* right, void* context) {
    (void)context;
    const CrystalAstLocation a = ((const CrystalWalkChild*)left)->location;
    const CrystalAstLocation b = ((const CrystalWalkChild*)right)->location;
    if (a.line != b.line) return a.line < b.line ? -1 : 1;
    if (a.column != b.column) return a.column < b.column ? -1 : 1;
    return 0;
}

void crystal_lsp_walk_children(CrystalWalkChild* children, size_t count, CrystalUnknownChildOrder legacy_order,
                               CrystalWalkNode visit, void* context) {
    if (count > 1) {
        size_t known = 0;
        while (known < count && children[known].location.line > 0) ++known;
        if (known == count) sort_stable(children, count, sizeof(*children), child_position, NULL);
        else legacy_order(children, count);
    }
    for (size_t i = 0; i < count; ++i) visit(context, children[i].node);
}

static void accessor_signature(Str* signature, StrView macro, CrystalAccessorArgument arg) {
    str_set(signature, macro);
    str_push(signature, ' ');
    str_append(signature, arg.name);
    if (arg.type.len) {
        str_append(signature, SV_LIT(" : "));
        str_append(signature, arg.type);
    }
}

void crystal_lsp_walk_accessors(StrView macro, size_t arguments, const CrystalAccessorOps* ops, void* context) {
    const bool class_method = sv_starts_with(macro, SV_LIT("class_"));
    StrView method = macro;
    if (class_method) {
        method.ptr += 6;
        method.len -= 6;
    }
    char suffix = 0;
    if (method.len && (method.ptr[method.len - 1] == '?' || method.ptr[method.len - 1] == '!')) {
        suffix = method.ptr[--method.len];
    }
    const bool property = sv_eq_cstr(method, "property");
    const bool getter = property || sv_eq_cstr(method, "getter");
    const bool setter = property || (suffix == 0 && sv_eq_cstr(method, "setter"));
    if (!getter && !setter) return;

    Str name = {0};
    Str signature = {0};
    for (size_t i = 0; i < arguments; ++i) {
        const CrystalAccessorArgument arg = ops->argument(context, i);
        if (!arg.name.len) continue;
        accessor_signature(&signature, macro, arg);
        if (getter) {
            str_set(&name, arg.name);
            if (suffix == '?') str_push(&name, suffix);
            ops->method(context, i, "getter", str_view(&name), str_view(&signature), arg.type, class_method);
            if (suffix == '!') ops->method(context, i, "getter", arg.name, str_view(&signature), arg.type, false);
        }
        if (setter) {
            str_set(&name, arg.name);
            str_push(&name, '=');
            ops->method(context, i, "setter", str_view(&name), str_view(&signature), (StrView){0}, class_method);
        }
        str_set(&name, class_method ? SV_LIT("@@") : SV_LIT("@"));
        str_append(&name, arg.name);
        ops->variable(context, i, str_view(&name));
    }
    str_free(&signature);
    str_free(&name);
}

void crystal_lsp_walk_record(StrView macro, bool path_name, size_t arguments, const CrystalRecordOps* ops, void* context) {
    if (!sv_eq_cstr(macro, "record") || !path_name || arguments == 0) return;
    ops->enter(context);
    Str signature = {0};
    for (size_t i = 1; i < arguments; ++i) {
        const CrystalAccessorArgument arg = ops->argument(context, i);
        if (!arg.name.len) continue;
        accessor_signature(&signature, SV_LIT("getter"), arg);
        ops->method(context, i, "getter", arg.name, str_view(&signature), arg.type, false);
    }
    str_free(&signature);
    ops->leave(context);
}

void crystal_lsp_owner_push(CrystalTypeOwners* owners, StrView owner, int definition) {
    array_push(owners, ((CrystalTypeOwner){str_from(owner), definition}));
}

void crystal_lsp_owner_pop(CrystalTypeOwners* owners) {
    if (!owners->len) return;
    CrystalTypeOwner owner = array_pop(owners);
    str_free(&owner.owner);
}

void crystal_lsp_owners_free(CrystalTypeOwners* owners) {
    while (owners->len) crystal_lsp_owner_pop(owners);
    array_free(owners);
}

StrView crystal_lsp_owner_name(const CrystalTypeOwners* owners) {
    return owners->len ? str_view(&array_last(owners).owner) : SV_LIT("");
}

int crystal_lsp_owner_definition(const CrystalTypeOwners* owners) {
    return owners->len ? array_last(owners).definition : -1;
}

void crystal_lsp_qualified_name(Str* output, StrView owner, StrView name, bool global) {
    if (global) {
        if (sv_starts_with(name, SV_LIT("::"))) {
            name.ptr += 2;
            name.len -= 2;
        }
    } else if (owner.len) {
        str_append(output, owner);
        str_append(output, SV_LIT("::"));
    }
    str_append(output, name);
}
