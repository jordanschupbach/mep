// mep's own Swift formatter and the lexer it shares with mep-swift-lsp: see
// swift_format.h.
#include "swift_format.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <string>
#include <unordered_set>

namespace swiftfmt {

namespace {

bool IsIdentStart(unsigned char c) { return std::isalpha(c) || c == '_' || c >= 0x80; }
bool IsIdentChar(unsigned char c) { return std::isalnum(c) || c == '_' || c >= 0x80; }
bool IsOpChar(char c) { return std::strchr("/=-+!*%<>&|^~?", c) != nullptr && c != '\0'; }

const std::unordered_set<std::string_view> &Keywords() {
    static const std::unordered_set<std::string_view> k = {
        "associatedtype", "class", "deinit", "enum", "extension", "fileprivate", "func", "import", "init",
        "inout", "internal", "let", "operator", "private", "precedencegroup", "protocol", "public", "rethrows",
        "static", "struct", "subscript", "typealias", "var", "break", "case", "catch", "continue", "default",
        "defer", "do", "else", "fallthrough", "for", "guard", "if", "in", "repeat", "return", "throw", "switch",
        "where", "while", "Any", "as", "await", "false", "is", "nil", "self", "Self", "super", "throws", "true",
        "try",
    };
    return k;
}

// Whether the character before `i` leaves an operator starting at `i` left-bound (Swift's rule:
// anything but whitespace, an opening bracket, `,` `;` `:` or the start of the file).
bool LeftBoundAt(std::string_view s, size_t i) {
    if (i == 0) return false;
    const char c = s[i - 1];
    return !(c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '(' || c == '[' || c == '{' || c == ',' ||
             c == ';' || c == ':');
}

// Whether the character at `i` (just after an operator) leaves it right-bound.
bool RightBoundAt(std::string_view s, size_t i) {
    if (i >= s.size()) return false;
    const char c = s[i];
    return !(c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == ')' || c == ']' || c == '}' || c == ',' ||
             c == ';' || c == ':');
}

class Lexer {
public:
    explicit Lexer(std::string_view s) : s_(s) {}

    LexResult Run() {
        if (s_.size() >= 2 && s_[0] == '#' && s_[1] == '!') {
            size_t e = s_.find('\n');
            if (e == std::string_view::npos) e = s_.size();
            Emit(TokKind::Comment, 0, e);
        }
        while (i_ < s_.size()) Next();
        LexResult r;
        r.toks = std::move(out_);
        r.error = error_;
        r.error_line = error_line_;
        return r;
    }

private:
    std::string_view s_;
    size_t i_ = 0;
    int line_ = 0;
    size_t line_start_ = 0;
    std::vector<Token> out_;
    std::string error_;
    int error_line_ = 0;
    bool line_has_code_ = false;  // a token other than whitespace on the current line so far

    void Fail(const char *what, int line) {
        if (error_.empty()) {
            error_ = what;
            error_line_ = line;
        }
    }

    void AdvanceTo(size_t end) {
        for (; i_ < end; i_++) {
            if (s_[i_] == '\n') {
                line_++;
                line_start_ = i_ + 1;
            }
        }
    }

    void Emit(TokKind kind, size_t start, size_t end) {
        Token t;
        t.kind = kind;
        t.text = s_.substr(start, end - start);
        t.offset = start;
        t.line = line_;
        t.col = static_cast<int>(start - line_start_);
        AdvanceTo(end);
        t.end_line = line_;
        if (end > start && s_[end - 1] == '\n') t.end_line = line_ - 1;
        out_.push_back(t);
        if (kind == TokKind::Newline) {
            line_has_code_ = false;
        } else {
            line_has_code_ = true;
        }
    }

    // The last significant token (not a comment or newline), or nullptr.
    const Token *PrevSig() const {
        for (size_t k = out_.size(); k-- > 0;) {
            const TokKind kk = out_[k].kind;
            if (kk == TokKind::Comment || kk == TokKind::DocComment || kk == TokKind::Newline) continue;
            return &out_[k];
        }
        return nullptr;
    }

    // The end of a block comment starting at `p` ("/*"), nested ones included.
    size_t BlockCommentEnd(size_t p) {
        const int start_line = line_;
        int depth = 0;
        size_t j = p;
        while (j < s_.size()) {
            if (s_.compare(j, 2, "/*") == 0) {
                depth++;
                j += 2;
            } else if (s_.compare(j, 2, "*/") == 0) {
                depth--;
                j += 2;
                if (depth == 0) return j;
            } else {
                j++;
            }
        }
        Fail("unterminated block comment", start_line);
        return s_.size();
    }

    // Skips an interpolation's code from just after its `(` to just after the matching `)`.
    size_t SkipInterpolation(size_t j, bool multiline, int start_line) {
        int depth = 1;
        while (j < s_.size()) {
            const char c = s_[j];
            if (c == '"' || (c == '#' && j + 1 < s_.size() && (s_[j + 1] == '#' || s_[j + 1] == '"'))) {
                const size_t e = StringEnd(j, start_line);
                if (e == 0) return s_.size();
                j = e;
                continue;
            }
            if (c == '\n' && !multiline) {
                Fail("unterminated string literal", start_line);
                return j;
            }
            if (s_.compare(j, 2, "//") == 0) {
                while (j < s_.size() && s_[j] != '\n') j++;
                continue;
            }
            if (s_.compare(j, 2, "/*") == 0) {
                j = BlockCommentEnd(j);
                continue;
            }
            if (c == '(') depth++;
            if (c == ')' && --depth == 0) return j + 1;
            j++;
        }
        Fail("unterminated string interpolation", start_line);
        return s_.size();
    }

    // The end of a string literal at `p` (its `#`s or its opening quote); 0 when `p` is not one.
    size_t StringEnd(size_t p, int start_line) {
        size_t j = p;
        size_t hashes = 0;
        while (j < s_.size() && s_[j] == '#') {
            hashes++;
            j++;
        }
        if (j >= s_.size() || s_[j] != '"') return 0;
        const bool multiline = s_.compare(j, 3, "\"\"\"") == 0;
        j += multiline ? 3 : 1;
        auto closes_at = [&](size_t q) {
            if (multiline) {
                if (s_.compare(q, 3, "\"\"\"") != 0) return false;
                q += 3;
            } else {
                if (s_[q] != '"') return false;
                q++;
            }
            for (size_t h = 0; h < hashes; h++, q++) {
                if (q >= s_.size() || s_[q] != '#') return false;
            }
            return true;
        };
        while (j < s_.size()) {
            const char c = s_[j];
            if (closes_at(j)) return j + (multiline ? 3 : 1) + hashes;
            if (c == '\n' && !multiline) {
                Fail("unterminated string literal", start_line);
                return j;
            }
            if (c == '\\') {
                size_t q = j + 1;
                size_t h = 0;
                while (h < hashes && q < s_.size() && s_[q] == '#') {
                    h++;
                    q++;
                }
                if (h == hashes) {
                    if (q < s_.size() && s_[q] == '(') {
                        j = SkipInterpolation(q + 1, multiline, start_line);
                        continue;
                    }
                    j = q + 1;  // an escaped character (also \" and \\)
                    continue;
                }
            }
            j++;
        }
        Fail(multiline ? "unterminated multi-line string literal" : "unterminated string literal", start_line);
        return s_.size();
    }

    // A bare /regex/ where an expression starts: the next character is not a space and a closing
    // `/` follows on the same line.
    size_t BareRegexEnd(size_t p) {
        if (p + 1 >= s_.size()) return 0;
        const char n = s_[p + 1];
        if (n == ' ' || n == '\t' || n == '\n' || n == '/' || n == '*' || n == '=') return 0;
        if (LeftBoundAt(s_, p)) return 0;
        const Token *prev = PrevSig();
        if (prev) {
            const TokKind k = prev->kind;
            if (k == TokKind::Identifier || k == TokKind::Number || k == TokKind::String || k == TokKind::Regex) return 0;
            if (k == TokKind::Keyword && prev->text != "return" && prev->text != "in" && prev->text != "case" &&
                prev->text != "try" && prev->text != "await" && prev->text != "if" && prev->text != "where") {
                return 0;
            }
            if (k == TokKind::Punct && (prev->text == ")" || prev->text == "]" || prev->text == "}")) return 0;
        }
        size_t j = p + 1;
        int depth = 0;  // a `/` inside a character class does not close
        while (j < s_.size() && s_[j] != '\n') {
            const char c = s_[j];
            if (c == '\\') {
                j += 2;
                continue;
            }
            if (c == '[') depth++;
            if (c == ']' && depth > 0) depth--;
            if (c == '/' && depth == 0) {
                // `a / b / c` is division: a regex's closing `/` is not followed by an operand.
                if (j + 1 < s_.size() && IsIdentChar(static_cast<unsigned char>(s_[j + 1]))) return 0;
                return j + 1;
            }
            j++;
        }
        return 0;
    }

    // #/.../# (any number of #s; multi-line when the opening #/ ends its line).
    size_t ExtendedRegexEnd(size_t p) {
        size_t j = p;
        size_t hashes = 0;
        while (j < s_.size() && s_[j] == '#') {
            hashes++;
            j++;
        }
        if (j >= s_.size() || s_[j] != '/') return 0;
        j++;
        const std::string close = "/" + std::string(hashes, '#');
        const size_t e = s_.find(close, j);
        if (e == std::string_view::npos) return 0;
        const size_t nl = s_.find('\n', j);
        if (nl != std::string_view::npos && nl < e) {
            // Multi-line only when the opening delimiter ends its line.
            size_t q = j;
            while (q < nl && (s_[q] == ' ' || s_[q] == '\t')) q++;
            if (q != nl) return 0;
        }
        return e + close.size();
    }

    void Next() {
        const size_t p = i_;
        const char c = s_[p];
        if (c == '\n') {
            Emit(TokKind::Newline, p, p + 1);
            return;
        }
        if (c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v') {
            AdvanceTo(p + 1);
            return;
        }
        if (s_.compare(p, 2, "//") == 0) {
            size_t e = s_.find('\n', p);
            if (e == std::string_view::npos) e = s_.size();
            size_t te = e;
            while (te > p + 2 && (s_[te - 1] == '\r' || s_[te - 1] == ' ' || s_[te - 1] == '\t')) te--;
            const bool doc = s_.compare(p, 3, "///") == 0 && s_.compare(p, 4, "////") != 0;
            Emit(doc ? TokKind::DocComment : TokKind::Comment, p, te);
            return;
        }
        if (s_.compare(p, 2, "/*") == 0) {
            const size_t e = BlockCommentEnd(p);
            const bool doc = s_.compare(p, 3, "/**") == 0 && s_.compare(p, 4, "/**/") != 0 && s_.compare(p, 4, "/***") != 0;
            Emit(doc ? TokKind::DocComment : TokKind::Comment, p, e);
            return;
        }
        if (c == '"' || (c == '#' && p + 1 < s_.size() && (s_[p + 1] == '"' || s_[p + 1] == '#'))) {
            const int sl = line_;
            const size_t e = StringEnd(p, sl);
            if (e > 0) {
                Emit(TokKind::String, p, e);
                return;
            }
            const size_t r = ExtendedRegexEnd(p);
            if (r > 0) {
                Emit(TokKind::Regex, p, r);
                return;
            }
        }
        if (c == '#') {
            if (p + 1 < s_.size() && s_[p + 1] == '/') {
                const size_t r = ExtendedRegexEnd(p);
                if (r > 0) {
                    Emit(TokKind::Regex, p, r);
                    return;
                }
            }
            size_t j = p + 1;
            while (j < s_.size() && IsIdentChar(static_cast<unsigned char>(s_[j]))) j++;
            const std::string_view word = s_.substr(p + 1, j - p - 1);
            if (!line_has_code_ && (word == "if" || word == "elseif" || word == "else" || word == "endif" ||
                                    word == "sourceLocation" || word == "error" || word == "warning")) {
                // The whole line, up to a trailing // comment.
                size_t e = j;
                while (e < s_.size() && s_[e] != '\n') {
                    if (s_[e] == '"') {
                        const size_t se = StringEnd(e, line_);
                        e = se > e ? se : e + 1;
                        continue;
                    }
                    if (s_.compare(e, 2, "//") == 0 || s_.compare(e, 2, "/*") == 0) break;
                    e++;
                }
                while (e > j && (s_[e - 1] == ' ' || s_[e - 1] == '\t' || s_[e - 1] == '\r')) e--;
                Emit(TokKind::Directive, p, e);
                return;
            }
            Emit(word.empty() ? TokKind::Punct : TokKind::Pound, p, j);
            return;
        }
        if (c == '@') {
            size_t j = p + 1;
            while (j < s_.size() && IsIdentChar(static_cast<unsigned char>(s_[j]))) j++;
            Emit(j > p + 1 ? TokKind::Attribute : TokKind::Punct, p, j);
            return;
        }
        if (c == '`') {
            const size_t e = s_.find('`', p + 1);
            if (e != std::string_view::npos && s_.substr(p, e - p).find('\n') == std::string_view::npos) {
                Emit(TokKind::Identifier, p, e + 1);
                return;
            }
            Emit(TokKind::Punct, p, p + 1);
            return;
        }
        if (c == '$') {
            size_t j = p + 1;
            while (j < s_.size() && IsIdentChar(static_cast<unsigned char>(s_[j]))) j++;
            Emit(TokKind::Identifier, p, j);
            return;
        }
        if (IsIdentStart(static_cast<unsigned char>(c))) {
            size_t j = p + 1;
            while (j < s_.size() && IsIdentChar(static_cast<unsigned char>(s_[j]))) j++;
            const std::string_view word = s_.substr(p, j - p);
            // A keyword after `.` is a member name (x.default, .init is still init).
            const Token *prev = PrevSig();
            const bool after_dot = prev && prev->kind == TokKind::Punct && prev->text == "." && word != "init" &&
                                   word != "self" && word != "Type";
            Emit(!after_dot && Keywords().count(word) ? TokKind::Keyword : TokKind::Identifier, p, j);
            return;
        }
        if (std::isdigit(static_cast<unsigned char>(c))) {
            size_t j = p + 1;
            const bool hex = c == '0' && j < s_.size() && (s_[j] == 'x' || s_[j] == 'X');
            if (c == '0' && j < s_.size() && std::strchr("xXbBoO", s_[j]) && s_[j] != '\0') j++;
            while (j < s_.size()) {
                const char d = s_[j];
                if (std::isalnum(static_cast<unsigned char>(d)) || d == '_') {
                    const bool exp = hex ? (d == 'p' || d == 'P') : (d == 'e' || d == 'E');
                    j++;
                    if (exp && j < s_.size() && (s_[j] == '+' || s_[j] == '-')) j++;
                    continue;
                }
                if (d == '.' && j + 1 < s_.size() &&
                    (std::isdigit(static_cast<unsigned char>(s_[j + 1])) ||
                     (hex && std::isxdigit(static_cast<unsigned char>(s_[j + 1]))))) {
                    j++;
                    continue;
                }
                break;
            }
            Emit(TokKind::Number, p, j);
            return;
        }
        if (c == '/') {
            const size_t r = BareRegexEnd(p);
            if (r > 0) {
                Emit(TokKind::Regex, p, r);
                return;
            }
        }
        if (c == '.') {
            // `.` alone is punctuation; an operator may start with dots (..., ..<, .*).
            size_t j = p + 1;
            if (j < s_.size() && (s_[j] == '.' || IsOpChar(s_[j]))) {
                while (j < s_.size() && (s_[j] == '.' || IsOpChar(s_[j]))) j++;
                Emit(TokKind::Operator, p, j);
                return;
            }
            Emit(TokKind::Punct, p, p + 1);
            return;
        }
        if (IsOpChar(c)) {
            // A postfix `?` or `!` (optional chaining, force unwrap) stands alone.
            if ((c == '?' || c == '!') && LeftBoundAt(s_, p)) {
                size_t j = p + 1;
                if (c == '!' && j < s_.size() && s_[j] == '=') {
                    // a!=b, a!==b: Swift reads the whole run.
                } else {
                    Emit(TokKind::Operator, p, j);
                    return;
                }
            }
            size_t j = p + 1;
            while (j < s_.size() && IsOpChar(s_[j])) {
                // `//` or `/*` starts a comment, not more operator.
                if (s_[j] == '/' && j + 1 < s_.size() && (s_[j + 1] == '/' || s_[j + 1] == '*')) break;
                j++;
            }
            Emit(TokKind::Operator, p, j);
            return;
        }
        Emit(TokKind::Punct, p, p + 1);
    }
};

// --- The formatter ---------------------------------------------------------------------------

bool IsP(const Token &t, const char *s) { return t.kind == TokKind::Punct && t.text == s; }
bool IsKw(const Token &t, const char *s) { return t.kind == TokKind::Keyword && t.text == s; }
bool IsComment(const Token &t) { return t.kind == TokKind::Comment || t.kind == TokKind::DocComment; }
bool IsOpener(const Token &t) { return IsP(t, "(") || IsP(t, "[") || IsP(t, "{"); }
bool IsCloser(const Token &t) { return IsP(t, ")") || IsP(t, "]") || IsP(t, "}"); }

// Binary operators whose spacing is normalised (both sides written tight -> one space each).
bool Spaceable(std::string_view op) {
    static const std::unordered_set<std::string_view> k = {
        "=",  "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=", "<<=", ">>=", "==", "!=", "===", "!==",
        "<=", ">=", "&&", "||", "??", "->", "+",  "-",  "*",  "%",
    };
    return k.count(op) > 0;
}

enum class OpRole { Binary, Prefix, Postfix };

OpRole RoleIn(std::string_view s, const Token &t) {
    const bool l = LeftBoundAt(s, t.offset);
    size_t after = t.offset + t.text.size();
    bool r = RightBoundAt(s, after);
    // Swift: an operator followed by `.` with no space before it is postfix.
    if (!l || after >= s.size() || s[after] != '.') {
        // keep r
    } else {
        r = false;
    }
    // A comment after the operator counts as whitespace.
    if (r && (s.compare(after, 2, "//") == 0 || s.compare(after, 2, "/*") == 0)) r = false;
    if (l && t.offset >= 2 && s.compare(t.offset - 2, 2, "*/") == 0) {
        // `/* c */+x`: a comment before counts as whitespace
        return r ? OpRole::Prefix : OpRole::Binary;
    }
    if (l == r) return OpRole::Binary;
    return l ? OpRole::Postfix : OpRole::Prefix;
}

std::string_view LeadingWs(std::string_view line) {
    size_t i = 0;
    while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) i++;
    return line.substr(0, i);
}

// Each line of `text` after the first with `delta` columns of leading blanks added (or removed).
std::string ShiftLines(std::string_view text, int delta, bool strip_trailing) {
    std::string out;
    size_t start = 0;
    bool first = true;
    while (start <= text.size()) {
        size_t nl = text.find('\n', start);
        const bool last = nl == std::string_view::npos;
        if (last) nl = text.size();
        std::string line(text.substr(start, nl - start));
        if (strip_trailing) {
            while (!line.empty() && (line.back() == ' ' || line.back() == '\t' || line.back() == '\r')) line.pop_back();
        }
        if (!first && delta != 0 && !line.empty()) {
            if (delta > 0) {
                line.insert(0, static_cast<size_t>(delta), ' ');
            } else {
                size_t drop = 0;
                while (drop < static_cast<size_t>(-delta) && drop < line.size() && (line[drop] == ' ' || line[drop] == '\t')) {
                    drop++;
                }
                line.erase(0, drop);
            }
        }
        out += line;
        if (last) break;
        out += '\n';
        start = nl + 1;
        first = false;
    }
    return out;
}

// Whether shifting a multi-line string's later lines by `delta` keeps its value: every line
// after the first starts with spaces only (no tab to mix with) and, when moving left, has at
// least -delta of them (or is blank).
bool StringShiftable(std::string_view text, int delta) {
    size_t start = text.find('\n');
    if (start == std::string_view::npos) return true;
    start++;
    while (start <= text.size()) {
        size_t nl = text.find('\n', start);
        if (nl == std::string_view::npos) nl = text.size();
        const std::string_view line = text.substr(start, nl - start);
        const std::string_view ws = LeadingWs(line);
        if (ws.find('\t') != std::string_view::npos) return false;
        if (delta < 0 && ws.size() < line.size() && ws.size() < static_cast<size_t>(-delta)) return false;
        if (nl == text.size()) break;
        start = nl + 1;
    }
    return true;
}

class Formatter {
public:
    Formatter(std::string_view src, const Options &o) : src_(src), opts_(o) {}

    Result Run() {
        Result r;
        r.text = std::string(src_);
        LexResult lr = LexChecked(src_);
        if (!lr.error.empty()) {
            r.error = lr.error;
            r.error_line = lr.error_line + 1;
            return r;
        }
        toks_ = std::move(lr.toks);
        if (!Indent(&r)) return r;
        std::string out = Emit();
        // Verify: the same tokens, and every operator in the same role.
        LexResult again = LexChecked(out);
        if (!again.error.empty()) {
            r.error = "internal error: the formatted text does not lex (" + again.error + ")";
            r.error_line = again.error_line + 1;
            return r;
        }
        std::vector<const Token *> a, b;
        for (const Token &t : toks_) {
            if (t.kind != TokKind::Newline) a.push_back(&t);
        }
        for (const Token &t : again.toks) {
            if (t.kind != TokKind::Newline) b.push_back(&t);
        }
        if (a.size() != b.size()) {
            r.error = "internal error: formatting changed the tokens";
            return r;
        }
        for (size_t k = 0; k < a.size(); k++) {
            if (a[k]->kind != b[k]->kind || Normal(*a[k]) != Normal(*b[k])) {
                r.error = "internal error: formatting changed `" + std::string(a[k]->text.substr(0, 40)) + "`";
                r.error_line = a[k]->line + 1;
                return r;
            }
            if (a[k]->kind == TokKind::Operator && RoleIn(src_, *a[k]) != RoleIn(out, *b[k])) {
                r.error = "internal error: formatting changed how `" + std::string(a[k]->text) + "` reads";
                r.error_line = a[k]->line + 1;
                return r;
            }
        }
        r.ok = true;
        r.text = std::move(out);
        return r;
    }

private:
    std::string_view src_;
    Options opts_;
    std::vector<Token> toks_;
    std::vector<int> indent_;      // per line: the new indentation in columns, or -1 to keep the line as is

    // A token's text for the round-trip comparison: a multi-line literal or comment with each
    // line's leading (and a comment's trailing) blanks dropped.
    static std::string Normal(const Token &t) {
        if (t.line == t.end_line) return std::string(t.text);
        std::string out;
        size_t start = 0;
        while (start <= t.text.size()) {
            size_t nl = t.text.find('\n', start);
            if (nl == std::string_view::npos) nl = t.text.size();
            std::string_view line = t.text.substr(start, nl - start);
            line.remove_prefix(LeadingWs(line).size());
            if (IsComment(t)) {
                while (!line.empty() && (line.back() == ' ' || line.back() == '\t' || line.back() == '\r')) line.remove_suffix(1);
            }
            out += line;
            out += '\n';
            if (nl == t.text.size()) break;
            start = nl + 1;
        }
        return out;
    }

    struct Open {
        char ch;
        int base;        // the indentation (columns) of the line the bracket's content is relative to
        bool is_switch;  // a switch's `{`: its case labels sit at `base`
        bool hanging;    // a ( or [ with arguments after it on its own line: later lines may align to them
        int delta;       // how far its line moved (new minus old indentation, columns)
    };

    // The columns of blanks before `t` on its line when they are all spaces and nothing else
    // precedes it, else -1.
    int OldIndent(const Token &t) const {
        const size_t line_start = t.offset - static_cast<size_t>(t.col);
        const std::string_view before = src_.substr(line_start, t.offset - line_start);
        for (const char c : before) {
            if (c != ' ') return -1;
        }
        return static_cast<int>(before.size());
    }

    // Whether the code token `t` at index k is a binary operator by Swift's whitespace rule.
    bool BinaryOp(const Token &t) const { return t.kind == TokKind::Operator && RoleIn(src_, t) == OpRole::Binary; }

    bool Indent(Result *r) {
        int nlines = 1;
        for (const Token &t : toks_) nlines = std::max(nlines, t.end_line + 2);
        indent_.assign(static_cast<size_t>(nlines), -1);
        std::vector<Open> stack;
        std::vector<std::vector<Open>> pp_saved;  // the stack at each open #if
        std::vector<int> pp_indent;               // and the #if line's indentation
        int stmt_indent = 0;                      // the indentation of the current statement's first line
        const Token *last_code = nullptr;         // the last code token of the previous code line
        bool last_line_case = false;              // the previous code line was a case label
        int switch_depth = -1;                    // a `switch` seen at this stack depth awaits its `{`
        size_t k = 0;
        while (k < toks_.size()) {
            const Token &first = toks_[k];
            if (first.kind == TokKind::Newline) {
                k++;
                continue;
            }
            const int line = first.line;
            // The tokens of this line: [k, e).
            size_t e = k;
            while (e < toks_.size() && toks_[e].kind != TokKind::Newline) e++;
            const int unit = opts_.indent;
            const int content = stack.empty() ? 0 : stack.back().base + unit;
            if (first.kind == TokKind::Directive) {
                const std::string_view d = first.text;
                auto word_is = [&](const char *w) {
                    const size_t n = std::strlen(w);
                    return d.size() >= n + 1 && d.compare(1, n, w) == 0 &&
                           (d.size() == n + 1 || !IsIdentChar(static_cast<unsigned char>(d[n + 1])));
                };
                if (word_is("if")) {
                    pp_saved.push_back(stack);
                    pp_indent.push_back(content);
                    indent_[static_cast<size_t>(line)] = content;
                } else if (word_is("elseif") || word_is("else")) {
                    if (!pp_saved.empty()) stack = pp_saved.back();
                    indent_[static_cast<size_t>(line)] = pp_indent.empty() ? content : pp_indent.back();
                } else if (word_is("endif")) {
                    indent_[static_cast<size_t>(line)] = pp_indent.empty() ? content : pp_indent.back();
                    if (!pp_saved.empty()) pp_saved.pop_back();
                    if (!pp_indent.empty()) pp_indent.pop_back();
                } else {
                    indent_[static_cast<size_t>(line)] = content;
                }
                last_code = nullptr;
                last_line_case = false;
                k = e;
                continue;
            }
            bool only_comments = true;
            for (size_t q = k; q < e; q++) {
                if (!IsComment(toks_[q])) only_comments = false;
            }
            if (only_comments) {
                indent_[static_cast<size_t>(line)] = content + (Continues(first, last_code, last_line_case, stack) ? unit : 0);
                k = e;
                continue;
            }
            // The first code token (a line may start with a block comment).
            size_t fc = k;
            while (fc < e && IsComment(toks_[fc])) fc++;
            const Token &code = toks_[fc];
            int ind;
            bool cont = false;
            if (IsCloser(code)) {
                ind = stack.empty() ? 0 : stack.back().base;
            } else if (!stack.empty() && stack.back().is_switch &&
                       (IsKw(code, "case") || IsKw(code, "default") ||
                        (code.kind == TokKind::Attribute && code.text == "@unknown"))) {
                ind = stack.back().base;
            } else {
                cont = Continues(code, last_code, last_line_case, stack);
                ind = content + (cont ? unit : 0);
                // An argument aligned under a hanging ( or [ keeps its alignment (moved with its line).
                if (!stack.empty() && stack.back().hanging) {
                    const int old_cols = OldIndent(code);
                    if (old_cols >= 0 && old_cols + stack.back().delta > ind) ind = old_cols + stack.back().delta;
                }
            }
            indent_[static_cast<size_t>(line)] = ind;
            if (!cont) stmt_indent = ind;
            // The last code token of the line.
            size_t lc = e;
            while (lc > k && IsComment(toks_[lc - 1])) lc--;
            // A `{` ending a continued header (a multi-line condition) holds a body one level inside
            // the statement's first line; a chain's or an expression's `{` one inside its own line.
            const bool header_brace = cont && !IsP(code, ".") && !IsP(code, "{") && lc > k && IsP(toks_[lc - 1], "{");
            const bool in_switch = !stack.empty() && stack.back().is_switch;
            // Walk the line's tokens.
            for (size_t q = k; q < e; q++) {
                const Token &t = toks_[q];
                if (IsKw(t, "switch")) switch_depth = static_cast<int>(stack.size());
                if (IsOpener(t)) {
                    Open o{t.text[0], ind, false, false, 0};
                    if (t.text[0] != '{' && q + 1 < e && !IsComment(toks_[q + 1])) {
                        o.hanging = true;
                        const int old_cols = OldIndent(code);
                        o.delta = old_cols >= 0 ? ind - old_cols : 0;
                    }
                    if (t.text[0] == '{') {
                        if (header_brace && q == lc - 1) o.base = stmt_indent;
                        if (switch_depth == static_cast<int>(stack.size())) {
                            o.is_switch = true;
                            switch_depth = -1;
                        }
                    }
                    stack.push_back(o);
                } else if (IsCloser(t)) {
                    const char want = t.text[0] == ')' ? '(' : t.text[0] == ']' ? '[' : '{';
                    if (stack.empty() || stack.back().ch != want) {
                        r->error = "unbalanced `" + std::string(t.text) + "`: not formatted";
                        r->error_line = t.line + 1;
                        return false;
                    }
                    stack.pop_back();
                    if (switch_depth > static_cast<int>(stack.size())) switch_depth = -1;
                }
            }
            last_code = lc > k ? &toks_[lc - 1] : nullptr;
            last_line_case = in_switch && (IsKw(code, "case") || IsKw(code, "default") ||
                                           (code.kind == TokKind::Attribute && code.text == "@unknown"));
            // A multi-line token ending the line: its later lines are not lines of their own.
            k = e;
        }
        if (!stack.empty()) {
            r->error = std::string("unclosed `") + stack.back().ch + "`: not formatted";
            return false;
        }
        return true;
    }

    // Whether a line starting with `first` continues the statement whose previous line ended with
    // `last` (nullptr after a directive or at the start).
    bool Continues(const Token &first, const Token *last, bool last_line_case, const std::vector<Open> &stack) const {
        if (!stack.empty() && stack.back().ch != '{') return false;  // inside ( or [: their own level
        if (!last) return false;
        if (IsP(*last, "{") || IsKw(*last, "in") || last_line_case) return false;
        if (IsCloser(first)) return false;
        if (IsP(first, ".") || IsKw(first, "where")) return true;
        if (first.kind == TokKind::Operator && BinaryOp(first)) return true;
        if (IsP(first, ":")) return true;
        if (IsP(*last, ",") || IsP(*last, ":") || IsKw(*last, "where")) return true;
        if (last->kind == TokKind::Operator && BinaryOp(*last)) return true;
        return false;
    }

    // The gap to write between tokens a and b on the same line, written as `gap`.
    std::string Gap(const Token &a, const Token &b, std::string_view gap) const {
        const std::string one = gap.empty() ? "" : " ";
        if (IsComment(b)) return gap.empty() ? " " : std::string(gap);
        if (IsComment(a)) return one;
        if (b.kind == TokKind::Operator && Spaceable(b.text)) {
            const OpRole role = RoleIn(src_, b);
            if (role == OpRole::Binary && gap.empty() && LeftBoundAt(src_, b.offset)) return " ";
            return one;
        }
        if (a.kind == TokKind::Operator && Spaceable(a.text)) {
            const OpRole role = RoleIn(src_, a);
            if (role == OpRole::Binary && gap.empty() && RightBoundAt(src_, a.offset + a.text.size())) return " ";
            return one;
        }
        if (IsP(b, ",") || IsP(b, ";")) return "";
        if (IsP(a, "(") || IsP(a, "[")) return "";
        if (IsP(b, ")") || IsP(b, "]")) return IsP(a, ",") ? one : "";
        if (IsP(a, ",")) return " ";
        if (IsP(b, "{") && gap.empty() && !IsOpener(a) && !IsP(a, ".") && a.kind != TokKind::Operator &&
            !(a.kind == TokKind::Punct && a.text == "\\")) {
            return " ";
        }
        if (IsP(a, ":") && gap.empty() && ColonWantsSpace(a, b)) return " ";
        if (IsP(a, "}") && gap.empty() && (b.kind == TokKind::Keyword || b.kind == TokKind::Identifier)) return " ";
        return one;
    }

    bool ColonWantsSpace(const Token &colon, const Token &b) const {
        if (!(b.kind == TokKind::Identifier || b.kind == TokKind::Keyword || b.kind == TokKind::Number ||
              b.kind == TokKind::String || b.kind == TokKind::Attribute || IsP(b, "[") || IsP(b, "("))) {
            return false;
        }
        // A compound name (f(_:x:), #selector(f(a:b:))): the word after the colon ends in another colon.
        const size_t after = b.offset + b.text.size();
        if ((b.kind == TokKind::Identifier || b.kind == TokKind::Keyword) && after < src_.size() && src_[after] == ':') {
            return false;
        }
        // `_:` is a compound name's unlabelled slot.
        if (colon.offset >= 1 && src_[colon.offset - 1] == '_' &&
            (colon.offset < 2 || !IsIdentChar(static_cast<unsigned char>(src_[colon.offset - 2])))) {
            return false;
        }
        return true;
    }

    std::string Emit() const {
        std::string out;
        out.reserve(src_.size() + src_.size() / 8);
        size_t k = 0;
        while (k < toks_.size()) {
            const Token &first = toks_[k];
            if (first.kind == TokKind::Newline) {
                // A blank line.
                out += '\n';
                k++;
                continue;
            }
            const int line = first.line;
            const int lvl = indent_[static_cast<size_t>(line)];
            // The line's original start.
            const size_t line_start = first.offset - static_cast<size_t>(first.col);
            const int old_width = static_cast<int>(LeadingWs(src_.substr(line_start, first.offset - line_start)).size());
            std::string lead;
            if (lvl < 0) {
                lead = std::string(src_.substr(line_start, first.offset - line_start));
            } else {
                lead.assign(static_cast<size_t>(lvl), ' ');
            }
            const int delta = static_cast<int>(lead.size()) - old_width;
            out += lead;
            size_t q = k;
            for (; q < toks_.size() && toks_[q].kind != TokKind::Newline; q++) {
                const Token &t = toks_[q];
                if (q > k) {
                    const Token &p = toks_[q - 1];
                    const size_t pe = p.offset + p.text.size();
                    out += Gap(p, t, src_.substr(pe, t.offset - pe));
                }
                if (t.line != t.end_line) {
                    if (t.kind == TokKind::String) {
                        out += StringShiftable(t.text, delta) ? ShiftLines(t.text, delta, false) : std::string(t.text);
                    } else if (IsComment(t)) {
                        out += ShiftLines(t.text, delta, true);
                    } else {
                        out += t.text;
                    }
                } else {
                    out += t.text;
                }
            }
            while (!out.empty() && (out.back() == ' ' || out.back() == '\t')) out.pop_back();
            if (q < toks_.size()) {
                out += '\n';
                q++;
            }
            k = q;
        }
        // One newline at the end, no trailing blank lines.
        while (!out.empty() && (out.back() == '\n' || out.back() == ' ' || out.back() == '\t')) out.pop_back();
        if (!out.empty()) out += '\n';
        return out;
    }
};

}  // namespace

LexResult LexChecked(std::string_view src) { return Lexer(src).Run(); }

std::vector<Token> Lex(std::string_view src) { return Lexer(src).Run().toks; }

bool IsKeyword(std::string_view word) { return Keywords().count(word) > 0; }

Result Format(std::string_view src, const Options &opts) {
    Options o = opts;
    if (o.indent <= 0 || o.indent > 16) o.indent = 4;
    Formatter f(src, o);
    return f.Run();
}

}  // namespace swiftfmt
