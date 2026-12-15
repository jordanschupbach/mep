// GAP language server entry point and reader inspection commands.
#include "gap_lsp_server_bridge.h"

#include "base/fs.h"
#include "gap_expression.h"
#include "rpc_stdio.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

static int check_files(int count, char **paths, bool as_function) {
    for (int i = 0; i < count; i++) {
        Str text = {0};
        const char *path = paths[i];
        if (fs_read_file(path, &text)) {
            Str verdict = gap_parse_check(str_view(&text), as_function);
            printf("%s: %s\n", path, str_cstr(&verdict));
            str_free(&verdict);
        } else {
            printf("%s: unreadable\n", path);
        }
        str_free(&text);
    }
    return 0;
}

static void print_top_level(const GapNativeParse *parse) {
    const GapNode *nodes = parse->tree.nodes.items;
    const GapScanToken *tokens = parse->cursor.tokens.items;
    for (size_t i = 0; i < parse->tree.top_exprs.len; i++) {
        int node = parse->tree.top_exprs.items[i];
        printf("E %" PRIu32 "\n", tokens[nodes[node].first].begin);
    }
    const GapNode *file = &nodes[0];
    for (size_t i = 0; i < file->kids.len; i++) {
        const GapNode *node = &nodes[file->kids.items[i]];
        if (node->kind == GAP_NODE_Quit || node->kind == GAP_NODE_Help)
            printf("B %" PRIu32 " %" PRIu32 "\n", tokens[node->first].begin, tokens[node->last].end);
    }
}

static void print_tree(const GapNativeParse *parse) {
    if (parse->cursor.errors.len) puts("ERROR");
    const GapScanToken *tokens = parse->cursor.tokens.items;
    for (size_t i = 1; i < parse->tree.nodes.len; i++) {
        const GapNode *node = &parse->tree.nodes.items[i];
        if (node->first < 0 || node->last < 0) continue;
        printf("%s %" PRIu32 " %" PRIu32 "\n", gap_node_name(node->kind), tokens[node->first].begin, tokens[node->last].end);
    }
}

static int inspect_file(const char *path, void (*print)(const GapNativeParse *parse)) {
    Str text = {0};
    if (!fs_read_file(path, &text)) {
        str_free(&text);
        return 2;
    }
    GapNativeParse parse;
    gap_parse_read(&parse, str_view(&text), false);
    print(&parse);
    gap_parse_free(&parse);
    str_free(&text);
    return 0;
}

int main(int argc, char **argv) {
    rpc_stdio_set_binary();
    if (argc <= 1 || strcmp(argv[1], "--stdio") == 0) return gap_lsp_run_stdio();
    const char *command = argv[1];
    if (strcmp(command, "--lint") == 0) return gap_lsp_run_lint(argc - 2, argv + 2);
    if (strcmp(command, "--gap-check") == 0) return check_files(argc - 2, argv + 2, true);
    if (strcmp(command, "--gap-check-toplevel") == 0) return check_files(argc - 2, argv + 2, false);
    if (strcmp(command, "--gap-toplevel") == 0 && argc == 3) return inspect_file(argv[2], print_top_level);
    if (strcmp(command, "--gap-tree") == 0 && argc == 3) return inspect_file(argv[2], print_tree);
    if (strcmp(command, "--help") == 0 || strcmp(command, "-h") == 0) {
        printf("usage: mep-gap-lsp                  run the language server on stdio\n"
               "       mep-gap-lsp --lint FILE...   print diagnostics (FILE '-' reads stdin)\n"
               "       mep-gap-lsp --gap-check FILE...  GAP's ReadAsFunction verdict: ok or LINE:COL: message\n"
               "       mep-gap-lsp --gap-check-toplevel FILE...  the same for a file GAP Reads\n"
               "       mep-gap-lsp --gap-toplevel FILE  top-level expressions (E OFFSET) and quit/help (B START END)\n");
        return 0;
    }
    fprintf(stderr, "mep-gap-lsp: unknown argument %s (try --help)\n", command);
    return 2;
}
