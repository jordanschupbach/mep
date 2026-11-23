// mep's own Visual Basic (VB.NET) formatter: see vb_format.h for what it does.
//
// The source is lexed once (Lex, shared with mep-vb-lsp) and re-emitted line
// by line: line breaks are never added or removed, so line N of the output is
// line N of the input. Each physical line is either the start of a statement
// (indented by the block structure) or the continuation of one (explicit ` _`,
// an implicit continuation after `,` `(` `{` an operator..., or an unclosed
// bracket), indented one level per earlier line that opened a bracket still
// open, at least one. A multi-line lambda (`Function(x)` / `Sub()` ending a
// line inside a statement) is a block of its own whose `End Function` /
// `End Sub` line resumes the statement around it.

#include "vb_format.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace vbfmt {

namespace {

// Reserved keywords (Microsoft's "Keywords (Visual Basic)" table), canonical spelling.
const char *const kReserved[] = {
    "AddHandler", "AddressOf", "Alias", "And", "AndAlso", "As", "Boolean", "ByRef", "Byte", "ByVal", "Call",
    "Case", "Catch", "CBool", "CByte", "CChar", "CDate", "CDbl", "CDec", "Char", "CInt", "Class", "CLng", "CObj",
    "Const", "Continue", "CSByte", "CShort", "CSng", "CStr", "CType", "CUInt", "CULng", "CUShort", "Date",
    "Decimal", "Declare", "Default", "Delegate", "Dim", "DirectCast", "Do", "Double", "Each", "Else", "ElseIf",
    "End", "EndIf", "Enum", "Erase", "Error", "Event", "Exit", "False", "Finally", "For", "Friend", "Function",
    "Get", "GetType", "GetXMLNamespace", "Global", "GoSub", "GoTo", "Handles", "If", "Implements", "Imports", "In",
    "Inherits", "Integer", "Interface", "Is", "IsNot", "Let", "Lib", "Like", "Long", "Loop", "Me", "Mod",
    "Module", "MustInherit", "MustOverride", "MyBase", "MyClass", "NameOf", "Namespace", "Narrowing", "New",
    "Next", "Not", "Nothing", "NotInheritable", "NotOverridable", "Object", "Of", "On", "Operator", "Option",
    "Optional", "Or", "OrElse", "Overloads", "Overridable", "Overrides", "ParamArray", "Partial",
    "Private", "Property", "Protected", "Public", "RaiseEvent", "ReadOnly", "ReDim", "RemoveHandler", "Resume",
    "Return", "SByte", "Select", "Set", "Shadows", "Shared", "Short", "Single", "Static", "Step", "Stop",
    "String", "Structure", "Sub", "SyncLock", "Then", "Throw", "To", "True", "Try", "TryCast", "TypeOf",
    "UInteger", "ULong", "UShort", "Using", "Variant", "Wend", "When", "While", "Widening", "With", "WithEvents",
    "WriteOnly", "Xor",
};

// Contextual (unreserved) keywords: names elsewhere.
const char *const kContextual[] = {
    "Aggregate", "Ansi", "Assembly", "Async", "Auto", "Await", "Binary", "By", "Compare", "Custom", "Distinct",
    "Equals", "Explicit", "From", "Group", "Infer", "Into", "IsFalse", "IsTrue", "Iterator", "Join", "Key", "Mid",
    "Off", "Order", "Out", "Preserve", "Skip", "Strict", "Take", "Text", "Unicode", "Until", "Where", "Yield",
    "Ascending", "Descending",
};

std::string Lower(std::string_view s) {
    std::string out(s);
    for (char &c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

const std::unordered_map<std::string, const char *> &ReservedMap() {
    static const auto *map = [] {
        auto *m = new std::unordered_map<std::string, const char *>();
        for (const char *k : kReserved) (*m)[Lower(k)] = k;
        return m;
    }();
    return *map;
}

const std::unordered_map<std::string, const char *> &AnyMap() {
    static const auto *map = [] {
        auto *m = new std::unordered_map<std::string, const char *>(ReservedMap());
        for (const char *k : kContextual) (*m)[Lower(k)] = k;
        return m;
    }();
    return *map;
}

bool IsIdentStart(unsigned char c) { return std::isalpha(c) || c == '_' || c >= 0x80; }
bool IsIdentChar(unsigned char c) { return std::isalnum(c) || c == '_' || c >= 0x80; }

}  // namespace

bool IEquals(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); i++) {
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

const char *ReservedKeyword(std::string_view word) {
    if (word.empty() || word.size() > 20) return nullptr;
    const auto &m = ReservedMap();
    const auto it = m.find(Lower(word));
    return it == m.end() ? nullptr : it->second;
}

const char *AnyKeyword(std::string_view word) {
    if (word.empty() || word.size() > 20) return nullptr;
    const auto &m = AnyMap();
    const auto it = m.find(Lower(word));
    return it == m.end() ? nullptr : it->second;
}

// --- Lexer ------------------------------------------------------------------------------

std::vector<Token> Lex(std::string_view s) {
    std::vector<Token> out;
    out.reserve(s.size() / 4 + 16);
    size_t i = 0;
    int line = 0;
    size_t line_start = 0;
    bool line_blank = true;  // only whitespace so far on this line
    const size_t n = s.size();
    auto push = [&](TokKind kind, size_t a, size_t b, int start_line, size_t start_line_begin) {
        Token t;
        t.kind = kind;
        t.text = s.substr(a, b - a);
        t.line = start_line;
        t.col = static_cast<int>(a - start_line_begin);
        t.end_line = line;
        out.push_back(t);
        line_blank = false;
    };
    auto to_eol = [&](size_t k) {
        while (k < n && s[k] != '\n' && s[k] != '\r') k++;
        return k;
    };
    while (i < n) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c == ' ' || c == '\t' || c == '\f' || c == '\v') {
            i++;
            continue;
        }
        if (c == 0xC2 && i + 1 < n && static_cast<unsigned char>(s[i + 1]) == 0xA0) {  // no-break space
            i += 2;
            continue;
        }
        if (c == '\r') {
            if (i + 1 < n && s[i + 1] == '\n') {
                i++;
                continue;
            }
            i++;
            continue;
        }
        if (c == '\n') {
            push(TokKind::Newline, i, i + 1, line, line_start);
            i++;
            line++;
            line_start = i;
            line_blank = true;
            continue;
        }
        const int start_line = line;
        const size_t start_begin = line_start;
        if (c == '#' && line_blank) {
            size_t k = i + 1;
            while (k < n && (s[k] == ' ' || s[k] == '\t')) k++;
            if (k < n && std::isalpha(static_cast<unsigned char>(s[k]))) {
                const size_t e = to_eol(i);
                push(TokKind::Directive, i, e, start_line, start_begin);
                i = e;
                continue;
            }
        }
        // Comments: ' and the typographic quotes U+2018 / U+2019.
        if (c == '\'' || (c == 0xE2 && i + 2 < n && static_cast<unsigned char>(s[i + 1]) == 0x80 &&
                          (static_cast<unsigned char>(s[i + 2]) == 0x98 || static_cast<unsigned char>(s[i + 2]) == 0x99))) {
            const size_t e = to_eol(i);
            push(TokKind::Comment, i, e, start_line, start_begin);
            i = e;
            continue;
        }
        if (c == '_' && (i + 1 >= n || !IsIdentChar(static_cast<unsigned char>(s[i + 1]))) &&
            (i == 0 || s[i - 1] == ' ' || s[i - 1] == '\t' || i == line_start)) {
            size_t k = i + 1;
            while (k < n && (s[k] == ' ' || s[k] == '\t')) k++;
            if (k >= n || s[k] == '\n' || s[k] == '\r' || s[k] == '\'') {
                const size_t e = to_eol(k);
                size_t end = e;
                while (end > i + 1 && (s[end - 1] == ' ' || s[end - 1] == '\t')) end--;
                push(TokKind::Continuation, i, end, start_line, start_begin);
                i = e;
                continue;
            }
        }
        if (IsIdentStart(c)) {
            size_t k = i + 1;
            while (k < n && IsIdentChar(static_cast<unsigned char>(s[k]))) k++;
            const std::string_view word = s.substr(i, k - i);
            if (IEquals(word, "rem") && (k >= n || s[k] == ' ' || s[k] == '\t' || s[k] == '\n' || s[k] == '\r')) {
                const size_t e = to_eol(i);
                push(TokKind::Comment, i, e, start_line, start_begin);
                i = e;
                continue;
            }
            if (k < n && (s[k] == '$' || s[k] == '%')) k++;  // type characters
            // After `.` / `?.` / `!` a keyword is a member name (`r.Next`, `x.Select`).
            const bool member = !out.empty() && out.back().kind == TokKind::Operator &&
                                (out.back().text == "." || out.back().text == "?." || out.back().text == "!");
            const char *canon = (k - i == word.size() && !member) ? ReservedKeyword(word) : nullptr;
            push(canon ? TokKind::Keyword : TokKind::Identifier, i, k, start_line, start_begin);
            out.back().canon = canon;
            i = k;
            continue;
        }
        if (c == '[') {
            size_t k = i + 1;
            if (k < n && IsIdentStart(static_cast<unsigned char>(s[k]))) {
                while (k < n && IsIdentChar(static_cast<unsigned char>(s[k]))) k++;
                if (k < n && s[k] == ']') {
                    push(TokKind::Identifier, i, k + 1, start_line, start_begin);
                    i = k + 1;
                    continue;
                }
            }
        }
        const bool dot_number = c == '.' && i + 1 < n && std::isdigit(static_cast<unsigned char>(s[i + 1])) &&
                                (out.empty() || (out.back().kind != TokKind::Identifier && out.back().text != ")"));
        if (std::isdigit(c) || dot_number) {
            size_t k = i;
            while (k < n && (std::isdigit(static_cast<unsigned char>(s[k])) || s[k] == '_')) k++;
            if (k < n && s[k] == '.' && k + 1 < n && std::isdigit(static_cast<unsigned char>(s[k + 1]))) {
                k++;
                while (k < n && (std::isdigit(static_cast<unsigned char>(s[k])) || s[k] == '_')) k++;
            }
            if (k < n && (s[k] == 'e' || s[k] == 'E')) {
                size_t m = k + 1;
                if (m < n && (s[m] == '+' || s[m] == '-')) m++;
                if (m < n && std::isdigit(static_cast<unsigned char>(s[m]))) {
                    while (m < n && std::isdigit(static_cast<unsigned char>(s[m]))) m++;
                    k = m;
                }
            }
            // Type suffixes: S US I UI L UL D F R, and the type characters % & @ ! #.
            auto suffix_ok = [&](std::string_view suf) {
                static const char *const kSuffixes[] = {"s", "us", "i", "ui", "l", "ul", "d", "f", "r"};
                for (const char *x : kSuffixes) {
                    if (IEquals(suf, x)) return true;
                }
                return false;
            };
            if (k + 1 < n && std::isalpha(static_cast<unsigned char>(s[k])) && std::isalpha(static_cast<unsigned char>(s[k + 1])) &&
                (k + 2 >= n || !IsIdentChar(static_cast<unsigned char>(s[k + 2]))) && suffix_ok(s.substr(k, 2))) {
                k += 2;
            } else if (k < n && std::isalpha(static_cast<unsigned char>(s[k])) &&
                       (k + 1 >= n || !IsIdentChar(static_cast<unsigned char>(s[k + 1]))) && suffix_ok(s.substr(k, 1))) {
                k += 1;
            } else if (k < n && (s[k] == '%' || s[k] == '@' || s[k] == '!' || s[k] == '#')) {
                k += 1;
            }
            push(TokKind::Number, i, k, start_line, start_begin);
            i = k;
            continue;
        }
        if (c == '&' && i + 2 < n) {
            const char b = static_cast<char>(std::tolower(static_cast<unsigned char>(s[i + 1])));
            auto digit_ok = [&](char d) {
                d = static_cast<char>(std::tolower(static_cast<unsigned char>(d)));
                if (b == 'h') return std::isxdigit(static_cast<unsigned char>(d)) != 0;
                if (b == 'o') return d >= '0' && d <= '7';
                return d == '0' || d == '1';
            };
            if ((b == 'h' || b == 'o' || b == 'b') && digit_ok(s[i + 2])) {
                size_t k = i + 2;
                while (k < n && (digit_ok(s[k]) || s[k] == '_')) k++;
                static const char *const kSuffixes[] = {"us", "ui", "ul", "s", "i", "l"};
                for (const char *x : kSuffixes) {
                    const size_t len = std::strlen(x);
                    if (k + len <= n && IEquals(s.substr(k, len), x) &&
                        (k + len >= n || !IsIdentChar(static_cast<unsigned char>(s[k + len])))) {
                        k += len;
                        break;
                    }
                }
                push(TokKind::Number, i, k, start_line, start_begin);
                i = k;
                continue;
            }
        }
        if (c == '"' || (c == '$' && i + 1 < n && s[i + 1] == '"')) {
            const bool interpolated = c == '$';
            size_t k = i + (interpolated ? 2 : 1);
            int depth = 0;  // inside an interpolation hole
            while (k < n) {
                const char d = s[k];
                if (d == '\n') {
                    line++;
                    line_start = k + 1;
                    k++;
                    continue;
                }
                if (depth == 0) {
                    if (d == '"') {
                        if (k + 1 < n && s[k + 1] == '"') {
                            k += 2;
                            continue;
                        }
                        k++;
                        break;
                    }
                    if (interpolated && d == '{') {
                        if (k + 1 < n && s[k + 1] == '{') {
                            k += 2;
                            continue;
                        }
                        depth = 1;
                    }
                    k++;
                } else {
                    if (d == '"') {
                        k++;
                        while (k < n && !(s[k] == '"' && !(k + 1 < n && s[k + 1] == '"'))) {
                            if (s[k] == '"') k++;
                            if (s[k] == '\n') {
                                line++;
                                line_start = k + 1;
                            }
                            k++;
                        }
                        if (k < n) k++;
                        continue;
                    }
                    if (d == '{') depth++;
                    if (d == '}') depth--;
                    k++;
                }
            }
            if (!interpolated && k < n && (s[k] == 'c' || s[k] == 'C') &&
                (k + 1 >= n || !IsIdentChar(static_cast<unsigned char>(s[k + 1])))) {
                k++;
            }
            push(TokKind::String, i, k, start_line, start_begin);
            i = k;
            continue;
        }
        if (c == '#') {
            // A date literal: #...# on one line, of date characters.
            size_t k = i + 1;
            bool date = false;
            while (k < n && s[k] != '\n' && s[k] != '\r') {
                if (s[k] == '#') {
                    date = k > i + 1;
                    break;
                }
                const unsigned char d = static_cast<unsigned char>(s[k]);
                if (!(std::isalnum(d) || d == '/' || d == '-' || d == ':' || d == ' ' || d == '.')) break;
                k++;
            }
            if (date) {
                push(TokKind::String, i, k + 1, start_line, start_begin);
                i = k + 1;
                continue;
            }
        }
        static const char *const kOps3[] = {"<<=", ">>="};
        static const char *const kOps2[] = {"<>", "<=", ">=", "<<", ">>", ":=", "+=", "-=", "*=", "/=", "\\=", "^=", "&=", "?."};
        size_t len = 1;
        for (const char *op : kOps3) {
            if (s.compare(i, 3, op) == 0) len = 3;
        }
        if (len == 1) {
            for (const char *op : kOps2) {
                if (s.compare(i, 2, op) == 0) len = 2;
            }
        }
        if (len == 1 && c >= 0x80) {  // a stray non-ASCII character: keep the whole UTF-8 sequence together
            while (i + len < n && (static_cast<unsigned char>(s[i + len]) & 0xC0) == 0x80) len++;
        }
        push(TokKind::Operator, i, i + len, start_line, start_begin);
        i += len;
    }
    return out;
}

// --- Formatter --------------------------------------------------------------------------

namespace {

enum class Block {
    Namespace, Module, Class, Structure, Interface, Enum, Sub, Function, Operator, Property, Accessor, Event,
    If, Select, Case, For, While, Do, Try, Using, With, SyncLock, LambdaSub, LambdaFunction,
};

struct OpenBracket {
    char ch;
    int line;
};

// A statement's continuation state: where it started and its open brackets.
struct StmtState {
    bool active = false;
    int base = 0;  // the statement's indent
    std::vector<OpenBracket> brackets;
    bool in_query = false;
    bool in_attribute = false;
    int attr_parens = 0;
};

struct Frame {
    Block kind;
    int opener_indent = 0;
    int body_indent = 0;
    StmtState saved;  // lambdas: the statement they interrupt
};

bool Is(const Token &t, const char *canon) { return t.kind == TokKind::Keyword && t.canon && std::strcmp(t.canon, canon) == 0; }
bool IsWord(const Token &t, const char *word) {
    return (t.kind == TokKind::Identifier || t.kind == TokKind::Keyword) && IEquals(t.text, word);
}
bool IsOp(const Token &t, const char *op) { return t.kind == TokKind::Operator && t.text == op; }

bool IsModifier(const Token &t) {
    static const char *const kMods[] = {"Public", "Private", "Protected", "Friend", "Shared", "Shadows", "Overloads",
                                        "Overrides", "Overridable", "NotOverridable", "MustInherit", "NotInheritable",
                                        "MustOverride", "Partial", "ReadOnly", "WriteOnly", "WithEvents", "Widening",
                                        "Narrowing", "Default", "Static"};
    if (t.kind == TokKind::Keyword) {
        for (const char *m : kMods) {
            if (std::strcmp(t.canon, m) == 0) return true;
        }
        return false;
    }
    return IsWord(t, "Async") || IsWord(t, "Iterator");
}

bool IsPrimitive(const Token &t) {
    static const char *const kTypes[] = {"Boolean", "Byte", "Char", "Date", "Decimal", "Double", "Integer", "Long",
                                         "Object", "SByte", "Short", "Single", "String", "UInteger", "ULong", "UShort"};
    if (t.kind != TokKind::Keyword) return false;
    for (const char *k : kTypes) {
        if (std::strcmp(t.canon, k) == 0) return true;
    }
    return false;
}

// Tokens after which an expression may continue as an operand (so `-` is binary, `<` is a comparison).
bool IsOperand(const Token *t) {
    if (!t) return false;
    switch (t->kind) {
    case TokKind::Identifier:
    case TokKind::Number:
    case TokKind::String:
        return true;
    case TokKind::Keyword:
        return Is(*t, "Me") || Is(*t, "MyBase") || Is(*t, "MyClass") || Is(*t, "Nothing") || Is(*t, "True") ||
               Is(*t, "False") || Is(*t, "Global") || IsPrimitive(*t);
    case TokKind::Operator:
        return t->text == ")" || t->text == "}" || t->text == "?";
    default:
        return false;
    }
}

// Does a `<` start an attribute (`<Flags>`, `(<Out> x`, `As <A> T`) rather than compare?
bool AttributeStart(const Token *prev, const Token *next) {
    if (!next || !(next->kind == TokKind::Identifier || (next->kind == TokKind::Keyword && Is(*next, "Global")))) return false;
    return !prev || IsOp(*prev, "(") || IsOp(*prev, ",") || IsOp(*prev, ">") || Is(*prev, "As");
}

bool IsBinaryOperatorText(std::string_view op) {
    static const char *const kOps[] = {"=", "<>", "<", ">", "<=", ">=", "+", "-", "*", "/", "\\", "^", "&", "<<", ">>",
                                       "+=", "-=", "*=", "/=", "\\=", "^=", "&=", "<<=", ">>="};
    for (const char *o : kOps) {
        if (op == o) return true;
    }
    return false;
}

// A token at the end of a line after which the statement continues on the next (implicit continuation).
bool ContinuesAfter(const Token &t, bool in_attribute) {
    if (t.kind == TokKind::Operator) {
        if (t.text == "," || t.text == "(" || t.text == "{" || t.text == ":=" || t.text == ".") return true;
        if (t.text == ">" && in_attribute) return false;
        return IsBinaryOperatorText(t.text);
    }
    if (t.kind == TokKind::Keyword) {
        static const char *const kWords[] = {"And", "AndAlso", "Or", "OrElse", "Xor", "Mod", "Like", "Is", "IsNot",
                                             "Not", "AddressOf", "In", "To", "Step", "Of"};
        for (const char *w : kWords) {
            if (std::strcmp(t.canon, w) == 0) return true;
        }
    }
    return false;
}

bool IsQueryKeyword(const Token &t) {
    static const char *const kWords[] = {"Where", "Select", "Order", "Group", "Join", "Let", "Take", "Skip",
                                         "Distinct", "Into", "From", "Aggregate"};
    for (const char *w : kWords) {
        if (IsWord(t, w)) return true;
    }
    return false;
}

class Formatter {
public:
    Formatter(std::string_view src, const Options &opts) : src_(src), opts_(opts) {}

    Result Run() {
        Result r;
        toks_ = Lex(src_);
        // Physical lines and the tokens starting on each.
        line_count_ = 1;
        for (char c : src_) {
            if (c == '\n') line_count_++;
        }
        line_toks_.assign(static_cast<size_t>(line_count_), {});
        inside_token_.assign(static_cast<size_t>(line_count_), false);
        for (size_t k = 0; k < toks_.size(); k++) {
            const Token &t = toks_[k];
            if (t.kind == TokKind::Newline) continue;
            line_toks_[static_cast<size_t>(t.line)].push_back(static_cast<int>(k));
            for (int l = t.line + 1; l <= t.end_line && l < line_count_; l++) inside_token_[static_cast<size_t>(l)] = true;
        }
        ComputeCommaGroups();
        crlf_ = src_.find("\r\n") != std::string_view::npos;
        // Original physical lines (for verbatim copies).
        std::vector<std::string_view> &raw = raw_;
        size_t start = 0;
        for (size_t i = 0; i <= src_.size(); i++) {
            if (i == src_.size() || src_[i] == '\n') {
                std::string_view l = src_.substr(start, i - start);
                if (!l.empty() && l.back() == '\r') l.remove_suffix(1);
                raw.push_back(l);
                start = i + 1;
            }
        }
        std::string out;
        out.reserve(src_.size() + src_.size() / 8);
        for (int line = 0; line < line_count_; line++) {
            std::string text;
            if (inside_token_[static_cast<size_t>(line)]) {
                text = std::string(raw[static_cast<size_t>(line)]);
                // The statement goes on after the string ends: keep tracking its brackets.
                for (int k : line_toks_[static_cast<size_t>(line)]) Track(toks_[static_cast<size_t>(k)], line);
                FinishLine(line);
            } else if (!FormatLine(line, &text, &r)) {
                r.ok = false;
                r.text = std::string(src_);
                return r;
            }
            out += text;
            if (line + 1 < line_count_) out += crlf_ ? "\r\n" : "\n";
        }
        // The output must lex to the same tokens.
        if (!SameTokens(out, &r)) {
            r.ok = false;
            r.text = std::string(src_);
            return r;
        }
        r.ok = true;
        r.text = std::move(out);
        return r;
    }

private:
    std::string_view src_;
    Options opts_;
    std::vector<Token> toks_;
    int line_count_ = 0;
    std::vector<std::vector<int>> line_toks_;
    std::vector<bool> inside_token_;
    std::vector<bool> commas_only_;  // per token: a `,` whose parentheses hold only commas
    bool crlf_ = false;
    std::vector<std::string_view> raw_;
    std::vector<Frame> stack_;
    StmtState stmt_;
    bool next_starts_lambda_body_ = false;
    const Token *last_sig_ = nullptr;  // the previous line's last significant token

    const Token &T(int k) const { return toks_[static_cast<size_t>(k)]; }

    void ComputeCommaGroups() {
        commas_only_.assign(toks_.size(), false);
        std::vector<int> opens;
        for (size_t k = 0; k < toks_.size(); k++) {
            const Token &t = toks_[k];
            if (t.kind != TokKind::Operator) continue;
            if (t.text == "(") {
                opens.push_back(static_cast<int>(k));
            } else if (t.text == ")" && !opens.empty()) {
                const size_t o = static_cast<size_t>(opens.back());
                opens.pop_back();
                bool only = true;
                for (size_t m = o + 1; m < k; m++) {
                    if (toks_[m].kind == TokKind::Newline || toks_[m].kind == TokKind::Continuation) continue;
                    if (!(toks_[m].kind == TokKind::Operator && toks_[m].text == ",")) {
                        only = false;
                        break;
                    }
                }
                if (only) {
                    for (size_t m = o + 1; m < k; m++) commas_only_[m] = true;
                }
            }
        }
    }

    int CurrentIndent() const { return stack_.empty() ? 0 : stack_.back().body_indent; }

    bool InInterface() const {
        for (size_t i = stack_.size(); i-- > 0;) {
            const Block b = stack_[i].kind;
            if (b == Block::Interface) return true;
            if (b == Block::Class || b == Block::Structure || b == Block::Module || b == Block::Namespace) return false;
        }
        return false;
    }

    /** @brief The significant tokens of a line (no comment, continuation or directive). */
    std::vector<int> Significant(int line) const {
        std::vector<int> v;
        for (int k : line_toks_[static_cast<size_t>(line)]) {
            const TokKind kind = T(k).kind;
            if (kind == TokKind::Comment || kind == TokKind::Continuation || kind == TokKind::Directive) continue;
            v.push_back(k);
        }
        return v;
    }

    /** @brief Index into `sig` of the first token after leading attribute blocks and modifiers. */
    size_t SkipAttributesAndModifiers(const std::vector<int> &sig, size_t i, bool *must_override, bool *any_modifier) const {
        while (i < sig.size() && IsOp(T(sig[i]), "<")) {
            int depth = 0;
            size_t j = i;
            for (; j < sig.size(); j++) {
                const Token &t = T(sig[j]);
                if (IsOp(t, "(")) depth++;
                if (IsOp(t, ")")) depth--;
                if (depth == 0 && IsOp(t, ">")) break;
            }
            if (j >= sig.size()) return i;
            i = j + 1;
        }
        while (i < sig.size() && IsModifier(T(sig[i]))) {
            if (any_modifier) *any_modifier = true;
            if (must_override && Is(T(sig[i]), "MustOverride")) *must_override = true;
            i++;
        }
        return i;
    }

    /** @brief The first keyword of the next statement line after `line` (after attributes/modifiers). */
    const Token *NextStatementHead(int line) const {
        for (int l = line + 1; l < line_count_; l++) {
            if (inside_token_[static_cast<size_t>(l)]) continue;
            const std::vector<int> sig = Significant(l);
            if (sig.empty()) continue;
            size_t i = SkipAttributesAndModifiers(sig, 0, nullptr, nullptr);
            if (i >= sig.size()) continue;  // an attribute-only line
            return &T(sig[i]);
        }
        return nullptr;
    }

    void Push(Block kind, int opener_indent) {
        Frame f;
        f.kind = kind;
        f.opener_indent = opener_indent;
        f.body_indent = opener_indent + opts_.indent;
        stack_.push_back(f);
    }

    /** @brief Pops the innermost frame of one of `kinds` (and anything above it); false when there is none. */
    bool PopTo(std::initializer_list<Block> kinds, int *opener_indent) {
        for (size_t i = stack_.size(); i-- > 0;) {
            for (Block k : kinds) {
                if (stack_[i].kind == k) {
                    *opener_indent = stack_[i].opener_indent;
                    if (k == Block::LambdaSub || k == Block::LambdaFunction) {
                        StmtState saved = stack_[i].saved;
                        stack_.resize(i);
                        stmt_ = saved;
                    } else {
                        stack_.resize(i);
                    }
                    return true;
                }
            }
            // Never close past a lambda or a type for a statement-level block.
            const Block b = stack_[i].kind;
            if (b == Block::LambdaSub || b == Block::LambdaFunction) return false;
        }
        return false;
    }

    // Updates the statement's bracket/attribute state with one token.
    void Track(const Token &t, int line) {
        if (t.kind != TokKind::Operator) return;
        if (t.text == "(" || t.text == "{") {
            stmt_.brackets.push_back({t.text[0], line});
            if (stmt_.in_attribute) stmt_.attr_parens++;
        } else if (t.text == ")" || t.text == "}") {
            if (!stmt_.brackets.empty()) stmt_.brackets.pop_back();
            if (stmt_.in_attribute && stmt_.attr_parens > 0) stmt_.attr_parens--;
        }
    }

    int ContinuationIndent(int line, const std::vector<int> &sig) const {
        // Brackets open at the start of the line, minus those the line closes first.
        std::vector<OpenBracket> open = stmt_.brackets;
        for (int k : sig) {
            const Token &t = T(k);
            if ((IsOp(t, ")") || IsOp(t, "}")) && !open.empty()) {
                open.pop_back();
            } else {
                break;
            }
        }
        std::vector<int> lines;
        for (const OpenBracket &b : open) {
            if (b.line < line && (lines.empty() || lines.back() != b.line)) lines.push_back(b.line);
        }
        int levels = static_cast<int>(lines.size());
        const bool starts_with_closer = !sig.empty() && (IsOp(T(sig[0]), ")") || IsOp(T(sig[0]), "}"));
        if (levels == 0 && !starts_with_closer) levels = 1;
        return stmt_.base + levels * opts_.indent;
    }

    // Whether the line's last significant token is the `>` closing an attribute.
    bool EndsWithAttribute(const std::vector<int> &sig) const {
        bool attribute = false;
        int parens = 0;
        bool closed_last = false;
        const Token *prev = nullptr;
        for (size_t i = 0; i < sig.size(); i++) {
            const Token &t = T(sig[i]);
            closed_last = false;
            if (!attribute && IsOp(t, "<") && AttributeStart(prev, i + 1 < sig.size() ? &T(sig[i + 1]) : nullptr)) {
                attribute = true;
                parens = 0;
            } else if (attribute) {
                if (IsOp(t, "(")) parens++;
                if (IsOp(t, ")")) parens--;
                if (IsOp(t, ">") && parens <= 0) {
                    attribute = false;
                    closed_last = true;
                }
            }
            prev = &t;
        }
        return closed_last;
    }

    // Decides whether the statement goes on after `line`.
    void FinishLine(int line) {
        if (!stmt_.active) return;
        const std::vector<int> sig = Significant(line);
        bool explicit_cont = false;
        for (int k : line_toks_[static_cast<size_t>(line)]) {
            if (T(k).kind == TokKind::Continuation) explicit_cont = true;
        }
        for (size_t i = 0; i + 1 < sig.size(); i++) {
            const Token &t = T(sig[i]);
            if ((IsWord(t, "From") || IsWord(t, "Aggregate")) && T(sig[i + 1]).kind == TokKind::Identifier) {
                stmt_.in_query = true;
            }
        }
        const Token *last = sig.empty() ? nullptr : &T(sig.back());
        bool cont = explicit_cont || !stmt_.brackets.empty();
        if (!cont && last && !(IsOp(*last, ">") && EndsWithAttribute(sig))) cont = ContinuesAfter(*last, false);
        if (!cont && stmt_.in_query) {
            for (int l = line + 1; l < line_count_; l++) {
                const std::vector<int> next = Significant(l);
                if (next.empty()) continue;
                const Token &head = T(next[0]);
                cont = IsQueryKeyword(head) && !(Is(head, "Select") && next.size() > 1 && Is(T(next[1]), "Case"));
                break;
            }
        }
        if (!cont) stmt_ = StmtState();
    }

    // Is the line's tail a multi-line lambda header: `Sub(...)` / `Function(...) [As T]` ending the line
    // inside an expression (not a declaration at the statement's start)? Returns the lambda kind.
    bool LambdaHeader(const std::vector<int> &sig, bool statement_start, Block *kind) const {
        for (size_t i = sig.size(); i-- > 0;) {
            const Token &t = T(sig[i]);
            if (!(Is(t, "Sub") || Is(t, "Function"))) continue;
            if (i > 0 && (Is(T(sig[i - 1]), "End") || Is(T(sig[i - 1]), "Exit") || Is(T(sig[i - 1]), "Declare") ||
                          Is(T(sig[i - 1]), "Delegate"))) {
                return false;
            }
            if (statement_start) {
                // A declaration: only attributes and modifiers before it.
                bool decl = true;
                int angle = 0;
                for (size_t j = 0; j < i; j++) {
                    const Token &p = T(sig[j]);
                    if (IsOp(p, "<")) angle++;
                    if (IsOp(p, ">")) angle--;
                    if (angle == 0 && !IsModifier(p) && !IsOp(p, ">")) {
                        decl = false;
                        break;
                    }
                }
                if (decl) return false;
            }
            // `(params)` balanced, then optional `As Type...`, then the end of the line.
            size_t j = i + 1;
            if (j >= sig.size() || !IsOp(T(sig[j]), "(")) return false;
            int depth = 0;
            for (; j < sig.size(); j++) {
                if (IsOp(T(sig[j]), "(")) depth++;
                if (IsOp(T(sig[j]), ")") && --depth == 0) break;
            }
            if (j >= sig.size()) return false;
            j++;
            if (j < sig.size()) {
                if (!Is(T(sig[j]), "As") || Is(t, "Sub")) return false;
                for (size_t m = j + 1; m < sig.size(); m++) {
                    const Token &p = T(sig[m]);
                    if (p.kind == TokKind::Identifier || p.kind == TokKind::Keyword || IsOp(p, ".") || IsOp(p, "(") ||
                        IsOp(p, ")") || IsOp(p, "?") || IsOp(p, ",")) {
                        continue;
                    }
                    return false;
                }
            }
            *kind = Is(t, "Sub") ? Block::LambdaSub : Block::LambdaFunction;
            return true;
        }
        return false;
    }

    // --- One line ---------------------------------------------------------------------

    bool FormatLine(int line, std::string *text, Result *r) {
        const std::vector<int> &all = line_toks_[static_cast<size_t>(line)];
        if (all.empty()) {
            text->clear();
            return true;
        }
        const std::vector<int> sig = Significant(line);
        // A directive line: left as written (trailing blanks dropped).
        if (T(all[0]).kind == TokKind::Directive) {
            std::string_view raw = RawLine(line);
            while (!raw.empty() && (raw.back() == ' ' || raw.back() == '\t')) raw.remove_suffix(1);
            *text = std::string(raw);
            return true;
        }
        int indent = 0;
        if (sig.empty()) {
            // A comment-only line: at the statement's continuation indent inside one, else the block's.
            indent = stmt_.active ? ContinuationIndent(line, sig) : CurrentIndent();
            *text = std::string(static_cast<size_t>(indent), ' ') + Render(all, 0, line);
            return true;
        }
        size_t rest = 0;  // tokens from here on continue the (outer) statement
        bool statement_start = false;
        const Token *before = stmt_.active && !next_starts_lambda_body_ ? last_sig_ : nullptr;
        if (stmt_.active && !next_starts_lambda_body_) {
            // A continuation line, unless it closes the lambda the statement opened.
            indent = ContinuationIndent(line, sig);
        } else {
            next_starts_lambda_body_ = false;
            statement_start = true;
            indent = StatementStart(line, sig, &rest, r);
            if (rest > 0) statement_start = false;
            if (indent < 0) return false;
        }
        // XML literals are not supported: refuse rather than mangle them.
        for (size_t i = 0; i < sig.size(); i++) {
            const Token &t = T(sig[i]);
            if (IsOp(t, "<") && i + 1 < sig.size() && T(sig[i + 1]).kind == TokKind::Identifier && i > 0 &&
                !IsOperand(&T(sig[i - 1])) && !AttributeStart(&T(sig[i - 1]), &T(sig[i + 1])) &&
                (RawLine(line).find("</") != std::string_view::npos || RawLine(line).find("/>") != std::string_view::npos)) {
                r->error = "XML literals are not supported by the formatter";
                r->error_line = line + 1;
                return false;
            }
        }
        for (size_t i = 0; i < sig.size(); i++) {
            if (i < rest) continue;
            Track(T(sig[i]), line);
        }
        // A multi-line lambda opening at the end of this line.
        Block lambda;
        if (stmt_.active && LambdaHeader(sig, statement_start, &lambda)) {
            Frame f;
            f.kind = lambda;
            f.opener_indent = indent;
            f.body_indent = indent + opts_.indent;
            f.saved = stmt_;
            stack_.push_back(f);
            stmt_ = StmtState();
            next_starts_lambda_body_ = true;
        } else {
            FinishLine(line);
        }
        *text = std::string(static_cast<size_t>(indent), ' ') + Render(all, 0, line, before);
        last_sig_ = &T(sig.back());
        return true;
    }

    std::string_view RawLine(int line) const { return raw_[static_cast<size_t>(line)]; }

    // A line starting a statement: its indent from the block structure, which it updates. `rest` is set
    // past an `End Sub` / `End Function` that closes a lambda (the rest continues the outer statement).
    // Statements after a `:` on the line update the blocks too (`For Each b In xs : F(b) : Next`), but
    // the line's indent is the first one's. A single-line `If ... Then a : b` holds no blocks, so the
    // statements after it are not looked at.
    int StatementStart(int line, const std::vector<int> &sig, size_t *rest, Result *r) {
        std::vector<std::vector<int>> parts(1);
        int depth = 0;
        for (int k : sig) {
            const Token &t = T(k);
            if (IsOp(t, "(") || IsOp(t, "{")) depth++;
            if ((IsOp(t, ")") || IsOp(t, "}")) && depth > 0) depth--;
            if (depth == 0 && IsOp(t, ":") && !parts.back().empty()) {
                parts.emplace_back();
                continue;
            }
            parts.back().push_back(k);
        }
        if (parts.size() == 1 || parts[0].empty()) return StatementStartOne(line, sig, rest, r);
        const int indent = StatementStartOne(line, parts[0], rest, r);
        if (*rest > 0 || indent < 0) return indent;
        for (size_t p = 0; p < parts.size(); p++) {
            const std::vector<int> &part = parts[p];
            if (part.empty()) continue;
            if (Is(T(part[0]), "If")) break;
            if (p == 0) continue;
            const StmtState keep = stmt_;
            size_t ignored = 0;
            if (StatementStartOne(line, part, &ignored, r) < 0) return -1;
            stmt_ = keep;  // the line's statement state is the first part's
        }
        return indent;
    }

    int StatementStartOne(int line, const std::vector<int> &sig, size_t *rest, Result *r) {
        (void)r;
        const Token &first = T(sig[0]);
        const Token *second = sig.size() > 1 ? &T(sig[1]) : nullptr;
        int indent = CurrentIndent();
        int opener = 0;
        auto begin_stmt = [&](int at) {
            stmt_ = StmtState();
            stmt_.active = true;
            stmt_.base = at;
        };
        // Closers.
        if (Is(first, "End") && second && second->kind == TokKind::Keyword) {
            const char *w = second->canon;
            bool closed = false;
            auto close = [&](std::initializer_list<Block> kinds) { closed = PopTo(kinds, &opener); };
            if (!std::strcmp(w, "Sub")) {
                // A lambda's End Sub resumes its statement.
                if (!stack_.empty() && stack_.back().kind == Block::LambdaSub) {
                    PopTo({Block::LambdaSub}, &opener);
                    *rest = 2;
                    return opener;
                }
                close({Block::Sub});
            } else if (!std::strcmp(w, "Function")) {
                if (!stack_.empty() && stack_.back().kind == Block::LambdaFunction) {
                    PopTo({Block::LambdaFunction}, &opener);
                    *rest = 2;
                    return opener;
                }
                close({Block::Function});
            } else if (!std::strcmp(w, "Namespace")) close({Block::Namespace});
            else if (!std::strcmp(w, "Module")) close({Block::Module});
            else if (!std::strcmp(w, "Class")) close({Block::Class});
            else if (!std::strcmp(w, "Structure")) close({Block::Structure});
            else if (!std::strcmp(w, "Interface")) close({Block::Interface});
            else if (!std::strcmp(w, "Enum")) close({Block::Enum});
            else if (!std::strcmp(w, "Operator")) close({Block::Operator});
            else if (!std::strcmp(w, "Property")) close({Block::Property});
            else if (!std::strcmp(w, "Get") || !std::strcmp(w, "Set") || !std::strcmp(w, "AddHandler") ||
                     !std::strcmp(w, "RemoveHandler") || !std::strcmp(w, "RaiseEvent")) close({Block::Accessor});
            else if (!std::strcmp(w, "Event")) close({Block::Event});
            else if (!std::strcmp(w, "If")) close({Block::If});
            else if (!std::strcmp(w, "Select")) close({Block::Select});
            else if (!std::strcmp(w, "Try")) close({Block::Try});
            else if (!std::strcmp(w, "While")) close({Block::While});
            else if (!std::strcmp(w, "Using")) close({Block::Using});
            else if (!std::strcmp(w, "With")) close({Block::With});
            else if (!std::strcmp(w, "SyncLock")) close({Block::SyncLock});
            if (closed) indent = opener;
            begin_stmt(indent);
            return indent;
        }
        if (Is(first, "Next")) {
            // `Next i, j` closes two loops.
            int count = 1;
            for (size_t i = 1; i < sig.size(); i++) {
                if (IsOp(T(sig[i]), ",")) count++;
            }
            for (int c = 0; c < count; c++) {
                if (PopTo({Block::For}, &opener)) indent = opener;
            }
            begin_stmt(indent);
            return indent;
        }
        if (Is(first, "Loop")) {
            if (PopTo({Block::Do}, &opener)) indent = opener;
            begin_stmt(indent);
            return indent;
        }
        if (IsWord(first, "Wend")) {
            if (PopTo({Block::While}, &opener)) indent = opener;
            begin_stmt(indent);
            return indent;
        }
        // Middles: Else / ElseIf / Catch / Finally / Case.
        if (Is(first, "Else") || Is(first, "ElseIf")) {
            if (!stack_.empty() && stack_.back().kind == Block::If) indent = stack_.back().opener_indent;
            begin_stmt(indent);
            return indent;
        }
        if (Is(first, "Catch") || Is(first, "Finally")) {
            if (!stack_.empty() && stack_.back().kind == Block::Try) indent = stack_.back().opener_indent;
            begin_stmt(indent);
            return indent;
        }
        if (Is(first, "Case")) {
            if (!stack_.empty() && stack_.back().kind == Block::Case) {
                indent = stack_.back().opener_indent;
                stack_.pop_back();
                Push(Block::Case, indent);
            } else if (!stack_.empty() && stack_.back().kind == Block::Select) {
                indent = stack_.back().body_indent;
                Push(Block::Case, indent);
            }
            begin_stmt(indent);
            return indent;
        }
        if (Is(first, "End") && (!second || IsOp(*second, ":"))) {
            begin_stmt(indent);  // the End statement
            return indent;
        }
        // Openers.
        begin_stmt(indent);
        bool must_override = false, any_modifier = false;
        const size_t h = SkipAttributesAndModifiers(sig, 0, &must_override, &any_modifier);
        if (h >= sig.size()) return indent;  // attributes only
        const Token &head = T(sig[h]);
        const Token *after = h + 1 < sig.size() ? &T(sig[h + 1]) : nullptr;
        auto open = [&](Block b) { Push(b, indent); };
        if (Is(head, "Namespace")) open(Block::Namespace);
        else if (Is(head, "Module")) open(Block::Module);
        else if (Is(head, "Class")) open(Block::Class);
        else if (Is(head, "Structure")) open(Block::Structure);
        else if (Is(head, "Interface")) open(Block::Interface);
        else if (Is(head, "Enum")) open(Block::Enum);
        else if (Is(head, "Sub") || Is(head, "Function")) {
            if (!must_override && !InInterface()) open(Is(head, "Sub") ? Block::Sub : Block::Function);
        } else if (Is(head, "Operator")) {
            open(Block::Operator);
        } else if (Is(head, "Property")) {
            const Token *next = NextStatementHead(line);
            if (!must_override && !InInterface() && next && (Is(*next, "Get") || Is(*next, "Set"))) open(Block::Property);
        } else if (IsWord(head, "Custom") && after && Is(*after, "Event")) {
            open(Block::Event);
        } else if ((Is(head, "Get") || Is(head, "Set")) && !stack_.empty() && stack_.back().kind == Block::Property) {
            open(Block::Accessor);
        } else if ((Is(head, "AddHandler") || Is(head, "RemoveHandler") || Is(head, "RaiseEvent")) && !stack_.empty() &&
                   stack_.back().kind == Block::Event) {
            open(Block::Accessor);
        } else if (h == 0 && !any_modifier) {
            if (Is(head, "If")) {
                // A block If: no Then, or Then ends the line.
                size_t then = std::string::npos;
                int depth = 0;
                for (size_t i = 1; i < sig.size(); i++) {
                    const Token &t = T(sig[i]);
                    if (IsOp(t, "(") || IsOp(t, "{")) depth++;
                    if (IsOp(t, ")") || IsOp(t, "}")) depth--;
                    if (depth == 0 && Is(t, "Then")) {
                        then = i;
                        break;
                    }
                }
                if (then == std::string::npos || then + 1 == sig.size()) open(Block::If);
            } else if (Is(head, "Select")) {
                open(Block::Select);
            } else if (Is(head, "For")) {
                open(Block::For);
            } else if (Is(head, "While")) {
                open(Block::While);
            } else if (Is(head, "Do")) {
                open(Block::Do);
            } else if (Is(head, "Try")) {
                open(Block::Try);
            } else if (Is(head, "Using")) {
                open(Block::Using);
            } else if (Is(head, "With")) {
                open(Block::With);
            } else if (Is(head, "SyncLock")) {
                open(Block::SyncLock);
            }
        }
        return indent;
    }

    // --- Spacing -------------------------------------------------------------------------

    // Renders the line's tokens from `from` with VB spacing; keyword casing canonical.
    std::string Render(const std::vector<int> &all, size_t from, int line, const Token *before = nullptr) {
        std::string out;
        const Token *prev = nullptr;
        const Token *prev2 = nullptr;
        bool attribute = false;  // inside <...> of an attribute
        int attr_parens = 0;
        for (size_t i = from; i < all.size(); i++) {
            const Token &t = T(all[i]);
            const Token *next = i + 1 < all.size() ? &T(all[i + 1]) : nullptr;
            std::string piece = Spelling(t, prev, prev2, next, i, all);
            if (t.kind == TokKind::String && t.end_line > t.line) {
                // Only this line's part of a multi-line string.
                const size_t nl = t.text.find('\n');
                piece = std::string(t.text.substr(0, nl));
                if (!piece.empty() && piece.back() == '\r') piece.pop_back();
            }
            if (prev) {
                out += Space(*prev, t, prev2, next, attribute, all, i);
            }
            // Attribute brackets.
            if (!attribute && IsOp(t, "<") && AttributeStart(prev, next)) {
                attribute = true;
                attr_parens = 0;
            } else if (attribute) {
                if (IsOp(t, "(")) attr_parens++;
                if (IsOp(t, ")")) attr_parens--;
                if (IsOp(t, ">") && attr_parens <= 0) attribute = false;
            }
            out += piece;
            prev2 = prev ? prev : before;
            prev = &t;
        }
        (void)line;
        while (!out.empty() && (out.back() == ' ' || out.back() == '\t')) out.pop_back();
        return out;
    }

    // A token's spelling: canonical case for keywords (not as member names), contextual keywords in place.
    std::string Spelling(const Token &t, const Token *prev, const Token *prev2, const Token *next, size_t i,
                         const std::vector<int> &all) const {
        (void)prev2;
        (void)i;
        (void)all;
        const bool member = prev && (IsOp(*prev, ".") || IsOp(*prev, "?.") || IsOp(*prev, "!"));
        if (t.kind == TokKind::Keyword) return member ? std::string(t.text) : std::string(t.canon);
        if (t.kind != TokKind::Identifier || member) return std::string(t.text);
        const char *canon = AnyKeyword(t.text);
        if (!canon) return std::string(t.text);
        auto keep = [&] { return std::string(t.text); };
        auto is_ = [&](const char *w) { return IEquals(t.text, w); };
        // Option Strict / Explicit / Infer / Compare [On | Off | Binary | Text].
        if (prev && Is(*prev, "Option") && (is_("Strict") || is_("Explicit") || is_("Infer") || is_("Compare"))) {
            return canon;
        }
        if (prev && (IsWord(*prev, "Strict") || IsWord(*prev, "Explicit") || IsWord(*prev, "Infer") ||
                     IsWord(*prev, "Compare")) &&
            prev2 && Is(*prev2, "Option") && (is_("Off") || is_("Binary") || is_("Text"))) {
            return canon;
        }
        if ((is_("Async") || is_("Iterator")) && next && (Is(*next, "Sub") || Is(*next, "Function") || IsModifier(*next))) {
            return canon;
        }
        if (is_("Custom") && next && Is(*next, "Event")) return canon;
        if (is_("Preserve") && prev && Is(*prev, "ReDim")) return canon;
        if (is_("Until") && prev && (Is(*prev, "Do") || Is(*prev, "Loop"))) return canon;
        if ((is_("Ansi") || is_("Unicode") || is_("Auto")) && prev && Is(*prev, "Declare")) return canon;
        if (is_("Key") && next && IsOp(*next, ".") && prev && (IsOp(*prev, "{") || IsOp(*prev, ","))) return canon;
        if (is_("From") && next && IsOp(*next, "{") && prev && (IsOperand(prev))) return canon;
        if (is_("Await") && next && !IsOperand(prev) &&
            (next->kind == TokKind::Identifier || IsOp(*next, "(") ||
             (next->kind == TokKind::Keyword && (Is(*next, "Me") || Is(*next, "MyBase") || Is(*next, "New") ||
                                                 Is(*next, "Global") || IsPrimitive(*next))))) {
            return canon;
        }
        if (is_("Yield") && !prev && next && !IsOp(*next, "=") && !IsOp(*next, ".") && !IsOp(*next, "(")) return canon;
        return keep();
    }

    bool IsStatementIf(const Token *if_tok, const Token *before) const {
        (void)if_tok;
        return !before || Is(*before, "Else") || Is(*before, "Then") || IsOp(*before, ":");
    }

    std::string Space(const Token &p, const Token &c, const Token *p2, const Token *next, bool attribute,
                      const std::vector<int> &all, size_t i) const {
        (void)next;
        // Comments keep their gap (alignment), at least one space; ` _` gets one.
        if (c.kind == TokKind::Comment) {
            int gap = 1;
            if (p.end_line == p.line && p.line == c.line) gap = std::max(1, c.col - (p.col + static_cast<int>(p.text.size())));
            if (p.end_line != p.line) gap = 1;
            return std::string(static_cast<size_t>(gap), ' ');
        }
        if (c.kind == TokKind::Continuation) return " ";
        const bool p_op = p.kind == TokKind::Operator;
        const bool c_op = c.kind == TokKind::Operator;
        // Attributes: <Name(args)>, <Assembly: X>.
        if (attribute) {
            if (IsOp(p, "<")) return "";
            if (IsOp(c, ">")) return "";
            if (IsOp(c, ":")) return "";
        }
        if (Is(p, "Of") && c_op && (c.text == ")" || c.text == ",")) return " ";  // open generic: List(Of ), (Of ,)
        if (p_op && (p.text == "(" || p.text == "{")) return "";
        if (c_op && (c.text == ")" || c.text == "}")) return "";
        if (c_op && c.text == "," && p_op && p.text == ",") return commas_only_[static_cast<size_t>(all[i])] ? "" : " ";
        if (c_op && c.text == ",") return "";
        if (p_op && p.text == ",") {
            if (c_op && c.text == "," && commas_only_[static_cast<size_t>(all[i])]) return "";
            if (c_op && c.text == ")" ) return "";
            return " ";
        }
        if (c_op && c.text == ":=") return "";
        if (p_op && p.text == ":=") return "";
        // Member access and nullable `?`.
        const bool p_member = p.kind == TokKind::Keyword && p2 && (IsOp(*p2, ".") || IsOp(*p2, "?.") || IsOp(*p2, "!"));
        if (c_op && (c.text == "." || c.text == "?." || c.text == "!")) {
            if (p_member) return "";
            if (IsWord(p, "Key") && p2 && (IsOp(*p2, "{") || IsOp(*p2, ","))) return " ";  // {Key .Id = 1}
            if (IsOperand(&p) || IsOp(p, "]")) return "";
            return " ";
        }
        if (p_op && (p.text == "." || p.text == "?." || p.text == "!")) return "";
        if (c_op && c.text == "?") return IsOperand(&p) ? "" : " ";
        if (p_op && p.text == "?" && c_op && (c.text == "(" || c.text == ".")) return "";
        // `(` of a call, index, declaration or a function-like keyword.
        if (c_op && c.text == "(") {
            if (p2 && Is(*p2, "Operator")) return "";  // Operator +(a As T, ...), Operator Not(...)
            if (p.kind == TokKind::Identifier) {
                // A contextual keyword (Await, Yield, From...) keeps the space it had.
                if (AnyKeyword(p.text) && !ReservedKeyword(p.text) && p.line == c.line &&
                    c.col > p.col + static_cast<int>(p.text.size())) {
                    return " ";
                }
                return "";
            }
            if (p_op && (p.text == ")" || p.text == "?")) return "";
            if (p.kind == TokKind::Keyword) {
                if (p2 && (IsOp(*p2, ".") || IsOp(*p2, "?.") || IsOp(*p2, "!"))) return "";  // x.Select(...)
                if (Is(p, "If")) {
                    return IsStatementIf(&p, p2) ? " " : "";
                }
                static const char *const kCallLike[] = {
                    "CType", "DirectCast", "TryCast", "CBool", "CByte", "CChar", "CDate", "CDbl", "CDec", "CInt",
                    "CLng", "CObj", "CSByte", "CShort", "CSng", "CStr", "CUInt", "CULng", "CUShort", "GetType",
                    "GetXMLNamespace", "NameOf", "Function", "Sub", "New", "Me", "MyBase", "MyClass", "Get", "Set",
                    "AddHandler", "RemoveHandler", "RaiseEvent", "Boolean", "Byte", "Char", "Date", "Decimal",
                    "Double", "Integer", "Long", "Object", "SByte", "Short", "Single", "String", "UInteger", "ULong",
                    "UShort"};
                for (const char *k : kCallLike) {
                    if (Is(p, k)) {
                        // RaiseEvent Name(...) and AddHandler x, y as statements are followed by names, not `(`.
                        return "";
                    }
                }
                return " ";
            }
            return " ";
        }
        // Unary minus / plus: no space after.
        if (p_op && (p.text == "-" || p.text == "+") && !IsOperand(p2) && !(p2 && Is(*p2, "Operator"))) return "";
        // `Operator +` keeps its space before; after the symbol, `(` was handled above.
        if (c_op && c.text == ":") {
            // A label `L:` keeps its colon; a statement separator is ` : `.
            if (!p2 && (p.kind == TokKind::Identifier || p.kind == TokKind::Number)) return "";
            return " ";
        }
        if (c_op || p_op) {
            if (c_op && c.text == "{") return " ";
            return " ";
        }
        return " ";
    }

    // The output lexes to the input's tokens (keywords and other words compared ignoring case).
    bool SameTokens(const std::string &out, Result *r) const {
        const std::vector<Token> again = Lex(out);
        auto significant = [](const std::vector<Token> &v) {
            std::vector<const Token *> s;
            for (const Token &t : v) s.push_back(&t);
            return s;
        };
        const auto a = significant(toks_);
        const auto b = significant(again);
        const size_t count = std::min(a.size(), b.size());
        for (size_t k = 0; k < count; k++) {
            const Token &x = *a[k];
            const Token &y = *b[k];
            const bool word = (x.kind == TokKind::Identifier || x.kind == TokKind::Keyword) &&
                              (y.kind == TokKind::Identifier || y.kind == TokKind::Keyword);
            const bool same = word ? IEquals(x.text, y.text)
                              : (x.kind == y.kind && (x.kind == TokKind::Comment || x.kind == TokKind::Continuation ||
                                                      x.kind == TokKind::Directive
                                                          ? TrimRight(x.text) == TrimRight(y.text)
                                                          : x.text == y.text));
            if (!same) {
                r->error = "formatting would change the code near `" + std::string(x.text.substr(0, 40)) + "`";
                r->error_line = x.line + 1;
                return false;
            }
        }
        if (a.size() != b.size()) {
            r->error = "formatting would change the number of tokens";
            r->error_line = count < a.size() ? a[count]->line + 1 : 0;
            return false;
        }
        return true;
    }

    static std::string_view TrimRight(std::string_view s) {
        while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
        return s;
    }
};

}  // namespace

Result Format(std::string_view src, const Options &opts) {
    Options o = opts;
    if (o.indent <= 0 || o.indent > 16) o.indent = 4;
    Formatter f(src, o);
    return f.Run();
}

}  // namespace vbfmt
