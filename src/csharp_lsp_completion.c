#include "csharp_lsp_completion.h"

#include "base/array.h"
#include "base/map.h"
#include "base/mem.h"
#include "csharp_syntax_metadata.h"
#include "csharp_lsp_symbols.h"
#include "csharp_syntax_text.h"

#include <ctype.h>

#define K(name) CS_SYNTAX_KIND_##name

struct CsLspCompletion {
    Str prefix;
    int start;
    StrMap seen;
    ARRAY(CsLspCompletionRow) rows;
};

static CsLspCompletion* cs_lsp_completion_create(StrView line, int column) {
    CsLspCompletion* completion = xcalloc(1, sizeof(*completion));
    strmap_init(&completion->seen, sizeof(bool));
    size_t end = column > 0 ? (size_t)column : 0;
    if (end > line.len) end = line.len;
    size_t start = end;
    while (start > 0) {
        unsigned char ch = (unsigned char)line.ptr[start - 1];
        if (!isalnum(ch) && ch != '_' && ch < 0x80) break;
        --start;
    }
    completion->start = (int)start;
    for (size_t i = start; i < end; ++i) {
        str_push(&completion->prefix, (char)tolower((unsigned char)line.ptr[i]));
    }
    return completion;
}

void cs_lsp_completion_free(CsLspCompletion* completion) {
    if (!completion) return;
    for (size_t i = 0; i < completion->rows.len; ++i) {
        CsLspCompletionRow* row = &completion->rows.items[i];
        str_free(&row->label);
        str_free(&row->detail);
        str_free(&row->documentation);
        str_free(&row->sort);
    }
    array_free(&completion->rows);
    strmap_free(&completion->seen);
    str_free(&completion->prefix);
    free(completion);
}

int cs_lsp_completion_start(const CsLspCompletion* completion) {
    return completion->start;
}

static bool prefix_matches(StrView label, StrView prefix) {
    if (label.len < prefix.len) return false;
    for (size_t i = 0; i < prefix.len; ++i) {
        if (tolower((unsigned char)label.ptr[i]) != (unsigned char)prefix.ptr[i]) return false;
    }
    return true;
}

static void cs_lsp_completion_add(CsLspCompletion* completion, StrView label, int kind, StrView detail,
                           StrView documentation, StrView sort_prefix) {
    if (!label.len || !prefix_matches(label, str_view(&completion->prefix))) return;
    bool added;
    strmap_put(&completion->seen, label, &added);
    if (!added) return;
    CsLspCompletionRow row = {
        .label = str_from(label), .detail = str_from(detail), .documentation = str_from(documentation),
        .sort = str_from(sort_prefix), .kind = kind,
    };
    str_append(&row.sort, label);
    array_push(&completion->rows, row);
}

static void add_keyword(CsLspCompletion* completion, StrView name) {
    cs_lsp_completion_add(completion, name, 14, SV_LIT(""), SV_LIT(""), SV_LIT("5"));
}

static void append_keyword_text(void* context, const char* bytes, size_t count) {
    str_append(context, sv_make(bytes, count));
}

static void add_reserved_keyword(void* context, CsSyntaxKind kind) {
    CsFactText text = cs_fact_kind_text(kind);
    Str name = STR_INIT;
    cs_syntax_utf16_to_utf8(text.data, text.length, append_keyword_text, &name);
    add_keyword(context, str_view(&name));
    str_free(&name);
}

static void cs_lsp_completion_keywords(CsLspCompletion* completion) {
    static const char* const contextual[] = {
        "var", "async", "await", "dynamic", "nameof", "record", "init", "required", "get", "set",
        "value", "when", "where", "yield", "partial", "global", "file", "with", "and", "or",
        "not", "managed", "unmanaged", "notnull", "scoped", "field",
    };
    cs_fact_get_reserved_keyword_kinds(add_reserved_keyword, completion);
    for (size_t i = 0; i < sizeof(contextual) / sizeof(contextual[0]); ++i)
        add_keyword(completion, sv_from_cstr(contextual[i]));
}

static const void* cs_lsp_completion_previous_token(const CsTreeReadOps* ops, const void* token, int position) {
    while (token) {
        CsTreeNodeView view = ops->view(token);
        if ((view.green->flags & CS_GREEN_NOT_MISSING) &&
            view.position + cs_green_trivia_width(view.green, false) < position)
            return token;
        token = cs_tree_step_token(ops, token, -1);
    }
    return NULL;
}

void cs_lsp_completion_type(CsLspCompletion* completion, CsLspCompletionType context,
                            StrView display, StrView kind, StrView detail, StrView documentation) {
    size_t length = 0;
    while (length < display.len && display.ptr[length] != '<') ++length;
    if (context == CS_LSP_COMPLETION_NESTED_TYPE) {
        detail = SV_LIT("");
        documentation = SV_LIT("");
    }
    StrView sort = context == CS_LSP_COMPLETION_VISIBLE_TYPE ? SV_LIT("3") : SV_LIT("1");
    cs_lsp_completion_add(completion, sv_sub(display, 0, length), cs_lsp_completion_kind(kind),
                          detail, documentation, sort);
}

void cs_lsp_completion_namespace(CsLspCompletion* completion, StrView parent, StrView name) {
    Str detail = str_from(SV_LIT("namespace "));
    if (parent.len) {
        str_append(&detail, parent);
        str_append_cstr(&detail, ".");
    }
    str_append(&detail, name);
    cs_lsp_completion_add(completion, name, 9, str_view(&detail), SV_LIT(""),
                          parent.len ? SV_LIT("1") : SV_LIT("4"));
    str_free(&detail);
}

static bool cs_lsp_completion_local_visible(int position, int start, int end, int declaration,
                                     bool local_function) {
    return position >= start && position <= end && (local_function || declaration < position);
}

static void cs_lsp_completion_local(CsLspCompletion* completion, StrView name, StrView kind, StrView type,
                             bool local_function) {
    Str detail = str_from(SV_LIT("("));
    str_append(&detail, kind);
    str_append_cstr(&detail, ") ");
    str_append(&detail, type);
    str_append_cstr(&detail, " ");
    str_append(&detail, name);
    cs_lsp_completion_add(completion, name, local_function ? 3 : 6, str_view(&detail), SV_LIT(""), SV_LIT("0"));
    str_free(&detail);
}

size_t cs_lsp_completion_count(const CsLspCompletion* completion) {
    return completion->rows.len;
}

const CsLspCompletionRow* cs_lsp_completion_at(const CsLspCompletion* completion, size_t index) {
    return &completion->rows.items[index];
}

int cs_lsp_completion_kind(StrView name) {
    // LSP CompletionItemKind wire values.
    static const struct {
        const char* name;
        int kind;
    } kinds[] = {
        {"method", 2}, {"constructor", 4}, {"field", 5}, {"interface", 8}, {"property", 10}, {"indexer", 10},
        {"enum", 13}, {"enum member", 20}, {"const", 21}, {"struct", 22}, {"record struct", 22}, {"event", 23}
    };
    for (size_t i = 0; i < sizeof(kinds) / sizeof(kinds[0]); ++i) {
        if (sv_eq_cstr(name, kinds[i].name)) return kinds[i].kind;
    }
    return 7;  // Class.
}

static bool inside_comment(const CsGreenNode* node, int start, int position) {
    int end = start + node->full_width;
    if (node->kind == K(SingleLineCommentTrivia)) ++end;
    return position > start && position < end &&
           (node->kind == K(SingleLineCommentTrivia) || node->kind == K(MultiLineCommentTrivia) ||
            node->kind == K(SingleLineDocumentationCommentTrivia));
}

static bool cs_lsp_completion_suppressed(const CsGreenNode* token, int full_start, int position) {
    if (!token) return false;
    const CsGreenNode* leading = token->leading;
    if (leading && leading->type == CS_GREEN_LIST) {
        int start = full_start;
        for (int i = 0; i < leading->slot_count; ++i) {
            const CsGreenNode* trivia = leading->slots[i];
            if (inside_comment(trivia, start, position)) return true;
            start += trivia->full_width;
        }
    } else if (leading && inside_comment(leading, full_start, position)) {
        return true;
    }
    int start = full_start + (leading ? leading->full_width : 0);
    int end = start + (int)token->text.size;
    return start < position && position < end &&
           (token->kind == K(StringLiteralToken) || token->kind == K(CharacterLiteralToken) ||
            token->kind == K(InterpolatedStringTextToken));
}

void cs_lsp_completion_members(CsLspCompletion* completion, size_t count, const void* context,
                               StrView (*name)(const void*, size_t),
                               CsLspMemberDisplay (*view)(const void*, size_t)) {
    StrMap overloads;
    strmap_init(&overloads, sizeof(size_t));
    for (size_t i = 0; i < count; ++i) {
        size_t* matches = strmap_put(&overloads, name(context, i), NULL);
        ++*matches;
    }

    Str detail = STR_INIT;
    for (size_t i = 0; i < count; ++i) {
        CsLspMemberDisplay member = view(context, i);
        if (sv_eq_cstr(member.kind, "constructor") || sv_eq_cstr(member.kind, "indexer")) continue;
        if (!prefix_matches(member.name, str_view(&completion->prefix)) || strmap_has(&completion->seen, member.name)) continue;
        const size_t* matches = strmap_get(&overloads, member.name);
        StrView description = member.detail;
        if (matches && *matches > 1) {
            str_truncate(&detail, 0);
            str_append(&detail, member.detail);
            str_appendf(&detail, " (+%zu overload%s)", *matches - 1, *matches > 2 ? "s" : "");
            description = str_view(&detail);
        }
        cs_lsp_completion_add(completion, member.name, cs_lsp_completion_kind(member.kind), description,
                              member.documentation, member.extension ? SV_LIT("2") : SV_LIT("1"));
    }
    str_free(&detail);
    strmap_free(&overloads);
}

static void append_documentation(Str* output, StrView documentation) {
    if (!documentation.len) return;
    str_append_cstr(output, "\n\n");
    str_append(output, documentation);
}

void cs_lsp_hover_block(StrView code, StrView documentation, Str* output) {
    str_append_cstr(output, "```csharp\n");
    str_append(output, code);
    str_append_cstr(output, "\n```");
    append_documentation(output, documentation);
}

void cs_lsp_hover_type(StrView signature, StrView full_name, StrView documentation, bool bcl, Str* output) {
    cs_lsp_hover_block(signature.len ? signature : full_name, SV_LIT(""), output);
    if (bcl) {
        str_append_cstr(output, "\n\n`");
        str_append(output, full_name);
        str_append_cstr(output, "`");
    }
    append_documentation(output, documentation);
}

void cs_lsp_hover_members(size_t count, const void* context, StrView (*display)(const void*, size_t),
                          StrView (*documentation)(const void*, size_t), Str* output) {
    Str code = STR_INIT;
    size_t shown = count < 8 ? count : 8;
    for (size_t i = 0; i < shown; ++i) {
        if (code.len) str_append_cstr(&code, "\n");
        str_append(&code, display(context, i));
    }
    if (count > shown) str_appendf(&code, "\n// +%zu more overloads", count - shown);
    StrView doc = SV_LIT("");
    for (size_t i = 0; i < count; ++i) {
        doc = documentation(context, i);
        if (doc.len) break;
    }
    cs_lsp_hover_block(str_view(&code), doc, output);
    str_free(&code);
}

static const CsPositionedNode* receiver_field(const CsPositionedNode* node, unsigned field) {
    CsTreeFieldRange range = cs_tree_field_range(node->green, field, node->children.count);
    return range.count ? node->children.items[range.first] : NULL;
}

typedef struct {
    const CsPositionedNode* receiver;
    bool matched;
} CsLspReceiver;

static CsLspReceiver conditional_receiver(const CsPositionedNode* binding) {
    if (!binding || binding->green->kind != K(MemberBindingExpression)) return (CsLspReceiver){0};
    for (const CsPositionedNode* node = binding; node;) {
        if (node->green->kind == K(ConditionalAccessExpression))
            return (CsLspReceiver){receiver_field(node, CS_FIELD_Expression), true};
        if (node->parent) node = node->parent;
        else node = node->parent_trivia ? node->parent_trivia->token : NULL;
    }
    return (CsLspReceiver){NULL, true};
}

static CsLspReceiver cs_lsp_completion_receiver(const CsPositionedNode* token) {
    if (!token) return (CsLspReceiver){0};
    CsSyntaxKind kind = token->green->kind;
    if (kind != K(DotToken) && kind != K(QuestionToken) && kind != K(MinusGreaterThanToken))
        return (CsLspReceiver){0};
    const CsPositionedNode* parent = token->parent;
    if (!parent) return (CsLspReceiver){NULL, true};
    switch (parent->green->kind) {
        case K(SimpleMemberAccessExpression):
        case K(PointerMemberAccessExpression):
            return (CsLspReceiver){receiver_field(parent, CS_FIELD_Expression), true};
        case K(QualifiedName):
            return (CsLspReceiver){receiver_field(parent, CS_FIELD_Left), true};
        default:
            return (CsLspReceiver){conditional_receiver(parent).receiver, true};
    }
}

static CsLspReceiver qualified_receiver(const CsPositionedNode* access, const CsPositionedNode* name) {
    if (!access) return (CsLspReceiver){0};
    unsigned kind = access->green->kind;
    if (kind != K(SimpleMemberAccessExpression) && kind != K(QualifiedName)) return (CsLspReceiver){0};
    if (receiver_field(access, CS_FIELD_Name) != name && receiver_field(access, CS_FIELD_Right) != name)
        return (CsLspReceiver){0};
    const CsPositionedNode* receiver = receiver_field(access, CS_FIELD_Expression);
    if (!receiver) receiver = receiver_field(access, CS_FIELD_Left);
    return (CsLspReceiver){receiver, true};
}

typedef enum {
    CS_LSP_NAME_NONE,
    CS_LSP_NAME_DECLARATION,
    CS_LSP_NAME_QUALIFIED,
    CS_LSP_NAME_CONDITIONAL,
    CS_LSP_NAME_ORDINARY,
} CsLspNameKind;

typedef struct {
    CsLspNameKind kind;
    const CsPositionedNode* declaration;
    const CsPositionedNode* name;
    const CsPositionedNode* context;
    const CsPositionedNode* receiver;
    bool attribute;
} CsLspNameSite;

static CsLspNameSite name_site(const CsPositionedNode* token) {
    const CsPositionedNode* name = token ? token->parent : NULL;
    if (!name) return (CsLspNameSite){0};
    if (cs_lsp_declaration_name(&cs_lsp_symbol_ops, name) == token)
        return (CsLspNameSite){.kind = CS_LSP_NAME_DECLARATION, .declaration = name};
    const CsPositionedNode* parent = name->parent;
    const CsPositionedNode* grandparent = parent ? parent->parent : NULL;
    if (name->green->kind == K(VariableDeclarator) && grandparent &&
        (grandparent->green->kind == K(FieldDeclaration) || grandparent->green->kind == K(EventFieldDeclaration)))
        return (CsLspNameSite){.kind = CS_LSP_NAME_DECLARATION, .declaration = grandparent};

    CsLspReceiver receiver = qualified_receiver(parent, name);
    if (receiver.matched)
        return (CsLspNameSite){.kind = CS_LSP_NAME_QUALIFIED, .name = name, .context = parent,
                               .receiver = receiver.receiver};
    receiver = conditional_receiver(parent);
    if (receiver.matched)
        return (CsLspNameSite){.kind = CS_LSP_NAME_CONDITIONAL, .name = name, .context = parent,
                               .receiver = receiver.receiver};
    return (CsLspNameSite){.kind = CS_LSP_NAME_ORDINARY, .name = name,
                           .attribute = parent && parent->green->kind == K(Attribute)};
}

const CsPositionedNode* cs_lsp_resolve_name_site(const CsPositionedNode* token, CsGreenText source,
                                                const CsLspNameResolveOps* ops, void* context, Str* namespace_name) {
    CsLspNameSite site = name_site(token);
    if (site.kind == CS_LSP_NAME_NONE) return NULL;
    if (site.kind == CS_LSP_NAME_DECLARATION) return site.declaration;
    Str name = STR_INIT;
    Str text = STR_INIT;
    cs_lsp_doc_token_value(token->green, &name);
    StrView value = str_view(&name);

    if (site.kind == CS_LSP_NAME_QUALIFIED) {
        CsLspNameReceiver receiver = ops->receiver(context, site.receiver);
        if (receiver.namespace_name.len) {
            str_append(&text, receiver.namespace_name);
            str_append_cstr(&text, ".");
            const size_t prefix = text.len;
            cs_lsp_doc_source_text(source, site.name, &text);
            if (!ops->resolve_type(context, site.context, str_view(&text))) {
                str_truncate(&text, prefix);
                str_append(&text, value);
                if (ops->namespace_exists(context, str_view(&text))) str_append(namespace_name, str_view(&text));
            }
        } else if (!ops->members(context, site.context, value, true) && receiver.is_static) {
            cs_lsp_doc_source_text(source, site.context, &text);
            ops->resolve_type(context, site.context, str_view(&text));
        }
    } else if (site.kind == CS_LSP_NAME_CONDITIONAL) {
        if (site.receiver) {
            ops->receiver(context, site.receiver);
            ops->members(context, site.context, value, true);
        }
    } else if (!ops->members(context, site.name, value, false)) {
        cs_lsp_doc_source_text(source, site.name, &text);
        bool found = ops->resolve_type(context, site.name, str_view(&text));
        if (!found && site.attribute) {
            str_append_cstr(&text, "Attribute");
            found = ops->resolve_type(context, site.name, str_view(&text));
        }
        if (!found && ops->namespace_exists(context, value)) str_append(namespace_name, value);
    }

    str_free(&text);
    str_free(&name);
    return NULL;
}

const char* cs_lsp_local_kind_name(CsLspLocalKind kind) {
    switch (kind) {
        case CS_LSP_LOCAL_PARAMETER: return "parameter";
        case CS_LSP_LOCAL_RANGE_VARIABLE: return "range variable";
        case CS_LSP_LOCAL_LOCAL_FUNCTION: return "local function";
        case CS_LSP_LOCAL_LABEL: return "label";
        default: return "local variable";
    }
}

static void hover_local(CsGreenText source, int symbol, CsLspLocalBindingView binding,
                        const CsLspHoverOps* ops, void* context, Str* output) {
    CsLspLocalKind kind = binding.declaration.kind;
    Str text = STR_INIT;
    Str documentation = STR_INIT;
    str_append_cstr(&text, "(");
    str_append_cstr(&text, cs_lsp_local_kind_name(kind));
    str_append_cstr(&text, ") ");
    if (kind != CS_LSP_LOCAL_LABEL) {
        ops->local_type(context, symbol, &text);
        if (kind != CS_LSP_LOCAL_LOCAL_FUNCTION) str_append_cstr(&text, " ");
    }
    if (kind == CS_LSP_LOCAL_LOCAL_FUNCTION)
        cs_lsp_doc_summary(&cs_lsp_documentation_ops, source, binding.declaration.declaration, &documentation);
    else
        str_append(&text, binding.name);
    cs_lsp_hover_block(str_view(&text), str_view(&documentation), output);
    str_free(&documentation);
    str_free(&text);
}

bool cs_lsp_hover_at(const CsParsedTree* tree, const CsPositionedNode* token, const CsLspBindings* bindings,
                     const CsLspHoverOps* ops, void* context, CsSourceRange* range, Str* output) {
    if (!token || !(token->green->flags & CS_GREEN_NOT_MISSING)) return false;
    const CsGreenNode* green = token->green;
    *range = cs_tree_positioned_range(&tree->source.index, token);

    if (cs_fact_is_predefined_type(green->kind)) return ops->predefined(context, token, output);
    if (green->kind != K(IdentifierToken)) return false;

    CsGreenText source = {tree->source.text, tree->source.length};
    int symbol = cs_lsp_binding_find(bindings, token);
    if (symbol >= 0) {
        hover_local(source, symbol, cs_lsp_binding_at(bindings, (size_t)symbol), ops, context, output);
        return true;
    }

    CsLspHoverTarget target = ops->target(context, token);
    if (target.declaration) {
        Str signature = STR_INIT;
        Str documentation = STR_INIT;
        cs_lsp_declaration_signature(&cs_lsp_symbol_ops, source, target.declaration, &signature);
        cs_lsp_doc_summary(&cs_lsp_documentation_ops, source, target.declaration, &documentation);
        cs_lsp_hover_block(str_view(&signature), str_view(&documentation), output);
        str_free(&signature);
        str_free(&documentation);
    } else if (target.members) {
        ops->render_members(context, output);
    } else if (target.has_type) {
        ops->render_type(context, output);
    } else if (target.namespace_name.len) {
        Str qualified = str_from(SV_LIT("namespace "));
        str_append(&qualified, target.namespace_name);
        cs_lsp_hover_block(str_view(&qualified), SV_LIT(""), output);
        str_free(&qualified);
    } else {
        return false;
    }
    return true;
}

bool cs_lsp_definition_at(const CsParsedTree* tree, const CsPositionedNode* token, const CsLspBindings* bindings,
                           const CsLspDefinitionOps* ops, void* context, CsLspDefinitionTarget* result) {
    if (!token || token->green->kind != K(IdentifierToken)) return false;
    int symbol = cs_lsp_binding_find(bindings, token);
    if (symbol >= 0) {
        CsLspBindingDecl declaration = cs_lsp_binding_at(bindings, (size_t)symbol).declaration;
        *result = (CsLspDefinitionTarget){SV_LIT(""), cs_tree_positioned_range(&tree->source.index, declaration.name_token)};
        return true;
    }
    CsLspHoverTarget target = ops->target(context, token);
    if (target.declaration) {
        *result = (CsLspDefinitionTarget){SV_LIT(""), cs_tree_positioned_range(&tree->source.index, token)};
        return true;
    }
    for (size_t i = 0; i < target.members; ++i) {
        if (ops->source_member(context, i, result)) return true;
    }
    return target.has_type && ops->source_type(context, result);
}

static const CsPositionedNode* token_before_offset(const CsParsedTree* tree, int position) {
    return cs_tree_find_token(&cs_tree_token_reader, tree->tokens.data, tree->tokens.count,
                              position > 0 ? position - 1 : 0, false);
}

static void complete_locals(CsLspCompletion* completion, const CsLspBindings* bindings, int position,
                            const CsLspCompletionOps* ops, void* context) {
    Str type = STR_INIT;
    const size_t count = cs_lsp_binding_count(bindings);
    for (size_t i = 0; i < count; ++i) {
        CsLspLocalBindingView binding = cs_lsp_binding_at(bindings, i);
        const CsLspBindingDecl decl = binding.declaration;
        if (decl.kind == CS_LSP_LOCAL_LABEL || !decl.scope) continue;
        const CsPositionedNode* scope = decl.scope;
        const CsPositionedNode* token = decl.name_token;
        bool function = decl.kind == CS_LSP_LOCAL_LOCAL_FUNCTION;
        int declaration = function ? 0 : token->position + cs_green_trivia_width(token->green, false);
        if (!cs_lsp_completion_local_visible(position, scope->position, scope->position + scope->green->full_width,
                                             declaration, function)) continue;
        str_clear(&type);
        ops->local_type(context, (int)i, &type);
        cs_lsp_completion_local(completion, binding.name, sv_from_cstr(cs_lsp_local_kind_name(decl.kind)),
                                str_view(&type), function);
    }
    str_free(&type);
}

CsLspCompletion* cs_lsp_completions_at(const CsParsedTree* tree, const CsLspBindings* bindings, StrView line_text,
                                      int line, int column, const CsLspCompletionOps* ops, void* context) {
    const int position = cs_source_offset_of(&tree->source.index, line, column);
    const CsPositionedNode* token = cs_tree_find_token(&cs_tree_token_reader, tree->tokens.data, tree->tokens.count,
                                                      position, false);
    if (token && cs_lsp_completion_suppressed(token->green, token->position, position)) return NULL;

    CsLspCompletion* completion = cs_lsp_completion_create(line_text, column);
    int start = cs_source_offset_of(&tree->source.index, line, completion->start);
    const void* previous = cs_lsp_completion_previous_token(&cs_tree_node_reader, token_before_offset(tree, start), start);
    CsLspReceiver access = cs_lsp_completion_receiver(previous);
    if (access.matched) {
        if (!access.receiver) return completion;
        CsLspCompletionReceiver receiver = ops->receiver(context, access.receiver);
        if (receiver.namespace_name.len) {
            ops->namespaces(context, completion, receiver.namespace_name);
            ops->types(context, completion, NULL, receiver.namespace_name, CS_LSP_COMPLETION_NAMESPACE_TYPE);
        } else if (receiver.known) {
            ops->members(context, completion, access.receiver, true);
            if (receiver.is_static)
                ops->types(context, completion, NULL, receiver.static_type_name, CS_LSP_COMPLETION_NESTED_TYPE);
        }
        return completion;
    }

    const CsPositionedNode* before = token_before_offset(tree, position);
    complete_locals(completion, bindings, position, ops, context);
    if (before) ops->members(context, completion, before, false);
    ops->types(context, completion, before ? before : tree->root, SV_LIT(""), CS_LSP_COMPLETION_VISIBLE_TYPE);
    ops->namespaces(context, completion, SV_LIT(""));
    cs_lsp_completion_keywords(completion);
    return completion;
}
