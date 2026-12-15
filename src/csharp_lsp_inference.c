#include "csharp_lsp_inference.h"
#include "base/map.h"
#include "csharp_lsp_type_name.h"
#include "csharp_syntax_metadata.h"

#include <ctype.h>

#define K(name) CS_SYNTAX_KIND_##name

static const CsPositionedNode* field(const CsPositionedNode* node, unsigned id) {
    if (!node) return NULL;
    CsTreeFieldRange range = cs_tree_field_range(node->green, id, node->children.count);
    return range.count ? node->children.items[range.first] : NULL;
}

static const CsPositionedNode* field_or(const CsPositionedNode* node, unsigned first, unsigned second) {
    const CsPositionedNode* child = field(node, first);
    return child ? child : field(node, second);
}

static CsLspInference operand(CsLspInferenceAction action, const CsPositionedNode* node) {
    return (CsLspInference){.action = action, .first = node};
}

static CsLspInference fixed_type(const char* name) {
    return (CsLspInference){.action = CS_LSP_INFER_FIXED, .full_name = name};
}

static const char* numeric_type(const char16_t* text, size_t length);

static CsLspInference invocation(const CsPositionedNode* expression) {
    const CsPositionedNode* target = field(expression, CS_FIELD_Expression);
    if (!target) return (CsLspInference){0};
    CsLspInference call = {0};
    switch (target->green->kind) {
        case K(SimpleMemberAccessExpression):
            call.action = CS_LSP_INFER_INVOKE_MEMBER;
            call.first = field(target, CS_FIELD_Expression);
            call.identifier = field(field(target, CS_FIELD_Name), CS_FIELD_Identifier);
            break;
        case K(IdentifierName):
        case K(GenericName):
            call.action = CS_LSP_INFER_INVOKE_NAME;
            call.identifier = field(target, CS_FIELD_Identifier);
            break;
        default:
            return call;
    }
    const CsPositionedNode* list = field(expression, CS_FIELD_ArgumentList);
    if (list) {
        CsTreeFieldRange range = cs_tree_field_range(list->green, CS_FIELD_Arguments, list->children.count);
        for (size_t i = 0; i < range.count; ++i)
            if (list->children.items[range.first + i]->green->type != CS_GREEN_TOKEN) ++call.arguments;
    }
    return call;
}

CsLspInference cs_lsp_classify_expression(const CsPositionedNode* expression) {
    if (!expression) return (CsLspInference){0};
    switch (expression->green->kind) {
    case K(ParenthesizedExpression):
    case K(CheckedExpression):
    case K(UncheckedExpression):
    case K(SuppressNullableWarningExpression):
        return operand(CS_LSP_INFER_RECURSE, field_or(expression, CS_FIELD_Expression, CS_FIELD_Operand));
    case K(StringLiteralExpression):
    case K(InterpolatedStringExpression):
    case K(Utf8StringLiteralExpression):
        return fixed_type("System.String");
    case K(CharacterLiteralExpression):
        return fixed_type("System.Char");
    case K(TrueLiteralExpression):
    case K(FalseLiteralExpression):
    case K(LogicalNotExpression):
    case K(EqualsExpression):
    case K(NotEqualsExpression):
    case K(LessThanExpression):
    case K(LessThanOrEqualExpression):
    case K(GreaterThanExpression):
    case K(GreaterThanOrEqualExpression):
    case K(LogicalAndExpression):
    case K(LogicalOrExpression):
    case K(IsExpression):
    case K(IsPatternExpression):
        return fixed_type("System.Boolean");
    case K(TypeOfExpression):
        return fixed_type("System.Type");
    case K(NumericLiteralExpression): {
        const CsPositionedNode* token = field(expression, CS_FIELD_Token);
        CsGreenText text = token ? token->green->text : (CsGreenText){0};
        return fixed_type(numeric_type(text.data, text.size));
    }
    case K(ObjectCreationExpression):
    case K(ArrayCreationExpression):
    case K(StackAllocArrayCreationExpression):
    case K(CastExpression):
    case K(DefaultExpression):
        return operand(CS_LSP_INFER_DECLARED, field(expression, CS_FIELD_Type));
    case K(AsExpression):
        return operand(CS_LSP_INFER_DECLARED, field(expression, CS_FIELD_Right));
    case K(CoalesceExpression):
    case K(SubtractExpression):
    case K(MultiplyExpression):
    case K(DivideExpression):
    case K(ModuloExpression):
    case K(SimpleAssignmentExpression):
        return operand(CS_LSP_INFER_RECURSE, field(expression, CS_FIELD_Left));
    case K(ThisExpression):
        return (CsLspInference){.action = CS_LSP_INFER_THIS};
    case K(BaseExpression):
        return (CsLspInference){.action = CS_LSP_INFER_BASE};
    case K(ImplicitObjectCreationExpression): {
        const CsPositionedNode* init = expression->parent;
        const CsPositionedNode* declaration = init ? init->parent : NULL;
        if (init && init->green->kind == K(EqualsValueClause) &&
            declaration && declaration->green->kind == K(VariableDeclarator))
            return operand(CS_LSP_INFER_DECLARED, field(declaration->parent, CS_FIELD_Type));
        return (CsLspInference){0};
    }
    case K(AwaitExpression):
        return operand(CS_LSP_INFER_AWAIT, field(expression, CS_FIELD_Expression));
    case K(ConditionalExpression):
        return (CsLspInference){.action = CS_LSP_INFER_CONDITIONAL, .first = field(expression, CS_FIELD_WhenTrue),
                                 .second = field(expression, CS_FIELD_WhenFalse)};
    case K(AddExpression):
        return (CsLspInference){.action = CS_LSP_INFER_ADD, .first = field(expression, CS_FIELD_Left),
                                 .second = field(expression, CS_FIELD_Right)};
    case K(IdentifierName):
    case K(GenericName):
        return (CsLspInference){.action = CS_LSP_INFER_NAME, .identifier = field(expression, CS_FIELD_Identifier)};
    case K(PredefinedType):
        return (CsLspInference){.action = CS_LSP_INFER_STATIC_TYPE};
    case K(SimpleMemberAccessExpression):
    case K(QualifiedName):
        return (CsLspInference){.action = CS_LSP_INFER_MEMBER,
                                 .first = field_or(expression, CS_FIELD_Expression, CS_FIELD_Left),
                                 .identifier = field(field_or(expression, CS_FIELD_Name, CS_FIELD_Right), CS_FIELD_Identifier)};
    case K(InvocationExpression):
        return invocation(expression);
    case K(ElementAccessExpression):
        return operand(CS_LSP_INFER_INDEXER, field(expression, CS_FIELD_Expression));
    default:
        return (CsLspInference){0};
    }
}

bool cs_lsp_supports_nullable_value(StrView full_name) {
    static const char* const types[] = {
        "System.Boolean", "System.Byte", "System.SByte", "System.Char", "System.Decimal", "System.Double",
        "System.Single", "System.Int32", "System.UInt32", "System.Int64", "System.UInt64", "System.Int16",
        "System.UInt16", "System.IntPtr", "System.UIntPtr",
    };
    for (size_t i = 0; i < sizeof(types) / sizeof(types[0]); ++i)
        if (sv_eq_cstr(full_name, types[i])) return true;
    return false;
}

void cs_lsp_tuple_metadata_name(size_t arity, Str* output) {
    str_appendf(output, "System.ValueTuple`%zu", arity);
}

bool cs_lsp_member_accessible(StrView kind, bool is_static, bool static_receiver, bool protected_member,
                             const CsPositionedNode* context) {
    if (sv_eq_cstr(kind, "constructor")) return false;
    if (protected_member) {
        const CsPositionedNode* receiver = field(context, CS_FIELD_Expression);
        if (!receiver || (receiver->green->kind != K(ThisExpression) && receiver->green->kind != K(BaseExpression)))
            return false;
    }
    if (sv_eq_cstr(kind, "enum member")) return true;
    return static_receiver == (is_static || sv_eq_cstr(kind, "const"));
}

CsLspLocalInference cs_lsp_classify_local(const CsLspBindingDecl* declaration, CsGreenText source) {
    const CsPositionedNode* type = declaration->type;
    if (type) {
        int start = type->position + cs_green_trivia_width(type->green, false);
        int end = type->position + type->green->full_width - cs_green_trivia_width(type->green, true);
        bool is_var = start >= 0 && end - start == 3 && (size_t)end <= source.size &&
                      source.data[start] == u'v' && source.data[start + 1] == u'a' && source.data[start + 2] == u'r';
        if (!is_var) return CS_LSP_LOCAL_INFER_DECLARED;
    }
    if (declaration->initializer) {
        if (declaration->kind == CS_LSP_LOCAL_FOR_EACH_VARIABLE) return CS_LSP_LOCAL_INFER_COLLECTION;
        if (declaration->kind == CS_LSP_LOCAL_LOCAL || declaration->kind == CS_LSP_LOCAL_USING_VARIABLE)
            return CS_LSP_LOCAL_INFER_INITIALIZER;
    }
    if (declaration->kind == CS_LSP_LOCAL_CATCH_VARIABLE) return CS_LSP_LOCAL_INFER_EXCEPTION;
    return CS_LSP_LOCAL_INFER_UNKNOWN;
}

bool cs_lsp_find_enclosing(size_t count, void* context, bool (*visit)(void*, size_t)) {
    for (size_t i = count; i > 0; --i) {
        if (visit(context, i - 1)) return true;
    }
    return false;
}

static char16_t ascii_lower(char16_t unit) {
    return unit >= u'A' && unit <= u'Z' ? (char16_t)(unit + (u'a' - u'A')) : unit;
}

static const char* numeric_type(const char16_t* text, size_t length) {
    if (!length) return "System.Int32";
    char16_t last = ascii_lower(text[length - 1]);
    char16_t prior = length >= 2 ? ascii_lower(text[length - 2]) : 0;
    bool nondecimal = length >= 2 && text[0] == u'0' &&
                      (ascii_lower(text[1]) == u'x' || ascii_lower(text[1]) == u'b');
    if (!nondecimal) {
        if (last == u'f') return "System.Single";
        if (last == u'm') return "System.Decimal";
        if (last == u'd') return "System.Double";
        for (size_t i = 0; i < length; ++i) {
            if (text[i] == u'.' || ascii_lower(text[i]) == u'e') return "System.Double";
        }
    }
    if (last == u'm') return "System.Decimal";
    if ((last == u'l' && prior == u'u') || (last == u'u' && prior == u'l')) return "System.UInt64";
    if (last == u'l') return "System.Int64";
    if (last == u'u') return "System.UInt32";
    return "System.Int32";
}

static size_t parameter_count(StrView parameters) {
    size_t commas = 0;
    int depth = 0;
    bool any = false;
    for (size_t i = 0; i < parameters.len; ++i) {
        unsigned char ch = (unsigned char)parameters.ptr[i];
        if (ch == '<' || ch == '(' || ch == '[') ++depth;
        else if (ch == '>' || ch == ')' || ch == ']') --depth;
        else if (ch == ',' && depth == 1) ++commas;
        else if (depth == 1 && !isspace(ch)) any = true;
    }
    return any ? commas + 1 : 0;
}

size_t cs_lsp_choose_method(const void* context, size_t count, size_t arguments,
                            CsLspMethodCandidate (*candidate)(const void*, size_t)) {
    size_t first = SV_NPOS;
    for (size_t i = 0; i < count; ++i) {
        CsLspMethodCandidate method = candidate(context, i);
        if (!sv_eq_cstr(method.kind, "method")) continue;
        if (first == SV_NPOS) first = i;
        size_t parameters = parameter_count(method.parameters);
        if (method.extension && parameters) --parameters;
        if (parameters == arguments) return i;
    }
    return first;
}

void cs_lsp_bind_type_arguments(const char* bcl_name, size_t source_parameter_count, size_t argument_count,
                                void* context, StrView (*source_parameter)(const void*, size_t),
                                void (*bind)(void*, StrView name, size_t argument)) {
    CsLspTypeName declaration = {0};
    if (bcl_name) cs_lsp_parse_type_name(sv_from_cstr(bcl_name), &declaration);
    const size_t count = bcl_name ? declaration.args.len : source_parameter_count;
    for (size_t i = 0; i < count && i < argument_count; ++i) {
        StrView name = bcl_name ? str_view(&declaration.args.items[i].name) : source_parameter(context, i);
        bind(context, name, i);
    }
    cs_lsp_free_type_name(&declaration);
}

const char* cs_lsp_foreach_type_parameter(StrView full_name) {
    return sv_eq_cstr(full_name, "System.Collections.Generic.IEnumerable`1") ? "T" : NULL;
}

bool cs_lsp_walk_type_bases(const CsLspTypeWalkOps* ops, void* context, bool include_inherited) {
    StrMap seen;
    strmap_init(&seen, sizeof(bool));
    Str name = STR_INIT;
    bool found = false;
    size_t queued = 1;
    for (size_t i = 0; i < queued && i < 64; ++i) {
        if (ops->name) {
            str_truncate(&name, 0);
            ops->name(context, i, &name);
            bool added;
            strmap_put(&seen, str_view(&name), &added);
            if (!added) continue;
        }
        found = ops->visit(context, i);
        if (found || !include_inherited) break;
        queued = ops->expand(context, i);
    }
    str_free(&name);
    strmap_free(&seen);
    return found;
}

bool cs_lsp_inherited_member_visible(bool constructor, bool method, bool hidden) {
    return !constructor && (method || !hidden);
}

bool cs_lsp_receiver_type_matches(StrView full_name, StrView expected) {
    return sv_eq(full_name, expected) ||
           (sv_find_char(expected, '.', 0) == SV_NPOS && sv_eq(cs_lsp_simple_type_name(full_name), expected));
}

CsLspExtensionMatch cs_lsp_extension_match_kind(const CsLspTypeName* receiver, StrView signature,
                                               StrView method, bool is_array) {
    if (!receiver->args.len) {
        StrList parameters = STRLIST_INIT;
        cs_lsp_method_type_params(signature, method, &parameters);
        bool generic = false;
        for (size_t i = 0; !generic && i < parameters.len; ++i)
            generic = sv_eq(str_view(&parameters.items[i]), str_view(&receiver->name));
        strlist_free(&parameters);
        if (generic) {
            if (!receiver->ranks.len) return CS_LSP_EXTENSION_BIND_RECEIVER;
            return is_array ? CS_LSP_EXTENSION_BIND_ELEMENT : CS_LSP_EXTENSION_NO_MATCH;
        }
    }
    if (receiver->ranks.len) return is_array ? CS_LSP_EXTENSION_ARRAY : CS_LSP_EXTENSION_NO_MATCH;
    return CS_LSP_EXTENSION_SEARCH_BASES;
}

bool cs_lsp_extension_match_base(const CsLspTypeName* receiver, StrView full_name, const char* bcl_declaration,
                                 size_t type_parameter_count, void* context,
                                 StrView (*parameter)(const void*, size_t),
                                 void (*bind)(void*, StrView parameter, StrView argument)) {
    StrView expected = cs_lsp_keyword_type_full_name(str_view(&receiver->name));
    if (!cs_lsp_receiver_type_matches(full_name, expected)) return false;
    CsLspTypeName declared = {0};
    if (bcl_declaration) {
        cs_lsp_parse_type_name(sv_from_cstr(bcl_declaration), &declared);
        type_parameter_count = declared.args.len;
    }
    for (size_t i = 0; i < receiver->args.len && i < type_parameter_count; ++i) {
        StrView source = bcl_declaration ? str_view(&declared.args.items[i].name) : parameter(context, i);
        bind(context, source, str_view(&receiver->args.items[i].name));
    }
    cs_lsp_free_type_name(&declared);
    return true;
}

void cs_lsp_bcl_bases(StrView kind, StrView base, StrView interfaces, bool array,
                      void (*emit)(void*, StrView), void* context) {
    if (sv_eq_cstr(kind, "enum")) emit(context, SV_LIT("System.Enum"));
    else if (base.len) emit(context, base);
    if (sv_eq_cstr(kind, "interface")) emit(context, SV_LIT("System.Object"));
    size_t start = 0;
    for (size_t i = 0; i <= interfaces.len; ++i) {
        if (i != interfaces.len && interfaces.ptr[i] != ';') continue;
        if (i > start) emit(context, sv_sub(interfaces, start, i - start));
        start = i + 1;
    }
    if (array) {
        // T[] implements IList<T> and IReadOnlyList<T>.
        emit(context, SV_LIT("System.Collections.Generic.IList<T>"));
        emit(context, SV_LIT("System.Collections.Generic.IReadOnlyList<T>"));
    }
}

const char* cs_lsp_source_fallback_base(StrView kind, bool has_class_base) {
    if (has_class_base || sv_eq_cstr(kind, "interface")) return NULL;
    if (sv_eq_cstr(kind, "enum")) return "System.Enum";
    if (sv_eq_cstr(kind, "struct") || sv_eq_cstr(kind, "record struct")) return "System.ValueType";
    if (sv_eq_cstr(kind, "delegate")) return "System.Delegate";
    return "System.Object";
}

static bool is_full_name(const CsLspExpressionOps* ops, const void* context, size_t slot, const char* name) {
    Str full = STR_INIT;
    ops->full_name(context, slot, &full);
    bool matches = sv_eq_cstr(str_view(&full), name);
    str_free(&full);
    return matches;
}

static bool resolve_member_type(const CsLspExpressionOps* ops, void* context, CsLspInferenceMembers mode,
                                StrView name) {
    size_t count = ops->members(context, mode, name);
    for (size_t i = 0; i < count; ++i) {
        StrView kind = ops->member(context, i).kind;
        if (sv_eq_cstr(kind, "method") ||
            (mode == CS_LSP_INFER_ENCLOSING_MEMBERS && sv_eq_cstr(kind, "constructor"))) continue;
        ops->member_type(context, i);
        if (ops->value(context, 0).known) return true;
    }
    return false;
}

static size_t resolve_type_or_namespace(const CsLspExpressionOps* ops, void* context, StrView text,
                                        bool use_expression, StrView namespace_name) {
    ops->resolve(context, text, use_expression);
    if (ops->value(context, 0).known) {
        ops->set_static(context);
        return 0;
    }
    if (ops->namespace_exists(context, namespace_name)) {
        ops->set_namespace(context, namespace_name);
        return 0;
    }
    return SV_NPOS;
}

static size_t infer_named(const CsLspInference* inference, int depth, const CsLspBindings* bindings,
                          const CsLspExpressionOps* ops, void* context) {
    int symbol = cs_lsp_binding_find(bindings, inference->identifier);
    if (inference->action == CS_LSP_INFER_NAME && symbol >= 0) {
        ops->local(context, symbol, depth + 1);
        return 0;
    }
    if (inference->action == CS_LSP_INFER_INVOKE_NAME && symbol >= 0) {
        CsLspBindingDecl local = cs_lsp_binding_at(bindings, (size_t)symbol).declaration;
        if (local.kind != CS_LSP_LOCAL_LOCAL_FUNCTION || !local.type) return SV_NPOS;
        ops->declared(context, local.type);
        return 0;
    }

    Str name = STR_INIT;
    cs_lsp_doc_token_value(inference->identifier ? inference->identifier->green : NULL, &name);
    StrView text = str_view(&name);
    size_t result = SV_NPOS;
    switch (inference->action) {
        case CS_LSP_INFER_NAME:
            if (name.len) {
                if (resolve_member_type(ops, context, CS_LSP_INFER_ENCLOSING_MEMBERS, text)) result = 0;
                else result = resolve_type_or_namespace(ops, context, SV_LIT(""), true, text);
            }
            break;
        case CS_LSP_INFER_MEMBER: {
            ops->infer(context, inference->first, depth + 1, 1);
            CsLspInferenceValue receiver = ops->value(context, 1);
            if (receiver.namespace_name.len) {
                Str full = str_from(receiver.namespace_name);
                str_append_cstr(&full, ".");
                str_append(&full, text);
                result = resolve_type_or_namespace(ops, context, str_view(&full), false, str_view(&full));
                str_free(&full);
            } else if (receiver.known) {
                if (resolve_member_type(ops, context, CS_LSP_INFER_ACCESSIBLE_MEMBERS, text)) result = 0;
                else if (receiver.static_reference) {
                    ops->resolve(context, SV_LIT(""), true);
                    if (ops->value(context, 0).known) {
                        ops->set_static(context);
                        result = 0;
                    }
                }
            }
            break;
        }
        case CS_LSP_INFER_INVOKE_MEMBER:
        case CS_LSP_INFER_INVOKE_NAME: {
            CsLspInferenceMembers mode = CS_LSP_INFER_ENCLOSING_MEMBERS;
            if (inference->action == CS_LSP_INFER_INVOKE_MEMBER) {
                ops->infer(context, inference->first, depth + 1, 1);
                mode = CS_LSP_INFER_ACCESSIBLE_MEMBERS;
            }
            size_t count = ops->members(context, mode, text);
            size_t best = cs_lsp_choose_method(context, count, inference->arguments, ops->member);
            if (best != SV_NPOS) {
                ops->member_type(context, best);
                result = 0;
            }
            break;
        }
        default:
            break;
    }
    str_free(&name);
    return result;
}

size_t cs_lsp_infer_expression(const CsPositionedNode* node, int depth, const CsLspBindings* bindings,
                              const CsLspExpressionOps* ops, void* context) {
    if (!node || depth > 16) return SV_NPOS;
    CsLspInference inference = cs_lsp_classify_expression(node);
    switch (inference.action) {
        case CS_LSP_INFER_FIXED:
            ops->resolve(context, sv_from_cstr(inference.full_name), false);
            return 0;
        case CS_LSP_INFER_RECURSE:
            ops->infer(context, inference.first, depth + 1, 0);
            return 0;
        case CS_LSP_INFER_DECLARED:
            ops->declared(context, inference.first);
            return 0;
        case CS_LSP_INFER_THIS:
        case CS_LSP_INFER_BASE:
            ops->enclosing_type(context, inference.action == CS_LSP_INFER_BASE);
            return 0;
        case CS_LSP_INFER_AWAIT:
            ops->infer(context, inference.first, depth + 1, 1);
            if ((is_full_name(ops, context, 1, "System.Threading.Tasks.Task`1") ||
                 is_full_name(ops, context, 1, "System.Threading.Tasks.ValueTask`1")) &&
                ops->substitution(context, 1, "TResult")) return 0;
            return SV_NPOS;
        case CS_LSP_INFER_CONDITIONAL:
            ops->infer(context, inference.first, depth + 1, 0);
            if (!ops->value(context, 0).known) ops->infer(context, inference.second, depth + 1, 0);
            return 0;
        case CS_LSP_INFER_ADD:
            ops->infer(context, inference.first, depth + 1, 0);
            if (is_full_name(ops, context, 0, "System.String")) return 0;
            ops->infer(context, inference.second, depth + 1, 1);
            return is_full_name(ops, context, 1, "System.String") ? 1 : 0;
        case CS_LSP_INFER_NAME:
        case CS_LSP_INFER_MEMBER:
        case CS_LSP_INFER_INVOKE_NAME:
        case CS_LSP_INFER_INVOKE_MEMBER:
            return infer_named(&inference, depth, bindings, ops, context);
        case CS_LSP_INFER_STATIC_TYPE:
            ops->resolve(context, SV_LIT(""), true);
            ops->set_static(context);
            return 0;
        case CS_LSP_INFER_INDEXER: {
            ops->infer(context, inference.first, depth + 1, 1);
            if (ops->value(context, 1).array) {
                ops->array_element(context);
                return 0;
            }
            size_t count = ops->members(context, CS_LSP_INFER_ALL_MEMBERS, SV_LIT(""));
            for (size_t i = 0; i < count; ++i) {
                if (!sv_eq_cstr(ops->member(context, i).kind, "indexer")) continue;
                ops->member_type(context, i);
                return 0;
            }
            return SV_NPOS;
        }
        default:
            return SV_NPOS;
    }
}
