// mep-sql-lsp's features over the semantic index (sql_lsp_analysis.cpp):
// diagnostics, completion, hover, signature help, navigation, rename,
// outline, folding and the formatting adapter. See sql_lsp.h.
#include <algorithm>
#include <cctype>
#include <map>
#include <set>

#include "sql_format.h"
#include "sql_lsp.h"
#include "sql_lsp_index.h"
#include "base/cxx_shim.h"

namespace {

bool IsIdent(SqlTok t) { return t == SqlTok::Id || SqlIsKeyword(t); }

bool IsNameTok(const SqlParse &p, int tok) {
    return sql_index_name_token(&p.tokens, tok);
}

/** @brief A name as SQL text: bare when it is a plain identifier that is not a keyword, else "double-quoted". */
std::string QuoteName(const std::string &n) {
    mepc::OwnedStr out;
    sql_index_quote_name(out.get(), mepc::sv(n));
    return out.str();
}

std::vector<SqlLspObject> AllObjects(const SqlIndex &idx, const SqlLspContext &ctx) {
    std::vector<SqlLspObject> out = idx.local;
    std::set<std::string> seen;
    for (const SqlLspObject &o : out) seen.insert(SqlLower(o.name));
    for (const auto *list : {&ctx.database, &ctx.workspace}) {
        for (const SqlLspObject &o : *list) {
            if (seen.insert(SqlLower(o.name)).second) out.push_back(o);
        }
    }
    return out;
}

const char *KindName(SqlLspObject::Kind k) {
    switch (k) {
        case SqlLspObject::Table: return "table";
        case SqlLspObject::View: return "view";
        case SqlLspObject::Index: return "index";
        case SqlLspObject::Trigger: return "trigger";
        case SqlLspObject::VirtualTable: return "virtual table";
        case SQL_SCHEMA_NO_OBJECT: break;
    }
    return "table";
}

std::string ColumnsBlock(const SqlLspObject &o) {
    std::string out;
    for (const SqlLspColumn &c : o.columns) {
        out += "    " + c.name;
        if (!c.type.empty()) out += " " + c.type;
        if (c.primary_key) out += " PRIMARY KEY";
        if (c.not_null) out += " NOT NULL";
        out += "\n";
    }
    return out;
}

std::string ObjectHover(const SqlLspObject &o) {
    std::string out = "**" + std::string(KindName(o.kind)) + "** `" + o.name + "`";
    if (!o.table.empty()) out += " on `" + o.table + "`";
    if (!o.origin.empty()) out += " (from " + o.origin + ")";
    out += "\n\n";
    if (!o.sql.empty()) {
        out += "```sql\n" + o.sql + "\n```\n";
    } else if (!o.columns.empty()) {
        out += "```\n" + ColumnsBlock(o) + "```\n";
    }
    return out;
}

std::string TypeHover(const SqlParse &p, int first, int last) {
    size_t rowid_notes = 0;
    for (const SqlStmt &st : p.stmts) {
        for (const SqlColumnDef &column : st.coldefs) {
            if (column.type_first == first && column.primary_key &&
                sql_index_type_is_integer(str_view(column.type.c()))) ++rowid_notes;
        }
    }
    mepc::OwnedStr out;
    sql_index_type_hover(out.get(), &p.tokens, str_view(p.text.c()), {first, last}, rowid_notes);
    return out.str();
}

std::string FunctionHover(const SqlLspFunction &function) {
    mepc::OwnedStr out;
    sql_index_function_hover(out.get(), &function);
    return out.str();
}

}  // namespace

// --- Diagnostics -------------------------------------------------------------

std::vector<SqlLspDiagnostic> SqlLspDiagnostics(const std::vector<std::string> &lines, const SqlLspContext &ctx) {
    SqlIndex idx = SqlBuildIndex(lines, ctx);
    std::vector<SqlLspDiagnostic> out;
    for (const SqlSyntaxError &e : idx.parse.errors) {
        SqlLspDiagnostic d;
        int tok = e.tok;
        tok = sql_index_diagnostic_token(&idx.parse.tokens, tok);
        d.range = idx.RangeOf(tok);
        if (d.range.end_line == d.range.line && d.range.end_col == d.range.col) d.range.end_col++;
        d.severity = SqlLspSeverity::Error;
        d.code = e.syntax ? "syntax-error" : "invalid-clause";
        d.message = e.message;
        out.push_back(d);
    }
    for (const SqlLspDiagnostic &d : idx.diags) out.push_back(d);
    if (!ctx.database_problem.empty()) {
        const SqlLspDatabaseHeader h = SqlLspFindDatabaseHeader(lines);
        if (h.found) {
            SqlLspDiagnostic d;
            d.range.line = d.range.end_line = h.line;
            d.range.col = h.col;
            d.range.end_col = h.end_col;
            d.severity = SqlLspSeverity::Information;
            d.code = "database-unavailable";
            d.message = ctx.database_problem + ": schema checks use the document's own DDL only";
            out.push_back(d);
        }
    }
    std::vector<SqlDiagnosticOrder> order;
    order.reserve(out.size());
    for (size_t i = 0; i < out.size(); ++i) {
        const auto &d = out[i];
        order.push_back({d.range.line, d.range.col, mepc::sv(d.message), i});
    }
    const size_t count = sql_index_order_diagnostics(order.data(), order.size());
    std::vector<SqlLspDiagnostic> uniq;
    uniq.reserve(count);
    for (size_t i = 0; i < count; ++i) uniq.push_back(std::move(out[order[i].index]));
    return uniq;
}

std::string SqlLspFormatDiagnostic(const std::string &path, const SqlLspDiagnostic &d) {
    mepc::OwnedStr out;
    sql_index_format_diagnostic(out.get(), mepc::sv(path), d.range, static_cast<int>(d.severity),
                                mepc::sv(d.code), mepc::sv(d.message));
    return out.str();
}

bool SqlLspDiagnosticFails(const SqlLspDiagnostic &d) {
    return sql_index_diagnostic_fails(static_cast<int>(d.severity));
}

// --- Completion --------------------------------------------------------------

namespace {

struct CompletionScope {
    // FROM-clause sources of the statement around the cursor: (qualifier, table/CTE name)
    std::vector<std::pair<std::string, std::string>> sources;
    // CTE names and the columns they declare (or select)
    std::vector<std::pair<std::string, std::vector<std::string>>> ctes;
};

/** @brief Token-level scan of a statement for its tables and aliases, including incomplete SQL. */
CompletionScope ScanScope(const SqlParse &p, int first, int end) {
    struct Scan {
        SqlCompletionScope scope{};
        ~Scan() { sql_index_completion_free(&scope); }
    } scan;
    sql_index_completion_scan(&p.tokens, first, end, &scan.scope);
    CompletionScope result;
    for (size_t i = 0; i < scan.scope.sources.len; ++i) {
        const SqlCompletionSource entry = scan.scope.sources.items[i];
        result.sources.emplace_back(SqlLower(SqlDequote(p.Text(entry.alias))), SqlDequote(p.Text(entry.name)));
    }
    for (size_t i = 0; i < scan.scope.ctes.len; ++i) {
        const SqlCompletionCte entry = scan.scope.ctes.items[i];
        std::vector<std::string> columns;
        for (size_t j = 0; j < entry.column_count; ++j)
            columns.push_back(SqlDequote(p.Text(scan.scope.columns.items[entry.first_column + j])));
        result.ctes.emplace_back(SqlDequote(p.Text(entry.name)), std::move(columns));
    }
    return result;
}

const char *const kStatementStarts[] = {
    "SELECT", "INSERT INTO", "UPDATE", "DELETE FROM", "WITH", "CREATE TABLE", "CREATE VIEW", "CREATE INDEX",
    "CREATE UNIQUE INDEX", "CREATE TRIGGER", "CREATE VIRTUAL TABLE", "DROP TABLE", "DROP VIEW", "DROP INDEX",
    "DROP TRIGGER", "ALTER TABLE", "PRAGMA", "BEGIN", "COMMIT", "ROLLBACK", "SAVEPOINT", "RELEASE", "ATTACH",
    "DETACH", "VACUUM", "REINDEX", "ANALYZE", "EXPLAIN", "EXPLAIN QUERY PLAN", "REPLACE INTO", "VALUES",
};

const char *const kClauseKeywords[] = {
    "FROM", "WHERE", "GROUP BY", "HAVING", "ORDER BY", "LIMIT", "OFFSET", "JOIN", "LEFT JOIN", "INNER JOIN",
    "CROSS JOIN", "NATURAL JOIN", "ON", "USING", "AS", "AND", "OR", "NOT", "IN", "IS", "IS NOT", "NULL", "LIKE",
    "GLOB", "BETWEEN", "EXISTS", "CASE", "WHEN", "THEN", "ELSE", "END", "DISTINCT", "UNION", "UNION ALL",
    "INTERSECT", "EXCEPT", "ASC", "DESC", "NULLS FIRST", "NULLS LAST", "CAST", "COLLATE", "ESCAPE", "OVER",
    "PARTITION BY", "FILTER", "WINDOW", "RETURNING", "SET", "VALUES", "DEFAULT VALUES", "ON CONFLICT", "DO NOTHING",
    "DO UPDATE SET", "TRUE", "FALSE", "CURRENT_DATE", "CURRENT_TIME", "CURRENT_TIMESTAMP",
};

const char *const kDdlKeywords[] = {
    "INTEGER", "TEXT", "REAL", "BLOB", "NUMERIC", "ANY", "PRIMARY KEY", "AUTOINCREMENT", "NOT NULL", "UNIQUE",
    "CHECK", "DEFAULT", "COLLATE", "REFERENCES", "FOREIGN KEY", "ON DELETE", "ON UPDATE", "CASCADE", "SET NULL",
    "RESTRICT", "NO ACTION", "CONSTRAINT", "GENERATED ALWAYS AS", "STORED", "VIRTUAL", "WITHOUT ROWID", "STRICT",
    "IF NOT EXISTS",
};

}  // namespace

std::vector<SqlLspCompletionItem> SqlLspCompletions(const std::vector<std::string> &lines, int line, int col,
                                                    const SqlLspContext &ctx) {
    std::vector<SqlLspCompletionItem> out;
    if (line < 0 || static_cast<size_t>(line) >= lines.size()) return out;
    const std::string &l = lines[static_cast<size_t>(line)];
    if (col > static_cast<int>(l.size())) col = static_cast<int>(l.size());
    int start = col;
    auto word_char = [](char c) {
        const unsigned char u = static_cast<unsigned char>(c);
        return u >= 0x80 || u == '_' || u == '$' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
               (c >= '0' && c <= '9');
    };
    while (start > 0 && word_char(l[static_cast<size_t>(start - 1)])) start--;
    const std::string prefix = SqlLower(l.substr(static_cast<size_t>(start), static_cast<size_t>(col - start)));

    SqlIndex idx = SqlBuildIndex(lines, ctx);
    const SqlParse &p = idx.parse;
    const int off = idx.lines.Offset(line, start);
    // Inside a comment or string: nothing.
    for (const SqlToken &t : p.tokens) {
        if (t.start < off && off < t.start + t.len && (t.type == SqlTok::Comment || t.type == SqlTok::String)) {
            return out;
        }
    }
    const int chunk = sql_index_chunk_at(&p.chunks, off);
    int first = 0, end = static_cast<int>(p.tokens.size()) - 1;
    if (chunk >= 0) {
        first = p.chunks[static_cast<size_t>(chunk)].first_tok;
        end = p.chunks[static_cast<size_t>(chunk)].end_tok;
    }
    // The significant tokens before the word being typed.
    std::vector<int> before;
    for (int i = first; i < end; i++) {
        const SqlToken &t = p.tokens[static_cast<size_t>(i)];
        if (t.start >= off) break;
        if (t.type == SqlTok::Comment || t.type == SqlTok::Eof) continue;
        before.push_back(i);
    }
    auto tt = [&](size_t back) {
        return back < before.size() ? p.tokens[static_cast<size_t>(before[before.size() - 1 - back])].type
                                    : SqlTok::Eof;
    };
    const std::vector<SqlLspObject> objects = AllObjects(idx, ctx);
    const CompletionScope scope = ScanScope(p, first, end);
    std::set<std::string> seen;
    auto add = [&](const std::string &label, SqlLspKind kind, const std::string &detail, const std::string &doc,
                   const std::string &insert = std::string()) {
        if (!prefix.empty() && SqlLower(label).rfind(prefix, 0) != 0) return;
        if (!seen.insert(label + "\x01" + std::to_string(static_cast<int>(kind))).second) return;
        SqlLspCompletionItem it;
        it.label = label;
        it.insert_text = insert.empty() ? label : insert;
        it.kind = kind;
        it.detail = detail;
        it.documentation = doc;
        it.replace_start = start;
        it.replace_end = col;
        out.push_back(it);
    };
    auto table_columns = [&](const std::string &name, std::vector<std::pair<std::string, std::string>> *cols) {
        const std::string ln = SqlLower(name);
        for (const auto &c : scope.ctes) {
            if (SqlLower(c.first) == ln) {
                for (const std::string &n : c.second) cols->emplace_back(n, "");
                if (!c.second.empty()) return true;
            }
        }
        for (const SqlLspObject &o : objects) {
            if (SqlLower(o.name) != ln) continue;
            for (const SqlLspColumn &c : o.columns) cols->emplace_back(c.name, c.type);
            return true;
        }
        std::vector<std::string> fcols;
        if (SqlTableFunctionColumns(ln, &fcols)) {
            for (const std::string &n : fcols) cols->emplace_back(n, "");
            return true;
        }
        return false;
    };
    auto add_tables = [&]() {
        for (const auto &c : scope.ctes) add(c.first, SqlLspKind::Struct, "CTE", "");
        for (const SqlLspObject &o : objects) {
            if (o.kind == SqlLspObject::Index || o.kind == SqlLspObject::Trigger) continue;
            add(o.name, o.kind == SqlLspObject::View ? SqlLspKind::Interface : SqlLspKind::Class, KindName(o.kind),
                ColumnsBlock(o), QuoteName(o.name));
        }
    };

    // `qualifier.` : the columns of that alias / table / CTE.
    if (tt(0) == SqlTok::Dot && before.size() >= 2 && IsNameTok(p, before[before.size() - 2])) {
        const std::string q = SqlLower(SqlDequote(p.Text(before[before.size() - 2])));
        std::string table = q;
        for (const auto &s : scope.sources) {
            if (s.first == q) table = s.second;
        }
        if (q == "new" || q == "old" || q == "excluded") {
            for (int i = first; i < end; i++) {
                const SqlTok t = p.tokens[static_cast<size_t>(i)].type;
                if ((t == SqlTok::On || t == SqlTok::Into) && i + 1 < end && IsNameTok(p, i + 1)) {
                    table = SqlDequote(p.Text(i + 1));
                    break;
                }
            }
        }
        std::vector<std::pair<std::string, std::string>> cols;
        table_columns(table, &cols);
        for (const auto &c : cols) add(c.first, SqlLspKind::Field, c.second.empty() ? table : c.second + " — " + table, "", QuoteName(c.first));
        return out;
    }
    const SqlTok prev = tt(0);
    // Table positions.
    if (prev == SqlTok::From || prev == SqlTok::Join || prev == SqlTok::Into || prev == SqlTok::Update ||
        (prev == SqlTok::Table && tt(1) != SqlTok::Create && tt(1) != SqlTok::Temp && tt(1) != SqlTok::Virtual) ||
        (prev == SqlTok::View && tt(1) == SqlTok::Drop) || (prev == SqlTok::On && (tt(2) == SqlTok::Index || tt(3) == SqlTok::Index ||
                                                                                     tt(1) == SqlTok::Insert || tt(1) == SqlTok::Update ||
                                                                                     tt(1) == SqlTok::Delete || tt(1) == SqlTok::Of)) ||
        prev == SqlTok::References || (prev == SqlTok::Comma && [&] {
            for (size_t b = 0; b < before.size(); b++) {
                const SqlTok bt = tt(b);
                if (bt == SqlTok::From) return true;
                if (bt == SqlTok::Select || bt == SqlTok::Where || bt == SqlTok::LP || bt == SqlTok::RP ||
                    bt == SqlTok::Set || bt == SqlTok::On || bt == SqlTok::Group || bt == SqlTok::Order)
                    return false;
            }
            return false;
        }()) ||
        (prev == SqlTok::Exists && tt(1) == SqlTok::If && (tt(2) == SqlTok::Table || tt(2) == SqlTok::View))) {
        add_tables();
        if (prev == SqlTok::From || prev == SqlTok::Join || prev == SqlTok::Comma) {
            size_t n = 0;
            const SqlLspFunction *fs = SqlLspFunctionTable(&n);
            (void)fs;
            for (const char *f : {"json_each", "json_tree", "generate_series", "pragma_table_info"}) {
                add(f, SqlLspKind::Function, "table-valued function", "", std::string(f) + "(");
            }
        }
        return out;
    }
    if ((prev == SqlTok::Index || prev == SqlTok::Trigger || prev == SqlTok::View) && tt(1) == SqlTok::Drop) {
        for (const SqlLspObject &o : objects) {
            const bool want = (prev == SqlTok::Index && o.kind == SqlLspObject::Index) ||
                              (prev == SqlTok::Trigger && o.kind == SqlLspObject::Trigger) ||
                              (prev == SqlTok::View && o.kind == SqlLspObject::View);
            if (want) add(o.name, SqlLspKind::Reference, KindName(o.kind), "", QuoteName(o.name));
        }
        return out;
    }
    if (prev == SqlTok::Pragma || (prev == SqlTok::Dot && tt(2) == SqlTok::Pragma)) {
        size_t n = 0;
        const SqlLspPragma *ps = SqlLspPragmaTable(&n);
        for (size_t i = 0; i < n; i++) add(ps[i].name, SqlLspKind::Property, "PRAGMA", ps[i].doc);
        return out;
    }
    // A statement's start.
    if (before.empty() || prev == SqlTok::Semi || prev == SqlTok::Begin || prev == SqlTok::Explain ||
        prev == SqlTok::Plan) {
        for (const char *k : kStatementStarts) {
            const SqlLspKeywordDoc *d = SqlLspFindKeywordDoc(k);
            add(k, SqlLspKind::Keyword, "statement", d ? d->doc : "");
        }
        return out;
    }
    // INSERT INTO t ( ... : the target's columns. UPDATE t SET ...: likewise.
    {
        int depth = 0;
        for (size_t b = 0; b < before.size(); b++) {
            const SqlTok bt = tt(b);
            if (bt == SqlTok::RP) depth++;
            if (bt == SqlTok::LP) {
                if (depth == 0 && b + 1 < before.size() && IsNameTok(p, before[before.size() - 2 - b]) &&
                    b + 2 < before.size() && tt(b + 2) == SqlTok::Into) {
                    std::vector<std::pair<std::string, std::string>> cols;
                    const std::string table = SqlDequote(p.Text(before[before.size() - 2 - b]));
                    table_columns(table, &cols);
                    for (const auto &c : cols) add(c.first, SqlLspKind::Field, c.second, "", QuoteName(c.first));
                    return out;
                }
                if (depth > 0) depth--;
            }
        }
    }
    bool ddl = false;
    for (size_t b = 0; b < before.size(); b++) {
        if (tt(b) == SqlTok::Create && b + 1 <= before.size()) {
            ddl = tt(b == 0 ? 0 : b - 1) == SqlTok::Table || (b >= 2 && tt(b - 2) == SqlTok::Table);
        }
    }
    // An expression: the sources' columns, then functions and keywords.
    for (const auto &s : scope.sources) {
        std::vector<std::pair<std::string, std::string>> cols;
        table_columns(s.second, &cols);
        for (const auto &c : cols) {
            add(c.first, SqlLspKind::Field, (c.second.empty() ? "" : c.second + " — ") + s.second, "",
                QuoteName(c.first));
        }
        if (s.first != SqlLower(s.second)) add(s.first, SqlLspKind::Variable, "alias of " + s.second, "");
    }
    if (ddl) {
        for (const char *k : kDdlKeywords) add(k, SqlLspKind::Keyword, "", "");
    }
    size_t n = 0;
    const SqlLspFunction *fs = SqlLspFunctionTable(&n);
    for (size_t i = 0; i < n; i++) {
        std::string sig = fs[i].signatures;
        const size_t nl = sig.find('\n');
        if (nl != std::string::npos) sig = sig.substr(0, nl);
        add(fs[i].name, SqlLspKind::Function, sig, fs[i].doc, std::string(fs[i].name) + "(");
    }
    for (const char *k : kClauseKeywords) add(k, SqlLspKind::Keyword, "", "");
    if (scope.sources.empty()) add_tables();
    return out;
}

// --- Hover -------------------------------------------------------------------

SqlLspHoverInfo SqlLspHover(const std::vector<std::string> &lines, int line, int col, const SqlLspContext &ctx) {
    SqlLspHoverInfo h;
    SqlIndex idx = SqlBuildIndex(lines, ctx);
    const SqlParse &p = idx.parse;
    const int tok = idx.TokAt(line, col);
    if (tok < 0) return h;
    const SqlTok type = p.tokens[static_cast<size_t>(tok)].type;
    if (type == SqlTok::Comment || type == SqlTok::Eof) return h;
    h.range = idx.RangeOf(tok);
    for (const SqlIdxOcc &o : idx.occs) {
        if (o.tok != tok) continue;
        const SqlIdxTarget &t = idx.targets[static_cast<size_t>(o.target)];
        switch (t.kind) {
            case SqlIdxTarget::Object:
                h.text = ObjectHover(*t.object);
                break;
            case SqlIdxTarget::Column: {
                const SqlLspColumn &c = t.object->columns[static_cast<size_t>(t.column)];
                h.text = "**column** `" + t.table + "." + c.name + "`" + (c.type.empty() ? "" : " " + c.type) +
                         (c.primary_key ? " PRIMARY KEY" : "") + (c.not_null ? " NOT NULL" : "");
                if (!t.object->origin.empty()) h.text += "\n\nfrom " + t.object->origin;
                break;
            }
            case SqlIdxTarget::Cte:
            case SqlIdxTarget::Alias: {
                h.text = (t.kind == SqlIdxTarget::Cte ? "**CTE** `" : "**alias** `") + t.name + "`";
                if (t.kind == SqlIdxTarget::Alias) h.text += " for `" + t.table + "`";
                if (!t.columns.empty()) {
                    h.text += "\n\ncolumns: ";
                    for (size_t i = 0; i < t.columns.size(); i++) h.text += (i ? ", " : "") + t.columns[i];
                }
                break;
            }
            case SqlIdxTarget::CteColumn:
                h.text = "**column** `" + t.name + "` of CTE `" + t.table + "`";
                break;
            case SqlIdxTarget::ResultAlias:
                h.text = "**result column** `" + t.name + "`";
                break;
            case SqlIdxTarget::Window:
                h.text = "**window** `" + t.name + "`";
                break;
        }
        h.found = !h.text.empty();
        return h;
    }
    // A type name (column definition or CAST): SQLite's affinity rules. Type words are plain identifiers,
    // and one with a size looks like a function call (DECIMAL(10, 2)), so this comes first.
    if (type == SqlTok::Id || type == SqlTok::String) {
        for (const auto &span : p.type_spans) {
            if (tok < span.first || tok > span.second) continue;
            h.text = TypeHover(p, span.first, span.second);
            h.found = true;
            return h;
        }
    }
    // STRICT and the ROWID of WITHOUT ROWID are table options SQLite matches by name, not keywords.
    if (type == SqlTok::Id) {
        const std::string w = SqlLower(std::string(p.Text(tok)));
        for (const SqlStmt &st : p.stmts) {
            if (st.kind != SqlStmt::CreateTable || tok < st.first || tok > st.last) continue;
            int body_end = st.first;
            if (!st.coldefs.empty()) body_end = std::max(body_end, st.coldefs.back().last);
            if (!st.constraints.empty()) body_end = std::max(body_end, st.constraints.back().last);
            const SqlLspKeywordDoc *d = nullptr;
            if (tok > body_end && w == "strict" && st.strict) d = SqlLspFindKeywordDoc("strict");
            if (tok > body_end && w == "rowid" && st.without_rowid) d = SqlLspFindKeywordDoc("without rowid");
            if (d) {
                h.text = "```sql\n" + std::string(d->synopsis) + "\n```\n\n" + d->doc;
                h.found = true;
                return h;
            }
            break;
        }
    }
    // A function call?
    int next = tok + 1;
    while (static_cast<size_t>(next) < p.tokens.size() && p.tokens[static_cast<size_t>(next)].type == SqlTok::Comment) next++;
    const std::string word(p.Text(tok));
    if (IsIdent(type) && static_cast<size_t>(next) < p.tokens.size() &&
        p.tokens[static_cast<size_t>(next)].type == SqlTok::LP) {
        if (const SqlLspFunction *f = SqlLspFindFunction(word)) {
            h.text = FunctionHover(*f);
            h.found = true;
            return h;
        }
    }
    int prev = tok - 1;
    while (prev >= 0 && p.tokens[static_cast<size_t>(prev)].type == SqlTok::Comment) prev--;
    if (prev >= 0 && p.tokens[static_cast<size_t>(prev)].type == SqlTok::Pragma && IsIdent(type)) {
        if (const SqlLspPragma *pr = SqlLspFindPragma(SqlLower(word))) {
            h.text = "```sql\n" + std::string(pr->signatures) + "\n```\n\n" + pr->doc;
            h.found = true;
            return h;
        }
    }
    if (SqlIsKeyword(type)) {
        auto skip = [&](int t, int step) {
            while (t >= 0 && static_cast<size_t>(t) < p.tokens.size() &&
                   p.tokens[static_cast<size_t>(t)].type == SqlTok::Comment)
                t += step;
            return t;
        };
        auto word_at = [&](int t) {
            return t >= 0 && static_cast<size_t>(t) < p.tokens.size() && SqlIsKeyword(p.tokens[static_cast<size_t>(t)].type)
                       ? SqlLower(std::string(p.Text(t)))
                       : std::string();
        };
        const std::string w = SqlLower(word);
        const int prev2 = prev >= 0 ? skip(prev - 1, -1) : -1;
        const int next2 = skip(next + 1, 1);
        const std::string before2 = word_at(prev2), before = word_at(prev), after = word_at(next),
                          after2 = word_at(next2);
        const SqlLspKeywordDoc *d = nullptr;
        // BEGIN/END of a trigger body and END of a CASE are not the transaction statements.
        if (w == "begin" || w == "end") {
            for (const SqlStmt &st : p.stmts) {
                if (tok < st.first || tok > st.last) continue;
                if (st.kind == SqlStmt::CreateTrigger) d = SqlLspFindKeywordDoc("create trigger");
                if (w == "end") {
                    int depth = 0;
                    for (int t = tok - 1; t >= st.first && !d; t--) {
                        const SqlTok tt = p.tokens[static_cast<size_t>(t)].type;
                        if (tt == SqlTok::End) depth++;
                        else if (tt == SqlTok::Case && depth-- == 0) d = SqlLspFindKeywordDoc("case");
                    }
                }
                break;
            }
        }
        // The longest phrase around the word that has an entry: three words, then two, then the word
        // alone ("IF NOT EXISTS", "NOT NULL", "PRIMARY KEY", "GROUP BY", ...). A phrase is only tried
        // when every word of it is a keyword.
        auto phrase = [&](std::initializer_list<const std::string *> words) -> const SqlLspKeywordDoc * {
            std::string s;
            for (const std::string *x : words) {
                if (x->empty()) return nullptr;
                s += (s.empty() ? "" : " ") + *x;
            }
            return SqlLspFindKeywordDoc(s);
        };
        if (!d) d = phrase({&before2, &before, &w});
        if (!d) d = phrase({&before, &w, &after});
        if (!d) d = phrase({&w, &after, &after2});
        if (!d) d = phrase({&before, &w});
        if (!d) d = phrase({&w, &after});
        if (!d) d = SqlLspFindKeywordDoc(w);
        if (d) {
            h.text = "```sql\n" + std::string(d->synopsis) + "\n```\n\n" + d->doc;
            h.found = true;
            return h;
        }
    }
    if (IsIdent(type)) {
        // A table name in a position the resolver did not see (a broken statement): look it up.
        const std::string ln = SqlLower(SqlDequote(word));
        for (const SqlLspObject &o : AllObjects(idx, ctx)) {
            if (SqlLower(o.name) == ln) {
                h.text = ObjectHover(o);
                h.found = true;
                return h;
            }
        }
    }
    return h;
}

// --- Signature help ------------------------------------------------------------

SqlLspSignatureHelp SqlLspSignatureAt(const std::vector<std::string> &lines, int line, int col) {
    SqlLspSignatureHelp help;
    const std::string text = SqlJoinLines(lines);
    const int offset = SqlLineIndex(text).Offset(line, col);
    struct Scan {
        SqlSignatureScan value{};
        ~Scan() { sql_index_signature_free(&value); }
    } scan;
    help.found = sql_index_signature(sv_make(text.data(), static_cast<size_t>(offset)), &scan.value);
    if (scan.value.documentation) help.documentation = scan.value.documentation;
    help.active_param = scan.value.active_param;
    help.active_signature = scan.value.active_signature;
    for (size_t i = 0; i < scan.value.signatures.len; ++i) {
        const SqlSignatureLine signature = scan.value.signatures.items[i];
        SqlLspSignature entry;
        entry.label.assign(signature.label.ptr, signature.label.len);
        for (size_t j = 0; j < signature.parameter_count; ++j) {
            const StrView parameter = scan.value.parameters.items[signature.first_parameter + j];
            entry.params.emplace_back(parameter.ptr, parameter.len);
        }
        help.signatures.push_back(std::move(entry));
    }
    return help;
}

// --- Navigation --------------------------------------------------------------

namespace {

const SqlIdxTarget *TargetAt(const SqlIndex &idx, int line, int col) {
    const int o = idx.OccAt(line, col);
    if (o < 0) return nullptr;
    return &idx.targets[static_cast<size_t>(idx.occs[static_cast<size_t>(o)].target)];
}

}  // namespace

std::vector<SqlLspLocation> SqlLspDefinition(const std::vector<std::string> &lines, int line, int col,
                                             const SqlLspContext &ctx) {
    std::vector<SqlLspLocation> out;
    SqlIndex idx = SqlBuildIndex(lines, ctx);
    const SqlIdxTarget *t = TargetAt(idx, line, col);
    if (!t) return out;
    if (t->decl_tok >= 0) {
        SqlLspLocation loc;
        loc.range = idx.RangeOf(t->decl_tok);
        out.push_back(loc);
        return out;
    }
    if (t->kind == SqlIdxTarget::Object && t->object && t->object->has_range && !t->object->uri.empty()) {
        out.push_back({t->object->uri, t->object->range});
    } else if (t->kind == SqlIdxTarget::Column && t->object) {
        const SqlLspColumn &c = t->object->columns[static_cast<size_t>(t->column)];
        if (c.has_range && !c.uri.empty()) {
            out.push_back({c.uri, c.range});
        } else if (t->object->has_range && !t->object->uri.empty()) {
            out.push_back({t->object->uri, t->object->range});
        }
    }
    return out;
}

std::vector<SqlLspReference> SqlLspReferences(const std::vector<std::string> &lines, int line, int col,
                                              const SqlLspContext &ctx) {
    std::vector<SqlLspReference> out;
    SqlIndex idx = SqlBuildIndex(lines, ctx);
    const int o = idx.OccAt(line, col);
    if (o < 0) return out;
    const int target = idx.occs[static_cast<size_t>(o)].target;
    SqlParseArray<SqlIdxOccurrences> references;
    sql_index_references(&idx.occs, target, idx.targets[static_cast<size_t>(target)].decl_tok, &references);
    out.reserve(references.size());
    for (const SqlIdxOcc &entry : references) {
        SqlLspReference reference;
        reference.range = idx.RangeOf(entry.tok);
        reference.is_definition = entry.is_def;
        reference.is_write = entry.is_write;
        out.push_back(reference);
    }
    return out;
}

namespace {

/** @brief Why the target cannot be renamed here ("" when it can). */
std::string RenameProblem(const SqlIndex &idx, const SqlIdxTarget &t) {
    if (t.decl_tok < 0) {
        if (t.object && !t.object->origin.empty()) return "`" + t.name + "` is declared in " + t.object->origin;
        return "`" + t.name + "` is not declared in this document";
    }
    if (t.kind == SqlIdxTarget::CteColumn) {
        for (const SqlIdxOcc &o : idx.occs) {
            if (o.tok == t.decl_tok && idx.targets[static_cast<size_t>(o.target)].key != t.key &&
                idx.targets[static_cast<size_t>(o.target)].kind != SqlIdxTarget::ResultAlias) {
                return "`" + t.name + "` is a column the CTE selects from `" +
                       idx.targets[static_cast<size_t>(o.target)].table + "`: give it an alias to rename it";
            }
        }
    }
    return std::string();
}

}  // namespace

SqlLspRenameTarget SqlLspPrepareRename(const std::vector<std::string> &lines, int line, int col,
                                       const SqlLspContext &ctx) {
    SqlLspRenameTarget r;
    SqlIndex idx = SqlBuildIndex(lines, ctx);
    const int o = idx.OccAt(line, col);
    if (o < 0) return r;
    const SqlIdxTarget &t = idx.targets[static_cast<size_t>(idx.occs[static_cast<size_t>(o)].target)];
    if (!RenameProblem(idx, t).empty()) return r;
    r.found = true;
    r.range = idx.RangeOf(idx.occs[static_cast<size_t>(o)].tok);
    r.placeholder = t.name;
    return r;
}

std::vector<SqlLspTextEdit> SqlLspRename(const std::vector<std::string> &lines, int line, int col,
                                         const std::string &new_name, std::string *error, const SqlLspContext &ctx) {
    std::vector<SqlLspTextEdit> edits;
    SqlIndex idx = SqlBuildIndex(lines, ctx);
    const int o = idx.OccAt(line, col);
    if (o < 0) {
        if (error) *error = "no table, column, CTE, alias or window here";
        return edits;
    }
    const int target = idx.occs[static_cast<size_t>(o)].target;
    const SqlIdxTarget &t = idx.targets[static_cast<size_t>(target)];
    const std::string problem = RenameProblem(idx, t);
    if (!problem.empty()) {
        if (error) *error = problem;
        return edits;
    }
    if (new_name.empty()) {
        if (error) *error = "the new name is empty";
        return edits;
    }
    const std::string text = QuoteName(new_name);
    SqlParseArray<SqlIdxOccurrences> references;
    sql_index_references(&idx.occs, target, t.decl_tok, &references);
    edits.reserve(references.size());
    for (const SqlIdxOcc &entry : references) {
        SqlLspTextEdit e;
        e.range = idx.RangeOf(entry.tok);
        e.new_text = text;
        edits.push_back(std::move(e));
    }
    return edits;
}

// --- Outline / folding --------------------------------------------------------

std::vector<SqlLspSymbol> SqlLspSymbols(const std::vector<std::string> &lines) {
    std::vector<SqlLspSymbol> out;
    SqlParse p = SqlParseScript(SqlBlankDotCommands(SqlJoinLines(lines)));
    SqlLineIndex li(p.text);
    auto range = [&](int a, int b) {
        const SqlToken &ta = p.tokens[static_cast<size_t>(a)];
        const SqlToken &tb = p.tokens[static_cast<size_t>(b)];
        return li.Range(ta.start, tb.start + tb.len);
    };
    for (const SqlStmt &st : p.stmts) {
        if (st.kind == SqlStmt::Empty || st.first < 0) continue;
        SqlLspSymbol s;
        s.range = range(st.first, std::max(st.first, st.last));
        StrView related{};
        const bool has_select_source = st.kind == SqlStmt::Select && st.select && !st.select->cores.empty() &&
                                       !st.select->cores.front().from.empty();
        if (has_select_source) {
            related = mepc::sv(st.select->cores.front().from.front().name.text.view());
        } else if (st.kind == SqlStmt::CreateVirtualTable) {
            related = mepc::sv(st.module.text.view());
        } else if (st.kind == SqlStmt::CreateIndex || st.kind == SqlStmt::CreateTrigger) {
            related = mepc::sv(st.on_table.text.view());
        }
        mepc::OwnedStr label, detail;
        int sel = st.first;
        s.kind = static_cast<SqlLspSymbolKind>(sql_index_outline_statement(
            &p.tokens, str_view(p.text.c()), &st, st.name.ok() ? st.name.tok : -1,
            mepc::sv(st.name.text.view()), related, has_select_source, label.get(), detail.get(), &sel));
        if (!label.get()->len) continue;
        s.name = label.str();
        s.detail = detail.str();
        s.sel_range = range(sel, sel);
        out.push_back(s);
        const int parent = static_cast<int>(out.size()) - 1;
        if (st.kind == SqlStmt::CreateTable) {
            for (const SqlColumnDef &cd : st.coldefs) {
                SqlLspSymbol c;
                c.name = cd.name.text;
                c.detail = cd.type;
                c.kind = SqlLspSymbolKind::Field;
                c.range = range(cd.first >= 0 ? cd.first : cd.name.tok, cd.last >= 0 ? cd.last : cd.name.tok);
                c.sel_range = range(cd.name.tok, cd.name.tok);
                c.parent = parent;
                out.push_back(c);
            }
        }
        const SqlWith *with = st.with ? st.with.get() : (st.select && st.select->with ? st.select->with.get() : nullptr);
        if (with) {
            for (const SqlCte &cte : with->ctes) {
                SqlLspSymbol c;
                c.name = cte.name.text;
                c.detail = "CTE";
                c.kind = SqlLspSymbolKind::Variable;
                c.range = range(cte.first >= 0 ? cte.first : cte.name.tok, cte.last >= 0 ? cte.last : cte.name.tok);
                c.sel_range = range(cte.name.tok, cte.name.tok);
                c.parent = parent;
                out.push_back(c);
            }
        }
    }
    return out;
}

std::vector<SqlLspFold> SqlLspFolds(const std::vector<std::string> &lines) {
    const std::string text = SqlBlankDotCommands(SqlJoinLines(lines));
    SqlParseArray<SqlFoldRanges> ranges;
    sql_index_folds(mepc::sv(text), &ranges);
    std::vector<SqlLspFold> out;
    out.reserve(ranges.size());
    for (const SqlFoldRange &range : ranges)
        out.push_back({range.start_line, range.end_line, range.comment ? "comment" : ""});
    return out;
}

// --- Formatting ----------------------------------------------------------------

std::vector<SqlLspTextEdit> SqlLspFormat(const std::vector<std::string> &lines, int indent_width, bool tabs,
                                         std::string *error) {
    std::vector<SqlLspTextEdit> edits;
    sqlfmt::Options opts;
    opts.indent_width = indent_width > 0 ? indent_width : 4;
    opts.use_tabs = tabs;
    const sqlfmt::Result r = sqlfmt::Format(SqlJoinLines(lines), opts);
    if (!r.ok) {
        if (error) {
            *error = r.error_line >= 0 ? "line " + std::to_string(r.error_line + 1) + ": " + r.error : r.error;
        }
        return edits;
    }
    std::vector<StrView> original;
    original.reserve(lines.size());
    for (const std::string &line : lines) original.push_back(mepc::sv(line));
    SqlLspTextEdit edit;
    mepc::OwnedStr replacement;
    if (sql_index_format_edit(original.data(), original.size(), mepc::sv(r.text),
                              &edit.range, replacement.get())) {
        edit.new_text = replacement.str();
        edits.push_back(std::move(edit));
    }
    return edits;
}
