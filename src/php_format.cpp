// mep's own PHP formatter and the lexer it shares with mep-php-lsp: see
// php_format.h.
#include "php_format.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <unordered_set>

namespace phpfmt {

namespace {

bool IsIdentStart(unsigned char c) { return std::isalpha(c) || c == '_' || c >= 0x80; }
bool IsIdentChar(unsigned char c) { return std::isalnum(c) || c == '_' || c >= 0x80; }

const std::unordered_set<std::string> &Keywords() {
    static const std::unordered_set<std::string> k = {
        "abstract", "and", "array", "as", "break", "callable", "case", "catch", "class", "clone", "const",
        "continue", "declare", "default", "die", "do", "echo", "else", "elseif", "empty", "enddeclare",
        "endfor", "endforeach", "endif", "endswitch", "endwhile", "eval", "exit", "extends", "final", "finally",
        "fn", "for", "foreach", "function", "global", "goto", "if", "implements", "include", "include_once",
        "instanceof", "insteadof", "interface", "isset", "list", "match", "namespace", "new", "or", "print",
        "private", "protected", "public", "readonly", "require", "require_once", "return", "static", "switch",
        "throw", "trait", "try", "unset", "use", "var", "while", "xor", "yield",
    };
    return k;
}

// Longest first within each starting character.
const char *const kOperators[] = {
    "<<=", ">>=", "**=", "...", "<=>", "===", "!==", "?\?=", "?->",
    "**", "++", "--", "->", "=>", "::", "==", "!=", "<>", "<=", ">=", "&&", "||", "??", "+=", "-=", "*=",
    "/=", ".=", "%=", "&=", "|=", "^=", "<<", ">>", "#[",
};

class Lexer {
public:
    Lexer(std::string_view s, bool code) : s_(s), code_(code) {}

    std::vector<Token> Run() {
        while (i_ < s_.size()) {
            if (!code_) {
                Html();
            } else {
                Code();
            }
        }
        return std::move(out_);
    }

private:
    std::string_view s_;
    bool code_;
    size_t i_ = 0;
    int line_ = 0;
    size_t line_start_ = 0;
    std::vector<Token> out_;

    // Advances over [i_, end), counting lines.
    void AdvanceTo(size_t end) {
        for (; i_ < end; i_++) {
            if (s_[i_] == '\n') {
                line_++;
                line_start_ = i_ + 1;
            }
        }
    }

    void Emit(TokKind kind, size_t start, size_t end, int line, size_t line_start) {
        Token t;
        t.kind = kind;
        t.text = s_.substr(start, end - start);
        t.offset = start;
        t.line = line;
        t.col = static_cast<int>(start - line_start);
        AdvanceTo(end);
        t.end_line = line_;
        if (end > start && s_[end - 1] == '\n') t.end_line = line_ - 1;
        out_.push_back(t);
    }
    void Emit(TokKind kind, size_t end) { Emit(kind, i_, end, line_, line_start_); }

    bool At(const char *lit, size_t at) const {
        const size_t n = std::strlen(lit);
        return s_.size() - at >= n && s_.compare(at, n, lit) == 0;
    }
    bool AtI(const char *lit, size_t at) const {
        const size_t n = std::strlen(lit);
        if (s_.size() - at < n) return false;
        for (size_t k = 0; k < n; k++) {
            if (std::tolower(static_cast<unsigned char>(s_[at + k])) != lit[k]) return false;
        }
        return true;
    }

    // The length of an open tag at `at` (<?php followed by a blank or the end, <?=, <?), else 0.
    size_t OpenTagAt(size_t at) const {
        if (!At("<?", at)) return 0;
        if (AtI("<?php", at)) {
            const size_t after = at + 5;
            if (after >= s_.size() || std::isspace(static_cast<unsigned char>(s_[after]))) return 5;
            return 0;
        }
        if (At("<?=", at)) return 3;
        if (at + 2 < s_.size() && s_[at + 2] == 'x' && At("<?xml", at)) return 0;
        return 2;
    }

    void Html() {
        size_t j = i_;
        while (j < s_.size() && OpenTagAt(j) == 0) j++;
        if (j > i_) Emit(TokKind::InlineHtml, j);
        if (i_ < s_.size()) {
            Emit(TokKind::OpenTag, i_ + OpenTagAt(i_));
            code_ = true;
        }
    }

    // Skips a {$...} / ${...} interpolation starting at `j` (on the `{`); returns the index after its `}`.
    size_t SkipBraced(size_t j) const {
        int depth = 0;
        while (j < s_.size()) {
            const char c = s_[j];
            if (c == '{') {
                depth++;
            } else if (c == '}') {
                if (--depth <= 0) return j + 1;
            } else if (c == '\'' || c == '"' || c == '`') {
                j = SkipQuoted(j);
                continue;
            }
            j++;
        }
        return j;
    }

    // Index after the quoted string starting at `j`.
    size_t SkipQuoted(size_t j) const {
        const char q = s_[j++];
        while (j < s_.size()) {
            const char c = s_[j];
            if (c == '\\') {
                j += 2;
                continue;
            }
            if (c == q) return j + 1;
            if (q != '\'' && c == '{' && j + 1 < s_.size() && s_[j + 1] == '$') {
                j = SkipBraced(j);
                continue;
            }
            if (q != '\'' && c == '$' && j + 1 < s_.size() && s_[j + 1] == '{') {
                j = SkipBraced(j + 1);
                continue;
            }
            j++;
        }
        return s_.size();
    }

    // <<<ID / <<<"ID" / <<<'ID' at i_: the end of the literal (after the closing label), or 0 if not one.
    size_t HeredocEnd() const {
        size_t j = i_ + 3;
        while (j < s_.size() && (s_[j] == ' ' || s_[j] == '\t')) j++;
        char quote = 0;
        if (j < s_.size() && (s_[j] == '\'' || s_[j] == '"')) quote = s_[j++];
        if (j >= s_.size() || !IsIdentStart(static_cast<unsigned char>(s_[j]))) return 0;
        const size_t ls = j;
        while (j < s_.size() && IsIdentChar(static_cast<unsigned char>(s_[j]))) j++;
        const std::string_view label = s_.substr(ls, j - ls);
        if (quote) {
            if (j >= s_.size() || s_[j] != quote) return 0;
            j++;
        }
        if (j < s_.size() && s_[j] == '\r') j++;
        if (j >= s_.size() || s_[j] != '\n') return 0;
        j++;
        // Lines until one whose first non-blank text is the label, not followed by a name character.
        while (j < s_.size()) {
            size_t k = j;
            while (k < s_.size() && (s_[k] == ' ' || s_[k] == '\t')) k++;
            if (s_.compare(k, label.size(), label) == 0 &&
                (k + label.size() >= s_.size() || !IsIdentChar(static_cast<unsigned char>(s_[k + label.size()])))) {
                return k + label.size();
            }
            const size_t nl = s_.find('\n', j);
            if (nl == std::string_view::npos) return s_.size();
            j = nl + 1;
        }
        return s_.size();
    }

    void Code() {
        const char c = s_[i_];
        const unsigned char uc = static_cast<unsigned char>(c);
        if (c == '\n') {
            Emit(TokKind::Newline, i_ + 1);
            return;
        }
        if (c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v') {
            AdvanceTo(i_ + 1);
            return;
        }
        if (At("?>", i_)) {
            Emit(TokKind::CloseTag, i_ + 2);
            code_ = false;
            // PHP eats one newline right after ?>; it stays a Newline token here for the line structure.
            if (i_ < s_.size() && s_[i_] == '\n') Emit(TokKind::Newline, i_ + 1);
            else if (At("\r\n", i_)) Emit(TokKind::Newline, i_ + 2);
            return;
        }
        if (At("/*", i_)) {
            size_t e = s_.find("*/", i_ + 2);
            e = e == std::string_view::npos ? s_.size() : e + 2;
            const bool doc = At("/**", i_) && i_ + 3 < s_.size() && s_[i_ + 3] != '/' && e - i_ > 4;
            Emit(doc ? TokKind::DocComment : TokKind::Comment, e);
            return;
        }
        if (At("//", i_) || (c == '#' && !At("#[", i_))) {
            size_t j = i_;
            while (j < s_.size() && s_[j] != '\n' && !At("?>", j)) j++;
            size_t e = j;
            while (e > i_ && (s_[e - 1] == ' ' || s_[e - 1] == '\t' || s_[e - 1] == '\r')) e--;
            Emit(TokKind::Comment, e);
            return;
        }
        if (c == '$' && i_ + 1 < s_.size() && IsIdentStart(static_cast<unsigned char>(s_[i_ + 1]))) {
            size_t j = i_ + 1;
            while (j < s_.size() && IsIdentChar(static_cast<unsigned char>(s_[j]))) j++;
            Emit(TokKind::Variable, j);
            return;
        }
        if (IsIdentStart(uc) || (c == '\\' && i_ + 1 < s_.size() && IsIdentStart(static_cast<unsigned char>(s_[i_ + 1])))) {
            size_t j = i_;
            if (s_[j] == '\\') j++;
            for (;;) {
                while (j < s_.size() && IsIdentChar(static_cast<unsigned char>(s_[j]))) j++;
                if (j + 1 < s_.size() && s_[j] == '\\' && IsIdentStart(static_cast<unsigned char>(s_[j + 1]))) {
                    j++;
                    continue;
                }
                break;
            }
            const std::string_view word = s_.substr(i_, j - i_);
            const bool kw = word.find('\\') == std::string_view::npos && IsKeyword(word);
            Emit(kw ? TokKind::Keyword : TokKind::Name, j);
            return;
        }
        if (std::isdigit(uc) || (c == '.' && i_ + 1 < s_.size() && std::isdigit(static_cast<unsigned char>(s_[i_ + 1])))) {
            size_t j = i_;
            if (c == '0' && j + 1 < s_.size() && std::strchr("xXbBoO", s_[j + 1])) {
                j += 2;
                while (j < s_.size() && (std::isxdigit(static_cast<unsigned char>(s_[j])) || s_[j] == '_')) j++;
            } else {
                while (j < s_.size() && (std::isdigit(static_cast<unsigned char>(s_[j])) || s_[j] == '_')) j++;
                if (j < s_.size() && s_[j] == '.' && !At("..", j)) {
                    j++;
                    while (j < s_.size() && (std::isdigit(static_cast<unsigned char>(s_[j])) || s_[j] == '_')) j++;
                }
                if (j < s_.size() && (s_[j] == 'e' || s_[j] == 'E')) {
                    size_t k = j + 1;
                    if (k < s_.size() && (s_[k] == '+' || s_[k] == '-')) k++;
                    if (k < s_.size() && std::isdigit(static_cast<unsigned char>(s_[k]))) {
                        j = k;
                        while (j < s_.size() && (std::isdigit(static_cast<unsigned char>(s_[j])) || s_[j] == '_')) j++;
                    }
                }
            }
            Emit(TokKind::Number, j);
            return;
        }
        if (c == '\'' || c == '"' || c == '`') {
            Emit(TokKind::String, SkipQuoted(i_));
            return;
        }
        if (At("<<<", i_)) {
            const size_t e = HeredocEnd();
            if (e) {
                Emit(TokKind::Heredoc, e);
                return;
            }
        }
        for (const char *op : kOperators) {
            if (At(op, i_)) {
                Emit(TokKind::Operator, i_ + std::strlen(op));
                return;
            }
        }
        // A UTF-8 BOM or any other byte: one operator character (a whole UTF-8 sequence).
        size_t j = i_ + 1;
        if (uc >= 0x80) {
            while (j < s_.size() && (static_cast<unsigned char>(s_[j]) & 0xC0) == 0x80) j++;
        }
        Emit(TokKind::Operator, j);
    }
};

// Keywords that are names in context: after -> ?-> :: (members), `function` (a method may be
// called `list`), `const` (a class constant may be `DEFAULT`), and before `:` in an argument list.
void Demote(std::vector<Token> &toks) {
    int prev = -1;
    for (size_t i = 0; i < toks.size(); i++) {
        Token &t = toks[i];
        if (t.kind == TokKind::Newline || t.kind == TokKind::Comment || t.kind == TokKind::DocComment) continue;
        if (t.kind == TokKind::Keyword && prev >= 0) {
            const Token &p = toks[static_cast<size_t>(prev)];
            if (p.kind == TokKind::Operator && (p.text == "->" || p.text == "?->" || p.text == "::")) {
                t.kind = TokKind::Name;
            } else if (p.kind == TokKind::Keyword && (Lower(p.text) == "function" || Lower(p.text) == "const")) {
                t.kind = TokKind::Name;
            } else if (p.kind == TokKind::Operator && p.text == "&" && prev > 0) {
                // function &list()
                int pp = prev - 1;
                while (pp >= 0 && (toks[static_cast<size_t>(pp)].kind == TokKind::Newline ||
                                   toks[static_cast<size_t>(pp)].kind == TokKind::Comment)) {
                    pp--;
                }
                if (pp >= 0 && toks[static_cast<size_t>(pp)].kind == TokKind::Keyword &&
                    Lower(toks[static_cast<size_t>(pp)].text) == "function") {
                    t.kind = TokKind::Name;
                }
            }
        }
        prev = static_cast<int>(i);
    }
}

}  // namespace

std::string Lower(std::string_view s) {
    std::string out(s);
    for (char &c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

bool IsKeyword(std::string_view word) {
    if (word.empty() || word.size() > 12) return false;
    return Keywords().count(Lower(word)) != 0;
}

std::vector<Token> Lex(std::string_view src) {
    std::vector<Token> toks = Lexer(src, false).Run();
    Demote(toks);
    return toks;
}

std::vector<Token> LexCode(std::string_view src) {
    std::vector<Token> toks = Lexer(src, true).Run();
    Demote(toks);
    return toks;
}

// --- Formatter --------------------------------------------------------------------------

namespace {

enum Flag : unsigned {
    kUnary = 1u << 0,         // a prefix operator (- + ! ~ @ ++ -- &)
    kPostfix = 1u << 1,       // ++ / -- after an operand
    kTernaryQ = 1u << 2,      // ? of a ternary
    kTernaryColon = 1u << 3,  // : of a ternary
    kCastOpen = 1u << 4,      // ( of (int)
    kCastClose = 1u << 5,     // ) of (int)
    kDeclareEq = 1u << 6,     // = inside declare(...)
    kTightBrace = 1u << 7,    // { } after -> :: $ (an expression in braces)
    kNullable = 1u << 8,      // ? of ?Type
};

bool IsOp(const Token &t, const char *op) { return t.kind == TokKind::Operator && t.text == op; }
bool IsKw(const Token &t, const char *kw) {
    return t.kind == TokKind::Keyword && t.text.size() == std::strlen(kw) && Lower(t.text) == kw;
}
bool IsTrivia(const Token &t) {
    return t.kind == TokKind::Newline || t.kind == TokKind::Comment || t.kind == TokKind::DocComment;
}
bool IsWord(const Token &t) {
    return t.kind == TokKind::Name || t.kind == TokKind::Keyword || t.kind == TokKind::Variable ||
           t.kind == TokKind::Number;
}

const std::unordered_set<std::string> &CastTypes() {
    static const std::unordered_set<std::string> k = {"int", "integer", "bool", "boolean", "float", "double",
                                                      "real", "string", "array", "object", "unset", "binary"};
    return k;
}

// Binary operators: one space on each side.
const std::unordered_set<std::string> &BinaryOps() {
    static const std::unordered_set<std::string> k = {
        "=",  "+=", "-=", "*=", "/=", ".=", "%=", "**=", "?\?=", "|=", "&=", "^=", "<<=", ">>=", "=>", "==", "===",
        "!=", "!==", "<>", "<", ">", "<=", ">=", "<=>", "&&", "||", "??", "+", "-", "*", "/", "%", "**", ".",
        "<<", ">>", "^",
    };
    return k;
}

class Formatter {
public:
    Formatter(std::string_view src, const Options &o) : src_(src), o_(o) {}

    Result Run() {
        Result r;
        r.text = std::string(src_);
        toks_ = Lex(src_);
        // A template (HTML between PHP blocks) is not formatted.
        bool closed = false;
        for (const Token &t : toks_) {
            if (t.kind == TokKind::CloseTag) closed = true;
            if (t.kind == TokKind::OpenTag && closed) {
                r.error = "PHP mixed with inline HTML (a template) is not formatted";
                r.error_line = t.line + 1;
                return r;
            }
        }
        Classify();
        std::string out;
        if (!Emit(&out, &r)) return r;
        // The safety net: the same tokens, in the same order.
        std::string why;
        int line = 0;
        if (!SameTokens(toks_, Lex(out), &why, &line)) {
            r.error = "formatting would change the code (" + why + "); left unchanged";
            r.error_line = line + 1;
            return r;
        }
        r.ok = true;
        r.text = std::move(out);
        return r;
    }

private:
    std::string_view src_;
    Options o_;
    std::vector<Token> toks_;
    std::vector<unsigned> flags_;

    int PrevSig(int i) const {
        for (int j = i - 1; j >= 0; j--) {
            if (!IsTrivia(toks_[static_cast<size_t>(j)])) return j;
        }
        return -1;
    }
    int NextSig(int i) const {
        for (size_t j = static_cast<size_t>(i) + 1; j < toks_.size(); j++) {
            if (!IsTrivia(toks_[j])) return static_cast<int>(j);
        }
        return -1;
    }

    // Whether token j ends an operand (so a following - is binary, ++ postfix, ? ternary).
    bool EndsOperand(int j) const {
        if (j < 0) return false;
        const Token &t = toks_[static_cast<size_t>(j)];
        const unsigned f = flags_[static_cast<size_t>(j)];
        switch (t.kind) {
        case TokKind::Variable:
        case TokKind::Number:
        case TokKind::String:
        case TokKind::Heredoc:
        case TokKind::Name: return true;
        case TokKind::Operator:
            if (t.text == ")") return !(f & kCastClose);
            if (t.text == "]") return true;
            if (t.text == "}") return (f & kTightBrace) != 0;
            if (t.text == "++" || t.text == "--") return (f & kPostfix) != 0;
            return false;
        default: return false;
        }
    }

    static bool NotCastKeyword(const Token &t) {
        if (t.kind != TokKind::Keyword) return false;
        static const std::unordered_set<std::string> k = {"if", "elseif", "while", "for", "foreach", "switch",
                                                          "match", "catch", "declare", "function", "fn", "use",
                                                          "array", "list", "isset", "empty", "unset", "exit",
                                                          "die", "eval"};
        return k.count(Lower(t.text)) != 0;
    }

    void Classify() {
        flags_.assign(toks_.size(), 0);
        struct Open {
            int index;
            bool declare;
            bool tight;
        };
        std::vector<Open> stack;
        std::vector<int> ternary(1, 0);  // pending ?s per bracket depth
        for (size_t i = 0; i < toks_.size(); i++) {
            const Token &t = toks_[i];
            if (IsTrivia(t) || t.kind != TokKind::Operator) continue;
            const int ii = static_cast<int>(i);
            const int p = PrevSig(ii);
            const std::string_view op = t.text;
            if (op == "(" || op == "[" || op == "{" || op == "#[") {
                bool declare = false, tight = false;
                if (op == "(") {
                    if (p >= 0 && IsKw(toks_[static_cast<size_t>(p)], "declare")) declare = true;
                    // (int) cast: ( name ) with nothing operand-like before... the name is a cast type.
                    const int n = NextSig(ii);
                    if (n >= 0 && (toks_[static_cast<size_t>(n)].kind == TokKind::Name ||
                                   toks_[static_cast<size_t>(n)].kind == TokKind::Keyword) &&
                        CastTypes().count(Lower(toks_[static_cast<size_t>(n)].text))) {
                        const int n2 = NextSig(n);
                        if (n2 >= 0 && IsOp(toks_[static_cast<size_t>(n2)], ")") && !EndsOperand(p) &&
                            !(p >= 0 && NotCastKeyword(toks_[static_cast<size_t>(p)]))) {
                            flags_[i] |= kCastOpen;
                            flags_[static_cast<size_t>(n2)] |= kCastClose;
                        }
                    }
                }
                if (op == "{" && p >= 0) {
                    const Token &pt = toks_[static_cast<size_t>(p)];
                    if (IsOp(pt, "->") || IsOp(pt, "?->") || IsOp(pt, "::") || IsOp(pt, "$") || IsOp(pt, "\\")) tight = true;
                }
                if (tight) flags_[i] |= kTightBrace;
                stack.push_back({ii, declare, tight});
                ternary.push_back(0);
                continue;
            }
            if (op == ")" || op == "]" || op == "}") {
                if (!stack.empty()) {
                    if (stack.back().tight) flags_[i] |= kTightBrace;
                    stack.pop_back();
                }
                if (ternary.size() > 1) ternary.pop_back();
                continue;
            }
            if (op == ";") {
                ternary.back() = 0;
                continue;
            }
            if (op == "=" && !stack.empty() && stack.back().declare) {
                flags_[i] |= kDeclareEq;
                continue;
            }
            if (op == "?") {
                if (EndsOperand(p)) {
                    flags_[i] |= kTernaryQ;
                    ternary.back()++;
                } else {
                    flags_[i] |= kNullable;
                }
                continue;
            }
            if (op == ":") {
                if (ternary.back() > 0) {
                    flags_[i] |= kTernaryColon;
                    ternary.back()--;
                }
                continue;
            }
            if (op == "++" || op == "--") {
                flags_[i] |= EndsOperand(p) ? kPostfix : kUnary;
                continue;
            }
            if (op == "-" || op == "+" || op == "&") {
                if (!EndsOperand(p)) flags_[i] |= kUnary;
                continue;
            }
            if (op == "!" || op == "~" || op == "@") flags_[i] |= kUnary;
        }
    }

    enum Gap { kNone, kOne, kKeep };

    // The spacing between adjacent tokens a and b on one line.
    Gap GapBetween(size_t ai, size_t bi) const {
        const Token &a = toks_[ai];
        const Token &b = toks_[bi];
        const unsigned fa = flags_[ai], fb = flags_[bi];
        const bool aop = a.kind == TokKind::Operator, bop = b.kind == TokKind::Operator;
        const std::string_view at = a.text, bt = b.text;

        if (a.kind == TokKind::OpenTag || b.kind == TokKind::CloseTag) return kKeep;
        if (a.kind == TokKind::Comment || a.kind == TokKind::DocComment) return kKeep;

        // Operators that bind tightly to both sides.
        if ((aop && (at == "->" || at == "?->" || at == "::" || at == "$" || at == "\\")) ||
            (bop && (bt == "->" || bt == "?->" || bt == "::"))) {
            return kNone;
        }
        if (bop && (bt == "," || bt == ";")) return kNone;
        if (aop && (at == "(" || at == "[" || at == "#[")) return kNone;
        if (bop && (bt == ")" || bt == "]")) return aop && at == "," ? kKeep : kNone;
        if (bop && fb & kPostfix) return kNone;
        if (aop && (fa & kUnary)) return at == "&" ? kKeep : kNone;
        if (aop && at == "...") return kNone;
        if (aop && (fa & kNullable)) return kNone;
        if (aop && (fa & kDeclareEq)) return kNone;
        if (bop && (fb & kDeclareEq)) return kNone;
        if (aop && (fa & kCastClose)) return kOne;
        if (aop && (fa & kTernaryQ) && bop && bt == ":") return kKeep;  // ?: stays as written

        // Braces.
        if (bop && bt == "{") return (fb & kTightBrace) ? kNone : kOne;
        if (aop && at == "{") return (fa & kTightBrace) || (bop && bt == "}") ? kNone : kOne;
        if (bop && bt == "}") return (fb & kTightBrace) ? kNone : kOne;

        // Commas and semicolons: a space after.
        if (aop && (at == "," || at == ";")) return kOne;

        // Colons: none before (return types, named arguments, case), one after; ternary both sides.
        if (bop && bt == ":") return (fb & kTernaryColon) ? kOne : kNone;
        if (aop && at == ":") return kOne;
        if (aop && (fa & kTernaryQ)) return kOne;
        if (bop && (fb & kTernaryQ)) return kOne;

        // Parentheses.
        if (bop && bt == "(") {
            if (fb & kCastOpen) return aop ? kKeep : kOne;
            if (a.kind == TokKind::Keyword) {
                const std::string k = Lower(at);
                if (k == "if" || k == "elseif" || k == "while" || k == "for" || k == "foreach" || k == "switch" ||
                    k == "catch" || k == "match") {
                    return kOne;
                }
                if (k == "declare" || k == "array" || k == "list" || k == "isset" || k == "empty" || k == "unset" ||
                    k == "eval" || k == "exit" || k == "die") {
                    return kNone;
                }
                if (k == "return" || k == "echo" || k == "and" || k == "or" || k == "xor" || k == "instanceof" ||
                    k == "as" || k == "case" || k == "yield" || k == "throw") {
                    return kOne;
                }
                return kKeep;
            }
            if (a.kind == TokKind::Name || a.kind == TokKind::Variable || a.kind == TokKind::String) return kNone;
            if (aop && (at == ")" || at == "]")) return kNone;
            if (aop && at == "}") return kKeep;
        }
        if (aop && at == ")" && b.kind != TokKind::Operator) return kOne;  // ) use, ) => handled below
        // Index brackets.
        if (bop && bt == "[") {
            if (a.kind == TokKind::Variable || a.kind == TokKind::Name || a.kind == TokKind::String) return kNone;
            if (aop && (at == ")" || at == "]" || (at == "}" && (fa & kTightBrace)))) return kNone;
        }

        if (bop && bt == "...") return kKeep;
        if ((aop && (at == "&" || at == "|")) || (bop && (bt == "&" || bt == "|"))) return kKeep;
        if (aop && BinaryOps().count(std::string(at))) return kOne;
        if (bop && (fb & kUnary)) return kKeep;  // a prefix operator after a keyword: as written
        if (bop && BinaryOps().count(std::string(bt))) return kOne;
        if (aop && at == "?") return kOne;
        if (bop && bt == "?" && !(fb & kNullable)) return kOne;
        if (bop && bt == "?") return kKeep;
        if (IsWord(a) && IsWord(b)) return kOne;
        if (IsWord(a) && (b.kind == TokKind::String || b.kind == TokKind::Heredoc)) return kOne;
        if ((a.kind == TokKind::String || a.kind == TokKind::Heredoc) && IsWord(b)) return kOne;
        if (aop && at == ")" && b.kind == TokKind::Keyword) return kOne;
        if (aop && at == "]" && IsWord(b)) return kOne;
        if (aop && at == "}" && IsWord(b)) return kOne;
        return kKeep;
    }

    // Whether removing the blanks between a and b would change how they lex.
    bool WouldMerge(const Token &a, const Token &b) const {
        if (a.kind == TokKind::Comment || b.kind == TokKind::Comment || a.kind == TokKind::DocComment ||
            b.kind == TokKind::DocComment || a.kind == TokKind::Heredoc || b.kind == TokKind::Heredoc) {
            return true;
        }
        std::string joined(a.text);
        joined += b.text;
        std::vector<Token> t = LexCode(joined);
        return t.size() != 2 || t[0].text != a.text || t[1].text != b.text;
    }

    // --- Indentation ---

    enum class FK { Top, Block, Switch, Namespace, Alt, AltSwitch, Paren, Bracket, Attr, Match, Tight };

    struct Frame {
        FK kind = FK::Top;
        int indent = 0;  // the indentation (columns) of the line that opened it
        int delta = 1;   // body indentation relative to `indent`, in levels (a namespace body may be 0)
        // ( and [ with code after them on their line: a later line written aligned with that code
        // (its original column) stays aligned with it (its column in the output).
        int align_orig = -1, align_new = -1;
        size_t open_offset = 0;  // the opening token's source offset
        bool delta_known = true;
        std::string keyword;  // Paren: the keyword before it (if, switch, match, ...)
        // The current statement (statement-level frames).
        bool stmt_open = false;
        std::string stmt_first;  // lower-case text of the statement's first token
        int stmt_tokens = 0;
    };

    static bool StatementLevel(FK k) {
        return k == FK::Top || k == FK::Block || k == FK::Switch || k == FK::Namespace || k == FK::Alt ||
               k == FK::AltSwitch;
    }

    std::vector<Frame> frames_;
    int pending_align_ = -1;       // the token whose output column the top frame's align_new awaits
    int last_close_ = -1;          // the token index of the last ) closed
    int last_close_indent_ = 0;    // the indentation of the line holding that )'s (
    std::string last_close_kw_;    // the keyword before that )'s (

    Frame &Top() { return frames_.back(); }
    Frame *Stmt() { return StatementLevel(frames_.back().kind) ? &frames_.back() : nullptr; }

    static bool IsCloser(const Token &t) {
        return t.kind == TokKind::Operator && (t.text == ")" || t.text == "]" || t.text == "}");
    }
    static bool IsAltEnd(const std::string &k) {
        return k == "endif" || k == "endwhile" || k == "endfor" || k == "endforeach" || k == "endswitch" ||
               k == "enddeclare";
    }

    // The indentation (columns) of a line whose first token is toks_[i], from the frames at its start.
    int LineIndent(size_t i) {
        const Token &t = toks_[i];
        Frame &f = Top();
        const int u = o_.indent;
        if (IsCloser(t) && frames_.size() > 1) return f.indent;
        if (f.align_orig >= 0 && f.align_new >= 0 && OrigCol(t.offset) == f.align_orig) return f.align_new;
        const bool alt = f.kind == FK::Alt || f.kind == FK::AltSwitch;
        if (alt && t.kind == TokKind::Keyword) {
            const std::string k = Lower(t.text);
            if (IsAltEnd(k) || k == "else" || k == "elseif") return f.indent;
        }
        if (!StatementLevel(f.kind)) return f.indent + u;
        if (f.kind == FK::Switch || f.kind == FK::AltSwitch) {
            const bool label = IsKw(t, "case") || IsKw(t, "default");
            return f.indent + u * ((label ? 1 : 2) + (f.stmt_open && !label && !IsOp(t, "{") ? 1 : 0));
        }
        int base = f.kind == FK::Top ? 0 : f.indent + u * f.delta;
        if (f.stmt_open && !IsOp(t, "{")) base += u;
        return base;
    }

    // Updates the frames for token i (a significant token on a line indented `line_indent` columns).
    void Feed(size_t i, int line_indent) {
        const Token &t = toks_[i];
        const int ii = static_cast<int>(i);
        const int prev = PrevSig(ii);
        const bool after_close = prev >= 0 && prev == last_close_;
        const std::string close_kw = after_close ? last_close_kw_ : std::string();
        Frame *st = Stmt();
        if (st && !st->stmt_open && !IsCloser(t) && !IsOp(t, ";")) {
            st->stmt_open = true;
            st->stmt_first = t.kind == TokKind::Operator ? std::string(t.text) : Lower(t.text);
            st->stmt_tokens = 0;
        }
        if (st && st->stmt_open) st->stmt_tokens++;

        if (t.kind == TokKind::Keyword && st && (st->kind == FK::Alt || st->kind == FK::AltSwitch) &&
            st->stmt_tokens == 1 && frames_.size() > 1) {
            const std::string k = Lower(t.text);
            if (IsAltEnd(k) || k == "else" || k == "elseif") {
                // endif; closes the block; else: / elseif (...): reopen it at their ':'.
                frames_.pop_back();
                Frame &outer = Top();
                outer.stmt_open = true;
                outer.stmt_first = k;
                outer.stmt_tokens = 1;
                return;
            }
        }

        if (t.kind != TokKind::Operator) return;
        const std::string_view op = t.text;
        if (op == "(" || op == "[" || op == "#[" || op == "{") {
            Frame nf;
            nf.indent = line_indent;
            nf.open_offset = t.offset;
            if (op == "(") {
                nf.kind = FK::Paren;
                if (prev >= 0 && toks_[static_cast<size_t>(prev)].kind == TokKind::Keyword) {
                    nf.keyword = Lower(toks_[static_cast<size_t>(prev)].text);
                }
            } else if (op == "[") {
                nf.kind = FK::Bracket;
            } else if (op == "#[") {
                nf.kind = FK::Attr;
            } else if (flags_[i] & kTightBrace) {
                nf.kind = FK::Tight;
            } else if (close_kw == "match") {
                nf.kind = FK::Match;
            } else if (close_kw == "switch") {
                nf.kind = FK::Switch;
            } else if (st && st->stmt_first == "namespace") {
                nf.kind = FK::Namespace;
                nf.delta_known = false;
            } else {
                nf.kind = FK::Block;
            }
            // `if ($a &&\n    $b) {`: the block is indented from the line of its header's (.
            if (op == "{" && after_close && nf.kind != FK::Tight) nf.indent = std::min(nf.indent, last_close_indent_);
            if (op == "{" && st && nf.kind != FK::Tight && nf.kind != FK::Match) st->stmt_open = false;
            if (op == "(" || op == "[") {
                const int n = NextSig(ii);
                if (n >= 0 && toks_[static_cast<size_t>(n)].line == t.end_line && n == ii + 1) {
                    nf.align_orig = OrigCol(toks_[static_cast<size_t>(n)].offset);
                    pending_align_ = n;
                }
            }
            frames_.push_back(nf);
            return;
        }
        if (op == ")" || op == "]" || op == "}") {
            if (frames_.size() <= 1) return;
            const Frame closed = Top();
            frames_.pop_back();
            if (closed.kind == FK::Paren) {
                last_close_ = ii;
                last_close_kw_ = closed.keyword;
                last_close_indent_ = closed.indent;
            }
            Frame *outer = Stmt();
            if (!outer) return;
            if (closed.kind == FK::Block || closed.kind == FK::Switch || closed.kind == FK::Namespace) {
                outer->stmt_open = false;
            } else if (closed.kind == FK::Attr && outer->stmt_first == "#[") {
                const int n = NextSig(ii);
                if (n < 0 || toks_[static_cast<size_t>(n)].line != t.line) outer->stmt_open = false;
            }
            return;
        }
        if (!st) return;
        if (op == ";") {
            st->stmt_open = false;
            return;
        }
        if (op == ":" && !(flags_[i] & kTernaryColon)) {
            const std::string &k = st->stmt_first;
            if (after_close && close_kw == k &&
                (k == "if" || k == "elseif" || k == "while" || k == "for" || k == "foreach" || k == "switch" ||
                 k == "declare")) {
                st->stmt_open = false;
                Frame nf;
                nf.kind = k == "switch" ? FK::AltSwitch : FK::Alt;
                nf.indent = line_indent;
                frames_.push_back(nf);
                return;
            }
            if (k == "else" && st->stmt_tokens == 2) {
                st->stmt_open = false;
                Frame nf;
                nf.kind = FK::Alt;
                nf.indent = line_indent;
                frames_.push_back(nf);
                return;
            }
            if (k == "case" || k == "default") {
                st->stmt_open = false;
                return;
            }
            if (st->stmt_tokens == 2 && prev >= 0 && toks_[static_cast<size_t>(prev)].kind == TokKind::Name) {
                st->stmt_open = false;  // a goto label
                return;
            }
        }
    }

    // The visual column (tabs as one indent) of source offset `off`.
    int OrigCol(size_t off) const {
        const size_t ls = LineStartOffset(off);
        const size_t lead = LeadingBlankBytes(ls);
        if (off < ls + lead) return OrigIndentOf(static_cast<int>(ls));
        return OrigIndentOf(static_cast<int>(ls)) + static_cast<int>(off - ls - lead);
    }

    // Leading whitespace width of the source line holding offset `off`.
    int OrigIndentOf(int line_start_offset) const {
        int w = 0;
        for (size_t k = static_cast<size_t>(line_start_offset); k < src_.size(); k++) {
            if (src_[k] == ' ') w++;
            else if (src_[k] == '\t') w += o_.indent;
            else break;
        }
        return w;
    }

    size_t LineStartOffset(size_t off) const {
        while (off > 0 && src_[off - 1] != '\n') off--;
        return off;
    }

    static std::string Spaces(int n) { return std::string(static_cast<size_t>(std::max(0, n)), ' '); }

    // A block comment re-indented: its continuation lines move by `delta` columns.
    std::string ShiftComment(std::string_view text, int delta) const {
        if (delta == 0 || text.find('\n') == std::string_view::npos) return std::string(text);
        std::string out;
        size_t start = 0;
        bool first = true;
        while (start <= text.size()) {
            size_t nl = text.find('\n', start);
            const size_t end = nl == std::string_view::npos ? text.size() : nl;
            std::string_view line = text.substr(start, end - start);
            if (first) {
                out += line;
            } else {
                size_t k = 0;
                int w = 0;
                while (k < line.size() && (line[k] == ' ' || line[k] == '\t')) {
                    w += line[k] == '\t' ? o_.indent : 1;
                    k++;
                }
                std::string_view rest = line.substr(k);
                if (rest.empty()) {
                    // blank line inside the comment: no trailing blanks
                } else {
                    out += Spaces(std::max(0, w + delta));
                    out += rest;
                }
            }
            if (nl == std::string_view::npos) break;
            out += '\n';
            start = nl + 1;
            first = false;
        }
        return out;
    }

    bool Emit(std::string *out, Result *r) {
        (void)r;
        frames_.clear();
        frames_.push_back(Frame{});
        out->reserve(src_.size() + src_.size() / 8);
        const size_t n = toks_.size();
        size_t i = 0;
        // Leading inline HTML (before the first <?php) is verbatim.
        while (i < n) {
            // One output line per iteration: tokens up to and including the Newline.
            size_t j = i;
            while (j < n && toks_[j].kind != TokKind::Newline) j++;
            // [i, j) the line's tokens; toks_[j] the Newline (or j == n).
            if (i == j) {
                // blank line
                if (j < n) *out += NewlineOf(j);
                i = j + 1;
                continue;
            }
            const Token &first = toks_[i];
            // A line that begins inside a multi-line token was emitted with it.
            int indent_cols = 0;
            const bool html_first = first.kind == TokKind::InlineHtml || first.kind == TokKind::OpenTag ||
                                    first.kind == TokKind::CloseTag;
            int level = 0;
            if (!html_first) {
                level = LineIndent(i);
                // A namespace body indented as the file does: decided at its first line.
                Frame &f = Top();
                if (f.kind == FK::Namespace && !f.delta_known && !IsCloser(first)) {
                    const int orig = OrigIndentOf(static_cast<int>(LineStartOffset(first.offset)));
                    f.delta = orig > OrigIndentOf(static_cast<int>(LineStartOffset(f.open_offset))) ? 1 : 0;
                    f.delta_known = true;
                    level = LineIndent(i);
                }
                indent_cols = level;
                *out += Spaces(indent_cols);
            } else {
                // Keep the source's leading blanks (they belong to HTML).
                const size_t ls = LineStartOffset(first.offset);
                out->append(src_.substr(ls, first.offset - ls));
            }
            bool verbatim_rest = false;
            for (size_t k = i; k < j; k++) {
                const Token &t = toks_[k];
                if (k > i && !verbatim_rest) {
                    const Token &p = toks_[k - 1];
                    const size_t gap_start = p.offset + p.text.size();
                    const int orig = static_cast<int>(t.offset - gap_start);
                    Gap g = GapBetween(k - 1, k);
                    if (t.kind == TokKind::Comment || t.kind == TokKind::DocComment) g = kKeep;
                    int want;
                    if (g == kNone) {
                        want = 0;
                    } else if (g == kOne) {
                        // Blanks padding a column (aligned `=` / `=>`, values after commas) stay.
                        want = orig > 1 && AlignsColumn(p, t) ? orig : 1;
                    } else {
                        want = orig > 0 ? 1 : 0;
                        if (t.kind == TokKind::Comment || t.kind == TokKind::DocComment) want = std::max(orig, 1);
                    }
                    if (want == 0 && orig > 0 && WouldMerge(p, t)) want = 1;
                    if (want == 1 && orig == 0 && WouldMergeAdd(p, t)) want = 0;
                    *out += Spaces(want);
                }
                if (static_cast<int>(k) == pending_align_) {
                    pending_align_ = -1;
                    const size_t nl = out->rfind('\n');
                    Top().align_new = static_cast<int>(out->size() - (nl == std::string::npos ? 0 : nl + 1));
                }
                if (verbatim_rest) {
                    // Emitted below as the source slice.
                } else if (t.kind == TokKind::Comment || t.kind == TokKind::DocComment) {
                    const int orig_col = OrigIndentOf(static_cast<int>(LineStartOffset(t.offset))) +
                                         static_cast<int>(t.offset - LineStartOffset(t.offset)) -
                                         static_cast<int>(LeadingBlankBytes(LineStartOffset(t.offset)));
                    const int new_col = static_cast<int>(out->size() - out->rfind('\n') - 1);
                    *out += ShiftComment(t.text, new_col - orig_col);
                } else {
                    out->append(t.text);
                }
                if (!IsTrivia(t) && t.kind != TokKind::InlineHtml && t.kind != TokKind::OpenTag &&
                    t.kind != TokKind::CloseTag) {
                    Feed(k, level);
                }
                if (t.end_line > t.line && !verbatim_rest &&
                    (t.kind == TokKind::String || t.kind == TokKind::Heredoc || t.kind == TokKind::InlineHtml ||
                     t.kind == TokKind::Comment || t.kind == TokKind::DocComment)) {
                    // The rest of the token's last line is kept as written.
                    verbatim_rest = true;
                    const size_t from = t.offset + t.text.size();
                    const size_t to = j < n ? toks_[j].offset : src_.size();
                    std::string_view rest = src_.substr(from, to - from);
                    while (!rest.empty() && (rest.back() == ' ' || rest.back() == '\t' || rest.back() == '\r')) {
                        rest.remove_suffix(1);
                    }
                    if (t.kind == TokKind::InlineHtml) rest = src_.substr(from, to - from);
                    out->append(rest);
                }
            }
            if (j < n) *out += NewlineOf(j);  // trailing blanks were never emitted
            i = j + 1;
        }
        // The end: one newline after PHP code (never touching trailing inline HTML).
        if (!toks_.empty() && toks_.back().kind != TokKind::InlineHtml) {
            while (out->size() >= 2 && (*out)[out->size() - 1] == '\n' && (*out)[out->size() - 2] == '\n') {
                out->pop_back();
            }
            if (!out->empty() && out->back() != '\n') *out += '\n';
        }
        return true;
    }

    // "\r\n" for a newline token of a CRLF line, else "\n".
    const char *NewlineOf(size_t j) const {
        const Token &t = toks_[j];
        if (t.text.size() == 2 || (t.offset > 0 && src_[t.offset - 1] == '\r')) return "\r\n";
        return "\n";
    }

    size_t LeadingBlankBytes(size_t line_start) const {
        size_t k = line_start;
        while (k < src_.size() && (src_[k] == ' ' || src_[k] == '\t')) k++;
        return k - line_start;
    }

    static bool AlignsColumn(const Token &a, const Token &b) {
        if (a.kind == TokKind::Operator && a.text == ",") return true;
        if (b.kind != TokKind::Operator) return false;
        static const std::unordered_set<std::string> k = {"=", "=>", ".=", "+=", "-=", "*=", "/=", "?\?=", "|=",
                                                          "&=", "==", "===", "!=", "!=="};
        return k.count(std::string(b.text)) != 0;
    }

    // Whether adding a blank between a and b (written together) would change the code: never for
    // ordinary tokens, but `namespace\Foo` and the like must stay joined.
    bool WouldMergeAdd(const Token &a, const Token &b) const {
        if (b.kind == TokKind::Name && !b.text.empty() && b.text[0] == '\\' && a.kind == TokKind::Keyword) return true;
        return false;
    }

    static std::string NormalizeComment(std::string_view s) {
        std::string out;
        bool line_start = false;
        for (char c : s) {
            if (c == '\n') {
                while (!out.empty() && (out.back() == ' ' || out.back() == '\t')) out.pop_back();
                out += '\n';
                line_start = true;
                continue;
            }
            if (line_start && (c == ' ' || c == '\t')) continue;
            line_start = false;
            out += c;
        }
        return out;
    }

    static bool SameTokens(const std::vector<Token> &a, const std::vector<Token> &b, std::string *why, int *line) {
        size_t i = 0, j = 0;
        for (;;) {
            while (i < a.size() && a[i].kind == TokKind::Newline) i++;
            while (j < b.size() && b[j].kind == TokKind::Newline) j++;
            if (i >= a.size() || j >= b.size()) break;
            const Token &x = a[i], &y = b[j];
            bool same = x.kind == y.kind;
            if (same) {
                if (x.kind == TokKind::Comment || x.kind == TokKind::DocComment) {
                    same = NormalizeComment(x.text) == NormalizeComment(y.text);
                } else if (x.kind == TokKind::InlineHtml && i + 1 >= a.size()) {
                    same = x.text == y.text;
                } else {
                    same = x.text == y.text;
                }
            }
            if (!same) {
                *why = "token '" + std::string(x.text.substr(0, 20)) + "' became '" + std::string(y.text.substr(0, 20)) +
                       "'";
                *line = x.line;
                return false;
            }
            i++;
            j++;
        }
        while (i < a.size() && a[i].kind == TokKind::Newline) i++;
        while (j < b.size() && b[j].kind == TokKind::Newline) j++;
        if (i < a.size() || j < b.size()) {
            *why = "a token was lost or added";
            *line = i < a.size() ? a[i].line : 0;
            return false;
        }
        return true;
    }
};

}  // namespace

Result Format(std::string_view src, const Options &opts) {
    Options o = opts;
    if (o.indent <= 0 || o.indent > 16) o.indent = 4;
    Formatter f(src, o);
    return f.Run();
}

}  // namespace phpfmt
