// mep's own Pascal formatter (pascal_format.h): indentation from the block
// structure plus a few spacing rules, whitespace only.
#include "pascal_format.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <unordered_set>

namespace pasfmt {

std::string Lower(std::string_view s) {
    std::string out(s);
    for (char &c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

bool IsReserved(std::string_view word) {
    static const std::unordered_set<std::string> kWords = {
        "and",       "array",          "as",           "asm",       "begin",     "case",      "class",
        "const",     "constructor",    "destructor",   "dispinterface", "div",   "do",        "downto",
        "else",      "end",            "except",       "exports",   "file",      "finalization", "finally",
        "for",       "function",       "goto",         "if",        "implementation", "in",  "inherited",
        "initialization", "inline",    "interface",    "is",        "label",     "library",   "mod",
        "nil",       "not",            "object",       "of",        "operator",  "or",        "out",
        "packed",    "procedure",      "program",      "property",  "raise",     "record",    "repeat",
        "resourcestring", "set",       "shl",          "shr",       "string",    "then",      "threadvar",
        "to",        "try",            "type",         "unit",      "until",     "uses",      "var",
        "while",     "with",           "xor",          "true",      "false",     "self",      "specialize",
        "generic",   "bitpacked",
    };
    if (word.empty() || word.size() > 16) return false;
    return kWords.count(Lower(word)) != 0;
}

// --- Lexer -----------------------------------------------------------------------------------

namespace {

bool IsIdentStart(unsigned char c) { return std::isalpha(c) || c == '_' || c >= 0x80; }
bool IsIdentChar(unsigned char c) { return std::isalnum(c) || c == '_' || c >= 0x80; }

}  // namespace

LexResult LexChecked(std::string_view src) {
    LexResult res;
    std::vector<Token> &toks = res.toks;
    toks.reserve(src.size() / 4 + 16);
    size_t i = 0;
    int line = 0;
    size_t line_start = 0;
    const size_t n = src.size();
    auto push = [&](TokKind k, size_t start, size_t end, int start_line, size_t start_line_off) {
        Token t;
        t.kind = k;
        t.text = src.substr(start, end - start);
        t.offset = start;
        t.line = start_line;
        t.col = static_cast<int>(start - start_line_off);
        t.end_line = line;
        toks.push_back(t);
    };
    auto fail = [&](const char *msg, int at_line) {
        if (res.error.empty()) {
            res.error = msg;
            res.error_line = at_line;
        }
    };
    while (i < n) {
        const unsigned char c = static_cast<unsigned char>(src[i]);
        if (c == '\n') {
            push(TokKind::Newline, i, i + 1, line, line_start);
            i++;
            line++;
            line_start = i;
            continue;
        }
        if (c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v') {
            i++;
            continue;
        }
        const size_t start = i;
        const int sl = line;
        const size_t sls = line_start;
        // Comments and directives.
        if (c == '/' && i + 1 < n && src[i + 1] == '/') {
            const bool doc = i + 2 < n && src[i + 2] == '/' && !(i + 3 < n && src[i + 3] == '/');
            while (i < n && src[i] != '\n') i++;
            size_t e = i;
            while (e > start && (src[e - 1] == '\r')) e--;
            push(doc ? TokKind::DocComment : TokKind::Comment, start, e, sl, sls);
            continue;
        }
        if (c == '{' || (c == '(' && i + 1 < n && src[i + 1] == '*')) {
            const bool brace = c == '{';
            const size_t body = start + (brace ? 1 : 2);
            const bool directive = body < n && src[body] == '$';
            const bool doc = !directive && body < n && src[body] == '*' &&
                             !(brace == false && body + 1 < n && src[body + 1] == ')');
            i = body;
            bool closed = false;
            while (i < n) {
                if (brace && src[i] == '}') {
                    i++;
                    closed = true;
                    break;
                }
                if (!brace && src[i] == '*' && i + 1 < n && src[i + 1] == ')') {
                    i += 2;
                    closed = true;
                    break;
                }
                if (src[i] == '\n') {
                    line++;
                    line_start = i + 1;
                }
                i++;
            }
            if (!closed) fail(brace ? "unterminated { comment" : "unterminated (* comment", sl);
            push(directive ? TokKind::Directive : (doc ? TokKind::DocComment : TokKind::Comment), start, i, sl, sls);
            continue;
        }
        if (c == '\'') {
            i++;
            bool closed = false;
            while (i < n && src[i] != '\n') {
                if (src[i] == '\'') {
                    if (i + 1 < n && src[i + 1] == '\'') {
                        i += 2;
                        continue;
                    }
                    i++;
                    closed = true;
                    break;
                }
                i++;
            }
            if (!closed) fail("unterminated string", sl);
            push(TokKind::String, start, i, sl, sls);
            continue;
        }
        if (c == '#') {
            i++;
            if (i < n && src[i] == '$') {
                i++;
                while (i < n && std::isxdigit(static_cast<unsigned char>(src[i]))) i++;
            } else {
                while (i < n && std::isdigit(static_cast<unsigned char>(src[i]))) i++;
            }
            push(i > start + 1 ? TokKind::Char : TokKind::Punct, start, i, sl, sls);
            continue;
        }
        if (c == '$' && i + 1 < n && std::isxdigit(static_cast<unsigned char>(src[i + 1]))) {
            i++;
            while (i < n && std::isxdigit(static_cast<unsigned char>(src[i]))) i++;
            push(TokKind::Number, start, i, sl, sls);
            continue;
        }
        if (c == '%' && i + 1 < n && (src[i + 1] == '0' || src[i + 1] == '1')) {
            i++;
            while (i < n && (src[i] == '0' || src[i] == '1' || src[i] == '_')) i++;
            push(TokKind::Number, start, i, sl, sls);
            continue;
        }
        if (c == '&' && i + 1 < n && src[i + 1] >= '0' && src[i + 1] <= '7') {
            i++;
            while (i < n && src[i] >= '0' && src[i] <= '7') i++;
            push(TokKind::Number, start, i, sl, sls);
            continue;
        }
        if (std::isdigit(c)) {
            while (i < n && (std::isdigit(static_cast<unsigned char>(src[i])) || src[i] == '_')) i++;
            if (i + 1 < n && src[i] == '.' && std::isdigit(static_cast<unsigned char>(src[i + 1]))) {
                i++;
                while (i < n && std::isdigit(static_cast<unsigned char>(src[i]))) i++;
            }
            if (i < n && (src[i] == 'e' || src[i] == 'E')) {
                size_t j = i + 1;
                if (j < n && (src[j] == '+' || src[j] == '-')) j++;
                if (j < n && std::isdigit(static_cast<unsigned char>(src[j]))) {
                    i = j;
                    while (i < n && std::isdigit(static_cast<unsigned char>(src[i]))) i++;
                }
            }
            push(TokKind::Number, start, i, sl, sls);
            continue;
        }
        if (IsIdentStart(c) || (c == '&' && i + 1 < n && IsIdentStart(static_cast<unsigned char>(src[i + 1])))) {
            i++;
            while (i < n && IsIdentChar(static_cast<unsigned char>(src[i]))) i++;
            push(TokKind::Identifier, start, i, sl, sls);
            continue;
        }
        // Operators and punctuation.
        static const char *kTwo[] = {":=", "+=", "-=", "*=", "/=", "<=", ">=", "<>", "><", "..", "**", "<<", ">>", "@@"};
        bool two = false;
        if (i + 1 < n) {
            for (const char *op : kTwo) {
                if (src[i] == op[0] && src[i + 1] == op[1]) {
                    two = true;
                    break;
                }
            }
        }
        if (two) {
            i += 2;
            push(TokKind::Operator, start, i, sl, sls);
            continue;
        }
        i++;
        if (std::strchr("()[],;:.", c) != nullptr) {
            push(TokKind::Punct, start, i, sl, sls);
        } else {
            push(TokKind::Operator, start, i, sl, sls);
        }
    }
    return res;
}

std::vector<Token> Lex(std::string_view src) { return LexChecked(src).toks; }

// --- Structure ---------------------------------------------------------------------------------

namespace {

enum class FK { Block, Body, Sect, Uses, Routine, Hang, If, Paren };
enum class BK { Begin, Try, Case, Repeat, Asm, Init };

struct Frame {
    FK kind = FK::Block;
    BK block = BK::Begin;
    int level = 0;              // the level of the line that opened it (Hang/Paren: the inner level)
    bool routine_body = false;  // Block: the body of the Routine frame below it
    bool bodyless = false;      // Routine: `forward`/`external`, popped by the next `;`
    bool has_locals = false;    // Routine: a section or body was seen
    int line = 0;               // 0-based line of the token that opened it
    bool align = false;         // Paren: code follows the bracket on its line, so the lines inside keep their
                                // alignment and move with that line
    bool line_start = false;    // Paren: the bracket starts its line (an attribute or GUID line)
    bool label = false;         // Hang: after a case label, where a `begin` keeps the hanging level
};

struct State {
    std::vector<Frame> st;
    bool in_stmt = false;
    int stmt_indent = 0;
    int stmt_line = 0;  // the line the statement in progress starts on
    bool body_header = false;
    bool unit_interface = false;
};

struct IfSave {
    State start;
    State first_end;
    bool had_else = false;
};

bool IsCode(TokKind k) {
    return k != TokKind::Newline && k != TokKind::Comment && k != TokKind::DocComment && k != TokKind::Directive;
}

bool IsAssignOp(std::string_view t) { return t == ":=" || t == "+=" || t == "-=" || t == "*=" || t == "/="; }

class Formatter {
public:
    Formatter(std::string_view src, const std::vector<Token> &toks, const Options &opts)
        : src_(src), toks_(toks), opts_(opts) {}

    bool Run(std::string *out, std::string *error, int *error_line);

private:
    std::string_view src_;
    const std::vector<Token> &toks_;
    Options opts_;
    State s_;
    std::vector<IfSave> ifs_;
    std::string err_;
    int err_line_ = 0;

    // Per line: the level (-1: keep the line's own indentation), and for a comment's continuation lines the
    // line the comment starts on (-1 otherwise).
    std::vector<int> level_;
    std::vector<int> comment_of_;
    std::vector<int> pending_comments_;
    std::vector<char> cont_;  // the line starts inside a comment or directive that began above
    std::vector<int> follow_;
    std::vector<size_t> line_starts_;  // the line opening the aligned bracket this line is in (-1 when none)
    int cur_tok_line_ = 0;
    int cur_level_ = 0;

    void Fail(const std::string &msg, int line) {
        if (err_.empty()) {
            err_ = msg;
            err_line_ = line + 1;
        }
    }

    size_t NextCode(size_t i) const {
        for (size_t j = i + 1; j < toks_.size(); j++) {
            if (IsCode(toks_[j].kind)) return j;
        }
        return toks_.size();
    }
    bool LastOnLine(size_t i) const {
        for (size_t j = i + 1; j < toks_.size(); j++) {
            const TokKind k = toks_[j].kind;
            if (k == TokKind::Newline) return true;
            if (k == TokKind::Comment || k == TokKind::DocComment || k == TokKind::Directive) continue;
            return false;
        }
        return true;
    }
    std::string WordAt(size_t j) const {
        if (j >= toks_.size() || toks_[j].kind != TokKind::Identifier) return "";
        return Lower(toks_[j].text);
    }
    std::string_view TextAt(size_t j) const { return j < toks_.size() ? toks_[j].text : std::string_view(); }

    Frame *Top() { return s_.st.empty() ? nullptr : &s_.st.back(); }
    bool TopIs(FK k) const { return !s_.st.empty() && s_.st.back().kind == k; }
    void PopHangs() {
        while (!s_.st.empty() && (s_.st.back().kind == FK::Hang || s_.st.back().kind == FK::If)) s_.st.pop_back();
    }
    // The nearest frame that is not a Hang or If (nullptr when none).
    const Frame *Context() const {
        for (size_t k = s_.st.size(); k-- > 0;) {
            if (s_.st[k].kind != FK::Hang && s_.st[k].kind != FK::If) return &s_.st[k];
        }
        return nullptr;
    }
    int Inner() const {
        for (size_t k = s_.st.size(); k-- > 0;) {
            const Frame &f = s_.st[k];
            switch (f.kind) {
            case FK::If: continue;
            case FK::Hang:
            case FK::Paren: return f.level;
            default: return f.level + 1;
            }
        }
        return 0;
    }
    int StmtLevel() const {
        if (s_.in_stmt && !TopIs(FK::Paren) && !TopIs(FK::Uses)) return s_.stmt_indent + 1;
        return Inner();
    }
    void Push(FK k, int level, BK b = BK::Begin) {
        Frame f;
        f.kind = k;
        f.level = level;
        f.block = b;
        f.line = cur_tok_line_;
        s_.st.push_back(f);
    }
    size_t OrigLead(int line) const {
        size_t a = line_starts_[static_cast<size_t>(line)], k = a;
        while (k < src_.size() && (src_[k] == ' ' || src_[k] == '\t')) k++;
        return k - a;
    }
    bool InAsm() const { return TopIs(FK::Block) && s_.st.back().block == BK::Asm; }
    bool HeaderAt(size_t i, size_t prev) const;
    bool BodyOpener(size_t i, size_t prev) const;
    void Token(size_t i, size_t prev, bool first);
    void Directive(size_t i);
};

bool IsRoutineWord(const std::string &w) {
    return w == "procedure" || w == "function" || w == "constructor" || w == "destructor" || w == "operator";
}
bool IsSectionWord(const std::string &w) {
    return w == "type" || w == "var" || w == "const" || w == "label" || w == "resourcestring" || w == "threadvar";
}
bool IsVisibility(const std::string &w) {
    return w == "private" || w == "protected" || w == "public" || w == "published" || w == "strict" ||
           w == "automated";
}

// Whether token i (procedure/function/... or `class` before one) starts a routine header.
bool Formatter::HeaderAt(size_t i, size_t prev) const {
    std::string w = WordAt(i);
    if (w == "class") {
        if (!IsRoutineWord(WordAt(NextCode(i)))) return false;
    } else if (!IsRoutineWord(w)) {
        return false;
    }
    if (prev >= toks_.size()) return true;
    const std::string_view p = toks_[prev].text;
    const std::string pw = WordAt(prev);
    if (pw == "class" && w != "class") return false;  // handled at `class`
    if (p == "=" || p == ":" || p == "(" || p == "," || pw == "to" || pw == "of") return false;
    return true;
}

// Whether token i opens a class/record/object/interface body that ends with `end`.
bool Formatter::BodyOpener(size_t i, size_t prev) const {
    const std::string w = WordAt(i);
    const std::string pw = prev < toks_.size() ? WordAt(prev) : "";
    const std::string_view p = prev < toks_.size() ? toks_[prev].text : std::string_view();
    if (w == "record") return true;
    if (w == "object") return pw != "of";
    const bool after_eq = p == "=" || pw == "packed" || pw == "bitpacked";
    if (w == "type") return p == "=" && WordAt(NextCode(i)) == "helper";
    if (w != "class" && w != "interface" && w != "dispinterface" && w != "objcclass" && w != "objcprotocol" &&
        w != "objccategory")
        return false;
    if (!after_eq) return false;
    size_t j = NextCode(i);
    if (WordAt(j) == "of") return false;
    while (WordAt(j) == "abstract" || WordAt(j) == "sealed" || WordAt(j) == "external") j = NextCode(j);
    if (TextAt(j) == "(") {
        int depth = 0;
        for (; j < toks_.size(); j = NextCode(j)) {
            if (toks_[j].text == "(") depth++;
            if (toks_[j].text == ")" && --depth == 0) break;
        }
        j = NextCode(j);
    }
    return TextAt(j) != ";";
}

void Formatter::Directive(size_t i) {
    std::string d = Lower(toks_[i].text);
    size_t k = d[0] == '{' ? 2 : 3;
    size_t e = k;
    while (e < d.size() && std::isalpha(static_cast<unsigned char>(d[e]))) e++;
    const std::string name = d.substr(k, e - k);
    if (name == "if" || name == "ifdef" || name == "ifndef" || name == "ifopt") {
        IfSave save;
        save.start = s_;
        ifs_.push_back(std::move(save));
    } else if (name == "else" || name == "elseif") {
        if (!ifs_.empty()) {
            IfSave &save = ifs_.back();
            if (!save.had_else) {
                save.first_end = s_;
                save.had_else = true;
            }
            s_ = save.start;
        }
    } else if (name == "endif" || name == "ifend") {
        if (!ifs_.empty()) {
            if (ifs_.back().had_else) s_ = ifs_.back().first_end;
            ifs_.pop_back();
        }
    }
}

void Formatter::Token(size_t i, size_t prev, bool first) {
    const pasfmt::Token &t = toks_[i];
    const std::string w = t.kind == TokKind::Identifier ? Lower(t.text) : std::string();
    const std::string_view tx = t.text;
    int level = -2;  // computed below for a line's first token
    int open_level = -1;
    bool clears = false;        // ends the statement in progress
    bool hang_after = false;    // a `then`/`do`/`else`/label at the end of the line hangs the next one
    bool label = false;
    bool routine_body = false;

    // Inside an asm block only its `end` counts.
    const Frame *ctx = Context();
    if (InAsm() && w != "end") {
        if (first) level_[static_cast<size_t>(t.line)] = -1;
        return;
    }

    if (TopIs(FK::Paren)) {
        if (first && Top()->align) follow_[static_cast<size_t>(t.line)] = Top()->line;
        if (tx == ")" || tx == "]") {
            level = Top()->level - 1;
            // `[Attribute]` or `['{GUID}']` alone on a line ends no statement but starts none either.
            if (tx == "]" && Top()->line_start && LastOnLine(i)) clears = true;
            s_.st.pop_back();
        } else {
            level = StmtLevel();
        }
    } else if (tx == ")" || tx == "]") {
        Fail(std::string("unbalanced '") + std::string(tx) + "'", t.line);
        level = Inner();
    } else if (w == "end") {
        PopHangs();
        const bool dot = TextAt(NextCode(i)) == ".";
        while (TopIs(FK::Sect) || TopIs(FK::Uses) || (dot && TopIs(FK::Routine))) s_.st.pop_back();
        if (TopIs(FK::Block) || TopIs(FK::Body)) {
            level = Top()->level;
            const bool body = Top()->routine_body;
            s_.st.pop_back();
            if (body && TopIs(FK::Routine)) s_.st.pop_back();
        } else if (dot || s_.st.empty()) {
            level = 0;
            if (!dot) Fail("'end' with no open block", t.line);
        } else {
            Fail("'end' with no open block", t.line);
            level = Inner();
        }
        if (dot) s_.st.clear();
        clears = true;
    } else if (w == "until") {
        PopHangs();
        if (TopIs(FK::Block) && Top()->block == BK::Repeat) {
            level = Top()->level;
            s_.st.pop_back();
        } else {
            Fail("'until' with no 'repeat'", t.line);
            level = Inner();
        }
    } else if (w == "except" || w == "finally") {
        PopHangs();
        if (TopIs(FK::Block) && Top()->block == BK::Try) {
            level = Top()->level;
        } else {
            Fail("'" + w + "' with no 'try'", t.line);
            level = Inner();
        }
        clears = true;
    } else if (w == "else" || (w == "otherwise" && ctx != nullptr && ctx->kind == FK::Block && ctx->block == BK::Case)) {
        while (TopIs(FK::Hang)) s_.st.pop_back();
        if (TopIs(FK::If)) {
            level = Top()->level;
            s_.st.pop_back();
            hang_after = true;
        } else if (TopIs(FK::Block) && (Top()->block == BK::Case || Top()->block == BK::Try)) {
            level = Top()->level;
        } else {
            level = Inner();
            hang_after = true;
        }
        clears = true;
    } else if (w == "begin" || (w == "asm" && (TopIs(FK::Routine) || TopIs(FK::Sect)))) {
        if (TopIs(FK::Hang)) {
            // After a case label both styles are common: `begin` under the label or one level in; the
            // source's choice is kept.
            level = Top()->level - 1;
            if (Top()->label && OrigLead(t.line) > OrigLead(Top()->line)) level = Top()->level;
            s_.st.pop_back();
            open_level = level;
        } else {
            while (TopIs(FK::Sect) || TopIs(FK::Uses)) s_.st.pop_back();
            if (TopIs(FK::Routine)) {
                level = Top()->level;
                open_level = level;
                routine_body = true;
            } else if (s_.st.empty()) {
                level = 0;
                open_level = 0;
            } else {
                level = StmtLevel();
            }
        }
        clears = true;
    } else if ((w == "try" || w == "repeat" || w == "asm" || w == "case") &&
               !(ctx != nullptr && (ctx->kind == FK::Body))) {
        level = StmtLevel();
        clears = w != "case";
    } else if (IsVisibility(w) && ctx != nullptr && ctx->kind == FK::Body && TopIs(FK::Body)) {
        level = Top()->level;
        clears = true;
    } else if (w == "interface" && !(prev < toks_.size() && toks_[prev].text == "=")) {
        s_.st.clear();
        s_.unit_interface = true;
        level = 0;
        clears = true;
    } else if (w == "implementation") {
        s_.st.clear();
        s_.unit_interface = false;
        level = 0;
        clears = true;
    } else if (w == "initialization" || w == "finalization") {
        s_.st.clear();
        level = 0;
        Push(FK::Block, 0, BK::Init);
        clears = true;
    } else if ((w == "program" || w == "unit" || w == "library" || w == "package") && s_.st.empty() && first) {
        level = 0;
    } else if ((IsSectionWord(w) || w == "uses") && !(w == "type" && prev < toks_.size() && toks_[prev].text == "=") &&
               !(ctx != nullptr && (ctx->kind == FK::Body || ctx->kind == FK::Block))) {
        while (TopIs(FK::Sect) || TopIs(FK::Uses)) s_.st.pop_back();
        PopHangs();
        while (TopIs(FK::Sect) || TopIs(FK::Uses)) s_.st.pop_back();
        level = TopIs(FK::Routine) ? Top()->level : (s_.st.empty() ? 0 : Inner());
        if (TopIs(FK::Routine)) Top()->has_locals = true;
        Push(w == "uses" ? FK::Uses : FK::Sect, level);
        clears = true;
    } else if (HeaderAt(i, prev) && !(ctx != nullptr && (ctx->kind == FK::Body || ctx->kind == FK::Block))) {
        while (TopIs(FK::Sect) || TopIs(FK::Uses)) s_.st.pop_back();
        PopHangs();
        while (TopIs(FK::Sect) || TopIs(FK::Uses)) s_.st.pop_back();
        if (TopIs(FK::Routine)) {
            level = Top()->level + 1;
            Top()->has_locals = true;
            Push(FK::Routine, level);
        } else if (s_.unit_interface) {
            level = s_.st.empty() ? 0 : Inner();
        } else {
            level = s_.st.empty() ? 0 : Inner();
            Push(FK::Routine, level);
        }
    } else if ((w == "forward" || w == "external") && TopIs(FK::Routine) && !Top()->has_locals && prev < toks_.size() &&
               toks_[prev].text == ";") {
        Top()->bodyless = true;
        level = Inner();
    } else {
        level = StmtLevel();
    }

    if (first) {
        if (level < 0) level = 0;
        level_[static_cast<size_t>(t.line)] = level;
        cur_level_ = level;
        if (!s_.in_stmt || clears) {
            s_.stmt_indent = level;
            s_.stmt_line = t.line;
        }
        // Comment lines just above take this line's level, unless it closes a block.
        const bool closer = w == "end" || w == "until" || w == "except" || w == "finally";
        if (!closer) {
            for (int l : pending_comments_) level_[static_cast<size_t>(l)] = level;
        }
        pending_comments_.clear();
    }

    // Post: open frames.
    if (w == "begin" || (w == "asm" && !(ctx != nullptr && ctx->kind == FK::Body))) {
        const int bl = open_level >= 0 ? open_level : (first ? level : s_.stmt_indent);
        Push(FK::Block, bl, w == "asm" ? BK::Asm : BK::Begin);
        Top()->routine_body = routine_body;
        if (routine_body && s_.st.size() >= 2) s_.st[s_.st.size() - 2].has_locals = true;
    } else if ((w == "try" || w == "repeat" || w == "case") && !(ctx != nullptr && ctx->kind == FK::Body)) {
        const int bl = first ? level : s_.stmt_indent;
        Push(FK::Block, bl, w == "try" ? BK::Try : (w == "repeat" ? BK::Repeat : BK::Case));
    } else if (w == "if") {
        Push(FK::If, first ? level : s_.stmt_indent);
    } else if (BodyOpener(i, prev)) {
        Push(FK::Body, first ? level : s_.stmt_indent);
        s_.body_header = true;
        clears = true;
    } else if (tx == "(" || tx == "[") {
        Push(FK::Paren, cur_level_ + 1);
        Top()->align = !LastOnLine(i);
        Top()->line_start = first;
    } else if (tx == ";") {
        PopHangs();
        if (TopIs(FK::Uses)) s_.st.pop_back();
        if (TopIs(FK::Routine) && Top()->bodyless) s_.st.pop_back();
        clears = true;
    } else if (tx == ":" && TopIs(FK::Block) && Top()->block == BK::Case) {
        clears = true;
        hang_after = true;
        label = true;
    } else if (w == "then" || w == "do" || w == "of" || w == "except" || w == "finally" || w == "otherwise") {
        clears = true;
        hang_after = w == "then" || w == "do";
    }

    if (clears) {
        s_.in_stmt = false;
    } else if (!s_.body_header) {
        s_.in_stmt = true;
    }
    if (hang_after && LastOnLine(i)) {
        Push(FK::Hang, s_.stmt_indent + 1);
        Top()->label = label;
        Top()->line = s_.stmt_line;
    }
}

bool Formatter::Run(std::string *out, std::string *error, int *error_line) {
    const int nlines = static_cast<int>(std::count(src_.begin(), src_.end(), '\n')) + 1;
    level_.assign(static_cast<size_t>(nlines), -1);
    comment_of_.assign(static_cast<size_t>(nlines), -1);
    cont_.assign(static_cast<size_t>(nlines), 0);
    follow_.assign(static_cast<size_t>(nlines), -1);
    line_starts_.assign(1, 0);
    for (size_t k = 0; k < src_.size(); k++) {
        if (src_[k] == '\n') line_starts_.push_back(k + 1);
    }
    size_t prev = toks_.size();
    int seen_line = -1;
    for (size_t i = 0; i < toks_.size(); i++) {
        const pasfmt::Token &t = toks_[i];
        if (t.kind == TokKind::Newline) {
            if (s_.body_header) s_.in_stmt = false;
            s_.body_header = false;
            continue;
        }
        cur_tok_line_ = t.line;
        bool first = t.line != seen_line && !cont_[static_cast<size_t>(t.line)];
        seen_line = t.line;
        if (t.kind == TokKind::Comment || t.kind == TokKind::DocComment || t.kind == TokKind::Directive) {
            for (int l = t.line + 1; l <= t.end_line && l < nlines; l++) {
                cont_[static_cast<size_t>(l)] = 1;
                if (t.kind != TokKind::Directive) comment_of_[static_cast<size_t>(l)] = t.line;
            }
            if (t.kind == TokKind::Directive) {
                Directive(i);
            } else if (first && !InAsm()) {
                if (TopIs(FK::Paren) && Top()->align) follow_[static_cast<size_t>(t.line)] = Top()->line;
                level_[static_cast<size_t>(t.line)] = StmtLevel();
                cur_level_ = level_[static_cast<size_t>(t.line)];
                pending_comments_.push_back(t.line);
            }
            continue;
        }
        Token(i, prev, first);
        prev = i;
    }
    if (err_.empty()) {
        for (auto it = s_.st.rbegin(); it != s_.st.rend(); ++it) {
            const Frame &f = *it;
            if (f.kind == FK::Block || f.kind == FK::Body || f.kind == FK::Paren) {
                Fail(f.kind == FK::Paren ? "unclosed bracket" : "block with no 'end'", f.line);
                break;
            }
        }
    }
    if (!err_.empty()) {
        *error = err_;
        *error_line = err_line_;
        return false;
    }

    // Line starts.
    std::vector<size_t> starts{0};
    for (size_t k = 0; k < src_.size(); k++) {
        if (src_[k] == '\n') starts.push_back(k + 1);
    }
    auto line_text = [&](int l) {
        const size_t a = starts[static_cast<size_t>(l)];
        size_t b = static_cast<size_t>(l) + 1 < starts.size() ? starts[static_cast<size_t>(l) + 1] - 1 : src_.size();
        return src_.substr(a, b - a);
    };
    auto rstrip = [](std::string &x) {
        while (!x.empty() && (x.back() == ' ' || x.back() == '\t' || x.back() == '\r' || x.back() == '\f' ||
                              x.back() == '\v'))
            x.pop_back();
    };
    auto lead = [](std::string_view x) {
        size_t k = 0;
        while (k < x.size() && (x[k] == ' ' || x[k] == '\t')) k++;
        return k;
    };

    // Tokens by line.
    std::vector<size_t> first_tok(static_cast<size_t>(nlines), toks_.size());
    for (size_t i = toks_.size(); i-- > 0;) {
        if (toks_[i].kind != TokKind::Newline) first_tok[static_cast<size_t>(toks_[i].line)] = i;
    }

    std::vector<std::string> lines(static_cast<size_t>(nlines));
    std::vector<int> delta(static_cast<size_t>(nlines), 0);
    for (int l = 0; l < nlines; l++) {
        const std::string_view raw = line_text(l);
        std::string &o = lines[static_cast<size_t>(l)];
        if (cont_[static_cast<size_t>(l)]) continue;  // below, once the comment's first line is placed
        if (raw.find_first_not_of(" \t\r\f\v") == std::string_view::npos) {
            o.clear();
            continue;
        }
        const int lv = level_[static_cast<size_t>(l)];
        if (lv < 0) {
            o = std::string(raw);
            rstrip(o);
            continue;
        }
        const int fl = follow_[static_cast<size_t>(l)];
        if (fl >= 0) {
            const int col = static_cast<int>(lead(raw)) + delta[static_cast<size_t>(fl)];
            o.assign(static_cast<size_t>(std::max(0, col)), ' ');
        } else {
            o.assign(static_cast<size_t>(lv * opts_.indent), ' ');
        }
        delta[static_cast<size_t>(l)] = static_cast<int>(o.size()) - static_cast<int>(lead(raw));
        size_t prev_end = std::string_view::npos;
        const pasfmt::Token *pt = nullptr;
        for (size_t i = first_tok[static_cast<size_t>(l)]; i < toks_.size() && toks_[i].kind != TokKind::Newline; i++) {
            const pasfmt::Token &t = toks_[i];
            if (prev_end != std::string_view::npos) {
                std::string gap(src_.substr(prev_end, t.offset - prev_end));
                const bool blank = gap.find_first_not_of(" \t") == std::string::npos;
                const bool pc = pt->kind == TokKind::Comment || pt->kind == TokKind::DocComment ||
                                pt->kind == TokKind::Directive;
                const bool word = pt->kind == TokKind::Identifier || pt->kind == TokKind::Number ||
                                  pt->kind == TokKind::String || pt->kind == TokKind::Char || pt->text == ")" ||
                                  pt->text == "]";
                if (blank && !pc && word && (t.text == "," || t.text == ";")) {
                    gap.clear();
                } else if (gap.empty() && pt->text == "," && t.text != "," && t.text != ";" && t.text != ")" &&
                           t.text != "]") {
                    gap = " ";
                } else if (gap.empty() && (IsAssignOp(pt->text) || IsAssignOp(t.text))) {
                    gap = " ";
                }
                o += gap;
            }
            std::string_view tt = t.text;
            const size_t nl = tt.find('\n');
            if (nl != std::string_view::npos) tt = tt.substr(0, nl);
            o += tt;
            prev_end = t.offset + t.text.size();
            pt = &t;
            if (nl != std::string_view::npos) break;
        }
        rstrip(o);
    }
    // A comment's continuation lines move with its first line, when they all can.
    for (int l = 0; l < nlines; l++) {
        if (!cont_[static_cast<size_t>(l)]) continue;
        const int head = comment_of_[static_cast<size_t>(l)];
        int d = head >= 0 ? delta[static_cast<size_t>(head)] : 0;
        if (d < 0) {
            for (int k = head + 1; k < nlines && comment_of_[static_cast<size_t>(k)] == head; k++) {
                const std::string_view r = line_text(k);
                size_t sp = 0;
                while (sp < r.size() && r[sp] == ' ') sp++;
                if (sp < r.size() && static_cast<int>(sp) < -d && r.find_first_not_of(" \t\r") != std::string_view::npos) {
                    d = 0;
                    break;
                }
            }
        }
        std::string o(line_text(l));
        rstrip(o);
        if (!o.empty()) {
            if (d > 0) o.insert(0, static_cast<size_t>(d), ' ');
            if (d < 0) o.erase(0, static_cast<size_t>(-d));
        }
        lines[static_cast<size_t>(l)] = o;
    }
    while (!lines.empty() && lines.back().empty()) lines.pop_back();
    out->clear();
    for (const std::string &x : lines) {
        *out += x;
        *out += '\n';
    }
    return true;
}

std::string Squeeze(std::string_view s) {
    std::string o;
    for (char c : s) {
        if (c != ' ' && c != '\t' && c != '\r' && c != '\n' && c != '\f' && c != '\v') o += c;
    }
    return o;
}

}  // namespace

Result Format(std::string_view src, const Options &opts) {
    Result r;
    r.text = std::string(src);
    LexResult lx = LexChecked(src);
    if (!lx.error.empty()) {
        r.error = lx.error;
        r.error_line = lx.error_line + 1;
        return r;
    }
    Options o = opts;
    if (o.indent <= 0 || o.indent > 16) o.indent = 2;
    Formatter f(src, lx.toks, o);
    std::string out;
    if (!f.Run(&out, &r.error, &r.error_line)) return r;
    // The output must hold the same tokens.
    const std::vector<Token> a = lx.toks, b = Lex(out);
    size_t i = 0, j = 0;
    while (true) {
        while (i < a.size() && a[i].kind == TokKind::Newline) i++;
        while (j < b.size() && b[j].kind == TokKind::Newline) j++;
        if (i >= a.size() || j >= b.size()) break;
        const bool comment = a[i].kind == TokKind::Comment || a[i].kind == TokKind::DocComment;
        if (a[i].kind != b[j].kind || (comment ? Squeeze(a[i].text) != Squeeze(b[j].text) : a[i].text != b[j].text)) {
            r.error = "formatting would change the code here (mep's formatter refused)";
            r.error_line = a[i].line + 1;
            return r;
        }
        i++;
        j++;
    }
    if (i < a.size() || j < b.size()) {
        r.error = "formatting would change the code (mep's formatter refused)";
        return r;
    }
    r.ok = true;
    r.text = std::move(out);
    return r;
}

}  // namespace pasfmt
