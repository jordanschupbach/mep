// Bash parser for mep's own Bash language server: see bash_parse.h.
//
// Recursive descent over the raw text, with no separate tokenizer: Bash's
// lexer depends on the parser's state at every turn (reserved words only
// in command position, `<` a redirection or a string comparison, `((` an
// arithmetic command or two subshells, here-document bodies starting at the
// next newline), so each parse function reads exactly the characters its
// construct allows. The grammar is parse.y's: lists of and-or lists of
// pipelines of commands, the compound commands, function definitions, and
// the word-level constructs (quoting, the expansions, extglob).
//
// A backslash-newline is a line continuation everywhere but inside single
// quotes, ANSI-C quotes, comments and here-document bodies; Norm() steps
// over it, so the rest of the parser never sees one.
#include "bash_parse.h"
#include "bash_parse_grammar.h"
#include "bash_parse_arith.h"
#include "bash_parse_lex.h"
#include "bash_parse_quote.h"
#include "bash_parse_recovery.h"
#include "base/cxx_shim.h"

#include <algorithm>
#include <cstring>
#include <unordered_map>
#include <utility>

namespace {

struct ParseFailure {
    size_t pos;
    size_t end;
    std::string code;
    std::string message;
};

class Parser {
public:
    explicit Parser(const std::vector<std::string> &lines) : source_(lines.size()) {
        for (size_t i = 0; i < lines.size(); i++) {
            bash_source_set_line(&source_.map, i, s_.size());
            s_ += lines[i];
            if (i + 1 < lines.size()) s_ += '\n';
        }
        n_ = s_.size();
        end_ = n_;
    }

    BashParseResult Run() {
        for (;;) {
            try {
                ParseTopLevel();
                break;
            } catch (const ParseFailure &f) {
                if (!res_.has_syntax_error) {
                    res_.has_syntax_error = true;
                    BashParseError e;
                    e.range = Range(f.pos, std::max(f.end, f.pos));
                    e.code = f.code;
                    e.message = f.message;
                    res_.errors.push_back(e);
                }
                end_ = n_;
                pending_.clear();
                const size_t next = bash_recovery_next_line(&recovery_.state, mepc::sv(s_), i_, f.pos);
                if (next == SV_NPOS) break;
                i_ = next;
            }
        }
        res_.program.range = Range(0, n_);
        FixHeredocs(res_.program);
        return std::move(res_);
    }

private:
    std::string s_;
    size_t n_ = 0;
    size_t end_ = 0;
    size_t i_ = 0;
    struct SourceMap {
        BashSourceMap map;
        explicit SourceMap(size_t line_count) { bash_source_map_init(&map, line_count); }
        ~SourceMap() { bash_source_map_free(&map); }
        SourceMap(const SourceMap &) = delete;
        SourceMap &operator=(const SourceMap &) = delete;
    } source_;
    BashParseResult res_;
    struct Recovery {
        BashRecovery state{};
        Recovery() = default;
        ~Recovery() { bash_recovery_free(&state); }
        Recovery(const Recovery &) = delete;
        Recovery &operator=(const Recovery &) = delete;
    } recovery_;

    struct PendingHeredoc {
        int id;
        std::string delimiter;
        bool quoted;
        bool strip_tabs;
        size_t op_pos;
    };
    std::vector<PendingHeredoc> pending_;
    struct OpenGuard {
        Parser *p;
        OpenGuard(Parser *parser, const char *keyword, size_t at) : p(parser) {
            int line = 0, col = 0;
            p->LineCol(at, &line, &col);
            bash_recovery_open(&p->recovery_.state, keyword, line + 1);
        }
        ~OpenGuard() { bash_recovery_close(&p->recovery_.state); }
    };
    struct HeredocResult {
        BashRange body;
        std::vector<BashWordPart> parts;
        bool unterminated = false;
    };
    std::unordered_map<int, HeredocResult> heredocs_;
    int next_heredoc_ = 0;

    struct DepthGuard {
        Parser *p;
        explicit DepthGuard(Parser *parser) : p(parser) {
            if (!bash_recovery_enter(&p->recovery_.state)) {
                throw ParseFailure{p->i_, p->i_ + 1, "syntax-error", "nesting too deep"};
            }
        }
        ~DepthGuard() { bash_recovery_leave(&p->recovery_.state); }
    };

    // --- Positions -----------------------------------------------------

    void LineCol(size_t pos, int *line, int *col) const {
        bash_source_line_col(&source_.map, pos, line, col);
    }

    BashRange Range(size_t a, size_t b) const {
        BashRange range;
        bash_source_range(&source_.map, a, b, &range);
        return range;
    }

    // --- Characters ----------------------------------------------------

    // Steps over line continuations at `p`.
    size_t Norm(size_t p) const {
        return bash_lex_normalize(s_.data(), end_, p);
    }
    char At(size_t p) const { return p < end_ ? s_[p] : '\0'; }
    char C() {
        i_ = Norm(i_);
        return At(i_);
    }
    char Ck(int k) {
        size_t p = Norm(i_);
        for (int j = 0; j < k; j++) {
            if (p >= end_) return '\0';
            p = Norm(p + 1);
        }
        return At(p);
    }
    char C1() { return Ck(1); }
    void Adv() {
        i_ = Norm(i_);
        if (i_ < end_) i_ = Norm(i_ + 1);
    }
    void AdvN(size_t k) {
        for (size_t j = 0; j < k; j++) Adv();
    }
    bool AtEnd() { return Norm(i_) >= end_; }
    size_t Here() { return Norm(i_); }

    void SkipBlanks() {
        while (bash_lex_is_blank(C())) Adv();
    }

    void SkipComment() {
        const size_t start = Here();
        size_t p = start;
        while (p < end_ && s_[p] != '\n') p++;
        BashComment c;
        c.range = Range(start, p);
        c.text = s_.substr(start, p - start);
        res_.comments.push_back(c);
        i_ = p;
    }

    void SkipBlanksAndComment() {
        SkipBlanks();
        if (C() == '#') SkipComment();
    }

    void ConsumeNewline() {
        i_ = Norm(i_);
        if (i_ < end_ && s_[i_] == '\n') i_++;
        if (!pending_.empty()) ReadHeredocs();
    }

    void SkipNewlines() {
        for (;;) {
            SkipBlanksAndComment();
            if (C() == '\n') {
                ConsumeNewline();
            } else {
                break;
            }
        }
    }

    // --- Errors --------------------------------------------------------

    [[noreturn]] void Fail(size_t pos, size_t end, const std::string &message,
                           const std::string &code = "syntax-error") {
        throw ParseFailure{pos, end, code, message};
    }

    std::string TokenTextAt(size_t pos) {
        return mepc::to_std(bash_lex_token_text(sv_make(s_.data(), end_), pos));
    }

    [[noreturn]] void Unexpected(bool word_wanted = false) {
        const size_t pos = Here();
        const StrView op = pos < end_ ? sv_from_cstr(PeekOp()) : SV_LIT("");
        mepc::OwnedStr message;
        const BashUnexpected error = bash_recovery_unexpected(&recovery_.state, sv_make(s_.data(), end_),
                                                               pos, word_wanted, op, message.get());
        Fail(pos, error.end, message.str(), error.code);
    }

    // --- Tokens --------------------------------------------------------

    const char *PeekOp() {
        const char first = C();
        return bash_lex_operator(first, C1(), Ck(2));
    }

    // The plain characters at the cursor, if they form a whole word (a
    // metacharacter or the end follows); "" otherwise.
    std::string PeekPlainWord(size_t *after = nullptr) {
        const size_t start = Here();
        const StrView text = sv_make(s_.data(), end_);
        size_t length;
        const size_t end = bash_lex_plain_word_end(text, start, &length);
        if (end == SV_NPOS) return "";
        if (after) *after = end;
        if (!length) return "";
        if (length == end - start) return s_.substr(start, length);

        std::string word(length, '\0');
        bash_lex_copy_plain_word(text, start, length, word.data());
        return word;
    }

    bool AtReserved(const char *kw) { return bash_grammar_word_is(sv_make(s_.data(), end_), Here(), kw); }

    BashRange ConsumeReserved(BashCommand *cmd) {
        size_t after = 0;
        const size_t start = Here();
        PeekPlainWord(&after);
        i_ = after;
        const BashRange r = Range(start, after);
        if (cmd) cmd->keywords.push_back(r);
        return r;
    }

    void ExpectReserved(const char *kw, BashCommand *cmd) {
        SkipNewlines();
        if (!AtReserved(kw)) Unexpected();
        ConsumeReserved(cmd);
    }

    // --- Here-documents --------------------------------------------------

    void ReadHeredocs() {
        std::vector<PendingHeredoc> pend;
        pend.swap(pending_);
        for (const PendingHeredoc &h : pend) {
            HeredocResult r;
            const size_t body_start = i_;
            const BashHeredocExtent extent = bash_heredoc_extent(
                sv_make(s_.data(), end_), body_start, mepc::sv(h.delimiter), h.strip_tabs);
            const size_t body_end = extent.body_end;
            const size_t after = extent.after;
            const bool found = extent.found;
            r.body = Range(body_start, body_end);
            res_.heredoc_bodies.push_back(Range(body_start, found ? (after > body_start ? after - 1 : after) : end_));
            if (!found) {
                r.unterminated = true;
                if (!res_.has_syntax_error) {
                    BashParseError e;
                    int line = 0, col = 0;
                    LineCol(h.op_pos, &line, &col);
                    e.range = Range(h.op_pos, h.op_pos + 2);
                    e.code = "unterminated-heredoc";
                    e.message = "here-document at line " + std::to_string(line + 1) +
                                " delimited by end-of-file (wanted `" + h.delimiter + "')";
                    e.warning = true;
                    res_.errors.push_back(e);
                }
            }
            if (!h.quoted && body_end > body_start) {
                const size_t save_i = i_, save_end = end_;
                i_ = body_start;
                end_ = body_end;
                try {
                    ReadParts(BASH_WORD_HEREDOC, &r.parts, false, 0);
                } catch (const ParseFailure &) {
                    // An unclosed expansion in a body: bash reports it when
                    // the here-document is expanded, not when it is read.
                }
                i_ = save_i;
                end_ = save_end;
            }
            heredocs_[h.id] = std::move(r);
            i_ = after;
        }
    }

    void FixHeredocs(BashList &list) {
        for (BashAndOr &ao : list.items) {
            for (BashPipeline &pl : ao.pipelines) {
                for (BashCommand &c : pl.commands) FixHeredocs(c);
            }
        }
    }
    void FixHeredocs(BashCommand &c) {
        for (BashRedirect &r : c.redirects) {
            if (r.heredoc_id >= 0) {
                auto it = heredocs_.find(r.heredoc_id);
                if (it != heredocs_.end()) {
                    r.body_range = it->second.body;
                    r.body_parts = std::move(it->second.parts);
                    r.unterminated = it->second.unterminated;
                } else {
                    r.unterminated = true;  // the line never ended
                }
                for (BashWordPart &p : r.body_parts) FixHeredocs(p);
            }
            FixHeredocs(r.target);
        }
        for (BashAssignment &a : c.assignments) {
            FixHeredocs(a.value);
            for (BashWord &w : a.elements) FixHeredocs(w);
        }
        for (BashWord &w : c.words) FixHeredocs(w);
        for (auto &b : c.bodies) {
            if (b) FixHeredocs(*b);
        }
        for (BashCommand &s : c.sub) FixHeredocs(s);
        for (BashCaseItem &ci : c.case_items) {
            for (BashWord &w : ci.patterns) FixHeredocs(w);
            if (ci.body) FixHeredocs(*ci.body);
        }
        FixHeredocs(c.subject);
        for (BashCondTerm &t : c.cond) FixHeredocs(t.word);
        for (BashWord &w : c.items) FixHeredocs(w);
    }
    void FixHeredocs(BashWord &w) {
        for (BashWordPart &p : w.parts) FixHeredocs(p);
    }
    void FixHeredocs(BashWordPart &p) {
        for (BashWordPart &q : p.parts) FixHeredocs(q);
        for (BashWord &w : p.args) FixHeredocs(w);
        if (p.body) FixHeredocs(*p.body);
    }

    // --- Lists ---------------------------------------------------------

    struct Stop {
        std::vector<const char *> words;
        bool paren = false;      // `)`
        bool case_term = false;  // `;;`, `;&`, `;;&`
        bool brace = false;      // `}`, even with text after it: ${ list; }
    };

    static BashGrammarStop GrammarStop(const Stop &stop) {
        return {stop.words.data(), stop.words.size(), stop.paren, stop.case_term, stop.brace};
    }

    bool AtStop(const Stop &stop) {
        const BashGrammarStop boundary = GrammarStop(stop);
        return bash_grammar_at_stop(sv_make(s_.data(), end_), Here(), &boundary);
    }

    void ParseTopLevel() {
        for (;;) {
            SkipNewlines();
            if (AtEnd()) return;
            if (recovery_.state.recovering && SkipStrayCloser()) continue;
            BashAndOr ao = ParseAndOr();
            ParseTerminator(&ao, Stop{});
            res_.program.items.push_back(std::move(ao));
        }
    }

    // After a syntax error, the closing half of whatever construct the error
    // was in is skipped rather than reported again.
    bool SkipStrayCloser() {
        const std::string w = PeekPlainWord();
        if (bash_lex_is_closer(sv_make(w.data(), w.size())) || w == "in") {
            ConsumeReserved(nullptr);
            return true;
        }
        const std::string op = PeekOp();
        if (op == ")" || op == ";;" || op == ";&" || op == ";;&" || op == ";" || op == "&" || op == "|" ||
            op == "||" || op == "&&" || op == "|&") {
            AdvN(op.size());
            return true;
        }
        return false;
    }

    void ParseTerminator(BashAndOr *ao, const Stop &stop) {
        SkipBlanksAndComment();
        const size_t at = Here();
        const BashGrammarStop boundary = GrammarStop(stop);
        char separator = 0;
        switch (bash_grammar_terminator(sv_make(s_.data(), end_), at, &boundary, &separator)) {
            case BASH_GRAMMAR_SEPARATOR:
                ao->terminator = separator;
                ao->terminator_range = Range(at, at + 1);
                Adv();
                break;
            case BASH_GRAMMAR_NEWLINE:
                ao->terminator = "\n";
                ao->terminator_range = Range(at, at + 1);
                ConsumeNewline();
                break;
            case BASH_GRAMMAR_END:
                break;
            case BASH_GRAMMAR_UNEXPECTED:
                Unexpected();
        }
    }

    std::shared_ptr<BashList> ParseList(const Stop &stop, bool allow_empty) {
        DepthGuard guard(this);
        auto list = std::make_shared<BashList>();
        SkipNewlines();
        const size_t start = Here();
        for (;;) {
            SkipNewlines();
            if (AtEnd() || AtStop(stop)) break;
            BashAndOr ao = ParseAndOr();
            ParseTerminator(&ao, stop);
            list->items.push_back(std::move(ao));
        }
        if (!allow_empty && list->items.empty()) Unexpected();
        list->range = Range(start, list->items.empty() ? start : RangeEndOf(list->items.back()));
        return list;
    }

    size_t RangeEndOf(const BashAndOr &ao) { return OffsetOf(ao.range.end_line, ao.range.end_col); }
    size_t OffsetOf(int line, int col) const { return bash_source_offset(&source_.map, line, col); }

    BashAndOr ParseAndOr() {
        BashAndOr ao;
        const size_t start = Here();
        ao.pipelines.push_back(ParsePipeline());
        for (;;) {
            SkipBlanks();
            const char *op = bash_grammar_chain_operator(sv_make(s_.data(), end_), Here(), false);
            if (!op) break;
            AdvN(2);
            ao.ops.push_back(op);
            SkipNewlines();
            ao.pipelines.push_back(ParsePipeline());
        }
        ao.range = Range(start, last_end_);
        return ao;
    }

    size_t last_end_ = 0;  // the end of the last command parsed

    BashPipeline ParsePipeline() {
        BashPipeline pl;
        const BashPipelinePrefix prefix = bash_grammar_pipeline_prefix(sv_make(s_.data(), end_), Here());
        i_ = prefix.after;
        pl.timed = prefix.timed;
        pl.negated = prefix.negated;
        if (prefix.present) last_end_ = prefix.after;
        if (prefix.empty) {
            pl.range = Range(prefix.start, last_end_);
            return pl;
        }
        pl.commands.push_back(ParseCommand());
        for (;;) {
            SkipBlanks();
            const char *op = bash_grammar_chain_operator(sv_make(s_.data(), end_), Here(), true);
            if (!op) break;
            AdvN(std::strlen(op));
            pl.ops.push_back(op);
            SkipNewlines();
            pl.commands.push_back(ParseCommand());
        }
        pl.range = Range(prefix.start, last_end_);
        return pl;
    }

    // --- Commands --------------------------------------------------------

    BashCommand ParseCommand() {
        DepthGuard guard(this);
        SkipBlanks();
        const size_t start = Here();
        BashCommand cmd;
        const auto kind = bash_grammar_command_start(mepc::sv(s_), end_, start);
        switch (kind) {
            case BASH_COMMAND_SIMPLE: ParseSimple(&cmd); break;
            case BASH_COMMAND_CLOSER: Unexpected();
            case BASH_COMMAND_SUBSHELL: ParseSubshell(&cmd); break;
            case BASH_COMMAND_ARITHMETIC: ParseArithCommand(&cmd); break;
            case BASH_COMMAND_GROUP: ParseGroup(&cmd); break;
            case BASH_COMMAND_IF: ParseIf(&cmd); break;
            case BASH_COMMAND_WHILE: ParseWhile(&cmd, true); break;
            case BASH_COMMAND_UNTIL: ParseWhile(&cmd, false); break;
            case BASH_COMMAND_FOR: ParseFor(&cmd, false); break;
            case BASH_COMMAND_SELECT: ParseFor(&cmd, true); break;
            case BASH_COMMAND_CASE: ParseCase(&cmd); break;
            case BASH_COMMAND_FUNCTION: ParseFunctionKeyword(&cmd); break;
            case BASH_COMMAND_CONDITIONAL: ParseCond(&cmd); break;
            case BASH_COMMAND_COPROC: ParseCoproc(&cmd); break;
        }
        if (kind != BASH_COMMAND_SIMPLE) ParseRedirects(&cmd);
        cmd.range = Range(start, last_end_);
        return cmd;
    }

    void ParseRedirects(BashCommand *cmd) {
        for (;;) {
            SkipBlanks();
            if (!AtRedirect()) break;
            cmd->redirects.push_back(ParseRedirect());
        }
        if (!cmd->redirects.empty()) last_end_ = OffsetOf(cmd->redirects.back().range.end_line,
                                                          cmd->redirects.back().range.end_col);
    }

    void ParseSubshell(BashCommand *cmd) {
        cmd->kind = BashCommandKind::Subshell;
        const size_t a = Here();
        OpenGuard open(this, "(", a);
        Adv();
        cmd->keywords.push_back(Range(a, a + 1));
        Stop stop;
        stop.paren = true;
        cmd->bodies.push_back(ParseList(stop, false));
        SkipNewlines();
        if (C() != ')') Unexpected();
        const size_t b = Here();
        Adv();
        cmd->keywords.push_back(Range(b, b + 1));
        last_end_ = b + 1;
    }

    void ParseGroup(BashCommand *cmd) {
        cmd->kind = BashCommandKind::Group;
        OpenGuard open(this, "{", Here());
        ConsumeReserved(cmd);
        Stop stop;
        stop.words = {"}"};
        cmd->bodies.push_back(ParseList(stop, false));
        ExpectReserved("}", cmd);
        last_end_ = Here();
    }

    void ParseIf(BashCommand *cmd) {
        cmd->kind = BashCommandKind::If;
        OpenGuard open(this, "if", Here());
        ConsumeReserved(cmd);
        Stop then_stop;
        then_stop.words = {"then"};
        Stop body_stop;
        body_stop.words = {"elif", "else", "fi"};
        cmd->bodies.push_back(ParseList(then_stop, false));
        ExpectReserved("then", cmd);
        cmd->bodies.push_back(ParseList(body_stop, false));
        for (;;) {
            SkipNewlines();
            if (AtReserved("elif")) {
                ConsumeReserved(cmd);
                cmd->bodies.push_back(ParseList(then_stop, false));
                ExpectReserved("then", cmd);
                cmd->bodies.push_back(ParseList(body_stop, false));
            } else if (AtReserved("else")) {
                ConsumeReserved(cmd);
                Stop fi_stop;
                fi_stop.words = {"fi"};
                cmd->bodies.push_back(ParseList(fi_stop, false));
                cmd->has_else = true;
                break;
            } else {
                break;
            }
        }
        ExpectReserved("fi", cmd);
        last_end_ = Here();
    }

    void ParseWhile(BashCommand *cmd, bool is_while) {
        cmd->kind = is_while ? BashCommandKind::While : BashCommandKind::Until;
        OpenGuard open(this, is_while ? "while" : "until", Here());
        ConsumeReserved(cmd);
        Stop do_stop;
        do_stop.words = {"do"};
        cmd->bodies.push_back(ParseList(do_stop, false));
        ParseDoGroup(cmd, false);
    }

    // `do list done`, or for a for/select loop also `{ list }`.
    void ParseDoGroup(BashCommand *cmd, bool brace_ok) {
        SkipNewlines();
        if (brace_ok && AtReserved("{")) {
            ConsumeReserved(cmd);
            Stop stop;
            stop.words = {"}"};
            cmd->bodies.push_back(ParseList(stop, false));
            ExpectReserved("}", cmd);
        } else {
            ExpectReserved("do", cmd);
            Stop stop;
            stop.words = {"done"};
            cmd->bodies.push_back(ParseList(stop, false));
            ExpectReserved("done", cmd);
        }
        last_end_ = Here();
    }

    void ParseFor(BashCommand *cmd, bool select) {
        cmd->kind = select ? BashCommandKind::Select : BashCommandKind::For;
        OpenGuard open(this, select ? "select" : "for", Here());
        ConsumeReserved(cmd);
        SkipBlanks();
        if (!select && C() == '(' && C1() == '(') {
            cmd->kind = BashCommandKind::ForArith;
            const size_t a = Here();
            AdvN(2);
            cmd->keywords.push_back(Range(a, a + 2));
            for (int k = 0; k < 3; k++) {
                const BashArithCloser close = k < 2 ? BASH_ARITH_SEMICOLON : BASH_ARITH_PARENS;
                cmd->ariths.push_back(ReadArith(close));
                if (k < 2) {
                    if (C() != ';') Unexpected();
                    Adv();
                }
            }
            AdvN(2);
            SkipBlanks();
            if (C() == ';') Adv();
            ParseDoGroup(cmd, true);
            return;
        }
        if (bash_lex_is_meta(C())) Unexpected(true);
        const BashWord name = ParseWord();
        cmd->var = name.text;
        cmd->var_range = name.range;
        // `for 1 in ...` is an error when it runs (not a valid identifier),
        // not when it is read: the linter reports it.
        SkipNewlines();
        if (AtReserved("in")) {
            ConsumeReserved(cmd);
            cmd->has_in = true;
            for (;;) {
                SkipBlanks();
                const char c = C();
                if (c == ';' || c == '\n' || c == 0) break;
                if (c == '#') {
                    SkipComment();
                    continue;
                }
                if (bash_lex_is_meta(c)) Unexpected();
                cmd->items.push_back(ParseWord());
            }
            if (C() == ';' && C1() != ';') {
                Adv();
            } else if (C() == '\n') {
                ConsumeNewline();
            } else {
                Unexpected();
            }
        } else if (C() == ';') {
            Adv();
        }
        ParseDoGroup(cmd, true);
    }

    void ParseCase(BashCommand *cmd) {
        cmd->kind = BashCommandKind::Case;
        OpenGuard open(this, "case", Here());
        ConsumeReserved(cmd);
        SkipBlanks();
        if (bash_lex_is_meta(C())) Unexpected(true);
        cmd->subject = ParseWord();
        SkipNewlines();
        if (!AtReserved("in")) Unexpected();
        ConsumeReserved(cmd);
        for (;;) {
            SkipNewlines();
            if (AtReserved("esac")) {
                ConsumeReserved(cmd);
                break;
            }
            BashCaseItem item;
            const size_t item_start = Here();
            if (C() == '(') {
                Adv();
                SkipBlanks();
            }
            for (;;) {
                SkipBlanks();
                if (bash_lex_is_meta(C())) Unexpected();
                item.patterns.push_back(ParseWord());
                SkipBlanks();
                if (C() == '|') {
                    Adv();
                    continue;
                }
                if (C() == ')') {
                    Adv();
                    break;
                }
                Unexpected();
            }
            Stop stop;
            stop.words = {"esac"};
            stop.case_term = true;
            item.body = ParseList(stop, true);
            SkipNewlines();
            const std::string op = PeekOp();
            size_t item_end = Here();
            if (op == ";;" || op == ";&" || op == ";;&") {
                item.terminator = op;
                AdvN(op.size());
                item_end = Here();
                item.range = Range(item_start, item_end);
                cmd->case_items.push_back(std::move(item));
                continue;
            }
            item.range = Range(item_start, item_end);
            cmd->case_items.push_back(std::move(item));
            if (!AtReserved("esac")) Unexpected();
            ConsumeReserved(cmd);
            break;
        }
        last_end_ = Here();
    }

    void ParseFunctionKeyword(BashCommand *cmd) {
        cmd->kind = BashCommandKind::Function;
        cmd->function_keyword = true;
        ConsumeReserved(cmd);
        SkipBlanks();
        if (bash_lex_is_meta(C())) Unexpected(true);
        const BashWord name = ParseWord();
        cmd->name = name.text;
        cmd->name_range = name.range;
        SkipBlanks();
        if (C() == '(') {
            Adv();
            SkipBlanks();
            if (C() != ')') Unexpected();
            Adv();
        }
        ParseFunctionBody(cmd);
    }

    void ParseFunctionBody(BashCommand *cmd) {
        SkipNewlines();
        if (!bash_grammar_function_body(sv_make(s_.data(), end_), Here())) Unexpected();
        cmd->sub.push_back(ParseCommand());
        last_end_ = OffsetOf(cmd->sub.back().range.end_line, cmd->sub.back().range.end_col);
    }

    void ParseCoproc(BashCommand *cmd) {
        cmd->kind = BashCommandKind::Coproc;
        ConsumeReserved(cmd);
        SkipBlanks();
        // coproc NAME compound-command: a name followed by a compound command.
        const size_t save = i_;
        size_t after = 0;
        const std::string w = PeekPlainWord(&after);
        if (!w.empty() && !BashIsReservedWord(w)) {
            i_ = after;
            SkipBlanks();
            if (bash_grammar_function_body(sv_make(s_.data(), end_), Here())) {
                cmd->name = w;
                cmd->name_range = Range(Norm(save), after);
            } else {
                i_ = save;
            }
        }
        cmd->sub.push_back(ParseCommand());
        last_end_ = OffsetOf(cmd->sub.back().range.end_line, cmd->sub.back().range.end_col);
    }

    void ParseArithCommand(BashCommand *cmd) {
        cmd->kind = BashCommandKind::Arith;
        const size_t a = Here();
        AdvN(2);
        cmd->keywords.push_back(Range(a, a + 2));
        cmd->ariths.push_back(ReadArith(BASH_ARITH_PARENS));
        const size_t b = Here();
        AdvN(2);
        cmd->keywords.push_back(Range(b, b + 2));
        last_end_ = Here();
    }

    // --- [[ ]] -------------------------------------------------------------

    // Inside [[ ]] newlines are skipped between terms, except right after
    // a lone word: there bash wants a binary operator, and a newline is an
    // error (`[[ a` newline `]]`), while `[[ -n a` newline `&& b ]]` is fine.
    void SkipCondBlanks() {
        for (;;) {
            SkipBlanks();
            if (C() == '\n') {
                ConsumeNewline();
            } else {
                break;
            }
        }
    }

    BashConditionalToken CondToken() const {
        return bash_grammar_conditional_token(sv_make(s_.data(), end_), i_);
    }

    bool AtCondEnd() {
        SkipBlanks();
        return CondToken() == BASH_COND_CLOSE_TEST;
    }

    bool AtCondNewline() {
        SkipBlanks();
        const auto token = CondToken();
        return token == BASH_COND_NEWLINE || token == BASH_COND_EOF;
    }

    void ParseCond(BashCommand *cmd) {
        cmd->kind = BashCommandKind::Cond;
        ConsumeReserved(cmd);
        SkipCondBlanks();
        if (AtCondEnd()) Fail(Here(), Here() + 2, "syntax error near `]]'");
        ParseCondOr(cmd);
        SkipCondBlanks();
        if (!AtCondEnd()) {
            const size_t p = Here();
            Fail(p, p + std::max<size_t>(1, TokenTextAt(p).size()),
                 "syntax error in conditional expression: unexpected token `" + CondTokenText() + "'");
        }
        const size_t b = Here();
        AdvN(2);
        cmd->keywords.push_back(Range(b, b + 2));
        last_end_ = Here();
    }

    std::string CondTokenText() {
        if (AtEnd()) return "newline";
        const std::string op = PeekOp();
        if (!op.empty()) return op == "\n" ? "newline" : op;
        return TokenTextAt(Here());
    }

    void PushCondOp(BashCommand *cmd, BashCondTerm::Kind kind, size_t len) {
        BashCondTerm t;
        t.kind = kind;
        const size_t a = Here();
        AdvN(len);
        t.word.range = Range(a, Here());
        t.word.text = s_.substr(a, Here() - a);
        cmd->cond.push_back(std::move(t));
    }

    void ParseCondOr(BashCommand *cmd) {
        DepthGuard guard(this);
        ParseCondAnd(cmd);
        for (;;) {
            SkipCondBlanks();
            if (CondToken() == BASH_COND_OR) {
                PushCondOp(cmd, BashCondTerm::Or, 2);
                ParseCondAnd(cmd);
            } else {
                break;
            }
        }
    }

    void ParseCondAnd(BashCommand *cmd) {
        ParseCondTerm(cmd);
        for (;;) {
            SkipCondBlanks();
            if (CondToken() == BASH_COND_AND) {
                PushCondOp(cmd, BashCondTerm::And, 2);
                ParseCondTerm(cmd);
            } else {
                break;
            }
        }
    }

    [[noreturn]] void CondFail(const std::string &message) {
        const size_t p = Here();
        Fail(p, p + (AtEnd() ? 0 : std::max<size_t>(1, TokenTextAt(p).size())), message);
    }

    void ParseCondTerm(BashCommand *cmd) {
        DepthGuard guard(this);
        SkipCondBlanks();
        if (AtEnd()) Fail(Here(), Here(), "unexpected EOF while looking for `]]'", "unexpected-eof");
        if (AtCondEnd()) CondFail("syntax error in conditional expression");
        if (CondToken() == BASH_COND_NOT) {
            PushCondOp(cmd, BashCondTerm::Not, 1);
            ParseCondTerm(cmd);
            return;
        }
        if (CondToken() == BASH_COND_OPEN_GROUP) {
            PushCondOp(cmd, BashCondTerm::Open, 1);
            ParseCondOr(cmd);
            SkipCondBlanks();
            if (CondToken() != BASH_COND_CLOSE_GROUP) CondFail("syntax error in conditional expression: expected `)'");
            PushCondOp(cmd, BashCondTerm::Close, 1);
            return;
        }
        BashCondTerm first;
        first.word = ParseCondWord();
        const std::string w1 = first.word.text;
        if (bash_lex_is_unary_test(sv_make(w1.data(), w1.size())) && !AtCondEnd()) {
            if (AtCondNewline()) CondFail("unexpected argument `newline' to conditional unary operator");
            const auto token = CondToken();
            if (token != BASH_COND_AND && token != BASH_COND_OR && token != BASH_COND_CLOSE_GROUP) {
                const size_t save = i_;
                BashWord operand = ParseCondWord();
                SkipBlanks();
                // `-a` and friends can also be a plain string compared by a
                // binary operator: [[ -n == x ]].
                const std::string next = PeekCondWordText();
                if (!bash_lex_is_binary_test(sv_make(next.data(), next.size()))) {
                    first.kind = BashCondTerm::UnaryOp;
                    cmd->cond.push_back(std::move(first));
                    BashCondTerm t;
                    t.word = std::move(operand);
                    cmd->cond.push_back(std::move(t));
                    return;
                }
                i_ = save;
            }
        }
        cmd->cond.push_back(first);
        if (AtCondEnd()) return;
        SkipBlanks();
        const auto token = CondToken();
        if (token == BASH_COND_AND || token == BASH_COND_OR || token == BASH_COND_CLOSE_GROUP) return;
        const std::string op = AtCondNewline() ? "newline" : PeekCondWordText();
        if (!bash_lex_is_binary_test(sv_make(op.data(), op.size()))) {
            CondFail("unexpected token `" + (op.empty() ? CondTokenText() : op) +
                     "', conditional binary operator expected");
        }
        BashCondTerm bop;
        bop.kind = BashCondTerm::BinaryOp;
        bop.word = ParseCondWord();
        cmd->cond.push_back(bop);
        SkipBlanks();
        if (AtCondNewline()) CondFail("unexpected argument `newline' to conditional binary operator");
        if (AtCondEnd()) CondFail("unexpected argument `]]' to conditional binary operator");
        BashCondTerm rhs;
        const auto rhs_kind = bash_grammar_conditional_rhs(mepc::sv(op));
        rhs.word = rhs_kind == BASH_COND_REGEX_RHS ? ParseRegexWord() : ParseCondWord();
        rhs.pattern = rhs_kind != BASH_COND_LITERAL_RHS;
        cmd->cond.push_back(std::move(rhs));
    }

    std::string PeekCondWordText() {
        const char c = C();
        if (c == '<' || c == '>') return std::string(1, c);
        return TokenTextAt(Here());
    }

    // A word inside [[ ]]: `<` and `>` are words (string comparisons), and
    // `&&`, `||`, `(`, `)` end it.
    BashWord ParseCondWord() {
        const size_t start = Here();
        BashWord w;
        const char c = C();
        if (c == '<' || c == '>') {
            Adv();
        } else {
            if (bash_lex_is_meta(c)) {
                if (AtEnd()) Fail(Here(), Here(), "unexpected EOF while looking for `]]'", "unexpected-eof");
                Fail(Here(), Here() + 1, "syntax error in conditional expression: unexpected token `" +
                                             CondTokenText() + "'");
            }
            ReadParts(BASH_WORD_NORMAL, &w.parts, false, 0);
        }
        w.range = Range(start, Here());
        w.text = s_.substr(start, Here() - start);
        last_end_ = Here();
        return w;
    }

    // The right side of =~: a regex, which may hold parentheses and `|` and
    // ends at a blank outside them.
    BashWord ParseRegexWord() {
        const size_t start = Here();
        BashWord w;
        ReadParts(BASH_WORD_REGEX, &w.parts, false, 0);
        w.range = Range(start, Here());
        w.text = s_.substr(start, Here() - start);
        if (w.text.empty()) Unexpected();
        return w;
    }

    // --- Simple commands ---------------------------------------------------

    bool AtRedirect() {
        C();  // Preserve normalization of the current cursor.
        return bash_lex_redirect_ahead(sv_make(s_.data(), end_), i_);
    }

    BashRedirect ParseRedirect() {
        BashRedirect r;
        const size_t start = Here();
        mepc::OwnedStr fd;
        const BashRedirectPrefix prefix = bash_lex_redirect_prefix(sv_make(s_.data(), end_), start, fd.get());
        if (prefix.fd_end != start) {
            r.fd = fd.str();
            r.fd_range = Range(start, prefix.fd_end);
        }
        r.op = prefix.op;
        i_ = prefix.target_start;
        if (bash_lex_is_meta(C()) && !((C() == '<' || C() == '>') && C1() == '(')) Unexpected(true);
        r.target = ParseWord();
        if (r.op == "<<" || r.op == "<<-") {
            r.heredoc = true;
            mepc::OwnedStr delimiter;
            r.heredoc_quoted = bash_heredoc_delimiter(mepc::sv(r.target.text), delimiter.get());
            r.delimiter = delimiter.str();
            r.heredoc_id = next_heredoc_++;
            pending_.push_back(PendingHeredoc{r.heredoc_id, r.delimiter, r.heredoc_quoted, r.op == "<<-", start});
        }
        r.range = Range(start, Here());
        last_end_ = Here();
        return r;
    }

    // name=, name+=, name[...]= at the cursor?
    bool LooksLikeAssignment() {
        return bash_lex_assignment_ahead(sv_make(s_.data(), end_), Here());
    }

    // At an assignment (LooksLikeAssignment), is its value an array: `=(`?
    bool ArrayAssignmentAhead() {
        return bash_lex_array_assignment_ahead(sv_make(s_.data(), s_.size()), end_, Here());
    }

    BashAssignment ParseAssignment() {
        BashAssignment a;
        const size_t start = Here();
        while (bash_lex_is_name_char(C())) {
            a.name += C();
            Adv();
        }
        a.name_range = Range(start, Here());
        if (C() == '[') {
            Adv();
            a.has_subscript = true;
            const size_t sa = Here();
            a.subscript_arith = ReadArith(BASH_ARITH_BRACKET);
            a.subscript = s_.substr(sa, Here() - sa);
            Adv();  // ]
        }
        if (C() == '+') {
            a.append = true;
            Adv();
        }
        Adv();  // =
        const size_t value_start = Here();
        if (C() == '(') {
            a.is_array = true;
            Adv();
            for (;;) {
                SkipNewlines();
                if (C() == ')') {
                    Adv();
                    break;
                }
                if (AtEnd()) Fail(Here(), Here(), "unexpected EOF while looking for matching `)'", "unexpected-eof");
                if (bash_lex_is_meta(C())) Unexpected();
                a.elements.push_back(ParseWord());
            }
            a.value.range = Range(value_start, Here());
            a.value.text = s_.substr(value_start, Here() - value_start);
        } else if (!bash_lex_is_meta(C())) {
            a.value = ParseWord();
        } else {
            a.value.range = Range(value_start, value_start);
        }
        a.range = Range(start, Here());
        last_end_ = Here();
        return a;
    }

    void ParseSimple(BashCommand *cmd) {
        cmd->kind = BashCommandKind::Simple;
        bool declaration = false;
        bool takes_assignments = false;
        for (;;) {
            SkipBlanks();
            const char c = C();
            if (c == '#') {
                // A `#` starting a word starts a comment, which ends the
                // command; the newline after it is the terminator.
                SkipComment();
                break;
            }
            if (AtRedirect()) {
                cmd->redirects.push_back(ParseRedirect());
                continue;
            }
            const bool procsub = (c == '<' || c == '>') && C1() == '(';
            if (bash_lex_is_meta(c) && !procsub) break;
            // name=(...) is an assignment before the command name and an
            // argument of declare & co.; bash also reads it, as one word, after
            // alias, eval and let (`eval a=( $x )`), and nowhere else.
            if (!cmd->words.empty() && !declaration && takes_assignments && LooksLikeAssignment() &&
                ArrayAssignmentAhead()) {
                BashAssignment a = ParseAssignment();
                BashWord w;
                w.range = a.range;
                const size_t s0 = OffsetOf(a.range.line, a.range.col);
                w.text = s_.substr(s0, OffsetOf(a.range.end_line, a.range.end_col) - s0);
                for (BashWord &e : a.elements) {
                    for (BashWordPart &part : e.parts) w.parts.push_back(std::move(part));
                }
                cmd->words.push_back(std::move(w));
                continue;
            }
            if ((cmd->words.empty() || declaration) && LooksLikeAssignment()) {
                BashAssignment a = ParseAssignment();
                if (declaration) {
                    a.declaration = true;
                    BashWord w;
                    w.range = a.range;
                    const size_t s0 = OffsetOf(a.range.line, a.range.col);
                    w.text = s_.substr(s0, OffsetOf(a.range.end_line, a.range.end_col) - s0);
                    w.parts = a.value.parts;
                    cmd->words.push_back(std::move(w));
                }
                cmd->assignments.push_back(std::move(a));
                continue;
            }
            BashWord w = ParseWord();
            if (cmd->words.empty()) {
                // name () compound-command: a function definition.
                const size_t save = i_;
                SkipBlanks();
                if (C() == '(' && cmd->assignments.empty() && cmd->redirects.empty()) {
                    Adv();
                    SkipBlanks();
                    if (C() != ')') Unexpected();
                    Adv();
                    cmd->kind = BashCommandKind::Function;
                    cmd->name = w.text;
                    cmd->name_range = w.range;
                    ParseFunctionBody(cmd);
                    return;
                }
                i_ = save;
                std::string lit;
                if (BashWordLiteral(w, &lit)) {
                    declaration = bash_lex_is_declaration(sv_make(lit.data(), lit.size()));
                    takes_assignments = lit == "alias" || lit == "eval" || lit == "let";
                }
            }
            cmd->words.push_back(std::move(w));
        }
        if (cmd->words.empty() && cmd->assignments.empty() && cmd->redirects.empty()) Unexpected();
    }

    // --- Words ---------------------------------------------------------------

    BashWord ParseWord() {
        const size_t start = Here();
        BashWord w;
        ReadParts(BASH_WORD_NORMAL, &w.parts, false, 0);
        w.range = Range(start, Here());
        w.text = s_.substr(start, Here() - start);
        last_end_ = Here();
        return w;
    }

    void FlushLiteral(std::vector<BashWordPart> *parts, size_t *lit_start, size_t now, bool in_dq) {
        if (*lit_start == std::string::npos) return;
        if (now > *lit_start) {
            BashWordPart p;
            p.kind = BashPartKind::Literal;
            p.range = Range(*lit_start, now);
            p.text = s_.substr(*lit_start, now - *lit_start);
            p.quoted = in_dq;
            parts->push_back(std::move(p));
        }
        *lit_start = std::string::npos;
    }

    // Reads word parts until the mode's end. `extra_stop` is a further
    // character that ends a ParamArg word (`/` or `:`), 0 for none.
    void ReadParts(BashWordMode mode, std::vector<BashWordPart> *parts, bool in_dq, char extra_stop) {
        DepthGuard guard(this);
        size_t lit = std::string::npos;
        BashWordScan scan{mode, 0, in_dq, extra_stop};
        const bool quoted_expansion = in_dq || mode == BASH_WORD_DOUBLE_QUOTED || mode == BASH_WORD_HEREDOC;
        for (;;) {
            const size_t p = Here();
            size_t next = p;
            const BashWordAction action = bash_lex_word_action(sv_make(s_.data(), end_), &next, &scan,
                                                             parts->empty() && lit == std::string::npos);
            if (action == BASH_WORD_STOP) break;
            if (action == BASH_WORD_LITERAL) {
                if (lit == std::string::npos) lit = p;
                i_ = next;
                continue;
            }

            FlushLiteral(parts, &lit, p, in_dq);
            switch (action) {
                case BASH_WORD_SINGLE_QUOTE: parts->push_back(ReadSingleQuoted()); break;
                case BASH_WORD_DOUBLE_QUOTE: parts->push_back(ReadDoubleQuoted(BashPartKind::DoubleQuoted, 1)); break;
                case BASH_WORD_DOLLAR: parts->push_back(ReadDollar(quoted_expansion)); break;
                case BASH_WORD_BACKQUOTE: parts->push_back(ReadBackquote(quoted_expansion)); break;
                case BASH_WORD_PROCESS: parts->push_back(ReadProcessSub()); break;
                case BASH_WORD_GLOB: parts->push_back(ReadExtGlob()); break;
                case BASH_WORD_LITERAL:
                case BASH_WORD_STOP: break;
            }
        }
        FlushLiteral(parts, &lit, Here(), in_dq);
    }

    BashWordPart ReadSingleQuoted() {
        BashWordPart part;
        part.kind = BashPartKind::SingleQuoted;
        const size_t a = Here();
        const size_t q = sv_find_char(sv_make(s_.data(), end_), '\'', a + 1);
        if (q == SV_NPOS) {
            Fail(a, a + 1, "unexpected EOF while looking for matching `''", "unexpected-eof");
        }
        i_ = Norm(q + 1);
        part.range = Range(a, q + 1);
        part.text = s_.substr(a, q + 1 - a);
        return part;
    }

    BashWordPart ReadDoubleQuoted(BashPartKind kind, size_t open_len) {
        BashWordPart part;
        part.kind = kind;
        const size_t a = Here();
        AdvN(open_len);
        ReadParts(BASH_WORD_DOUBLE_QUOTED, &part.parts, true, 0);
        if (C() != '"') Fail(a, a + open_len, "unexpected EOF while looking for matching `\"'", "unexpected-eof");
        Adv();
        part.range = Range(a, Here());
        part.text = s_.substr(a, Here() - a);
        for (BashWordPart &p : part.parts) p.quoted = true;
        return part;
    }

    BashWordPart ReadDollar(bool in_dq) {
        const size_t a = Here();
        const char n1 = C1();
        if (n1 == '\'') {
            // $'...': a backslash escapes the next character, the quote included.
            BashWordPart part;
            part.kind = BashPartKind::AnsiC;
            size_t p = Norm(a + 1) + 1;
            while (p < end_ && s_[p] != '\'') {
                if (s_[p] == '\\') p++;
                p++;
            }
            if (p >= end_) Fail(a, a + 2, "unexpected EOF while looking for matching `''", "unexpected-eof");
            i_ = Norm(p + 1);
            part.range = Range(a, p + 1);
            part.text = s_.substr(a, p + 1 - a);
            part.quoted = in_dq;
            return part;
        }
        if (n1 == '"') {
            BashWordPart part = ReadDoubleQuoted(BashPartKind::Locale, 2);
            return part;
        }
        if (n1 == '(') {
            if (Ck(2) == '(' && bash_lex_looks_like_arith(sv_make(s_.data(), s_.size()), end_, a, 3)) {
                BashWordPart part;
                part.kind = BashPartKind::ArithSub;
                AdvN(3);
                part.arith = ReadArith(BASH_ARITH_PARENS);
                AdvN(2);
                part.range = Range(a, Here());
                part.text = s_.substr(a, Here() - a);
                part.quoted = in_dq;
                return part;
            }
            BashWordPart part;
            part.kind = BashPartKind::CommandSub;
            AdvN(2);
            Stop stop;
            stop.paren = true;
            part.body = ParseList(stop, true);
            SkipNewlines();
            if (C() != ')') {
                if (AtEnd()) Fail(a, a + 2, "unexpected EOF while looking for matching `)'", "unexpected-eof");
                Unexpected();
            }
            Adv();
            part.range = Range(a, Here());
            part.text = s_.substr(a, Here() - a);
            part.quoted = in_dq;
            return part;
        }
        if (n1 == '[') {
            BashWordPart part;
            part.kind = BashPartKind::ArithSub;
            AdvN(2);
            part.arith = ReadArith(BASH_ARITH_BRACKET);
            Adv();
            part.range = Range(a, Here());
            part.text = s_.substr(a, Here() - a);
            part.quoted = in_dq;
            return part;
        }
        if (n1 == '{') {
            const char n2 = Ck(2);
            if (bash_lex_is_blank(n2) || n2 == '\n' || n2 == '|') {
                // ${ list; } and ${| list; }: bash 5.3's command substitution
                // in the current shell.
                BashWordPart part;
                part.kind = BashPartKind::CommandSub;
                AdvN(n2 == '|' ? 3 : 2);
                Stop stop;
                stop.brace = true;
                part.body = ParseList(stop, true);
                SkipNewlines();
                if (C() != '}') Fail(a, a + 2, "unexpected EOF while looking for matching `}'", "unexpected-eof");
                Adv();
                part.range = Range(a, Here());
                part.text = s_.substr(a, Here() - a);
                part.quoted = in_dq;
                return part;
            }
            return ReadParamExpansion(in_dq);
        }
        // $name, $1, $@ ...
        BashWordPart part;
        part.kind = BashPartKind::Param;
        part.quoted = in_dq;
        Adv();
        ReadParameterName(&part, false);
        part.range = Range(a, Here());
        part.text = s_.substr(a, Here() - a);
        return part;
    }

    void ReadParameterName(BashWordPart *part, bool braced) {
        const StrView text = sv_make(s_.data(), end_);
        const BashParameterName name = bash_lex_parameter_name(text, Here(), braced);
        part->indirect = name.indirect;
        part->length = name.length_prefix;
        if (!braced && name.start >= end_) {
            part->name.assign(1, '\0');
        } else {
            part->name.resize(name.length);
            bash_lex_copy_plain_word(text, name.start, name.length, part->name.data());
        }
        i_ = name.end;
        part->name_range = Range(name.start, name.end);
    }

    BashWordPart ReadParamExpansion(bool in_dq) {
        BashWordPart part;
        part.kind = BashPartKind::Param;
        part.braced = true;
        part.quoted = in_dq;
        const size_t a = Here();
        AdvN(2);
        ReadParameterName(&part, true);
        if (!part.name.empty() && C() == '[') {
            Adv();
            part.has_subscript = true;
            const size_t sa = Here();
            part.subscript_arith = ReadArith(BASH_ARITH_BRACKET);
            part.subscript = s_.substr(sa, Here() - sa);
            Adv();
        }
        if (part.indirect && (C() == '*' || C() == '@') && C1() == '}') {
            part.op = std::string("!") + C();
            Adv();
        }
        if (C() != '}') {
            const char *op = bash_lex_parameter_operator(sv_make(s_.data(), end_), Here());
            if (*op) {
                part.op = op;
                AdvN(part.op.size());
            }
            if (part.op.empty() || part.name.empty()) {
                // Not a form bash knows (`${$x}`, `${a b}`): bash reports a bad
                // substitution when it runs, not when it reads. Read to the brace.
                part.op = part.op.empty() ? "?bad" : part.op;
                part.args.push_back(ReadParamWord(in_dq, 0));
            } else if (part.op[0] == '/') {
                part.args.push_back(ReadParamWord(in_dq, '/'));
                if (C() == '/') {
                    Adv();
                    part.args.push_back(ReadParamWord(in_dq, 0));
                }
            } else if (part.op == ":") {
                part.args.push_back(ReadParamWord(in_dq, ':'));
                if (C() == ':') {
                    Adv();
                    part.args.push_back(ReadParamWord(in_dq, 0));
                }
            } else {
                part.args.push_back(ReadParamWord(in_dq, 0));
            }
        }
        if (C() != '}') Fail(a, a + 2, "unexpected EOF while looking for matching `}'", "unexpected-eof");
        Adv();
        part.range = Range(a, Here());
        part.text = s_.substr(a, Here() - a);
        return part;
    }

    BashWord ReadParamWord(bool in_dq, char extra_stop) {
        BashWord w;
        const size_t a = Here();
        ReadParts(BASH_WORD_PARAMETER, &w.parts, in_dq, extra_stop);
        w.range = Range(a, Here());
        w.text = s_.substr(a, Here() - a);
        return w;
    }

    BashWordPart ReadBackquote(bool in_dq) {
        BashWordPart part;
        part.kind = BashPartKind::CommandSub;
        part.backquoted = true;
        part.quoted = in_dq;
        const size_t a = Here();
        const size_t p = bash_lex_backquote_end(sv_make(s_.data(), end_), a + 1);
        if (p == SV_NPOS) Fail(a, a + 1, "unexpected EOF while looking for matching ``'", "unexpected-eof");
        // Bash reads what is between backquotes when it runs it, so an error
        // in there is not a syntax error of the script; still, parse it for
        // the names it uses.
        const size_t save_end = end_;
        auto save_pending = pending_;
        pending_.clear();
        const int save_depth = recovery_.state.depth;
        end_ = p;
        i_ = a + 1;
        try {
            part.body = ParseList(Stop{}, true);
        } catch (const ParseFailure &) {
            part.body.reset();
        }
        end_ = save_end;
        pending_ = std::move(save_pending);
        recovery_.state.depth = save_depth;
        i_ = Norm(p + 1);
        part.range = Range(a, p + 1);
        part.text = s_.substr(a, p + 1 - a);
        return part;
    }

    BashWordPart ReadProcessSub() {
        BashWordPart part;
        part.kind = BashPartKind::ProcessSub;
        const size_t a = Here();
        AdvN(2);
        Stop stop;
        stop.paren = true;
        part.body = ParseList(stop, true);
        SkipNewlines();
        if (C() != ')') {
            if (AtEnd()) Fail(a, a + 2, "unexpected EOF while looking for matching `)'", "unexpected-eof");
            Unexpected();
        }
        Adv();
        part.range = Range(a, Here());
        part.text = s_.substr(a, Here() - a);
        return part;
    }

    BashWordPart ReadExtGlob() {
        BashWordPart part;
        part.kind = BashPartKind::ExtGlob;
        const size_t a = Here();
        AdvN(2);
        ReadParts(BASH_WORD_EXTGLOB, &part.parts, false, 0);
        if (C() != ')') Fail(a, a + 2, "unexpected EOF while looking for matching `)'", "unexpected-eof");
        Adv();
        part.range = Range(a, Here());
        part.text = s_.substr(a, Here() - a);
        return part;
    }

    // --- Arithmetic --------------------------------------------------------

    // Reads the expression and leaves the cursor on its closer.
    BashArith ReadArith(BashArithCloser closer) {
        DepthGuard guard(this);
        BashArith ar;
        std::vector<BashArithSpan> skip;
        const size_t a = Here();
        int depth = 0;
        for (;;) {
            i_ = Here();
            const BashArithAction action = bash_arith_scan_next(sv_make(s_.data(), end_), closer, &i_, &depth);
            if (action == BASH_ARITH_STOP) break;
            switch (action) {
                case BASH_ARITH_EOF:
                    Fail(a, a, closer == BASH_ARITH_BRACKET ? "unexpected EOF while looking for matching `]'"
                                                           : "unexpected EOF while looking for matching `)'",
                         "unexpected-eof");
                case BASH_ARITH_MISSING_EXPRESSION:
                    Fail(i_, i_ + 2, "syntax error: arithmetic expression required");
                case BASH_ARITH_UNEXPECTED_PAREN:
                    Fail(i_, i_ + 1, "syntax error near unexpected token `)'");
                case BASH_ARITH_DOLLAR:
                    ar.parts.push_back(ReadDollar(false));
                    break;
                case BASH_ARITH_BACKQUOTE:
                    ar.parts.push_back(ReadBackquote(false));
                    break;
                case BASH_ARITH_DOUBLE_QUOTE: {
                    // The expansions count, the surrounding quoted text does not.
                    const size_t from = i_;
                    BashWordPart quoted = ReadDoubleQuoted(BashPartKind::DoubleQuoted, 1);
                    for (BashWordPart &part : quoted.parts) {
                        if (part.kind != BashPartKind::Literal) ar.parts.push_back(std::move(part));
                    }
                    skip.push_back({from, Here()});
                    break;
                }
                case BASH_ARITH_SINGLE_QUOTE:
                    ReadSingleQuoted();
                    break;
                case BASH_ARITH_STOP:
                    break;
            }
        }
        const size_t b = Here();
        ar.range = Range(a, b);
        ar.text = s_.substr(a, b - a);
        ExtractArithRefs(a, b, &ar, skip);
        return ar;
    }

    void ExtractArithRefs(size_t a, size_t b, BashArith *ar, std::vector<BashArithSpan> &skip) {
        // Ranges taken by expansions and quoted strings, which are not names.
        skip.reserve(skip.size() + ar->parts.size());
        for (const BashWordPart &part : ar->parts) {
            skip.push_back({OffsetOf(part.range.line, part.range.col),
                            OffsetOf(part.range.end_line, part.range.end_col)});
        }

        struct Output {
            const Parser *parser;
            BashArith *arith;
        } output{this, ar};
        bash_arith_scan_refs(sv_make(s_.data(), s_.size()), {a, b}, skip.data(), skip.size(),
            [](void *context, BashArithSpan name, bool assigned) {
                auto &out = *static_cast<Output *>(context);
                out.arith->refs.push_back({out.parser->s_.substr(name.start, name.end - name.start),
                                           out.parser->Range(name.start, name.end), assigned});
            }, &output);
    }
};

void WalkPart(const BashWordPart &part, BashVisitor &v, const BashCommand *fn);
void WalkCommand(const BashCommand &cmd, BashVisitor &v, const BashCommand *fn);

void WalkArith(const BashArith &ar, BashVisitor &v, const BashCommand *fn) {
    for (const BashArithRef &r : ar.refs) v.ArithRef(r, fn);
    for (const BashWordPart &p : ar.parts) WalkPart(p, v, fn);
}

void WalkWord(const BashWord &w, BashVisitor &v, const BashCommand *fn) {
    for (const BashWordPart &p : w.parts) WalkPart(p, v, fn);
}

void WalkList(const BashList &list, BashVisitor &v, const BashCommand *fn) {
    for (const BashAndOr &ao : list.items) {
        for (const BashPipeline &pl : ao.pipelines) {
            for (const BashCommand &c : pl.commands) WalkCommand(c, v, fn);
        }
    }
}

void WalkPart(const BashWordPart &part, BashVisitor &v, const BashCommand *fn) {
    v.Part(part, fn);
    for (const BashWordPart &p : part.parts) WalkPart(p, v, fn);
    for (const BashWord &w : part.args) WalkWord(w, v, fn);
    if (part.body) WalkList(*part.body, v, fn);
    if (part.kind == BashPartKind::ArithSub) WalkArith(part.arith, v, fn);
    if (part.has_subscript) WalkArith(part.subscript_arith, v, fn);
}

void WalkCommand(const BashCommand &cmd, BashVisitor &v, const BashCommand *fn) {
    if (!v.Command(cmd, fn)) return;
    const BashCommand *inner = cmd.kind == BashCommandKind::Function ? &cmd : fn;
    for (const BashAssignment &a : cmd.assignments) {
        if (a.declaration) continue;  // also in `words`
        WalkWord(a.value, v, fn);
        for (const BashWord &w : a.elements) WalkWord(w, v, fn);
        if (a.has_subscript) WalkArith(a.subscript_arith, v, fn);
    }
    for (const BashAssignment &a : cmd.assignments) {
        if (!a.declaration) continue;
        for (const BashWord &w : a.elements) WalkWord(w, v, fn);
        if (a.has_subscript) WalkArith(a.subscript_arith, v, fn);
    }
    for (const BashWord &w : cmd.words) WalkWord(w, v, fn);
    for (const BashRedirect &r : cmd.redirects) {
        if (!r.heredoc) WalkWord(r.target, v, fn);
        for (const BashWordPart &p : r.body_parts) WalkPart(p, v, fn);
    }
    WalkWord(cmd.subject, v, fn);
    for (const BashWord &w : cmd.items) WalkWord(w, v, fn);
    for (const BashArith &ar : cmd.ariths) WalkArith(ar, v, fn);
    for (const BashCondTerm &t : cmd.cond) {
        if (t.kind == BashCondTerm::Word) WalkWord(t.word, v, fn);
    }
    for (const auto &b : cmd.bodies) {
        if (b) WalkList(*b, v, inner);
    }
    for (const BashCaseItem &ci : cmd.case_items) {
        for (const BashWord &w : ci.patterns) WalkWord(w, v, fn);
        if (ci.body) WalkList(*ci.body, v, inner);
    }
    for (const BashCommand &s : cmd.sub) WalkCommand(s, v, inner);
}

}  // namespace

static bool AppendLiteralParts(const std::vector<BashWordPart> &parts, Str *out) {
    for (const BashWordPart &part : parts) {
        switch (part.kind) {
            case BashPartKind::Literal:
                bash_word_append_literal(mepc::sv(part.text), part.quoted, out);
                break;
            case BashPartKind::SingleQuoted:
                str_append(out, mepc::sv(part.text.substr(1, part.text.size() - 2)));
                break;
            case BashPartKind::DoubleQuoted:
                if (!AppendLiteralParts(part.parts, out)) return false;
                break;
            default:
                return false;
        }
    }
    return true;
}

bool BashWordLiteral(const BashWord &word, std::string *out) {
    mepc::OwnedStr literal;
    if (!AppendLiteralParts(word.parts, literal.get())) return false;
    *out = literal.str();
    return true;
}

bool BashIsReservedWord(const std::string &word) {
    return bash_lex_is_reserved(sv_make(word.data(), word.size()));
}

bool BashIsName(const std::string &word) {
    return bash_lex_is_name(sv_make(word.data(), word.size()));
}

BashParseResult BashParse(const std::vector<std::string> &lines) {
    Parser p(lines);
    return p.Run();
}

void BashWalk(const BashList &list, BashVisitor &visitor) { WalkList(list, visitor, nullptr); }
