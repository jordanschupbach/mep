// C++ adapters for the SQL lexer and byte-based source positions.
#include "sql_ast.h"

#include "base/cxx_shim.h"

bool SqlIsFallback(SqlTok type) {
    return sql_is_fallback(static_cast<SqlTokenKind>(type));
}

SqlTok SqlKeywordType(std::string_view word) {
    return static_cast<SqlTok>(sql_keyword_type(mepc::sv(word)));
}

const std::vector<std::string> &SqlKeywordList() {
    static const std::vector<std::string> list = [] {
        std::vector<std::string> out;
        for (size_t i = 0; const char *word = sql_keyword_at(i); ++i) out.emplace_back(word);
        return out;
    }();
    return list;
}

std::vector<SqlToken> SqlTokenize(std::string_view text) {
    std::vector<SqlToken> out;
    SqlLexer lexer{mepc::sv(text), 0, SQL_TOK_EOF, false};
    SqlLexToken token;
    while (sql_lex_next(&lexer, &token)) {
        out.push_back(token);
    }
    return out;
}

std::string SqlDequote(std::string_view raw) {
    mepc::OwnedStr out;
    sql_dequote(out.get(), mepc::sv(raw));
    return out.str();
}

SqlLineIndex::SqlLineIndex(std::string_view text) : size_(static_cast<int>(text.size())) {
    sql_build_line_index(mepc::sv(text), &starts_);
}

SqlLineIndex::SqlLineIndex(const SqlLineIndex &other) : size_(other.size_) {
    sql_copy_line_index(&starts_, &other.starts_);
}

SqlLineIndex &SqlLineIndex::operator=(const SqlLineIndex &other) {
    sql_copy_line_index(&starts_, &other.starts_);
    size_ = other.size_;
    return *this;
}

SqlLineIndex::SqlLineIndex(SqlLineIndex &&other) noexcept
    : starts_(std::exchange(other.starts_, {})), size_(std::exchange(other.size_, 0)) {}

SqlLineIndex &SqlLineIndex::operator=(SqlLineIndex &&other) noexcept {
    if (this != &other) {
        std::free(starts_.items);
        starts_ = std::exchange(other.starts_, {});
        size_ = std::exchange(other.size_, 0);
    }
    return *this;
}

SqlByteRange SqlLineIndex::Range(int first, int end) const {
    SqlByteRange range;
    sql_byte_range(&starts_, first, end, &range);
    return range;
}

int SqlLineIndex::Line(int offset) const {
    return sql_line_for_offset(starts_.items, starts_.len, offset);
}

int SqlLineIndex::Col(int offset) const { return offset - starts_.items[static_cast<size_t>(Line(offset))]; }

int SqlLineIndex::LineStart(int line) const {
    return sql_line_start(starts_.items, starts_.len, size_, line);
}

int SqlLineIndex::Offset(int line, int col) const {
    return sql_line_offset(starts_.items, starts_.len, size_, line, col);
}

std::string_view SqlParse::Text(int tok) const {
    if (tok < 0 || static_cast<size_t>(tok) >= tokens.size()) return std::string_view();
    const SqlToken &t = tokens[static_cast<size_t>(tok)];
    return text.view().substr(static_cast<size_t>(t.start), static_cast<size_t>(t.len));
}

std::string SqlParse::Upper(int tok) const {
    mepc::OwnedStr out;
    sql_upper(out.get(), mepc::sv(Text(tok)));
    return out.str();
}
