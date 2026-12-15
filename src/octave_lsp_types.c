#include "octave_lsp_types.h"

#include "base/mem.h"
#include "base/sort.h"
#include "octave_lsp_paths.h"
#include "octave_lsp_syntax.h"

#include <string.h>

typedef enum TypeKind { TYPE_NONE, TYPE_PACKAGE, TYPE_CLASS, TYPE_INSTANCE, TYPE_CALLABLE } TypeKind;

typedef struct ExprType {
    TypeKind kind;
    Str name;
} ExprType;

typedef struct Assignment {
    int end_line, end_col, last;
    StrView name;
    int rhs;
} Assignment;

typedef struct Typer {
    const OctaveLspOutlineInput *input;
    int line, col;
    StrList dirs, imports;
    StrView *dir_views, *import_views;
    ARRAY(Assignment) assignments;
} Typer;

static StrView token_text(const OctaveLspOutlineInput *input, int tok) {
    return str_view(&input->tokens->items[tok].text);
}

static int compare_assignment(const void *a, const void *b, void *context) {
    (void)context;
    const Assignment *x = a, *y = b;
    return (x->last > y->last) - (x->last < y->last);
}

static StrView *list_views(const StrList *list) {
    StrView *views = xcalloc(list->len, sizeof(*views));
    for (size_t i = 0; i < list->len; ++i) views[i] = str_view(&list->items[i]);
    return views;
}

static void typer_init(Typer *typer, const OctaveLspOutlineInput *input, StrView path, int line, int col) {
    *typer = (Typer){.input = input, .line = line, .col = col};
    octave_lsp_search_path(input->tokens, path, &typer->dirs);
    octave_lsp_imports(input->tokens, &typer->imports);
    typer->dir_views = list_views(&typer->dirs);
    typer->import_views = list_views(&typer->imports);
    for (size_t i = 0; i < input->nodes->len; ++i) {
        const OctaveAstNode *node = &input->nodes->items[i];
        if (node->kind != OCTAVE_NODE_Assign || node->kids.len < 2) continue;
        const OctaveAstNode *lhs = &input->nodes->items[node->kids.items[0]];
        if (lhs->kind != OCTAVE_NODE_Identifier || lhs->tok < 0) continue;
        OctaveLspRange range;
        if (!octave_lsp_node_range(node, input->tokens, input->line_starts, input->line_count, &range)) continue;
        const Assignment assignment = {
            .end_line = range.end_line, .end_col = range.end_col, .last = node->last,
            .name = token_text(input, lhs->tok), .rhs = node->kids.items[1],
        };
        array_push(&typer->assignments, assignment);
    }
    sort_like_std(typer->assignments.items, typer->assignments.len, sizeof(Assignment), compare_assignment, NULL);
}

static void typer_free(Typer *typer) {
    array_free(&typer->assignments);
    free(typer->dir_views);
    free(typer->import_views);
    strlist_free(&typer->dirs);
    strlist_free(&typer->imports);
}

static StrView trim_left(StrView line) {
    size_t i = 0;
    while (i < line.len && (line.ptr[i] == ' ' || line.ptr[i] == '\t')) ++i;
    return i ? sv_tail(line, i) : line;
}

static bool is_kind(const OctaveLspNativeDoc *doc, const char *kind) {
    return doc->kind && strcmp(doc->kind, kind) == 0;
}

// Rosetta help gives the return class as the second word below Output:.
static void output_class(const Typer *typer, StrView help, Str *out) {
    StrView line;
    while (sv_split_next(&help, '\n', &line)) {
        line = trim_left(line);
        if (!sv_starts_with(line, SV_LIT("Output:")) && !sv_starts_with(line, SV_LIT("Outputs:"))) continue;
        if (!sv_split_next(&help, '\n', &line)) return;
        line = trim_left(line);
        const size_t separator = sv_find_any(line, " \t", 0);
        if (separator == SV_NPOS) return;
        line = trim_left(sv_tail(line, separator));
        const StrView word = sv_sub(line, 0, sv_find_any(line, " \t,", 0));
        OctaveLspNativeDoc doc;
        octave_lsp_doc_find_path(word, typer->dir_views, typer->dirs.len, &doc);
        if (doc.found && is_kind(&doc, "class")) str_set(out, str_view(&doc.qualified));
        octave_lsp_doc_free(&doc);
        return;
    }
}

static ExprType value(const Typer *typer, ExprType input) {
    if (input.kind == TYPE_CLASS || input.kind == TYPE_INSTANCE) {
        input.kind = TYPE_INSTANCE;
        return input;
    }
    ExprType result = {0};
    if (input.kind == TYPE_CALLABLE) {
        OctaveLspNativeDoc doc;
        octave_lsp_doc_find_path(str_view(&input.name), typer->dir_views, typer->dirs.len, &doc);
        output_class(typer, str_view(&doc.help), &result.name);
        if (result.name.len) result.kind = TYPE_INSTANCE;
        octave_lsp_doc_free(&doc);
    }
    str_free(&input.name);
    return result;
}

static ExprType named(const Typer *typer, StrView name, bool bare) {
    ExprType result = {0};
    Str path = {0};
    const bool package = octave_lsp_package_directory(name, typer->dir_views, typer->dirs.len, &path);
    str_free(&path);
    if (package) {
        result.kind = TYPE_PACKAGE;
        str_set(&result.name, name);
        return result;
    }
    OctaveLspNativeDoc doc;
    if (bare) {
        StrList candidates = {0};
        octave_lsp_doc_resolve(name, typer->dir_views, typer->dirs.len, typer->import_views, typer->imports.len,
                               &candidates, &doc);
        strlist_free(&candidates);
    } else {
        octave_lsp_doc_find_path(name, typer->dir_views, typer->dirs.len, &doc);
    }
    if (doc.found) {
        result.kind = is_kind(&doc, "class") ? TYPE_CLASS : TYPE_CALLABLE;
        str_set(&result.name, doc.qualified.len ? str_view(&doc.qualified) : name);
    }
    octave_lsp_doc_free(&doc);
    return result;
}

static Str qualified(StrView base, StrView member) {
    Str result = {0};
    str_set(&result, base);
    str_push(&result, '.');
    str_append(&result, member);
    return result;
}

static ExprType expression_type(const Typer *typer, const OctaveLspOutlineInput *input, int index, int guard) {
    ExprType result = {0};
    if (index < 0 || guard > 32) return result;
    const OctaveAstNode *node = &input->nodes->items[index];
    switch (node->kind) {
    case OCTAVE_NODE_Paren:
        if (node->kids.len) return expression_type(typer, input, node->kids.items[0], guard + 1);
        break;
    case OCTAVE_NODE_Identifier: {
        if (node->tok < 0) break;
        const StrView name = token_text(input, node->tok);
        for (size_t i = typer->assignments.len; i-- > 0;) {
            const Assignment *as = &typer->assignments.items[i];
            if (!sv_eq(as->name, name)) continue;
            const bool before = input == typer->input ? as->last < node->tok :
                as->end_line < typer->line || (as->end_line == typer->line && as->end_col <= typer->col);
            if (before) return value(typer, expression_type(typer, typer->input, as->rhs, guard + 1));
        }
        return named(typer, name, true);
    }
    case OCTAVE_NODE_Field: {
        if (!node->kids.len || node->tok < 0) break;
        const StrView member = token_text(input, node->tok);
        ExprType base = expression_type(typer, input, node->kids.items[0], guard + 1);
        if (base.kind == TYPE_PACKAGE) {
            Str name = qualified(str_view(&base.name), member);
            result = named(typer, str_view(&name), false);
            str_free(&name);
        } else if (base.kind == TYPE_CLASS || base.kind == TYPE_INSTANCE) {
            OctaveLspNativeDoc doc;
            octave_lsp_doc_find_member(str_view(&base.name), member, typer->dir_views, typer->dirs.len, 0, &doc);
            if (doc.found && !is_kind(&doc, "property")) {
                result.kind = TYPE_CALLABLE;
                str_set(&result.name, str_view(&doc.qualified));
            }
            octave_lsp_doc_free(&doc);
        }
        str_free(&base.name);
        break;
    }
    case OCTAVE_NODE_Index:
        if (node->kids.len) return value(typer, expression_type(typer, input, node->kids.items[0], guard + 1));
        break;
    default:
        break;
    }
    return result;
}

static void unknown_member(const Typer *typer, StrView member, bool *instance_call, OctaveLspNativeDoc *result) {
    OctaveLspNativeDocs matches = {0};
    octave_lsp_doc_methods(member, typer->dir_views, typer->dirs.len, 12, &matches);
    if (matches.len) {
        *result = matches.items[0];
        matches.items[0] = (OctaveLspNativeDoc){0};
        if (instance_call) *instance_call = is_kind(result, "method");
        if (matches.len > 1) {
            str_set(&result->note, SV_LIT("the receiver's class is unknown: also a method of "));
            for (size_t i = 1; i < matches.len; ++i) {
                if (i > 1) str_append(&result->note, SV_LIT(", "));
                str_append(&result->note, str_view(&matches.items[i].qualified));
            }
        }
    }
    octave_lsp_docs_free(&matches);
}

void octave_lsp_member_at(const OctaveLspOutlineInput *input, StrView path, int tok, bool *instance_call,
                          OctaveLspNativeDoc *result) {
    *result = (OctaveLspNativeDoc){0};
    if (instance_call) *instance_call = false;
    if (tok < 0 || (size_t)tok >= input->tokens->len) return;
    const OctaveLexToken *token = &input->tokens->items[tok];
    for (size_t i = 0; i < input->nodes->len; ++i) {
        const OctaveAstNode *node = &input->nodes->items[i];
        if (node->kind != OCTAVE_NODE_Field || node->tok != tok) continue;
        if (!node->kids.len) return;
        Typer typer;
        typer_init(&typer, input, path, token->line, token->col);
        const StrView member = str_view(&token->text);
        ExprType base = expression_type(&typer, input, node->kids.items[0], 0);
        if (base.kind == TYPE_PACKAGE) {
            Str name = qualified(str_view(&base.name), member);
            octave_lsp_doc_find_path(str_view(&name), typer.dir_views, typer.dirs.len, result);
            str_free(&name);
        } else if (base.kind == TYPE_CLASS || base.kind == TYPE_INSTANCE) {
            octave_lsp_doc_find_member(str_view(&base.name), member, typer.dir_views, typer.dirs.len, 0, result);
            if (instance_call) *instance_call = base.kind == TYPE_INSTANCE && is_kind(result, "method");
        } else if (base.kind == TYPE_NONE) {
            unknown_member(&typer, member, instance_call, result);
        }
        str_free(&base.name);
        typer_free(&typer);
        return;
    }
}

static void package_members(const Typer *typer, StrView package, OctaveLspClassItems *items) {
    StrList names = {0};
    octave_lsp_package_names(typer->dir_views, typer->dirs.len, &names);
    Str prefix = qualified(package, SV_LIT(""));
    StrMap seen;
    strmap_init(&seen, sizeof(bool));
    for (size_t i = 0; i < names.len; ++i) {
        const StrView name = str_view(&names.items[i]);
        if (!sv_starts_with(name, str_view(&prefix))) continue;
        const StrView rest = sv_tail(name, prefix.len);
        const size_t dot = sv_find_char(rest, '.', 0);
        const StrView short_name = sv_sub(rest, 0, dot);
        bool added;
        strmap_put(&seen, short_name, &added);
        if (!added) continue;
        OctaveLspClassItem item = {.in_package = true};
        str_set(&item.name, short_name);
        if (dot != SV_NPOS) {
            str_set(&item.signature, SV_LIT("package"));
        } else {
            OctaveLspNativeDoc doc;
            octave_lsp_doc_find_path(name, typer->dir_views, typer->dirs.len, &doc);
            str_set(&item.signature, str_view(&doc.signature));
            octave_lsp_doc_free(&doc);
        }
        array_push(items, item);
    }
    strmap_free(&seen);
    str_free(&prefix);
    strlist_free(&names);
}

void octave_lsp_members_of(const OctaveLspOutlineInput *input, StrView path, int line, StrView receiver,
                           OctaveLspClassItems *items) {
    Str source = {0};
    str_append(&source, SV_LIT("__mep_recv__ = "));
    str_append(&source, receiver);
    str_push(&source, ';');
    const StrView expr = str_view(&source);
    OctaveLspSyntax syntax;
    octave_lsp_syntax_build(&expr, 1, SV_LIT(""), &syntax);
    str_free(&source);
    const OctaveParseResult *tree = syntax.has_repair ? &syntax.repaired : &syntax.original;
    const OctaveLspOutlineInput expression = {.nodes = &tree->nodes, .tokens = &tree->tokens};
    for (size_t i = 0; i < tree->nodes.len; ++i) {
        const OctaveAstNode *node = &tree->nodes.items[i];
        if (node->kind != OCTAVE_NODE_Assign || node->kids.len < 2) continue;
        Typer typer;
        typer_init(&typer, input, path, line, 0);
        ExprType type = expression_type(&typer, &expression, node->kids.items[1], 0);
        if (type.kind == TYPE_PACKAGE) {
            package_members(&typer, str_view(&type.name), items);
        } else if (type.kind == TYPE_CLASS || type.kind == TYPE_INSTANCE) {
            OctaveLspClassItems members = {0};
            octave_lsp_doc_class_members(str_view(&type.name), typer.dir_views, typer.dirs.len, &members);
            for (size_t j = 0; j < members.len; ++j) {
                OctaveLspClassItem *item = &members.items[j];
                if (type.kind == TYPE_INSTANCE || item->is_static) {
                    array_push(items, *item);
                    *item = (OctaveLspClassItem){0};
                }
            }
            octave_lsp_class_items_free(&members);
        }
        str_free(&type.name);
        typer_free(&typer);
        break;
    }
    octave_lsp_syntax_free(&syntax);
}

void octave_lsp_variable_class(const OctaveLspOutlineInput *input, StrView path, int tok, Str *out) {
    str_clear(out);
    if (tok < 0 || (size_t)tok >= input->tokens->len) return;
    for (size_t i = 0; i < input->nodes->len; ++i) {
        const OctaveAstNode *node = &input->nodes->items[i];
        if (node->kind != OCTAVE_NODE_Identifier || node->tok != tok) continue;
        Typer typer;
        const OctaveLexToken *token = &input->tokens->items[tok];
        typer_init(&typer, input, path, token->line, token->col);
        int expression = (int)i;
        for (size_t j = 0; j < input->nodes->len; ++j) {
            const OctaveAstNode *assignment = &input->nodes->items[j];
            if (assignment->kind != OCTAVE_NODE_Assign || assignment->kids.len < 2 ||
                assignment->kids.items[0] != (int)i) continue;
            expression = assignment->kids.items[1];
            break;
        }
        ExprType type = expression_type(&typer, input, expression, 0);
        if (expression != (int)i) type = value(&typer, type);
        if (type.kind == TYPE_INSTANCE) str_set(out, str_view(&type.name));
        str_free(&type.name);
        typer_free(&typer);
        return;
    }
}
