#include "csharp_lsp_symbols.h"

#include "base/array.h"
#include "csharp_syntax_metadata.h"
#include "csharp_syntax_text.h"
#include "csharp_lsp_doc_text.h"
#include "csharp_lsp_type_name.h"

#include <ctype.h>

#define K(name) CS_SYNTAX_KIND_##name

// LSP SymbolKind wire values.
enum {
    SYMBOL_NAMESPACE = 3, SYMBOL_CLASS = 5, SYMBOL_METHOD = 6, SYMBOL_PROPERTY = 7, SYMBOL_FIELD = 8,
    SYMBOL_CONSTRUCTOR = 9, SYMBOL_ENUM = 10, SYMBOL_INTERFACE = 11, SYMBOL_FUNCTION = 12,
    SYMBOL_CONSTANT = 14, SYMBOL_ENUM_MEMBER = 22, SYMBOL_STRUCT = 23, SYMBOL_EVENT = 24, SYMBOL_OPERATOR = 25
};

typedef struct {
    const CsLspSymbolOps* ops;
    CsGreenText source;
    CsLspSymbolRows* output;
} Symbols;

static CsTreeFieldRange range(const Symbols* state, const void* node, unsigned id) {
    if (!node) return (CsTreeFieldRange){0};
    CsTreeNodeView view = state->ops->nodes.view(node);
    return cs_tree_field_range(view.green, id, view.child_count);
}

static const void* field(const Symbols* state, const void* node, unsigned id) {
    CsTreeFieldRange fields = range(state, node, id);
    return fields.count ? state->ops->nodes.child(node, fields.first) : NULL;
}

bool cs_lsp_type_declaration(CsSyntaxKind kind) {
    switch (kind) {
        case K(ClassDeclaration):
        case K(StructDeclaration):
        case K(InterfaceDeclaration):
        case K(RecordDeclaration):
        case K(RecordStructDeclaration):
        case K(EnumDeclaration):
        case K(DelegateDeclaration):
        case K(ExtensionBlockDeclaration):
            return true;
        default:
            return false;
    }
}

const void* cs_lsp_declaration_name(const CsLspSymbolOps* ops, const void* declaration) {
    if (!declaration) return NULL;
    Symbols state = {.ops = ops};
    CsSyntaxKind kind = ops->nodes.view(declaration).green->kind;
    switch (kind) {
        case K(FieldDeclaration):
        case K(EventFieldDeclaration): {
            const void* group = field(&state, declaration, ops->declaration);
            return field(&state, field(&state, group, ops->variables), ops->identifier);
        }
        case K(ConstructorDeclaration):
        case K(DestructorDeclaration):
        case K(MethodDeclaration):
        case K(PropertyDeclaration):
        case K(EventDeclaration):
        case K(EnumMemberDeclaration):
        case K(LocalFunctionStatement):
        case K(VariableDeclarator):
        case K(Parameter):
        case K(TypeParameter):
            return field(&state, declaration, ops->identifier);
        case K(IndexerDeclaration):
            return field(&state, declaration, ops->this_keyword);
        case K(OperatorDeclaration):
            return field(&state, declaration, ops->operator_token);
        case K(ConversionOperatorDeclaration):
            return cs_tree_edge_token(&ops->nodes, field(&state, declaration, ops->type), false);
        case K(NamespaceDeclaration):
        case K(FileScopedNamespaceDeclaration):
            return cs_tree_edge_token(&ops->nodes, field(&state, declaration, ops->name), true);
        default:
            return cs_lsp_type_declaration(kind) ? field(&state, declaration, ops->identifier) : NULL;
    }
}

static CsTextSpan view_span(CsTreeNodeView view) {
    return (CsTextSpan){view.position + cs_green_trivia_width(view.green, false),
                        view.position + view.green->full_width - cs_green_trivia_width(view.green, true)};
}

static CsTextSpan node_span(const Symbols* state, const void* node) {
    return view_span(state->ops->nodes.view(node));
}

static const void* read_field(const CsTreeReadOps* ops, const void* node, CsTreeNodeView view, unsigned id) {
    CsTreeFieldRange bounds = cs_tree_field_range(view.green, id, view.child_count);
    return bounds.count ? ops->child(node, bounds.first) : NULL;
}

bool cs_lsp_nonlocal_name(const CsTreeReadOps* ops, CsLspNameFields fields, const void* name) {
    const void* parent = ops->view(name).parent;
    if (!parent) return false;
    CsTreeNodeView view = ops->view(parent);
    switch (view.green->kind) {
        case K(TypeArgumentList):
        case K(SimpleBaseType):
        case K(PrimaryConstructorBaseType):
        case K(TypeConstraint):
        case K(ArrayType):
        case K(NullableType):
        case K(PointerType):
        case K(RefType):
        case K(ScopedType):
        case K(TupleElement):
        case K(QualifiedName):
        case K(AliasQualifiedName):
        case K(ExplicitInterfaceSpecifier):
        case K(TypeOfExpression):
        case K(SizeOfExpression):
        case K(DefaultExpression):
        case K(UsingDirective):
        case K(NameMemberCref):
        case K(QualifiedCref):
        case K(Attribute):
        case K(MemberBindingExpression):
        case K(NameColon):
        case K(NameEquals):
            return true;
        case K(SimpleMemberAccessExpression):
        case K(PointerMemberAccessExpression):
            if (read_field(ops, parent, view, fields.name) == name) return true;
            break;
        case K(SimpleAssignmentExpression):
            if (view.parent && read_field(ops, parent, view, fields.left) == name) {
                CsSyntaxKind init = ops->view(view.parent).green->kind;
                if (init == K(ObjectInitializerExpression) || init == K(WithInitializerExpression)) return true;
            }
            break;
    }
    if (read_field(ops, parent, view, fields.type) == name ||
        read_field(ops, parent, view, fields.return_type) == name ||
        read_field(ops, parent, view, fields.element_type) == name) return true;
    return (view.green->kind == K(IsExpression) || view.green->kind == K(AsExpression)) &&
           read_field(ops, parent, view, fields.right) == name;
}

bool cs_lsp_pure_write(const CsTreeReadOps* ops, unsigned left_field, const void* name) {
    const void* child = name;
    const void* parent = ops->view(child).parent;
    while (parent) {
        CsTreeNodeView view = ops->view(parent);
        if (view.green->kind != K(ParenthesizedExpression)) break;
        child = parent;
        parent = view.parent;
    }
    if (!parent) return false;
    CsTreeNodeView view = ops->view(parent);
    // An out argument counts as a use. A tuple argument can be part of a write target.
    if (view.green->kind == K(Argument)) {
        const void* tuple = view.parent;
        while (tuple) {
            CsTreeNodeView tuple_view = ops->view(tuple);
            if (tuple_view.green->kind != K(TupleExpression) || !tuple_view.parent) return false;
            child = tuple;
            parent = tuple_view.parent;
            view = ops->view(parent);
            if (view.green->kind != K(Argument)) break;
            tuple = view.parent;
        }
    }
    return view.green->kind == K(SimpleAssignmentExpression) &&
           read_field(ops, parent, view, left_field) == child;
}

static void declaration_header(const CsLspSymbolOps* ops, const void* declaration, CsTextSpan* out) {
    *out = (CsTextSpan){0};
    if (!declaration) return;
    CsTreeNodeView view = ops->nodes.view(declaration);
    CsTextSpan header = view_span(view);
    bool found_start = false;
    int attribute_end = header.start;
    for (size_t i = 0; i < view.child_count; ++i) {
        CsTreeNodeView child = ops->nodes.view(ops->nodes.child(declaration, i));
        CsTextSpan span = view_span(child);
        if (child.green->kind == K(AttributeList)) {
            if (span.end > attribute_end) attribute_end = span.end;
        } else if (!found_start) {
            header.start = span.start;
            found_start = true;
        }
        switch (child.green->kind) {
            case K(Block):
            case K(ArrowExpressionClause):
            case K(AccessorList):
            case K(EqualsValueClause):
            case K(OpenBraceToken):
            case K(SemicolonToken):
                if (span.start < header.end) header.end = span.start;
                break;
        }
    }
    if (!found_start) header.start = attribute_end;
    if (view.green->kind == K(FieldDeclaration) || view.green->kind == K(EventFieldDeclaration)) {
        const void* token = cs_lsp_declaration_name(ops, declaration);
        if (token) header.end = view_span(ops->nodes.view(token)).end;
    }
    if (header.end < header.start) header.end = header.start;
    *out = header;
}

static bool word_token(CsSyntaxKind kind) {
    return kind == K(IdentifierToken) || cs_fact_is_keyword_kind(kind) || cs_fact_is_literal(kind);
}

const void* cs_lsp_token_at(const CsTreeReadOps* ops, const void* tokens, size_t count, int position) {
    const void* token = cs_tree_find_token(ops, tokens, count, position, false);
    bool contains = false;
    if (token) {
        CsTreeNodeView view = ops->view(token);
        CsTextSpan span = view_span(view);
        contains = position >= span.start && position < span.end;
        if (contains && word_token(view.green->kind)) return token;
    }
    const void* left = cs_tree_find_token(ops, tokens, count, position, true);
    if (!left) return token;
    CsTreeNodeView view = ops->view(left);
    CsTextSpan span = view_span(view);
    if (span.end == position && word_token(view.green->kind)) return left;
    if (contains) return token;
    return position >= span.start && position <= span.end ? left : token;
}

static void append_utf8(void* output, const char* bytes, size_t length) {
    str_append_n(output, bytes, length);
}

static void append_text(const Symbols* state, const void* node, Str* output) {
    if (!node) return;
    CsTextSpan span = node_span(state, node);
    if (span.start < 0 || span.end <= span.start || (size_t)span.start >= state->source.size) return;
    size_t end = (size_t)span.end < state->source.size ? (size_t)span.end : state->source.size;
    cs_syntax_utf16_to_utf8(state->source.data + span.start, end - (size_t)span.start, append_utf8, output);
}

static void append_name(const Symbols* state, const void* token, Str* output) {
    if (!token) return;
    cs_lsp_doc_token_value(state->ops->nodes.view(token).green, output);
}

bool cs_lsp_has_modifier(const CsLspSymbolOps* ops, const void* declaration, CsSyntaxKind kind) {
    Symbols state = {.ops = ops};
    CsTreeFieldRange modifiers = range(&state, declaration, ops->modifiers);
    for (size_t i = 0; i < modifiers.count; ++i) {
        const void* token = ops->nodes.child(declaration, modifiers.first + i);
        if (ops->nodes.view(token).green->kind == kind) return true;
    }
    return false;
}

static int add_symbol(const Symbols* state, const void* node, const void* selection, CsLspSymbolRow row) {
    row.range = node_span(state, node);
    row.selection = selection ? node_span(state, selection) : row.range;
    int index = (int)state->output->len;
    array_push(state->output, row);
    return index;
}

static void add_fields(const Symbols* state, const void* node, int parent, int kind) {
    const CsLspSymbolOps* ops = state->ops;
    const void* declaration = field(state, node, ops->declaration);
    const void* type = field(state, declaration, ops->type);
    CsTreeFieldRange variables = range(state, declaration, ops->variables);
    if (cs_lsp_has_modifier(ops, node, K(ConstKeyword))) kind = SYMBOL_CONSTANT;
    for (size_t i = 0; i < variables.count; ++i) {
        const void* variable = ops->nodes.child(declaration, variables.first + i);
        if (ops->nodes.view(variable).green->kind != K(VariableDeclarator)) continue;
        const void* id = field(state, variable, ops->identifier);
        CsLspSymbolRow row = {.kind = kind, .parent = parent};
        append_name(state, id, &row.name);
        append_text(state, type, &row.detail);
        add_symbol(state, node, id, row);
    }
}

static int type_symbol(CsSyntaxKind kind) {
    switch (kind) {
    case K(ClassDeclaration):
    case K(RecordDeclaration):
    case K(ExtensionBlockDeclaration):
        return SYMBOL_CLASS;
    case K(StructDeclaration):
    case K(RecordStructDeclaration):
        return SYMBOL_STRUCT;
    case K(InterfaceDeclaration):
        return SYMBOL_INTERFACE;
    case K(EnumDeclaration):
        return SYMBOL_ENUM;
    case K(DelegateDeclaration):
        return SYMBOL_FUNCTION;
    default:
        return 0;
    }
}

static void walk(const Symbols* state, const void* node, int parent) {
    const CsLspSymbolOps* ops = state->ops;
    CsTreeNodeView view = ops->nodes.view(node);
    if (view.green->type == CS_GREEN_TOKEN) return;
    CsSyntaxKind kind = view.green->kind;
    CsLspSymbolRow row = {.parent = parent};
    bool visit_children = true;
    const void* selection = NULL;
    switch (kind) {
    case K(NamespaceDeclaration):
    case K(FileScopedNamespaceDeclaration):
        row.kind = SYMBOL_NAMESPACE;
        selection = field(state, node, ops->name);
        append_text(state, selection, &row.name);
        break;
    case K(FieldDeclaration):
    case K(EventFieldDeclaration):
        add_fields(state, node, parent, kind == K(FieldDeclaration) ? SYMBOL_FIELD : SYMBOL_EVENT);
        return;
    case K(MethodDeclaration):
    case K(LocalFunctionStatement):
        row.kind = kind == K(MethodDeclaration) ? SYMBOL_METHOD : SYMBOL_FUNCTION;
        selection = field(state, node, ops->identifier);
        append_name(state, selection, &row.name);
        append_text(state, field(state, node, ops->type_parameters), &row.name);
        append_text(state, field(state, node, ops->parameters), &row.name);
        append_text(state, field(state, node, ops->return_type), &row.detail);
        break;
    case K(ConstructorDeclaration):
    case K(DestructorDeclaration):
        row.kind = SYMBOL_CONSTRUCTOR;
        selection = field(state, node, ops->identifier);
        if (kind == K(DestructorDeclaration)) str_append_cstr(&row.name, "~");
        append_name(state, selection, &row.name);
        append_text(state, field(state, node, ops->parameters), &row.name);
        break;
    case K(PropertyDeclaration):
    case K(EventDeclaration):
    case K(EnumMemberDeclaration):
        row.kind = kind == K(PropertyDeclaration) ? SYMBOL_PROPERTY :
                   kind == K(EventDeclaration) ? SYMBOL_EVENT : SYMBOL_ENUM_MEMBER;
        selection = field(state, node, ops->identifier);
        append_name(state, selection, &row.name);
        append_text(state, field(state, node, ops->type), &row.detail);
        visit_children = false;
        break;
    case K(IndexerDeclaration):
        row.kind = SYMBOL_PROPERTY;
        selection = field(state, node, ops->this_keyword);
        str_append_cstr(&row.name, "this");
        append_text(state, field(state, node, ops->parameters), &row.name);
        append_text(state, field(state, node, ops->type), &row.detail);
        visit_children = false;
        break;
    case K(OperatorDeclaration):
        row.kind = SYMBOL_OPERATOR;
        selection = field(state, node, ops->operator_token);
        str_append_cstr(&row.name, "operator ");
        append_text(state, selection, &row.name);
        append_text(state, field(state, node, ops->parameters), &row.name);
        append_text(state, field(state, node, ops->return_type), &row.detail);
        break;
    case K(ConversionOperatorDeclaration):
        row.kind = SYMBOL_OPERATOR;
        selection = field(state, node, ops->type);
        append_text(state, field(state, node, ops->conversion_keyword), &row.name);
        str_append_cstr(&row.name, " operator ");
        append_text(state, selection, &row.name);
        break;
    default:
        row.kind = type_symbol(kind);
        if (kind == K(ExtensionBlockDeclaration)) {
            selection = cs_tree_edge_token(&ops->nodes, node, false);
            str_append_cstr(&row.name, "extension");
            append_text(state, field(state, node, ops->parameters), &row.name);
        } else if (row.kind) {
            selection = field(state, node, ops->identifier);
            append_name(state, selection, &row.name);
            append_text(state, field(state, node, ops->type_parameters), &row.name);
            if (kind == K(RecordStructDeclaration)) str_append_cstr(&row.detail, "record struct");
            else append_text(state, field(state, node, ops->keyword), &row.detail);
        }
        break;
    }
    int self = row.kind ? add_symbol(state, node, selection, row) : parent;
    if (!visit_children) return;
    for (size_t i = 0; i < view.child_count; ++i) walk(state, ops->nodes.child(node, i), self);
}

void cs_lsp_collect_symbols(const CsLspSymbolOps* ops, CsGreenText source, const void* root, CsLspSymbolRows* output) {
    Symbols state = {ops, source, output};
    walk(&state, root, -1);
}

void cs_lsp_free_symbols(CsLspSymbolRows* symbols) {
    for (size_t i = 0; i < symbols->len; ++i) {
        str_free(&symbols->items[i].name);
        str_free(&symbols->items[i].detail);
    }
    array_free(symbols);
}

static void append_qualified_name(const Symbols* state, const void* node, bool strip_global, Str* out) {
    Str name = STR_INIT;
    append_text(state, node, &name);
    size_t length = 0;
    for (size_t i = 0; i < name.len; ++i) {
        if (!isspace((unsigned char)name.ptr[i])) name.ptr[length++] = name.ptr[i];
    }
    StrView text = sv_make(str_cstr(&name), length);
    if (strip_global && sv_starts_with(text, SV_LIT("global::"))) text = sv_tail(text, 8);
    str_append(out, text);
    str_free(&name);
}

static void add_usings(const Symbols* state, CsLspContextFields ids, const void* container, StrList* output) {
    CsTreeFieldRange imports = range(state, container, ids.usings);
    for (size_t i = 0; i < imports.count; ++i) {
        const void* node = state->ops->nodes.child(container, imports.first + i);
        if (state->ops->nodes.view(node).green->kind != K(UsingDirective)) continue;
        if (field(state, node, ids.alias) || field(state, node, ids.static_keyword)) continue;
        const void* target = field(state, node, ids.namespace_or_type);
        if (!target) target = field(state, node, state->ops->name);
        if (!target) continue;
        Str name = STR_INIT;
        append_qualified_name(state, target, true, &name);
        array_push(output, name);
    }
}

static void add_context_namespace(const Symbols* state, CsLspContextFields ids, const void* node,
                                  StrList* namespaces, StrList* usings) {
    Str name = STR_INIT;
    append_qualified_name(state, field(state, node, state->ops->name), true, &name);
    array_push(namespaces, name);
    add_usings(state, ids, node, usings);
}

void cs_lsp_context_at(const CsLspSymbolOps* ops, CsLspContextFields ids, CsGreenText source,
                        const void* root, const void* node, CsLspContext* context) {
    const Symbols state = {.ops = ops, .source = source};
    static const char* const implicit[] = {
        "System", "System.Collections.Generic", "System.IO", "System.Linq", "System.Net.Http",
        "System.Threading", "System.Threading.Tasks",
    };
    for (size_t i = 0; i < sizeof(implicit) / sizeof(implicit[0]); ++i)
        strlist_push_cstr(&context->usings, implicit[i]);
    add_usings(&state, ids, root, &context->usings);

    StrList namespaces = {0};
    StrList enclosing = {0};
    for (const void* n = node; n;) {
        CsTreeNodeView view = ops->nodes.view(n);
        CsSyntaxKind kind = view.green->kind;
        if (kind == K(NamespaceDeclaration) || kind == K(FileScopedNamespaceDeclaration)) {
            add_context_namespace(&state, ids, n, &namespaces, &context->usings);
        } else if (cs_lsp_type_declaration(kind)) {
            Str name = STR_INIT;
            append_name(&state, field(&state, n, ops->identifier), &name);
            array_push(&enclosing, name);
            if (!context->type_decl) context->type_decl = n;
        } else if (!context->member_decl && view.parent && view.green->type != CS_GREEN_TOKEN &&
                   cs_lsp_type_declaration(ops->nodes.view(view.parent).green->kind)) {
            context->member_decl = n;
            context->in_static = cs_lsp_has_modifier(ops, n, K(StaticKeyword));
        }
        n = view.parent;
    }

    if (node && !namespaces.len) {
        int position = ops->nodes.view(node).position;
        size_t count = ops->nodes.view(root).child_count;
        for (size_t i = 0; i < count; ++i) {
            const void* child = ops->nodes.child(root, i);
            CsTreeNodeView view = ops->nodes.view(child);
            if (view.green->kind != K(FileScopedNamespaceDeclaration) || position < view.position) continue;
            add_context_namespace(&state, ids, child, &namespaces, &context->usings);
            break;
        }
    }

    for (size_t i = namespaces.len; i > 0; --i) {
        if (context->namespace_name.len) str_append_cstr(&context->namespace_name, ".");
        str_append(&context->namespace_name, str_view(&namespaces.items[i - 1]));
        strlist_push(&context->usings, str_view(&context->namespace_name));
    }
    for (size_t i = enclosing.len; i > 0; --i)
        array_push(&context->enclosing, enclosing.items[i - 1]);
    array_free(&enclosing);
    strlist_free(&namespaces);
}

void cs_lsp_context_free(CsLspContext* context) {
    str_free(&context->namespace_name);
    strlist_free(&context->usings);
    strlist_free(&context->enclosing);
}

typedef struct {
    const void* declaration;
    const void* identifier;
    const void* type;
    const void* parameters;
    const char* kind;
    bool is_static;
    bool is_extension;
} CsLspSourceMemberSyntax;

static void emit_source_member(const Symbols* state, unsigned parameters_id, void* context,
                               void (*emit)(void*, const CsLspSourceMemberSyntax*),
                               CsLspSourceMemberSyntax member) {
    if (!member.identifier) return;
    const CsLspSymbolOps* ops = state->ops;
    member.is_static = cs_lsp_has_modifier(ops, member.declaration, K(StaticKeyword)) ||
                       cs_lsp_has_modifier(ops, member.declaration, K(ConstKeyword)) ||
                       sv_eq_cstr(sv_from_cstr(member.kind), "enum member");
    if (sv_eq_cstr(sv_from_cstr(member.kind), "method")) {
        const void* first = field(state, member.parameters, parameters_id);
        member.is_extension = first && ops->nodes.view(first).green->type != CS_GREEN_TOKEN &&
                              cs_lsp_has_modifier(ops, first, K(ThisKeyword));
    }
    emit(context, &member);
}

static void source_members(const CsLspSymbolOps* ops, unsigned members_id, unsigned parameters_id,
                            const void* type, void* context,
                            void (*emit)(void*, const CsLspSourceMemberSyntax*)) {
    const Symbols state = {.ops = ops};
    CsSyntaxKind kind = ops->nodes.view(type).green->kind;
    if (kind == K(RecordDeclaration) || kind == K(RecordStructDeclaration)) {
        const void* list = field(&state, type, ops->parameters);
        CsTreeFieldRange params = range(&state, list, parameters_id);
        for (size_t i = 0; i < params.count; ++i) {
            const void* p = ops->nodes.child(list, params.first + i);
            if (ops->nodes.view(p).green->type == CS_GREEN_TOKEN) continue;
            CsLspSourceMemberSyntax row = {
                .declaration = p, .identifier = field(&state, p, ops->identifier),
                .type = field(&state, p, ops->type), .kind = "property",
            };
            emit_source_member(&state, parameters_id, context, emit, row);
        }
    }

    CsTreeFieldRange members = range(&state, type, members_id);
    for (size_t i = 0; i < members.count; ++i) {
        const void* node = ops->nodes.child(type, members.first + i);
        CsLspSourceMemberSyntax row = {.declaration = node};
        CsSyntaxKind member_kind = ops->nodes.view(node).green->kind;
        if (member_kind == K(FieldDeclaration) || member_kind == K(EventFieldDeclaration)) {
            const void* variables = field(&state, node, ops->declaration);
            row.type = field(&state, variables, ops->type);
            row.kind = member_kind == K(EventFieldDeclaration) ? "event" :
                       cs_lsp_has_modifier(ops, node, K(ConstKeyword)) ? "const" : "field";
            CsTreeFieldRange declarations = range(&state, variables, ops->variables);
            for (size_t j = 0; j < declarations.count; ++j) {
                const void* declaration = ops->nodes.child(variables, declarations.first + j);
                if (ops->nodes.view(declaration).green->kind != K(VariableDeclarator)) continue;
                row.identifier = field(&state, declaration, ops->identifier);
                emit_source_member(&state, parameters_id, context, emit, row);
            }
            continue;
        }
        row.identifier = field(&state, node, ops->identifier);
        switch (member_kind) {
            case K(MethodDeclaration):
                row.kind = "method";
                row.type = field(&state, node, ops->return_type);
                row.parameters = field(&state, node, ops->parameters);
                break;
            case K(ConstructorDeclaration):
                row.kind = "constructor";
                row.parameters = field(&state, node, ops->parameters);
                break;
            case K(IndexerDeclaration):
                row.kind = "indexer";
                row.identifier = field(&state, node, ops->this_keyword);
                row.type = field(&state, node, ops->type);
                row.parameters = field(&state, node, ops->parameters);
                break;
            case K(PropertyDeclaration):
            case K(EventDeclaration):
                row.kind = member_kind == K(PropertyDeclaration) ? "property" : "event";
                row.type = field(&state, node, ops->type);
                break;
            case K(EnumMemberDeclaration):
                row.kind = "enum member";
                break;
            default:
                continue;
        }
        emit_source_member(&state, parameters_id, context, emit, row);
    }
}

typedef struct {
    Symbols syntax;
    const CsLspSourceIndexOps* ops;
    const CsSourceIndex* positions;
    CsLspSourceRows* rows;
} SourceIndexWalk;

typedef struct {
    const SourceIndexWalk* walk;
    StrView owner_full;
    StrView owner_name;
} SourceMemberOwner;

void cs_lsp_declaration_signature(const CsLspSymbolOps* ops, CsGreenText source,
                                  const void* declaration, Str* signature) {
    CsTextSpan span;
    declaration_header(ops, declaration, &span);
    size_t start = span.start < 0 ? 0 : (size_t)span.start;
    size_t end = span.end < 0 ? 0 : (size_t)span.end;
    if (start >= source.size || end <= start) return;
    if (end > source.size) end = source.size;
    Str raw = STR_INIT;
    cs_syntax_utf16_to_utf8(source.data + start, end - start, append_utf8, &raw);
    cs_lsp_doc_collapse_spaces(str_view(&raw), signature);
    str_free(&raw);
}

static void source_text(const Symbols* state, const void* node, Str* output) {
    Str raw = STR_INIT;
    append_text(state, node, &raw);
    cs_lsp_doc_collapse_spaces(str_view(&raw), output);
    str_free(&raw);
}

static void emit_member_row(const SourceMemberOwner* owner, const char* override,
                            const CsLspSourceMemberSyntax* member) {
    const SourceIndexWalk* walk = owner->walk;
    const Symbols* state = &walk->syntax;
    Str name = STR_INIT;
    Str type = STR_INIT;
    Str parameters = STR_INIT;
    Str signature = STR_INIT;
    Str documentation = STR_INIT;
    StrView kind = sv_from_cstr(member->kind);
    if (override) str_append_cstr(&name, override);
    else if (sv_eq_cstr(kind, "constructor")) str_append(&name, owner->owner_name);
    else append_name(state, member->identifier, &name);
    if (sv_eq_cstr(kind, "enum member")) str_append(&type, owner->owner_name);
    else source_text(state, member->type, &type);
    source_text(state, member->parameters, &parameters);
    cs_lsp_declaration_signature(state->ops, state->source, member->declaration, &signature);
    cs_lsp_doc_summary(walk->ops->documentation, state->source, member->declaration, &documentation);
    CsLspSourceMemberRow row = {
        str_from(owner->owner_full), name, type, parameters, signature, documentation,
        member->kind, cs_tree_positioned_range(walk->positions, member->identifier), member->is_static, member->is_extension,
    };
    array_push(&walk->rows->members, row);
}

static void emit_index_member(void* context, const CsLspSourceMemberSyntax* member) {
    const char* override = sv_eq_cstr(sv_from_cstr(member->kind), "indexer") ? "this[]" : NULL;
    emit_member_row(context, override, member);
}

static const char* source_type_kind(const Symbols* state, const void* node, CsSyntaxKind kind) {
    switch (kind) {
        case K(StructDeclaration): return "struct";
        case K(InterfaceDeclaration): return "interface";
        case K(EnumDeclaration): return "enum";
        case K(RecordDeclaration): return "record";
        case K(RecordStructDeclaration): return "record struct";
        case K(DelegateDeclaration): return "delegate";
        default: return cs_lsp_has_modifier(state->ops, node, K(StaticKeyword)) ? "static class" : "class";
    }
}

static void append_dot_name(Str* output, StrView name) {
    if (output->len) str_append_cstr(output, ".");
    str_append(output, name);
}

static void index_node(const SourceIndexWalk* walk, const void* node, StrView ns, StrView owner);

static void index_type(const SourceIndexWalk* walk, const void* node, CsSyntaxKind kind, StrView ns, StrView owner) {
    const Symbols* state = &walk->syntax;
    const CsLspSymbolOps* syntax = state->ops;
    const CsLspSourceIndexOps* ops = walk->ops;
    const void* identifier = field(state, node, syntax->identifier);
    Str name = STR_INIT;
    append_name(state, identifier, &name);
    if (!name.len) {
        str_free(&name);
        return;
    }
    StrList type_params = {0};
    StrList bases = {0};
    const void* type_list = field(state, node, syntax->type_parameters);
    CsTreeFieldRange params = range(state, type_list, ops->parameters);
    for (size_t i = 0; i < params.count; ++i) {
        const void* parameter = syntax->nodes.child(type_list, params.first + i);
        if (syntax->nodes.view(parameter).green->kind != K(TypeParameter)) continue;
        Str text = STR_INIT;
        append_name(state, field(state, parameter, syntax->identifier), &text);
        array_push(&type_params, text);
    }
    const void* base_list = field(state, node, ops->base_list);
    CsTreeFieldRange entries = range(state, base_list, ops->base_types);
    for (size_t i = 0; i < entries.count; ++i) {
        const void* base = syntax->nodes.child(base_list, entries.first + i);
        if (syntax->nodes.view(base).green->type == CS_GREEN_TOKEN) continue;
        Str text = STR_INIT;
        source_text(state, field(state, base, syntax->type), &text);
        array_push(&bases, text);
    }
    Str signature = STR_INIT;
    Str documentation = STR_INIT;
    cs_lsp_declaration_signature(state->ops, state->source, node, &signature);
    cs_lsp_doc_summary(ops->documentation, state->source, node, &documentation);
    CsLspSourceTypeRow row = {
        str_from(ns), str_from(owner), name, signature, documentation,
        source_type_kind(state, node, kind), cs_tree_positioned_range(walk->positions, identifier), type_params, bases,
    };
    array_push(&walk->rows->types, row);

    Str full = STR_INIT;
    StrView type_name = str_view(&name);
    CsLspSourceTypeCandidate candidate = {type_name, ns, owner, type_params.len, NULL};
    cs_lsp_source_type_full_name(&candidate, &full);
    if (kind == K(DelegateDeclaration)) {
        CsLspSourceMemberSyntax member = {
            .declaration = node, .identifier = identifier, .type = field(state, node, syntax->return_type),
            .parameters = field(state, node, syntax->parameters), .kind = "method",
        };
        SourceMemberOwner input = {walk, str_view(&full), type_name};
        emit_member_row(&input, "Invoke", &member);
    } else {
        SourceMemberOwner input = {walk, str_view(&full), type_name};
        source_members(syntax, ops->members, ops->parameters, node, &input, emit_index_member);
        Str nested_owner = str_from(owner);
        append_dot_name(&nested_owner, type_name);
        CsTreeFieldRange members = range(state, node, ops->members);
        for (size_t i = 0; i < members.count; ++i) {
            const void* member = syntax->nodes.child(node, members.first + i);
            if (cs_lsp_type_declaration(syntax->nodes.view(member).green->kind))
                index_node(walk, member, ns, str_view(&nested_owner));
        }
        str_free(&nested_owner);
    }
    str_free(&full);
}

static void index_container(const SourceIndexWalk* walk, const void* node, StrView ns) {
    const CsTreeReadOps* ops = &walk->syntax.ops->nodes;
    const size_t count = ops->view(node).child_count;
    for (size_t i = 0; i < count; ++i)
        index_node(walk, ops->child(node, i), ns, SV_LIT(""));
}

static void index_node(const SourceIndexWalk* walk, const void* node, StrView ns, StrView owner) {
    const Symbols* state = &walk->syntax;
    const CsLspSymbolOps* ops = state->ops;
    CsSyntaxKind kind = ops->nodes.view(node).green->kind;
    if (kind == K(FileScopedNamespaceDeclaration) || kind == K(NamespaceDeclaration)) {
        Str inner = STR_INIT;
        append_qualified_name(state, field(state, node, ops->name), false, &inner);
        Str qualified = str_from(ns);
        append_dot_name(&qualified, str_view(&inner));
        index_container(walk, node, str_view(&qualified));
        str_free(&qualified);
        str_free(&inner);
    } else if (kind != K(ExtensionBlockDeclaration) && cs_lsp_type_declaration(kind)) {
        index_type(walk, node, kind, ns, owner);
    } else if (kind == K(GlobalStatement)) {
        const void* statement = field(state, node, walk->ops->statement);
        if (!statement || ops->nodes.view(statement).green->kind != K(LocalFunctionStatement)) return;
        CsLspSourceMemberSyntax member = {
            .declaration = statement, .identifier = field(state, statement, ops->identifier),
            .type = field(state, statement, ops->return_type), .parameters = field(state, statement, ops->parameters),
            .kind = "method", .is_static = true,
        };
        SourceMemberOwner input = {walk, SV_LIT("Program"), SV_LIT("Program")};
        emit_member_row(&input, NULL, &member);
    }
}

void cs_lsp_source_index(const CsLspSymbolOps* ops, const CsLspSourceIndexOps* index, CsGreenText source,
                         const CsSourceIndex* positions, const void* root, CsLspSourceRows* rows) {
    SourceIndexWalk walk = {{.ops = ops, .source = source}, index, positions, rows};
    index_container(&walk, root, SV_LIT(""));
}

void cs_lsp_source_rows_free(CsLspSourceRows* rows) {
    for (size_t i = 0; i < rows->types.len; ++i) {
        CsLspSourceTypeRow* row = &rows->types.items[i];
        str_free(&row->namespace_name);
        str_free(&row->owner);
        str_free(&row->name);
        str_free(&row->signature);
        str_free(&row->documentation);
        strlist_free(&row->type_parameters);
        strlist_free(&row->bases);
    }
    for (size_t i = 0; i < rows->members.len; ++i) {
        CsLspSourceMemberRow* row = &rows->members.items[i];
        str_free(&row->owner);
        str_free(&row->name);
        str_free(&row->type);
        str_free(&row->parameters);
        str_free(&row->signature);
        str_free(&row->documentation);
    }
    array_free(&rows->types);
    array_free(&rows->members);
}

const CsLspSymbolOps cs_lsp_symbol_ops = {
    {cs_tree_positioned_view, cs_tree_positioned_child},
    CS_FIELD_Name,
    CS_FIELD_Declaration,
    CS_FIELD_Type,
    CS_FIELD_Modifiers,
    CS_FIELD_Variables,
    CS_FIELD_Identifier,
    CS_FIELD_ParameterList,
    CS_FIELD_TypeParameterList,
    CS_FIELD_ReturnType,
    CS_FIELD_ThisKeyword,
    CS_FIELD_OperatorToken,
    CS_FIELD_ImplicitOrExplicitKeyword,
    CS_FIELD_Keyword,
};
const CsLspSourceIndexOps cs_lsp_source_index_ops = {
    CS_FIELD_Members,
    CS_FIELD_Parameters,
    CS_FIELD_BaseList,
    CS_FIELD_Types,
    CS_FIELD_Statement,
    &cs_lsp_documentation_ops,
};
const CsLspContextFields cs_lsp_context_fields = {
    CS_FIELD_Usings,
    CS_FIELD_Alias,
    CS_FIELD_StaticKeyword,
    CS_FIELD_NamespaceOrType,
};
