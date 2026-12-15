#include "prolog_lsp_tree.h"

#include <ctype.h>
#include <limits.h>
#include <stdlib.h>
#include "prolog_lsp_text.h"
#include <string.h>

bool prolog_node_is(TSNode node, const char *type) {
    return !ts_node_is_null(node) && !strcmp(ts_node_type(node), type);
}

StrView prolog_node_text(StrView source, TSNode node) {
    const uint32_t start = ts_node_start_byte(node), end = ts_node_end_byte(node);
    if (start >= source.len || end <= start) return SV_LIT("");
    return sv_sub(source, start, end - start);
}

static bool term(TSNode node) {
    return ts_node_is_named(node) && !prolog_node_is(node, "comment");
}

static bool list_item(TSNode node) {
    return term(node) && !prolog_node_is(node, "open_list") && !prolog_node_is(node, "close_list") &&
           !prolog_node_is(node, "list_notation_separator");
}

static bool argument(TSNode node) {
    return term(node) && !prolog_node_is(node, "arg_list_separator");
}

static void collect_children(PrologNodes *out, TSNode node, bool (*include)(TSNode)) {
    if (ts_node_is_null(node)) return;
    TSTreeCursor cursor = ts_tree_cursor_new(node);
    if (ts_tree_cursor_goto_first_child(&cursor)) {
        do {
            const TSNode child = ts_tree_cursor_current_node(&cursor);
            if (!include || include(child)) array_push(out, child);
        } while (ts_tree_cursor_goto_next_sibling(&cursor));
    }
    ts_tree_cursor_delete(&cursor);
}

PrologNodes prolog_node_children(TSNode node) {
    PrologNodes out = ARRAY_INIT;
    collect_children(&out, node, NULL);
    return out;
}

PrologNodes prolog_node_terms(TSNode node) {
    PrologNodes out = ARRAY_INIT;
    collect_children(&out, node, term);
    return out;
}

PrologNodes prolog_node_list_items(TSNode node) {
    PrologNodes out = ARRAY_INIT;
    if (prolog_node_is(node, "list_notation")) collect_children(&out, node, list_item);
    return out;
}

PrologNodes prolog_node_arguments(TSNode node) {
    PrologNodes out = ARRAY_INIT;
    if (ts_node_is_null(node)) return out;
    TSTreeCursor cursor = ts_tree_cursor_new(node);
    if (ts_tree_cursor_goto_first_child(&cursor)) {
        do {
            const TSNode child = ts_tree_cursor_current_node(&cursor);
            if (prolog_node_is(child, "arg_list")) collect_children(&out, child, argument);
        } while (ts_tree_cursor_goto_next_sibling(&cursor));
    }
    ts_tree_cursor_delete(&cursor);
    return out;
}

static void collect_variables(PrologNodes *out, TSNode node) {
    if (prolog_node_is(node, "variable_term")) {
        array_push(out, node);
        return;
    }
    TSTreeCursor cursor = ts_tree_cursor_new(node);
    if (ts_tree_cursor_goto_first_child(&cursor)) {
        do {
            collect_variables(out, ts_tree_cursor_current_node(&cursor));
        } while (ts_tree_cursor_goto_next_sibling(&cursor));
    }
    ts_tree_cursor_delete(&cursor);
}

PrologNodes prolog_node_variables(TSNode node) {
    PrologNodes out = ARRAY_INIT;
    if (!ts_node_is_null(node)) collect_variables(&out, node);
    return out;
}

void prolog_nodes_free(PrologNodes *nodes) { array_free(nodes); }

void prolog_node_operator(StrView source, TSNode node, PrologOperator *out) {
    *out = (PrologOperator){0};
    if (ts_node_is_null(node)) return;
    const TSNode op = ts_node_child_by_field_name(node, "operator", 8);
    TSNode operands[2];
    size_t count = 0;
    TSTreeCursor cursor = ts_tree_cursor_new(node);
    if (ts_tree_cursor_goto_first_child(&cursor)) {
        out->paren = prolog_node_is(ts_tree_cursor_current_node(&cursor), "open");
        do {
            const TSNode child = ts_tree_cursor_current_node(&cursor);
            if (!ts_node_is_null(op) && ts_node_eq(child, op)) continue;
            if (!term(child) || prolog_node_is(child, "open") || prolog_node_is(child, "close")) continue;
            operands[count++] = child;
        } while (count < 2 && ts_tree_cursor_goto_next_sibling(&cursor));
    }
    ts_tree_cursor_delete(&cursor);
    if (out->paren) {
        if (count) out->right = operands[0];
    } else if (!ts_node_is_null(op)) {
        out->op = prolog_node_text(source, op);
        if (count == 1) {
            out->prefix = true;
            out->right = operands[0];
        } else if (count == 2) {
            out->left = operands[0];
            out->right = operands[1];
        }
    }
}

TSNode prolog_top_level_at(const TSTree *tree, size_t offset) {
    const TSNode root = ts_tree_root_node(tree);
    TSNode node = ts_node_first_child_for_byte(root, (uint32_t)offset);
    if (ts_node_is_null(node)) {
        const uint32_t count = ts_node_child_count(root);
        if (!count) return node;
        node = ts_node_child(root, count - 1);
    }
    if (ts_node_start_byte(node) > offset) {
        const TSNode prev = ts_node_prev_sibling(node);
        if (!ts_node_is_null(prev) && ts_node_end_byte(prev) >= offset) return prev;
        return (TSNode){0};
    }
    return node;
}

TSNode prolog_node_at(const TSTree *tree, StrView text, int line, int col) {
    const TSNode root = ts_tree_root_node(tree);
    const TSPoint point = {(uint32_t)line, (uint32_t)col};
    const TSNode node = ts_node_descendant_for_point_range(root, point, point);
    const unsigned char at = (size_t)col < text.len ? (unsigned char)text.ptr[col] : ' ';
    if (col > 0 && (ts_node_is_null(node) || prolog_node_is(node, "source_file") ||
                    !(isalnum(at) || at == '_' || at >= 0x80))) {
        const TSPoint previous = {(uint32_t)line, (uint32_t)(col - 1)};
        const TSNode word = ts_node_descendant_for_point_range(root, previous, previous);
        if (prolog_node_is(word, "atom") || prolog_node_is(word, "variable_term")) return word;
        if (!ts_node_is_null(word) && !ts_node_is_named(word)) {
            const TSNode parent = ts_node_parent(word);
            if (prolog_node_is(parent, "atom")) return parent;
        }
    }
    if (!ts_node_is_null(node) && !ts_node_is_named(node)) {
        const TSNode parent = ts_node_parent(node);
        if (prolog_node_is(parent, "atom")) return parent;
    }
    return node;
}

static Str atom_name(StrView source, TSNode node) {
    return prolog_lsp_unquote_atom(prolog_node_text(source, node));
}

bool prolog_node_callable(StrView source, TSNode node, Str *name, int *arity, TSNode *name_node) {
    TSNode atom = node;
    int count = 0;
    if (prolog_node_is(node, "functional_notation")) {
        atom = ts_node_child_by_field_name(node, "function", 8);
        if (ts_node_is_null(atom)) return false;
        PrologNodes args = prolog_node_arguments(node);
        count = (int)args.len;
        prolog_nodes_free(&args);
    } else if (!prolog_node_is(node, "atom")) {
        return false;
    }
    *name = atom_name(source, atom);
    *arity = count;
    *name_node = atom;
    return true;
}

bool prolog_node_indicator(StrView source, TSNode node, Str *name, int *arity) {
    if (!prolog_node_is(node, "operator_notation")) return false;
    PrologOperator op;
    prolog_node_operator(source, node, &op);
    const bool dcg = sv_eq_cstr(op.op, "//");
    if (op.prefix || op.paren || (!dcg && !sv_eq_cstr(op.op, "/")) ||
        !prolog_node_is(op.left, "atom") || !prolog_node_is(op.right, "integer")) return false;
    Str integer = str_from(prolog_node_text(source, op.right));
    const long parsed = strtol(str_cstr(&integer), NULL, 10);
    str_free(&integer);
    if (parsed < INT_MIN || parsed > INT_MAX - (dcg ? 2 : 0)) return false;
    *name = atom_name(source, op.left);
    *arity = (int)parsed + (dcg ? 2 : 0);
    return true;
}

static bool clause_neck(StrView op) {
    return sv_eq_cstr(op, ":-") || sv_eq_cstr(op, "-->") || sv_eq_cstr(op, "=>") || sv_eq_cstr(op, "==>");
}

void prolog_node_clause(StrView source, TSNode node, PrologClause *out) {
    *out = (PrologClause){0};
    PrologNodes terms = prolog_node_terms(node);
    for (size_t i = 0; i < terms.len; ++i) {
        const TSNode term_node = terms.items[i];
        if (prolog_node_is(term_node, "end") || prolog_node_is(term_node, "directive_head")) continue;
        out->term = term_node;
        break;
    }
    prolog_nodes_free(&terms);
    TSNode head = out->term;
    PrologOperator op;
    if (prolog_node_is(head, "operator_notation")) {
        prolog_node_operator(source, head, &op);
        if (!op.prefix && !op.paren && clause_neck(op.op)) {
            out->neck = op.op;
            out->body = op.right;
            head = op.left;
        }
    }
    if (out->neck.len && prolog_node_is(head, "operator_notation")) {
        prolog_node_operator(source, head, &op);
        if (!op.prefix && !op.paren && sv_eq_cstr(op.op, ",")) head = op.left;
    }
    if (prolog_node_is(head, "operator_notation")) {
        prolog_node_operator(source, head, &op);
        if (!op.prefix && !op.paren && sv_eq_cstr(op.op, ":") && prolog_node_is(op.left, "atom")) {
            out->qualifier = atom_name(source, op.left);
            head = op.right;
        }
    }
    out->head = head;
}

static void collect_comma_items(PrologNodes *out, StrView source, TSNode node) {
    if (prolog_node_is(node, "operator_notation")) {
        PrologOperator op;
        prolog_node_operator(source, node, &op);
        if (op.paren) {
            collect_comma_items(out, source, op.right);
            return;
        }
        if (!op.prefix && sv_eq_cstr(op.op, ",")) {
            collect_comma_items(out, source, op.left);
            collect_comma_items(out, source, op.right);
            return;
        }
    }
    if (prolog_node_is(node, "list_notation")) {
        PrologNodes items = prolog_node_list_items(node);
        for (size_t i = 0; i < items.len; ++i) collect_comma_items(out, source, items.items[i]);
        prolog_nodes_free(&items);
        return;
    }
    array_push(out, node);
}

PrologNodes prolog_node_comma_items(StrView source, TSNode node) {
    PrologNodes items = ARRAY_INIT;
    collect_comma_items(&items, source, node);
    return items;
}

static int meta_extra(StrView name, int arity, size_t index) {
    if (index != 0) {
        if (index == 1 && ((sv_eq_cstr(name, "findall") && (arity == 3 || arity == 4)) || sv_eq_cstr(name, "forall") ||
                           (sv_eq_cstr(name, "aggregate_all") && arity == 3) || sv_eq_cstr(name, "with_output_to") ||
                           sv_eq_cstr(name, "call_cleanup") || sv_eq_cstr(name, "setup_call_cleanup") || sv_eq_cstr(name, "bagof") ||
                           sv_eq_cstr(name, "setof"))) {
            return 0;
        }
        if (index == 2 && ((sv_eq_cstr(name, "catch") && arity == 3) || sv_eq_cstr(name, "setup_call_cleanup"))) return 0;
        return -1;
    }
    if ((sv_eq_cstr(name, "once") || sv_eq_cstr(name, "ignore") || sv_eq_cstr(name, "forall") || sv_eq_cstr(name, "catch") || sv_eq_cstr(name, "time") ||
         sv_eq_cstr(name, "initialization") || sv_eq_cstr(name, "call_cleanup") || sv_eq_cstr(name, "setup_call_cleanup") || sv_eq_cstr(name, "not") ||
         sv_eq_cstr(name, "thread_create")) &&
        arity >= 1) {
        return 0;
    }
    if (sv_eq_cstr(name, "call") && arity >= 1) return arity - 1;
    if (sv_eq_cstr(name, "maplist") && arity >= 2) return arity - 1;
    if (sv_eq_cstr(name, "foldl") && arity >= 4) return arity - 1;
    if ((sv_eq_cstr(name, "include") || sv_eq_cstr(name, "exclude") || sv_eq_cstr(name, "partition")) && arity == 3) return 1;
    if (sv_eq_cstr(name, "partition") && arity == 4) return 1;
    if (sv_eq_cstr(name, "partition") && arity == 6) return 2;
    if (sv_eq_cstr(name, "convlist") && arity == 3) return 2;
    if ((sv_eq_cstr(name, "phrase")) && (arity == 2 || arity == 3)) return 2;
    if (sv_eq_cstr(name, "call_dcg") && arity == 3) return 2;
    return -1;
}

typedef enum { DATA, BODY, DCG_BODY } TermRole;
typedef struct {
    StrView source;
    PrologOccurrenceFn visit;
    void *context;
} OccurrenceWalker;

static void occurrence(const OccurrenceWalker *walker, TSNode node, StrView name, int arity,
                       StrView qualifier, bool head, bool indicator) {
    const PrologOccurrence result = {node, name, qualifier, arity, head, indicator};
    walker->visit(walker->context, &result);
}

static void walk_term(const OccurrenceWalker *walker, TSNode node, TermRole role, int extra, StrView qualifier);

static void walk_arguments(const OccurrenceWalker *walker, TSNode node, TermRole role, int extra, StrView qualifier) {
    const TSNode atom = ts_node_child_by_field_name(node, "function", 8);
    PrologNodes args = prolog_node_arguments(node);
    const int arity = (int)args.len;
    Str name = {0};
    if (!ts_node_is_null(atom)) {
        name = atom_name(walker->source, atom);
        occurrence(walker, atom, str_view(&name), arity + (role == DCG_BODY ? 2 : 0) + (extra > 0 ? extra : 0),
                   qualifier, false, false);
    }
    for (size_t i = 0; i < args.len; ++i) {
        const TSNode arg = args.items[i];
        const int add = meta_extra(str_view(&name), arity, i);
        if (!add) walk_term(walker, arg, BODY, 0, SV_LIT(""));
        else if (add > 0 && (prolog_node_is(arg, "atom") || prolog_node_is(arg, "functional_notation")))
            walk_term(walker, arg, DATA, add, SV_LIT(""));
        else walk_term(walker, arg, DATA, -1, SV_LIT(""));
    }
    str_free(&name);
    prolog_nodes_free(&args);
}

static bool control_operator(StrView op) {
    return sv_eq_cstr(op, ",") || sv_eq_cstr(op, ";") || sv_eq_cstr(op, "|") ||
           sv_eq_cstr(op, "->") || sv_eq_cstr(op, "*->") || sv_eq_cstr(op, "\\+");
}

static void walk_operator(const OccurrenceWalker *walker, TSNode node, TermRole role, int extra, StrView qualifier) {
    PrologOperator op;
    prolog_node_operator(walker->source, node, &op);
    if (op.paren) {
        walk_term(walker, op.right, role, extra, qualifier);
        return;
    }
    if (!op.prefix && prolog_node_is(op.left, "atom")) {
        if (sv_eq_cstr(op.op, "/") || sv_eq_cstr(op.op, "//")) {
            Str name = {0};
            int arity;
            if (prolog_node_indicator(walker->source, node, &name, &arity)) {
                occurrence(walker, op.left, str_view(&name), arity, qualifier, false, true);
                str_free(&name);
                return;
            }
        }
        if (sv_eq_cstr(op.op, ":")) {
            Str name = atom_name(walker->source, op.left);
            walk_term(walker, op.right, role, extra, str_view(&name));
            str_free(&name);
            return;
        }
    }
    if (role != DATA && control_operator(op.op)) {
        walk_term(walker, op.left, role, 0, SV_LIT(""));
        walk_term(walker, op.right, role, 0, SV_LIT(""));
    } else {
        walk_term(walker, op.left, DATA, -1, SV_LIT(""));
        walk_term(walker, op.right, DATA, -1, SV_LIT(""));
    }
}

static void walk_term(const OccurrenceWalker *walker, TSNode node, TermRole role, int extra, StrView qualifier) {
    if (ts_node_is_null(node)) return;
    if (prolog_node_is(node, "atom")) {
        if (role == DATA && extra < 0) return;
        Str name = atom_name(walker->source, node);
        const StrView spelling = str_view(&name);
        if (!sv_eq_cstr(spelling, "[]") && !sv_eq_cstr(spelling, "{}")) {
            const int arity = (role == DCG_BODY ? 2 : 0) + (extra > 0 ? extra : 0);
            occurrence(walker, node, spelling, arity, qualifier, false, false);
        }
        str_free(&name);
    } else if (prolog_node_is(node, "functional_notation")) {
        walk_arguments(walker, node, role, extra, qualifier);
    } else if (prolog_node_is(node, "operator_notation")) {
        walk_operator(walker, node, role, extra, qualifier);
    } else if (!prolog_node_is(node, "variable_term") && !prolog_node_is(node, "integer") &&
               !prolog_node_is(node, "float_number") && !prolog_node_is(node, "double_quoted_list_notation")) {
        const bool curly = prolog_node_is(node, "curly_bracketed_notation");
        const bool goal = curly && role == DCG_BODY;
        PrologNodes terms = prolog_node_terms(node);
        for (size_t i = 0; i < terms.len; ++i) {
            const TSNode child = terms.items[i];
            if (curly && (prolog_node_is(child, "open_curly") || prolog_node_is(child, "close_curly"))) continue;
            walk_term(walker, child, goal ? BODY : DATA, goal ? 0 : -1, SV_LIT(""));
        }
        prolog_nodes_free(&terms);
    }
}

static void walk_head(const OccurrenceWalker *walker, TSNode head, StrView qualifier, bool dcg) {
    Str name = {0};
    int arity;
    TSNode atom;
    if (!prolog_node_callable(walker->source, head, &name, &arity, &atom)) {
        walk_term(walker, head, DATA, 0, SV_LIT(""));
        return;
    }
    occurrence(walker, atom, str_view(&name), arity + (dcg ? 2 : 0), qualifier, true, false);
    str_free(&name);
    PrologNodes args = prolog_node_arguments(head);
    for (size_t i = 0; i < args.len; ++i) walk_term(walker, args.items[i], DATA, 0, SV_LIT(""));
    prolog_nodes_free(&args);
}

static void walk_clause(const OccurrenceWalker *walker, TSNode item) {
    PrologClause clause;
    prolog_node_clause(walker->source, item, &clause);
    const bool dcg = sv_eq_cstr(clause.neck, "-->") || sv_eq_cstr(clause.neck, "==>");
    const TermRole role = dcg ? DCG_BODY : BODY;
    if (clause.neck.len) {
        PrologOperator op;
        prolog_node_operator(walker->source, clause.term, &op);
        if (prolog_node_is(op.left, "operator_notation")) {
            PrologOperator head;
            prolog_node_operator(walker->source, op.left, &head);
            if (!head.prefix && !head.paren && sv_eq_cstr(head.op, ","))
                walk_term(walker, head.right, role, 0, SV_LIT(""));
        }
    }
    walk_head(walker, clause.head, str_view(&clause.qualifier), dcg);
    if (clause.neck.len) walk_term(walker, clause.body, role, 0, SV_LIT(""));
    str_free(&clause.qualifier);
}

void prolog_walk_occurrences(StrView source, TSNode item, PrologOccurrenceFn fn, void *context) {
    const OccurrenceWalker walker = {source, fn, context};
    if (prolog_node_is(item, "clause_term")) {
        walk_clause(&walker, item);
    } else if (prolog_node_is(item, "directive_term")) {
        PrologNodes terms = prolog_node_terms(item);
        for (size_t i = 0; i < terms.len; ++i) {
            const TSNode child = terms.items[i];
            if (!prolog_node_is(child, "directive_head") && !prolog_node_is(child, "end"))
                walk_term(&walker, child, BODY, 0, SV_LIT(""));
        }
        prolog_nodes_free(&terms);
    } else {
        walk_term(&walker, item, DATA, 0, SV_LIT(""));
    }
}

static bool import_directive(StrView source, TSNode node) {
    PrologNodes terms = prolog_node_terms(node);
    bool found = false;
    for (size_t i = 0; i < terms.len && !found; ++i) {
        Str name = {0};
        int arity;
        TSNode atom;
        if (prolog_node_callable(source, terms.items[i], &name, &arity, &atom)) {
            const StrView word = str_view(&name);
            found = sv_eq_cstr(word, "use_module") || sv_eq_cstr(word, "ensure_loaded") ||
                    sv_eq_cstr(word, "reexport") || sv_eq_cstr(word, "autoload");
            str_free(&name);
        }
    }
    prolog_nodes_free(&terms);
    return found;
}

static void finish_imports(PrologFolds *folds, int *start, int end) {
    if (*start >= 0 && end > *start) array_push(folds, ((PrologFold){*start, end, "imports"}));
    *start = -1;
}

PrologFolds prolog_lsp_clause_folds(StrView source, const TSTree *tree) {
    PrologFolds folds = ARRAY_INIT;
    int import_start = -1, import_end = -1;
    TSTreeCursor cursor = ts_tree_cursor_new(ts_tree_root_node(tree));
    if (ts_tree_cursor_goto_first_child(&cursor)) {
        do {
            const TSNode node = ts_tree_cursor_current_node(&cursor);
            const int start = (int)ts_node_start_point(node).row;
            const int end = (int)ts_node_end_point(node).row;
            const bool directive = prolog_node_is(node, "directive_term");
            if (start == end && directive && import_directive(source, node)) {
                if (import_start < 0) import_start = start;
                import_end = end;
            } else if (!prolog_node_is(node, "comment")) {
                finish_imports(&folds, &import_start, import_end);
            }
            if (end > start && (directive || prolog_node_is(node, "clause_term")))
                array_push(&folds, ((PrologFold){start, end, ""}));
        } while (ts_tree_cursor_goto_next_sibling(&cursor));
    }
    ts_tree_cursor_delete(&cursor);
    finish_imports(&folds, &import_start, import_end);
    return folds;
}

void prolog_lsp_folds_free(PrologFolds *folds) { array_free(folds); }

bool prolog_lsp_declaration_name(StrView name) {
    static const char *const names[] = {
        "dynamic", "discontiguous", "multifile", "table", "public", "thread_local",
        "module_transparent", "meta_predicate", "volatile",
    };
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
        if (sv_eq_cstr(name, names[i])) return true;
    }
    return false;
}

void prolog_lsp_directive(StrView source, TSNode node, PrologDirective *out) {
    *out = (PrologDirective){0};
    PrologNodes terms = prolog_node_terms(node);
    for (size_t i = 0; i < terms.len; ++i) {
        const TSNode term_node = terms.items[i];
        if (prolog_node_is(term_node, "directive_head") || prolog_node_is(term_node, "end")) continue;
        out->body = term_node;
        break;
    }
    prolog_nodes_free(&terms);
    if (ts_node_is_null(out->body)) return;
    if (prolog_node_is(out->body, "operator_notation")) {
        PrologOperator op;
        prolog_node_operator(source, out->body, &op);
        if (op.prefix && prolog_lsp_declaration_name(op.op)) {
            out->name = str_from(op.op);
            out->kind = PROLOG_DIRECTIVE_DECLARE;
            array_push(&out->args, op.right);
        }
    } else if (prolog_node_is(out->body, "list_notation")) {
        out->name = str_from_cstr("consult");
        out->kind = PROLOG_DIRECTIVE_CONSULT;
        out->args = prolog_node_list_items(out->body);
    } else {
        int arity;
        TSNode name_node = {0};
        if (prolog_node_callable(source, out->body, &out->name, &arity, &name_node) && arity >= 1) {
            out->args = prolog_node_arguments(out->body);
            const StrView name = str_view(&out->name);
            out->selective = sv_eq_cstr(name, "use_module") || sv_eq_cstr(name, "reexport") || sv_eq_cstr(name, "autoload");
            if (sv_eq_cstr(name, "module")) out->kind = PROLOG_DIRECTIVE_MODULE;
            else if (out->selective || sv_eq_cstr(name, "ensure_loaded") || sv_eq_cstr(name, "consult") ||
                     sv_eq_cstr(name, "include") || sv_eq_cstr(name, "load_files")) out->kind = PROLOG_DIRECTIVE_IMPORT;
            else if (prolog_lsp_declaration_name(name)) out->kind = PROLOG_DIRECTIVE_DECLARE;
        }
        if (!ts_node_is_null(name_node)) return;
    }
    if (!out->name.len) out->name = str_from_cstr("directive");
}

void prolog_lsp_directive_free(PrologDirective *directive) {
    str_free(&directive->name);
    prolog_nodes_free(&directive->args);
}

static void flatten_path(Str *out, StrView source, TSNode node) {
    if (prolog_node_is(node, "operator_notation")) {
        PrologOperator op;
        prolog_node_operator(source, node, &op);
        if (!op.prefix && sv_eq_cstr(op.op, "/")) {
            flatten_path(out, source, op.left);
            str_push(out, '/');
            flatten_path(out, source, op.right);
            return;
        }
    }
    Str text = atom_name(source, node);
    str_append(out, str_view(&text));
    str_free(&text);
}

void prolog_lsp_import_spec(StrView source, TSNode node, Str *library, Str *path) {
    if (prolog_node_is(node, "functional_notation")) {
        const TSNode atom = ts_node_child_by_field_name(node, "function", 8);
        if (ts_node_is_null(atom)) return;
        Str name = atom_name(source, atom);
        if (sv_eq_cstr(str_view(&name), "library")) {
            PrologNodes args = prolog_node_arguments(node);
            if (args.len == 1) flatten_path(library, source, args.items[0]);
            prolog_nodes_free(&args);
        }
        str_free(&name);
    } else if (prolog_node_is(node, "atom")) {
        *path = atom_name(source, node);
    } else if (prolog_node_is(node, "double_quoted_list_notation")) {
        StrView text = prolog_node_text(source, node);
        if (text.len >= 2) text = sv_sub(text, 1, text.len - 2);
        *path = str_from(text);
    } else if (prolog_node_is(node, "operator_notation")) {
        flatten_path(path, source, node);
    }
}

bool prolog_lsp_predicate_clause(StrView source, TSNode node, PrologPredicateClause *out) {
    *out = (PrologPredicateClause){0};
    PrologClause clause;
    prolog_node_clause(source, node, &clause);
    TSNode name_node;
    if (!prolog_node_callable(source, clause.head, &out->name, &out->arity, &name_node)) {
        str_free(&clause.qualifier);
        return false;
    }
    out->qualifier = clause.qualifier;
    out->dcg = sv_eq_cstr(clause.neck, "-->") || sv_eq_cstr(clause.neck, "==>");
    if (out->dcg) out->arity += 2;
    if (out->qualifier.len) {
        str_append(&out->key, str_view(&out->qualifier));
        str_push(&out->key, ':');
    }
    str_append(&out->key, str_view(&out->name));
    str_appendf(&out->key, "/%d", out->arity);
    const TSPoint start = ts_node_start_point(name_node), end = ts_node_end_point(name_node);
    out->line = (int)start.row;
    out->col = (int)start.column;
    out->end_col = end.row == start.row ? (int)end.column : out->col;
    out->first = (int)ts_node_start_point(node).row;
    out->last = (int)ts_node_end_point(node).row;
    out->head = prolog_node_text(source, clause.head);
    return true;
}

void prolog_lsp_predicate_clause_free(PrologPredicateClause *clause) {
    str_free(&clause->name);
    str_free(&clause->qualifier);
    str_free(&clause->key);
}
