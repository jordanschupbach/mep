// SQLite's grammar (src/parse.y) as a recursive-descent parser: see
// sql_ast.h. Each function names the parse.y nonterminal it reads.
//
// The one rule that makes a hand-written reading of a Lemon grammar agree
// with Lemon on the error token is %fallback: a keyword in parse.y's
// fallback list is read as ID exactly where the parser state could shift
// an ID and has no action for the keyword itself. So every decision below
// tests the keywords that are explicit at that point *first*, and only
// then accepts a fallback keyword as a name (AtNm, AtIds, ...). That is
// why `a INTEGER GENERATED ALWAYS AS (1)` reads GENERATED ALWAYS as more
// type words (SQLite's own sqlite3AddColumn strips them back off), and
// why `SELECT raise FROM t` is an error near "FROM" while `SELECT key
// FROM t` is fine.
#include <cstring>
#include <exception>
#include <stdexcept>
#include <utility>

#include "sql_ast.h"

#include "base/cxx_shim.h"
#include "sql_parse_core.h"

namespace {

struct ParseFail {};

class Parser {
public:
    Parser(SqlParse *p, const SqlChunk &chunk, int index) : p_(p), chunk_index_(index) {
        for (int i = chunk.first_tok; i < chunk.end_tok; ++i) {
            sql_cursor_add(&cursor_, i, static_cast<SqlTokenKind>(p_->tokens[static_cast<size_t>(i)].type));
        }
        cursor_.eof_index = chunk.end_tok < static_cast<int>(p_->tokens.size()) ? chunk.end_tok : chunk.end_tok - 1;
    }
    ~Parser() { sql_cursor_free(&cursor_); }
    Parser(const Parser &) = delete;
    Parser &operator=(const Parser &) = delete;

    /** @brief Parses every statement in the chunk; on a syntax error records it and stops. */
    void Run() {
        struct ChunkAdapter {
            Parser *parser;
            std::exception_ptr failure;
        } adapter{this, {}};
        const auto statement = [](void *context) {
            auto &state = *static_cast<ChunkAdapter *>(context);
            Parser &p = *state.parser;
            try {
                p.partial_ = std::make_unique<SqlStmt>();
                p.ParseEcmd(p.partial_.get());
                p.p_->stmts.push_back(std::move(*p.partial_));
                p.partial_.reset();
                return SQL_STATEMENT_OK;
            } catch (const ParseFail &) {
                return SQL_STATEMENT_SYNTAX;
            } catch (...) {
                state.failure = std::current_exception();
                return SQL_STATEMENT_FATAL;
            }
        };
        const auto recover = [](void *context, int last) {
            auto &state = *static_cast<ChunkAdapter *>(context);
            Parser &p = *state.parser;
            try {
                p.error_.chunk = p.chunk_index_;
                p.p_->errors.push_back(p.error_);
                if (p.partial_) {
                    p.partial_->last = last;
                    p.partial_->broken = true;
                    p.p_->stmts.push_back(std::move(*p.partial_));
                }
                return true;
            } catch (...) {
                state.failure = std::current_exception();
                return false;
            }
        };
        if (!sql_parse_chunk(&cursor_, &adapter, statement, recover)) std::rethrow_exception(adapter.failure);
    }

private:
    SqlParse *p_;
    int chunk_index_;
    SqlParseCursor cursor_{};
    SqlSyntaxError error_;
    std::unique_ptr<SqlStmt> partial_;

    // --- token access ---------------------------------------------------

    SqlTok Cur() const { return static_cast<SqlTok>(sql_cursor_peek(&cursor_, 0).type); }
    int Tok() const { return sql_cursor_peek(&cursor_, 0).index; }
    int LastTok() const { return sql_cursor_last(&cursor_); }
    int Advance() { return sql_cursor_advance(&cursor_); }

    [[noreturn]] void Fail() {
        const SqlParseTokenRef token = sql_cursor_peek(&cursor_, 0);
        error_ = SqlSyntaxError();
        sql_parse_syntax_message(error_.message.c(), token.type, mepc::sv(p_->Text(token.index)));
        error_.tok = token.index;
        if (token.type != SQL_TOK_EOF) {
            error_.offset = p_->tokens[static_cast<size_t>(token.index)].start;
        }
        throw ParseFail();
    }
    [[noreturn]] void FailAction(int tok, const std::string &message) {
        error_ = SqlSyntaxError();
        error_.tok = tok;
        error_.offset = tok >= 0 ? p_->tokens[static_cast<size_t>(tok)].start : -1;
        error_.message = message;
        error_.syntax = sql_parse_action_is_syntax(mepc::sv(message));
        if (error_.syntax) error_.offset = -1;
        throw ParseFail();
    }
    static StrView TokenText(void *context, int token) {
        return mepc::sv(static_cast<SqlParse *>(context)->Text(token));
    }

    SqlName NameAt(int tok) const {
        SqlName n;
        n.tok = tok;
        sql_dequote(n.text.c(), mepc::sv(p_->Text(tok)));
        return n;
    }
    SqlName ParseName(bool ids = false) {
        int token;
        if (!sql_parse_name(&cursor_, ids, &token)) Fail();
        return NameAt(token);
    }

    // --- statements -------------------------------------------------------

    /** @brief ecmd ::= [explain] cmdx SEMI. */
    void ParseEcmd(SqlStmt *st) {
        st->first = Tok();
        if (!sql_parse_explain(&cursor_, &st->explain)) Fail();
        ParseCmd(st);
        if (!sql_parse_statement_end(&cursor_, &st->last)) Fail();
    }

    void ParseCmd(SqlStmt *st) {
        switch (sql_parse_command(&cursor_)) {
            case SQL_COMMAND_TRANSACTION:
                ParseTransaction(st);
                return;
            case SQL_COMMAND_CREATE:
                ParseCreate(st);
                return;
            case SQL_COMMAND_DROP:
                ParseDrop(st);
                return;
            case SQL_COMMAND_QUERY:
                st->kind = SqlStmt::Select;
                st->select = ParseSelect();
                return;
            case SQL_COMMAND_WITH: {
                std::unique_ptr<SqlWith> with = ParseWith();
                if (sql_parse_query_core_ahead(&cursor_)) {
                    st->kind = SqlStmt::Select;
                    st->select = ParseSelectNoWith();
                    st->select->with = std::move(with);
                    st->select->first = st->select->with->first;
                    return;
                }
                st->with = std::move(with);
                ParseDml(st, false);
                return;
            }
            case SQL_COMMAND_DML:
                ParseDml(st, false);
                return;
            case SQL_COMMAND_DATABASE:
                ParseDatabaseCommand(st);
                return;
            case SQL_COMMAND_PRAGMA: {
                st->kind = SqlStmt::Pragma;
                int db, name;
                const bool ok = sql_parse_pragma(&cursor_, &db, &name, &st->value_first, &st->value_last);
                if (db >= 0) st->db = NameAt(db);
                if (name >= 0) st->name = NameAt(name);
                if (!ok) Fail();
                return;
            }
            case SQL_COMMAND_ALTER:
                ParseAlter(st);
                return;
            default:
                Fail();
        }
    }

    void ParseDatabaseCommand(SqlStmt *st) {
        switch (Cur()) {
            case SqlTok::Vacuum: st->kind = SqlStmt::Vacuum; break;
            case SqlTok::Reindex: st->kind = SqlStmt::Reindex; break;
            case SqlTok::Analyze: st->kind = SqlStmt::Analyze; break;
            case SqlTok::Attach: st->kind = SqlStmt::Attach; break;
            case SqlTok::Detach: st->kind = SqlStmt::Detach; break;
            default: Fail();
        }
        struct DatabaseAdapter {
            Parser *parser;
            SqlStmt *statement;
            std::exception_ptr failure;
        } adapter{this, st, {}};
        const auto expression = [](void *context) {
            auto &state = *static_cast<DatabaseAdapter *>(context);
            try {
                state.statement->exprs.push_back(state.parser->ParseExpr(kOr));
                return true;
            } catch (...) {
                state.failure = std::current_exception();
                return false;
            }
        };
        int db, name;
        const bool ok = sql_parse_database_command(&cursor_, &db, &name, &adapter, expression);
        if (db >= 0) st->db = NameAt(db);
        if (name >= 0) st->name = NameAt(name);
        if (!ok) {
            if (adapter.failure) std::rethrow_exception(adapter.failure);
            Fail();
        }
    }

    void ParseTransaction(SqlStmt *st) {
        switch (Cur()) {
            case SqlTok::Begin: st->kind = SqlStmt::Begin; break;
            case SqlTok::Commit: case SqlTok::End: st->kind = SqlStmt::Commit; break;
            case SqlTok::Rollback: st->kind = SqlStmt::Rollback; break;
            case SqlTok::Savepoint: st->kind = SqlStmt::Savepoint; break;
            case SqlTok::Release: st->kind = SqlStmt::Release; break;
            default: Fail();
        }
        int name;
        if (!sql_parse_transaction_statement(&cursor_, &name)) Fail();
        if (name >= 0) st->name = NameAt(name);
    }

    void ParseDrop(SqlStmt *st) {
        SqlTokenKind kind;
        int db, name;
        const bool ok = sql_parse_drop_header(&cursor_, &kind, &db, &name, &st->if_exists);
        switch (kind) {
            case SQL_TOK_TABLE: st->kind = SqlStmt::DropTable; break;
            case SQL_TOK_VIEW: st->kind = SqlStmt::DropView; break;
            case SQL_TOK_INDEX: st->kind = SqlStmt::DropIndex; break;
            case SQL_TOK_TRIGGER: st->kind = SqlStmt::DropTrigger; break;
            default: break;
        }
        if (db >= 0) st->db = NameAt(db);
        if (!ok) Fail();
        st->name = NameAt(name);
    }

    void ParseCreate(SqlStmt *st) {
        SqlCreateHeader header;
        const bool ok = sql_parse_create_header(&cursor_, &header);
        st->temp = header.temp;
        st->unique = header.unique;
        st->if_not_exists = header.if_not_exists;
        if (header.db >= 0) st->db = NameAt(header.db);
        if (header.name >= 0) st->name = NameAt(header.name);
        switch (header.kind) {
            case SQL_TOK_TABLE:
                st->kind = header.virtual_table ? SqlStmt::CreateVirtualTable : SqlStmt::CreateTable;
                break;
            case SQL_TOK_VIEW: st->kind = SqlStmt::CreateView; break;
            case SQL_TOK_INDEX: st->kind = SqlStmt::CreateIndex; break;
            case SQL_TOK_TRIGGER: st->kind = SqlStmt::CreateTrigger; break;
            default: break;
        }
        if (!ok) Fail();
        switch (st->kind) {
            case SqlStmt::CreateTable: case SqlStmt::CreateView: case SqlStmt::CreateIndex:
                CreateBody(st, header.kind);
                return;
            case SqlStmt::CreateTrigger: CreateTrigger(st); return;
            case SqlStmt::CreateVirtualTable: CreateVirtualTable(st); return;
            default: Fail();
        }
    }

    void CreateVirtualTable(SqlStmt *st) {
        struct ModuleAdapter {
            SqlStmt *statement;
            std::exception_ptr failure;
        } adapter{st, {}};
        const auto argument = [](void *context, int first, int last) {
            auto &state = *static_cast<ModuleAdapter *>(context);
            try {
                state.statement->module_args.push_back({first, last});
                return true;
            } catch (...) {
                state.failure = std::current_exception();
                return false;
            }
        };
        int module;
        const bool ok = sql_parse_virtual_body(&cursor_, &module, &adapter, argument);
        if (module >= 0) st->module = NameAt(module);
        if (!ok) {
            if (adapter.failure) std::rethrow_exception(adapter.failure);
            Fail();
        }
    }

    void CreateBody(SqlStmt *st, SqlTokenKind kind) {
        struct CreateAdapter {
            Parser *parser;
            SqlStmt *statement;
            std::exception_ptr failure;
            bool as_query;
        } adapter{this, st, {}, false};
        const auto apply = [](void *context, SqlCreatePart part, int token) {
            auto &state = *static_cast<CreateAdapter *>(context);
            Parser &parser = *state.parser;
            SqlStmt &st = *state.statement;
            try {
                switch (part) {
                    case SQL_CREATE_QUERY:
                        state.as_query = true;
                        st.select = parser.ParseSelect();
                        break;
                    case SQL_CREATE_COLUMN: {
                        SqlColumnDef col;
                        parser.ColumnName(&col);
                        parser.CargList(&col);
                        col.last = parser.LastTok();
                        st.coldefs.push_back(std::move(col));
                        break;
                    }
                    case SQL_CREATE_CONSTRAINTS: parser.ConsList(&st); break;
                    case SQL_CREATE_VIEW_COLUMNS: parser.EidList(&st.columns); break;
                    case SQL_CREATE_INDEX_TARGET: st.on_table = parser.NameAt(token); break;
                    case SQL_CREATE_INDEX_TERMS: parser.SortList(&st.index_terms); break;
                    case SQL_CREATE_INDEX_WHERE: st.where = parser.ParseExpr(kOr); break;
                }
                return true;
            } catch (...) {
                state.failure = std::current_exception();
                return false;
            }
        };
        if (!sql_parse_create_body(&cursor_, kind, &adapter, apply)) {
            if (adapter.failure) std::rethrow_exception(adapter.failure);
            Fail();
        }
        if (kind == SQL_TOK_TABLE && !adapter.as_query) TableOptions(st);
    }

    void TableOptions(SqlStmt *st) {
        int action_token = -1, bad_name = -1;
        if (!sql_parse_table_options(&cursor_, p_, TokenText, &st->without_rowid, &st->strict,
                                     &action_token, &bad_name)) {
            if (action_token >= 0) FailAction(action_token, "unknown table option: " + std::string(p_->Text(bad_name)));
            Fail();
        }
    }

    /** @brief columnname ::= nm typetoken. */
    void ColumnName(SqlColumnDef *col) {
        col->first = Tok();
        col->name = ParseName();
        TypeToken(&col->type, &col->type_first, &col->type_last, true);
    }

    /** @brief typetoken ::= [typename [LP signed RP | LP signed COMMA signed RP]]. */
    void TypeToken(SqlAstString *type, int *first, int *last, bool column = false) {
        if (!sql_parse_type(&cursor_, column, p_, TokenText, type->c(), first, last)) Fail();
        if (*first < 0) return;
        sql_parse_type_span(&p_->type_spans, *first, *last);
    }

    /** @brief carglist ::= ccons*. */
    void CargList(SqlColumnDef *col) {
        struct ColumnAdapter {
            Parser *parser;
            SqlColumnDef *column;
            std::exception_ptr failure;
        } adapter{this, col, {}};
        const auto apply = [](void *context, SqlColumnPart part, int token) {
            auto &state = *static_cast<ColumnAdapter *>(context);
            Parser &parser = *state.parser;
            SqlColumnDef &column = *state.column;
            try {
                switch (part) {
                    case SQL_COLUMN_EXPRESSION: column.exprs.push_back(parser.ParseExpr(kOr)); break;
                    case SQL_COLUMN_TERM: parser.Term(); break;
                    case SQL_COLUMN_REFERENCE_COLUMNS: parser.EidList(&column.ref_cols); break;
                    case SQL_COLUMN_REFERENCE_TABLE: column.ref_table = parser.NameAt(token); break;
                    case SQL_COLUMN_COLLATION: column.collation = parser.NameAt(token); break;
                }
                return true;
            } catch (...) {
                state.failure = std::current_exception();
                return false;
            }
        };
        SqlColumnFlags flags{};
        const bool ok = sql_parse_column_constraints(&cursor_, &flags, &adapter, apply);
        col->not_null = flags.not_null;
        col->primary_key = flags.primary_key;
        col->autoincrement = flags.autoincrement;
        col->unique = flags.unique;
        col->generated = flags.generated;
        if (!ok) {
            if (adapter.failure) std::rethrow_exception(adapter.failure);
            Fail();
        }
    }

    /** @brief conslist ::= tcons (tconscomma tcons)*. */
    void ConsList(SqlStmt *st) {
        struct ConstraintAdapter {
            Parser *parser;
            SqlTableConstraint *constraint;
            std::exception_ptr failure;
        };
        const auto apply = [](void *context, SqlTableConstraintPart part) {
            auto &state = *static_cast<ConstraintAdapter *>(context);
            Parser &parser = *state.parser;
            SqlTableConstraint &tc = *state.constraint;
            try {
                switch (part) {
                    case SQL_TABLE_CONSTRAINT_TERMS: parser.SortList(&tc.terms); break;
                    case SQL_TABLE_CONSTRAINT_CHECK: tc.check = parser.ParseExpr(kOr); break;
                    case SQL_TABLE_CONSTRAINT_COLUMNS: parser.EidList(&tc.cols); break;
                    case SQL_TABLE_CONSTRAINT_REFERENCE_COLUMNS: parser.EidList(&tc.ref_cols); break;
                }
                return true;
            } catch (...) {
                state.failure = std::current_exception();
                return false;
            }
        };
        do {
            SqlTableConstraint tc;
            ConstraintAdapter adapter{this, &tc, {}};
            SqlTableConstraintSyntax syntax;
            if (!sql_parse_table_constraint(&cursor_, &syntax, &adapter, apply)) {
                if (adapter.failure) std::rethrow_exception(adapter.failure);
                Fail();
            }
            switch (syntax.kind) {
                case SQL_TOK_CONSTRAINT: tc.kind = SqlTableConstraint::Name; break;
                case SQL_TOK_PRIMARY: tc.kind = SqlTableConstraint::PrimaryKey; break;
                case SQL_TOK_UNIQUE: tc.kind = SqlTableConstraint::Unique; break;
                case SQL_TOK_CHECK: tc.kind = SqlTableConstraint::Check; break;
                case SQL_TOK_FOREIGN: tc.kind = SqlTableConstraint::ForeignKey; break;
                default: break;
            }
            if (syntax.name >= 0) tc.name = NameAt(syntax.name);
            if (syntax.ref_table >= 0) tc.ref_table = NameAt(syntax.ref_table);
            tc.first = syntax.first;
            tc.last = syntax.last;
            st->constraints.push_back(std::move(tc));
        } while (sql_parse_constraint_next(&cursor_));
    }

    void NameList(SqlNames *out, bool decorated) {
        struct NameListAdapter {
            Parser *parser;
            SqlNames *names;
            std::exception_ptr failure;
        } adapter{this, out, {}};
        const auto name = [](void *context, int token) {
            auto &state = *static_cast<NameListAdapter *>(context);
            try {
                state.names->push_back(state.parser->NameAt(token));
                return true;
            } catch (...) {
                state.failure = std::current_exception();
                return false;
            }
        };
        if (!sql_parse_name_list(&cursor_, decorated, &adapter, name)) {
            if (adapter.failure) std::rethrow_exception(adapter.failure);
            Fail();
        }
    }

    void EidList(SqlNames *out) { NameList(out, true); }
    void IdList(SqlNames *out) { NameList(out, false); }

    void CreateTrigger(SqlStmt *st) {
        bool column_list;
        if (!sql_parse_trigger_event(&cursor_, &st->trigger_time, &st->trigger_event, &column_list)) Fail();
        if (column_list) IdList(&st->columns);
        int db, table;
        const bool target = sql_parse_trigger_target(&cursor_, &db, &table);
        if (db >= 0) st->on_db = NameAt(db);
        if (table >= 0) st->on_table = NameAt(table);
        if (!target) Fail();
        struct TriggerAdapter {
            Parser *parser;
            SqlStmt *trigger;
            SqlStmt command;
            std::exception_ptr failure;
        } adapter{this, st, {}, {}};
        const auto apply = [](void *context, SqlTriggerPart part, int token) {
            auto &state = *static_cast<TriggerAdapter *>(context);
            Parser &parser = *state.parser;
            try {
                switch (part) {
                    case SQL_TRIGGER_WHEN:
                        state.trigger->when = parser.ParseExpr(kOr);
                        break;
                    case SQL_TRIGGER_QUERY:
                        state.command.first = token;
                        state.command.kind = SqlStmt::Select;
                        state.command.select = parser.ParseSelect();
                        break;
                    case SQL_TRIGGER_DML:
                        state.command.first = token;
                        parser.ParseDml(&state.command, true);
                        break;
                    case SQL_TRIGGER_COMPLETE:
                        state.command.last = token;
                        state.trigger->body.push_back(std::move(state.command));
                        state.command = SqlStmt{};
                        break;
                }
                return true;
            } catch (...) {
                state.failure = std::current_exception();
                return false;
            }
        };
        if (!sql_parse_trigger_body(&cursor_, &st->begin_tok, &adapter, apply)) {
            if (adapter.failure) std::rethrow_exception(adapter.failure);
            Fail();
        }
    }

    void ParseAlter(SqlStmt *st) {
        bool table;
        int db, name;
        const bool header = sql_parse_alter_header(&cursor_, &table, &db, &name);
        if (table) st->kind = SqlStmt::AlterTable;
        if (db >= 0) st->db = NameAt(db);
        if (!header) Fail();
        st->name = NameAt(name);
        SqlAlterClause clause;
        const bool ok = sql_parse_alter_clause(&cursor_, &clause);
        switch (clause.action) {
            case SQL_ALTER_RENAME_TABLE: st->alter = SqlStmt::RenameTable; break;
            case SQL_ALTER_RENAME_COLUMN: st->alter = SqlStmt::RenameColumn; break;
            case SQL_ALTER_ADD_COLUMN: st->alter = SqlStmt::AddColumn; break;
            case SQL_ALTER_DROP_COLUMN: st->alter = SqlStmt::DropColumn; break;
            case SQL_ALTER_OTHER: case SQL_ALTER_CHECK: st->alter = SqlStmt::OtherAlter; break;
            case SQL_ALTER_NONE: break;
        }
        if (clause.column >= 0) st->column = NameAt(clause.column);
        if (!ok) Fail();
        if (clause.new_name >= 0) st->new_name = NameAt(clause.new_name);
        if (clause.action == SQL_ALTER_ADD_COLUMN) {
            st->add_column = std::make_unique<SqlColumnDef>();
            ColumnName(st->add_column.get());
            CargList(st->add_column.get());
            st->add_column->last = LastTok();
            st->column = st->add_column->name;
        } else if (clause.action == SQL_ALTER_CHECK) {
            st->exprs.push_back(ParseExpr(kOr));
            if (!sql_parse_alter_check_end(&cursor_)) Fail();
        }
    }

    /** @brief xfullname ::= nm [DOT nm] [AS nm]. */
    void XFullName(SqlStmt *st) {
        int db, name, alias;
        const bool ok = sql_parse_assignment_target(&cursor_, &db, &name, &alias);
        if (db >= 0) st->db = NameAt(db);
        if (name >= 0) st->name = NameAt(name);
        if (alias >= 0) st->alias = NameAt(alias);
        if (!ok) Fail();
    }

    /** @brief The DELETE / UPDATE / INSERT commands, at top level (`with` prefix allowed) or in a trigger body. */
    void ParseDml(SqlStmt *st, bool in_trigger) {
        // Mark the statement as partial so a later error still leaves its name for the outline.
        switch (Cur()) {
            case SqlTok::Delete:
            case SqlTok::Update:
                ParseUpdateDelete(st, Cur() == SqlTok::Update, in_trigger);
                return;
            case SqlTok::Insert:
            case SqlTok::Replace:
                ParseInsert(st, in_trigger);
                return;
            default:
                Fail();
        }
    }

    void ParseInsert(SqlStmt *st, bool in_trigger) {
        st->kind = SqlStmt::Insert;
        struct InsertAdapter {
            Parser *parser;
            SqlStmt *statement;
            std::exception_ptr failure;
        } adapter{this, st, {}};
        const auto apply = [](void *context, SqlInsertPart part) {
            auto &state = *static_cast<InsertAdapter *>(context);
            Parser &parser = *state.parser;
            SqlStmt &statement = *state.statement;
            try {
                switch (part) {
                    case SQL_INSERT_TARGET: parser.XFullName(&statement); break;
                    case SQL_INSERT_COLUMNS: parser.IdList(&statement.columns); break;
                    case SQL_INSERT_SELECT: statement.select = parser.ParseSelect(); break;
                    case SQL_INSERT_UPSERT: parser.Upsert(&statement); break;
                    case SQL_INSERT_RETURNING: parser.SelColList(&statement.returning); break;
                }
                return true;
            } catch (...) {
                state.failure = std::current_exception();
                return false;
            }
        };
        if (!sql_parse_insert(&cursor_, in_trigger, &st->replace, &st->insert_or, &st->default_values,
                              &adapter, apply)) {
            if (adapter.failure) std::rethrow_exception(adapter.failure);
            Fail();
        }
    }

    void ParseUpdateDelete(SqlStmt *st, bool update, bool in_trigger) {
        st->kind = update ? SqlStmt::Update : SqlStmt::Delete;
        struct DmlAdapter {
            Parser *parser;
            SqlStmt *statement;
            std::exception_ptr failure;
        } adapter{this, st, {}};
        const auto apply = [](void *context, SqlDmlClause clause) {
            auto &state = *static_cast<DmlAdapter *>(context);
            Parser &p = *state.parser;
            SqlStmt &statement = *state.statement;
            try {
                switch (clause) {
                    case SQL_DML_TARGET: p.XFullName(&statement); break;
                    case SQL_DML_SET: p.SetList(&statement.set); break;
                    case SQL_DML_FROM: p.SelTabList(&statement.from); break;
                    case SQL_DML_WHERE: statement.where = p.ParseExpr(kOr); break;
                    case SQL_DML_RETURNING: p.SelColList(&statement.returning); break;
                    case SQL_DML_ORDER: p.SortList(&statement.order); break;
                    case SQL_DML_LIMIT: statement.limit = p.ParseExpr(kOr); break;
                    case SQL_DML_OFFSET: statement.offset = p.ParseExpr(kOr); break;
                }
                return true;
            } catch (...) {
                state.failure = std::current_exception();
                return false;
            }
        };
        if (!sql_parse_update_delete(&cursor_, update, in_trigger, &st->insert_or, &adapter, apply)) {
            if (adapter.failure) std::rethrow_exception(adapter.failure);
            Fail();
        }
    }

    /** @brief setlist ::= (nm | LP idlist RP) EQ expr, comma separated. */
    void SetList(SqlAstList<SqlSetItem> *out) {
        struct SetAdapter {
            Parser *parser;
            SqlAstList<SqlSetItem> *items;
            SqlSetItem current;
            std::exception_ptr failure;
        } adapter{this, out, {}, {}};
        const auto column = [](void *context, int token) {
            auto &state = *static_cast<SetAdapter *>(context);
            try {
                state.current.cols.push_back(state.parser->NameAt(token));
                return true;
            } catch (...) {
                state.failure = std::current_exception();
                return false;
            }
        };
        const auto value = [](void *context) {
            auto &state = *static_cast<SetAdapter *>(context);
            try {
                state.current.value = state.parser->ParseExpr(kOr);
                state.items->push_back(std::move(state.current));
                state.current = SqlSetItem{};
                return true;
            } catch (...) {
                state.failure = std::current_exception();
                return false;
            }
        };
        if (!sql_parse_set_list(&cursor_, &adapter, column, value)) {
            if (adapter.failure) std::rethrow_exception(adapter.failure);
            Fail();
        }
    }

    /** @brief upsert, after INSERT's select. */
    void Upsert(SqlStmt *st) {
        struct UpsertAdapter {
            Parser *parser;
            SqlStmt *statement;
            SqlUpsert current;
            std::exception_ptr failure;
        } adapter{this, st, {}, {}};
        const auto apply = [](void *context, SqlUpsertPart part, SqlUpsertSpan span) {
            auto &state = *static_cast<UpsertAdapter *>(context);
            Parser &parser = *state.parser;
            SqlUpsert &up = state.current;
            try {
                switch (part) {
                    case SQL_UPSERT_TARGET: parser.SortList(&up.target); break;
                    case SQL_UPSERT_TARGET_WHERE: up.target_where = parser.ParseExpr(kOr); break;
                    case SQL_UPSERT_SET: parser.SetList(&up.set); break;
                    case SQL_UPSERT_WHERE: up.where = parser.ParseExpr(kOr); break;
                    case SQL_UPSERT_COMPLETE:
                        up.first = span.first;
                        up.last = span.last;
                        up.do_update = span.update;
                        state.statement->upserts.push_back(std::move(up));
                        up = SqlUpsert{};
                        break;
                    case SQL_UPSERT_RETURNING: parser.SelColList(&state.statement->returning); break;
                }
                return true;
            } catch (...) {
                state.failure = std::current_exception();
                return false;
            }
        };
        if (!sql_parse_upsert(&cursor_, &adapter, apply)) {
            if (adapter.failure) std::rethrow_exception(adapter.failure);
            Fail();
        }
    }

    // --- SELECT -----------------------------------------------------------

    std::unique_ptr<SqlWith> ParseWith() {
        auto with = std::make_unique<SqlWith>();
        struct CteAdapter {
            Parser *parser;
            SqlWith *with;
            SqlCte current;
            std::exception_ptr failure;
        } adapter{this, with.get(), {}, {}};
        const auto apply = [](void *context, SqlCtePart part, SqlCteSpan span) {
            auto &state = *static_cast<CteAdapter *>(context);
            Parser &parser = *state.parser;
            SqlCte &cte = state.current;
            try {
                switch (part) {
                    case SQL_CTE_COLUMNS: parser.EidList(&cte.columns); break;
                    case SQL_CTE_QUERY: cte.select = parser.ParseSelect(); break;
                    case SQL_CTE_COMPLETE:
                        cte.first = span.name;
                        cte.name = parser.NameAt(span.name);
                        cte.last = span.last;
                        state.with->ctes.push_back(std::move(cte));
                        cte = SqlCte{};
                        break;
                }
                return true;
            } catch (...) {
                state.failure = std::current_exception();
                return false;
            }
        };
        if (!sql_parse_with(&cursor_, &with->first, &with->last, &with->recursive, &adapter, apply)) {
            if (adapter.failure) std::rethrow_exception(adapter.failure);
            Fail();
        }
        return with;
    }

    /** @brief select ::= [WITH [RECURSIVE] wqlist] selectnowith. */
    SqlSelectP ParseSelect() {
        if (Cur() == SqlTok::With) {
            const int first = Tok();
            std::unique_ptr<SqlWith> with = ParseWith();
            SqlSelectP sel = ParseSelectNoWith();
            sel->with = std::move(with);
            sel->first = first;
            return sel;
        }
        return ParseSelectNoWith();
    }

    /** @brief selectnowith ::= oneselect (multiselect_op oneselect)*. */
    SqlSelectP ParseSelectNoWith() {
        auto sel = std::make_unique<SqlSelect>();
        sel->first = Tok();
        struct CompoundAdapter {
            Parser *parser;
            SqlSelect *select;
            SqlCore core;
            std::exception_ptr failure;
        } adapter{this, sel.get(), {}, {}};
        const auto parse_core = [](void *context, int op, bool *order, bool *limit) {
            auto &state = *static_cast<CompoundAdapter *>(context);
            try {
                state.core.compound_op = op;
                state.parser->OneSelect(&state.core);
                *order = !state.core.order.empty();
                *limit = static_cast<bool>(state.core.limit);
                return true;
            } catch (...) {
                state.failure = std::current_exception();
                return false;
            }
        };
        const auto commit_core = [](void *context) {
            auto &state = *static_cast<CompoundAdapter *>(context);
            try {
                state.select->cores.push_back(std::move(state.core));
                state.core = SqlCore{};
                return true;
            } catch (...) {
                state.failure = std::current_exception();
                return false;
            }
        };
        int error_token;
        mepc::OwnedStr error;
        if (!sql_parse_compound_query(&cursor_, &sel->last, &error_token, error.get(),
                                      &adapter, parse_core, commit_core)) {
            if (adapter.failure) std::rethrow_exception(adapter.failure);
            if (error_token >= 0) FailAction(error_token, error.str());
            Fail();
        }
        return sel;
    }

    void OneSelect(SqlCore *core) {
        core->first = Tok();
        struct SelectAdapter {
            Parser *parser;
            SqlCore *core;
            std::exception_ptr failure;
            SqlExprList values_row;
        } adapter{this, core, {}, {}};
        const auto apply = [](void *context, SqlSelectClause clause) {
            auto &state = *static_cast<SelectAdapter *>(context);
            try {
                if (clause == SQL_SELECT_VALUES_ROW) {
                    if (!state.values_row.empty()) state.core->rows.push_back(std::move(state.values_row));
                    state.parser->NExprList(&state.values_row);
                } else {
                    state.parser->SelectClause(state.core, clause);
                }
                return true;
            } catch (...) {
                state.failure = std::current_exception();
                return false;
            }
        };
        if (!sql_parse_select_clauses(&cursor_, &core->distinct, &core->is_values, &adapter, apply)) {
            if (adapter.failure) std::rethrow_exception(adapter.failure);
            Fail();
        }
        if (!adapter.values_row.empty()) core->rows.push_back(std::move(adapter.values_row));
        core->last = LastTok();
    }

    void SelectClause(SqlCore *core, SqlSelectClause clause) {
        switch (clause) {
            case SQL_SELECT_COLUMNS: SelColList(&core->cols); break;
            case SQL_SELECT_FROM:
                core->has_from = true;
                SelTabList(&core->from);
                break;
            case SQL_SELECT_WHERE: core->where = ParseExpr(kOr); break;
            case SQL_SELECT_GROUP: NExprList(&core->group); break;
            case SQL_SELECT_HAVING: core->having = ParseExpr(kOr); break;
            case SQL_SELECT_WINDOW: WindowList(&core->windows); break;
            case SQL_SELECT_ORDER: SortList(&core->order); break;
            case SQL_SELECT_LIMIT: core->limit = ParseExpr(kOr); break;
            case SQL_SELECT_OFFSET: core->offset = ParseExpr(kOr); break;
            case SQL_SELECT_VALUES_ROW: break;
        }
    }

    void WindowList(SqlAstList<SqlWindowDef> *out) {
        struct WindowListAdapter {
            Parser *parser;
            SqlAstList<SqlWindowDef> *windows;
            SqlWindowDef current;
            std::exception_ptr failure;
        } adapter{this, out, {}, {}};
        const auto specification = [](void *context) {
            auto &state = *static_cast<WindowListAdapter *>(context);
            try {
                state.parser->Window(&state.current.spec);
                return true;
            } catch (...) {
                state.failure = std::current_exception();
                return false;
            }
        };
        const auto commit = [](void *context, int name) {
            auto &state = *static_cast<WindowListAdapter *>(context);
            try {
                state.current.name = state.parser->NameAt(name);
                state.windows->push_back(std::move(state.current));
                state.current = SqlWindowDef{};
                return true;
            } catch (...) {
                state.failure = std::current_exception();
                return false;
            }
        };
        if (!sql_parse_window_list(&cursor_, &adapter, specification, commit)) {
            if (adapter.failure) std::rethrow_exception(adapter.failure);
            Fail();
        }
    }

    /** @brief selcollist ::= (expr [as] | STAR | nm DOT STAR), comma separated. */
    void SelColList(SqlAstList<SqlResultCol> *out) {
        struct ResultAdapter {
            Parser *parser;
            SqlAstList<SqlResultCol> *columns;
            SqlExprP expression;
            std::exception_ptr failure;
        } adapter{this, out, {}, {}};
        const auto expression = [](void *context) {
            auto &state = *static_cast<ResultAdapter *>(context);
            try {
                state.expression = state.parser->ParseExpr(kOr);
                return true;
            } catch (...) {
                state.failure = std::current_exception();
                return false;
            }
        };
        const auto commit = [](void *context, SqlResultSyntax syntax) {
            auto &state = *static_cast<ResultAdapter *>(context);
            try {
                SqlResultCol col;
                col.first = syntax.first;
                col.last = syntax.last;
                col.star = syntax.star;
                col.expr = std::move(state.expression);
                if (syntax.table >= 0) col.star_table = state.parser->NameAt(syntax.table);
                if (syntax.alias >= 0) col.alias = state.parser->NameAt(syntax.alias);
                state.columns->push_back(std::move(col));
                return true;
            } catch (...) {
                state.failure = std::current_exception();
                return false;
            }
        };
        if (!sql_parse_result_list(&cursor_, &adapter, expression, commit)) {
            if (adapter.failure) std::rethrow_exception(adapter.failure);
            Fail();
        }
    }

    /** @brief seltablist: items joined by joinop. */
    void SelTabList(SqlAstList<SqlFromItem> *out) {
        struct FromListAdapter {
            Parser *parser;
            SqlAstList<SqlFromItem> *items;
            std::exception_ptr failure;
        } adapter{this, out, {}};
        const auto item = [](void *context, SqlParseJoin join) {
            auto &state = *static_cast<FromListAdapter *>(context);
            try {
                SqlFromItem item;
                item.join_first = join.first;
                item.join_last = join.last;
                item.comma_join = join.comma;
                item.natural = join.natural;
                item.left_or_right = join.outer_side;
                state.parser->SelTabItem(&item);
                state.items->push_back(std::move(item));
                return true;
            } catch (...) {
                state.failure = std::current_exception();
                return false;
            }
        };
        const auto text = [](void *context, int token) {
            return mepc::sv(static_cast<FromListAdapter *>(context)->parser->p_->Text(token));
        };
        mepc::OwnedStr error;
        int error_token;
        if (!sql_parse_from_list(&cursor_, &adapter, item, text, error.get(), &error_token)) {
            if (adapter.failure) std::rethrow_exception(adapter.failure);
            if (error.get()->len) FailAction(error_token, error.str());
            Fail();
        }
    }

    void SelTabItem(SqlFromItem *item) {
        item->first = Tok();
        struct FromAdapter {
            Parser *parser;
            SqlFromItem *item;
            std::exception_ptr failure;
        } adapter{this, item, {}};
        const auto apply = [](void *context, SqlFromPart part) {
            auto &state = *static_cast<FromAdapter *>(context);
            Parser &parser = *state.parser;
            SqlFromItem &item = *state.item;
            try {
                switch (part) {
                    case SQL_FROM_SUBQUERY:
                        item.kind = SqlFromItem::Subquery;
                        item.select = parser.ParseSelect();
                        break;
                    case SQL_FROM_GROUP:
                        item.kind = SqlFromItem::Group;
                        parser.SelTabList(&item.group);
                        break;
                    case SQL_FROM_ARGUMENTS: parser.NExprList(&item.args); break;
                    case SQL_FROM_ON: item.on = parser.ParseExpr(kOr); break;
                    case SQL_FROM_USING: parser.IdList(&item.using_cols); break;
                }
                return true;
            } catch (...) {
                state.failure = std::current_exception();
                return false;
            }
        };
        SqlFromSyntax syntax;
        if (!sql_parse_from_item(&cursor_, &syntax, &adapter, apply)) {
            if (adapter.failure) std::rethrow_exception(adapter.failure);
            Fail();
        }
        if (syntax.table_function) item->kind = SqlFromItem::TableFunc;
        if (syntax.db >= 0) item->db = NameAt(syntax.db);
        if (syntax.name >= 0) item->name = NameAt(syntax.name);
        if (syntax.alias >= 0) item->alias = NameAt(syntax.alias);
        if (syntax.indexed >= 0) item->indexed = NameAt(syntax.indexed);
        item->last = syntax.last;
    }

    template <typename Append>
    void ExpressionList(bool sort, Append append) {
        struct ListAdapter {
            Parser *parser;
            Append append;
            SqlExprP expression;
            std::exception_ptr failure;
        } adapter{this, std::move(append), {}, {}};
        const auto parse = [](void *context) {
            auto &state = *static_cast<ListAdapter *>(context);
            try {
                state.expression = state.parser->ParseExpr(kOr);
                return true;
            } catch (...) {
                state.failure = std::current_exception();
                return false;
            }
        };
        const auto commit = [](void *context) {
            auto &state = *static_cast<ListAdapter *>(context);
            try {
                state.append(std::move(state.expression));
                return true;
            } catch (...) {
                state.failure = std::current_exception();
                return false;
            }
        };
        if (!sql_parse_expression_list(&cursor_, sort, &adapter, parse, commit)) {
            if (adapter.failure) std::rethrow_exception(adapter.failure);
            Fail();
        }
    }

    void SortList(SqlAstList<SqlOrderTerm> *out) {
        ExpressionList(true, [out](SqlExprP expression) {
            SqlOrderTerm term;
            term.expr = std::move(expression);
            out->push_back(std::move(term));
        });
    }

    void NExprList(SqlExprList *out) {
        ExpressionList(false, [out](SqlExprP expression) { out->push_back(std::move(expression)); });
    }

    /** @brief window ::= [nm] [PARTITION BY nexprlist] [ORDER BY sortlist] frame_opt. */
    void Window(SqlWindowSpec *w) {
        w->first = Tok();
        struct WindowAdapter {
            Parser *parser;
            SqlWindowSpec *window;
            std::exception_ptr failure;
        } adapter{this, w, {}};
        const auto apply = [](void *context, SqlWindowPart part) {
            auto &state = *static_cast<WindowAdapter *>(context);
            Parser &parser = *state.parser;
            try {
                switch (part) {
                    case SQL_WINDOW_PARTITION: parser.NExprList(&state.window->partition); break;
                    case SQL_WINDOW_ORDER: parser.SortList(&state.window->order); break;
                    case SQL_WINDOW_BOUND: state.window->frame.push_back(parser.ParseExpr(kOr)); break;
                }
                return true;
            } catch (...) {
                state.failure = std::current_exception();
                return false;
            }
        };
        int base;
        if (!sql_parse_window(&cursor_, &base, &adapter, apply)) {
            if (adapter.failure) std::rethrow_exception(adapter.failure);
            Fail();
        }
        if (base >= 0) w->base = NameAt(base);
        w->last = LastTok();
    }

    // --- expressions ------------------------------------------------------

    void CheckQNumber(int tok) {
        mepc::OwnedStr error;
        sql_parse_qnumber_error(error.get(), mepc::sv(p_->Text(tok)));
        if (error.get()->len) FailAction(tok, error.str());
    }

    SqlExprP Term() {
        auto e = std::make_unique<SqlExpr>();
        e->kind = SqlExpr::Literal;
        if (Cur() == SqlTok::QNumber) CheckQNumber(Tok());
        e->op = e->first = e->last = Advance();
        return e;
    }

    SqlExprP Make(SqlExpr::Kind kind, int first) {
        auto e = std::make_unique<SqlExpr>();
        e->kind = kind;
        e->first = first;
        return e;
    }

    SqlExprP Binary(SqlExprP lhs, int op, SqlExprP rhs) {
        auto e = Make(SqlExpr::Binary, lhs->first);
        e->op = op;
        e->last = rhs->last;
        e->args.push_back(std::move(lhs));
        e->args.push_back(std::move(rhs));
        return e;
    }

    /**
     * @brief expr, read Pratt-style with parse.y's precedences.
     * @param min_prec the loosest operator this call may consume
     * @param no_top_and BETWEEN's middle operand: a top-level AND belongs to the BETWEEN
     */
    SqlExprP ParseExpr(int min_prec, bool no_top_and = false) {
        struct InfixAdapter {
            Parser *parser;
            SqlExprP lhs;
            std::exception_ptr failure;
        } adapter{this, ParsePrefix(), {}};
        const auto apply = [](void *context, SqlInfixAction action, int op, int rhs_prec) {
            auto &state = *static_cast<InfixAdapter *>(context);
            Parser &parser = *state.parser;
            try {
                switch (action) {
                    case SQL_INFIX_EQUALITY:
                        state.lhs = parser.ParseEqLevel(std::move(state.lhs));
                        break;
                    case SQL_INFIX_COLLATION: {
                        auto e = parser.Make(SqlExpr::Collate, state.lhs->first);
                        e->op = op;
                        e->collation = parser.ParseName(true);
                        e->last = parser.LastTok();
                        e->args.push_back(std::move(state.lhs));
                        state.lhs = std::move(e);
                        break;
                    }
                    case SQL_INFIX_BINARY: {
                        SqlExprP rhs = parser.ParseExpr(rhs_prec);
                        state.lhs = parser.Binary(std::move(state.lhs), op, std::move(rhs));
                        break;
                    }
                }
                return true;
            } catch (...) {
                state.failure = std::current_exception();
                return false;
            }
        };
        if (!sql_parse_infix_loop(&cursor_, min_prec, no_top_and, &adapter, apply))
            std::rethrow_exception(adapter.failure);
        return std::move(adapter.lhs);
    }

    /** @brief The operators that share EQ's precedence: = != IS [NOT] LIKE/MATCH BETWEEN IN ISNULL NOTNULL NOT NULL. */
    SqlExprP ParseEqLevel(SqlExprP lhs) {
        SqlPredicate pred;
        if (!sql_parse_predicate(&cursor_, &pred)) Fail();
        if (pred.kind == SQL_PREDICATE_BINARY) return Binary(std::move(lhs), pred.op, ParseExpr(kEq + 1));
        SqlExpr::Kind kind = SqlExpr::In;
        switch (pred.kind) {
            case SQL_PREDICATE_POSTFIX: kind = SqlExpr::Postfix; break;
            case SQL_PREDICATE_IS: kind = SqlExpr::Is; break;
            case SQL_PREDICATE_LIKE: kind = SqlExpr::Like; break;
            case SQL_PREDICATE_BETWEEN: kind = SqlExpr::Between; break;
            default: break;
        }
        auto e = Make(kind, lhs->first);
        e->op = pred.op;
        e->negated = pred.negated;
        e->args.push_back(std::move(lhs));
        if (kind == SqlExpr::Postfix) {
            e->last = pred.last;
            return e;
        }
        struct OperandAdapter {
            Parser *parser;
            SqlExpr *node;
            std::exception_ptr failure;
        } adapter{this, e.get(), {}};
        const auto apply = [](void *context, SqlPredicatePart part) {
            auto &state = *static_cast<OperandAdapter *>(context);
            Parser &parser = *state.parser;
            SqlExpr &node = *state.node;
            try {
                switch (part) {
                    case SQL_PREDICATE_RHS: node.args.push_back(parser.ParseExpr(kEq + 1)); break;
                    case SQL_PREDICATE_MIDDLE: node.args.push_back(parser.ParseExpr(kOr, true)); break;
                    case SQL_PREDICATE_LIST: parser.NExprList(&node.args); break;
                    case SQL_PREDICATE_QUERY: node.select = parser.ParseSelect(); break;
                }
                return true;
            } catch (...) {
                state.failure = std::current_exception();
                return false;
            }
        };
        SqlPredicateOperand operand;
        if (!sql_parse_predicate_operands(&cursor_, pred.kind, &operand, &adapter, apply)) {
            if (adapter.failure) std::rethrow_exception(adapter.failure);
            Fail();
        }
        if (operand.db >= 0) e->in_db = NameAt(operand.db);
        if (operand.table >= 0) e->in_table = NameAt(operand.table);
        e->last = kind == SqlExpr::In ? operand.last : e->args.back()->last;
        return e;
    }

    SqlExprP ParsePrefix() {
        const int first = Tok();
        int unary;
        switch (sql_parse_primary(&cursor_, &unary)) {
            case SQL_PRIMARY_UNARY: {
                auto e = Make(SqlExpr::Unary, first);
                e->op = Advance();
                e->args.push_back(ParseExpr(unary));
                e->last = e->args.back()->last;
                return e;
            }
            case SQL_PRIMARY_LITERAL: return Term();
            case SQL_PRIMARY_VARIABLE: {
                // parse.y: `#N` names a register, legal only in SQLite's own nested parses.
                const std::string_view v = p_->Text(Tok());
                if (sql_parse_register(mepc::sv(v))) {
                    error_ = SqlSyntaxError();
                    error_.tok = Tok();
                    // (sqlite3_error_offset() reports it inside CREATE/ALTER only: a query's resolver resets it.)
                    const SqlTok head = partial_ ? p_->tokens[static_cast<size_t>(partial_->first)].type : SqlTok::Eof;
                    error_.offset = sql_parse_register_offset(static_cast<SqlTokenKind>(head))
                                        ? p_->tokens[static_cast<size_t>(Tok())].start
                                        : -1;
                    sql_parse_syntax_message(error_.message.c(), SQL_TOK_VARIABLE, mepc::sv(v));
                    throw ParseFail();
                }
                auto e = Make(SqlExpr::Variable, first);
                e->op = e->last = Advance();
                return e;
            }
            case SQL_PRIMARY_STRUCTURED: return StructuredPrefix(first);
            case SQL_PRIMARY_FUNCTION: return FunctionCall();
            case SQL_PRIMARY_QUALIFIED: return ColumnRef();
            case SQL_PRIMARY_COLUMN: {
                auto e = Make(SqlExpr::Column, first);
                e->column = NameAt(Advance());
                e->last = e->first;
                return e;
            }
            default: Fail();
        }
    }

    SqlExprP StructuredPrefix(int first) {
        auto e = Make(SqlExpr::Paren, first);
        struct PrefixAdapter {
            Parser *parser;
            SqlExpr *node;
            std::exception_ptr failure;
        } adapter{this, e.get(), {}};
        const auto apply = [](void *context, SqlPrefixPart part) {
            auto &state = *static_cast<PrefixAdapter *>(context);
            Parser &parser = *state.parser;
            SqlExpr &node = *state.node;
            try {
                switch (part) {
                    case SQL_PREFIX_EXPR: node.args.push_back(parser.ParseExpr(kOr)); break;
                    case SQL_PREFIX_LIST: parser.NExprList(&node.args); break;
                    case SQL_PREFIX_SELECT: node.select = parser.ParseSelect(); break;
                    case SQL_PREFIX_TYPE: {
                        int first = -1, last = -1;
                        parser.TypeToken(&node.type, &first, &last);
                        break;
                    }
                }
                return true;
            } catch (...) {
                state.failure = std::current_exception();
                return false;
            }
        };
        SqlPrefixSyntax syntax;
        if (!sql_parse_structured_prefix(&cursor_, &syntax, &adapter, apply)) {
            if (adapter.failure) std::rethrow_exception(adapter.failure);
            Fail();
        }
        switch (syntax.type) {
            case SQL_TOK_LP:
                if (e->select) e->kind = SqlExpr::Subquery;
                else if (e->args.size() > 1) e->kind = SqlExpr::Row;
                break;
            case SQL_TOK_CAST: e->kind = SqlExpr::Cast; break;
            case SQL_TOK_CASE: e->kind = SqlExpr::Case; break;
            case SQL_TOK_EXISTS: e->kind = SqlExpr::Exists; break;
            case SQL_TOK_RAISE: e->kind = SqlExpr::Raise; break;
            default: break;
        }
        if (syntax.type != SQL_TOK_LP) e->op = syntax.op;
        e->has_operand = syntax.operand;
        e->has_else = syntax.else_branch;
        e->last = syntax.last;
        return e;
    }

    /** @brief nm DOT nm [DOT nm]. */
    SqlExprP ColumnRef() {
        auto e = Make(SqlExpr::Column, Tok());
        int db = -1, table, column;
        if (!sql_parse_column_ref(&cursor_, &db, &table, &column)) Fail();
        if (db >= 0) e->db = NameAt(db);
        e->table = NameAt(table);
        e->column = NameAt(column);
        e->last = LastTok();
        return e;
    }

    SqlExprP FunctionCall() {
        auto e = Make(SqlExpr::Func, Tok());
        struct FunctionAdapter {
            Parser *parser;
            SqlExpr *node;
            std::exception_ptr failure;
        } adapter{this, e.get(), {}};
        const auto apply = [](void *context, SqlFunctionPart part) {
            auto &state = *static_cast<FunctionAdapter *>(context);
            Parser &parser = *state.parser;
            SqlExpr &node = *state.node;
            try {
                switch (part) {
                    case SQL_FUNCTION_ARGS: parser.NExprList(&node.args); break;
                    case SQL_FUNCTION_ORDER: parser.SortList(&node.order); break;
                    case SQL_FUNCTION_FILTER: node.filter = parser.ParseExpr(kOr); break;
                    case SQL_FUNCTION_WINDOW:
                        node.over = std::make_unique<SqlWindowSpec>();
                        parser.Window(node.over.get());
                        break;
                }
                return true;
            } catch (...) {
                state.failure = std::current_exception();
                return false;
            }
        };
        SqlFunctionSyntax syntax;
        if (!sql_parse_function(&cursor_, &syntax, &adapter, apply)) {
            if (adapter.failure) std::rethrow_exception(adapter.failure);
            Fail();
        }
        e->func = NameAt(syntax.function);
        e->star = syntax.star;
        e->distinct = syntax.distinct;
        e->last = syntax.last;
        if (syntax.window_name >= 0) e->over_name = NameAt(syntax.window_name);
        return e;
    }

};

}  // namespace

SqlParse SqlParseScript(std::string_view text) {
    SqlParse p;
    p.text = text;
    sql_scan_script(str_view(p.text.c()), &p.tokens, &p.chunks);
    for (size_t i = 0; i < p.chunks.size(); i++) {
        Parser parser(&p, p.chunks[i], static_cast<int>(i));
        parser.Run();
    }
    return p;
}

bool SqlIsDotCommandLine(std::string_view line) { return sql_is_dot_command_line(mepc::sv(line)); }

namespace {

bool HasIncompleteParse(StrView text) {
    const SqlParse parse = SqlParseScript(std::string_view(text.ptr, text.len));
    for (const SqlSyntaxError &error : parse.errors) {
        if (error.message == "incomplete input") return true;
    }
    return false;
}

}  // namespace

bool SqlSettled(std::string_view text) {
    return sql_shell_settled(mepc::sv(text), HasIncompleteParse);
}

std::string SqlBlankDotCommands(std::string_view text) {
    mepc::OwnedStr out;
    sql_blank_dot_commands(out.get(), mepc::sv(text), HasIncompleteParse);
    return out.str();
}
