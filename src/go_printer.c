// Go printer entry points. Copyright 2009 The Go Authors.
// BSD-style license; the full notice is in go_parse.c.

#include "go_printer.h"

#include "go_printer_impl.h"

static void print_node(GoPrinter *printer, GoAstNode *node) {
    go_print_begin_node(printer->emitter, node);
    GoAstNodeKind kind = go_ast_node_kind(node);
    if (kind <= GO_AST_ChanType) {
        go_print_ast_expr(printer, node);
    } else if (kind >= GO_AST_BadStmt && kind <= GO_AST_RangeStmt) {
        if (kind == GO_AST_LabeledStmt) printer->emitter->buffer.indent = 1;
        go_print_ast_stmt(printer, node, false);
    } else if (kind == GO_AST_GenDecl || kind == GO_AST_FuncDecl || kind == GO_AST_BadDecl) {
        go_print_ast_decl(printer, node);
    } else if (kind == GO_AST_ImportSpec || kind == GO_AST_ValueSpec || kind == GO_AST_TypeSpec) {
        go_print_ast_spec(printer, node, 1, false);
    } else if (kind == GO_AST_File) {
        go_print_ast_file(printer, node);
    }
}

bool go_print_ast_measure(GoPrinter *p, GoAstNode *node, int max_size, int *size) {
    if (p->failed) return false;
    GoPrintEmitter *emitter = p->emitter;
    if (go_print_cached_size(emitter->sizes, node, size)) return true;
    go_print_store_size(emitter->sizes, node, max_size + 1);

    GoPrintEmitter sub;
    go_print_emitter_init(&sub, GO_PRINT_RAW, 0, 0, emitter->lines, emitter->line_count, emitter->source_size,
                          emitter->sizes, emitter->depth);
    GoPrinter printer = {.emitter = &sub};
    print_node(&printer, node);
    if (!printer.failed) {
        Str text = {0};
        go_print_emitter_finish(&sub, &text);
        *size = go_print_measure_size(str_view(&text), max_size);
        str_free(&text);
        if (*size <= max_size) go_print_store_size(emitter->sizes, node, *size);
    }
    go_print_emitter_free(&sub);
    p->failed = printer.failed;
    return !p->failed;
}

bool go_print_file(GoPrintConfig config, const int *line_starts, size_t line_count, int source_size,
                   GoAstFile *file, Str *out, Str *error) {
    GoPrintSizeCache sizes;
    go_print_size_cache_init(&sizes);
    GoPrintEmitter emitter;
    go_print_emitter_init(&emitter, config.mode, config.tab_width, config.indent,
                          line_starts, line_count, source_size, &sizes, 0);
    GoPrinter printer = {.emitter = &emitter};
    print_node(&printer, file);
    if (printer.failed) {
        str_set(error, SV_LIT("the program nests too deeply to format"));
    } else {
        go_print_emitter_finish(&emitter, out);
    }
    go_print_emitter_free(&emitter);
    go_print_size_cache_free(&sizes);
    return !printer.failed;
}
