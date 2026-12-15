// Name resolution for mep-sql-lsp: see sql_lsp_index.h.
//
// What a name in a statement can mean, in the order SQLite looks:
//   - in FROM / INSERT INTO / UPDATE / ... : a CTE in scope, else a schema
//     object (the document's own DDL first, then the `-- database:` file,
//     then the workspace's other .sql files);
//   - a column: the FROM sources of the innermost SELECT that has one with
//     that name (two sources with it is "ambiguous"), then the enclosing
//     SELECTs (a correlated subquery), then the result-column aliases --
//     SQLite accepts those in WHERE, GROUP BY, HAVING and ORDER BY;
//   - NEW / OLD in a trigger, `excluded` in an upsert.
//
// The checks that need the schema calibrate themselves to what is known
// (help/sql-lsp.org): an unknown table is only reported when the document
// declares tables itself or a database was read, and an unknown column only
// when every table in scope has known columns; a statement with a syntax
// error is not resolved at all.
#include <algorithm>

#include "sql_lsp_index.h"

#include "base/cxx_shim.h"

std::string SqlLower(const std::string &s) {
    std::string out = s;
    for (char &c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

std::string SqlJoinLines(const std::vector<std::string> &lines) {
    std::string text;
    for (size_t i = 0; i < lines.size(); i++) {
        if (i) text += '\n';
        text += lines[i];
    }
    return text;
}

SqlLspRange SqlIndex::RangeOf(int tok) const {
    if (tok < 0 || static_cast<size_t>(tok) >= parse.tokens.size()) return {};
    const SqlToken &token = parse.tokens[static_cast<size_t>(tok)];
    return lines.Range(token.start, token.start + token.len);
}

int SqlIndex::TokAt(int line, int col) const {
    return sql_index_token_at(&parse.tokens, lines.Offset(line, col));
}

int SqlIndex::OccAt(int line, int col) const {
    return sql_index_occurrence_at(&parse.tokens, &occs, lines.Offset(line, col));
}

bool SqlIsSystemTable(const std::string &name) {
    return sql_index_system_table(mepc::sv(name));
}

bool SqlTableFunctionColumns(const std::string &name, std::vector<std::string> *cols) {
    size_t count;
    const char *const *columns = sql_index_table_function(mepc::sv(name), &count);
    if (!columns) return false;
    cols->assign(columns, columns + count);
    return true;
}

namespace {

/** @brief A virtual table's columns, from its module arguments, when the module is one whose arguments are columns. */
bool VtabColumns(const SqlParse &p, const SqlStmt &st, std::vector<SqlLspColumn> *cols) {
    struct Columns {
        SqlVirtualColumns rows{};
        ~Columns() { sql_index_virtual_columns_free(&rows); }
    } columns;
    const bool known = sql_index_virtual_columns(&p.tokens, str_view(p.text.c()), str_view(st.module.text.c()),
                                                  str_view(st.name.text.c()), st.module_args.begin(),
                                                  st.module_args.size(), &columns.rows);
    for (size_t i = 0; i < columns.rows.len; ++i) {
        const SqlVirtualColumn &row = columns.rows.items[i];
        SqlLspColumn column;
        column.name = mepc::to_std(row.name);
        column.decl_tok = row.token;
        column.hidden = row.hidden;
        cols->push_back(std::move(column));
    }
    return known;
}

SqlSchemaResultName ResultNameFields(const SqlParse &p, const SqlResultCol &c) {
    const SqlSchemaResultName alias{mepc::sv(c.alias.text.view()), c.alias.tok};
    SqlSchemaResultName column{{}, -1};
    if (c.expr && c.expr->kind == SqlExpr::Column)
        column = {str_view(c.expr->column.text.c()), c.expr->column.tok};
    return sql_schema_result_name(&p.tokens, str_view(p.text.c()), c.first, c.last, alias, column);
}

std::string ResultName(const SqlParse &p, const SqlResultCol &c) {
    return mepc::to_std(ResultNameFields(p, c).name);
}

}  // namespace

namespace {

struct SchemaNames {
    SqlSchemaNames names{};
    SchemaNames() { sql_schema_names_init(&names); }
    ~SchemaNames() { sql_schema_names_free(&names); }
    SchemaNames(const SchemaNames &other) : SchemaNames() { sql_schema_names_copy(&names, &other.names); }
    SchemaNames &operator=(const SchemaNames &other) {
        sql_schema_names_copy(&names, &other.names);
        return *this;
    }
    SchemaNames(SchemaNames &&other) noexcept : SchemaNames() { std::swap(names, other.names); }
    SchemaNames &operator=(SchemaNames &&other) noexcept {
        std::swap(names, other.names);
        return *this;
    }
};

}  // namespace

std::vector<SqlLspObject> SqlObjectsOf(const SqlParse &p, const SqlLineIndex &li, const std::string &origin,
                                       const std::string &uri) {
    std::vector<SqlLspObject> out;
    SchemaNames lookup;
    auto find = [&](const std::string &name) -> SqlLspObject * {
        const size_t index = sql_schema_names_find(&lookup.names, mepc::sv(name));
        return index == SV_NPOS ? nullptr : &out[index];
    };
    auto append = [&](SqlLspObject obj) {
        sql_schema_names_add(&lookup.names, mepc::sv(obj.name), out.size());
        out.push_back(std::move(obj));
    };
    auto range_of = [&](int tok, SqlLspRange *r) {
        const SqlToken &t = p.tokens[static_cast<size_t>(tok)];
        *r = li.Range(t.start, t.start + t.len);
    };
    auto stmt_sql = [&p](const SqlStmt &st) {
        return mepc::to_std(sql_index_statement_sql(&p.tokens, str_view(p.text.c()), st.first, st.last));
    };
    auto add = [&](SqlLspObject obj) {
        if (SqlLspObject *prev = find(obj.name)) {
            // Keep the first declaration and the union of columns across redeclarations.
            SchemaNames known;
            for (const auto &c : prev->columns)
                sql_schema_names_add(&known.names, mepc::sv(c.name), 0);
            for (const auto &c : obj.columns) {
                if (sql_schema_names_add(&known.names, mepc::sv(c.name), 0)) prev->columns.push_back(c);
            }
            prev->columns_known = prev->columns_known && obj.columns_known;
            prev->redeclared = true;
            return;
        }
        append(std::move(obj));
    };
    auto column = [&](const SqlColumnDef &cd) {
        SqlLspColumn c;
        c.name = cd.name.text;
        c.type = cd.type;
        c.primary_key = cd.primary_key;
        c.not_null = cd.not_null;
        c.generated = cd.generated;  // not insertable, so INSERT's value count leaves it out
        c.uri = uri;
        c.decl_tok = origin.empty() ? cd.name.tok : -1;
        range_of(cd.name.tok, &c.range);
        c.has_range = true;
        return c;
    };
    for (const SqlStmt &st : p.stmts) {
        const SqlSchemaObjectKind kind = sql_schema_declared_kind(st.kind, st.broken);
        if (st.broken) {
            // A CREATE cut short by a syntax error still declares its name (with the columns read so far, not a
            // complete list): later statements using it should not also be told it does not exist.
            if (kind != SQL_SCHEMA_NO_OBJECT && st.name.ok() && !find(st.name.text)) {
                SqlLspObject obj;
                obj.kind = kind;
                obj.name = st.name.text;
                obj.origin = origin;
                obj.uri = uri;
                obj.decl_tok = origin.empty() ? st.name.tok : -1;
                range_of(st.name.tok, &obj.range);
                obj.has_range = true;
                obj.columns_known = false;
                for (const SqlColumnDef &cd : st.coldefs) {
                    if (cd.name.ok()) obj.columns.push_back(column(cd));
                }
                append(std::move(obj));
            }
            continue;
        }
        SqlLspObject obj;
        obj.origin = origin;
        obj.uri = uri;
        if (kind != SQL_SCHEMA_NO_OBJECT) obj.kind = kind;
        if (st.name.ok()) {
            obj.name = st.name.text;
            obj.decl_tok = origin.empty() ? st.name.tok : -1;
            range_of(st.name.tok, &obj.range);
            obj.has_range = true;
        }
        switch (st.kind) {
            case SqlStmt::CreateTable:
                obj.sql = stmt_sql(st);
                obj.without_rowid = st.without_rowid;
                if (st.select) {
                    // CREATE TABLE ... AS SELECT: the result columns' names.
                    const SqlCore &core = st.select->cores.front();
                    for (const SqlResultCol &rc : core.cols) {
                        if (rc.star) {
                            obj.columns_known = false;
                            continue;
                        }
                        SqlLspColumn c;
                        c.name = ResultName(p, rc);
                        obj.columns.push_back(c);
                    }
                    if (core.is_values) obj.columns_known = false;
                } else {
                    for (const SqlColumnDef &cd : st.coldefs) obj.columns.push_back(column(cd));
                }
                add(std::move(obj));
                break;
            case SqlStmt::CreateVirtualTable:
                obj.module = st.module.text;
                obj.sql = stmt_sql(st);
                obj.columns_known = VtabColumns(p, st, &obj.columns);
                for (SqlLspColumn &c : obj.columns) {
                    c.uri = uri;
                    if (c.decl_tok >= 0) {
                        range_of(c.decl_tok, &c.range);
                        c.has_range = true;
                        if (!origin.empty()) c.decl_tok = -1;
                    }
                }
                add(std::move(obj));
                break;
            case SqlStmt::CreateView: {
                obj.sql = stmt_sql(st);
                if (!st.columns.empty()) {
                    for (const SqlName &n : st.columns) {
                        SqlLspColumn c;
                        c.name = n.text;
                        c.uri = uri;
                        c.decl_tok = origin.empty() ? n.tok : -1;
                        range_of(n.tok, &c.range);
                        c.has_range = true;
                        obj.columns.push_back(c);
                    }
                } else if (st.select) {
                    const SqlCore &core = st.select->cores.front();
                    if (core.is_values) obj.columns_known = false;
                    std::vector<SqlSchemaViewSource> sources;
                    sources.reserve(core.from.size());
                    for (const SqlFromItem &fi : core.from) {
                        const SqlLspObject *source = fi.kind == SqlFromItem::Table ? find(fi.name.text) : nullptr;
                        const SqlName &qualifier = fi.alias.ok() ? fi.alias : fi.name;
                        sources.push_back({str_view(qualifier.text.c()), source, source && source->columns_known});
                    }
                    for (const SqlResultCol &rc : core.cols) {
                        if (rc.star) {
                            SqlParseArray<SqlSchemaViewObjects> expanded;
                            const StrView qualifier = rc.star_table.ok() ? str_view(rc.star_table.text.c()) : StrView{};
                            if (!sql_schema_view_sources(sources.data(), sources.size(), qualifier, &expanded))
                                obj.columns_known = false;
                            for (const void *source : expanded) {
                                for (const SqlLspColumn &c : static_cast<const SqlLspObject *>(source)->columns) {
                                    obj.columns.push_back(c);
                                    obj.columns.back().decl_tok = -1;
                                }
                            }
                            continue;
                        }
                        SqlLspColumn c;
                        const SqlSchemaResultName name = ResultNameFields(p, rc);
                        c.name = mepc::to_std(name.name);
                        c.uri = uri;
                        const int tok = name.token;
                        if (tok >= 0) {
                            c.decl_tok = origin.empty() ? tok : -1;
                            range_of(tok, &c.range);
                            c.has_range = true;
                        }
                        obj.columns.push_back(c);
                    }
                }
                add(std::move(obj));
                break;
            }
            case SqlStmt::CreateIndex:
                obj.table = st.on_table.text;
                obj.sql = stmt_sql(st);
                add(std::move(obj));
                break;
            case SqlStmt::CreateTrigger:
                obj.table = st.on_table.text;
                obj.sql = stmt_sql(st);
                add(std::move(obj));
                break;
            case SqlStmt::AlterTable: {
                SqlLspObject *t = find(st.name.text);
                if (!t) break;
                if (st.alter == SqlStmt::RenameTable && st.new_name.ok()) {
                    // Keep the old name findable too: statements above the rename use it.
                    SqlLspObject renamed = *t;
                    renamed.name = st.new_name.text;
                    renamed.decl_tok = origin.empty() ? st.new_name.tok : -1;
                    range_of(st.new_name.tok, &renamed.range);
                    if (!find(renamed.name)) append(std::move(renamed));
                    break;
                }

                StrView old_name{}, new_name{};
                if (st.alter == SqlStmt::AddColumn && st.add_column) {
                    new_name = mepc::sv(st.add_column->name.text.view());
                } else if (st.alter == SqlStmt::DropColumn && st.column.ok()) {
                    old_name = mepc::sv(st.column.text.view());
                } else if (st.alter == SqlStmt::RenameColumn && st.new_name.ok()) {
                    old_name = mepc::sv(st.column.text.view());
                    new_name = mepc::sv(st.new_name.text.view());
                } else {
                    break;
                }

                std::vector<SqlAlterColumn> columns;
                columns.reserve(t->columns.size());
                for (const auto &c : t->columns) columns.push_back({mepc::sv(c.name), c.dropped_at});
                const SqlAlterColumnsResult action = sql_index_alter_columns(
                    columns.data(), columns.size(), st.alter, old_name, new_name, st.first);
                if (st.alter != SqlStmt::AddColumn) {
                    for (size_t i = 0; i < columns.size(); ++i)
                        t->columns[i].dropped_at = columns[i].dropped_at;
                }
                if (action.append) {
                    SqlLspColumn next;
                    if (st.alter == SqlStmt::AddColumn) {
                        next = column(*st.add_column);
                    } else {
                        next.name = st.new_name.text;
                        next.uri = uri;
                        next.decl_tok = origin.empty() ? st.new_name.tok : -1;
                        range_of(st.new_name.tok, &next.range);
                        next.has_range = true;
                        if (action.inherited_from >= 0) {
                            const auto &old = t->columns[static_cast<size_t>(action.inherited_from)];
                            next.type = old.type;
                            next.primary_key = old.primary_key;
                            next.not_null = old.not_null;
                        }
                    }
                    next.added_at = st.first;
                    t->columns.push_back(std::move(next));
                }
                break;
            }
            default:
                break;
        }
    }
    return out;
}

namespace {

struct Col {
    std::string name;
    std::string lname;
    int target = -1;
    std::string type;
    bool star = true;  // part of `*` (not a virtual table's hidden column)
};

struct Source {
    std::string name;  // what qualifies its columns: the alias, else the table's name (lower case)
    std::string display;
    std::string table;  // the table / CTE it reads
    int qual_target = -1;  // what a qualifier `x.` names: the alias, else the object / CTE
    std::vector<Col> cols;
    bool known = true;
    bool rowid = true;
    SchemaNames merged;  // columns a USING / NATURAL join folded into the left side
};

struct Scope {
    Scope *parent = nullptr;
    std::vector<Source> sources;
    SchemaNames ctes, aliases, windows;
    SqlParseArray<SqlScopeCteIndices> cte_order;
    bool ddl = false;  // CHECK/DEFAULT/index contexts: unknown qualifiers are not reported
};

struct CteInfo {
    std::string name;
    int target = -1;
    int tok = -1;
    std::vector<Col> cols;
    bool known = true;
    SqlCteReferences refs{};
    std::string count_problem;  // reported only if the CTE is used: SQLite ignores an unused one
};

enum class Ctx { Normal, Where, OrderBy };

class Resolver {
public:
    Resolver(SqlIndex *idx, const SqlLspContext &ctx) : x_(idx), ctx_(ctx) {
        sql_schema_lookup_init(&schema_);
        strmap_init(&keyed_, sizeof(int));
        const std::vector<SqlLspObject> *lists[] = {&x_->local, &ctx_.database, &ctx_.workspace};
        for (const auto *list : lists) {
            for (const SqlLspObject &object : *list) {
                sql_schema_lookup_add(&schema_, mepc::sv(object.name), &object,
                                      object.kind == SqlLspObject::VirtualTable);
            }
        }
    }
    ~Resolver() {
        strmap_free(&keyed_);
        sql_schema_lookup_free(&schema_);
    }
    Resolver(const Resolver &) = delete;
    Resolver &operator=(const Resolver &) = delete;

    void Run() {
        schema_known_ = ctx_.database_loaded ||
            std::any_of(x_->local.begin(), x_->local.end(), [](const SqlLspObject &object) {
                return sql_schema_kind_supplies_tables(object.kind);
            });
        sql_index_analyze_script(
            &x_->parse, x_->parse.stmts.size(),
            [](const void *parse, size_t index) {
                const auto &statement = static_cast<const SqlParse *>(parse)->stmts[index];
                return SqlStatementVisit{&statement, &statement};
            },
            [](void *context, const void *statement, int first) {
                auto &resolver = *static_cast<Resolver *>(context);
                resolver.stmt_first_ = first;
                resolver.Statement(*static_cast<const SqlStmt *>(statement), nullptr);
            }, this);
    }

private:
    SqlIndex *x_;
    const SqlLspContext &ctx_;
    mutable SqlSchemaLookup schema_{};
    bool schema_known_ = false;
    std::vector<CteInfo> ctes_;
    StrMap keyed_{};  // target key -> index
    int scope_counter_ = 0;
    int stmt_first_ = -1;  // the top-level statement being resolved

    const SqlParse &P() const { return x_->parse; }
    std::string Text(int tok) const { return std::string(P().Text(tok)); }

    SqlLspSeverity SchemaSeverity() const {
        return ctx_.database_loaded ? SqlLspSeverity::Error : SqlLspSeverity::Warning;
    }

    void Diag(int first, int last, SqlLspSeverity sev, const std::string &code, const std::string &msg) {
        if (first < 0) return;
        if (last < first) last = first;
        SqlLspDiagnostic d;
        const SqlLspRange a = x_->RangeOf(first);
        const SqlLspRange b = x_->RangeOf(last);
        d.range.line = a.line;
        d.range.col = a.col;
        d.range.end_line = b.end_line;
        d.range.end_col = b.end_col;
        d.severity = sev;
        d.code = code;
        d.message = msg;
        x_->diags.push_back(std::move(d));
    }

    int Target(const std::string &key, SqlIdxTarget proto) {
        const int next = static_cast<int>(x_->targets.size());
        const int id = sql_index_intern_target(&keyed_, mepc::sv(key), next);
        if (id == next) {
            proto.key = key;
            x_->targets.push_back(std::move(proto));
        }
        return id;
    }

    void Occ(int tok, int target, bool def = false, bool write = false) {
        sql_index_add_occurrence(&x_->occs, tok, target, def, write);
    }

    // --- schema lookup ----------------------------------------------------

    const SqlLspObject *FindObject(const std::string &name) const {
        return static_cast<const SqlLspObject *>(sql_schema_lookup_find(&schema_, mepc::sv(name)));
    }

    /** @brief Whether a name is one of the shadow tables a virtual table keeps its data in. */
    int ObjectTarget(const SqlLspObject *o) {
        SqlIdxTarget t;
        t.kind = SqlIdxTarget::Object;
        t.name = o->name;
        t.object = o;
        t.local = o->origin.empty() && o->decl_tok >= 0;
        t.decl_tok = o->origin.empty() ? o->decl_tok : -1;
        for (const SqlLspColumn &c : o->columns) t.columns.push_back(c.name);
        return Target("obj:" + SqlLower(o->name), t);
    }

    int ColumnTarget(const SqlLspObject *o, int ci) {
        const SqlLspColumn &c = o->columns[static_cast<size_t>(ci)];
        SqlIdxTarget t;
        t.kind = SqlIdxTarget::Column;
        t.name = c.name;
        t.type = c.type;
        t.table = o->name;
        t.object = o;
        t.column = ci;
        t.local = o->origin.empty() && c.decl_tok >= 0;
        t.decl_tok = o->origin.empty() ? c.decl_tok : -1;
        return Target("col:" + SqlLower(o->name) + "." + SqlLower(c.name), t);
    }

    /** @brief Whether a column of the document's own table exists at the statement being resolved. */
    bool ColumnVisible(const SqlLspObject *o, const SqlLspColumn &c) const {
        return sql_schema_column_visible(o->origin.empty(), stmt_first_, c.added_at, c.dropped_at);
    }

    Source ObjectSource(const SqlLspObject *o, const SqlName &alias, int name_tok) {
        Source s;
        s.table = o->name;
        s.display = alias.ok() ? alias.text : o->name;
        s.name = SqlLower(s.display);
        s.known = o->columns_known && !o->redeclared;
        s.rowid = !o->without_rowid && o->kind != SqlLspObject::View;
        for (size_t i = 0; i < o->columns.size(); i++) {
            const SqlLspColumn &oc = o->columns[i];
            Col c;
            c.name = oc.name;
            c.lname = SqlLower(c.name);
            c.type = oc.type;
            c.star = !oc.hidden;
            c.target = ColumnTarget(o, static_cast<int>(i));
            if (!ColumnVisible(o, oc)) {
                // Renamed away or not added yet: still resolvable for navigation, but not a column `*` gives.
                c.star = false;
            }
            s.cols.push_back(c);
        }
        const int ot = ObjectTarget(o);
        Occ(name_tok, ot);
        s.qual_target = ot;
        if (alias.ok()) s.qual_target = AliasTarget(alias, o->name, s);
        return s;
    }

    int AliasTarget(const SqlName &alias, const std::string &table, const Source &s) {
        SqlIdxTarget t;
        t.kind = SqlIdxTarget::Alias;
        t.name = alias.text;
        t.table = table;
        t.local = true;
        t.decl_tok = alias.tok;
        for (const Col &c : s.cols) t.columns.push_back(c.name);
        const int id = Target("alias:" + std::to_string(alias.tok), t);
        Occ(alias.tok, id, true);
        return id;
    }

    // --- scopes ------------------------------------------------------------

    int FindCte(Scope *sc, const std::string &lname) {
        for (Scope *s = sc; s; s = s->parent) {
            const size_t index = sql_schema_names_find(&s->ctes.names, mepc::sv(lname));
            if (index != SV_NPOS) return static_cast<int>(index);
        }
        return -1;
    }

    /** @brief Resolves a table name used as a source or a target (FROM, INTO, UPDATE, ON ...). */
    bool TableSource(Scope *sc, const SqlName &db, const SqlName &name, const SqlName &alias, Source *out,
                     bool report = true) {
        const std::string l = SqlLower(name.text);
        if (!db.ok()) {
            const int ci = FindCte(sc, l);
            if (ci >= 0) {
                CteInfo &cte = ctes_[static_cast<size_t>(ci)];
                sql_index_cte_reference_add(&cte.refs);
                Occ(name.tok, cte.target);
                out->table = cte.name;
                out->display = alias.ok() ? alias.text : cte.name;
                out->name = SqlLower(out->display);
                out->cols = cte.cols;
                out->known = cte.known;
                out->rowid = false;
                out->qual_target = cte.target;
                if (alias.ok()) out->qual_target = AliasTarget(alias, cte.name, *out);
                return true;
            }
        }
        const std::string dbl = SqlLower(db.text);
        const bool other_db = db.ok() && dbl != "main" && dbl != "temp";
        const SqlLspObject *o = other_db ? nullptr : FindObject(name.text);
        if (o) {
            *out = ObjectSource(o, alias, name.tok);
            return true;
        }
        out->table = name.text;
        out->display = alias.ok() ? alias.text : name.text;
        out->name = SqlLower(out->display);
        out->known = false;
        if (alias.ok()) {
            out->qual_target = AliasTarget(alias, name.text, *out);
        }
        if (sql_schema_reports_unknown(&schema_, mepc::sv(l), report, other_db, schema_known_)) {
            Diag(name.tok, name.tok, SchemaSeverity(), "unknown-table", "no such table: " + name.text);
        }
        if (SqlIsSystemTable(l) && (l == "sqlite_schema" || l == "sqlite_master" || l == "sqlite_temp_schema" ||
                                    l == "sqlite_temp_master")) {
            out->known = true;
            for (const char *c : {"type", "name", "tbl_name", "rootpage", "sql"}) {
                Col col;
                col.name = c;
                col.lname = c;
                out->cols.push_back(col);
            }
        }
        return false;
    }

    static bool AllKnown(const Scope *sc) {
        for (const Scope *s = sc; s; s = s->parent) {
            for (const Source &src : s->sources) {
                if (!src.known) return false;
            }
        }
        return true;
    }

    static SqlResolveMatch ResolveScope(const Scope &scope, StrView qualifier, const std::string &name) {
        return sql_index_resolve_scope(
            &scope, scope.sources.size(), qualifier, mepc::sv(name),
            [](const void *context, size_t source) {
                const auto &src = static_cast<const Scope *>(context)->sources[source];
                return SqlResolveSource{mepc::sv(src.name), src.qual_target, src.cols.size(), src.known, src.rowid,
                                        &src.merged.names.indices};
            },
            [](const void *context, size_t source, size_t column) {
                const auto &col = static_cast<const Scope *>(context)->sources[source].cols[column];
                return SqlResolveColumn{mepc::sv(col.lname), col.target};
            });
    }

    void ColumnRef(const SqlExpr &e, Scope *sc, Ctx ctx) {
        const std::string cname = SqlLower(e.column.text);
        if (e.table.ok()) {
            const std::string q = SqlLower(e.table.text);
            for (Scope *s = sc; s; s = s->parent) {
                const SqlResolveMatch match = ResolveScope(*s, mepc::sv(q), cname);
                if (!match.matched_source) continue;
                Occ(e.table.tok, match.qualifier_target);
                if (match.hits) {
                    Occ(e.column.tok, match.target);
                } else if (!match.rowid && match.known_source) {
                    Diag(e.table.tok, e.column.tok, SchemaSeverity(), "unknown-column",
                         "no such column: " + e.table.text + "." + e.column.text);
                }
                return;
            }
            // A qualifier no FROM source has. (Inside CREATE TABLE/INDEX checks the table's own name is fine.)
            bool any_source = false;
            for (Scope *s = sc; s; s = s->parent) any_source = any_source || !s->sources.empty();
            if (!sc->ddl && any_source && AllKnown(sc) && !e.db.ok()) {
                Diag(e.table.tok, e.column.tok, SchemaSeverity(), "unknown-column",
                     "no such column: " + e.table.text + "." + e.column.text);
            }
            return;
        }
        const size_t alias = sql_schema_names_find(&sc->aliases.names, mepc::sv(cname));
        if (ctx == Ctx::OrderBy && alias != SV_NPOS) {
            Occ(e.column.tok, static_cast<int>(alias));
            return;
        }
        for (Scope *s = sc; s; s = s->parent) {
            const SqlResolveMatch match = ResolveScope(*s, {}, cname);
            if (match.hits > 1) {
                Diag(e.column.tok, e.column.tok, SqlLspSeverity::Error, "ambiguous-column",
                     "ambiguous column name: " + e.column.text);
                return;
            }
            if (match.hits) {
                Occ(e.column.tok, match.target);
                return;
            }
            if (match.rowid) return;
        }
        if (alias != SV_NPOS) {
            Occ(e.column.tok, static_cast<int>(alias));
            return;
        }
        if (cname == "true" || cname == "false") return;  // SQLite's TRUE/FALSE are identifiers that fall back
        bool any_source = false;
        for (Scope *s = sc; s; s = s->parent) any_source = any_source || !s->sources.empty();
        if (!any_source || !AllKnown(sc)) return;
        const std::string_view raw = P().Text(e.column.tok);
        if (!raw.empty() && raw[0] == '"') {
            Diag(e.column.tok, e.column.tok, SqlLspSeverity::Warning, "double-quoted-string",
                 "no such column: " + e.column.text +
                     " (double quotes name an identifier; a string literal takes single quotes)");
            return;
        }
        Diag(e.column.tok, e.column.tok, SchemaSeverity(), "unknown-column", "no such column: " + e.column.text);
    }

    // --- expressions -------------------------------------------------------

    static bool IsNullLiteral(const SqlParse &p, const SqlExpr &e) {
        return e.kind == SqlExpr::Literal && p.tokens[static_cast<size_t>(e.op)].type == SqlTok::Null;
    }

    /** @brief Reports an aggregate in a WHERE clause (not looking inside subqueries, which have their own). */
    void NoAggregates(const SqlExpr *e, const char *clause, const Scope *sc = nullptr) {
        if (!e) return;
        // In a subquery an aggregate may belong to the enclosing query (`WHERE x = max(outer.y)`).
        for (const Scope *s = sc ? sc->parent : nullptr; s; s = s->parent) {
            if (!s->sources.empty()) return;
        }
        const SqlAggregateWalk walk{
            [](const void *expr) {
                const auto &node = *static_cast<const SqlExpr *>(expr);
                return SqlAggregateNode{
                    node.kind == SqlExpr::Func ? str_view(node.func.text.c()) : StrView{},
                    node.args.size(), node.func.tok, node.over || node.over_name.ok(),
                };
            },
            [](const void *expr, size_t index) -> const void * {
                return static_cast<const SqlExpr *>(expr)->args[index].get();
            },
            [](void *context, int token, StrView message) {
                static_cast<Resolver *>(context)->Diag(token, token, SqlLspSeverity::Error, "misused-aggregate",
                                                       mepc::to_std(message));
            },
        };
        sql_index_check_aggregates(e, sv_from_cstr(clause), &walk, this);
    }

    void Expr(const SqlExpr *e, Scope *sc, Ctx ctx = Ctx::Normal) {
        if (!e) return;
        switch (e->kind) {
            case SqlExpr::Column:
                ColumnRef(*e, sc, ctx);
                return;
            case SqlExpr::Func: {
                const int argc = e->star ? 0 : static_cast<int>(e->args.size());
                sql_index_add_call(&x_->calls, e->func.tok, str_view(e->func.text.c()), argc);
                mepc::OwnedStr message;
                switch (sql_index_check_function(message.get(), str_view(e->func.text.c()), argc)) {
                case SQL_FUNCTION_UNKNOWN:
                    Diag(e->func.tok, e->func.tok, SqlLspSeverity::Warning, "unknown-function", message.str());
                    break;
                case SQL_FUNCTION_ARITY:
                    Diag(e->func.tok, e->last, SqlLspSeverity::Error, "wrong-arity", message.str());
                    break;
                case SQL_FUNCTION_OK:
                    break;
                }
                for (const auto &a : e->args) Expr(a.get(), sc);
                for (const SqlOrderTerm &o : e->order) Expr(o.expr.get(), sc);
                if (e->filter) Expr(e->filter.get(), sc);
                if (e->over) Window(*e->over, sc);
                if (e->over_name.ok()) WindowRef(e->over_name, sc);
                return;
            }
            case SqlExpr::Binary: {
                const SqlTok op = P().tokens[static_cast<size_t>(e->op)].type;
                const bool has_null = (op == SqlTok::Eq || op == SqlTok::Ne) &&
                    (IsNullLiteral(P(), *e->args[0]) || IsNullLiteral(P(), *e->args[1]));
                if (const char *message = sql_index_null_comparison(static_cast<SqlTokenKind>(op), has_null))
                    Diag(e->first, e->last, SqlLspSeverity::Warning, "compare-null", message);
                break;
            }
            case SqlExpr::In:
                if (e->in_table.ok()) {
                    Source dummy;
                    const std::string l = SqlLower(e->in_table.text);
                    std::vector<std::string> cols;
                    if (!SqlTableFunctionColumns(l, &cols)) TableSource(sc, e->in_db, e->in_table, SqlName(), &dummy);
                }
                break;
            default:
                break;
        }
        for (const auto &a : e->args) Expr(a.get(), sc, ctx == Ctx::OrderBy ? Ctx::Normal : ctx);
        if (e->select) Select(*e->select, sc, nullptr, nullptr);
    }

    void WindowRef(const SqlName &n, Scope *sc) {
        for (Scope *s = sc; s; s = s->parent) {
            const size_t target = sql_schema_names_find(&s->windows.names, str_view(n.text.c()));
            if (target != SV_NPOS) {
                Occ(n.tok, static_cast<int>(target));
                return;
            }
        }
        // SQLite: "no such window: w"
        Diag(n.tok, n.tok, SqlLspSeverity::Error, "unknown-window", "no such window: " + n.text);
    }

    void Window(const SqlWindowSpec &w, Scope *sc) {
        if (w.base.ok()) WindowRef(w.base, sc);
        for (const auto &e : w.partition) Expr(e.get(), sc);
        for (const SqlOrderTerm &o : w.order) Expr(o.expr.get(), sc);
        for (const auto &e : w.frame) Expr(e.get(), sc);
    }

    // --- SELECT ------------------------------------------------------------

    void With(const SqlWith &with, Scope *sc) {
        for (const SqlCte &cte : with.ctes) {
            const size_t ci = ctes_.size();
            if (!sql_index_declare_cte(&sc->ctes.names, &sc->cte_order, str_view(cte.name.text.c()), ci)) {
                Diag(cte.name.tok, cte.name.tok, SqlLspSeverity::Error, "duplicate-cte",
                     "duplicate WITH table name: " + cte.name.text);
            }
            CteInfo info;
            info.name = cte.name.text;
            info.tok = cte.name.tok;
            SqlIdxTarget t;
            t.kind = SqlIdxTarget::Cte;
            t.name = cte.name.text;
            t.local = true;
            t.decl_tok = cte.name.tok;
            info.target = Target("cte:" + std::to_string(cte.name.tok), t);
            Occ(cte.name.tok, info.target, true);
            for (const SqlName &n : cte.columns) {
                Col c;
                c.name = n.text;
                c.lname = SqlLower(n.text);
                SqlIdxTarget ct;
                ct.kind = SqlIdxTarget::CteColumn;
                ct.name = n.text;
                ct.table = cte.name.text;
                ct.local = true;
                ct.decl_tok = n.tok;
                c.target = Target("ctecol:" + std::to_string(n.tok), ct);
                Occ(n.tok, c.target, true);
                info.cols.push_back(c);
            }
            // A recursive CTE sees itself: with its declared columns, else (until resolved) unknown ones.
            info.known = !cte.columns.empty();
            ctes_.push_back(info);
            const size_t refs_before = sql_index_cte_reference_snapshot(&ctes_[ci].refs);
            std::vector<Col> result;
            bool known = true;
            std::vector<int> result_toks;
            Select(*cte.select, sc, &result, &known, &result_toks);
            CteInfo &now = ctes_[ci];
            // A recursive reference does not count as use of the declaration.
            sql_index_cte_reference_restore(&now.refs, refs_before);
            if (cte.columns.empty()) {
                now.cols.clear();
                for (size_t i = 0; i < result.size(); i++) {
                    Col c = result[i];
                    SqlIdxTarget ct;
                    ct.kind = SqlIdxTarget::CteColumn;
                    ct.name = c.name;
                    ct.table = cte.name.text;
                    ct.local = true;
                    ct.decl_tok = i < result_toks.size() ? result_toks[i] : -1;
                    if (ct.decl_tok >= 0) {
                        c.target = Target("ctecol:" + std::to_string(ct.decl_tok), ct);
                    }
                    now.cols.push_back(c);
                }
                now.known = known;
            } else if (known && result.size() != cte.columns.size()) {
                mepc::OwnedStr message;
                sql_index_cte_width_message(message.get(), str_view(cte.name.text.c()), result.size(), cte.columns.size());
                now.count_problem = message.str();
            }
            std::vector<std::string> names;
            for (const Col &c : now.cols) names.push_back(c.name);
            x_->targets[static_cast<size_t>(now.target)].columns = names;
        }
    }

    void FinishWith(Scope *sc) {
        for (size_t index : sc->cte_order) {
            const CteInfo &info = ctes_[index];
            if (sql_index_cte_unused(&info.refs)) {
                Diag(info.tok, info.tok, SqlLspSeverity::Warning, "unused-cte",
                     "CTE " + info.name + " is never used");
            } else if (!info.count_problem.empty()) {
                Diag(info.tok, info.tok, SqlLspSeverity::Error, "cte-column-count", info.count_problem);
            }
        }
    }

    void FromItems(const SqlAstList<SqlFromItem> &items, Scope *core_scope, Scope *outer) {
        for (const SqlFromItem &fi : items) {
            Source src;
            switch (fi.kind) {
                case SqlFromItem::Table:
                    TableSource(core_scope, fi.db, fi.name, fi.alias, &src);
                    break;
                case SqlFromItem::TableFunc: {
                    std::vector<std::string> cols;
                    src.table = fi.name.text;
                    src.display = fi.alias.ok() ? fi.alias.text : fi.name.text;
                    src.name = SqlLower(src.display);
                    src.rowid = false;
                    if (SqlTableFunctionColumns(fi.name.text, &cols)) {
                        for (const std::string &c : cols) {
                            Col col;
                            col.name = c;
                            col.lname = c;
                            src.cols.push_back(col);
                        }
                    } else {
                        // An eponymous virtual table (or an app's): columns unknown.
                        src.known = false;
                        const SqlLspObject *o = FindObject(fi.name.text);
                        if (o) src = ObjectSource(o, fi.alias, fi.name.tok);
                    }
                    if (fi.alias.ok() && src.qual_target < 0) src.qual_target = AliasTarget(fi.alias, fi.name.text, src);
                    for (const auto &a : fi.args) Expr(a.get(), outer ? outer : core_scope);
                    break;
                }
                case SqlFromItem::Subquery: {
                    std::vector<Col> cols;
                    bool known = true;
                    Select(*fi.select, core_scope->parent, &cols, &known);
                    src.cols = cols;
                    src.known = known;
                    src.rowid = false;
                    src.display = fi.alias.ok() ? fi.alias.text : std::string();
                    src.name = SqlLower(src.display);
                    if (fi.alias.ok()) src.qual_target = AliasTarget(fi.alias, "(subquery)", src);
                    break;
                }
                case SqlFromItem::Group:
                    FromItems(fi.group, core_scope, outer);
                    continue;
            }
            // USING / NATURAL: the right side's copies of the shared columns stop being separately visible.
            if (!core_scope->sources.empty() && (fi.natural || !fi.using_cols.empty())) {
                SchemaNames left;
                bool left_known = true;
                for (const Source &source : core_scope->sources) {
                    left_known = left_known && source.known;
                    for (const Col &column : source.cols)
                        sql_schema_names_add(&left.names, mepc::sv(column.lname), 0);
                }
                std::vector<SqlResolveColumn> right;
                right.reserve(src.cols.size());
                for (const Col &column : src.cols) right.push_back({mepc::sv(column.lname), column.target});
                if (fi.natural) sql_index_join_natural(right.data(), right.size(), &left.names, &src.merged.names);
                SqlParseArray<SqlJoinTargets> targets;
                for (const SqlName &name : fi.using_cols) {
                    const bool missing = sql_index_join_using(
                        right.data(), right.size(), &left.names, &src.merged.names, str_view(name.text.c()),
                        left_known, src.known, &targets);
                    for (int target : targets) Occ(name.tok, target);
                    if (missing) {
                        Diag(name.tok, name.tok, SchemaSeverity(), "unknown-column",
                             "cannot join using column " + name.text + " - column not present in both tables");
                    }
                }
            }
            for (const Source &other : core_scope->sources) {
                if (!src.name.empty() && other.name == src.name) {
                    Diag(fi.alias.ok() ? fi.alias.tok : fi.name.tok, fi.alias.ok() ? fi.alias.tok : fi.name.tok,
                         SqlLspSeverity::Warning, "duplicate-alias",
                         "the FROM clause names " + src.display + " twice: qualified references are ambiguous");
                    break;
                }
            }
            core_scope->sources.push_back(std::move(src));
        }
        for (const SqlFromItem &fi : items) {
            if (fi.on) Expr(fi.on.get(), core_scope);
        }
    }

    /**
     * @brief Resolves a SELECT; returns its result columns (names, and the column they come from) and whether they
     *        are all known.
     */
    void Select(const SqlSelect &sel, Scope *outer, std::vector<Col> *out, bool *known,
                std::vector<int> *out_toks = nullptr) {
        Scope with_scope;
        with_scope.parent = outer;
        Scope *base = outer;
        if (sel.with) {
            With(*sel.with, &with_scope);
            base = &with_scope;
        }
        SqlResultWidth first{};
        std::vector<Col> first_cols;
        for (size_t ci = 0; ci < sel.cores.size(); ci++) {
            const SqlCore &core = sel.cores[ci];
            std::vector<Col> cols;
            bool k = true;
            std::vector<int> toks;
            Core(core, base, &cols, &k, &toks, sel.cores.size() > 1, ci == 0 ? nullptr : &first_cols);
            const bool mismatch = sql_index_width_mismatch(&first, cols.size(), k);
            if (ci == 0) {
                first_cols = cols;
                if (out) *out = cols;
                if (known) *known = k;
                if (out_toks) *out_toks = toks;
            } else if (mismatch && core.compound_op >= 0) {
                Diag(core.compound_op, core.compound_op, SqlLspSeverity::Error, "compound-column-count",
                     "SELECTs to the left and right of " + P().Upper(core.compound_op) +
                         " do not have the same number of result columns");
            }
        }
        if (sel.with) FinishWith(&with_scope);
    }

    void Core(const SqlCore &core, Scope *outer, std::vector<Col> *out, bool *known, std::vector<int> *toks,
              bool compound, const std::vector<Col> *first_cols = nullptr) {
        Scope sc;
        sc.parent = outer;
        scope_counter_++;
        if (core.is_values) {
            SqlResultWidth first{};
            for (const auto &row : core.rows) {
                for (const auto &e : row) Expr(e.get(), &sc);
                if (sql_index_width_mismatch(&first, row.size(), true)) {
                    Diag(row.front()->first, row.back()->last, SqlLspSeverity::Error,
                         "values-count", "all VALUES must have the same number of terms");
                }
            }
            for (size_t i = 0; i < first.count; i++) {
                Col c;
                c.name = "column" + std::to_string(i + 1);
                c.lname = c.name;
                out->push_back(c);
                toks->push_back(-1);
            }
            *known = true;
            return;
        }
        FromItems(core.from, &sc, outer);
        // Named windows first: result columns refer to them.
        for (const SqlWindowDef &w : core.windows) {
            SqlIdxTarget t;
            t.kind = SqlIdxTarget::Window;
            t.name = w.name.text;
            t.local = true;
            t.decl_tok = w.name.tok;
            const int id = Target("win:" + std::to_string(w.name.tok), t);
            Occ(w.name.tok, id, true);
            sql_schema_names_add(&sc.windows.names, str_view(w.name.text.c()), static_cast<size_t>(id));
        }
        for (const SqlWindowDef &w : core.windows) Window(w.spec, &sc);
        *known = true;
        for (const SqlResultCol &rc : core.cols) {
            if (rc.star) {
                bool matched = false;
                for (const Source &src : sc.sources) {
                    if (rc.star_table.ok() && src.name != SqlLower(rc.star_table.text)) continue;
                    if (rc.star_table.ok()) {
                        Occ(rc.star_table.tok, src.qual_target);
                    }
                    matched = true;
                    if (!src.known) *known = false;
                    for (const Col &c : src.cols) {
                        if (!c.star) continue;
                        if (!rc.star_table.ok() && strmap_has(&src.merged.names.indices, mepc::sv(c.lname))) continue;
                        out->push_back(c);
                        toks->push_back(-1);
                    }
                }
                if (rc.star_table.ok() && !matched && AllKnown(&sc) && !sc.sources.empty()) {
                    Diag(rc.star_table.tok, rc.star_table.tok, SchemaSeverity(), "unknown-table",
                         "no such table: " + rc.star_table.text);
                }
                if (!rc.star_table.ok() && sc.sources.empty()) {
                    Diag(rc.first, rc.first, SqlLspSeverity::Error, "star-without-from", "no tables specified");
                }
                continue;
            }
            Expr(rc.expr.get(), &sc);
            Col c;
            c.name = ResultName(P(), rc);
            c.lname = SqlLower(c.name);
            if (rc.expr && rc.expr->kind == SqlExpr::Column) {
                for (const SqlIdxOcc &o : x_->occs) {
                    if (o.tok == rc.expr->column.tok) {
                        c.target = o.target;
                        c.type = x_->targets[static_cast<size_t>(o.target)].type;
                    }
                }
            }
            int tok = rc.alias.ok() ? rc.alias.tok : (rc.expr && rc.expr->kind == SqlExpr::Column ? rc.expr->column.tok : -1);
            if (rc.alias.ok()) {
                SqlIdxTarget t;
                t.kind = SqlIdxTarget::ResultAlias;
                t.name = rc.alias.text;
                t.local = true;
                t.decl_tok = rc.alias.tok;
                const int id = Target("ralias:" + std::to_string(rc.alias.tok), t);
                Occ(rc.alias.tok, id, true);
                sql_schema_names_add(&sc.aliases.names, str_view(rc.alias.text.c()), static_cast<size_t>(id));
                c.target = id;
            }
            out->push_back(c);
            toks->push_back(tok);
        }
        Expr(core.where.get(), &sc, Ctx::Where);
        NoAggregates(core.where.get(), "WHERE", &sc);
        for (const auto &g : core.group) Expr(g.get(), &sc, Ctx::OrderBy);
        Expr(core.having.get(), &sc, Ctx::OrderBy);
        for (const SqlOrderTerm &o : core.order) {
            // A compound's ORDER BY names result columns (positions, or the first SELECT's names).
            if (compound && o.expr && o.expr->kind == SqlExpr::Column && !o.expr->table.ok()) {
                bool named = false;
                for (const Col &c : *out) named = named || c.lname == SqlLower(o.expr->column.text);
                if (first_cols) {
                    for (const Col &c : *first_cols) named = named || c.lname == SqlLower(o.expr->column.text);
                }
                if (named) continue;
            }
            Expr(o.expr.get(), &sc, Ctx::OrderBy);
        }
        Expr(core.limit.get(), &sc);
        Expr(core.offset.get(), &sc);
    }

    // --- statements --------------------------------------------------------

    /** @brief A pseudo-source with a table's columns under another name (NEW, OLD, excluded). */
    Source Renamed(const Source &s, const std::string &name) {
        Source r = s;
        r.name = name;
        r.display = name;
        strmap_clear(&r.merged.names.indices);
        return r;
    }

    void Returning(const SqlAstList<SqlResultCol> &cols, Scope *sc) {
        for (const SqlResultCol &rc : cols) {
            if (rc.expr) Expr(rc.expr.get(), sc);
        }
    }

    /** @brief The columns an INSERT without a column list fills at statement `at`, or -1 when not knowable. */
    int CountInsertable(const Source &source, const SqlLspObject *object) const {
        return sql_index_insertable(object, object && object->origin.empty(), stmt_first_,
            object ? object->columns.size() : source.cols.size(), object,
            [](const void *context, size_t i) -> const SqlSchemaColumnFields * {
                return &static_cast<const SqlLspObject *>(context)->columns[i];
            });
    }

    void Statement(const SqlStmt &st, Scope *outer) {
        Scope sc;
        sc.parent = outer;
        Scope *with_scope = &sc;
        Scope ws;
        if (st.with) {
            ws.parent = outer;
            With(*st.with, &ws);
            sc.parent = &ws;
            with_scope = &ws;
        }
        switch (st.kind) {
            case SqlStmt::Select:
                if (st.select) Select(*st.select, outer, nullptr, nullptr);
                break;
            case SqlStmt::Insert: {
                Source target;
                const bool found = TableSource(&sc, st.db, st.name, st.alias, &target);
                const SqlLspObject *obj = found ? FindObject(st.name.text) : nullptr;
                WriteTargets(st.columns, target, target.known && found, &st.name.text);
                if (st.select) {
                    std::vector<Col> cols;
                    bool known = true;
                    Select(*st.select, with_scope == &sc ? outer : with_scope, &cols, &known);
                    const SqlCore &first = st.select->cores.front();
                    const int want = st.columns.empty() ? (target.known && found ? CountInsertable(target, obj) : -1)
                                                        : static_cast<int>(st.columns.size());
                    mepc::OwnedStr message;
                    if (sql_index_insert_count(message.get(), str_view(st.name.text.c()), want, cols.size(), known,
                                               st.select->cores.size(), !st.columns.empty())) {
                        const int at = first.is_values && !first.rows.empty() ? first.rows.front().front()->first
                                                                              : first.first;
                        const int to = first.is_values && !first.rows.empty() ? first.rows.front().back()->last : at;
                        Diag(at, to, SqlLspSeverity::Error, "insert-count", message.str());
                    }
                }
                sc.sources.push_back(target);
                for (const SqlUpsert &up : st.upserts) {
                    Scope us;
                    us.parent = with_scope == &sc ? outer : with_scope;
                    us.sources.push_back(target);
                    for (const SqlOrderTerm &o : up.target) Expr(o.expr.get(), &us);
                    Expr(up.target_where.get(), &us);
                    us.sources.push_back(Renamed(target, "excluded"));
                    for (const SqlSetItem &si : up.set) {
                        SetTargets(si, target);
                        Expr(si.value.get(), &us);
                    }
                    Expr(up.where.get(), &us);
                }
                Returning(st.returning, &sc);
                break;
            }
            case SqlStmt::Update: {
                Source target;
                TableSource(&sc, st.db, st.name, st.alias, &target);
                sc.sources.push_back(target);
                FromItems(st.from, &sc, sc.parent);
                for (const SqlSetItem &si : st.set) {
                    SetTargets(si, target);
                    Expr(si.value.get(), &sc);
                }
                Expr(st.where.get(), &sc, Ctx::Where);
                NoAggregates(st.where.get(), "WHERE", &sc);
                Returning(st.returning, &sc);
                for (const SqlOrderTerm &o : st.order) Expr(o.expr.get(), &sc);
                Expr(st.limit.get(), &sc);
                break;
            }
            case SqlStmt::Delete: {
                Source target;
                TableSource(&sc, st.db, st.name, st.alias, &target);
                sc.sources.push_back(target);
                Expr(st.where.get(), &sc, Ctx::Where);
                NoAggregates(st.where.get(), "WHERE", &sc);
                Returning(st.returning, &sc);
                for (const SqlOrderTerm &o : st.order) Expr(o.expr.get(), &sc);
                Expr(st.limit.get(), &sc);
                break;
            }
            case SqlStmt::CreateTable: {
                const SqlLspObject *o = FindObject(st.name.text);
                if (o && o->origin.empty()) {
                    Occ(st.name.tok, ObjectTarget(o), true);
                    SchemaNames seen;
                    Source self = ObjectSource(o, SqlName(), -1);
                    for (const SqlColumnDef &cd : st.coldefs) {
                        const std::string l = SqlLower(cd.name.text);
                        if (!sql_schema_names_add(&seen.names, mepc::sv(l), 0)) {
                            Diag(cd.name.tok, cd.name.tok, SqlLspSeverity::Error, "duplicate-column",
                                 "duplicate column name: " + cd.name.text);
                        }
                        for (const Col &c : self.cols) {
                            if (c.lname == l && c.target >= 0 &&
                                x_->targets[static_cast<size_t>(c.target)].decl_tok == cd.name.tok) {
                                Occ(cd.name.tok, c.target, true);
                            }
                        }
                    }
                    Scope ts;
                    ts.ddl = true;
                    ts.sources.push_back(self);
                    for (const SqlColumnDef &cd : st.coldefs) {
                        for (const auto &e : cd.exprs) Expr(e.get(), &ts);
                        References(cd.ref_table, cd.ref_cols);
                    }
                    for (const SqlTableConstraint &tc : st.constraints) {
                        for (const SqlOrderTerm &t : tc.terms) Expr(t.expr.get(), &ts);
                        Expr(tc.check.get(), &ts);
                        for (const SqlName &c : tc.cols) {
                            for (const Col &col : self.cols) {
                                if (col.lname == SqlLower(c.text)) Occ(c.tok, col.target);
                            }
                        }
                        References(tc.ref_table, tc.ref_cols);
                    }
                }
                if (st.select) Select(*st.select, outer, nullptr, nullptr);
                break;
            }
            case SqlStmt::CreateView: {
                const SqlLspObject *o = FindObject(st.name.text);
                if (o && o->origin.empty()) {
                    Occ(st.name.tok, ObjectTarget(o), true);
                    for (size_t i = 0; i < o->columns.size(); i++) {
                        if (o->columns[i].decl_tok >= 0) Occ(o->columns[i].decl_tok, ColumnTarget(o, static_cast<int>(i)), !st.columns.empty());
                    }
                }
                std::vector<Col> cols;
                bool known = true;
                if (st.select) Select(*st.select, outer, &cols, &known);
                mepc::OwnedStr message;
                if (sql_index_view_width(message.get(), str_view(st.name.text.c()), st.columns.size(), cols.size(), known))
                    Diag(st.name.tok, st.name.tok, SqlLspSeverity::Error, "view-column-count", message.str());
                break;
            }
            case SqlStmt::CreateVirtualTable: {
                const SqlLspObject *o = FindObject(st.name.text);
                if (o && o->origin.empty()) {
                    Occ(st.name.tok, ObjectTarget(o), true);
                    for (size_t i = 0; i < o->columns.size(); i++) {
                        if (o->columns[i].decl_tok >= 0) Occ(o->columns[i].decl_tok, ColumnTarget(o, static_cast<int>(i)), true);
                    }
                }
                break;
            }
            case SqlStmt::CreateIndex: {
                const SqlLspObject *o = FindObject(st.name.text);
                if (o && o->origin.empty()) Occ(st.name.tok, ObjectTarget(o), true);
                Source target;
                TableSource(&sc, SqlName(), st.on_table, SqlName(), &target);
                Scope ts;
                ts.ddl = true;
                ts.sources.push_back(target);
                for (const SqlOrderTerm &t : st.index_terms) Expr(t.expr.get(), &ts);
                Expr(st.where.get(), &ts);
                break;
            }
            case SqlStmt::CreateTrigger: {
                const SqlLspObject *o = FindObject(st.name.text);
                if (o && o->origin.empty()) Occ(st.name.tok, ObjectTarget(o), true);
                Source target;
                TableSource(&sc, st.on_db, st.on_table, SqlName(), &target);
                if (!st.columns.empty()) {
                    const auto columns = ResolveColumns(target);
                    SqlParseArray<SqlJoinTargets> matches;
                    for (const SqlName &c : st.columns) {
                        sql_index_matching_columns(columns.data(), columns.size(), str_view(c.text.c()), &matches);
                        for (int id : matches) Occ(c.tok, id);
                        if (matches.empty() && target.known && !columns.empty())
                            Diag(c.tok, c.tok, SchemaSeverity(), "unknown-column", "no such column: " + c.text);
                    }
                }
                Scope ts;
                ts.parent = outer;
                ts.ddl = true;
                ts.sources.push_back(Renamed(target, "new"));
                ts.sources.push_back(Renamed(target, "old"));
                // NEW/OLD name the table's row: an unqualified column is not one of them (SQLite needs NEW.x).
                Scope qual;
                qual.parent = outer;
                qual.ddl = true;
                for (Source s : ts.sources) {
                    qual.sources.push_back(s);
                }
                Expr(st.when.get(), &qual);
                for (const SqlStmt &body : st.body) Statement(body, &qual);
                break;
            }
            case SqlStmt::DropTable:
            case SqlStmt::DropView:
            case SqlStmt::DropIndex:
            case SqlStmt::DropTrigger: {
                const SqlLspObject *o = FindObject(st.name.text);
                if (o) {
                    Occ(st.name.tok, ObjectTarget(o));
                } else if (!st.if_exists && ctx_.database_loaded && !st.db.ok()) {
                    const char *what = sql_index_drop_object_label(st.kind);
                    Diag(st.name.tok, st.name.tok, SqlLspSeverity::Error, "unknown-table",
                         std::string("no such ") + what + ": " + st.name.text);
                }
                break;
            }
            case SqlStmt::AlterTable: {
                Source target;
                TableSource(&sc, st.db, st.name, SqlName(), &target);
                if (st.column.ok() && sql_index_alter_references_column(st.alter)) {
                    const auto columns = ResolveColumns(target);
                    SqlParseArray<SqlJoinTargets> matches;
                    sql_index_matching_columns(columns.data(), columns.size(), str_view(st.column.text.c()), &matches);
                    for (int id : matches) Occ(st.column.tok, id);
                    if (matches.empty() && target.known && !columns.empty())
                        Diag(st.column.tok, st.column.tok, SchemaSeverity(), "unknown-column",
                             "no such column: \"" + st.column.text + "\"");
                }
                if (st.alter == SqlStmt::AddColumn && st.add_column) {
                    const SqlLspObject *o = FindObject(st.name.text);
                    if (o && o->origin.empty()) {
                        for (size_t i = 0; i < o->columns.size(); i++) {
                            if (o->columns[i].decl_tok == st.add_column->name.tok) {
                                Occ(st.add_column->name.tok, ColumnTarget(o, static_cast<int>(i)), true);
                            }
                        }
                    }
                }
                break;
            }
            case SqlStmt::Pragma: {
                if (st.name.ok() && !SqlLspFindPragma(SqlLower(st.name.text))) {
                    Diag(st.name.tok, st.name.tok, SqlLspSeverity::Warning, "unknown-pragma",
                         "unknown pragma: " + st.name.text + " (SQLite ignores it)");
                }
                if (st.value_first >= 0 && st.value_first == st.value_last &&
                    sql_index_pragma_table_argument(str_view(st.name.text.c()))) {
                    SqlName n;
                    n.tok = st.value_first;
                    n.text = SqlDequote(P().Text(st.value_first));
                    if (const SqlLspObject *o = FindObject(n.text)) Occ(n.tok, ObjectTarget(o));
                }
                break;
            }
            case SqlStmt::Attach:
            case SqlStmt::Detach:
            case SqlStmt::Vacuum:
                break;
            default:
                break;
        }
        if (st.with) FinishWith(&ws);
    }

    static std::vector<SqlResolveColumn> ResolveColumns(const Source &source) {
        std::vector<SqlResolveColumn> columns;
        columns.reserve(source.cols.size());
        for (const Col &column : source.cols) columns.push_back({mepc::sv(column.lname), column.target});
        return columns;
    }

    void WriteTargets(const SqlNames &names, const Source &target, bool known, const SqlAstString *insert_table) {
        if (names.empty()) return;
        const auto columns = ResolveColumns(target);
        SqlParseArray<SqlJoinTargets> matches;
        for (const SqlName &name : names) {
            const std::string lower = SqlLower(name.text);
            const bool missing = sql_index_write_targets(columns.data(), columns.size(), mepc::sv(lower), known, &matches);
            for (int id : matches) Occ(name.tok, id, false, true);
            if (missing) {
                const std::string message = insert_table ? "table " + *insert_table + " has no column named " + name.text
                                                         : "no such column: " + name.text;
                Diag(name.tok, name.tok, SchemaSeverity(), "unknown-column", message);
            }
        }
    }

    void SetTargets(const SqlSetItem &item, const Source &target) {
        WriteTargets(item.cols, target, target.known && !target.table.empty(), nullptr);
    }

    void References(const SqlName &table, const SqlNames &cols) {
        if (!table.ok()) return;
        // A foreign key may name a table created later (or never): link it when known, never report it.
        const SqlLspObject *o = FindObject(table.text);
        if (!o) return;
        Occ(table.tok, ObjectTarget(o));
        if (cols.empty()) return;
        std::vector<SqlResolveColumn> columns;
        columns.reserve(o->columns.size());
        for (size_t i = 0; i < o->columns.size(); ++i)
            columns.push_back({mepc::sv(o->columns[i].name), static_cast<int>(i)});
        SqlParseArray<SqlJoinTargets> matches;
        for (const SqlName &c : cols) {
            sql_index_matching_columns(columns.data(), columns.size(), str_view(c.text.c()), &matches);
            for (int index : matches) Occ(c.tok, ColumnTarget(o, index));
        }
    }
};

}  // namespace

SqlIndex SqlBuildIndex(const std::vector<std::string> &lines, const SqlLspContext &ctx) {
    SqlIndex idx;
    idx.parse = SqlParseScript(SqlBlankDotCommands(SqlJoinLines(lines)));
    idx.lines = SqlLineIndex(idx.parse.text);
    idx.local = SqlObjectsOf(idx.parse, idx.lines, "", "");
    Resolver r(&idx, ctx);
    r.Run();
    return idx;
}

std::vector<SqlLspObject> SqlLspScriptObjects(const std::string &text, const std::string &uri) {
    SqlParse p = SqlParseScript(SqlBlankDotCommands(text));
    SqlLineIndex li(p.text);
    return SqlObjectsOf(p, li, uri.empty() ? "workspace" : uri, uri);
}

std::vector<SqlLspObject> SqlLspSchemaObjects(const std::vector<std::vector<std::string>> &rows,
                                              const std::string &origin) {
    mepc::OwnedStr script;
    for (const auto &row : rows) {
        if (row.size() >= 4) sql_index_append_schema_sql(script.get(), mepc::sv(row[3]));
    }
    const StrView text = str_view(script.get());
    return SqlLspSchemaScriptObjects(std::string_view(text.ptr, text.len), origin);
}

std::vector<SqlLspObject> SqlLspSchemaScriptObjects(std::string_view script, const std::string &origin) {
    SqlParse p = SqlParseScript(script);
    SqlLineIndex li(p.text);
    std::vector<SqlLspObject> objs = SqlObjectsOf(p, li, origin.empty() ? "database" : origin, "");
    for (SqlLspObject &o : objs) {
        o.has_range = false;
        for (SqlLspColumn &c : o.columns) c.has_range = false;
    }
    return objs;
}

SqlLspDatabaseHeader SqlLspFindDatabaseHeader(const std::vector<std::string> &lines) {
    std::vector<StrView> views;
    views.reserve(lines.size());
    for (const auto &line : lines) views.push_back(mepc::sv(line));
    const SqlDatabaseHeaderView header = sql_index_database_header(views.data(), views.size());
    if (!header.found) return {};
    return {true, mepc::to_std(header.path), header.line, header.column, header.end_column};
}
