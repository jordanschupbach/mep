#include "vb_lsp_decls.h"

#include <stdlib.h>
#include <string.h>

static TSNode field(TSNode node, const char *name) {
    return ts_node_child_by_field_name(node, name, (uint32_t)strlen(name));
}

static bool node_is(TSNode node, const char *type) {
    return !ts_node_is_null(node) && strcmp(ts_node_type(node), type) == 0;
}

static TSNode child(TSNode node, const char *type) {
    uint32_t count = ts_node_named_child_count(node);
    for (uint32_t i = 0; i < count; i++) {
        TSNode item = ts_node_named_child(node, i);
        if (node_is(item, type)) return item;
    }
    return (TSNode){0};
}

static StrView node_text(const VbLspSource *source, TSNode node) {
    if (ts_node_is_null(node)) return SV_LIT("");
    StrView text = vb_lsp_source_text(source);
    uint32_t start = ts_node_start_byte(node), end = ts_node_end_byte(node);
    return end > start && end <= text.len ? sv_sub(text, start, end - start) : SV_LIT("");
}

static VbDeclRange range_of(TSNode node) {
    TSPoint a = ts_node_start_point(node), b = ts_node_end_point(node);
    return (VbDeclRange){(int)a.row, (int)a.column, (int)b.row, (int)b.column};
}

static Str collapse(StrView text) {
    Str out = STR_INIT;
    bool space = false;
    for (size_t i = 0; i < text.len; i++) {
        char c = text.ptr[i];
        if (c == '\t' || c == '\n' || c == '\r' || c == ' ') {
            space = out.len != 0;
            continue;
        }
        if (space && c != ')' && c != ',' && out.ptr[out.len - 1] != '(') str_push(&out, ' ');
        space = false;
        str_push(&out, c);
    }
    return out;
}

static Str as_type(const VbLspSource *source, TSNode node) {
    TSNode clause = child(node, "as_clause");
    if (ts_node_is_null(clause)) return (Str)STR_INIT;
    TSNode type = field(clause, "type");
    if (ts_node_is_null(type)) {
        TSNode init = child(clause, "new_expression");
        if (!ts_node_is_null(init)) type = field(init, "type");
    }
    return collapse(node_text(source, type));
}

static TSNode header_node(TSNode node) {
    uint32_t count = ts_node_child_count(node);
    for (uint32_t i = 0; i < count; i++) {
        TSNode item = ts_node_child(node, i);
        if (!node_is(item, "attribute_block") && !node_is(item, "comment")) return item;
    }
    return node;
}

static Str header(const VbLspSource *source, TSNode node) {
    TSPoint start = ts_node_start_point(header_node(node));
    size_t col = start.column;
    Str acc = STR_INIT;
    int depth = 0;
    size_t count = vb_lsp_source_line_count(source);
    for (size_t row = start.row; row < count && row - start.row < 8; row++) {
        StrView line = sv_tail(vb_lsp_source_line(source, row), col);
        col = 0;
        VbLexTokens tokens = ARRAY_INIT;
        vb_lex(line, &tokens);
        bool cont = false;
        size_t end = line.len;
        for (size_t i = 0; i < tokens.len; i++) {
            const VbLexToken *token = &tokens.items[i];
            if (token->kind == VB_LEX_COMMENT || token->kind == VB_LEX_CONTINUATION) {
                end = (size_t)token->col;
                cont = token->kind == VB_LEX_CONTINUATION;
                break;
            }
            if (token->kind != VB_LEX_OPERATOR || token->text.len != 1) continue;
            char op = token->text.ptr[0];
            if (op == '(' || op == '{') depth++;
            if (op == ')' || op == '}') depth--;
        }
        array_free(&tokens);
        str_append(&acc, sv_sub(line, 0, end));
        str_push(&acc, ' ');
        if (!cont && depth <= 0) break;
    }
    Str out = collapse(str_view(&acc));
    str_free(&acc);
    return out;
}

static StrView doc_line(const VbLspSource *source, size_t line) {
    return sv_trim(vb_lsp_source_line(source, line));
}

static Str doc_above(const VbLspSource *source, TSNode node) {
    size_t end = ts_node_start_point(node).row, start = end;
    while (start && sv_starts_with(doc_line(source, start - 1), SV_LIT("\x27\x27\x27"))) start--;
    Str out = STR_INIT;
    for (size_t row = start; row < end; row++) {
        StrView rest = sv_tail(doc_line(source, row), 3);
        if (rest.len && rest.ptr[0] == ' ') rest = sv_tail(rest, 1);
        str_append(&out, rest);
        str_push(&out, '\n');
    }
    return out;
}

static bool has_modifier(const VbLspSource *source, TSNode node, StrView word) {
    uint32_t count = ts_node_named_child_count(node);
    for (uint32_t i = 0; i < count; i++) {
        TSNode item = ts_node_named_child(node, i);
        if (node_is(item, "modifier") && vb_lex_iequals(node_text(source, item), word)) return true;
    }
    return false;
}

static void extract_params(const VbLspSource *source, TSNode node, VbDeclaration *decl) {
    TSNode list = field(node, "parameters");
    if (ts_node_is_null(list)) return;
    uint32_t count = ts_node_named_child_count(list);
    for (uint32_t i = 0; i < count; i++) {
        TSNode param = ts_node_named_child(list, i);
        if (!node_is(param, "parameter")) continue;
        VbDeclParam item = {str_from(node_text(source, field(param, "name"))),
                            collapse(node_text(source, field(param, "type"))),
                            collapse(node_text(source, param))};
        array_push(&decl->params, item);
    }
}

typedef struct WalkScope {
    StrView container;
    VbDeclKind kind;
    int parent, depth;
} WalkScope;

static Str qualify(StrView container, StrView name) {
    Str out = str_from(container);
    if (container.len) str_push(&out, '.');
    str_append(&out, name);
    return out;
}

static int push_decl(const VbLspSource *source, VbDeclarations *out, VbDeclaration decl,
                     TSNode node, TSNode name, WalkScope scope) {
    if (decl.name.len > 2 && decl.name.ptr[0] == '[' && decl.name.ptr[decl.name.len - 1] == ']')
        str_set(&decl.name, sv_sub(str_view(&decl.name), 1, decl.name.len - 2));
    decl.container = str_from(scope.container);
    decl.qualified = qualify(scope.container, str_view(&decl.name));
    decl.container_kind = scope.kind;
    decl.range = range_of(node);
    if (ts_node_is_null(name)) {
        TSPoint pos = ts_node_start_point(header_node(node));
        decl.selection = (VbDeclRange){(int)pos.row, (int)pos.column, (int)pos.row, (int)pos.column};
    } else {
        decl.selection = range_of(name);
    }
    decl.parent = scope.parent;
    decl.depth = scope.depth;
    if (!decl.doc.len) {
        str_free(&decl.doc);
        decl.doc = doc_above(source, node);
    }
    int index = (int)out->len;
    array_push(out, decl);
    return index;
}

static void walk_container(const VbLspSource *source, TSNode node, WalkScope scope, VbDeclarations *out);

static void extract_namespace(const VbLspSource *source, TSNode node, WalkScope scope, VbDeclarations *out) {
    TSNode name = field(node, "name"), body = field(node, "body");
    Str text = collapse(node_text(source, name));
    StrView nm = str_view(&text);
    if (nm.len >= 7 && vb_lex_iequals(sv_sub(nm, 0, 7), SV_LIT("Global."))) nm = sv_tail(nm, 7);
    if (vb_lex_iequals(nm, SV_LIT("Global"))) nm.len = 0;
    if (nm.len) {
        VbDeclaration decl = {0};
        decl.kind = VB_DECL_NAMESPACE;
        decl.name = str_from(nm);
        decl.signature = str_from_cstr("Namespace ");
        str_append(&decl.signature, nm);
        scope.parent = push_decl(source, out, decl, node, name, scope);
        scope.depth++;
        // Preserve the unescaped namespace spelling used for its children.
        Str qualified = qualify(scope.container, nm);
        scope.container = str_view(&qualified);
        scope.kind = VB_DECL_NAMESPACE;
        walk_container(source, body, scope, out);
        str_free(&qualified);
    } else {
        scope.kind = VB_DECL_NAMESPACE;
        walk_container(source, body, scope, out);
    }
    str_free(&text);
}

static void extract_type(const VbLspSource *source, TSNode node, WalkScope scope,
                         VbDeclarations *out, VbDeclKind kind) {
    TSNode name = field(node, "name"), body = field(node, "body");
    VbDeclaration decl = {0};
    decl.kind = kind;
    decl.name = str_from(node_text(source, name));
    decl.signature = header(source, node);
    decl.shared = true;
    if (kind == VB_DECL_ENUM) decl.type = as_type(source, node);
    if (!ts_node_is_null(body)) {
        uint32_t count = ts_node_named_child_count(body);
        for (uint32_t i = 0; i < count; i++) {
            TSNode base = ts_node_named_child(body, i);
            if (!node_is(base, "inherits_statement") && !node_is(base, "implements_statement")) continue;
            uint32_t names = ts_node_named_child_count(base);
            for (uint32_t j = 0; j < names; j++) {
                Str text = collapse(node_text(source, ts_node_named_child(base, j)));
                array_push(&decl.bases, text);
            }
        }
    }
    int index = push_decl(source, out, decl, node, name, scope);
    WalkScope nested = {str_view(&out->items[index].qualified), kind, index, scope.depth + 1};
    walk_container(source, body, nested, out);
}

static void extract_callable(const VbLspSource *source, TSNode node, WalkScope scope,
                             VbDeclarations *out, VbDeclKind kind) {
    TSNode name = field(node, "name");
    VbDeclaration decl = {0};
    decl.kind = kind;
    if (kind == VB_DECL_OPERATOR) {
        decl.name = str_from_cstr("Operator ");
        str_append(&decl.name, node_text(source, field(node, "operator")));
    } else if (kind != VB_DECL_PROPERTY && kind != VB_DECL_EVENT && ts_node_is_null(name)) {
        decl.name = str_from_cstr("New");
    } else {
        decl.name = str_from(node_text(source, name));
    }
    if (kind == VB_DECL_SUB && vb_lex_iequals(str_view(&decl.name), SV_LIT("New")))
        decl.kind = VB_DECL_CONSTRUCTOR;
    decl.signature = header(source, node);
    decl.type = as_type(source, node);
    extract_params(source, node, &decl);
    decl.shared = has_modifier(source, node, SV_LIT("Shared")) || scope.kind == VB_DECL_MODULE ||
                  kind == VB_DECL_DELEGATE;
    push_decl(source, out, decl, node, name, scope);
}

static void extract_fields(const VbLspSource *source, TSNode node, WalkScope scope, VbDeclarations *out) {
    uint32_t start = ts_node_start_byte(header_node(node)), first = ts_node_end_byte(node);
    uint32_t count = ts_node_named_child_count(node);
    for (uint32_t i = 0; i < count; i++) {
        TSNode item = ts_node_named_child(node, i);
        uint32_t offset = ts_node_start_byte(item);
        if (node_is(item, "variable_declarator") && offset < first) first = offset;
    }
    Str mods = first > start ? collapse(sv_sub(vb_lsp_source_text(source), start, first - start)) : (Str)STR_INIT;
    Str padded = str_from_cstr(" ");
    str_append(&padded, str_view(&mods));
    str_push(&padded, ' ');
    str_ascii_lower(&padded);
    bool is_const = sv_find(str_view(&padded), SV_LIT(" const "), 0) != SV_NPOS;
    str_free(&padded);
    bool shared = has_modifier(source, node, SV_LIT("Shared")) || is_const || scope.kind == VB_DECL_MODULE;
    Str doc = doc_above(source, node);
    for (uint32_t i = 0; i < count; i++) {
        TSNode item = ts_node_named_child(node, i);
        if (!node_is(item, "variable_declarator")) continue;
        TSNode name = field(item, "name");
        VbDeclaration decl = {0};
        decl.kind = is_const ? VB_DECL_CONST : VB_DECL_FIELD;
        decl.name = str_from(node_text(source, name));
        Str signature = str_from(str_view(&mods));
        str_push(&signature, ' ');
        str_append(&signature, node_text(source, item));
        decl.signature = collapse(str_view(&signature));
        str_free(&signature);
        decl.type = as_type(source, item);
        if (!decl.type.len) {
            TSNode value = field(item, "value");
            if (node_is(value, "new_expression")) decl.type = collapse(node_text(source, field(value, "type")));
        }
        decl.shared = shared;
        decl.doc = str_from(str_view(&doc));
        push_decl(source, out, decl, node, name, scope);
    }
    str_free(&mods);
    str_free(&doc);
}

static void extract_member(const VbLspSource *source, TSNode node, WalkScope scope, VbDeclarations *out) {
    static const struct { const char *node; VbDeclKind kind; } types[] = {
        {"class_block", VB_DECL_CLASS}, {"structure_block", VB_DECL_STRUCTURE}, {"module_block", VB_DECL_MODULE},
        {"interface_block", VB_DECL_INTERFACE}, {"enum_block", VB_DECL_ENUM}
    };
    static const struct { const char *node; VbDeclKind kind; } callables[] = {
        {"method_block", VB_DECL_SUB}, {"method_declaration", VB_DECL_SUB}, {"declare_statement", VB_DECL_DECLARE},
        {"delegate_declaration", VB_DECL_DELEGATE}, {"operator_block", VB_DECL_OPERATOR},
        {"property_block", VB_DECL_PROPERTY}, {"property_declaration", VB_DECL_PROPERTY},
        {"event_declaration", VB_DECL_EVENT}, {"event_block", VB_DECL_EVENT}
    };
    const char *type = ts_node_type(node);
    if (strcmp(type, "namespace_body") == 0 || strcmp(type, "type_body") == 0 ||
        strcmp(type, "interface_body") == 0 || strcmp(type, "enum_body") == 0 || strcmp(type, "ERROR") == 0) {
        walk_container(source, node, scope, out);
    } else if (strcmp(type, "namespace_block") == 0) {
        extract_namespace(source, node, scope, out);
    } else if (strcmp(type, "enum_member") == 0) {
        TSNode name = field(node, "name");
        VbDeclaration decl = {0};
        decl.kind = VB_DECL_ENUM_MEMBER;
        decl.name = str_from(node_text(source, name));
        decl.signature = collapse(node_text(source, node));
        decl.shared = true;
        if (scope.parent >= 0) decl.type = str_from(str_view(&out->items[scope.parent].name));
        push_decl(source, out, decl, node, name, scope);
    } else if (strcmp(type, "field_declaration") == 0) {
        extract_fields(source, node, scope, out);
    } else {
        for (size_t i = 0; i < sizeof(types) / sizeof(types[0]); i++) {
            if (strcmp(type, types[i].node) != 0) continue;
            extract_type(source, node, scope, out, types[i].kind);
            return;
        }
        for (size_t i = 0; i < sizeof(callables) / sizeof(callables[0]); i++) {
            if (strcmp(type, callables[i].node) != 0) continue;
            VbDeclKind kind = callables[i].kind;
            if (kind == VB_DECL_SUB && vb_lex_iequals(node_text(source, field(node, "kind")), SV_LIT("Function")))
                kind = VB_DECL_FUNCTION;
            extract_callable(source, node, scope, out, kind);
            return;
        }
    }
}

static void walk_container(const VbLspSource *source, TSNode node, WalkScope scope, VbDeclarations *out) {
    if (ts_node_is_null(node)) return;
    uint32_t count = ts_node_named_child_count(node);
    for (uint32_t i = 0; i < count; i++) extract_member(source, ts_node_named_child(node, i), scope, out);
}

VbDeclarations vb_lsp_extract_declarations(const VbLspSource *source) {
    VbDeclarations out = ARRAY_INIT;
    const TSTree *tree = vb_lsp_source_tree(source);
    WalkScope scope = {SV_LIT(""), VB_DECL_NAMESPACE, -1, 0};
    if (tree) walk_container(source, ts_tree_root_node(tree), scope, &out);
    return out;
}

void vb_lsp_declarations_free(VbDeclarations *decls) {
    for (size_t i = 0; i < decls->len; i++) {
        VbDeclaration *decl = &decls->items[i];
        str_free(&decl->name);
        str_free(&decl->qualified);
        str_free(&decl->container);
        str_free(&decl->signature);
        str_free(&decl->type);
        str_free(&decl->doc);
        strlist_free(&decl->bases);
        for (size_t j = 0; j < decl->params.len; j++) {
            VbDeclParam *param = &decl->params.items[j];
            str_free(&param->name);
            str_free(&param->type);
            str_free(&param->text);
        }
        array_free(&decl->params);
    }
    array_free(decls);
}
