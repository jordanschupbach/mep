#include "perl_lsp_target.h"

#include <ctype.h>
#include <string.h>

#include "tree_sitter/api.h"

static bool ident_char(unsigned char c) { return isalnum(c) || c == '_' || c >= 0x80; }

static StrView node_text(TSNode node, StrView source) {
    const uint32_t start = ts_node_start_byte(node), end = ts_node_end_byte(node);
    return end > start && end <= source.len ? sv_sub(source, start, end - start) : SV_LIT("");
}

static const char *node_type(TSNode node) {
    return ts_node_is_null(node) ? "" : ts_node_type(node);
}

void perl_lsp_node_at(const TSTree *tree, StrView row, int line, int column, TSNode *node) {
    *node = (TSNode){0};
    if (!tree || line < 0) return;
    size_t col = column > 0 ? (size_t)column : 0;
    if (col && col <= row.len && (col == row.len || !ident_char((unsigned char)row.ptr[col])) &&
        ident_char((unsigned char)row.ptr[col - 1])) {
        --col;
    }
    const TSPoint point = {(uint32_t)line, (uint32_t)col};
    *node = ts_node_named_descendant_for_point_range(ts_tree_root_node(tree), point, point);
}

static char variable_sigil(TSNode name) {
    const TSNode var = ts_node_parent(name);
    const char *type = node_type(var);
    if (!strcmp(type, "scalar")) return '$';
    if (!strcmp(type, "array") || !strcmp(type, "arraylen")) return '@';
    if (!strcmp(type, "hash") || !strcmp(type, "keyval_container_variable")) return '%';
    if (!strcmp(type, "container_variable") || !strcmp(type, "slice_container_variable")) {
        return strstr(node_type(ts_node_parent(var)), "hash") ? '%' : '@';
    }
    return 0;
}

static bool variable_matches(TSNode node, StrView source, StrView key) {
    return key.len && key.ptr[0] == variable_sigil(node) && sv_eq(sv_tail(key, 1), node_text(node, source));
}

Str perl_lsp_variable_key(TSNode node, StrView source) {
    Str key = STR_INIT;
    const char sigil = variable_sigil(node);
    if (sigil) {
        str_push(&key, sigil);
        str_append(&key, node_text(node, source));
    }
    return key;
}

PerlLspTarget perl_lsp_target(const PerlLspTypeContext *ctx, TSNode node, StrView source, int line) {
    PerlLspTarget target = {0};
    if (ts_node_is_null(node)) return target;
    const char *type = ts_node_type(node);
    const TSNode parent = ts_node_parent(node);
    const char *parent_type = node_type(parent);
    const StrView name = node_text(node, source);
    if (!strcmp(type, "method") && !strcmp(parent_type, "method_call_expression")) {
        target.kind = PERL_TARGET_METHOD;
        const TSNode invocant = ts_node_child_by_field_name(parent, "invocant", 8);
        if (!ts_node_is_null(invocant)) {
            const StrView text = node_text(invocant, source);
            target.receiver_is_class = !strcmp(node_type(invocant), "bareword") && perl_lsp_package_name(text);
            target.receiver = target.receiver_is_class ? str_from(text) : perl_lsp_expression_type(ctx, text, line);
        }
    } else if (!strcmp(type, "function")) {
        target.kind = PERL_TARGET_FUNCTION;
    } else if (!strcmp(type, "package")) {
        target.kind = PERL_TARGET_PACKAGE;
    } else if (!strcmp(type, "varname")) {
        target.name = perl_lsp_variable_key(node, source);
        target.kind = target.name.len ? PERL_TARGET_VARIABLE : PERL_TARGET_NONE;
        return target;
    } else if (!strcmp(type, "bareword")) {
        if (!strcmp(parent_type, "subroutine_declaration_statement") ||
            !strcmp(parent_type, "method_declaration_statement")) {
            target.kind = PERL_TARGET_DECLARATION;
        } else if (!strcmp(parent_type, "method_call_expression") || !strcmp(parent_type, "require_expression") ||
                   perl_lsp_known_package(ctx->files, ctx->file_count, name)) {
            target.kind = PERL_TARGET_PACKAGE;
        } else {
            target.kind = PERL_TARGET_FUNCTION;
        }
    } else {
        return target;
    }
    target.name = str_from(name);
    return target;
}

static PerlLspDeclRefs resolve_method(const PerlLspTypeContext *ctx, StrView name, StrView receiver, bool class_name) {
    if (sv_starts_with(name, SV_LIT("SUPER::"))) {
        PerlLspDeclRefs found = ARRAY_INIT;
        StrList bases = perl_lsp_bases(ctx->files, ctx->file_count, ctx->package);
        const StrView member = sv_tail(name, 7);
        for (size_t i = 0; i < bases.len; ++i) {
            found = perl_lsp_members(ctx->files, ctx->file_count, str_view(&bases.items[i]), &member);
            if (found.len) break;
            array_free(&found);
        }
        strlist_free(&bases);
        return found;
    }
    if (receiver.len) {
        PerlLspDeclRefs found = perl_lsp_members(ctx->files, ctx->file_count, receiver, &name);
        if (found.len || class_name) return found;
        array_free(&found);
    }
    PerlLspDeclRefs refs = perl_lsp_lookup(ctx->files, ctx->file_count, PERL_DECL_BY_NAME, name);
    size_t kept = 0;
    for (size_t i = 0; i < refs.len && kept < 8; ++i) {
        const PerlLspDeclRef ref = refs.items[i];
        if (ref.file->symbols.declarations.items[ref.index].kind == PERL_DECL_SUB) refs.items[kept++] = ref;
    }
    refs.len = kept;
    return refs;
}

PerlLspDeclRefs perl_lsp_resolve_target(const PerlLspTypeContext *ctx, PerlLspTargetKind kind, StrView name,
                                        StrView receiver, bool receiver_is_class, TSNode node) {
    if (kind == PERL_TARGET_METHOD) return resolve_method(ctx, name, receiver, receiver_is_class);
    if (kind == PERL_TARGET_DECLARATION && ctx->document) {
        const TSPoint point = ts_node_start_point(node);
        const PerlDecls *decls = &ctx->document->symbols;
        for (size_t i = 0; i < decls->declarations.len; ++i) {
            const PerlLspRange sel = decls->declarations.items[i].selection;
            if (sel.line == (int)point.row && sel.col == (int)point.column) {
                PerlLspDeclRefs found = ARRAY_INIT;
                array_push(&found, ((PerlLspDeclRef){ctx->document, (int)i}));
                return found;
            }
        }
    }
    if (kind == PERL_TARGET_DECLARATION || kind == PERL_TARGET_FUNCTION) {
        PerlLspDeclRefs found = perl_lsp_functions(ctx->files, ctx->file_count, ctx->document, ctx->package, name);
        if (found.len) {
            if (found.len > 8) found.len = 8;
            return found;
        }
        array_free(&found);
        return perl_lsp_lookup(ctx->files, ctx->file_count, PERL_DECL_BY_PACKAGE, name);
    }
    if (kind == PERL_TARGET_PACKAGE) return perl_lsp_lookup(ctx->files, ctx->file_count, PERL_DECL_BY_PACKAGE, name);
    return (PerlLspDeclRefs)ARRAY_INIT;
}

typedef struct {
    StrView source, key;
    int line, best_line;
    PerlLspRange *range;
} VarSearch;

static void find_declaration(VarSearch *search, TSNode node) {
    const TSPoint start = ts_node_start_point(node);
    if ((int)start.row > search->line) return;
    const char *type = ts_node_type(node);
    if ((!strcmp(type, "block") || !strcmp(type, "block_statement")) &&
        search->line > (int)ts_node_end_point(node).row) return;
    const uint32_t count = ts_node_named_child_count(node);
    if (!strcmp(type, "variable_declaration")) {
        for (uint32_t i = 0; i < count; ++i) {
            const TSNode var = ts_node_named_child(node, i);
            const uint32_t children = ts_node_named_child_count(var);
            if (!children) continue;
            const TSNode name = ts_node_named_child(var, children - 1);
            if (strcmp(node_type(name), "varname") || !variable_matches(name, search->source, search->key)) continue;
            const TSPoint first = ts_node_start_point(var);
            if ((int)first.row < search->best_line) continue;
            const TSPoint last = ts_node_end_point(var);
            search->best_line = (int)first.row;
            *search->range = (PerlLspRange){(int)first.row, (int)first.column, (int)last.row, (int)last.column};
        }
    }
    for (uint32_t i = 0; i < count; ++i) find_declaration(search, ts_node_named_child(node, i));
}

bool perl_lsp_variable_declaration(const TSTree *tree, StrView source, StrView key, int line, PerlLspRange *range) {
    if (!tree) return false;
    VarSearch search = {source, key, line, -1, range};
    find_declaration(&search, ts_tree_root_node(tree));
    return search.best_line >= 0;
}

typedef struct {
    PerlLspOccurrences found;
    StrView source, name;
    bool variable;
    int first, last;
} OccurrenceSearch;

static void add_occurrence(OccurrenceSearch *search, TSPoint first, TSPoint last, bool declaration) {
    const PerlLspOccurrence occurrence = {
        {(int)first.row, (int)first.column, (int)last.row, (int)last.column}, declaration,
    };
    array_push(&search->found, occurrence);
}

static void find_occurrences(OccurrenceSearch *search, TSNode node) {
    const TSPoint first = ts_node_start_point(node), last = ts_node_end_point(node);
    if ((int)last.row < search->first || (int)first.row > search->last) return;
    const char *type = ts_node_type(node);
    if (!strcmp(type, "pod") || !strcmp(type, "comment")) return;
    if (search->variable) {
        if (!strcmp(type, "varname") && variable_matches(node, search->source, search->name)) {
            const TSNode var = ts_node_parent(node);
            const TSNode parent = ts_node_is_null(var) ? var : ts_node_parent(var);
            add_occurrence(search, first, last, !strcmp(node_type(parent), "variable_declaration"));
        }
    } else if (!strcmp(type, "method") || !strcmp(type, "function")) {
        if (sv_eq(node_text(node, search->source), search->name)) add_occurrence(search, first, last, false);
    } else if (!strcmp(type, "bareword") && sv_eq(node_text(node, search->source), search->name)) {
        const char *parent = node_type(ts_node_parent(node));
        if (!strcmp(parent, "subroutine_declaration_statement") || !strcmp(parent, "method_declaration_statement")) {
            add_occurrence(search, first, last, true);
        }
    }
    const uint32_t count = ts_node_named_child_count(node);
    for (uint32_t i = 0; i < count; ++i) find_occurrences(search, ts_node_named_child(node, i));
}

PerlLspOccurrences perl_lsp_occurrences(const TSTree *tree, StrView source, const PerlLspFile *file,
                                        PerlLspTargetKind kind, StrView name, int line) {
    if (!tree || kind == PERL_TARGET_NONE || kind == PERL_TARGET_PACKAGE) return (PerlLspOccurrences)ARRAY_INIT;
    OccurrenceSearch search = {
        .source = source,
        .name = name,
        .variable = kind == PERL_TARGET_VARIABLE,
        .last = 1 << 30,
    };
    if (search.variable && file) {
        const PerlDecl *sub = perl_lsp_declaration_at(&file->symbols, PERL_DECL_SUB, line);
        if (sub) {
            search.first = sub->range.line;
            search.last = sub->range.end_line;
        }
    }
    find_occurrences(&search, ts_tree_root_node(tree));
    return search.found;
}

bool perl_lsp_valid_rename_name(StrView name) {
    if (!name.len) return false;
    const unsigned char first = (unsigned char)name.ptr[0];
    if (!isalpha(first) && first != '_' && first < 0x80) return false;
    for (size_t i = 0; i < name.len; ++i) {
        if (!ident_char((unsigned char)name.ptr[i])) return false;
    }
    return true;
}
