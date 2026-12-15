#include "fish_lsp_index.h"

#include "fish_lsp_bindings.h"
#include "fish_parse_lex.h"

typedef struct FishLspIndexWalk {
    FishCheckText source;
    FishLspIndex *records;
} FishLspIndexWalk;

static void walk(const FishLspIndexWalk *index, const FishParseTree *tree, int n, size_t base, int function, int depth);

typedef struct FishWordScan {
    const FishLspIndexWalk *index;
    FishCheckText word;
    size_t start;
    int function;
} FishWordScan;

static void emit_variable(void *ctx, size_t start, size_t len) {
    const FishWordScan *scan = ctx;
    FishLspIndexedVariable variable = {
        .name = fish_validation_encode(scan->word.data + start, len), .range = {scan->start + start, len},
        .kind = FISH_DEF_SET, .renamable = true, .function = scan->function,
    };
    array_push(&scan->index->records->variables, variable);
}

static void scan_word(const FishLspIndexWalk *index, const FishParseNode *node, size_t base, int function, int depth) {
    enum { MAX_SUBSTITUTION_DEPTH = 40 };
    size_t start = base + node->start;
    if (start >= index->source.len) return;
    size_t available = index->source.len - start;
    FishCheckText word = {index->source.data + start, node->len < available ? node->len : available};
    FishParseRanges substitutions = ARRAY_INIT;
    size_t cursor = 0;
    bool quoted = false;
    for (;;) {
        FishCmdsub sub;
        if (fish_locate_cmdsub(word.data, word.len, &cursor, true, &quoted, NULL, &sub) != 1) break;
        fish_parse_add_range(&substitutions, sub.start, sub.end - sub.start);
        if (depth < MAX_SUBSTITUTION_DEPTH) {
            size_t command_start = sub.start + 1;
            size_t command_len = sub.end - sub.num_closing - command_start;
            const FishParseFlags flags = {.continue_after_error = true, .leave_unterminated = true};
            FishParseTree subtree = {0};
            fish_parse(word.data + command_start, command_len, flags, &subtree);
            walk(index, &subtree, 0, start + command_start, function, depth + 1);
            fish_parse_tree_free(&subtree);
        }
        if (sub.end <= sub.start) break;
    }
    FishWordScan scan = {index, word, start, function};
    fish_lsp_scan_variables(word, substitutions.items, substitutions.len, emit_variable, &scan);
    array_free(&substitutions);
}

static void name_binding(FishLspIndex *index, FishCheckText word, size_t start, int function,
                         FishLspDefKind kind, bool definition, bool local) {
    size_t len = fish_lsp_variable_name_length(word);
    if (!len) return;
    FishLspIndexedVariable variable = {
        .name = fish_validation_encode(word.data, len), .range = {start, len},
        .kind = kind, .definition = definition, .local = local, .renamable = true, .function = function,
    };
    array_push(&index->variables, variable);
}

typedef struct BindingContext {
    FishLspIndex *index;
    int function;
} BindingContext;

static void header_binding(void *ctx, size_t start, FishCheckText word, FishLspHeaderBinding kind) {
    const BindingContext *binding = ctx;
    if (kind == FISH_HEADER_EVENT)
        name_binding(binding->index, word, start, -1, FISH_DEF_SET, false, false);
    else
        name_binding(binding->index, word, start, binding->function,
                     kind == FISH_HEADER_ARGUMENT ? FISH_DEF_ARG : FISH_DEF_INHERIT, true, true);
}

static int index_function(const FishLspIndexWalk *index, const FishParseTree *tree, int block,
                          int header, size_t base, int outer) {
    int id = (int)index->records->functions.len;
    BindingContext context = {index->records, id};
    FishLspIndexedFunction function = {
        .declaration = fish_lsp_function_declaration(tree, index->source, block, header, base, header_binding, &context),
        .parent = outer,
    };
    array_push(&index->records->functions, function);
    return id;
}

static void index_for_variable(const FishLspIndexWalk *index, const FishParseTree *tree, int header,
                               size_t base, int function) {
    int var = fish_parse_tree_field(tree, header, FISH_ROLE_VarName);
    if (var < 0) return;
    const FishParseNode *node = &tree->nodes.items[var];
    size_t start = base + node->start;
    if (!node->sourced || start >= index->source.len) return;
    size_t available = index->source.len - start;
    FishCheckText word = {index->source.data + start, node->len < available ? node->len : available};
    name_binding(index->records, word, start, function, FISH_DEF_FOR, true, true);
}

static void statement_binding(void *ctx, FishLspStatementBinding binding) {
    const BindingContext *data = ctx;
    FishLspIndexedVariable variable = {
        .name = str_from(binding.name), .range = binding.range,
        .kind = binding.kind == FISH_STATEMENT_SET ? FISH_DEF_SET :
                binding.kind == FISH_STATEMENT_READ ? FISH_DEF_READ : FISH_DEF_ARGPARSE,
        .definition = binding.definition, .global = binding.global, .local = binding.local,
        .renamable = binding.renamable, .function = data->function,
    };
    array_push(&data->index->variables, variable);
}

static void index_statement(const FishLspIndexWalk *index, const FishParseTree *tree, int node,
                            size_t base, int function) {
    FishLspIndexedStatement statement = {
        .statement = fish_lsp_statement(tree, index->source, node, base), .function = function,
    };
    if (!statement.statement.found) return;
    BindingContext context = {index->records, function};
    fish_lsp_statement_bindings(&statement.statement, statement_binding, &context);
    array_push(&index->records->statements, statement);
}

static void block_range(const FishLspIndexWalk *index, const FishParseTree *tree, int n, size_t base, bool case_item) {
    FishCheckRange range;
    if (fish_parse_tree_range(tree, n, &range) && range.len)
        fish_parse_add_range(case_item ? &index->records->case_items : &index->records->blocks,
                             base + range.start, range.len);
}

static void walk(const FishLspIndexWalk *index, const FishParseTree *tree, int n, size_t base, int function, int depth) {
    const FishParseNode *node = &tree->nodes.items[n];
    int inner = function;
    switch (node->kind) {
    case FISH_KIND_BlockStatement: {
        int wrapper = fish_parse_tree_field(tree, n, FISH_ROLE_Header);
        if (wrapper >= 0 && tree->nodes.items[wrapper].kids.len) {
            int header = tree->nodes.items[wrapper].kids.items[0];
            FishCheckKind kind = tree->nodes.items[header].kind;
            if (kind == FISH_KIND_FunctionHeader)
                inner = index_function(index, tree, n, header, base, function);
            else if (kind == FISH_KIND_ForHeader)
                index_for_variable(index, tree, header, base, function);
        }
        block_range(index, tree, n, base, false);
        break;
    }
    case FISH_KIND_IfStatement:
    case FISH_KIND_SwitchStatement:
    case FISH_KIND_BraceStatement:
        block_range(index, tree, n, base, false);
        break;
    case FISH_KIND_CaseItem:
        block_range(index, tree, n, base, true);
        break;
    case FISH_KIND_DecoratedStatement:
        index_statement(index, tree, n, base, function);
        break;
    case FISH_KIND_Argument:
    case FISH_KIND_Token:
        if (node->sourced && node->len && (node->kind == FISH_KIND_Argument || node->tok == FISH_PTOK_String))
            scan_word(index, node, base, function, depth);
        break;
    default:
        break;
    }
    for (size_t i = 0; i < node->kids.len; i++) walk(index, tree, node->kids.items[i], base, inner, depth);
}

void fish_lsp_index_tree(const FishParseTree *tree, FishCheckText source, FishLspIndex *records) {
    const FishLspIndexWalk index = {source, records};
    walk(&index, tree, 0, 0, -1, 0);

    ARRAY(FishLspBinding) bindings = ARRAY_INIT;
    ARRAY(int) scopes = ARRAY_INIT;
    for (size_t i = 0; i < records->variables.len; i++) {
        const FishLspIndexedVariable *var = &records->variables.items[i];
        FishLspBinding binding = {
            str_view(&var->name), var->function, var->definition, var->global, var->local, var->kind == FISH_DEF_SET,
        };
        array_push(&bindings, binding);
    }
    if (bindings.len) array_reserve(&scopes, bindings.len);
    fish_lsp_resolve_scopes(bindings.items, bindings.len, scopes.items);
    for (size_t i = 0; i < bindings.len; i++) records->variables.items[i].scope = scopes.items[i];
    array_free(&bindings);
    array_free(&scopes);
}

void fish_lsp_index_free(FishLspIndex *index) {
    for (size_t i = 0; i < index->functions.len; i++)
        fish_lsp_function_free(&index->functions.items[i].declaration);
    for (size_t i = 0; i < index->variables.len; i++) str_free(&index->variables.items[i].name);
    for (size_t i = 0; i < index->statements.len; i++)
        fish_lsp_statement_free(&index->statements.items[i].statement);
    array_free(&index->functions);
    array_free(&index->variables);
    array_free(&index->statements);
    array_free(&index->blocks);
    array_free(&index->case_items);
}
