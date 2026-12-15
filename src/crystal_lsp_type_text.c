#include "crystal_lsp_type_text.h"

#include "crystal_lsp_stdlib_lookup.h"
#include "crystal_lsp_walk.h"

static const char* number_type(CrystalNumberKind number) {
    switch (number) {
    case CRYSTAL_NUM_I8: return "Int8";
    case CRYSTAL_NUM_I16: return "Int16";
    case CRYSTAL_NUM_I64: return "Int64";
    case CRYSTAL_NUM_I128: return "Int128";
    case CRYSTAL_NUM_U8: return "UInt8";
    case CRYSTAL_NUM_U16: return "UInt16";
    case CRYSTAL_NUM_U32: return "UInt32";
    case CRYSTAL_NUM_U64: return "UInt64";
    case CRYSTAL_NUM_U128: return "UInt128";
    case CRYSTAL_NUM_F32: return "Float32";
    case CRYSTAL_NUM_F64: return "Float64";
    default: return "Int32";
    }
}

const char* crystal_lsp_literal_type(CrystalNodeKind kind, CrystalNumberKind number) {
    switch (kind) {
    case CRYSTAL_NODE_NumberLiteral: return number_type(number);
    case CRYSTAL_NODE_StringLiteral:
    case CRYSTAL_NODE_StringInterpolation: return "String";
    case CRYSTAL_NODE_CharLiteral: return "Char";
    case CRYSTAL_NODE_SymbolLiteral: return "Symbol";
    case CRYSTAL_NODE_BoolLiteral: return "Bool";
    case CRYSTAL_NODE_NilLiteral: return "Nil";
    case CRYSTAL_NODE_RegexLiteral: return "Regex";
    case CRYSTAL_NODE_RangeLiteral: return "Range";
    case CRYSTAL_NODE_ProcLiteral: return "Proc";
    case CRYSTAL_NODE_TupleLiteral: return "Tuple";
    case CRYSTAL_NODE_NamedTupleLiteral: return "NamedTuple";
    default: return NULL;
    }
}

void crystal_lsp_header_text(Str* output, CrystalAstLocation start, size_t line_count,
                             CrystalPositionLine line_at, const void* context) {
    if (start.line <= 0 || (size_t)start.line > line_count) return;
    size_t index = (size_t)(start.line - 1);
    StrView line = line_at(context, index);
    size_t column = (size_t)crystal_lsp_byte_column(line, start.column);
    int depth = 0;
    char quote = 0;
    bool pending_space = false;
    for (int guard = 0; guard < 40; ++guard) {
        for (size_t i = column; i < line.len; ++i) {
            const char c = line.ptr[i];
            if (quote) {
                str_push(output, c);
                if (c == '\\' && i + 1 < line.len) str_push(output, line.ptr[++i]);
                else if (c == quote) quote = 0;
                continue;
            }
            if (c == '#' && !(i + 1 < line.len && line.ptr[i + 1] == '{')) break;
            if (c == ';' && depth == 0) return;
            if (c == '"' || c == '\'') quote = c;
            if (c == '(' || c == '[' || c == '{') ++depth;
            if (c == ')' || c == ']' || c == '}') --depth;
            if (c == ' ' || c == '\t') {
                pending_space = output->len != 0;
                continue;
            }
            if (pending_space) str_push(output, ' ');
            pending_space = false;
            str_push(output, c);
        }
        if ((depth <= 0 && !quote) || ++index == line_count) break;
        column = 0;
        line = line_at(context, index);
        const StrView text = str_view(output);
        pending_space = text.len != 0 && text.ptr[text.len - 1] != '(' && text.ptr[text.len - 1] != '[';
    }
}

static void render_arguments(Str* out, const void* node, const CrystalTypeTextOps* ops,
                             size_t count, StrView separator) {
    for (size_t i = 0; i < count; ++i) {
        if (i) str_append(out, separator);
        crystal_lsp_type_text(out, ops->argument(node, i), ops);
    }
}

static void render_generic(Str* out, const void* node, CrystalTypeTextNode type, const CrystalTypeTextOps* ops) {
    if (type.arguments && (type.suffix == CRYSTAL_TYPE_SUFFIX_QUESTION ||
                           type.suffix == CRYSTAL_TYPE_SUFFIX_ASTERISK)) {
        crystal_lsp_type_text(out, ops->argument(node, 0), ops);
        str_push(out, type.suffix == CRYSTAL_TYPE_SUFFIX_QUESTION ? '?' : '*');
        return;
    }
    if (type.suffix == CRYSTAL_TYPE_SUFFIX_BRACKET && type.arguments == 2) {
        crystal_lsp_type_text(out, ops->argument(node, 0), ops);
        str_push(out, '[');
        crystal_lsp_type_text(out, ops->argument(node, 1), ops);
        str_push(out, ']');
        return;
    }
    crystal_lsp_type_text(out, type.name_node, ops);
    str_push(out, '(');
    render_arguments(out, node, ops, type.arguments, SV_LIT(", "));
    for (size_t i = 0; i < type.named_arguments; ++i) {
        if (type.arguments || i) str_append(out, SV_LIT(", "));
        const CrystalTypeNamedArgument arg = ops->named_argument(node, i);
        str_append(out, arg.name);
        str_append(out, SV_LIT(": "));
        crystal_lsp_type_text(out, arg.value, ops);
    }
    str_push(out, ')');
}

void crystal_lsp_type_text(Str* out, const void* node, const CrystalTypeTextOps* ops) {
    if (!node) return;
    const CrystalTypeTextNode type = ops->node(node);
    switch (type.kind) {
    case CRYSTAL_NODE_Path:
        if (type.global_path) str_append(out, SV_LIT("::"));
        for (size_t i = 0; i < type.names; ++i) {
            if (i) str_append(out, SV_LIT("::"));
            str_append(out, ops->name(node, i));
        }
        return;
    case CRYSTAL_NODE_Generic: render_generic(out, node, type, ops); return;
    case CRYSTAL_NODE_Union:
        if (type.arguments == 2) {
            const void* right = ops->argument(node, 1);
            const CrystalTypeTextNode tail = ops->node(right);
            if (tail.kind == CRYSTAL_NODE_Path && tail.global_path && tail.names == 1 &&
                sv_eq_cstr(ops->name(right, 0), "Nil")) {
                crystal_lsp_type_text(out, ops->argument(node, 0), ops);
                str_push(out, '?');
                return;
            }
        }
        render_arguments(out, node, ops, type.arguments, SV_LIT(" | "));
        return;
    case CRYSTAL_NODE_Metaclass:
        crystal_lsp_type_text(out, type.name_node, ops);
        str_append(out, SV_LIT(".class"));
        return;
    case CRYSTAL_NODE_ProcNotation: {
        const size_t start = out->len;
        render_arguments(out, node, ops, type.arguments, SV_LIT(", "));
        str_append(out, out->len == start ? SV_LIT("->") : SV_LIT(" ->"));
        if (type.operand) {
            str_push(out, ' ');
            crystal_lsp_type_text(out, type.operand, ops);
        }
        return;
    }
    case CRYSTAL_NODE_Self: str_append(out, SV_LIT("self")); return;
    case CRYSTAL_NODE_Underscore: str_push(out, '_'); return;
    case CRYSTAL_NODE_NumberLiteral: str_append(out, type.value); return;
    case CRYSTAL_NODE_Splat:
        str_push(out, '*');
        crystal_lsp_type_text(out, type.operand, ops);
        return;
    case CRYSTAL_NODE_TypeOf: str_append(out, SV_LIT("typeof(...)")); return;
    default: return;
    }
}

typedef struct {
    const CrystalInferOps* ops;
    const void* context;
    size_t definitions;
} Inference;

static void infer(Str* out, const void* node, int depth, const Inference* state);

static void infer_array(Str* out, const void* node, CrystalInferNode view, int depth, const Inference* state) {
    str_append(out, SV_LIT("Array"));
    if (view.first) {
        str_push(out, '(');
        state->ops->render(out, view.first);
        str_push(out, ')');
        return;
    }
    Str element = {0};
    Str next = {0};
    for (size_t i = 0; i < view.elements; ++i) {
        str_clear(&next);
        infer(&next, state->ops->element(node, i), depth + 1, state);
        if (!next.len || (element.len && !sv_eq(str_view(&element), str_view(&next)))) {
            str_clear(&element);
            break;
        }
        if (!element.len) str_set(&element, str_view(&next));
    }
    if (element.len) {
        str_push(out, '(');
        str_append(out, str_view(&element));
        str_push(out, ')');
    }
    str_free(&next);
    str_free(&element);
}

static void infer_hash(Str* out, CrystalInferNode view, int depth, const Inference* state) {
    str_append(out, SV_LIT("Hash"));
    if (view.typed_hash) {
        str_push(out, '(');
        state->ops->render(out, view.first);
        str_append(out, SV_LIT(", "));
        state->ops->render(out, view.second);
        str_push(out, ')');
    } else if (view.elements) {
        Str key = {0};
        Str value = {0};
        infer(&key, view.first, depth + 1, state);
        infer(&value, view.second, depth + 1, state);
        if (key.len && value.len) {
            str_push(out, '(');
            str_append(out, str_view(&key));
            str_append(out, SV_LIT(", "));
            str_append(out, str_view(&value));
            str_push(out, ')');
        }
        str_free(&key);
        str_free(&value);
    }
}

static void infer_call(Str* out, CrystalInferNode view, int depth, const Inference* state) {
    if (view.receiver && sv_eq_cstr(view.name, "new") &&
        (view.receiver_kind == CRYSTAL_NODE_Path || view.receiver_kind == CRYSTAL_NODE_Generic)) {
        state->ops->render(out, view.receiver);
        return;
    }
    Str receiver = {0};
    if (view.receiver) infer(&receiver, view.receiver, depth + 1, state);
    const StrView owner = crystal_lsp_base_type(str_view(&receiver));
    if (!view.receiver || owner.len) {
        for (size_t i = 0; i < state->definitions; ++i) {
            const CrystalInferDefinition def = state->ops->definition(state->context, i);
            if (!(sv_eq_cstr(def.kind, "def") || sv_eq_cstr(def.kind, "getter")) ||
                !sv_eq(def.name, view.name) || !def.return_type.len) continue;
            if (owner.len && !sv_eq(def.owner, owner) && !sv_eq(crystal_lsp_base_type(def.owner), owner)) continue;
            str_append(out, def.return_type);
            break;
        }
    }
    str_free(&receiver);
}

static void infer(Str* out, const void* node, int depth, const Inference* state) {
    if (!node || depth > 8) return;
    const CrystalInferNode view = state->ops->node(node);
    const char* literal = crystal_lsp_literal_type(view.kind, view.number);
    if (literal) {
        str_append_cstr(out, literal);
        return;
    }
    switch (view.kind) {
    case CRYSTAL_NODE_ArrayLiteral:
    case CRYSTAL_NODE_HashLiteral:
        if (view.explicit_type) state->ops->render(out, view.explicit_type);
        else if (view.kind == CRYSTAL_NODE_ArrayLiteral) infer_array(out, node, view, depth, state);
        else infer_hash(out, view, depth, state);
        return;
    case CRYSTAL_NODE_Cast:
    case CRYSTAL_NODE_NilableCast:
        state->ops->render(out, view.first);
        if (view.kind == CRYSTAL_NODE_NilableCast) str_push(out, '?');
        return;
    case CRYSTAL_NODE_Expressions:
        if (view.elements) infer(out, state->ops->element(node, view.elements - 1), depth + 1, state);
        return;
    case CRYSTAL_NODE_Var: {
        const CrystalInferLocal local = state->ops->local(state->context, node);
        if (local.declared_type) state->ops->render(out, local.declared_type);
        else if (local.first_value != node) infer(out, local.first_value, depth + 1, state);
        return;
    }
    case CRYSTAL_NODE_Call: infer_call(out, view, depth, state); return;
    default: return;
    }
}

void crystal_lsp_infer_type(Str* output, const void* node, int depth, size_t definitions,
                            const CrystalInferOps* ops, const void* context) {
    const Inference state = {ops, context, definitions};
    infer(output, node, depth, &state);
}

static void method_doc_tail(Str* output, StrView owner, StrView documentation) {
    if (owner.len) {
        str_append(output, SV_LIT("\n\n*"));
        str_append(output, owner);
        str_push(output, '*');
    }
    if (documentation.len) {
        str_append(output, SV_LIT("\n\n"));
        str_append(output, documentation);
    }
}

void crystal_lsp_method_doc(Str* output, CrystalMethodText method) {
    str_append(output, SV_LIT("```crystal\n"));
    str_append(output, method.signature);
    str_append(output, SV_LIT("\n```"));
    method_doc_tail(output, method.owner, method.documentation);
}

void crystal_lsp_method_hover(Str* output, size_t count, CrystalMethodTextRead read, const void* context) {
    if (!count) return;
    const CrystalMethodText first = read(context, 0);
    StrView documentation = first.documentation;
    str_append(output, SV_LIT("```crystal\n"));
    for (size_t i = 0; i < count; ++i) {
        if (i >= 6 && documentation.len) break;
        const CrystalMethodText method = i ? read(context, i) : first;
        if (i < 6) {
            str_append(output, method.signature);
            str_push(output, '\n');
        }
        if (!documentation.len) documentation = method.documentation;
    }
    str_append(output, SV_LIT("```"));
    method_doc_tail(output, first.owner, documentation);
}

void crystal_lsp_variable_hover(Str* output, StrView name, StrView type, StrView label, StrView owner) {
    str_append(output, SV_LIT("```crystal\n"));
    str_append(output, name);
    if (type.len) {
        str_append(output, SV_LIT(" : "));
        str_append(output, type);
    }
    str_append(output, SV_LIT("\n```\n\n"));
    str_append(output, label);
    if (owner.len) {
        str_append(output, SV_LIT(" of "));
        str_append(output, owner);
    }
}

static bool type_definition(CrystalTypeDefinition def, StrView name, bool project) {
    return sv_eq(def.name, name) && (crystal_lsp_type_kind(def.kind) || sv_eq_cstr(def.kind, "const") ||
                                   (!project && sv_eq_cstr(def.kind, "member")));
}

CrystalTypeLookup crystal_lsp_type_lookup(Str* text, StrView name, StrView owner, size_t file_count,
                                          size_t project_count, CrystalTypeDefinitionRead read, const void* context) {
    const StrView last = crystal_lsp_last_segment(name);
    CrystalTypeDefinition best = {0};
    bool found = false;
    Str qualified = {0};
    Str nested = {0};
    if (owner.len) crystal_lsp_qualified_name(&nested, owner, name, false);
    for (size_t i = 0; i < file_count; ++i) {
        const CrystalTypeDefinition def = read(context, false, i);
        if (!type_definition(def, last, false)) continue;
        str_clear(&qualified);
        crystal_lsp_qualified_name(&qualified, def.owner, def.name, false);
        if (!found || sv_eq(str_view(&qualified), name) ||
            (owner.len && sv_eq(str_view(&qualified), str_view(&nested)))) {
            best = def;
            found = true;
        }
    }
    str_free(&qualified);
    str_free(&nested);
    if (found) {
        crystal_lsp_method_doc(text, (CrystalMethodText){best.signature, best.owner, best.documentation});
        return (CrystalTypeLookup){true, best.path, best.range};
    }
    for (size_t i = 0; i < project_count; ++i) {
        const CrystalTypeDefinition def = read(context, true, i);
        if (!type_definition(def, last, true)) continue;
        crystal_lsp_method_doc(text, (CrystalMethodText){def.signature, SV_LIT(""), def.documentation});
        return (CrystalTypeLookup){true, def.path, def.range};
    }

    if (sv_starts_with(name, SV_LIT("::"))) {
        name.ptr += 2;
        name.len -= 2;
    }
    const CrystalStdType* standard = crystal_std_find_type(name);
    if (!standard) return (CrystalTypeLookup){0};
    const StrView base = crystal_lsp_base_type(sv_from_cstr(standard->name));
    if (!sv_eq(base, crystal_lsp_base_type(name)) && !sv_eq(crystal_lsp_last_segment(base), last)) {
        return (CrystalTypeLookup){0};
    }
    str_append(text, SV_LIT("```crystal\n"));
    str_append_cstr(text, standard->kind);
    str_push(text, ' ');
    str_append_cstr(text, standard->name);
    if (*standard->superclass) {
        str_append(text, SV_LIT(" < "));
        str_append_cstr(text, standard->superclass);
    }
    str_append(text, SV_LIT("\n```"));
    method_doc_tail(text, (StrView){0}, sv_from_cstr(standard->doc));
    return (CrystalTypeLookup){true, SV_LIT("<stdlib>"), {0}};
}

bool crystal_lsp_hover_text(Str* output, CrystalTargetKind target, const CrystalNamedReference* name,
                           const CrystalHoverOps* ops, void* context) {
    if (target == CRYSTAL_TARGET_LOCAL) {
        const CrystalHoverLocal local = ops->local(context);
        const StrView label = local.block_parameter ? SV_LIT("block parameter") :
                              local.parameter ? SV_LIT("parameter") : SV_LIT("local variable");
        crystal_lsp_variable_hover(output, local.name, local.type, label, (StrView){0});
        return true;
    }
    if (target != CRYSTAL_TARGET_NAME || !name) return false;
    switch (name->kind) {
    case CRYSTAL_NAME_CALL: case CRYSTAL_NAME_DEFINITION: {
        const size_t count = ops->methods(context);
        if (!count) return false;
        crystal_lsp_method_hover(output, count, ops->method, context);
        return true;
    }
    case CRYSTAL_NAME_PATH:
        return ops->type(context, output);
    case CRYSTAL_NAME_INSTANCE_VAR: case CRYSTAL_NAME_CLASS_VAR: {
        const StrView label = name->kind == CRYSTAL_NAME_INSTANCE_VAR
            ? SV_LIT("instance variable") : SV_LIT("class variable");
        crystal_lsp_variable_hover(output, name->name, ops->member_type(context), label, name->owner);
        return true;
    }
    }
    return false;
}

CrystalTypeLookup crystal_lsp_definition_target(CrystalTargetKind target, const CrystalNamedReference* name,
                                                const CrystalNameOccurrences* occurrences,
                                                const CrystalDefinitionOps* ops, void* context) {
    if (target == CRYSTAL_TARGET_LOCAL) return (CrystalTypeLookup){true, SV_LIT(""), ops->local(context)};
    if (target != CRYSTAL_TARGET_NAME || !name) return (CrystalTypeLookup){0};
    switch (name->kind) {
    case CRYSTAL_NAME_CALL: case CRYSTAL_NAME_DEFINITION: {
        const size_t count = ops->methods(context);
        for (size_t i = 0; i < count; ++i) {
            const CrystalTypeLookup method = ops->method(context, i);
            if (method.found && !sv_eq_cstr(method.path, "<stdlib>")) return method;
        }
        break;
    }
    case CRYSTAL_NAME_PATH: {
        const CrystalTypeLookup type = ops->type(context);
        if (type.found && !sv_eq_cstr(type.path, "<stdlib>")) return type;
        break;
    }
    case CRYSTAL_NAME_INSTANCE_VAR: case CRYSTAL_NAME_CLASS_VAR: {
        const CrystalNameOccurrence* member = crystal_lsp_member_definition(occurrences, *name);
        if (member) return (CrystalTypeLookup){true, SV_LIT(""), member->name.reference.range};
        break;
    }
    }
    return (CrystalTypeLookup){0};
}
