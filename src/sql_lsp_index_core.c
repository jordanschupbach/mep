#include "sql_lsp_index_core.h"

#include "sql_lsp_vocab.h"
#include "sql_parse_core.h"

#include <ctype.h>

int sql_index_token_at(const SqlLexTokens *tokens, int offset) {
    int best = -1;
    for (size_t i = 0; i + 1 < tokens->len; ++i) {
        const SqlLexToken token = tokens->items[i];
        if (token.start > offset) break;
        if (offset < token.start + token.len) return (int)i;
        if (offset == token.start + token.len && token.type != SQL_TOK_COMMENT) best = (int)i;
    }
    return best;
}

int sql_index_occurrence_at(const SqlLexTokens *tokens, const SqlIdxOccurrences *occurrences, int offset) {
    int best = -1;
    for (size_t i = 0; i < occurrences->len; ++i) {
        const SqlLexToken token = tokens->items[occurrences->items[i].tok];
        if (offset >= token.start && offset < token.start + token.len) return (int)i;
        if (offset == token.start + token.len) best = (int)i;
    }
    return best;
}

void sql_index_add_occurrence(SqlIdxOccurrences *occurrences, int token, int target, bool definition, bool write) {
    if (token < 0 || target < 0) return;
    for (size_t i = 0; i < occurrences->len; ++i) {
        // A token resolved twice keeps its first binding.
        if (occurrences->items[i].tok == token) return;
    }
    const SqlIdxOcc occurrence = {token, target, definition, write};
    array_push(occurrences, occurrence);
}

bool sql_index_system_table(StrView name) {
    static const char *const names[] = {
        "sqlite_schema", "sqlite_master", "sqlite_temp_schema", "sqlite_temp_master", "sqlite_sequence",
        "sqlite_stat1", "sqlite_stat2", "sqlite_stat3", "sqlite_stat4", "sqlite_dbpage", "dbstat",
        "sqlite_stmt", "bytecode", "tables_used",
    };
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
        if (sv_eq_cstr(name, names[i])) return true;
    }
    return false;
}

const char *const *sql_index_table_function(StrView name, size_t *count) {
    static const char *const json[] = {"key", "value", "type", "atom", "id", "parent", "fullkey", "path", "json", "root"};
    static const char *const series[] = {"value", "start", "stop", "step"};
    static const char *const table_info[] = {"cid", "name", "type", "notnull", "dflt_value", "pk", "arg", "schema"};
    static const char *const table_xinfo[] = {"cid", "name", "type", "notnull", "dflt_value", "pk", "hidden", "arg", "schema"};
    static const char *const index_list[] = {"seq", "name", "unique", "origin", "partial", "arg", "schema"};
    static const char *const index_info[] = {"seqno", "cid", "name", "desc", "coll", "key", "arg", "schema"};
    static const char *const foreign_keys[] = {"id", "seq", "table", "from", "to", "on_update", "on_delete", "match", "arg", "schema"};
    static const char *const functions[] = {"name", "builtin", "type", "enc", "narg", "flags"};
    static const struct {
        const char *name;
        const char *const *columns;
        size_t count;
    } tables[] = {
#define TABLE(label, columns) {label, columns, sizeof(columns) / sizeof((columns)[0])}
        TABLE("json_each", json), TABLE("json_tree", json),
        TABLE("jsonb_each", json), TABLE("jsonb_tree", json),
        TABLE("generate_series", series), TABLE("pragma_table_info", table_info),
        TABLE("pragma_table_xinfo", table_xinfo), TABLE("pragma_index_list", index_list),
        TABLE("pragma_index_info", index_info), TABLE("pragma_index_xinfo", index_info),
        TABLE("pragma_foreign_key_list", foreign_keys), TABLE("pragma_function_list", functions),
#undef TABLE
    };
    for (size_t i = 0; i < sizeof(tables) / sizeof(tables[0]); ++i) {
        if (sv_eq_ignore_ascii_case(name, sv_from_cstr(tables[i].name))) {
            *count = tables[i].count;
            return tables[i].columns;
        }
    }
    *count = 0;
    return NULL;
}

typedef enum VirtualModule {
    MODULE_UNKNOWN, MODULE_FTS3, MODULE_FTS4, MODULE_FTS5, MODULE_RTREE, MODULE_GEOPOLY
} VirtualModule;

static VirtualModule virtual_module(StrView name) {
    if (sv_eq_ignore_ascii_case(name, SV_LIT("fts3"))) return MODULE_FTS3;
    if (sv_eq_ignore_ascii_case(name, SV_LIT("fts4"))) return MODULE_FTS4;
    if (sv_eq_ignore_ascii_case(name, SV_LIT("fts5"))) return MODULE_FTS5;
    if (sv_eq_ignore_ascii_case(name, SV_LIT("rtree")) ||
        sv_eq_ignore_ascii_case(name, SV_LIT("rtree_i32"))) return MODULE_RTREE;
    if (sv_eq_ignore_ascii_case(name, SV_LIT("geopoly"))) return MODULE_GEOPOLY;
    return MODULE_UNKNOWN;
}

static StrView token_text(const SqlLexTokens *tokens, StrView source, int index) {
    const SqlLexToken token = tokens->items[index];
    return sv_sub(source, (size_t)token.start, (size_t)token.len);
}

static void add_virtual_column(SqlVirtualColumns *columns, StrView name, int token, bool hidden, bool quoted) {
    SqlVirtualColumn column = {.token = token, .hidden = hidden};
    if (quoted) sql_dequote(&column.name, name);
    else str_append(&column.name, name);
    array_push(columns, column);
}

bool sql_index_virtual_columns(const SqlLexTokens *tokens, StrView source, StrView module, StrView table,
                               const SqlTokenPair *arguments, size_t count, SqlVirtualColumns *columns) {
    const VirtualModule kind = virtual_module(module);
    if (kind == MODULE_UNKNOWN) return false;
    if (kind == MODULE_GEOPOLY) add_virtual_column(columns, SV_LIT("_shape"), -1, false, false);
    StrList hidden = {0};
    Str key = STR_INIT, value = STR_INIT;
    bool external_content = false;
    for (size_t i = 0; i < count; ++i) {
        const SqlTokenPair arg = arguments[i];
        if (arg.first < 0 || arg.second < arg.first || (size_t)arg.second >= tokens->len) continue;
        int eq = arg.first;
        while (eq <= arg.second && tokens->items[eq].type != SQL_TOK_EQ) ++eq;
        if (eq <= arg.second) {
            str_clear(&key);
            sql_dequote(&key, token_text(tokens, source, arg.first));
            // FTS3 treats name=value as a column unless the name is tokenize.
            if (kind != MODULE_FTS3 || sv_eq_ignore_ascii_case(str_view(&key), SV_LIT("tokenize"))) {
                if (kind == MODULE_FTS4 && eq < arg.second) {
                    str_clear(&value);
                    sql_dequote(&value, token_text(tokens, source, eq + 1));
                    if (value.len && sv_eq_ignore_ascii_case(str_view(&key), SV_LIT("languageid")))
                        strlist_push(&hidden, str_view(&value));
                    if (value.len && sv_eq_ignore_ascii_case(str_view(&key), SV_LIT("content")))
                        external_content = true;
                }
                continue;
            }
        }
        int name = arg.first;
        if (tokens->items[name].type == SQL_TOK_PLUS && name < arg.second) ++name;
        const SqlTokenKind type = tokens->items[name].type;
        if (type != SQL_TOK_ID && type != SQL_TOK_STRING && type < SQL_TOK_ABORT) continue;
        const StrView raw = token_text(tokens, source, name);
        if ((kind == MODULE_FTS3 || kind == MODULE_FTS4) && sv_eq_ignore_ascii_case(raw, SV_LIT("tokenize")))
            continue;
        add_virtual_column(columns, raw, name, false, true);
    }
    const bool known = !external_content || columns->len;
    if (known && (kind == MODULE_FTS3 || kind == MODULE_FTS4)) {
        if (!columns->len) add_virtual_column(columns, SV_LIT("content"), -1, false, false);
        for (size_t i = 0; i < hidden.len; ++i)
            add_virtual_column(columns, str_view(&hidden.items[i]), -1, true, false);
        add_virtual_column(columns, table, -1, true, false);
        add_virtual_column(columns, SV_LIT("docid"), -1, true, false);
        add_virtual_column(columns, SV_LIT("langid"), -1, true, false);
    } else if (kind == MODULE_FTS5) {
        add_virtual_column(columns, table, -1, true, false);
        add_virtual_column(columns, SV_LIT("rank"), -1, true, false);
    }
    strlist_free(&hidden);
    str_free(&value);
    str_free(&key);
    return known;
}

void sql_index_virtual_columns_free(SqlVirtualColumns *columns) {
    for (size_t i = 0; i < columns->len; ++i) str_free(&columns->items[i].name);
    array_free(columns);
}

void sql_index_analyze_script(const void *statements, size_t count, SqlStatementAtFn statement_at,
                              SqlAnalyzeStatementFn analyze, void *context) {
    for (size_t i = 0; i < count; ++i) {
        const SqlStatementVisit visit = statement_at(statements, i);
        if (!visit.fields->broken) analyze(context, visit.statement, visit.fields->first);
    }
}

bool sql_schema_kind_supplies_tables(SqlSchemaObjectKind kind) {
    return kind == SQL_SCHEMA_TABLE || kind == SQL_SCHEMA_VIEW || kind == SQL_SCHEMA_VIRTUAL_TABLE;
}

bool sql_schema_reports_unknown(const SqlSchemaLookup *lookup, StrView normalized_name,
                                bool report, bool alternate_database, bool schema_known) {
    return report && !alternate_database && schema_known && !sql_index_system_table(normalized_name) &&
           !sv_starts_with(normalized_name, SV_LIT("pragma_")) &&
           !sql_schema_lookup_is_shadow(lookup, normalized_name);
}

void sql_schema_lookup_init(SqlSchemaLookup *lookup) {
    strmap_init(&lookup->objects, sizeof(const void *));
    strmap_init(&lookup->virtual_tables, sizeof(bool));
    str_init(&lookup->key);
}

void sql_schema_lookup_free(SqlSchemaLookup *lookup) {
    strmap_free(&lookup->objects);
    strmap_free(&lookup->virtual_tables);
    str_free(&lookup->key);
}

static StrView schema_key(Str *key, StrView name) {
    str_set(key, name);
    str_ascii_lower(key);
    return str_view(key);
}

void sql_schema_lookup_add(SqlSchemaLookup *lookup, StrView name, const void *object, bool virtual_table) {
    const StrView key = schema_key(&lookup->key, name);
    bool added;
    const void **slot = strmap_put(&lookup->objects, key, &added);
    if (added) *slot = object;
    if (virtual_table) *(bool *)strmap_put(&lookup->virtual_tables, key, NULL) = true;
}

const void *sql_schema_lookup_find(SqlSchemaLookup *lookup, StrView name) {
    const void *const *slot = strmap_get(&lookup->objects, schema_key(&lookup->key, name));
    return slot ? *slot : NULL;
}

bool sql_schema_lookup_is_shadow(const SqlSchemaLookup *lookup, StrView name) {
    static const char *const suffixes[] = {
        "content", "segments", "segdir", "docsize", "stat", "data", "idx", "config", "node", "parent", "rowid",
    };
    const size_t delimiter = sv_rfind_char(name, '_');
    if (delimiter == SV_NPOS) return false;
    if (!strmap_has(&lookup->virtual_tables, sv_sub(name, 0, delimiter))) return false;
    const StrView suffix = sv_tail(name, delimiter + 1);
    for (size_t i = 0; i < sizeof(suffixes) / sizeof(suffixes[0]); ++i) {
        if (sv_eq_cstr(suffix, suffixes[i])) return true;
    }
    return false;
}

bool sql_schema_column_visible(bool local, int statement, int added, int dropped) {
    return !local || statement < 0 || ((added < 0 || statement > added) && (dropped < 0 || statement <= dropped));
}

int sql_index_intern_target(StrMap *targets, StrView key, int new_index) {
    bool added;
    int *slot = strmap_put(targets, key, &added);
    if (added) *slot = new_index;
    return *slot;
}

void sql_index_add_call(SqlIdxCalls *calls, int token, StrView name, int argc) {
    SqlIdxCall call = {.tok = token, .argc = argc};
    str_append(&call.name, name);
    array_push(calls, call);
}

void sql_index_calls_free(SqlIdxCalls *calls) {
    for (size_t i = 0; i < calls->len; ++i) str_free(&calls->items[i].name);
    array_free(calls);
}

int sql_index_chunk_at(const SqlChunks *chunks, int offset) {
    for (size_t i = 0; i < chunks->len; ++i) {
        const SqlChunk chunk = chunks->items[i];
        if (offset >= chunk.start && offset <= chunk.end) return (int)i;
    }
    return (int)chunks->len - 1;
}

bool sql_index_name_token(const SqlLexTokens *tokens, int token) {
    if (token < 0 || (size_t)token >= tokens->len) return false;
    const SqlTokenKind type = tokens->items[token].type;
    return type == SQL_TOK_ID || type == SQL_TOK_STRING || type >= SQL_TOK_ABORT;
}

static SqlTokenKind completion_type(const SqlLexTokens *tokens, int token, int end) {
    return token < end ? tokens->items[token].type : SQL_TOK_EOF;
}

static int completion_next(const SqlLexTokens *tokens, int token, int end) {
    ++token;
    while (completion_type(tokens, token, end) == SQL_TOK_COMMENT) ++token;
    return token;
}

static bool completion_from_comma(const SqlLexTokens *tokens, int first, int comma) {
    int depth = 0;
    for (int i = comma - 1; i >= first; --i) {
        const SqlTokenKind type = tokens->items[i].type;
        if (type == SQL_TOK_RP) ++depth;
        if (type == SQL_TOK_LP) {
            if (!depth) break;
            --depth;
        }
        if (depth) continue;
        if (type == SQL_TOK_FROM) return true;
        if (type == SQL_TOK_SELECT || type == SQL_TOK_WHERE || type == SQL_TOK_GROUP ||
            type == SQL_TOK_ORDER || type == SQL_TOK_SET || type == SQL_TOK_VALUES || type == SQL_TOK_ON)
            break;
    }
    return false;
}

static void completion_cte(const SqlLexTokens *tokens, int token, int end, SqlCompletionScope *scope) {
    int name = completion_next(tokens, token, end);
    if (completion_type(tokens, name, end) == SQL_TOK_RECURSIVE) name = completion_next(tokens, name, end);
    if (!sql_index_name_token(tokens, name)) return;
    const size_t start = scope->columns.len;
    int next = completion_next(tokens, name, end);
    if (completion_type(tokens, next, end) == SQL_TOK_LP) {
        next = completion_next(tokens, next, end);
        while (next < end && completion_type(tokens, next, end) != SQL_TOK_RP) {
            if (sql_index_name_token(tokens, next)) array_push(&scope->columns, next);
            next = completion_next(tokens, next, end);
        }
        next = completion_next(tokens, next, end);
    }
    if (completion_type(tokens, next, end) == SQL_TOK_AS) {
        const SqlCompletionCte cte = {name, start, scope->columns.len - start};
        array_push(&scope->ctes, cte);
    } else {
        scope->columns.len = start;
    }
}

static void completion_source(const SqlLexTokens *tokens, int token, int end, SqlCompletionScope *scope) {
    int name = completion_next(tokens, token, end);
    const SqlTokenKind type = completion_type(tokens, name, end);
    if (!sql_index_name_token(tokens, name) || type == SQL_TOK_SELECT || type == SQL_TOK_OR) return;
    int next = completion_next(tokens, name, end);
    if (completion_type(tokens, next, end) == SQL_TOK_DOT) {
        name = completion_next(tokens, next, end);
        if (!sql_index_name_token(tokens, name)) return;
        next = completion_next(tokens, name, end);
    }
    if (completion_type(tokens, next, end) == SQL_TOK_AS) next = completion_next(tokens, next, end);
    const SqlCompletionSource source = {name, completion_type(tokens, next, end) == SQL_TOK_ID ? next : name};
    array_push(&scope->sources, source);
}

void sql_index_completion_scan(const SqlLexTokens *tokens, int first, int end, SqlCompletionScope *scope) {
    array_clear(&scope->sources);
    array_clear(&scope->ctes);
    array_clear(&scope->columns);
    for (int i = first; i < end; i = completion_next(tokens, i, end)) {
        const SqlTokenKind type = completion_type(tokens, i, end);
        if (type == SQL_TOK_WITH || (type == SQL_TOK_COMMA && scope->ctes.len)) {
            completion_cte(tokens, i, end, scope);
        } else if (type == SQL_TOK_FROM || type == SQL_TOK_JOIN || type == SQL_TOK_UPDATE || type == SQL_TOK_INTO ||
                   (type == SQL_TOK_COMMA && completion_from_comma(tokens, first, i))) {
            completion_source(tokens, i, end, scope);
        }
    }
}

void sql_index_completion_free(SqlCompletionScope *scope) {
    array_free(&scope->sources);
    array_free(&scope->ctes);
    array_free(&scope->columns);
}

static const SqlLspFunction *signature_function(StrView prefix, int *active_param) {
    SqlLexTokens tokens = ARRAY_INIT;
    SqlLexer lexer = {.text = prefix};
    SqlLexToken token;
    while (sql_lex_next(&lexer, &token)) {
        if (token.type != SQL_TOK_SPACE && token.type != SQL_TOK_COMMENT && token.type != SQL_TOK_EOF)
            array_push(&tokens, token);
    }
    const SqlLspFunction *function = NULL;
    int depth = 0, commas = 0;
    for (size_t i = tokens.len; i-- > 0;) {
        const SqlTokenKind type = tokens.items[i].type;
        if (type == SQL_TOK_SEMI) break;
        if (type == SQL_TOK_RP) ++depth;
        if (type == SQL_TOK_COMMA && depth == 0) ++commas;
        if (type != SQL_TOK_LP) continue;
        if (depth) {
            --depth;
            continue;
        }
        if (i) {
            const SqlTokenKind previous = tokens.items[i - 1].type;
            if (previous == SQL_TOK_ID || previous >= SQL_TOK_ABORT)
                function = sql_vocab_find_function(token_text(&tokens, prefix, (int)i - 1));
        }
        if (function) {
            *active_param = commas;
            break;
        }
        commas = 0;
    }
    array_free(&tokens);
    return function;
}

static void signature_parameters(SqlSignatureScan *scan, StrView label) {
    const size_t open = sv_find_char(label, '(', 0), close = sv_rfind_char(label, ')');
    if (open == SV_NPOS || close == SV_NPOS || close <= open + 1) return;
    size_t start = open + 1;
    int depth = 0;
    for (size_t i = start; i <= close; ++i) {
        const char c = label.ptr[i];
        if (c == '(' || c == '[') ++depth;
        if ((c == ')' || c == ']') && i < close) --depth;
        if ((c == ',' && depth == 0) || i == close) {
            size_t first = start, end = i;
            while (first < end && label.ptr[first] == ' ') ++first;
            while (end > first && label.ptr[end - 1] == ' ') --end;
            if (first < end) {
                const StrView param = sv_sub(label, first, end - first);
                array_push(&scan->parameters, param);
            }
            start = i + 1;
        }
    }
}

bool sql_index_signature(StrView prefix, SqlSignatureScan *scan) {
    array_clear(&scan->signatures);
    array_clear(&scan->parameters);
    scan->active_param = 0;
    scan->active_signature = 0;
    scan->documentation = NULL;
    const SqlLspFunction *function = signature_function(prefix, &scan->active_param);
    if (!function) return false;
    scan->documentation = function->doc;
    StrView rest = sv_from_cstr(function->signatures), line;
    bool selected = false;
    while (sv_split_next(&rest, '\n', &line)) {
        if (!line.len) continue;
        const size_t start = scan->parameters.len;
        signature_parameters(scan, line);
        const size_t count = scan->parameters.len - start;
        const SqlSignatureLine signature = {line, start, count};
        if (!selected) {
            const bool variadic = count &&
                sv_find(array_last(&scan->parameters), SV_LIT("..."), 0) != SV_NPOS;
            if (count > (size_t)scan->active_param || variadic) {
                scan->active_signature = (int)scan->signatures.len;
                selected = true;
            }
        }
        array_push(&scan->signatures, signature);
    }
    return scan->signatures.len != 0;
}

void sql_index_signature_free(SqlSignatureScan *scan) {
    array_free(&scan->signatures);
    array_free(&scan->parameters);
}

typedef ARRAY(int) FoldStack;

static void add_fold(SqlFoldRange *best, int start, int end, bool comment) {
    if (end > start && end > best[start].end_line) best[start] = (SqlFoldRange){start, end, comment};
}

static int fold_line(const SqlLineStarts *lines, int offset) {
    return sql_line_for_offset(lines->items, lines->len, offset);
}

static void statement_folds(const SqlLexTokens *tokens, const SqlLineStarts *lines,
                            SqlChunk chunk, SqlFoldRange *best, FoldStack *stack) {
    int first = chunk.first_tok, last = -1;
    for (int i = first; i < chunk.end_tok; ++i) {
        const SqlTokenKind type = tokens->items[i].type;
        if (type == SQL_TOK_COMMENT) {
            if (last < 0) first = i + 1;
        } else if (type == SQL_TOK_EOF) {
            break;
        } else {
            last = i;
        }
    }
    if (last >= first) {
        const SqlLexToken end = tokens->items[last];
        add_fold(best, fold_line(lines, tokens->items[first].start), fold_line(lines, end.start + end.len), false);
    }
    array_clear(stack);
    for (int i = chunk.first_tok; i < chunk.end_tok; ++i) {
        const SqlLexToken token = tokens->items[i];
        if (token.type == SQL_TOK_LP || token.type == SQL_TOK_BEGIN) {
            array_push(stack, i);
        } else if (stack->len &&
                   (token.type == SQL_TOK_RP ||
                    (token.type == SQL_TOK_END && tokens->items[array_last(stack)].type == SQL_TOK_BEGIN))) {
            const int open = array_pop(stack);
            add_fold(best, fold_line(lines, tokens->items[open].start),
                     fold_line(lines, token.start + token.len) - (token.type == SQL_TOK_END), false);
        }
    }
}

static void comment_folds(StrView text, const SqlLexTokens *tokens, const SqlLineStarts *lines, SqlFoldRange *best) {
    int run_start = -1, run_end = -1;
    for (size_t i = 0; i < tokens->len; ++i) {
        const SqlLexToken token = tokens->items[i];
        if (token.type != SQL_TOK_COMMENT) continue;
        const int first = fold_line(lines, token.start);
        if (sv_starts_with(sv_tail(text, (size_t)token.start), SV_LIT("/*"))) {
            add_fold(best, first, fold_line(lines, token.start + token.len - 1), true);
        } else if (run_start >= 0 && first == run_end + 1) {
            run_end = first;
        } else {
            if (run_start >= 0) add_fold(best, run_start, run_end, true);
            run_start = run_end = first;
        }
    }
    if (run_start >= 0) add_fold(best, run_start, run_end, true);
}

void sql_index_folds(StrView text, SqlFoldRanges *folds) {
    SqlLexTokens tokens = ARRAY_INIT;
    SqlChunks chunks = ARRAY_INIT;
    SqlLineStarts lines = ARRAY_INIT;
    SqlFoldRanges best = ARRAY_INIT;
    FoldStack stack = ARRAY_INIT;

    sql_scan_script(text, &tokens, &chunks);
    sql_build_line_index(text, &lines);
    array_resize(&best, lines.len);
    for (size_t i = 0; i < chunks.len; ++i) statement_folds(&tokens, &lines, chunks.items[i], best.items, &stack);
    comment_folds(text, &tokens, &lines, best.items);
    array_clear(folds);
    for (size_t i = 0; i < best.len; ++i) {
        if (best.items[i].end_line > (int)i) array_push(folds, best.items[i]);
    }

    array_free(&stack);
    array_free(&best);
    array_free(&lines);
    array_free(&chunks);
    array_free(&tokens);
}

static int compare_occurrence(const void *left, const void *right) {
    const SqlIdxOcc *a = left, *b = right;
    return (a->tok > b->tok) - (a->tok < b->tok);
}

void sql_index_references(const SqlIdxOccurrences *occurrences, int target, int declaration,
                          SqlIdxOccurrences *references) {
    array_clear(references);
    bool has_declaration = false;
    for (size_t i = 0; i < occurrences->len; ++i) {
        SqlIdxOcc occurrence = occurrences->items[i];
        if (occurrence.target != target) continue;
        if (occurrence.tok == declaration) {
            has_declaration = true;
            occurrence.is_def = true;
        }
        array_push(references, occurrence);
    }
    if (declaration >= 0 && !has_declaration) {
        const SqlIdxOcc occurrence = {declaration, target, true, false};
        array_push(references, occurrence);
    }
    if (references->len > 1) qsort(references->items, references->len, sizeof(*references->items), compare_occurrence);
}

void sql_index_quote_name(Str *out, StrView name) {
    bool plain = name.len && !(name.ptr[0] >= '0' && name.ptr[0] <= '9');
    for (size_t i = 0; plain && i < name.len; ++i) {
        const unsigned char c = (unsigned char)name.ptr[i];
        plain = c == '_' || c >= 0x80 || (c >= 'a' && c <= 'z') ||
                (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
    }
    if (plain && sql_keyword_type(name) == SQL_TOK_ID) {
        str_append(out, name);
        return;
    }
    str_push(out, '"');
    for (size_t i = 0; i < name.len; ++i) {
        if (name.ptr[i] == '"') str_push(out, '"');
        str_push(out, name.ptr[i]);
    }
    str_push(out, '"');
}

typedef struct TypeAffinity {
    const char *name, *doc;
    const char *needles[3];
} TypeAffinity;

// SQLite chooses the first matching affinity rule.
static const TypeAffinity affinities[] = {
    {"INTEGER", "Values that look like numbers are stored as integers when that loses nothing, else as REAL; "
                "other text and blobs are stored as they are.", {"INT", NULL, NULL}},
    {"TEXT", "Numbers are converted to text before being stored; NULL and blobs are stored as they are.",
             {"CHAR", "CLOB", "TEXT"}},
    {"BLOB", "Values are stored exactly as given, with no conversion.", {"BLOB", NULL, NULL}},
    {"REAL", "Numbers, and text that looks like one, are stored as floating point.", {"REAL", "FLOA", "DOUB"}},
    {"NUMERIC", "Text that looks like a number is converted to INTEGER or REAL, whichever keeps it exactly; "
                "anything else is stored as it is.", {NULL, NULL, NULL}},
};

static const TypeAffinity *type_affinity(StrView upper) {
    if (!upper.len) return &affinities[2];
    for (size_t i = 0; i < sizeof(affinities) / sizeof(affinities[0]); ++i) {
        for (size_t j = 0; j < 3 && affinities[i].needles[j]; ++j) {
            if (sv_find(upper, sv_from_cstr(affinities[i].needles[j]), 0) != SV_NPOS) return &affinities[i];
        }
    }
    return &affinities[4];
}

bool sql_index_type_is_integer(StrView type) {
    const StrView expected = SV_LIT("INTEGER");
    if (type.len != expected.len) return false;
    for (size_t i = 0; i < type.len; ++i) {
        if (toupper((unsigned char)type.ptr[i]) != expected.ptr[i]) return false;
    }
    return true;
}

void sql_index_type_hover(Str *out, const SqlLexTokens *tokens, StrView source, SqlTypeSpan span,
                          size_t rowid_notes) {
    Str upper = STR_INIT, word = STR_INIT;
    str_append_cstr(out, "```sql\n");
    const size_t start = out->len;
    for (int i = span.first; i <= span.second; ++i) {
        const SqlTokenKind type = tokens->items[i].type;
        if (type == SQL_TOK_COMMENT) continue;
        const StrView text = token_text(tokens, source, i);
        const bool word_token = type != SQL_TOK_LP && type != SQL_TOK_RP && type != SQL_TOK_COMMA;
        if (out->len > start && word_token && tokens->items[i - 1].type != SQL_TOK_LP &&
            tokens->items[i - 1].type != SQL_TOK_COMMA) str_push(out, ' ');
        str_append(out, text);
        if (word_token) {
            str_clear(&word);
            sql_dequote(&word, text);
            for (size_t j = 0; j < word.len; ++j) str_push(&upper, (char)toupper((unsigned char)word.ptr[j]));
            str_push(&upper, ' ');
        }
    }
    const TypeAffinity *affinity = type_affinity(str_view(&upper));
    str_appendf(out, "\n```\n\n**type** with %s affinity. %s", affinity->name, affinity->doc);
    str_append_cstr(out,
        "\n\nSQLite does not enforce a declared type: it picks the affinity from the name (INT anywhere "
        "gives INTEGER; else CHAR, CLOB or TEXT gives TEXT; BLOB or no type gives BLOB; REAL, FLOA or DOUB "
        "gives REAL; anything else NUMERIC), and any column can still hold any value -- unless the table is "
        "STRICT, where only INT, INTEGER, REAL, TEXT, BLOB and ANY are allowed and are enforced.");
    for (size_t i = 0; i < rowid_notes; ++i)
        str_append_cstr(out, "\n\nDeclared exactly INTEGER PRIMARY KEY, this column is an alias for the rowid.");
    str_free(&word);
    str_free(&upper);
}

void sql_index_function_hover(Str *out, const SqlLspFunction *function) {
    str_appendf(out, "```sql\n%s\n```\n\n*%s function*", function->signatures, function->kind);
    if (*function->doc) {
        str_append_cstr(out, "\n\n");
        str_append_cstr(out, function->doc);
    }
}

SqlOutlineKind sql_index_outline_statement(const SqlLexTokens *tokens, StrView source,
                                           const SqlStatementFields *statement, int name_token,
                                           StrView name, StrView related_name, bool has_select_source,
                                           Str *label, Str *detail, int *selection) {
    SqlOutlineKind kind = SQL_OUTLINE_KEY;
    const char *description = NULL;
    switch (statement->kind) {
    case SQL_STMT_CREATE_TABLE: kind = SQL_OUTLINE_STRUCT; description = "table"; break;
    case SQL_STMT_CREATE_VIRTUAL_TABLE:
        kind = SQL_OUTLINE_STRUCT;
        description = "virtual table using ";
        break;
    case SQL_STMT_CREATE_VIEW: kind = SQL_OUTLINE_INTERFACE; description = "view"; break;
    case SQL_STMT_CREATE_INDEX: description = "index on "; break;
    case SQL_STMT_CREATE_TRIGGER: kind = SQL_OUTLINE_EVENT; description = "trigger on "; break;
    case SQL_STMT_SELECT: kind = SQL_OUTLINE_FUNCTION; break;
    case SQL_STMT_INSERT:
    case SQL_STMT_UPDATE:
    case SQL_STMT_DELETE: kind = SQL_OUTLINE_METHOD; break;
    default: break;
    }
    *selection = statement->first;
    if (description) {
        str_append_cstr(detail, description);
        str_append(detail, related_name);
        if (name_token >= 0) {
            str_append(label, name);
            *selection = name_token;
            return kind;
        }
    }

    int words = 0;
    for (int i = statement->first; i <= statement->last && words < 4; ++i) {
        const SqlTokenKind type = tokens->items[i].type;
        if (type == SQL_TOK_COMMENT) continue;
        if (type == SQL_TOK_SEMI || type == SQL_TOK_LP) break;
        if (label->len) str_push(label, ' ');
        const StrView word = token_text(tokens, source, i);
        if (type >= SQL_TOK_ABORT) sql_upper(label, word);
        else str_append(label, word);
        ++words;
        if (statement->kind == SQL_STMT_SELECT || statement->kind == SQL_STMT_INSERT) break;
    }
    if (statement->kind == SQL_STMT_SELECT && has_select_source) {
        str_append_cstr(detail, "from ");
        str_append(detail, related_name);
    }
    if (kind == SQL_OUTLINE_METHOD && name_token >= 0) {
        str_push(label, ' ');
        str_append(label, name);
    }
    return kind;
}

void sql_index_format_diagnostic(Str *out, StrView path, SqlByteRange range, int severity,
                                 StrView code, StrView message) {
    const char *label = severity == 1 ? "error" : severity == 2 ? "warning" : severity == 3 ? "info" : "hint";
    str_append(out, path);
    str_appendf(out, ":%lld:%lld: %s: ", (long long)range.line + 1, (long long)range.col + 1, label);
    str_append(out, message);
    str_append_cstr(out, " [");
    str_append(out, code);
    str_push(out, ']');
}

bool sql_index_diagnostic_fails(int severity) {
    return severity == 1 || severity == 2;
}

SqlSchemaObjectKind sql_schema_declared_kind(SqlStatementKind kind, bool broken) {
    switch (kind) {
    case SQL_STMT_CREATE_TABLE: return SQL_SCHEMA_TABLE;
    case SQL_STMT_CREATE_VIEW: return SQL_SCHEMA_VIEW;
    case SQL_STMT_CREATE_VIRTUAL_TABLE: return SQL_SCHEMA_VIRTUAL_TABLE;
    case SQL_STMT_CREATE_INDEX: return broken ? SQL_SCHEMA_NO_OBJECT : SQL_SCHEMA_INDEX;
    case SQL_STMT_CREATE_TRIGGER: return broken ? SQL_SCHEMA_NO_OBJECT : SQL_SCHEMA_TRIGGER;
    default: return SQL_SCHEMA_NO_OBJECT;
    }
}

SqlSchemaResultName sql_schema_result_name(const SqlLexTokens *tokens, StrView text, int first, int last,
                                           SqlSchemaResultName alias, SqlSchemaResultName column) {
    if (alias.token >= 0) return alias;
    if (column.name.ptr) return column;
    if (first < 0) return (SqlSchemaResultName){SV_LIT(""), -1};
    const int start = tokens->items[first].start;
    const int end = tokens->items[last].start + tokens->items[last].len;
    return (SqlSchemaResultName){sv_sub(text, (size_t)start, (size_t)(end - start)), -1};
}

bool sql_index_is_rowid(StrView name) {
    return sv_eq_cstr(name, "rowid") || sv_eq_cstr(name, "oid") || sv_eq_cstr(name, "_rowid_");
}

SqlResolveMatch sql_index_resolve_scope(const void *context, size_t count, StrView qualifier, StrView name,
                                       SqlResolveSourceFn source_at, SqlResolveColumnFn column_at) {
    SqlResolveMatch match = {.target = -1, .qualifier_target = -1};
    const bool rowid = sql_index_is_rowid(name);
    for (size_t i = 0; i < count; ++i) {
        const SqlResolveSource source = source_at(context, i);
        if (qualifier.ptr && !sv_eq(source.qualifier, qualifier)) continue;
        match.matched_source = true;
        match.known_source = source.known;
        match.qualifier_target = source.qualifier_target;
        match.rowid = match.rowid || (rowid && source.rowid);
        if (qualifier.ptr || !source.merged || !strmap_has(source.merged, name)) {
            for (size_t j = 0; j < source.column_count; ++j) {
                const SqlResolveColumn column = column_at(context, i, j);
                if (!sv_eq(column.name, name)) continue;
                if (!qualifier.ptr && match.hits && column.target >= 0 && match.target == column.target) continue;
                match.target = column.target;
                ++match.hits;
                break;
            }
        }
        if (qualifier.ptr || match.hits > 1) break;
    }
    return match;
}

bool sql_schema_view_sources(const SqlSchemaViewSource *sources, size_t count, StrView qualifier,
                             SqlSchemaViewObjects *expanded) {
    bool known = count != 0;
    for (size_t i = 0; i < count; ++i) {
        const SqlSchemaViewSource *source = &sources[i];
        if (qualifier.ptr && !sv_eq_ignore_ascii_case(source->qualifier, qualifier)) continue;
        if (!source->object || !source->columns_known) {
            known = false;
            continue;
        }
        array_push(expanded, source->object);
    }
    return known;
}

SqlFunctionProblem sql_index_check_function(Str *message, StrView name, int argc) {
    const SqlLspFunction *function = sql_vocab_find_function(name);
    if (!function) {
        str_append_cstr(message, "no such function: ");
        str_append(message, name);
        return SQL_FUNCTION_UNKNOWN;
    }
    if (!sql_vocab_arity_ok(function, argc)) {
        str_append_cstr(message, "wrong number of arguments to function ");
        str_append(message, name);
        str_append_cstr(message, "()");
        return SQL_FUNCTION_ARITY;
    }
    return SQL_FUNCTION_OK;
}

static bool check_aggregate(Str *message, StrView name, size_t argc, bool has_over, StrView clause) {
    if (has_over) return false;
    const SqlLspFunction *function = sql_vocab_find_function(name);
    if (!function) return false;
    const StrView canonical = sv_from_cstr(function->name);
    const StrView kind = sv_from_cstr(function->kind);
    const bool window = sv_eq_cstr(kind, "window");
    if (sv_eq_cstr(canonical, "min") || sv_eq_cstr(canonical, "max")) {
        if (argc != 1) return false;
    } else if (!window && !sv_eq_cstr(kind, "aggregate") &&
               !sv_eq_cstr(canonical, "json_group_array") && !sv_eq_cstr(canonical, "json_group_object") &&
               !sv_eq_cstr(canonical, "jsonb_group_array") && !sv_eq_cstr(canonical, "jsonb_group_object")) {
        return false;
    }
    str_append_cstr(message, window ? "misuse of window function " : "misuse of aggregate: ");
    str_append(message, name);
    str_append_cstr(message, "()");
    if (!window) {
        str_append_cstr(message, " (aggregates are not allowed in ");
        str_append(message, clause);
        str_push(message, ')');
    }
    return true;
}

static void walk_aggregates(const void *expr, StrView clause, const SqlAggregateWalk *walk,
                            void *context, Str *message) {
    if (!expr) return;
    const SqlAggregateNode node = walk->node(expr);
    if (node.function.ptr && check_aggregate(message, node.function, node.children, node.has_over, clause)) {
        walk->report(context, node.token, str_view(message));
        str_clear(message);
        return;
    }
    for (size_t i = 0; i < node.children; ++i)
        walk_aggregates(walk->child(expr, i), clause, walk, context, message);
}

void sql_index_check_aggregates(const void *expr, StrView clause, const SqlAggregateWalk *walk, void *context) {
    Str message = STR_INIT;
    walk_aggregates(expr, clause, walk, context, &message);
    str_free(&message);
}

const char *sql_index_null_comparison(SqlTokenKind op, bool has_null) {
    if (!has_null) return NULL;
    if (op == SQL_TOK_EQ) return "comparison with NULL is always NULL: use IS NULL";
    if (op == SQL_TOK_NE) return "comparison with NULL is always NULL: use IS NOT NULL";
    return NULL;
}

static int diagnostic_order(const void *a, const void *b) {
    const SqlDiagnosticOrder *left = a, *right = b;
    if (left->line != right->line) return left->line < right->line ? -1 : 1;
    if (left->column != right->column) return left->column < right->column ? -1 : 1;
    return (left->index > right->index) - (left->index < right->index);
}

size_t sql_index_order_diagnostics(SqlDiagnosticOrder *items, size_t count) {
    if (count < 2) return count;
    qsort(items, count, sizeof(*items), diagnostic_order);
    size_t kept = 0, group = 0;
    for (size_t i = 0; i < count; ++i) {
        const SqlDiagnosticOrder item = items[i];
        if (kept && (item.line != items[kept - 1].line || item.column != items[kept - 1].column))
            group = kept;
        size_t same = group;
        while (same < kept && !sv_eq(items[same].message, item.message)) ++same;
        if (same == kept) items[kept++] = item;
    }
    return kept;
}

int sql_index_diagnostic_token(const SqlLexTokens *tokens, int token) {
    if (token < 0 || tokens->items[token].type != SQL_TOK_EOF) return token;
    int previous = token - 1;
    while (previous >= 0 && tokens->items[previous].type == SQL_TOK_COMMENT) --previous;
    return previous >= 0 ? previous : token;
}

void sql_schema_names_init(SqlSchemaNames *names) {
    strmap_init(&names->indices, sizeof(size_t));
    str_init(&names->key);
}

void sql_schema_names_free(SqlSchemaNames *names) {
    strmap_free(&names->indices);
    str_free(&names->key);
}

void sql_schema_names_copy(SqlSchemaNames *dest, const SqlSchemaNames *source) {
    if (dest == source) return;
    strmap_clear(&dest->indices);
    for (size_t i = 0; i < strmap_len(&source->indices); ++i) {
        const StrView key = strmap_key_at(&source->indices, i);
        const size_t *index = strmap_value_at(&source->indices, i);
        *(size_t *)strmap_put(&dest->indices, key, NULL) = *index;
    }
}

bool sql_schema_names_add(SqlSchemaNames *names, StrView name, size_t index) {
    bool added;
    size_t *slot = strmap_put(&names->indices, schema_key(&names->key, name), &added);
    if (added) *slot = index;
    return added;
}

size_t sql_schema_names_find(SqlSchemaNames *names, StrView name) {
    const size_t *slot = strmap_get(&names->indices, schema_key(&names->key, name));
    return slot ? *slot : SV_NPOS;
}

void sql_index_matching_columns(const SqlResolveColumn *columns, size_t count, StrView name,
                                SqlJoinTargets *targets) {
    targets->len = 0;
    for (size_t i = 0; i < count; ++i) {
        if (sv_eq_ignore_ascii_case(columns[i].name, name)) array_push(targets, columns[i].target);
    }
}

bool sql_index_write_targets(const SqlResolveColumn *columns, size_t count, StrView name, bool known,
                             SqlJoinTargets *targets) {
    sql_index_matching_columns(columns, count, name, targets);
    return known && !targets->len && !sql_index_is_rowid(name);
}

bool sql_index_view_width(Str *message, StrView name, size_t explicit_columns, size_t actual, bool known) {
    if (!known || !explicit_columns || explicit_columns == actual) return false;
    str_appendf(message, "expected %zu columns for '", explicit_columns);
    str_append(message, name);
    str_appendf(message, "' but got %zu", actual);
    return true;
}

const char *sql_index_drop_object_label(SqlStatementKind kind) {
    switch (kind) {
    case SQL_STMT_DROP_TABLE: return "table";
    case SQL_STMT_DROP_VIEW: return "view";
    case SQL_STMT_DROP_INDEX: return "index";
    case SQL_STMT_DROP_TRIGGER: return "trigger";
    default: return NULL;
    }
}

bool sql_index_alter_references_column(SqlAlterKind kind) {
    return kind == SQL_ALTER_KIND_RENAME_COLUMN || kind == SQL_ALTER_KIND_DROP_COLUMN ||
           kind == SQL_ALTER_KIND_OTHER_ALTER;
}

bool sql_index_pragma_table_argument(StrView pragma) {
    return sv_eq_ignore_ascii_case(pragma, SV_LIT("table_info")) ||
           sv_eq_ignore_ascii_case(pragma, SV_LIT("table_xinfo")) ||
           sv_eq_ignore_ascii_case(pragma, SV_LIT("index_list")) ||
           sv_eq_ignore_ascii_case(pragma, SV_LIT("foreign_key_list"));
}

int sql_index_insertable(const SqlSchemaObjectFields *object, bool local, int statement, size_t count,
                         const void *context, SqlSchemaColumnFieldsFn column_at) {
    if (!object) return (int)count;
    if (object->redeclared || object->kind != SQL_SCHEMA_TABLE) return -1;
    int insertable = 0;
    for (size_t i = 0; i < count; ++i) {
        const SqlSchemaColumnFields *column = column_at(context, i);
        if (!column->hidden && !column->generated &&
            sql_schema_column_visible(local, statement, column->added_at, column->dropped_at)) ++insertable;
    }
    return insertable;
}

bool sql_index_insert_count(Str *message, StrView table, int want, size_t actual, bool known,
                            size_t select_cores, bool explicit_columns) {
    if (want < 0 || !known || actual == (size_t)want || select_cores != 1) return false;
    if (explicit_columns) {
        str_appendf(message, "%zu values for %d columns", actual, want);
    } else {
        str_append_cstr(message, "table ");
        str_append(message, table);
        str_appendf(message, " has %d columns but %zu values were supplied", want, actual);
    }
    return true;
}

bool sql_index_width_mismatch(SqlResultWidth *first, size_t count, bool known) {
    if (!first->seen) {
        *first = (SqlResultWidth){.count = count, .seen = true, .known = known};
        return false;
    }
    return first->known && known && count != first->count;
}

size_t sql_index_cte_reference_snapshot(const SqlCteReferences *refs) { return refs->count; }
void sql_index_cte_reference_add(SqlCteReferences *refs) { ++refs->count; }
void sql_index_cte_reference_restore(SqlCteReferences *refs, size_t snapshot) { refs->count = snapshot; }
bool sql_index_cte_unused(const SqlCteReferences *refs) { return refs->count == 0; }

void sql_index_cte_width_message(Str *out, StrView name, size_t values, size_t columns) {
    str_append_cstr(out, "table ");
    str_append(out, name);
    str_appendf(out, " has %zu values for %zu columns", values, columns);
}

bool sql_index_declare_cte(SqlSchemaNames *names, SqlScopeCteIndices *order, StrView name, size_t index) {
    array_push(order, index);
    return sql_schema_names_add(names, name, index);
}

void sql_index_join_natural(const SqlResolveColumn *right, size_t count, SqlSchemaNames *left,
                            SqlSchemaNames *merged) {
    for (size_t i = 0; i < count; ++i) {
        if (sql_schema_names_find(left, right[i].name) != SV_NPOS)
            sql_schema_names_add(merged, right[i].name, 0);
    }
}

bool sql_index_join_using(const SqlResolveColumn *right, size_t count, SqlSchemaNames *left,
                                 SqlSchemaNames *merged, StrView name, bool left_known, bool right_known,
                                 SqlJoinTargets *targets) {
    sql_schema_names_add(merged, name, 0);
    sql_index_matching_columns(right, count, name, targets);
    const bool missing_left = left_known && sql_schema_names_find(left, name) == SV_NPOS;
    return missing_left || (right_known && !targets->len);
}

StrView sql_index_statement_sql(const SqlLexTokens *tokens, StrView text, int first, int last) {
    if (last > first && tokens->items[last].type == SQL_TOK_SEMI) --last;
    const int start = tokens->items[first].start;
    const int end = tokens->items[last].start + tokens->items[last].len;
    return sv_sub(text, (size_t)start, (size_t)(end - start));
}

SqlAlterColumnsResult sql_index_alter_columns(SqlAlterColumn *columns, size_t count, SqlAlterKind action,
                                              StrView old_name, StrView new_name, int statement) {
    SqlAlterColumnsResult result = {.inherited_from = -1};
    if (action == SQL_ALTER_KIND_ADD_COLUMN || action == SQL_ALTER_KIND_RENAME_COLUMN) {
        for (size_t i = 0; i < count; ++i) {
            if (sv_eq_ignore_ascii_case(columns[i].name, new_name)) return result;
        }
        result.append = true;
    }
    if (action == SQL_ALTER_KIND_DROP_COLUMN || action == SQL_ALTER_KIND_RENAME_COLUMN) {
        for (size_t i = 0; i < count; ++i) {
            if (!sv_eq_ignore_ascii_case(columns[i].name, old_name)) continue;
            if (columns[i].dropped_at < 0) columns[i].dropped_at = statement;
            result.inherited_from = (int)i;
        }
    }
    return result;
}

static bool header_space(char ch) {
    return ch == ' ' || ch == '\t';
}

SqlDatabaseHeaderView sql_index_database_header(const StrView *lines, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        const StrView line = lines[i];
        size_t start = 0;
        while (start < line.len && (header_space(line.ptr[start]) || line.ptr[start] == '\r')) ++start;
        if (start == line.len) continue;
        if (!sv_starts_with(sv_tail(line, start), SV_LIT("--"))) break;
        start += 2;
        while (start < line.len && header_space(line.ptr[start])) ++start;
        if (!sv_eq_ignore_ascii_case(sv_sub(line, start, 9), SV_LIT("database:"))) continue;
        start += 9;
        while (start < line.len && header_space(line.ptr[start])) ++start;
        size_t end = line.len;
        while (end > start && (header_space(line.ptr[end - 1]) || line.ptr[end - 1] == '\r')) --end;
        if (end > start) {
            return (SqlDatabaseHeaderView){sv_sub(line, start, end - start), (int)i, (int)start, (int)end, true};
        }
    }
    return (SqlDatabaseHeaderView){.line = -1};
}

void sql_index_append_schema_sql(Str *script, StrView sql) {
    if (!sql.len) return;
    str_append(script, sql);
    str_append_cstr(script, ";\n");
}

void sql_index_split_lines(StrView text, bool trim_cr, SqlDocumentLines *lines) {
    if (!text.len) text = SV_LIT("");
    size_t start = 0;
    for (size_t end = 0; end < text.len; ++end) {
        if (text.ptr[end] != '\n') continue;
        size_t len = end - start;
        if (trim_cr && len && text.ptr[end - 1] == '\r') --len;
        array_push(lines, sv_make(text.ptr + start, len));
        start = end + 1;
    }
    size_t len = text.len - start;
    if (trim_cr && len && text.ptr[text.len - 1] == '\r') --len;
    array_push(lines, sv_make(text.ptr + start, len));
}

bool sql_index_format_edit(const StrView *lines, size_t count, StrView formatted,
                           SqlByteRange *range, Str *replacement) {
    SqlDocumentLines formatted_lines = {0};
    sql_index_split_lines(formatted, false, &formatted_lines);

    size_t first = 0, old_end = count, new_end = formatted_lines.len;
    const StrView *now = formatted_lines.items;
    while (first < old_end && first < new_end && sv_eq(lines[first], now[first])) ++first;
    if (first == old_end && first == new_end) {
        array_free(&formatted_lines);
        return false;
    }
    while (old_end > first && new_end > first && sv_eq(lines[old_end - 1], now[new_end - 1])) {
        --old_end;
        --new_end;
    }

    *range = (SqlByteRange){(int)first, 0, (int)old_end, 0};
    const bool reaches_end = old_end == count;
    if (reaches_end && count > 0) {
        range->end_line = (int)count - 1;
        range->end_col = (int)lines[count - 1].len;
        if (first > 0 && (new_end == first || first == count)) {
            range->line = (int)first - 1;
            range->col = (int)lines[first - 1].len;
            if (new_end > first) str_push(replacement, '\n');
        }
    }
    if (new_end > first) {
        const char *last = now[new_end - 1].ptr + now[new_end - 1].len;
        if (!reaches_end) ++last;
        str_append(replacement, sv_make(now[first].ptr, (size_t)(last - now[first].ptr)));
    }
    array_free(&formatted_lines);
    return true;
}
