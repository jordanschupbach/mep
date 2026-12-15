#include "csharp_lsp_flow.h"
#include "csharp_syntax_text.h"
#include "csharp_lsp_bcl.h"
#include "csharp_lsp_bcl_index.h"
#include "csharp_lsp_type_name.h"
#include "base/map.h"
#include "base/array.h"
#include "base/mem.h"
#include "csharp_syntax_metadata.h"
#include "csharp_syntax_tables.h"
#include "csharp_green_walk.h"
#include "csharp_tree_diagnostics.h"

#include <ctype.h>

#define K(name) CS_SYNTAX_KIND_##name

static CsSyntaxKind kind(const CsLspFlowOps* ops, const void* node) {
    return node ? ops->nodes.view(node).green->kind : K(None);
}

static CsTreeFieldRange range(const CsLspFlowOps* ops, const void* node, unsigned field) {
    CsTreeNodeView view = ops->nodes.view(node);
    return cs_tree_field_range(view.green, field, view.child_count);
}

static const void* field(const CsLspFlowOps* ops, const void* node, unsigned id) {
    CsTreeFieldRange items = range(ops, node, id);
    return items.count ? ops->nodes.child(node, items.first) : NULL;
}

static bool constant_expression(const CsLspFlowOps* ops, const void* node) {
    switch (kind(ops, node)) {
    case K(NumericLiteralExpression):
    case K(StringLiteralExpression):
    case K(Utf8StringLiteralExpression):
    case K(CharacterLiteralExpression):
    case K(TrueLiteralExpression):
    case K(FalseLiteralExpression):
    case K(NullLiteralExpression):
    case K(DefaultLiteralExpression):
    case K(DefaultExpression):
        return true;
    case K(ParenthesizedExpression):
    case K(CastExpression):
        return constant_expression(ops, field(ops, node, ops->fields.expression));
    case K(UnaryMinusExpression):
    case K(UnaryPlusExpression):
    case K(BitwiseNotExpression):
    case K(LogicalNotExpression):
        return constant_expression(ops, field(ops, node, ops->fields.operand));
    case K(AddExpression):
    case K(SubtractExpression):
    case K(MultiplyExpression):
    case K(BitwiseOrExpression):
    case K(BitwiseAndExpression):
    case K(LeftShiftExpression):
        return constant_expression(ops, field(ops, node, ops->fields.left)) &&
               constant_expression(ops, field(ops, node, ops->fields.right));
    default:
        return false;
    }
}

static bool has_break(const CsLspFlowOps* ops, const void* node) {
    if (!node) return false;
    CsTreeNodeView view = ops->nodes.view(node);
    if (view.green->type == CS_GREEN_TOKEN) return false;
    switch (view.green->kind) {
    case K(BreakStatement):
        return true;
    case K(WhileStatement):
    case K(DoStatement):
    case K(ForStatement):
    case K(ForEachStatement):
    case K(ForEachVariableStatement):
    case K(SwitchStatement):
    case K(LocalFunctionStatement):
    case K(ParenthesizedLambdaExpression):
    case K(SimpleLambdaExpression):
    case K(AnonymousMethodExpression):
        return false;
    default:
        break;
    }
    for (size_t i = 0; i < view.child_count; ++i) {
        if (has_break(ops, ops->nodes.child(node, i))) return true;
    }
    return false;
}

static bool statement_ends(const CsLspFlowOps* ops, const void* node);

static bool statement_list_ends(const CsLspFlowOps* ops, const void* node, CsTreeFieldRange statements) {
    for (size_t i = 0; i < statements.count; ++i) {
        const void* child = ops->nodes.child(node, statements.first + i);
        // A goto may land at a label.
        if (kind(ops, child) == K(LabeledStatement)) return false;
        if (statement_ends(ops, child)) return true;
    }
    return false;
}

static bool true_literal(const CsLspFlowOps* ops, const void* node) {
    while (kind(ops, node) == K(ParenthesizedExpression)) node = field(ops, node, ops->fields.expression);
    return kind(ops, node) == K(TrueLiteralExpression);
}

static bool try_ends(const CsLspFlowOps* ops, const void* node) {
    if (!statement_ends(ops, field(ops, node, ops->fields.block))) {
        const void* finally_clause = field(ops, node, ops->fields.finally_clause);
        return finally_clause && statement_ends(ops, field(ops, finally_clause, ops->fields.block));
    }
    CsTreeFieldRange catches = range(ops, node, ops->fields.catches);
    for (size_t i = 0; i < catches.count; ++i) {
        const void* clause = ops->nodes.child(node, catches.first + i);
        if (!statement_ends(ops, field(ops, clause, ops->fields.block))) return false;
    }
    return true;
}

static bool switch_ends(const CsLspFlowOps* ops, const void* node) {
    bool has_default = false;
    CsTreeFieldRange sections = range(ops, node, ops->fields.sections);
    for (size_t i = 0; i < sections.count; ++i) {
        const void* section = ops->nodes.child(node, sections.first + i);
        CsTreeFieldRange labels = range(ops, section, ops->fields.labels);
        for (size_t j = 0; j < labels.count; ++j) {
            if (kind(ops, ops->nodes.child(section, labels.first + j)) == K(DefaultSwitchLabel)) has_default = true;
        }
        CsTreeFieldRange statements = range(ops, section, ops->fields.statements);
        for (size_t j = 0; j < statements.count; ++j) {
            if (has_break(ops, ops->nodes.child(section, statements.first + j))) return false;
        }
        if (!statement_list_ends(ops, section, statements)) return false;
    }
    return has_default;
}

static bool statement_ends(const CsLspFlowOps* ops, const void* node) {
    CsSyntaxKind node_kind = kind(ops, node);
    switch (node_kind) {
    case K(ReturnStatement):
    case K(ThrowStatement):
    case K(BreakStatement):
    case K(ContinueStatement):
    case K(GotoStatement):
    case K(GotoCaseStatement):
    case K(GotoDefaultStatement):
    case K(YieldBreakStatement):
        return true;
    case K(Block):
        return statement_list_ends(ops, node, range(ops, node, ops->fields.statements));
    case K(IfStatement): {
        const void* otherwise = field(ops, node, ops->fields.else_clause);
        return otherwise && statement_ends(ops, field(ops, node, ops->fields.statement)) &&
               statement_ends(ops, field(ops, otherwise, ops->fields.statement));
    }
    case K(WhileStatement):
    case K(DoStatement):
    case K(ForStatement): {
        const void* condition = field(ops, node, ops->fields.condition);
        return (true_literal(ops, condition) || (node_kind == K(ForStatement) && !condition)) &&
               !has_break(ops, field(ops, node, ops->fields.statement));
    }
    case K(LockStatement):
    case K(UsingStatement):
    case K(FixedStatement):
    case K(UnsafeStatement):
    case K(CheckedStatement):
    case K(UncheckedStatement): {
        const void* statement = field(ops, node, ops->fields.statement);
        return statement_ends(ops, statement ? statement : field(ops, node, ops->fields.block));
    }
    case K(TryStatement):
        return try_ends(ops, node);
    case K(SwitchStatement):
        return switch_ends(ops, node);
    case K(LabeledStatement):
        return statement_ends(ops, field(ops, node, ops->fields.statement));
    default:
        return false;
    }
}

static const void* report_site(const CsLspFlowOps* ops, const void* node) {
    switch (kind(ops, node)) {
    case K(Block): {
        CsTreeFieldRange statements = range(ops, node, ops->fields.statements);
        for (size_t i = 0; i < statements.count; ++i) {
            const void* site = report_site(ops, ops->nodes.child(node, statements.first + i));
            if (site) return site;
        }
        return NULL;
    }
    case K(ThrowStatement):
    case K(EmptyStatement):
    case K(LocalFunctionStatement):
        return NULL;
    default:
        return node;
    }
}

static bool trivial_constant_type(StrView text) {
    // "decimal" is the longest eligible name. Leave room for nullable syntax.
    char normalized[8];
    size_t length = 0;
    for (size_t i = 0; i < text.len; ++i) {
        unsigned char ch = (unsigned char)text.ptr[i];
        if (isspace(ch)) continue;
        if (length == sizeof(normalized)) return false;
        normalized[length++] = (char)ch;
    }
    if (length && normalized[length - 1] == '?') --length;
    StrView name = sv_make(normalized, length);
    static const char* const builtins[] = {
        "var", "int", "uint", "long", "ulong", "short", "ushort", "byte", "sbyte",
        "char", "bool", "string", "float", "double", "decimal", "nint", "nuint"
    };
    for (size_t i = 0; i < sizeof(builtins) / sizeof(builtins[0]); ++i) {
        if (sv_eq_cstr(name, builtins[i])) return true;
    }
    return false;
}

static void check_unreachable(const CsLspFlowOps* ops, const void* root, void* context,
                              const CsLspBindings* bindings,
                              void (*report)(void*, const void*)) {
    CsTreeNodeView view = ops->nodes.view(root);
    if (view.green->type == CS_GREEN_TOKEN) return;
    if (view.green->kind == K(Block) || view.green->kind == K(SwitchSection)) {
        CsTreeFieldRange statements = range(ops, root, ops->fields.statements);
        bool dead = false;
        for (size_t i = 0; i < statements.count; ++i) {
            const void* statement = ops->nodes.child(root, statements.first + i);
            if (dead && kind(ops, statement) == K(LabeledStatement)) {
                // A referenced label makes the following statements reachable again.
                int label = cs_lsp_binding_find(bindings, field(ops, statement, ops->fields.identifier));
                dead = label < 0 || !cs_lsp_binding_at(bindings, (size_t)label).reference_count;
            }
            if (dead) {
                const void* site = report_site(ops, statement);
                if (site) {
                    report(context, site);
                    break;
                }
            } else {
                dead = statement_ends(ops, statement);
            }
        }
    }
    for (size_t i = 0; i < view.child_count; ++i) {
        check_unreachable(ops, ops->nodes.child(root, i), context, bindings, report);
    }
}

static bool ascii_word_byte(unsigned char ch) {
    return isalnum(ch) || ch == '_';
}

static bool identifier_byte(unsigned char ch) {
    return ascii_word_byte(ch) || ch >= 0x80;
}

bool cs_lsp_contains_word(StrView text, StrView word) {
    if (!word.len) return false;
    size_t position = 0;
    while ((position = sv_find(text, word, position)) != SV_NPOS) {
        size_t end = position + word.len;
        bool left = !position || !identifier_byte((unsigned char)text.ptr[position - 1]);
        bool right = end == text.len || !identifier_byte((unsigned char)text.ptr[end]);
        if (left && right) return true;
        position = end;
    }
    return false;
}

static void walk_tokens(const CsGreenNode* node, int position, bool skip_usings,
                        void (*visit)(void*, const CsGreenNode*, int), void* context) {
    if (skip_usings && node->kind == K(UsingDirective)) return;
    if (node->type == CS_GREEN_TOKEN) {
        visit(context, node, position);
        return;
    }
    for (int i = 0; i < node->slot_count; ++i) {
        const CsGreenNode* child = node->slots[i];
        if (!child) continue;
        walk_tokens(child, position, skip_usings, visit, context);
        position += child->full_width;
    }
}

static void append_utf8(void* output, const char* bytes, size_t count) {
    str_append_n(output, bytes, count);
}

static void append_source(Str* output, CsGreenText source, int position, int width) {
    if (position < 0 || (size_t)position >= source.size || width <= 0) return;
    size_t available = source.size - (size_t)position;
    cs_syntax_utf16_to_utf8(source.data + position, (size_t)width < available ? (size_t)width : available,
                            append_utf8, output);
}

static bool string_token(const CsGreenNode* token) {
    return token->kind == K(StringLiteralToken) || token->kind == K(InterpolatedStringTextToken);
}

typedef struct {
    CsLspNameSink emit;
    void* context;
    Str scratch;
} NameCollector;

static void collect_names(void* data, const CsGreenNode* token, int position) {
    (void)position;
    if (token->kind != K(IdentifierToken) && !string_token(token)) return;
    NameCollector* collector = data;
    str_truncate(&collector->scratch, 0);
    cs_syntax_utf16_to_utf8(token->value_text.data, token->value_text.size, append_utf8, &collector->scratch);
    StrView value = str_view(&collector->scratch);
    if (token->kind == K(IdentifierToken)) {
        collector->emit(collector->context, value);
        return;
    }
    size_t start = 0;
    while (start < value.len) {
        while (start < value.len && !ascii_word_byte((unsigned char)value.ptr[start])) ++start;
        size_t end = start;
        while (end < value.len && ascii_word_byte((unsigned char)value.ptr[end])) ++end;
        if (end > start) collector->emit(collector->context, sv_make(value.ptr + start, end - start));
        start = end;
    }
}

void cs_lsp_collect_names(const CsGreenNode* root, CsLspNameSink emit, void* context) {
    NameCollector collector = {.emit = emit, .context = context};
    walk_tokens(root, 0, true, collect_names, &collector);
    str_free(&collector.scratch);
}

static void walk_trivia(const CsGreenNode* trivia, int position,
                        void (*visit)(void*, const CsGreenNode*, int), void* context) {
    if (!trivia) return;
    if (trivia->type != CS_GREEN_LIST) {
        visit(context, trivia, position);
        return;
    }
    for (int i = 0; i < trivia->slot_count; ++i) {
        const CsGreenNode* item = trivia->slots[i];
        visit(context, item, position);
        position += item->full_width;
    }
}

typedef struct {
    CsGreenText source;
    StrView name;
    Str scratch;
    int count;
} NameCounter;

static void count_structured_trivia(void* data, const CsGreenNode* trivia, int position) {
    if (trivia->type != CS_GREEN_NODE) return;
    NameCounter* state = data;
    str_truncate(&state->scratch, 0);
    append_source(&state->scratch, state->source, position, trivia->full_width);
    if (cs_lsp_contains_word(str_view(&state->scratch), state->name)) ++state->count;
}

static void count_name(void* data, const CsGreenNode* token, int position) {
    NameCounter* state = data;
    if (token->kind == K(IdentifierToken) || string_token(token)) {
        str_truncate(&state->scratch, 0);
        cs_syntax_utf16_to_utf8(token->value_text.data, token->value_text.size, append_utf8, &state->scratch);
        StrView value = str_view(&state->scratch);
        if (token->kind == K(IdentifierToken) ? sv_eq(value, state->name) : cs_lsp_contains_word(value, state->name)) {
            ++state->count;
        }
    }
    walk_trivia(token->leading, position, count_structured_trivia, state);
}

int cs_lsp_count_name(const CsGreenNode* root, CsGreenText source, StrView name) {
    NameCounter state = {.source = source, .name = name};
    walk_tokens(root, 0, false, count_name, &state);
    str_free(&state.scratch);
    return state.count;
}

typedef struct {
    CsGreenText source;
    Str* output;
} DisabledText;

static void disabled_trivia(void* data, const CsGreenNode* trivia, int position) {
    if (trivia->kind != K(DisabledTextTrivia)) return;
    const DisabledText* state = data;
    append_source(state->output, state->source, position, trivia->full_width);
    str_append_cstr(state->output, "\n");
}

static void disabled_token(void* context, const CsGreenNode* token, int position) {
    walk_trivia(token->leading, position, disabled_trivia, context);
    if (token->trailing) {
        int leading = token->leading ? token->leading->full_width : 0;
        walk_trivia(token->trailing, position + leading + (int)token->text.size, disabled_trivia, context);
    }
}

void cs_lsp_disabled_text(const CsGreenNode* root, CsGreenText source, Str* output) {
    DisabledText state = {.source = source, .output = output};
    walk_tokens(root, 0, false, disabled_token, &state);
}

static void append_node_source(const CsLspFlowOps* flow, const void* node, CsGreenText source, Str* output);

static bool constant_write(const CsLspFlowOps* flow, CsGreenText source, const void* type, const void* expression) {
    if (!constant_expression(flow, expression)) return false;
    while (kind(flow, expression) == K(ParenthesizedExpression)) {
        expression = field(flow, expression, flow->fields.expression);
    }
    CsSyntaxKind value = kind(flow, expression);
    if (value == K(NullLiteralExpression) || value == K(DefaultLiteralExpression) || value == K(DefaultExpression)) {
        return true;
    }
    if (!type) return true;  // Implicit type.
    Str text = STR_INIT;
    append_node_source(flow, type, source, &text);
    bool constant = trivial_constant_type(str_view(&text));
    str_free(&text);
    return constant;
}

typedef struct {
    const CsLspFlowOps* flow;
    const CsGreenNode* root;
    CsGreenText source;
    StrView disabled;
    const CsLspMemberOps* ops;
    void* context;
} MemberCheck;

enum {
    MEMBER_EXPOSED = 1 << 0,
    MEMBER_CONST = 1 << 1,
    MEMBER_PARTIAL = 1 << 2,
    MEMBER_SPECIAL_METHOD = 1 << 3
};

static unsigned modifiers(const CsLspFlowOps* ops, const void* node) {
    unsigned flags = 0;
    CsTreeFieldRange list = range(ops, node, ops->fields.modifiers);
    for (size_t i = 0; i < list.count; ++i) {
        switch (kind(ops, ops->nodes.child(node, list.first + i))) {
        case K(PublicKeyword):
        case K(ProtectedKeyword):
        case K(InternalKeyword):
            flags |= MEMBER_EXPOSED;
            break;
        case K(ConstKeyword):
            flags |= MEMBER_CONST;
            break;
        case K(PartialKeyword):
            flags |= MEMBER_PARTIAL;
            break;
        case K(ExternKeyword):
        case K(OverrideKeyword):
        case K(VirtualKeyword):
        case K(AbstractKeyword):
            flags |= MEMBER_SPECIAL_METHOD;
            break;
        default:
            break;
        }
    }
    return flags;
}

static void append_token_name(const CsLspFlowOps* ops, const void* node, Str* output) {
    if (!node) return;
    const CsGreenNode* green = ops->nodes.view(node).green;
    CsGreenText text = green->kind == K(IdentifierToken) ? green->value_text : green->text;
    cs_syntax_utf16_to_utf8(text.data, text.size, append_utf8, output);
}

static void check_member(const MemberCheck* check, const void* parent, const void* member, Str* full_name) {
    const CsLspFlowOps* flow = check->flow;
    CsSyntaxKind member_kind = kind(flow, member);
    if (member_kind != K(FieldDeclaration) && member_kind != K(MethodDeclaration)) return;
    if (range(flow, member, flow->fields.attributes).count) return;
    unsigned flags = modifiers(flow, member);
    if (flags & MEMBER_EXPOSED) return;
    size_t prefix = full_name->len;
    if (member_kind == K(MethodDeclaration)) {
        if ((flags & (MEMBER_PARTIAL | MEMBER_SPECIAL_METHOD)) ||
            field(flow, member, flow->fields.explicit_interface)) return;
        const void* identifier = field(flow, member, flow->fields.identifier);
        append_token_name(flow, identifier, full_name);
        StrView name = sv_make(str_cstr(full_name) + prefix, full_name->len - prefix);
        if (name.len && !sv_eq_cstr(name, "Main") && !cs_lsp_contains_word(check->disabled, name) &&
            cs_lsp_count_name(check->root, check->source, name) <= 1) {
            check->ops->report(check->context, identifier, str_view(full_name), CS_LSP_UNUSED_METHOD);
        }
        str_truncate(full_name, prefix);
        return;
    }
    CsSyntaxKind parent_kind = kind(flow, parent);
    if ((flags & MEMBER_CONST) || parent_kind == K(StructDeclaration) || parent_kind == K(RecordStructDeclaration)) return;
    const void* declaration = field(flow, member, flow->fields.declaration);
    if (!declaration) return;
    CsTreeFieldRange variables = range(flow, declaration, flow->fields.variables);
    for (size_t i = 0; i < variables.count; ++i) {
        const void* var = flow->nodes.child(declaration, variables.first + i);
        if (kind(flow, var) != K(VariableDeclarator)) continue;
        const void* identifier = field(flow, var, flow->fields.identifier);
        append_token_name(flow, identifier, full_name);
        StrView name = sv_make(str_cstr(full_name) + prefix, full_name->len - prefix);
        if (name.len && !cs_lsp_contains_word(check->disabled, name) &&
            cs_lsp_count_name(check->root, check->source, name) <= 1) {
            const void* initializer = field(flow, var, flow->fields.initializer);
            if (!initializer || constant_write(flow, check->source, field(flow, declaration, flow->fields.type),
                                                            field(flow, initializer, flow->fields.value))) {
                check->ops->report(check->context, identifier, str_view(full_name),
                                   initializer ? CS_LSP_UNUSED_FIELD_ASSIGNED : CS_LSP_UNUSED_FIELD);
            }
        }
        str_truncate(full_name, prefix);
    }
}

static void check_member_tree(const MemberCheck* check, const void* node) {
    const CsLspFlowOps* flow = check->flow;
    CsTreeNodeView view = flow->nodes.view(node);
    if (view.green->type == CS_GREEN_TOKEN) return;
    CsSyntaxKind type = view.green->kind;
    bool eligible = type == K(ClassDeclaration) || type == K(StructDeclaration) ||
                    type == K(RecordDeclaration) || type == K(RecordStructDeclaration);
    if (eligible && !(modifiers(flow, node) & MEMBER_PARTIAL) && !range(flow, node, flow->fields.attributes).count) {
        Str full_name = STR_INIT;
        append_token_name(flow, field(flow, node, flow->fields.identifier), &full_name);
        str_append_cstr(&full_name, ".");
        CsTreeFieldRange members = range(flow, node, flow->fields.members);
        for (size_t i = 0; i < members.count; ++i) {
            check_member(check, node, flow->nodes.child(node, members.first + i), &full_name);
        }
        str_free(&full_name);
    }
    for (size_t i = 0; i < view.child_count; ++i) {
        check_member_tree(check, flow->nodes.child(node, i));
    }
}

void cs_lsp_check_members(const CsLspFlowOps* flow, const void* root, CsGreenText source, StrView disabled,
                          const CsLspMemberOps* ops, void* context) {
    MemberCheck check = {flow, flow->nodes.view(root).green, source, disabled, ops, context};
    check_member_tree(&check, root);
}

static void append_node_source(const CsLspFlowOps* flow, const void* node, CsGreenText source, Str* output) {
    CsTreeNodeView view = flow->nodes.view(node);
    int leading = cs_green_trivia_width(view.green, false);
    int trailing = cs_green_trivia_width(view.green, true);
    append_source(output, source, view.position + leading, view.green->full_width - leading - trailing);
}

static void trim_name_space(Str* name) {
    size_t out = 0;
    for (size_t i = 0; i < name->len; ++i) {
        if (!isspace((unsigned char)name->ptr[i])) name->ptr[out++] = name->ptr[i];
    }
    str_truncate(name, out);
}

typedef struct {
    const CsLspUsingOps* ops;
    void* context;
    bool has_directives;
    bool has_query;
    StrMap used;
} UsingCheck;

static void record_name(void* context, StrView name) {
    strmap_put(context, name, NULL);
}

static StrView namespace_suffix(StrView full, StrView ns) {
    if (full.len <= ns.len || full.ptr[ns.len] != '.' || !sv_starts_with(full, ns)) return (StrView){0};
    return sv_make(full.ptr + ns.len + 1, full.len - ns.len - 1);
}

static StrView first_segment(StrView suffix) {
    size_t end = sv_find_char(suffix, '.', 0);
    return sv_make(suffix.ptr, end == SV_NPOS ? suffix.len : end);
}

static void normalize_type(const char* spelling, Str* name) {
    CsLspTypeName type;
    cs_lsp_parse_type_name(sv_from_cstr(spelling), &type);
    str_free(name);
    *name = type.name;
    str_init(&type.name);
    cs_lsp_free_type_name(&type);
}

static bool type_uses_namespace(const UsingCheck* check, StrView name) {
    size_t count;
    CsBclTypes(&count);
    for (size_t i = 0; i < count; ++i) {
        StrView after = namespace_suffix(cs_bcl_normalized_type_name(i), name);
        if (!after.ptr) continue;
        StrView first = first_segment(after);
        size_t arity = sv_find_char(first, '`', 0);
        if (arity != SV_NPOS) first.len = arity;
        if (strmap_has(&check->used, first)) return true;
        // Attribute references may omit the "Attribute" suffix.
        if (first.len > 9 && sv_ends_with(first, SV_LIT("Attribute"))) {
            first.len -= 9;
            if (strmap_has(&check->used, first)) return true;
        }
    }
    return false;
}

static bool extension_uses_namespace(const UsingCheck* check, StrView name, Str* type_name) {
    size_t count;
    const CsBclMember* members = CsBclMembers(&count);
    for (size_t i = 0; i < count; ++i) {
        const CsBclMember* member = &members[i];
        if (!(member->flags & kCsBclExtension) || !strmap_has(&check->used, sv_from_cstr(member->name))) continue;
        normalize_type(member->owner, type_name);
        StrView suffix = namespace_suffix(str_view(type_name), name);
        if (suffix.ptr && sv_find_char(suffix, '.', 0) == SV_NPOS) return true;
    }
    return false;
}

static bool known_unused_namespace(const UsingCheck* check, StrView name) {
    if (!cs_bcl_namespace_exists(name) || (check->has_query && sv_eq_cstr(name, "System.Linq"))) return false;
    Str normalized = STR_INIT;
    bool used = type_uses_namespace(check, name) || extension_uses_namespace(check, name, &normalized);
    str_free(&normalized);
    if (used) return false;
    size_t count = cs_bcl_namespace_count();
    for (size_t i = 0; i < count; ++i) {
        StrView suffix = namespace_suffix(cs_bcl_namespace_at(i), name);
        if (suffix.ptr && strmap_has(&check->used, first_segment(suffix))) return false;
    }
    return true;
}

static void check_using_container(const CsLspFlowOps* flow, const void* container, CsGreenText source,
                                  const UsingCheck* check) {
    StrMap seen;
    strmap_init(&seen, sizeof(bool));
    Str text = STR_INIT;
    Str key = STR_INIT;
    CsTreeFieldRange usings = range(flow, container, flow->fields.usings);
    for (size_t i = 0; i < usings.count; ++i) {
        const void* directive = flow->nodes.child(container, usings.first + i);
        if (kind(flow, directive) != K(UsingDirective)) continue;
        const void* name = field(flow, directive, flow->fields.namespace_or_type);
        if (!name) name = field(flow, directive, flow->fields.name);
        if (!name) continue;
        str_truncate(&text, 0);
        str_truncate(&key, 0);
        append_node_source(flow, name, source, &text);
        trim_name_space(&text);
        const void* alias = field(flow, directive, flow->fields.alias);
        bool is_static = field(flow, directive, flow->fields.static_keyword) != NULL;
        bool is_global = field(flow, directive, flow->fields.global_keyword) != NULL;
        if (is_static) str_append_cstr(&key, "static ");
        if (alias) {
            append_node_source(flow, alias, source, &key);
            str_append_cstr(&key, "=");
        }
        str_append(&key, str_view(&text));
        bool added;
        strmap_put(&seen, str_view(&key), &added);
        if (!added) {
            check->ops->report(check->context, name, str_view(&text), true);
        } else if (!is_static && !alias && !is_global && !check->has_directives &&
                   known_unused_namespace(check, str_view(&text))) {
            check->ops->report(check->context, directive, str_view(&text), false);
        }
    }
    str_free(&key);
    str_free(&text);
    strmap_free(&seen);

    CsTreeFieldRange members = range(flow, container, flow->fields.members);
    for (size_t i = 0; i < members.count; ++i) {
        const void* node = flow->nodes.child(container, members.first + i);
        CsSyntaxKind member = kind(flow, node);
        if (member == K(NamespaceDeclaration) || member == K(FileScopedNamespaceDeclaration)) {
            check_using_container(flow, node, source, check);
        }
    }
}


void cs_lsp_check_usings(const CsLspFlowOps* flow, const void* container, CsGreenText source,
                         bool file_has_directives, bool has_query, const CsLspUsingOps* ops, void* context) {
    UsingCheck check = {.ops = ops, .context = context, .has_directives = file_has_directives, .has_query = has_query};
    strmap_init(&check.used, sizeof(bool));
    if (!file_has_directives) {
        cs_lsp_collect_names(flow->nodes.view(container).green, record_name, &check.used);
    }
    check_using_container(flow, container, source, &check);
    strmap_free(&check.used);
}

typedef struct {
    int position;
    bool disable;
    StrList codes;
} PragmaWarning;

typedef ARRAY(PragmaWarning) PragmaList;

struct CsLspPragmas {
    PragmaList warnings;
};

typedef struct {
    PragmaList warnings;
    CsGreenText source;
    unsigned action;
    unsigned codes;
} PragmaCollector;

static void append_warning_code(StrList* codes, CsGreenText source, const CsGreenNode* node, int position) {
    if (node->type == CS_GREEN_TOKEN) return;
    int leading = cs_green_trivia_width(node, false);
    int width = node->full_width - leading - cs_green_trivia_width(node, true);
    Str code = STR_INIT;
    append_source(&code, source, position + leading, width);
    if (code.len && isdigit((unsigned char)code.ptr[0])) {
        Str normalized = STR_INIT;
        str_append_cstr(&normalized, "CS");
        for (size_t i = code.len; i < 4; ++i) str_append_cstr(&normalized, "0");
        str_append(&normalized, str_view(&code));
        strlist_push(codes, str_view(&normalized));
        str_free(&normalized);
    } else {
        strlist_push(codes, str_view(&code));
    }
    str_free(&code);
}

static void collect_pragma(void* data, const CsGreenNode* node, int position) {
    if (node->kind != K(PragmaWarningDirectiveTrivia) || node->type != CS_GREEN_NODE) return;
    PragmaCollector* collector = data;
    PragmaWarning warning = {.position = position};
    int action = cs_factory_field_slot((CsSyntaxKind)node->kind, collector->action);
    if (action >= 0 && action < node->slot_count) {
        const CsGreenNode* keyword = node->slots[action];
        warning.disable = keyword && keyword->kind == K(DisableKeyword);
    }
    int codes = cs_factory_field_slot((CsSyntaxKind)node->kind, collector->codes);
    if (codes >= 0 && codes < node->slot_count) {
        for (int i = 0; i < codes; ++i) {
            if (node->slots[i]) position += node->slots[i]->full_width;
        }
        const CsGreenNode* list = node->slots[codes];
        if (list && list->type == CS_GREEN_LIST) {
            for (int i = 0; i < list->slot_count; ++i) {
                const CsGreenNode* item = list->slots[i];
                append_warning_code(&warning.codes, collector->source, item, position);
                position += item->full_width;
            }
        } else if (list) {
            append_warning_code(&warning.codes, collector->source, list, position);
        }
    }
    array_push(&collector->warnings, warning);
}

static void pragma_token(void* data, const CsGreenNode* node, int position) {
    walk_trivia(node->leading, position, collect_pragma, data);
}

CsLspPragmas* cs_lsp_collect_pragmas(const CsGreenNode* root, CsGreenText source,
                                    unsigned disable_or_restore_field, unsigned error_codes_field) {
    PragmaCollector collector = {.source = source, .action = disable_or_restore_field, .codes = error_codes_field};
    walk_tokens(root, 0, false, pragma_token, &collector);
    if (!collector.warnings.len) return NULL;
    CsLspPragmas* pragmas = xmalloc(sizeof(*pragmas));
    pragmas->warnings = collector.warnings;
    return pragmas;
}

bool cs_lsp_pragma_suppresses(const CsLspPragmas* pragmas, int position, StrView code) {
    for (size_t i = pragmas->warnings.len; i > 0; --i) {
        const PragmaWarning* warning = &pragmas->warnings.items[i - 1];
        if (warning->position > position) continue;
        if (!warning->codes.len) return warning->disable;
        for (size_t j = 0; j < warning->codes.len; ++j) {
            if (sv_eq(code, str_view(&warning->codes.items[j]))) return warning->disable;
        }
    }
    return false;
}

void cs_lsp_free_pragmas(CsLspPragmas* pragmas) {
    if (!pragmas) return;
    for (size_t i = 0; i < pragmas->warnings.len; ++i) strlist_free(&pragmas->warnings.items[i].codes);
    array_free(&pragmas->warnings);
    free(pragmas);
}

bool cs_lsp_tree_has_query(const CsGreenNode* root) {
    if (root->kind == K(QueryExpression)) return true;
    if (root->type == CS_GREEN_TOKEN) return false;
    for (int i = 0; i < root->slot_count; ++i) {
        if (root->slots[i] && cs_lsp_tree_has_query(root->slots[i])) return true;
    }
    return false;
}

static bool type_declaration(CsSyntaxKind kind) {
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

static bool enclosing_type_has_field(const CsLspFlowOps* flow, const void* node, StrView name) {
    while (node && !type_declaration(kind(flow, node))) node = flow->nodes.view(node).parent;
    if (!node) return false;
    CsTreeFieldRange members = range(flow, node, flow->fields.members);
    Str candidate = STR_INIT;
    bool found = false;
    for (size_t i = 0; i < members.count && !found; ++i) {
        const void* member = flow->nodes.child(node, members.first + i);
        if (kind(flow, member) != K(FieldDeclaration)) continue;
        const void* declaration = field(flow, member, flow->fields.declaration);
        if (!declaration) continue;
        CsTreeFieldRange variables = range(flow, declaration, flow->fields.variables);
        for (size_t j = 0; j < variables.count; ++j) {
            const void* variable = flow->nodes.child(declaration, variables.first + j);
            if (kind(flow, variable) != K(VariableDeclarator)) continue;
            str_truncate(&candidate, 0);
            append_token_name(flow, field(flow, variable, flow->fields.identifier), &candidate);
            if (sv_eq(str_view(&candidate), name)) {
                found = true;
                break;
            }
        }
    }
    str_free(&candidate);
    return found;
}

static bool same_storage(const CsLspFlowOps* flow, const void* left, const void* right, CsGreenText source,
                         const CsLspBindings* bindings) {
    CsSyntaxKind left_kind = kind(flow, left);
    if (left_kind != kind(flow, right)) return false;
    Str left_name = STR_INIT;
    Str right_name = STR_INIT;
    if (left_kind == K(IdentifierName)) {
        const void* left_id = field(flow, left, flow->fields.identifier);
        const void* right_id = field(flow, right, flow->fields.identifier);
        int left_symbol = cs_lsp_binding_find(bindings, left_id);
        int right_symbol = cs_lsp_binding_find(bindings, right_id);
        if (left_symbol >= 0 || right_symbol >= 0) return left_symbol == right_symbol;
        append_token_name(flow, left_id, &left_name);
        append_token_name(flow, right_id, &right_name);
    } else if (left_kind == K(SimpleMemberAccessExpression)) {
        if (kind(flow, field(flow, left, flow->fields.expression)) != K(ThisExpression) ||
            kind(flow, field(flow, right, flow->fields.expression)) != K(ThisExpression)) return false;
        const void* left_member = field(flow, left, flow->fields.name);
        const void* right_member = field(flow, right, flow->fields.name);
        if (left_member) append_node_source(flow, left_member, source, &left_name);
        if (right_member) append_node_source(flow, right_member, source, &right_name);
    } else {
        return false;
    }
    bool same = sv_eq(str_view(&left_name), str_view(&right_name)) &&
                enclosing_type_has_field(flow, left, str_view(&left_name));
    str_free(&right_name);
    str_free(&left_name);
    return same;
}

static bool mistaken_empty(const CsLspFlowOps* flow, const void* body, bool loop) {
    if (kind(flow, body) != K(EmptyStatement)) return false;
    if (!(flow->nodes.view(body).green->flags & CS_GREEN_NOT_MISSING)) return false;
    if (!loop) return true;
    // In a loop, only flag an empty body when a block follows.
    const void* last = cs_tree_edge_token(&flow->nodes, body, true);
    const void* next = last ? cs_tree_step_token(&flow->nodes, last, 1) : NULL;
    return kind(flow, next) == K(OpenBraceToken);
}

typedef struct {
    void (*report_binding)(void* context, const CsLspLocalBindingView* binding, CsLspBindingLint lint);
    void (*report_statement)(void* context, const void* node, CsLspStatementLint lint);
} CsLspDiagnosticOps;

static void check_statements(const CsLspFlowOps* flow, const void* node, CsGreenText source,
                             const CsLspBindings* bindings, const CsLspDiagnosticOps* ops, void* context) {
    CsTreeNodeView view = flow->nodes.view(node);
    if (view.green->type == CS_GREEN_TOKEN) return;
    switch (view.green->kind) {
    case K(WhileStatement):
    case K(ForStatement):
    case K(ForEachStatement):
    case K(ForEachVariableStatement):
    case K(IfStatement):
    case K(UsingStatement):
    case K(LockStatement):
    case K(FixedStatement):
    case K(ElseClause): {
        CsSyntaxKind statement_kind = view.green->kind;
        bool loop = statement_kind == K(WhileStatement) || statement_kind == K(ForStatement) ||
                    statement_kind == K(ForEachStatement) || statement_kind == K(ForEachVariableStatement);
        const void* body = field(flow, node, flow->fields.statement);
        if (mistaken_empty(flow, body, loop)) ops->report_statement(context, body, CS_LSP_MISTAKEN_EMPTY_STATEMENT);
        break;
    }
    case K(SimpleAssignmentExpression):
    case K(EqualsExpression):
    case K(NotEqualsExpression):
    case K(LessThanExpression):
    case K(LessThanOrEqualExpression):
    case K(GreaterThanExpression):
    case K(GreaterThanOrEqualExpression): {
        CsSyntaxKind parent = kind(flow, view.parent);
        if (parent == K(ObjectInitializerExpression) || parent == K(WithInitializerExpression) ||
            parent == K(AnonymousObjectMemberDeclarator)) break;
        if (same_storage(flow, field(flow, node, flow->fields.left), field(flow, node, flow->fields.right),
                         source, bindings)) {
            ops->report_statement(context, node, view.green->kind == K(SimpleAssignmentExpression)
                        ? CS_LSP_SELF_ASSIGNMENT : CS_LSP_SELF_COMPARISON);
        }
        break;
    }
    default:
        break;
    }
    for (size_t i = 0; i < view.child_count; ++i) {
        check_statements(flow, flow->nodes.child(node, i), source, bindings, ops, context);
    }
}

bool cs_lsp_body_only_throws(const CsLspFlowOps* flow, const void* declaration) {
    const void* body = field(flow, declaration, flow->fields.body);
    if (body) {
        CsTreeFieldRange statements = range(flow, body, flow->fields.statements);
        return statements.count == 0 || (statements.count == 1 &&
               kind(flow, flow->nodes.child(body, statements.first)) == K(ThrowStatement));
    }
    const void* arrow = field(flow, declaration, flow->fields.expression_body);
    return arrow && kind(flow, field(flow, arrow, flow->fields.expression)) == K(ThrowExpression);
}

static const void* parent(const CsLspFlowOps* flow, const void* node) {
    return node ? flow->nodes.view(node).parent : NULL;
}

static bool report_unused_parameter(const CsLspFlowOps* flow, const CsLspLocalBindingView* symbol) {
    StrView name = symbol->name;
    if (symbol->reference_count || !name.len || name.ptr[0] == '_') return false;
    const void* owner = parent(flow, parent(flow, symbol->declaration.declaration));
    CsSyntaxKind owner_kind = kind(flow, owner);
    if (owner_kind != K(MethodDeclaration) && owner_kind != K(ConstructorDeclaration) &&
        owner_kind != K(LocalFunctionStatement) && owner_kind != K(OperatorDeclaration)) return false;
    if ((modifiers(flow, owner) & (MEMBER_SPECIAL_METHOD | MEMBER_PARTIAL)) ||
        field(flow, owner, flow->fields.explicit_interface) ||
        (!field(flow, owner, flow->fields.body) && !field(flow, owner, flow->fields.expression_body)) ||
        cs_lsp_body_only_throws(flow, owner)) return false;
    for (const void* node = parent(flow, owner); node; node = parent(flow, node)) {
        if (kind(flow, node) == K(InterfaceDeclaration)) return false;
    }
    // Event handlers and Main commonly leave these parameters unused.
    return !sv_eq_cstr(name, "sender") && !sv_eq_cstr(name, "e") && !sv_eq_cstr(name, "args");
}

static bool all_constant_writes(const CsLspFlowOps* flow, CsGreenText source, const CsLspLocalBindingView* symbol) {
    if (!symbol->write_count) return false;
    for (size_t i = 0; i < symbol->reference_count; ++i) {
        if (!symbol->references[i].write) return false;
    }
    for (size_t i = 0; i < symbol->write_count; ++i) {
        if (!constant_write(flow, source, symbol->declaration.type, symbol->writes[i])) return false;
    }
    return true;
}

static void check_bindings(const CsLspFlowOps* flow, const CsLspBindings* bindings, CsGreenText source,
                           StrView disabled, const CsLspDiagnosticOps* ops, void* context) {
    size_t count = cs_lsp_binding_count(bindings);
    for (size_t i = 0; i < count; ++i) {
        CsLspLocalBindingView symbol = cs_lsp_binding_at(bindings, i);
        if (cs_lsp_contains_word(disabled, symbol.name)) continue;
        switch (symbol.declaration.kind) {
        case CS_LSP_LOCAL_LOCAL:
            if (symbol.declaration.declaration && kind(flow, symbol.declaration.declaration) != K(VariableDeclarator)) break;
            if (!symbol.reference_count && !symbol.declaration.initializer) {
                ops->report_binding(context, &symbol, CS_LSP_UNUSED_VARIABLE);
            } else if (all_constant_writes(flow, source, &symbol)) {
                ops->report_binding(context, &symbol, CS_LSP_UNUSED_ASSIGNED_VARIABLE);
            }
            break;
        case CS_LSP_LOCAL_CATCH_VARIABLE:
            if (!symbol.reference_count) ops->report_binding(context, &symbol, CS_LSP_UNUSED_VARIABLE);
            break;
        case CS_LSP_LOCAL_LOCAL_FUNCTION:
            if (!symbol.reference_count) ops->report_binding(context, &symbol, CS_LSP_UNUSED_LOCAL_FUNCTION);
            break;
        case CS_LSP_LOCAL_LABEL:
            if (!symbol.reference_count) ops->report_binding(context, &symbol, CS_LSP_UNUSED_LABEL);
            break;
        case CS_LSP_LOCAL_PARAMETER:
            if (report_unused_parameter(flow, &symbol)) ops->report_binding(context, &symbol, CS_LSP_UNUSED_PARAMETER);
            break;
        default:
            break;
        }
    }
}

void cs_lsp_add_diagnostic(CsLspDiagnosticRows* rows, CsLspDiagnosticRange range, int position, int severity,
                           bool unnecessary, StrView code, StrView message) {
    CsLspDiagnosticRow row = {.range = range, .position = position, .severity = severity,
                             .unnecessary = unnecessary, .sequence = rows->len};
    str_append(&row.code, code);
    str_append(&row.message, message);
    array_push(rows, row);
}

static void free_row(CsLspDiagnosticRow* row) {
    str_free(&row->code);
    str_free(&row->message);
}

void cs_lsp_free_diagnostics(CsLspDiagnosticRows* rows) {
    for (size_t i = 0; i < rows->len; ++i) free_row(&rows->items[i]);
    array_free(rows);
}

static void filter_pragmas(CsLspDiagnosticRows* rows, const CsLspPragmas* pragmas) {
    size_t kept = 0;
    for (size_t i = 0; i < rows->len; ++i) {
        CsLspDiagnosticRow* row = &rows->items[i];
        if (row->severity != CS_LSP_DIAGNOSTIC_ERROR &&
            cs_lsp_pragma_suppresses(pragmas, row->position, str_view(&row->code))) {
            free_row(row);
        } else {
            rows->items[kept++] = *row;
        }
    }
    rows->len = kept;
}

static int compare_diagnostics(const void* a, const void* b) {
    const CsLspDiagnosticRow* left = a;
    const CsLspDiagnosticRow* right = b;
    if (left->range.start_line != right->range.start_line) return left->range.start_line < right->range.start_line ? -1 : 1;
    if (left->range.start_col != right->range.start_col) return left->range.start_col < right->range.start_col ? -1 : 1;
    return (left->sequence > right->sequence) - (left->sequence < right->sequence);
}

static const CsLspFlowOps flow_ops = {
    {cs_tree_positioned_view, cs_tree_positioned_child},
    {
        CS_FIELD_Expression,
        CS_FIELD_Operand,
        CS_FIELD_Left,
        CS_FIELD_Right,
        CS_FIELD_Statements,
        CS_FIELD_Else,
        CS_FIELD_Statement,
        CS_FIELD_Condition,
        CS_FIELD_Block,
        CS_FIELD_Finally,
        CS_FIELD_Catches,
        CS_FIELD_Sections,
        CS_FIELD_Labels,
        CS_FIELD_Identifier,
        CS_FIELD_Modifiers,
        CS_FIELD_AttributeLists,
        CS_FIELD_Members,
        CS_FIELD_Declaration,
        CS_FIELD_Variables,
        CS_FIELD_Initializer,
        CS_FIELD_Type,
        CS_FIELD_Value,
        CS_FIELD_ExplicitInterfaceSpecifier,
        CS_FIELD_Usings,
        CS_FIELD_NamespaceOrType,
        CS_FIELD_Name,
        CS_FIELD_StaticKeyword,
        CS_FIELD_Alias,
        CS_FIELD_GlobalKeyword,
        CS_FIELD_Body,
        CS_FIELD_ExpressionBody,
    },
};

enum {
#define CS_ERROR(name, code, severity, message) ERR_##name = code,
#include "csharp_errors.inc"
#undef CS_ERROR
};

typedef struct {
    const CsSourceIndex* positions;
    CsLspDiagnosticRows* rows;
} DiagnosticRun;

static void report_text(DiagnosticRun* run, int start, int end, int severity, bool unnecessary,
                        StrView code, StrView message) {
    CsSourceRange span = cs_source_range(run->positions, start, end);
    CsLspDiagnosticRange range = {span.start_line, span.start_col, span.end_line, span.end_col};
    int position = cs_source_offset_of(run->positions, range.start_line, range.start_col);
    cs_lsp_add_diagnostic(run->rows, range, position, severity, unnecessary, code, message);
}

static void report_node(DiagnosticRun* run, const CsPositionedNode* node, int severity, bool unnecessary,
                        StrView code, StrView message) {
    const CsGreenNode* green = node->green;
    int start = node->position + cs_green_trivia_width(green, false);
    int end = node->position + green->full_width - cs_green_trivia_width(green, true);
    report_text(run, start, end, severity, unnecessary, code, message);
}

static void report_code(DiagnosticRun* run, const void* node, int severity, bool unnecessary,
                        uint16_t code, StrView argument) {
    char id[CS_SYNTAX_ERROR_ID_CAPACITY];
    Str message = STR_INIT;
    cs_syntax_error_id(code, id);
    cs_lsp_diagnostic_message(code, argument, &message);
    report_node(run, node, severity, unnecessary, sv_from_cstr(id), str_view(&message));
    str_free(&message);
}

static bool report_parse_diagnostics(const CsParsedTree* tree, DiagnosticRun* run) {
    const CsTreeDiagnostic* records = tree->diagnostics.data;
    bool has_error = false;
    for (size_t i = 0; i < tree->diagnostics.count; ++i) {
        const CsTreeDiagnostic* row = &records[i];
        char id[CS_SYNTAX_ERROR_ID_CAPACITY];
        cs_syntax_error_id(row->code, id);
        int severity = row->severity == CS_SYNTAX_Error ? CS_LSP_DIAGNOSTIC_ERROR :
                       row->severity == CS_SYNTAX_Warning ? CS_LSP_DIAGNOSTIC_WARNING : CS_LSP_DIAGNOSTIC_INFORMATION;
        report_text(run, row->start, row->end, severity, false, sv_from_cstr(id), str_view(&row->message));
        has_error |= row->severity == CS_SYNTAX_Error;
    }
    return has_error;
}

static void report_unused_hint(DiagnosticRun* run, const void* node, StrView name, bool parameter) {
    Str message = STR_INIT;
    cs_lsp_unused_hint_message(name, parameter, &message);
    report_node(run, node, CS_LSP_DIAGNOSTIC_HINT, true, parameter ? SV_LIT("IDE0060") : SV_LIT("IDE0051"),
                str_view(&message));
    str_free(&message);
}

static void report_binding(void* context, const CsLspLocalBindingView* binding, CsLspBindingLint lint) {
    const void* node = binding->declaration.name_token;
    StrView name = binding->name;
    uint16_t code = ERR_WRN_UnreferencedVar;
    switch (lint) {
        case CS_LSP_UNUSED_PARAMETER:
            report_unused_hint(context, node, name, true);
            return;
        case CS_LSP_UNUSED_ASSIGNED_VARIABLE: code = ERR_WRN_UnreferencedVarAssg; break;
        case CS_LSP_UNUSED_LOCAL_FUNCTION: code = ERR_WRN_UnreferencedLocalFunction; break;
        case CS_LSP_UNUSED_LABEL: code = ERR_WRN_UnreferencedLabel; name = SV_LIT(""); break;
        default: break;
    }
    report_code(context, node, CS_LSP_DIAGNOSTIC_WARNING, true, code, name);
}

static void report_unreachable(void* context, const void* node) {
    report_code(context, node, CS_LSP_DIAGNOSTIC_WARNING, true, ERR_WRN_UnreachableCode, SV_LIT(""));
}

static void report_statement(void* context, const void* node, CsLspStatementLint lint) {
    uint16_t code = ERR_WRN_PossibleMistakenNullStatement;
    if (lint == CS_LSP_SELF_ASSIGNMENT) code = ERR_WRN_AssignmentToSelf;
    if (lint == CS_LSP_SELF_COMPARISON) code = ERR_WRN_ComparisonToSelf;
    report_code(context, node, CS_LSP_DIAGNOSTIC_WARNING, false, code, SV_LIT(""));
}

static void report_member(void* context, const void* id, StrView name, CsLspUnusedMember kind) {
    if (kind == CS_LSP_UNUSED_METHOD) {
        report_unused_hint(context, id, name, false);
    } else {
        uint16_t code = kind == CS_LSP_UNUSED_FIELD_ASSIGNED ? ERR_WRN_UnreferencedFieldAssg : ERR_WRN_UnreferencedField;
        report_code(context, id, CS_LSP_DIAGNOSTIC_WARNING, true, code, name);
    }
}

static void report_using(void* context, const void* node, StrView name, bool duplicate) {
    if (duplicate) report_code(context, node, CS_LSP_DIAGNOSTIC_WARNING, false, ERR_WRN_DuplicateUsing, name);
    else report_code(context, node, CS_LSP_DIAGNOSTIC_HINT, true, ERR_HDN_UnusedUsingDirective, SV_LIT(""));
}

static const CsLspDiagnosticOps diagnostic_ops = {report_binding, report_statement};
static const CsLspMemberOps member_ops = {report_member};
static const CsLspUsingOps using_ops = {report_using};

void cs_lsp_run_diagnostics(const CsParsedTree* tree, CsLspDiagnosticRows* rows) {
    const CsLspFlowOps* flow = &flow_ops;
    DiagnosticRun run = {&tree->source.index, rows};
    // Lints wait until the file parses. Syntax errors preserve parser output order.
    if (report_parse_diagnostics(tree, &run)) return;

    const CsPositionedNode* root = tree->root;
    const CsGreenText source = {tree->source.text, tree->source.length};
    const CsGreenNode* green = tree->green_root;
    Str disabled = STR_INIT;
    cs_lsp_disabled_text(green, source, &disabled);
    CsLspBindings* bindings = cs_lsp_bindings_create();
    cs_lsp_analyze_tree(tree, bindings, NULL);
    check_bindings(flow, bindings, source, str_view(&disabled), &diagnostic_ops, &run);
    check_unreachable(flow, root, &run, bindings, report_unreachable);
    check_statements(flow, root, source, bindings, &diagnostic_ops, &run);
    cs_lsp_bindings_free(bindings);
    cs_lsp_check_members(flow, root, source, str_view(&disabled), &member_ops, &run);
    str_free(&disabled);
    cs_lsp_check_usings(flow, root, source, (green->flags & CS_GREEN_DIRECTIVES) != 0,
                        cs_lsp_tree_has_query(green), &using_ops, &run);
    CsLspPragmas* pragmas = cs_lsp_collect_pragmas(green, source, CS_FIELD_DisableOrRestoreKeyword, CS_FIELD_ErrorCodes);
    if (pragmas) filter_pragmas(rows, pragmas);
    cs_lsp_free_pragmas(pragmas);
    if (rows->len > 1) qsort(rows->items, rows->len, sizeof(*rows->items), compare_diagnostics);
}

typedef struct {
    Str* output;
    const char16_t* argument;
    size_t length;
} DiagnosticMessage;

static void message_text(void* context, const char* text, size_t length) {
    DiagnosticMessage* message = context;
    str_append_n(message->output, text, length);
}

static void message_argument(void* context, size_t index) {
    DiagnosticMessage* message = context;
    if (index == 0) cs_syntax_utf16_to_utf8(message->argument, message->length, append_utf8, message->output);
}

void cs_lsp_diagnostic_message(uint16_t code, StrView argument, Str* output) {
    char16_t* text = argument.len ? xcalloc(argument.len, sizeof(*text)) : NULL;
    size_t length = argument.len ? cs_syntax_utf8_to_utf16(argument.ptr, argument.len, text) : 0;
    DiagnosticMessage message = {output, text, length};
    const CsSyntaxDiagnosticSink sink = {message_text, message_argument};
    cs_syntax_format_error(code, argument.len ? 1 : 0, &sink, &message);
    free(text);
}

void cs_lsp_render_diagnostic(StrView path, int line, int column, int severity, StrView message, StrView code, Str* output) {
    const char* label = "info";
    switch (severity) {
    case CS_LSP_DIAGNOSTIC_ERROR: label = "error"; break;
    case CS_LSP_DIAGNOSTIC_WARNING: label = "warning"; break;
    case CS_LSP_DIAGNOSTIC_HINT: label = "hint"; break;
    default: break;
    }
    str_append(output, path);
    str_appendf(output, ":%d:%d: %s: ", line + 1, column + 1, label);
    str_append(output, message);
    str_append_cstr(output, " [");
    str_append(output, code);
    str_append_cstr(output, "]");
}

bool cs_lsp_diagnostic_fails(int severity) {
    return severity == CS_LSP_DIAGNOSTIC_ERROR || severity == CS_LSP_DIAGNOSTIC_WARNING;
}


void cs_lsp_unused_hint_message(StrView name, bool parameter, Str* output) {
    str_append_cstr(output, parameter ? "Remove unused parameter '" : "Private member '");
    str_append(output, name);
    str_append_cstr(output, parameter ? "'" : "' is unused");
}
