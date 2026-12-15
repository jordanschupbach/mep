// mep's Crystal formatter: Format() with its proof-reading, and the
// formatter's plumbing -- the original's lexer-sync helpers, writing,
// indentation and `finish` with its post-passes. See crystal_format.h and
// crystal_format_internal.h.

#include "crystal_format.h"
#include "crystal_format_api.h"

#include <algorithm>
#include <cstring>
#include <memory>

#include "crystal_format_internal.h"

namespace crfmt {

using crystal::Lexer;
using crystal::SyntaxError;

// --- text helpers ---------------------------------------------------------------------

namespace {

[[noreturn]] void IndexError() { throw FormatBug("Index out of bounds"); }

}  // namespace

std::string Strip(std::string_view s) {
    const size_t end = crystal_format_rstrip(s.data(), s.size());
    const size_t start = crystal_format_lstrip(s.data(), end);
    return std::string(s.substr(start, end - start));
}

std::string Rstrip(std::string_view s) {
    return std::string(s.substr(0, crystal_format_rstrip(s.data(), s.size())));
}

std::string CharsFrom(std::string_view s, size_t from) {
    bool ok;
    const size_t offset = crystal_format_byte_of_char(s.data(), s.size(), from, &ok);
    if (!ok) IndexError();
    return std::string(s.substr(offset));
}

std::string CharsTo(std::string_view s, size_t n) {
    bool ok;
    return std::string(s.substr(0, crystal_format_byte_of_char(s.data(), s.size(), n, &ok)));
}

char32_t CharAt(std::string_view s, size_t i) {
    return crystal_format_char_at(s.data(), s.size(), i);
}

namespace {

bool StartsWith(std::string_view s, std::string_view p) { return s.substr(0, p.size()) == p; }
size_t CharCount(std::string_view s) { return crystal::Utf8Length(s); }

// Crystal's String#[](start, count) for a range with an open or given end (characters).
std::string CrSlice(std::string_view s, long start, long end_excl, bool to_end) {
    const long size = static_cast<long>(CharCount(s));
    if (start < 0) start += size;
    if (start < 0 || start > size) IndexError();
    long end = to_end ? size : end_excl;
    if (!to_end && end < 0) end += size;
    end = std::min(end, size);
    const long count = std::max(end - start, 0L);
    bool ok;
    const size_t b = crystal_format_byte_of_char(s.data(), s.size(), static_cast<size_t>(start), &ok);
    const size_t e = crystal_format_byte_of_char(s.data(), s.size(), static_cast<size_t>(start + count), &ok);
    return std::string(s.substr(b, e - b));
}

template <typename V>
auto &ArrayAt(V &v, long i) {
    const long size = static_cast<long>(v.size());
    if (i < 0) i += size;
    if (i < 0 || i >= size) IndexError();
    return v[static_cast<size_t>(i)];
}

std::vector<std::string> CollectLines(const std::string& text, bool chomp) {
    std::vector<std::string> lines;
    struct Context {
        const std::string& text;
        std::vector<std::string>& lines;
    } context{text, lines};
    crystal_format_lines(text.data(), text.size(), chomp, [](void* data, size_t offset, size_t length) {
        auto& output = *static_cast<Context*>(data);
        output.lines.emplace_back(output.text, offset, length);
    }, &context);
    return lines;
}

}  // namespace

// --- construction ----------------------------------------------------------------------

FormatterStorage::FormatterStorage(std::string_view source) {
    crystal_format_state_init(this, sv_make(source.data(), source.size()));
}

FormatterStorage::~FormatterStorage() {
    crystal_format_state_free(this, [](void* token) { delete static_cast<Token*>(token); });
}

Formatter::Formatter(std::string_view source)
    : FormatterStorage(source), lexer_(std::string_view(str_cstr(&source_), source_.len)) {
    lexer_.comments_enabled = true;
    lexer_.count_whitespace = true;
    lexer_.wants_raw = true;
    tok_ = &lexer_.next_token();
    shebang_ = tok_->type == Tok::COMMENT && StartsWith(tok_->value_s(), "#!");
    crystal_format_push_scope(this);
    crystal_format_add_comment_column(this, kNoColumn);
}

std::string Formatter::FormatSource(std::string_view source) {
    crystal::Ast ast;
    crystal::Parser parser(source, ast);
    Node *nodes = parser.parse();
    Formatter formatter(source);
    formatter.skip_space_or_newline();
    formatter.accept(nodes);
    return formatter.finish();
}

Node *Formatter::string_literal(const std::string &value) {
    Node *n = make(NodeKind::StringLiteral);
    n->value = value;
    return n;
}

Node *Formatter::new_call(Node *obj, const std::string &name, std::vector<Node *> args) {
    Node *n = make(NodeKind::Call);
    n->obj = obj;
    n->name = name;
    n->args = std::move(args);
    return n;
}

Node *Formatter::expressions_from(const std::vector<Node *> &exps) {
    if (exps.empty()) return nop();
    if (exps.size() == 1) return exps[0];
    Node *e = make(NodeKind::Expressions);
    e->exps = exps;
    return e;
}

// --- the token stream -------------------------------------------------------------------

Token &Formatter::next_token() {
    const int current_line_number = lexer_.line_number;
    tok_ = &lexer_.next_token();
    if (tok_->type == Tok::DELIMITER_START) {
        increment_lines(lexer_.line_number - current_line_number);
    } else if (tok_->type == Tok::NEWLINE) {
        if (!lexer_.heredocs.empty() && !consuming_heredocs_) {
            write_line();
            consume_heredocs();
        }
    }
    return *tok_;
}

Token &Formatter::next_string_token() {
    const int current_line_number = lexer_.line_number;
    const crystal::DelimiterState ds = tok_->delimiter_state;
    tok_ = &lexer_.next_string_token(ds);
    increment_lines(lexer_.line_number - current_line_number);
    return *tok_;
}

Token &Formatter::next_string_array_token() {
    tok_ = &lexer_.next_string_array_token();
    return *tok_;
}

void Formatter::next_macro_token() {
    const int current_line_number = lexer_.line_number;
    const char32_t ch = lexer_.current_char();
    const crystal::MacroState ms = macro_state_;
    tok_ = &lexer_.next_macro_token(ms, false);
    macro_state_ = tok_->macro_state;
    increment_lines(lexer_.line_number - current_line_number);
    // Unescape
    if (ch == '\\' && !StartsWith(tok_->raw_view(), "\\")) str_insert(&tok_->raw, 0, SV_LIT("\\"));
}

const CrystalWhitespaceOps Formatter::whitespace_ops_{
    &statement_space_ops_,
    [](const void* data) { return static_cast<const Formatter*>(data)->tok_->passed_backslash_newline; },
    [](void* data, const char* text) { static_cast<Formatter*>(data)->write(text); },
    [](void* data) { static_cast<Formatter*>(data)->write_indent(); },
    [](void* data, bool indent, bool consume_newline, bool next_end) {
        static_cast<Formatter*>(data)->write_comment(indent, consume_newline, next_end);
    },
};

bool Formatter::skip_space(bool write_comma, bool consume_newline) {
    return crystal_format_skip_space(this, write_comma, consume_newline, &whitespace_ops_, this);
}

bool Formatter::skip_space_at(int indent, bool write_comma) {
    return indent_at(indent, [&] { return skip_space(write_comma); });
}

bool Formatter::skip_space_or_newline(bool last, bool at_least_one, bool next_comes_end) {
    (void)next_comes_end;
    return crystal_format_skip_layout(this, last, at_least_one, &whitespace_ops_, this);
}

bool Formatter::skip_space_or_newline_at(int indent, bool last, bool at_least_one, bool next_comes_end) {
    return indent_at(indent, [&] { return skip_space_or_newline(last, at_least_one, next_comes_end); });
}

const CrystalStatementSpaceOps Formatter::statement_space_ops_{
    [](const void* data) { return static_cast<CrystalTokenKind>(static_cast<const Formatter*>(data)->tok_->type); },
    [](void* data, bool skip_space) {
        auto& formatter = *static_cast<Formatter*>(data);
        if (skip_space) formatter.next_token_skip_space();
        else formatter.next_token();
    },
    [](void* data) { return static_cast<Formatter*>(data)->skip_space(); },
    [](void* data, bool last, bool at_least_one) {
        static_cast<Formatter*>(data)->skip_space_or_newline(last, at_least_one);
    },
    [](void* data) { static_cast<Formatter*>(data)->write_line(); },
};

bool Formatter::skip_space_write_line() {
    return crystal_format_space_line(this, &statement_space_ops_, this);
}

void Formatter::skip_semicolon() {
    crystal_format_skip_semicolons(CRYSTAL_SKIP_SEMICOLONS, &statement_space_ops_, this);
}

bool Formatter::skip_semicolon_or_space() {
    return crystal_format_skip_semicolons(CRYSTAL_SKIP_SEMICOLONS_SPACE, &statement_space_ops_, this);
}

void Formatter::skip_semicolon_or_space_or_newline() {
    crystal_format_skip_semicolons(CRYSTAL_SKIP_SEMICOLONS_LAYOUT, &statement_space_ops_, this);
}

void Formatter::jump_semicolon() {
    crystal_format_skip_semicolons(CRYSTAL_SKIP_AROUND_SEMICOLONS, &statement_space_ops_, this);
}

void Formatter::write_comment(bool needs_indent, bool consume_newline, bool next_comes_end) {
    struct Context {
        Formatter& formatter;
        std::string raw;
    } context{*this, {}};
    const CrystalFormatCommentOps ops{
        [](const void* data) { return static_cast<const Context*>(data)->formatter.tok_->type == Tok::COMMENT; },
        [](const void* data) { return static_cast<const Context*>(data)->formatter.line_output_.len == 0; },
        [](void* data) { static_cast<Context*>(data)->formatter.write_indent(); },
        [](void* data) {
            auto& ctx = *static_cast<Context*>(data);
            ctx.raw = ctx.formatter.tok_->value_s();
            return CrystalFormatView{ctx.raw.data(), ctx.raw.size()};
        },
        [](const void* data) {
            const auto& last = static_cast<const Context*>(data)->formatter.last_write_;
            return last.len && !AsciiWhitespace(static_cast<unsigned char>(last.ptr[last.len - 1]));
        },
        [](void* data) { static_cast<Context*>(data)->formatter.write(" "); },
        [](void* data) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            const auto& line = formatter.line_output_;
            if (crystal_format_lstrip(line.ptr, line.len) < line.len)
                formatter.comment_columns_.items[formatter.comment_columns_.len - 1] = formatter.column_;
        },
        [](void* data, bool bare, bool format) {
            crystal_format_record_fence(&static_cast<Context*>(data)->formatter, bare, format);
        },
        [](void* data, CrystalFormatComment text) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            std::string value;
            if (text.prefix.size) value.append(text.prefix.data, text.prefix.size);
            if (text.body.size) value.append(text.body.data, text.body.size);
            formatter.wrote_comment_ = true;
            formatter.write(value);
        },
        [](void* data) { static_cast<Context*>(data)->formatter.next_token_skip_space(); },
        [](void* data, bool next_end) {
            auto& formatter = static_cast<Context*>(data)->formatter;
            formatter.consume_newlines(next_end);
            formatter.skip_space_or_newline();
        },
    };
    crystal_format_comments(needs_indent, consume_newline, next_comes_end, &ops, &context);
}

void Formatter::consume_newlines(bool next_comes_end) {
    crystal_format_consume_lines(this, next_comes_end, &statement_space_ops_, this);
}

void Formatter::indent_node(Node *node) {
    indent2([&] { accept(node); });
}

void Formatter::indent_node(int indent, Node *node) {
    indent_at(indent, [&] { accept(node); });
}

void Formatter::no_indent(Node *node) {
    no_indent_do([&] { accept(node); });
}

void Formatter::write_indent(int indent) {
    for (int i = 0; i < indent; i++) write(" ");
}

void Formatter::write_indent(int indent, Node *node) {
    if (!node->is(NodeKind::Nop)) write_indent(indent);
    indent_node(indent, node);
}

void Formatter::write(std::string_view s) {
    crystal_format_state_write(this, s.data(), s.size());
}

void Formatter::write_line() {
    crystal_format_state_line(this);
    increment_line();
    crystal_format_state_finish_line(this);
}

void Formatter::increment_line() {
    line_++;
    crystal_format_add_comment_column(this, kNoColumn);
}

void Formatter::decrement_line() {
    line_--;
    if (!comment_columns_.len) IndexError();
    --comment_columns_.len;
}

void Formatter::increment_lines(int count) {
    if (count < 0) {
        for (int i = 0; i < -count; i++) decrement_line();
    } else {
        for (int i = 0; i < count; i++) increment_line();
    }
}

// --- finish and the post-passes ----------------------------------------------------------

std::string Formatter::finish() {
    struct Context {
        Formatter& formatter;
        std::vector<std::string> lines;
        std::string result;
    } context{*this, {}, {}};
    const CrystalFinishOps ops{
        [](void* data) { return static_cast<Context*>(data)->formatter.skip_space(); },
        [](void* data) { static_cast<Context*>(data)->formatter.write_line(); },
        [](void* data) { static_cast<Context*>(data)->formatter.skip_space_or_newline(true); },
        [](void* data) {
            auto& ctx = *static_cast<Context*>(data);
            const auto& output = ctx.formatter.output_;
            ctx.lines = CollectLines(Rstrip({str_cstr(&output), output.len}), false);
        },
        [](void* data, CrystalFinishPass pass) {
            auto& ctx = *static_cast<Context*>(data);
            auto& formatter = ctx.formatter;
            switch (pass) {
                case CRYSTAL_FINISH_HEREDOCS: formatter.fix_heredocs(ctx.lines); break;
                case CRYSTAL_FINISH_WHENS: formatter.align_infos(ctx.lines, formatter.when_infos_); break;
                case CRYSTAL_FINISH_HASHES: formatter.align_infos(ctx.lines, formatter.hash_infos_); break;
                case CRYSTAL_FINISH_ASSIGNMENTS: formatter.align_infos(ctx.lines, formatter.assign_infos_); break;
                case CRYSTAL_FINISH_COMMENTS: formatter.align_comments(ctx.lines); break;
                case CRYSTAL_FINISH_DOCS: formatter.format_doc_comments(ctx.lines); break;
            }
        },
        [](void* data) {
            auto& ctx = *static_cast<Context*>(data);
            crystal_format_write_lines(ctx.lines.size(), [](const void* lines, size_t index, size_t* size,
                                                           bool* preserve) {
                const auto& output = *static_cast<const Context*>(lines);
                const auto& line = output.lines[index];
                *size = line.size();
                *preserve = crystal_format_line_preserved(&output.formatter, static_cast<int>(index));
                return line.data();
            }, &ctx, [](void* output, const char* text, size_t size) {
                static_cast<std::string*>(output)->append(text, size);
            }, &ctx.result);
        },
        [](void* data) {
            auto& result = static_cast<Context*>(data)->result;
            result = CrSlice(result, 0, 1, false) + CrSlice(result, 2, 0, true);
        },
    };
    if (!crystal_format_finish(this, &ops, &context)) throw FormatBug("BUG: unclosed parenthesis");
    return std::move(context.result);
}

void Formatter::fix_heredocs(std::vector<std::string> &lines) {
    const bool complete = crystal_format_fix_heredocs(
        heredoc_fixes_.items, heredoc_fixes_.len,
        [](const void* context, int index, size_t* size) {
            const auto& line = ArrayAt(*static_cast<const std::vector<std::string>*>(context), index);
            *size = line.size();
            return line.data();
        },
        [](void* context, int index, size_t count) {
            auto& line = ArrayAt(*static_cast<std::vector<std::string>*>(context), index);
            line.erase(0, count);
        }, &lines);
    if (!complete) throw FormatBug("Empty enumerable");
}

namespace {

void PadLine(void* context, int index, int column, int gap) {
    auto& line = ArrayAt(*static_cast<std::vector<std::string>*>(context), index);
    std::string padded = CrSlice(line, 0, column, false);
    if (gap > 0) padded.append(static_cast<size_t>(gap), ' ');
    padded += CrSlice(line, column, 0, true);
    line = std::move(padded);
}

}  // namespace

void Formatter::align_infos(std::vector<std::string>& lines, const CrystalFormatAlignArray& infos) {
    crystal_format_align_infos(infos.items, infos.len, comment_columns_.items, comment_columns_.len,
                              kNoColumn, PadLine, &lines);
}

void Formatter::align_comments(std::vector<std::string>& lines) {
    crystal_format_align_comments(lines.size(), comment_columns_.items, comment_columns_.len,
                                 kNoColumn, PadLine, &lines);
}

void Formatter::format_doc_comments(std::vector<std::string> &lines) {
    struct Context {
        const CrystalFormatDocArray& comments;
        std::vector<std::string>& lines;
        std::string source;
        std::string formatted;
        std::vector<std::string> replacement;
    } context{doc_comments_, lines, {}, {}, {}};
    const CrystalFormatDocsOps ops{
        [](const void* data, size_t index, int* first, int* last) {
            const auto& range = static_cast<const Context*>(data)->comments.items[index];
            *first = range.start_line;
            *last = range.end_line;
        },
        [](const void* data, int index) {
            const auto& line = ArrayAt(static_cast<const Context*>(data)->lines, index);
            return CrystalFormatView{line.data(), line.size()};
        },
        [](void* data) {
            auto& ctx = *static_cast<Context*>(data);
            ctx.source.clear();
            ctx.replacement.clear();
        },
        [](void* data, const char* text, size_t size) { static_cast<Context*>(data)->source.append(text, size); },
        [](void* data, CrystalFormatView* formatted) {
            auto& ctx = *static_cast<Context*>(data);
            try {
                ctx.formatted = FormatSource(ctx.source);
            } catch (const SyntaxError&) {
                return false;
            }
            *formatted = CrystalFormatView{ctx.formatted.data(), ctx.formatted.size()};
            return true;
        },
        [](void* data, size_t column, CrystalFormatView line) {
            auto& result = static_cast<Context*>(data)->replacement.emplace_back(column, ' ');
            result.append("# ").append(line.data, line.size);
        },
        [](void* data, int first, int last) {
            auto& ctx = *static_cast<Context*>(data);
            const auto end = std::min<long>(static_cast<long>(last) + 1, static_cast<long>(ctx.lines.size()));
            ctx.lines.erase(ctx.lines.begin() + first, ctx.lines.begin() + end);
            ctx.lines.insert(ctx.lines.begin() + first, ctx.replacement.begin(), ctx.replacement.end());
        },
    };
    const auto status = crystal_format_docs(doc_comments_.len, &ops, &context);
    if (status == CRYSTAL_DOC_MISSING_MARKER) throw FormatBug("Nil assertion failed");
    if (status == CRYSTAL_DOC_EMPTY_LINE) IndexError();
}

// --- writing keywords and tokens ---------------------------------------------------------

void Formatter::write_keyword(Keyword keyword) {
    check_keyword(keyword);
    write(keyword);
    next_token();
}

void Formatter::write_keyword(const char *before, Keyword keyword) {
    write(before);
    write_keyword(keyword);
}

void Formatter::write_keyword(Keyword keyword, const char *after, bool skip_space_or_newline_) {
    write_keyword(keyword);
    write(after);
    if (skip_space_or_newline_) skip_space_or_newline();
}

void Formatter::write_keyword(const char *before, Keyword keyword, const char *after) {
    const bool passed_backslash_newline = tok_->passed_backslash_newline;
    skip_space();
    if (passed_backslash_newline && std::strcmp(before, " ") == 0) {
        // Nothing
    } else {
        write(before);
    }
    write_keyword(keyword);
    write(after);
    skip_space_or_newline();
}

void Formatter::write_token(Tok type) {
    check(type);
    write(type);
    next_token();
}

void Formatter::write_token(const char *before, Tok type) {
    write(before);
    write_token(type);
}

void Formatter::write_token(Tok type, const char *after) {
    write_token(type);
    write(after);
}

void Formatter::write_token(const char *before, Tok type, const char *after) {
    write(before);
    write_token(type);
    write(after);
}

void Formatter::unexpected(const std::string &expecting) {
    throw FormatBug("expecting " + expecting + ", not `" + crystal::TokName(tok_->type) + ", " + tok_->value_s() +
                    "`, at :" + std::to_string(tok_->line_number) + ":" + std::to_string(tok_->column_number));
}

void Formatter::check_keyword(Keyword k) {
    if (!tok_->keyword(k)) unexpected(std::string("keyword ") + crystal::KeywordName(k));
}

void Formatter::check_keyword(Keyword a, Keyword b) {
    if (!tok_->keyword(a) && !tok_->keyword(b))
        unexpected(std::string("keyword ") + crystal::KeywordName(a) + " or " + crystal::KeywordName(b));
}

void Formatter::check(Tok type) {
    if (tok_->type != type) unexpected(crystal::TokName(type));
}

void Formatter::check(Tok a, Tok b) {
    if (tok_->type != a && tok_->type != b) unexpected(std::string(crystal::TokName(a)) + " or " + crystal::TokName(b));
}

void Formatter::check_end() {
    if (tok_->type == Tok::OP_SEMICOLON) next_token_skip_space_or_newline();
    check_keyword(Keyword::END);
}

bool Formatter::check_macro_whitespace() {
    if (lexer_.current_char() == '\\' && AsciiWhitespace(lexer_.peek_next_char())) {
        lexer_.next_char();
        write("\\");
        write(lexer_.skip_macro_whitespace());
        macro_state_.whitespace = true;
        increment_line();
        return true;
    }
    return false;
}

// --- Format() and the proof-reading --------------------------------------------------------

namespace {

struct Checked {
    crystal::Ast ast;
    Node *root = nullptr;
    std::vector<std::string> comments;
    std::string error;
    int error_line = 0;
};

std::unique_ptr<Checked> ParseForCheck(std::string_view src, bool want_comments) {
    auto c = std::make_unique<Checked>();
    try {
        crystal::Parser parser(src, c->ast);
        if (want_comments) parser.comment_sink = &c->comments;
        c->root = parser.parse();
    } catch (const SyntaxError &e) {
        c->root = nullptr;
        c->error = e.what();
        c->error_line = e.line;
    }
    return c;
}

bool SameTree(const Node *a, const Node *b);

// The texts the trees being compared were parsed from.
struct CheckSources {
    std::string_view a, b;
};
thread_local const CheckSources *g_sources = nullptr;

// Whether `src` has `what` at `loc` (a line and a column in characters).
bool TextAt(std::string_view src, crystal::Location loc, std::string_view what) {
    return loc.known() &&
           crystal_format_text_at(src.data(), src.size(), loc.line, loc.column, what.data(), what.size());
}

// A `__LINE__` (which the parser replaces with its line number) on both sides.
bool BothMagicLine(const Node *a, const Node *b) {
    return g_sources && a->kind == NodeKind::NumberLiteral && b->kind == NodeKind::NumberLiteral &&
           TextAt(g_sources->a, crystal::Loc(a), "__LINE__") && TextAt(g_sources->b, crystal::Loc(b), "__LINE__");
}

// An Expressions that is a single parenthesized expression is that expression
// (the formatter writes `foo (a)` as `foo(a)`).
const Node *Unwrap(const Node *n) {
    while (n && n->kind == NodeKind::Expressions && n->keyword == crystal::ExpressionsKeyword::Paren && n->exps.size() == 1 &&
           !n->exps[0]->is(NodeKind::Nop))
        n = n->exps[0];
    return n;
}

// The children of an Expressions with runs of macro literals joined.
struct Piece {
    const Node *node = nullptr;
    std::string literal;  // when node is null
};

std::vector<Piece> Pieces(const std::vector<Node *> &exps, NodeKind joined = NodeKind::MacroLiteral) {
    std::vector<Piece> out;
    for (const Node *e : exps) {
        if (e->kind == joined) {
            if (out.empty() || out.back().node) out.push_back(Piece{});
            out.back().literal += e->value;
        } else {
            out.push_back(Piece{e, {}});
        }
    }
    return out;
}

// Two runs of macro text: the same but for whitespace, or both Crystal code that parses to the same tree.
bool SameMacroText(const std::string &a, const std::string &b) {
    if (crystal_format_same_nonspace(a.data(), a.size(), b.data(), b.size())) return true;
    auto pa = ParseForCheck(a, false);
    auto pb = ParseForCheck(b, false);
    if (!pa->root || !pb->root) return false;
    const CheckSources sources{a, b};
    const CheckSources *outer = g_sources;
    g_sources = &sources;
    const bool same = SameTree(pa->root, pb->root);
    g_sources = outer;
    return same;
}

// A string's pieces with runs of literal text joined (the formatter writes `\;` as `;`, one piece fewer).
bool SameStringPieces(const std::vector<Node *> &a, const std::vector<Node *> &b) {
    const std::vector<Piece> pa = Pieces(a, NodeKind::StringLiteral), pb = Pieces(b, NodeKind::StringLiteral);
    if (pa.size() != pb.size()) return false;
    for (size_t i = 0; i < pa.size(); i++) {
        if (!pa[i].node != !pb[i].node) return false;
        if (pa[i].node ? !SameTree(pa[i].node, pb[i].node) : pa[i].literal != pb[i].literal) return false;
    }
    return true;
}

bool SameList(const std::vector<Node *> &a, const std::vector<Node *> &b) {
    const std::vector<Piece> pa = Pieces(a), pb = Pieces(b);
    if (pa.size() != pb.size()) return false;
    for (size_t i = 0; i < pa.size(); i++) {
        if (!pa[i].node != !pb[i].node) return false;
        if (pa[i].node) {
            if (!SameTree(pa[i].node, pb[i].node)) return false;
        } else if (!SameMacroText(pa[i].literal, pb[i].literal)) {
            return false;
        }
    }
    return true;
}

// `def foo(&)` is how the formatter writes a yielding `def foo`.
bool AnonymousBlockArg(const Node *def, const Node *arg) {
    return def->kind == NodeKind::Def && def->block_arity >= 0 &&
           (!arg || (arg->name.empty() && !arg->restriction && arg->annotations.empty()));
}

bool SameTree(const Node *a, const Node *b) {
    a = Unwrap(a);
    b = Unwrap(b);
    if (!a || !b) return !a && !b;
    // `- 1` (a call of unary minus) is written `-1` (a negative literal).
    auto signed_literal = [](const Node *call, const Node *lit) {
        return call->kind == NodeKind::Call && (call->name == "-" || call->name == "+") && call->obj &&
               call->obj->kind == NodeKind::NumberLiteral && call->args.empty() && !call->block &&
               !call->block_arg && !call->has_named_args && lit->kind == NodeKind::NumberLiteral &&
               lit->number_kind == call->obj->number_kind && lit->value == call->name + call->obj->value;
    };
    if (signed_literal(a, b) || signed_literal(b, a)) return true;
    if (BothMagicLine(a, b)) return true;
    if (a->kind != b->kind) {
        // A lone macro literal against an Expressions of them (or the reverse).
        auto lit = [](const Node *n, std::string *out) {
            if (n->kind == NodeKind::MacroLiteral) {
                *out = n->value;
                return true;
            }
            if (n->kind != NodeKind::Expressions) return false;
            for (const Node *e : n->exps) {
                if (e->kind != NodeKind::MacroLiteral) return false;
                *out += e->value;
            }
            return true;
        };
        std::string ta, tb;
        return lit(a, &ta) && lit(b, &tb) && SameMacroText(ta, tb);
    }
    if (a->kind == NodeKind::MacroLiteral) return SameMacroText(a->value, b->value);
    if (a->name != b->name || a->value != b->value || a->external_name != b->external_name || a->ch != b->ch ||
        a->number_kind != b->number_kind || a->bool_value != b->bool_value || a->regex_options != b->regex_options ||
        a->magic != b->magic || a->visibility != b->visibility || a->modifier != b->modifier ||
        a->suffix != b->suffix || a->splat_index != b->splat_index || a->block_arity != b->block_arity)
        return false;
    if (a->global != b->global || a->exclusive != b->exclusive || a->ternary != b->ternary ||
        a->is_abstract != b->is_abstract || a->is_struct != b->is_struct || a->nil_check != b->nil_check ||
        a->exhaustive != b->exhaustive || a->args_in_brackets != b->args_in_brackets || a->varargs != b->varargs ||
        a->output != b->output || a->is_unless != b->is_unless || a->implicit != b->implicit ||
        a->suffix_ != b->suffix_ || a->is_union != b->is_union || a->volatile_ != b->volatile_ ||
        a->alignstack != b->alignstack || a->intel != b->intel || a->can_throw != b->can_throw ||
        a->has_exps != b->has_exps || a->has_exps2 != b->has_exps2 || a->has_names != b->has_names ||
        a->has_name != b->has_name || a->has_real_name != b->has_real_name || a->has_of != b->has_of ||
        a->names != b->names)
        return false;
    if (a->kind == NodeKind::Expressions && a->keyword != b->keyword) return false;
    if (a->kind == NodeKind::StringInterpolation && !SameStringPieces(a->exps, b->exps)) return false;
    const Node *ca[] = {a->obj, a->exp, a->cond, a->then_, a->else_, a->body, a->target, a->value_node, a->left,
                        a->right, a->block, a->receiver, a->return_type, a->restriction, a->default_value,
                        a->superclass, a->of, a->name_node, a->scope, a->ensure_, a->double_splat, a->def_, a->var,
                        a->declared_type, a->of_key, a->of_value};
    const Node *cb[] = {b->obj, b->exp, b->cond, b->then_, b->else_, b->body, b->target, b->value_node, b->left,
                        b->right, b->block, b->receiver, b->return_type, b->restriction, b->default_value,
                        b->superclass, b->of, b->name_node, b->scope, b->ensure_, b->double_splat, b->def_, b->var,
                        b->declared_type, b->of_key, b->of_value};
    for (size_t i = 0; i < sizeof(ca) / sizeof(ca[0]); i++)
        if (!SameTree(ca[i], cb[i])) return false;
    if (!(AnonymousBlockArg(a, a->block_arg) && AnonymousBlockArg(b, b->block_arg)) &&
        !SameTree(a->block_arg, b->block_arg))
        return false;
    if ((a->kind != NodeKind::StringInterpolation && !SameList(a->exps, b->exps)) || !SameList(a->exps2, b->exps2) || !SameList(a->args, b->args) ||
        !SameList(a->named_args, b->named_args) || !SameList(a->annotations, b->annotations))
        return false;
    if (a->entries.size() != b->entries.size() || a->named_entries.size() != b->named_entries.size() ||
        a->unpacks.size() != b->unpacks.size())
        return false;
    for (size_t i = 0; i < a->entries.size(); i++)
        if (!SameTree(a->entries[i].first, b->entries[i].first) || !SameTree(a->entries[i].second, b->entries[i].second))
            return false;
    for (size_t i = 0; i < a->named_entries.size(); i++)
        if (a->named_entries[i].first != b->named_entries[i].first ||
            !SameTree(a->named_entries[i].second, b->named_entries[i].second))
            return false;
    for (auto ia = a->unpacks.begin(), ib = b->unpacks.begin(); ia != a->unpacks.end(); ++ia, ++ib)
        if (ia->first != ib->first || !SameTree(ia->second, ib->second)) return false;
    return true;
}

// The comments' text to compare: all of it without whitespace or `#`
// (the formatter respaces a comment, and may turn a `#` line into a blank
// one), except that what is between ``` fences -- code the formatter
// formats -- only counts as a fence.
std::string CommentText(const std::vector<std::string> &comments) {
    std::string out;
    bool in_fence = false;
    for (const auto& comment : comments) {
        crystal_format_proof_comment(comment.data(), comment.size(), &in_fence,
            [](void* context, const char* text, size_t size) {
                static_cast<std::string*>(context)->append(text, size);
            }, &out);
    }
    return out;
}

}  // namespace

Result Format(std::string_view src, const Options &opts) {
    struct Context {
        std::string output;
        std::string error;
        std::unique_ptr<Checked> before;
        std::unique_ptr<Checked> after;
    } context;
    static constexpr CrystalFormatOps ops{
        [](void* data, CrystalFormatView source, CrystalFormatStep* step) -> CrystalFormatStatus {
            auto& state = *static_cast<Context*>(data);
            try {
                state.output = Formatter::FormatSource({source.data, source.size});
            } catch (const SyntaxError& error) {
                state.error = error.what();
                step->error = state.error.c_str();
                step->error_line = error.line;
                return CRYSTAL_FORMAT_SOURCE_ERROR;
            } catch (const std::exception& error) {
                state.error = error.what();
                step->error = state.error.c_str();
                return CRYSTAL_FORMAT_LAYOUT_ERROR;
            }
            step->text = {state.output.data(), state.output.size()};
            return CRYSTAL_FORMAT_OK;
        },
        [](void* data, CrystalFormatView input, bool formatted, CrystalFormatStep* step) {
            auto& state = *static_cast<Context*>(data);
            auto& parsed = formatted ? state.after : state.before;
            parsed = ParseForCheck({input.data, input.size}, true);
            step->error = parsed->error.c_str();
            step->error_line = parsed->error_line;
            return parsed->root != nullptr;
        },
        [](void* data, CrystalFormatView source, CrystalFormatView formatted) {
            const auto& state = *static_cast<const Context*>(data);
            const CheckSources sources{{source.data, source.size}, {formatted.data, formatted.size}};
            g_sources = &sources;
            const bool same = SameTree(state.before->root, state.after->root);
            g_sources = nullptr;
            return same;
        },
        [](void* data) {
            const auto& state = *static_cast<const Context*>(data);
            return CommentText(state.before->comments) == CommentText(state.after->comments);
        },
    };
    const CrystalFormatView source{src.data(), src.size()};
    CrystalFormatStep step;
    const auto status = crystal_format_run(source, opts.verify, &ops, &context, &step);
    if (status == CRYSTAL_FORMAT_OK) return {true, std::move(context.output), {}, 0};

    Result result;
    result.text = std::string(src);
    switch (status) {
        case CRYSTAL_FORMAT_SOURCE_ERROR:
            result.error = std::string("syntax error: ") + step.error;
            result.error_line = step.error_line;
            break;
        case CRYSTAL_FORMAT_LAYOUT_ERROR:
            result.error = std::string("couldn't format: ") + step.error;
            break;
        case CRYSTAL_FORMAT_OUTPUT_ERROR:
            result.error = std::string("the formatted text does not parse (") + step.error + " at line " +
                           std::to_string(step.error_line) + ")";
            break;
        case CRYSTAL_FORMAT_TREE_CHANGED:
            result.error = "the formatted text does not parse to the same program";
            break;
        case CRYSTAL_FORMAT_COMMENTS_CHANGED:
            result.error = "the formatted text does not have the same comments";
            break;
        case CRYSTAL_FORMAT_OK:
            break;
    }
    return result;
}

}  // namespace crfmt

CrystalFormatResult crystal_format_source(StrView source, bool verify) {
    const auto result = crfmt::Format({source.ptr ? source.ptr : "", source.len}, {verify});
    return {result.ok, str_from({result.text.data(), result.text.size()}),
            str_from({result.error.data(), result.error.size()}), result.error_line};
}
