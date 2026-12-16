#include "sql_lsp_server_core.h"

#include <stdio.h>

#include "rpc_stdio.h"

static void print_tokens(StrView source) {
    SqlLexer lexer = {.text = source};
    SqlLexToken token;
    while (sql_lex_next(&lexer, &token)) {
        if (token.type == SQL_TOK_SPACE) continue;
        const char *kind = token.type == SQL_TOK_COMMENT ? "comment" : token.type == SQL_TOK_EOF ? "eof" : "token";
        printf("%d\t%d\t%s\n", token.start, token.start + token.len, kind);
    }
}

static int process_files(SqlServerMode mode, int count, char *const *paths) {
    bool failed = false, unreadable = false;
    Str input = STR_INIT;
    SqlServerDatabaseCache cache;
    sql_server_database_cache_init(&cache);
    for (int i = 0; i < count; ++i) {
        const char *path = paths[i];
        FILE *stream = mode == SQL_SERVER_LINT && sv_eq_cstr(sv_from_cstr(path), "-")
                           ? stdin : fopen(path, "rb");
        if (!stream) {
            unreadable = true;
            if (mode != SQL_SERVER_LINT) break;
            fprintf(stderr, "mep-sql-lsp: cannot read %s\n", path);
            continue;
        }
        str_clear(&input);
        sql_server_read_stream(stream, &input);
        if (stream != stdin) fclose(stream);
        switch (mode) {
        case SQL_SERVER_LINT:
            if (sql_server_lint_file(&cache, str_view(&input), path)) failed = true;
            break;
        case SQL_SERVER_CHUNKS:
            sql_server_print_chunks(str_view(&input));
            break;
        case SQL_SERVER_TOKENS:
            print_tokens(str_view(&input));
            break;
        default:
            break;
        }
    }
    str_free(&input);
    sql_server_database_cache_free(&cache);
    return unreadable ? 2 : failed ? 1 : 0;
}

int main(int argc, char **argv) {
    rpc_stdio_set_binary();
    SqlServerArgs args;
    sql_server_parse_args(argc, argv, &args);
    if (args.missing_operand_status) return args.missing_operand_status;
    switch (args.mode) {
    case SQL_SERVER_LINT:
        if (argc == 2) {
            char *const input[] = {"-"};
            return process_files(args.mode, 1, input);
        }
        return process_files(args.mode, argc - 2, argv + 2);
    case SQL_SERVER_CHUNKS:
        return process_files(args.mode, argc - 2, argv + 2);
    case SQL_SERVER_DESCRIBE: {
        Str output = STR_INIT;
        sql_server_describe(argv[2], args.database, &output);
        const int status = output.len ? 0 : 1;
        if (output.len) fwrite(output.ptr, 1, output.len, stdout);
        str_free(&output);
        return status;
    }
    case SQL_SERVER_TOKENS:
        return process_files(args.mode, 1, argv + 2);
    case SQL_SERVER_HELP:
        printf("usage: mep-sql-lsp                        run the language server on stdio\n"
               "       mep-sql-lsp --lint FILE...         print diagnostics (FILE '-' reads stdin)\n"
               "       mep-sql-lsp --describe NAME [--database PATH]\n"
               "                                          describe a function, PRAGMA, statement or keyword\n"
               "                                          (or, with a database, a table or column)\n");
        return 0;
    case SQL_SERVER_BAD_OPTION:
        fprintf(stderr, "mep-sql-lsp: unknown argument %s (try --help)\n", argv[1]);
        return 2;
    case SQL_SERVER_STDIO:
        return sql_server_serve(&sql_server_analysis);
    }
    return 2;
}
