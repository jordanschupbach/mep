// Compares the Maxima reader and the tree-sitter grammar statement by
// statement, including the byte ranges of leaves. Paths arrive on stdin;
// maxima_check.py collects the records and groups differences.
#include "base/array.h"
#include "base/fs.h"
#include "maxima_ast_reader.h"

#include <stdio.h>
#include <string.h>
#include <tree_sitter/api.h>

extern const TSLanguage *tree_sitter_maxima(void);

typedef ARRAY(size_t) LineStarts;

typedef struct Doc {
    Str text;
    LineStarts starts;
} Doc;

typedef struct Reader {
    const Doc *doc;
    const MxReader *parsed;
} Reader;

static size_t byte_offset(const Doc *doc, int line, int col) {
    if (line < 0) return 0;
    if ((size_t)line >= doc->starts.len) return doc->text.len;
    return doc->starts.items[(size_t)line] + (size_t)col;
}

static void leaf(Str *out, const char *type, size_t start, size_t end) {
    str_appendf(out, "(%s %zu %zu)", type, start, end);
}

static void reader_leaf(Str *out, const Doc *doc, const char *type, MxReaderRange range) {
    leaf(out, type, byte_offset(doc, range.line, range.col), byte_offset(doc, range.end_line, range.end_col));
}

static void reader_node(Str *out, const Reader *reader, int index);

static void identifier(Str *out, const Reader *reader, int index) {
    const MxReaderNode node = mx_reader_node(reader->parsed, index);
    if (node.kind == MX_READER_IDENT || node.kind == MX_READER_LISP)
        reader_leaf(out, reader->doc, "identifier", node.range);
    else
        reader_node(out, reader, index);
}

static void child(Str *out, const Reader *reader, int index) {
    str_push(out, ' ');
    reader_node(out, reader, index);
}

static void children(Str *out, const Reader *reader, const char *type, MxReaderNode node) {
    str_push(out, '(');
    str_append_cstr(out, type);
    for (size_t i = 0; i < node.kid_count; ++i) child(out, reader, node.kids[i]);
    str_push(out, ')');
}

static void call_or_index(Str *out, const Reader *reader, int index, MxReaderNode node) {
    const bool call = node.kind == MX_READER_CALL;
    const MxReaderNode target = mx_reader_node(reader->parsed, node.kids[0]);
    if (call && target.kind == MX_READER_IDENT &&
        (sv_eq(target.text, SV_LIT("block")) || sv_eq(target.text, SV_LIT("lambda")))) {
        str_push(out, '(');
        str_append(out, target.text);
        str_append_cstr(out, "_expression");
    } else {
        str_append_cstr(out, call ? "(function_call" : "(array_ref");
        child(out, reader, node.kids[0]);
    }
    for (size_t i = 0; i < node.arg_count; ++i) child(out, reader, mx_reader_arg(reader->parsed, index, i).value);
    str_push(out, ')');
}

static void if_expression(Str *out, const Reader *reader, int index, size_t count) {
    str_append_cstr(out, "(if_expression");
    size_t i = 0;
    for (; i + 1 < count; i += 2) {
        const MxReaderArg cond = mx_reader_arg(reader->parsed, index, i);
        if (!sv_eq(cond.name, SV_LIT("cond"))) break;
        if (i) str_append_cstr(out, " (elseif_clause");
        child(out, reader, cond.value);
        child(out, reader, mx_reader_arg(reader->parsed, index, i + 1).value);
        if (i) str_push(out, ')');
    }
    for (; i < count; ++i) child(out, reader, mx_reader_arg(reader->parsed, index, i).value);
    str_push(out, ')');
}

static void do_expression(Str *out, const Reader *reader, int index, size_t count) {
    const StrView first = count ? mx_reader_arg(reader->parsed, index, 0).name : SV_LIT("do");
    const char *type = "for_expression";
    if (sv_eq(first, SV_LIT("while"))) type = "while_expression";
    if (sv_eq(first, SV_LIT("unless"))) type = "unless_expression";
    for (size_t i = 0; i < count; ++i) {
        if (sv_eq(mx_reader_arg(reader->parsed, index, i).name, SV_LIT("in"))) {
            type = "for_in_expression";
            break;
        }
    }
    str_push(out, '(');
    str_append_cstr(out, type);
    for (size_t i = 0; i < count; ++i) {
        const MxReaderArg arg = mx_reader_arg(reader->parsed, index, i);
        if (sv_eq(arg.name, SV_LIT("for"))) {
            str_push(out, ' ');
            identifier(out, reader, arg.value);
        } else {
            child(out, reader, arg.value);
        }
    }
    str_push(out, ')');
}

static void reader_node(Str *out, const Reader *reader, int index) {
    if (index < 0) {
        str_append_cstr(out, "(MISSING)");
        return;
    }
    const MxReaderNode node = mx_reader_node(reader->parsed, index);
    switch (node.kind) {
        case MX_READER_NUM:
        case MX_READER_STR:
        case MX_READER_IDENT:
        case MX_READER_LISP: {
            const char *type = node.kind == MX_READER_NUM ? "number" :
                               node.kind == MX_READER_STR ? "string" : "identifier";
            str_append_cstr(out, "(atom ");
            reader_leaf(out, reader->doc, type, node.range);
            str_push(out, ')');
            break;
        }
        case MX_READER_LIST: children(out, reader, "list", node); break;
        case MX_READER_SET: children(out, reader, "set", node); break;
        case MX_READER_CALL:
        case MX_READER_INDEX: call_or_index(out, reader, index, node); break;
        case MX_READER_PAREN: children(out, reader, "parenthesized_expression", node); break;
        case MX_READER_BINARY: children(out, reader, "binary_expression", node); break;
        case MX_READER_LABEL:
            str_append_cstr(out, "(binary_expression ");
            identifier(out, reader, node.kids[0]);
            child(out, reader, node.kids[1]);
            str_push(out, ')');
            break;
        case MX_READER_UNARY:
        case MX_READER_QUOTE: children(out, reader, "prefix_expression", node); break;
        case MX_READER_POSTFIX: children(out, reader, "postfix_expression", node); break;
        case MX_READER_IF: if_expression(out, reader, index, node.arg_count); break;
        case MX_READER_DO: do_expression(out, reader, index, node.arg_count); break;
        case MX_READER_LISP_ESC: reader_leaf(out, reader->doc, "lisp_escape", node.range); break;
        case MX_READER_ERROR: str_append_cstr(out, "(ERROR)"); break;
    }
}

static void grammar_node(Str *out, const Doc *doc, TSNode node) {
    const char *type = ts_node_is_missing(node) ? "MISSING" : ts_node_type(node);
    const bool lisp = strcmp(type, "lisp_escape") == 0;
    if (lisp || strcmp(type, "number") == 0 || strcmp(type, "string") == 0 || strcmp(type, "identifier") == 0) {
        const size_t start = ts_node_start_byte(node);
        size_t end = ts_node_end_byte(node);
        if (lisp) {
            // The grammar includes trailing horizontal space. The reader
            // ends its range at the last token.
            while (end > start && strchr(" \t\r", doc->text.ptr[end - 1]) && doc->text.ptr[end - 1]) --end;
        }
        leaf(out, type, start, end);
        return;
    }
    str_push(out, '(');
    str_append_cstr(out, type);
    const uint32_t count = ts_node_named_child_count(node);
    for (uint32_t i = 0; i < count; ++i) {
        const TSNode kid = ts_node_named_child(node, i);
        if (strcmp(ts_node_type(kid), "comment") == 0) continue;
        str_push(out, ' ');
        grammar_node(out, doc, kid);
    }
    str_push(out, ')');
}

static int count_errors(TSNode node) {
    int count = ts_node_is_error(node) || ts_node_is_missing(node);
    const uint32_t children_count = ts_node_child_count(node);
    for (uint32_t i = 0; i < children_count; ++i) count += count_errors(ts_node_child(node, i));
    return count;
}

static void report_rows(const Reader *reader, TSNode root, int errors) {
    StrList reader_rows = STRLIST_INIT, grammar_rows = STRLIST_INIT;
    for (size_t i = 0; i < mx_reader_statement_count(reader->parsed); ++i) {
        const int id = mx_reader_statement(reader->parsed, i);
        if (id < 0) continue;
        const bool statement = mx_reader_node(reader->parsed, id).kind != MX_READER_LISP_ESC;
        Str row = STR_INIT;
        if (statement) str_append_cstr(&row, "(statement ");
        reader_node(&row, reader, id);
        if (statement) str_push(&row, ')');
        array_push(&reader_rows, row);
    }

    const uint32_t count = ts_node_named_child_count(root);
    for (uint32_t i = 0; i < count; ++i) {
        const TSNode kid = ts_node_named_child(root, i);
        if (strcmp(ts_node_type(kid), "comment") == 0) continue;
        Str row = STR_INIT;
        grammar_node(&row, reader->doc, kid);
        array_push(&grammar_rows, row);
    }
    const size_t rows = reader_rows.len > grammar_rows.len ? reader_rows.len : grammar_rows.len;
    for (size_t i = 0; i < rows; ++i) {
        printf("R %s\n", i < reader_rows.len ? str_cstr(&reader_rows.items[i]) : "-");
        printf("T %s\n", i < grammar_rows.len ? str_cstr(&grammar_rows.items[i]) : "-");
    }
    printf("@@COUNT %zu %zu %d\n", reader_rows.len, grammar_rows.len, errors);
    strlist_free(&reader_rows);
    strlist_free(&grammar_rows);
}

static bool check_file(TSParser *parser, const char *path) {
    Doc doc = {0};
    fs_read_file(path, &doc.text);
    printf("@@FILE %s\n", path);
    MxReader *parsed = mx_reader_parse(str_view(&doc.text));
    TSTree *tree = NULL;
    if (parsed && doc.text.len <= UINT32_MAX)
        tree = ts_parser_parse_string(parser, NULL, str_cstr(&doc.text), (uint32_t)doc.text.len);
    if (!tree) {
        fprintf(stderr, "maxima_check: cannot parse %s\n", path);
        mx_reader_free(parsed);
        str_free(&doc.text);
        return false;
    }
    bool rejected = false, undeclared = false;
    for (size_t i = 0; i < mx_reader_error_count(parsed); ++i) {
        const MxReaderError error = mx_reader_error(parsed, i);
        if (sv_eq(error.code, SV_LIT("undeclared-operator"))) {
            undeclared = true;
        } else if (!rejected && !sv_eq(error.code, SV_LIT("empty-statement"))) {
            printf("@@REJECT %d:%d %s %s\n", error.range.line + 1, error.range.col + 1, error.code.ptr, error.message.ptr);
            rejected = true;
        }
    }
    const size_t user_ops = mx_reader_user_operator_count(parsed);
    if (user_ops || undeclared) printf("@@USEROPS %zu\n", user_ops);
    const TSNode root = ts_tree_root_node(tree);
    const int errors = count_errors(root);
    if (rejected) {
        printf("@@COUNT 0 0 %d\n", errors);
    } else {
        array_push(&doc.starts, 0);
        for (size_t i = 0; i < doc.text.len; ++i) {
            if (doc.text.ptr[i] == '\n') array_push(&doc.starts, i + 1);
        }
        const Reader reader = {&doc, parsed};
        report_rows(&reader, root, errors);
    }
    ts_tree_delete(tree);
    mx_reader_free(parsed);
    array_free(&doc.starts);
    str_free(&doc.text);
    return true;
}

int main(void) {
    TSParser *parser = ts_parser_new();
    if (!parser || !ts_parser_set_language(parser, tree_sitter_maxima())) {
        if (parser) ts_parser_delete(parser);
        fprintf(stderr, "maxima_check: cannot initialize the Maxima grammar\n");
        return 1;
    }
    Str path = STR_INIT;
    bool ok = true;
    int ch;
    while (ok && (ch = getchar()) != EOF) {
        if (ch != '\n') {
            str_push(&path, (char)ch);
        } else if (path.len) {
            ok = check_file(parser, str_cstr(&path));
            str_clear(&path);
        }
    }
    if (ok && path.len) ok = check_file(parser, str_cstr(&path));
    str_free(&path);
    ts_parser_delete(parser);
    return ok && !ferror(stdin) ? 0 : 1;
}
