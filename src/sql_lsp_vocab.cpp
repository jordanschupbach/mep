// C++ callers project their strings and schema records into the C vocabulary API.
#include "sql_lsp.h"

#include "base/cxx_shim.h"

const SqlLspFunction *SqlLspFindFunction(const std::string &name) {
    return sql_vocab_find_function(mepc::sv(name));
}

const SqlLspPragma *SqlLspFindPragma(const std::string &name) {
    return sql_vocab_find_pragma(mepc::sv(name));
}

const SqlLspKeywordDoc *SqlLspFindKeywordDoc(const std::string &name) {
    return sql_vocab_find_keyword(mepc::sv(name));
}

bool SqlLspArityOk(const SqlLspFunction &function, int n) {
    return sql_vocab_arity_ok(&function, n);
}

std::string SqlLspWrap(const std::string &text, size_t width) {
    mepc::OwnedStr out;
    sql_vocab_wrap(out.get(), mepc::sv(text), width);
    return out.str();
}

namespace {

const char *ObjectKindName(SqlLspObject::Kind kind) {
    switch (kind) {
        case SqlLspObject::Table: return "table";
        case SqlLspObject::View: return "view";
        case SqlLspObject::Index: return "index";
        case SqlLspObject::Trigger: return "trigger";
        case SqlLspObject::VirtualTable: return "virtual table";
        case SQL_SCHEMA_NO_OBJECT: break;
    }
    return "table";
}

}  // namespace

std::string SqlLspDescribe(const std::string &name, const std::vector<SqlLspObject> &objects) {
    std::vector<SqlVocabObject> views;
    std::vector<std::vector<SqlVocabColumn>> columns(objects.size());
    views.reserve(objects.size());
    for (size_t i = 0; i < objects.size(); ++i) {
        const SqlLspObject &object = objects[i];
        auto &entries = columns[i];
        entries.reserve(object.columns.size());
        for (const SqlLspColumn &column : object.columns) {
            entries.push_back({mepc::sv(column.name), mepc::sv(column.type), column.primary_key, column.not_null});
        }
        views.push_back({ObjectKindName(object.kind), mepc::sv(object.name), mepc::sv(object.table),
                         mepc::sv(object.sql), entries.data(), entries.size()});
    }
    mepc::OwnedStr out;
    sql_vocab_describe(out.get(), mepc::sv(name), views.data(), views.size());
    return out.str();
}
