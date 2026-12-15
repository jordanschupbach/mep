#include "octave_lsp_scope.h"

typedef struct ScopeAnalyzer {
    const OctaveAst *nodes;
    const OctaveTokenBuffer *tokens;
    OctaveLspScopes *out;
    int current_function;
    bool current_explicit_end, in_classdef;
} ScopeAnalyzer;

static const OctaveAstNode *node_at(const ScopeAnalyzer *a, int index) { return &a->nodes->items[index]; }
static OctaveLspScope *scope_at(ScopeAnalyzer *a, int index) { return &a->out->scopes.items[index]; }

static StrView token_text(const ScopeAnalyzer *a, int index) {
    return index < 0 ? (StrView){0} : str_view(&a->tokens->items[index].text);
}

static int new_scope(ScopeAnalyzer *a, int parent, int fn, bool anon, bool nested) {
    OctaveLspScope scope = {.parent = parent, .fn = fn, .anon = anon, .nested = nested};
    strmap_init(&scope.names, sizeof(unsigned));
    array_push(&a->out->scopes, scope);
    return (int)a->out->scopes.len - 1;
}

static void mark(ScopeAnalyzer *a, int scope, StrView name, unsigned flags) {
    bool added;
    unsigned *value = strmap_put(&scope_at(a, scope)->names, name, &added);
    if (added)
        *value = flags;
    else
        *value |= flags;
}

static void add_occurrence(ScopeAnalyzer *a, int tok, int scope, bool write, bool read) {
    if (tok < 0) return;
    if (write) mark(a, scope, token_text(a, tok), OCTAVE_LSP_VARIABLE);
    const OctaveLspOccurrence occurrence = {.tok = tok, .scope = scope, .write = write, .read = read};
    array_push(&a->out->occ, occurrence);
}

// Calls that read or write variables the source does not name.
static bool is_dynamic_call(StrView name) {
    static const char *const names[] = {
        "eval",  "evalin",    "assignin",   "load",       "save",        "exist",       "who",      "whos",
        "clear", "clearvars", "inputname",  "evalc",      "import",      "inputParser", "keyboard", "dbstop",
        "var",   "isvarname", "genvarname", "fieldnames", "struct2vars", "symvar",
    };
    for (size_t i = 0; i < sizeof(names) / sizeof(*names); ++i)
        if (sv_eq_cstr(name, names[i])) return true;
    return false;
}

static void walk(ScopeAnalyzer *a, int n, int scope);
static void mark_dynamic(ScopeAnalyzer *a, int scope);

static void case_label(ScopeAnalyzer *a, int index, StrMap *numbers, StrMap *strings) {
    const OctaveAstNode *label = node_at(a, index);
    if (label->tok < 0) return;
    StrMap *seen;
    if (label->kind == OCTAVE_NODE_Number)
        seen = numbers;
    else if (label->kind == OCTAVE_NODE_String)
        seen = strings;
    else
        return;

    bool added;
    int *first = strmap_put(seen, token_text(a, label->tok), &added);
    if (added) {
        *first = index;
    } else {
        const OctaveLspCasePair duplicate = {.first = index, .second = *first};
        array_push(&a->out->duplicate_cases, duplicate);
    }
}

static void switch_body(ScopeAnalyzer *a, const OctaveAstNode *node, int scope) {
    StrMap numbers, strings;
    strmap_init(&numbers, sizeof(int));
    strmap_init(&strings, sizeof(int));
    for (size_t i = 0; i < node->kids.len; ++i) {
        const int child = node->kids.items[i];
        const OctaveAstNode *clause = node_at(a, child);
        if (i && clause->kind == OCTAVE_NODE_Case && clause->kids.len) {
            const int index = clause->kids.items[0];
            const OctaveAstNode *label = node_at(a, index);
            if (label->kind == OCTAVE_NODE_Cell) {
                for (size_t j = 0; j < label->kids.len; ++j) {
                    const OctaveAstNode *row = node_at(a, label->kids.items[j]);
                    for (size_t k = 0; k < row->kids.len; ++k) {
                        case_label(a, row->kids.items[k], &numbers, &strings);
                    }
                }
            } else {
                case_label(a, index, &numbers, &strings);
            }
        }
        walk(a, child, scope);
    }
    strmap_free(&strings);
    strmap_free(&numbers);
}

// An assignment target: names written; indices and a subscripted base are read too.
static void lhs(ScopeAnalyzer *a, int n, int scope, bool loop) {
    if (n < 0) return;
    const OctaveAstNode *node = node_at(a, n);
    switch (node->kind) {
    case OCTAVE_NODE_Identifier:
        add_occurrence(a, node->tok, scope, true, false);
        if (loop) mark(a, scope, token_text(a, node->tok), OCTAVE_LSP_LOOP_VARIABLE);
        return;
    case OCTAVE_NODE_Paren:
        if (node->kids.len) lhs(a, node->kids.items[0], scope, loop);
        return;
    case OCTAVE_NODE_Matrix:
    case OCTAVE_NODE_Row:
        for (size_t child_k = 0; child_k < node->kids.len; ++child_k) {
            const int k = node->kids.items[child_k];
            lhs(a, k, scope, loop);
        }
        return;
    case OCTAVE_NODE_Index:
    case OCTAVE_NODE_Field:
    case OCTAVE_NODE_DynField: {
        int base = n;
        while (node_at(a, base)->kind == OCTAVE_NODE_Index || node_at(a, base)->kind == OCTAVE_NODE_Field ||
               node_at(a, base)->kind == OCTAVE_NODE_DynField || node_at(a, base)->kind == OCTAVE_NODE_Paren) {
            const OctaveAstNode *b = node_at(a, base);
            for (size_t k = 1; k < b->kids.len; k++) walk(a, b->kids.items[k], scope);
            if (!b->kids.len) return;
            base = b->kids.items[0];
        }
        if (node_at(a, base)->kind == OCTAVE_NODE_Identifier) {
            add_occurrence(a, node_at(a, base)->tok, scope, true, true); // x(i) = v keeps the rest of x
        } else {
            walk(a, base, scope);
        }
        return;
    }
    default:
        walk(a, n, scope);
    }
}

static void params(ScopeAnalyzer *a, int list, int scope, unsigned flags) {
    if (list < 0) return;
    for (size_t child_k = 0; child_k < node_at(a, list)->kids.len; ++child_k) {
        const int k = node_at(a, list)->kids.items[child_k];
        const OctaveAstNode *node = node_at(a, k);
        int id = k;
        if (node->kind == OCTAVE_NODE_DeclElt) {
            id = node->name;
            for (size_t child_e = 0; child_e < node->kids.len; ++child_e) {
                const int e = node->kids.items[child_e];
                walk(a, e, scope);
            }
        }
        if (id >= 0 && node_at(a, id)->kind == OCTAVE_NODE_Identifier) {
            add_occurrence(a, node_at(a, id)->tok, scope, true, false);
            mark(a, scope, token_text(a, node_at(a, id)->tok), flags);
        }
    }
}

// A statement list; the first statement after a return/break/continue
// in the same list is unreachable (reported once per list).
static void body(ScopeAnalyzer *a, int list, int scope) {
    if (list < 0) return;
    bool dead = false, reported = false;
    for (size_t child_k = 0; child_k < node_at(a, list)->kids.len; ++child_k) {
        const int k = node_at(a, list)->kids.items[child_k];
        if (dead && !reported && node_at(a, k)->kind != OCTAVE_NODE_Function) {
            array_push(&a->out->unreachable, k);
            reported = true;
        }
        walk(a, k, scope);
        if (node_at(a, k)->kind == OCTAVE_NODE_Jump) dead = true;
    }
}

static void function(ScopeAnalyzer *a, int n, int scope, int parent_fn_info, bool parent_has_end) {
    const OctaveAstNode *node = node_at(a, n);
    const bool nested =
        parent_fn_info >= 0 && parent_has_end && scope > 0 && !scope_at(a, scope)->anon && scope_at(a, scope)->fn >= 0;
    const int fs = new_scope(a, nested ? scope : -1, n, false, nested);
    OctaveLspFunction fi = {.node = n, .name_tok = -1};
    if (node->name >= 0 && node_at(a, node->name)->tok >= 0) {
        fi.name_tok = node_at(a, node->name)->tok;
        fi.name = token_text(a, fi.name_tok);
        const size_t dot = sv_find_char(fi.name, '.', 0);
        if (dot != SV_NPOS) fi.name = sv_tail(fi.name, dot + 1);
    }
    fi.parent = parent_fn_info;
    fi.method = a->in_classdef;
    array_push(&a->out->functions, fi);
    const int me = (int)a->out->functions.len - 1;
    if (node->kids.len > 0) params(a, node->kids.items[0], fs, OCTAVE_LSP_PARAMETER);
    if (node->kids.len > 1) params(a, node->kids.items[1], fs, OCTAVE_LSP_OUTPUT);
    if (node->kids.len > 2) {
        const int saved = a->current_function;
        const bool saved_end = a->current_explicit_end;
        a->current_function = me;
        a->current_explicit_end = node->explicit_end;
        const bool saved_cd = a->in_classdef;
        a->in_classdef = false;
        body(a, node->kids.items[2], fs);
        a->in_classdef = saved_cd;
        a->current_function = saved;
        a->current_explicit_end = saved_end;
    }
}

static void walk(ScopeAnalyzer *a, int n, int scope) {
    if (n < 0) return;
    const OctaveAstNode *node = node_at(a, n);
    switch (node->kind) {
    case OCTAVE_NODE_StatementList:
        body(a, n, scope);
        return;
    case OCTAVE_NODE_Function:
        function(a, n, scope, a->current_function, a->current_explicit_end);
        return;
    case OCTAVE_NODE_Classdef: {
        const bool saved = a->in_classdef;
        a->in_classdef = true;
        for (size_t child_k = 0; child_k < node->kids.len; ++child_k) {
            const int k = node->kids.items[child_k];
            walk(a, k, scope);
        }
        a->in_classdef = saved;
        return;
    }
    case OCTAVE_NODE_ClassBlock:
        for (size_t child_k = 0; child_k < node->kids.len; ++child_k) {
            const int k = node->kids.items[child_k];
            if (node_at(a, k)->kind == OCTAVE_NODE_Function) {
                a->in_classdef = true;
                function(a, k, scope, -1, false);
            } else if (node_at(a, k)->kind == OCTAVE_NODE_Property || node_at(a, k)->kind == OCTAVE_NODE_EnumItem) {
                for (size_t j = 1; j < node_at(a, k)->kids.len; j++) walk(a, node_at(a, k)->kids.items[j], scope);
            }
        }
        return;
    case OCTAVE_NODE_Property:
    case OCTAVE_NODE_Attr:
    case OCTAVE_NODE_Superclass:
    case OCTAVE_NODE_MethodDecl:
    case OCTAVE_NODE_EnumItem:
        return;
    case OCTAVE_NODE_Assign:
        if (node->kids.len > 1) walk(a, node->kids.items[1], scope);
        if (node->kids.len) {
            const bool op_assign = node->op >= 0 && !sv_eq_cstr(token_text(a, node->op), "=");
            if (op_assign && node_at(a, node->kids.items[0])->kind == OCTAVE_NODE_Identifier) {
                add_occurrence(a, node_at(a, node->kids.items[0])->tok, scope, true, true);
            } else {
                lhs(a, node->kids.items[0], scope, false);
            }
        }
        return;
    case OCTAVE_NODE_For:
        if (node->kids.len > 1) walk(a, node->kids.items[1], scope);
        if (node->kids.len > 3) walk(a, node->kids.items[3], scope);
        if (node->kids.len) lhs(a, node->kids.items[0], scope, true);
        if (node->kids.len > 2) walk(a, node->kids.items[2], scope);
        return;
    case OCTAVE_NODE_Catch:
        if (node->name >= 0 && node_at(a, node->name)->tok >= 0)
            add_occurrence(a, node_at(a, node->name)->tok, scope, true, false);
        for (size_t child_k = 0; child_k < node->kids.len; ++child_k) {
            const int k = node->kids.items[child_k];
            walk(a, k, scope);
        }
        return;
    case OCTAVE_NODE_Decl: {
        for (size_t child_k = 0; child_k < node->kids.len; ++child_k) {
            const int k = node->kids.items[child_k];
            const OctaveAstNode *e = node_at(a, k);
            if (e->name >= 0 && node_at(a, e->name)->tok >= 0) {
                add_occurrence(a, node_at(a, e->name)->tok, scope, true, true);
                mark(a, scope, token_text(a, node_at(a, e->name)->tok), OCTAVE_LSP_GLOBAL);
            }
            for (size_t child_x = 0; child_x < e->kids.len; ++child_x) {
                const int x = e->kids.items[child_x];
                walk(a, x, scope);
            }
        }
        return;
    }
    case OCTAVE_NODE_Switch:
        switch_body(a, node, scope);
        return;
    case OCTAVE_NODE_Command: {
        if (node->tok >= 0) {
            array_push(&a->out->occ,
                       ((OctaveLspOccurrence){.tok = node->tok, .scope = scope, .read = true, .command = true}));
            if (is_dynamic_call(token_text(a, node->tok))) mark_dynamic(a, scope);
        }
        return;
    }
    case OCTAVE_NODE_Identifier:
        if (node->tok >= 0) {
            add_occurrence(a, node->tok, scope, false, true);
            if (is_dynamic_call(token_text(a, node->tok))) mark_dynamic(a, scope);
        }
        return;
    case OCTAVE_NODE_FcnHandle:
        if (node->tok >= 0) {
            array_push(&a->out->occ,
                       ((OctaveLspOccurrence){.tok = node->tok, .scope = scope, .read = true, .handle = true}));
        }
        return;
    case OCTAVE_NODE_AnonFcn: {
        const int as = new_scope(a, scope, -1, true, false);
        if (node->kids.len) params(a, node->kids.items[0], as, OCTAVE_LSP_PARAMETER);
        for (size_t k = 1; k < node->kids.len; k++) walk(a, node->kids.items[k], as);
        return;
    }
    case OCTAVE_NODE_Field:
        if (node->kids.len) walk(a, node->kids.items[0], scope);
        return;
    default:
        for (size_t child_k = 0; child_k < node->kids.len; ++child_k) {
            const int k = node->kids.items[child_k];
            walk(a, k, scope);
        }
    }
}

static void mark_dynamic(ScopeAnalyzer *a, int scope) {
    for (int s = scope; s >= 0; s = scope_at(a, s)->parent) {
        scope_at(a, s)->dynamic = true;
        if (!scope_at(a, s)->anon && !scope_at(a, s)->nested) break;
    }
}

void octave_lsp_scopes_build(const OctaveAst *nodes, const OctaveTokenBuffer *tokens, int root,
                             OctaveLspScopes *result) {
    *result = (OctaveLspScopes){0};
    ScopeAnalyzer analyzer = {.nodes = nodes, .tokens = tokens, .out = result, .current_function = -1};
    new_scope(&analyzer, -1, -1, false, false);
    if (root >= 0) walk(&analyzer, root, 0);
    array_reserve(&result->tok_occ, tokens->len);
    for (size_t i = 0; i < tokens->len; ++i) array_push(&result->tok_occ, -1);
    for (size_t i = 0; i < result->occ.len; ++i) result->tok_occ.items[result->occ.items[i].tok] = (int)i;
}

void octave_lsp_scopes_free(OctaveLspScopes *result) {
    for (size_t i = 0; i < result->scopes.len; ++i) strmap_free(&result->scopes.items[i].names);
    array_free(&result->scopes);
    array_free(&result->occ);
    array_free(&result->tok_occ);
    array_free(&result->unreachable);
    array_free(&result->functions);
    array_free(&result->duplicate_cases);
}

unsigned octave_lsp_scope_flags(const OctaveLspScope *scope, StrView name) {
    const unsigned *flags = strmap_get(&scope->names, name);
    return flags ? *flags : 0;
}

int octave_lsp_scope_resolve(const OctaveLspScopes *scopes, StrView name, int scope) {
    int found = -1;
    for (int index = scope; index >= 0;) {
        const OctaveLspScope *current = &scopes->scopes.items[index];
        if (octave_lsp_scope_flags(current, name) & OCTAVE_LSP_VARIABLE) found = index;
        if (current->anon) {
            if (found >= 0) return found;
        } else if (!current->nested) {
            break;
        }
        index = current->parent;
    }
    return found;
}
