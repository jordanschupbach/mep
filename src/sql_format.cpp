// mep's SQL formatter: see sql_format.h.
//
// A writer over the token stream of sql_ast.h's parse. Every token goes out
// through one cursor (next_) in order, so nothing can be dropped or
// reordered; the layout only decides where the line breaks and the spaces
// go. The parse supplies the structure the token stream alone does not
// show: where each statement, CREATE TABLE column definition and trigger
// body statement begins and ends, and which keyword tokens are really
// names (a column called `key`, the replace() function) and so keep the
// case they were written in.
#include "sql_format.h"

#include <algorithm>
#include <set>
#include <vector>

#include "sql_ast.h"

#include "base/cxx_shim.h"
#include "sql_format_core.h"

namespace sqlfmt {

namespace {

// --- names: the keyword tokens the parse used as identifiers ----------------

void Name(const SqlName &n, std::set<int> *out) {
    if (n.ok()) out->insert(n.tok);
}

void SelectNames(const SqlSelect &s, std::set<int> *out);

void ExprNames(const SqlExpr *e, std::set<int> *out) {
    if (!e) return;
    Name(e->db, out);
    Name(e->table, out);
    Name(e->column, out);
    Name(e->func, out);
    Name(e->in_db, out);
    Name(e->in_table, out);
    Name(e->over_name, out);
    Name(e->collation, out);
    for (const auto &a : e->args) ExprNames(a.get(), out);
    for (const SqlOrderTerm &o : e->order) ExprNames(o.expr.get(), out);
    ExprNames(e->filter.get(), out);
    if (e->over) {
        Name(e->over->base, out);
        for (const auto &a : e->over->partition) ExprNames(a.get(), out);
        for (const SqlOrderTerm &o : e->over->order) ExprNames(o.expr.get(), out);
        for (const auto &a : e->over->frame) ExprNames(a.get(), out);
    }
    if (e->select) SelectNames(*e->select, out);
}

void FromNames(const SqlAstList<SqlFromItem> &items, std::set<int> *out) {
    for (const SqlFromItem &f : items) {
        Name(f.db, out);
        Name(f.name, out);
        Name(f.alias, out);
        Name(f.indexed, out);
        for (const SqlName &u : f.using_cols) Name(u, out);
        for (const auto &a : f.args) ExprNames(a.get(), out);
        if (f.select) SelectNames(*f.select, out);
        FromNames(f.group, out);
        ExprNames(f.on.get(), out);
    }
}

void WithNames(const SqlWith *w, std::set<int> *out) {
    if (!w) return;
    for (const SqlCte &c : w->ctes) {
        Name(c.name, out);
        for (const SqlName &n : c.columns) Name(n, out);
        if (c.select) SelectNames(*c.select, out);
    }
}

void SelectNames(const SqlSelect &s, std::set<int> *out) {
    WithNames(s.with.get(), out);
    for (const SqlCore &c : s.cores) {
        for (const auto &row : c.rows) {
            for (const auto &e : row) ExprNames(e.get(), out);
        }
        for (const SqlResultCol &r : c.cols) {
            ExprNames(r.expr.get(), out);
            Name(r.alias, out);
            Name(r.star_table, out);
        }
        FromNames(c.from, out);
        ExprNames(c.where.get(), out);
        for (const auto &e : c.group) ExprNames(e.get(), out);
        ExprNames(c.having.get(), out);
        for (const SqlWindowDef &w : c.windows) {
            Name(w.name, out);
            Name(w.spec.base, out);
            for (const auto &a : w.spec.partition) ExprNames(a.get(), out);
            for (const SqlOrderTerm &o : w.spec.order) ExprNames(o.expr.get(), out);
            for (const auto &a : w.spec.frame) ExprNames(a.get(), out);
        }
        for (const SqlOrderTerm &o : c.order) ExprNames(o.expr.get(), out);
        ExprNames(c.limit.get(), out);
        ExprNames(c.offset.get(), out);
    }
}

void StmtNames(const SqlStmt &st, std::set<int> *out) {
    WithNames(st.with.get(), out);
    if (st.select) SelectNames(*st.select, out);
    Name(st.db, out);
    Name(st.name, out);
    Name(st.alias, out);
    for (const SqlName &n : st.columns) Name(n, out);
    for (const SqlColumnDef &cd : st.coldefs) {
        Name(cd.name, out);
        for (const auto &e : cd.exprs) ExprNames(e.get(), out);
        Name(cd.ref_table, out);
        for (const SqlName &n : cd.ref_cols) Name(n, out);
        Name(cd.collation, out);
    }
    for (const SqlTableConstraint &tc : st.constraints) {
        Name(tc.name, out);
        for (const SqlOrderTerm &o : tc.terms) ExprNames(o.expr.get(), out);
        ExprNames(tc.check.get(), out);
        for (const SqlName &n : tc.cols) Name(n, out);
        Name(tc.ref_table, out);
        for (const SqlName &n : tc.ref_cols) Name(n, out);
    }
    for (const SqlSetItem &si : st.set) {
        for (const SqlName &n : si.cols) Name(n, out);
        ExprNames(si.value.get(), out);
    }
    FromNames(st.from, out);
    ExprNames(st.where.get(), out);
    for (const SqlResultCol &r : st.returning) {
        ExprNames(r.expr.get(), out);
        Name(r.alias, out);
    }
    for (const SqlUpsert &u : st.upserts) {
        for (const SqlOrderTerm &o : u.target) ExprNames(o.expr.get(), out);
        ExprNames(u.target_where.get(), out);
        for (const SqlSetItem &si : u.set) {
            for (const SqlName &n : si.cols) Name(n, out);
            ExprNames(si.value.get(), out);
        }
        ExprNames(u.where.get(), out);
    }
    for (const SqlOrderTerm &o : st.order) ExprNames(o.expr.get(), out);
    ExprNames(st.limit.get(), out);
    ExprNames(st.offset.get(), out);
    Name(st.on_db, out);
    Name(st.on_table, out);
    for (const SqlOrderTerm &o : st.index_terms) ExprNames(o.expr.get(), out);
    for (const SqlStmt &b : st.body) StmtNames(b, out);
    ExprNames(st.when.get(), out);
    Name(st.module, out);
    Name(st.column, out);
    Name(st.new_name, out);
    if (st.add_column) {
        Name(st.add_column->name, out);
        for (const auto &e : st.add_column->exprs) ExprNames(e.get(), out);
        Name(st.add_column->ref_table, out);
    }
    for (const auto &e : st.exprs) ExprNames(e.get(), out);
}

SqlFormatStatement Project(const SqlStmt &st) {
    SqlFormatStatement result{};
    result.kind = st.kind;
    result.first = st.first;
    result.last = st.last;
    result.name = st.name.tok;
    result.module = st.module.tok;
    result.begin = st.begin_tok;
    result.explain = st.explain;
    return result;
}


std::string_view View(StrView text) {
    return {text.ptr ? text.ptr : "", text.len};
}

bool Settled(StrView text) { return SqlSettled(View(text)); }

bool Validate(StrView text, Str *error, int *error_line) {
    const SqlParse parse = SqlParseScript(View(text));
    if (parse.errors.empty()) return true;
    if (!error) return false;
    const SqlSyntaxError &e = parse.errors.front();
    int tok = e.tok;
    if (tok >= 0 && parse.tokens[static_cast<size_t>(tok)].type == SqlTok::Eof) {
        while (tok > 0 && (parse.tokens[static_cast<size_t>(tok)].type == SqlTok::Eof ||
                           parse.tokens[static_cast<size_t>(tok)].type == SqlTok::Comment))
            --tok;
    }
    str_append(error, str_view(e.message.c()));
    *error_line = tok >= 0 ? SqlLineIndex(parse.text).Line(parse.tokens[static_cast<size_t>(tok)].start) : -1;
    return false;
}

void Render(void *context, StrView text, int indent_width, int width, Str *out) {
    const Options &options = *static_cast<const Options *>(context);
    const SqlParse parse = SqlParseScript(View(text));
    const SqlLineIndex lines(parse.text);
    std::set<int> names;
    for (const SqlStmt &st : parse.stmts) StmtNames(st, &names);
    std::vector<SqlFormatToken> tokens;
    tokens.reserve(parse.tokens.size());
    for (size_t i = 0; i < parse.tokens.size(); ++i) {
        const SqlToken &t = parse.tokens[i];
        const int index = static_cast<int>(i);
        tokens.push_back({static_cast<SqlTokenKind>(t.type), lines.Line(t.start),
                          lines.Line(t.start + std::max(0, t.len - 1)), t.len, t.start,
                          t.type == SqlTok::Comment && parse.Text(index).substr(0, 2) == "--",
                          t.type == SqlTok::Id || (SqlIsKeyword(t.type) && names.count(index))});
    }
    std::vector<std::vector<SqlFormatTableItem>> items(parse.stmts.size());
    std::vector<std::vector<SqlFormatStatement>> bodies(parse.stmts.size());
    std::vector<SqlFormatStatement> statements;
    statements.reserve(parse.stmts.size());
    for (size_t i = 0; i < parse.stmts.size(); ++i) {
        const SqlStmt &st = parse.stmts[i];
        SqlFormatStatement statement = Project(st);
        for (const SqlColumnDef &cd : st.coldefs) {
            items[i].push_back({cd.first >= 0 ? cd.first : cd.name.tok, cd.last >= 0 ? cd.last : cd.name.tok,
                                cd.name.tok, cd.type_last});
        }
        for (const SqlTableConstraint &tc : st.constraints)
            items[i].push_back({tc.first, tc.last, -1, -1});
        for (const SqlStmt &child : st.body) bodies[i].push_back(Project(child));
        statement.items = items[i].data();
        statement.item_count = items[i].size();
        statement.body = bodies[i].data();
        statement.body_count = bodies[i].size();
        statements.push_back(statement);
    }
    sql_format_render(out, str_view(parse.text.c()), tokens.data(), tokens.size(), parse.chunks.data(), parse.chunks.size(),
                      statements.data(), statements.size(), indent_width, width, options.use_tabs,
                      options.upper_keywords);
}

}  // namespace

Result Format(const std::string &text, const Options &opts) {
    Options context = opts;
    const SqlFormatScriptOps ops{&context, Settled, Validate, Render};
    mepc::OwnedStr out, error;
    Result result;
    result.ok = sql_format_script(mepc::sv(text), opts.indent_width, opts.width, &ops, out.get(), error.get(),
                                  &result.error_line);
    result.text = out.str();
    result.error = error.str();
    return result;
}

}  // namespace sqlfmt
