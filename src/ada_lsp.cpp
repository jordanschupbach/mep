// The analysis half of mep's own Ada language server (ada_lsp.h).
#include "ada_lsp.h"

#include <tree_sitter/api.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <set>
#include <sstream>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

#if !defined(_WIN32)
#include <sys/wait.h>
#include <unistd.h>
#endif

extern "C" const TSLanguage *tree_sitter_ada(void);

namespace fs = std::filesystem;

namespace {

// --- Small helpers ----------------------------------------------------------------------------

std::string Trim(std::string_view s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) a++;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) b--;
    return std::string(s.substr(a, b - a));
}

// Runs of whitespace collapsed to one space.
std::string Collapse(std::string_view s) {
    std::string out;
    bool space = false;
    for (char c : s) {
        if (std::isspace(static_cast<unsigned char>(c))) {
            space = !out.empty();
            continue;
        }
        if (space) out += ' ';
        space = false;
        out += c;
    }
    return out;
}

std::string Lower(std::string_view s) {
    std::string out(s);
    for (char &c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

bool StartsWith(std::string_view s, std::string_view p) { return s.size() >= p.size() && s.compare(0, p.size(), p) == 0; }
bool EndsWith(std::string_view s, std::string_view p) {
    return s.size() >= p.size() && s.compare(s.size() - p.size(), p.size(), p) == 0;
}

bool LowerStartsWith(std::string_view s, std::string_view p) {
    if (s.size() < p.size()) return false;
    for (size_t i = 0; i < p.size(); i++) {
        if (std::tolower(static_cast<unsigned char>(s[i])) != std::tolower(static_cast<unsigned char>(p[i]))) return false;
    }
    return true;
}

bool IsIdentChar(unsigned char c) { return std::isalnum(c) || c == '_' || c >= 0x80; }

std::string LastSegment(const std::string &name) {
    const size_t dot = name.rfind('.');
    return dot == std::string::npos ? name : name.substr(dot + 1);
}

std::string Prefix(const std::string &name) {
    const size_t dot = name.rfind('.');
    return dot == std::string::npos ? std::string() : name.substr(0, dot);
}

// --- The lexer ---------------------------------------------------------------------------------

enum class TK { Ident, Number, String, Char, Comment, Newline, Punct };

struct Token {
    TK kind = TK::Punct;
    std::string_view text;
    size_t offset = 0;
    int line = 0, col = 0;
};

const std::unordered_set<std::string> &Reserved() {
    static const std::unordered_set<std::string> k = {
        "abort",     "abs",      "abstract",  "accept",     "access",   "aliased",      "all",       "and",
        "array",     "at",       "begin",     "body",       "case",     "constant",     "declare",   "delay",
        "delta",     "digits",   "do",        "else",       "elsif",    "end",          "entry",     "exception",
        "exit",      "for",      "function",  "generic",    "goto",     "if",           "in",        "interface",
        "is",        "limited",  "loop",      "mod",        "new",      "not",          "null",      "of",
        "or",        "others",   "out",       "overriding", "package",  "parallel",     "pragma",    "private",
        "procedure", "protected", "raise",    "range",      "record",   "rem",          "renames",   "requeue",
        "return",    "reverse",  "select",    "separate",   "some",     "subtype",      "synchronized", "tagged",
        "task",      "terminate", "then",     "type",       "until",    "use",          "when",      "while",
        "with",      "xor",
    };
    return k;
}

bool IsReservedWord(std::string_view w) { return Reserved().count(Lower(w)) != 0; }

bool IsCodeTok(const Token &t) { return t.kind != TK::Newline && t.kind != TK::Comment; }

std::vector<Token> Lex(std::string_view s) {
    std::vector<Token> out;
    out.reserve(s.size() / 4 + 16);
    int line = 0;
    size_t line_start = 0;
    const size_t n = s.size();
    int prev_sig = -1;  // the last code token
    auto push = [&](TK kind, size_t a, size_t b) {
        Token t;
        t.kind = kind;
        t.text = s.substr(a, b - a);
        t.offset = a;
        t.line = line;
        t.col = static_cast<int>(a - line_start);
        out.push_back(t);
        if (IsCodeTok(t)) prev_sig = static_cast<int>(out.size()) - 1;
    };
    size_t i = 0;
    while (i < n) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c == '\n') {
            push(TK::Newline, i, i + 1);
            line++;
            line_start = i + 1;
            i++;
            continue;
        }
        if (c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v') {
            i++;
            continue;
        }
        if (c == '-' && i + 1 < n && s[i + 1] == '-') {
            size_t j = i;
            while (j < n && s[j] != '\n') j++;
            size_t e = j;
            while (e > i && (s[e - 1] == '\r' || s[e - 1] == ' ' || s[e - 1] == '\t')) e--;
            push(TK::Comment, i, e);
            i = j;
            continue;
        }
        if (std::isalpha(c) || c >= 0x80 || c == '_') {
            size_t j = i + 1;
            while (j < n && IsIdentChar(static_cast<unsigned char>(s[j]))) j++;
            push(TK::Ident, i, j);
            i = j;
            continue;
        }
        if (std::isdigit(c)) {
            size_t j = i;
            while (j < n && (std::isdigit(static_cast<unsigned char>(s[j])) || s[j] == '_')) j++;
            if (j < n && (s[j] == '#' || s[j] == ':') && j + 1 < n &&
                std::isxdigit(static_cast<unsigned char>(s[j + 1]))) {
                const char mark = s[j];
                size_t k = j + 1;
                while (k < n && (std::isxdigit(static_cast<unsigned char>(s[k])) || s[k] == '_' || s[k] == '.')) k++;
                if (k < n && s[k] == mark) j = k + 1;
            } else if (j + 1 < n && s[j] == '.' && std::isdigit(static_cast<unsigned char>(s[j + 1]))) {
                j++;
                while (j < n && (std::isdigit(static_cast<unsigned char>(s[j])) || s[j] == '_')) j++;
            }
            if (j < n && (s[j] == 'e' || s[j] == 'E')) {
                size_t k = j + 1;
                if (k < n && (s[k] == '+' || s[k] == '-')) k++;
                if (k < n && std::isdigit(static_cast<unsigned char>(s[k]))) {
                    while (k < n && (std::isdigit(static_cast<unsigned char>(s[k])) || s[k] == '_')) k++;
                    j = k;
                }
            }
            push(TK::Number, i, j);
            i = j;
            continue;
        }
        if (c == '"') {
            size_t j = i + 1;
            while (j < n && s[j] != '\n') {
                if (s[j] == '"') {
                    if (j + 1 < n && s[j + 1] == '"') {
                        j += 2;
                        continue;
                    }
                    j++;
                    break;
                }
                j++;
            }
            push(TK::String, i, j);
            i = j;
            continue;
        }
        if (c == '\'') {
            // A tick (X'Image, T'(...)) after a name, `)`, `]` or `all`; else a character literal.
            bool tick = false;
            if (prev_sig >= 0) {
                const Token &p = out[static_cast<size_t>(prev_sig)];
                if (p.kind == TK::Ident) {
                    const std::string lw = Lower(p.text);
                    tick = !Reserved().count(lw) || lw == "all";
                } else if (p.text == ")" || p.text == "]") {
                    tick = true;
                }
            }
            if (!tick && i + 2 < n) {
                size_t j = i + 2;
                if (static_cast<unsigned char>(s[i + 1]) >= 0x80) {
                    while (j < n && (static_cast<unsigned char>(s[j]) & 0xC0) == 0x80) j++;
                }
                if (j < n && s[j] == '\'') {
                    push(TK::Char, i, j + 1);
                    i = j + 1;
                    continue;
                }
            }
            push(TK::Punct, i, i + 1);
            i++;
            continue;
        }
        if (i + 1 < n) {
            const char d = s[i + 1];
            const bool two = (c == '=' && d == '>') || (c == '.' && d == '.') || (c == '*' && d == '*') ||
                             (c == ':' && d == '=') || (c == '/' && d == '=') || (c == '>' && d == '=') ||
                             (c == '<' && d == '=') || (c == '<' && d == '<') || (c == '>' && d == '>') ||
                             (c == '<' && d == '>');
            if (two) {
                push(TK::Punct, i, i + 2);
                i += 2;
                continue;
            }
        }
        push(TK::Punct, i, i + 1);
        i++;
    }
    return out;
}

// --- Declarations -----------------------------------------------------------------------------

enum class DK {
    Package, Instance, Procedure, Function, Entry, Task, Protected, Type, Subtype, Component, Object, Constant,
    Exception, Value,
};

bool IsTypeKind(DK k) { return k == DK::Type || k == DK::Subtype || k == DK::Task || k == DK::Protected; }
bool IsSubprogramKind(DK k) { return k == DK::Procedure || k == DK::Function || k == DK::Entry; }
bool IsPackageKind(DK k) { return k == DK::Package || k == DK::Instance; }

const char *KindWord(DK k) {
    switch (k) {
    case DK::Package: return "package";
    case DK::Instance: return "package";
    case DK::Procedure: return "procedure";
    case DK::Function: return "function";
    case DK::Entry: return "entry";
    case DK::Task: return "task";
    case DK::Protected: return "protected";
    case DK::Type: return "type";
    case DK::Subtype: return "subtype";
    case DK::Component: return "component";
    case DK::Object: return "object";
    case DK::Constant: return "constant";
    case DK::Exception: return "exception";
    case DK::Value: return "value";
    }
    return "";
}

struct Param {
    std::string name;
    std::string mode;  // in, out, in out, access, aliased, ""
    std::string type;
    std::string def;   // default value
    std::string Text() const {
        std::string s = name + " :";
        if (!mode.empty()) s += " " + mode;
        if (!type.empty()) s += " " + type;
        if (!def.empty()) s += " := " + def;
        return s;
    }
};

struct Decl {
    DK kind = DK::Object;
    std::string name;               // as written
    std::string lname;              // lower case
    std::string container;          // lower-case qualified key of the enclosing package, subprogram or type
    std::string display_container;  // the container as written
    std::string signature;
    std::string type;               // an object's or component's subtype, a function's result, a subtype's
                                    // target, an instance's generic, a renaming's renamed package
    std::vector<Param> params;
    bool has_params = false;
    std::string def;                // a type's definition: record enum derived private access array
                                    // interface scalar task protected
    std::string parent;             // a derived type's parent (as written)
    std::string designated;         // an access type's designated subtype (as written)
    std::string element;            // an array type's component subtype
    std::string enum_of;            // an enumeration literal's type key
    std::string first;              // a subprogram's first parameter type, lower-case bare name
    std::string doc;                // the GNATdoc comment, raw
    bool tagged = false;
    bool body = false;              // a subprogram, package, task or protected body
    bool member = false;            // a record component, discriminant, entry or protected operation
    bool in_private = false;        // declared in a package's private part
    bool generic = false;
    int line = 0, col = 0, end_col = 0;
    int end_line = 0;               // the last line of the declaration
    int depth = 0;                  // nesting for the outline
};

std::string KeyOf(const Decl &d) { return d.container.empty() ? d.lname : d.container + "." + d.lname; }

std::string Qualified(const Decl &d) {
    return d.display_container.empty() ? d.name : d.display_container + "." + d.name;
}

struct FileDecls {
    std::string path;
    std::string real;
    std::string unit;  // lower-case qualified name of the first library unit
    std::vector<Decl> decls;
    std::unordered_map<std::string, std::vector<int>> by_name;       // lname -> decls
    std::unordered_map<std::string, std::vector<int>> by_container;  // container -> decls
    std::unordered_map<std::string, std::vector<int>> by_first;      // first parameter's type -> subprograms
    void BuildMaps() {
        by_name.clear();
        by_container.clear();
        by_first.clear();
        for (size_t i = 0; i < decls.size(); i++) {
            const Decl &d = decls[i];
            by_name[d.lname].push_back(static_cast<int>(i));
            by_container[d.container].push_back(static_cast<int>(i));
            if (IsSubprogramKind(d.kind) && !d.first.empty() && !d.body) by_first[d.first].push_back(static_cast<int>(i));
        }
    }
};

// A local of a subprogram (parameter, object, loop parameter); a Decl elsewhere.
struct Local {
    std::string name, lname, type;
    bool param = false;
    size_t decl_tok = 0;              // token index of its name
    size_t scope_s = 0, scope_e = 0;  // token range of its scope
};

// A subprogram (or task, entry, package) body: its token range and what its names see.
struct Frame {
    size_t s = 0, e = 0;    // token indices: header start .. final `;`
    std::string key;        // the body's own key (container of its nested declarations)
    std::string result;     // a function's result type
    int decl = -1;          // the body's Decl
};

// The bare type a subtype indication names, lower case: `not null access Data_Frame_Record'Class`
// -> data_frame_record, `Datamunge.Data_Frame` -> datamunge.data_frame, `String (1 .. 3)` -> string.
std::string Nominal(const std::string &type_in) {
    std::string t = Lower(Trim(type_in));
    for (bool again = true; again;) {
        again = false;
        for (const char *w : {"not null ", "access ", "all ", "constant ", "aliased ", "in out ", "in ", "out ",
                              "protected ", "limited "}) {
            if (StartsWith(t, w)) {
                t = Trim(t.substr(std::strlen(w)));
                again = true;
            }
        }
    }
    std::string out;
    for (char c : t) {
        if (c == '(' || c == ' ' || c == '\'' || c == ';' || c == '[') break;
        out += c;
    }
    return out;
}

// --- GNATdoc comments -> Markdown ---------------------------------------------------------------

// The comment's text: `--` and up to two spaces after it removed (`--  text`), the rest kept.
std::string CommentText(std::string_view c) {
    if (StartsWith(c, "--")) c.remove_prefix(2);
    for (int i = 0; i < 2 && !c.empty() && c[0] == ' '; i++) c.remove_prefix(1);
    return std::string(c);
}

// Tidies blank runs: at most one blank line, no trailing spaces (code blocks kept as written).
std::string TidyMarkdown(const std::string &s) {
    std::istringstream in(s);
    std::string line, out;
    int blank = 0;
    bool code = false;
    while (std::getline(in, line)) {
        if (StartsWith(Trim(line), "```")) code = !code;
        std::string t = code && !StartsWith(Trim(line), "```") ? line : Trim(line);
        while (!t.empty() && t.back() == ' ') t.pop_back();
        if (t.empty()) {
            if (++blank > 1 || out.empty()) continue;
        } else {
            blank = 0;
        }
        out += t + "\n";
    }
    while (!out.empty() && out.back() == '\n') out.pop_back();
    return out;
}

// A GNATdoc comment as Markdown: its text, lines indented past the comment's own margin as code
// blocks, and the @param / @return / @exception tags (and their continuation lines) as lists.
std::string RenderDoc(const std::string &raw) {
    if (raw.empty()) return "";
    std::vector<std::string> lines;
    {
        std::istringstream in(raw);
        std::string l;
        while (std::getline(in, l)) lines.push_back(l);
    }
    std::string body, params, returns, raises, other;
    std::string *cur = nullptr;  // the tag a continuation line extends
    bool in_code = false;
    std::vector<std::string> code;
    auto flush_code = [&]() {
        if (code.empty()) return;
        size_t indent = std::string::npos;
        for (const std::string &c : code) {
            if (Trim(c).empty()) continue;
            size_t k = 0;
            while (k < c.size() && c[k] == ' ') k++;
            indent = std::min(indent, k);
        }
        while (!code.empty() && Trim(code.back()).empty()) code.pop_back();
        body += "\n```\n";
        for (const std::string &c : code) body += (indent != std::string::npos && c.size() >= indent ? c.substr(indent) : Trim(c)) + "\n";
        body += "```\n\n";
        code.clear();
    };
    for (const std::string &l : lines) {
        const std::string t = Trim(l);
        const bool indented = StartsWith(l, "   ") && !t.empty();
        if (StartsWith(t, "@")) {
            flush_code();
            in_code = false;
            size_t sp = t.find(' ');
            const std::string tag = Lower(t.substr(1, sp == std::string::npos ? std::string::npos : sp - 1));
            std::string rest = sp == std::string::npos ? "" : Trim(t.substr(sp + 1));
            if (tag == "param" || tag == "exception" || tag == "field" || tag == "value" || tag == "raise") {
                const size_t sp2 = rest.find(' ');
                const std::string name = sp2 == std::string::npos ? rest : rest.substr(0, sp2);
                const std::string text = sp2 == std::string::npos ? "" : Trim(rest.substr(sp2 + 1));
                std::string &list = (tag == "exception" || tag == "raise") ? raises : params;
                list += "- `" + name + "`" + (text.empty() ? "" : " — " + text) + "\n";
                cur = &list;
            } else if (tag == "return") {
                returns += rest;
                cur = &returns;
            } else if (tag == "summary" || tag == "description") {
                body += rest + "\n";
                cur = nullptr;
            } else {
                other += "**@" + tag + "** " + rest + "\n";
                cur = &other;
            }
            continue;
        }
        if (cur && !t.empty()) {
            // A tag's continuation line.
            if (cur == &returns) {
                returns += " " + t;
            } else if (!cur->empty() && cur->back() == '\n') {
                cur->back() = ' ';
                *cur += t + "\n";
            }
            continue;
        }
        if (t.empty()) {
            cur = nullptr;
            if (in_code) {
                code.push_back("");
            } else {
                body += "\n";
            }
            continue;
        }
        if (indented) {
            in_code = true;
            code.push_back(l);
            continue;
        }
        if (in_code) {
            flush_code();
            in_code = false;
        }
        body += l + "\n";
    }
    flush_code();
    std::string out = body;
    if (!params.empty()) out += "\n**Parameters**\n\n" + params;
    if (!returns.empty()) out += "\n**Returns** " + Collapse(returns) + "\n";
    if (!raises.empty()) out += "\n**Raises**\n\n" + raises;
    if (!other.empty()) out += "\n" + other;
    return TidyMarkdown(out);
}

// The first sentence of the doc's first paragraph.
std::string FirstSentence(const std::string &raw) {
    std::string para;
    std::istringstream in(raw);
    std::string line;
    while (std::getline(in, line)) {
        const std::string t = Trim(line);
        if (t.empty()) {
            if (!para.empty()) break;
            continue;
        }
        if (StartsWith(t, "@") || StartsWith(line, "   ")) break;
        if (!para.empty()) para += ' ';
        para += t;
    }
    for (size_t i = 0; i + 1 < para.size(); i++) {
        if (para[i] == '.' && para[i + 1] == ' ') return para.substr(0, i + 1);
    }
    return para;
}

// --- The declaration walk ---------------------------------------------------------------------

class Extractor {
public:
    Extractor(const std::vector<Token> &toks, FileDecls *out, bool want_locals)
        : toks_(toks), out_(out), want_locals_(want_locals) {
        sig_.reserve(toks.size() / 2 + 1);
        for (size_t i = 0; i < toks.size(); i++) {
            if (IsCodeTok(toks[i])) sig_.push_back(i);
        }
        lw_.resize(sig_.size());
        for (size_t k = 0; k < sig_.size(); k++) {
            const Token &t = toks_[sig_[k]];
            lw_[k] = t.kind == TK::Ident ? Lower(t.text) : std::string(t.text);
        }
    }

    std::vector<Local> locals;
    std::vector<Frame> frames;

    void Run() {
        p_ = 0;
        const size_t n = sig_.size();
        while (p_ < n) {
            const size_t before = p_;
            std::string container;
            if (W(p_) == "separate" && T(p_ + 1) == "(") {
                const size_t close = SkipTo(p_ + 1, ")");
                container = Lower(SpanRaw(p_ + 2, close - 1));
                display_sep_ = SpanRaw(p_ + 2, close - 1);
                p_ = close + 1;
            }
            if (W(p_) == "private" && (W(p_ + 1) == "package" || W(p_ + 1) == "procedure" ||
                                       W(p_ + 1) == "function" || W(p_ + 1) == "generic")) {
                p_++;
            }
            if (W(p_) == "with" || W(p_) == "use" || W(p_) == "limited" || W(p_) == "private") {
                p_ = SkipTo(p_, ";") + 1;
            } else if (!Item(container, container.empty() ? std::string() : display_sep_, 0, nullptr, false, false)) {
                p_++;
            }
            if (p_ == before) p_++;
        }
    }

private:
    const std::vector<Token> &toks_;
    FileDecls *out_;
    bool want_locals_;
    std::vector<size_t> sig_;
    std::vector<std::string> lw_;
    size_t p_ = 0;
    bool pending_generic_ = false;
    size_t generic_start_ = 0;
    std::string display_sep_;
    const std::string empty_;

    size_t N() const { return sig_.size(); }
    const std::string &W(size_t k) const { return k < lw_.size() ? lw_[k] : empty_; }
    std::string_view T(size_t k) const { return k < sig_.size() ? toks_[sig_[k]].text : std::string_view(); }
    bool IsName(size_t k) const {
        return k < sig_.size() && toks_[sig_[k]].kind == TK::Ident && !Reserved().count(lw_[k]);
    }
    const Token &Tok(size_t k) const { return toks_[sig_[std::min(k, sig_.size() - 1)]]; }

    // The index of the first `what` (lower case for words) at bracket depth 0 at or after k (N() when none).
    size_t SkipTo(size_t k, std::string_view what) const {
        int depth = 0;
        for (; k < sig_.size(); k++) {
            const std::string &t = lw_[k];
            if (t == "(" || t == "[") depth++;
            if ((t == ")" || t == "]") && depth > 0) depth--;
            if (depth == 0 && t == what) return k;
        }
        return sig_.size();
    }

    // The first of several words at depth 0, from k up to `limit` (exclusive); `limit` when none.
    size_t SkipToAny(size_t k, std::initializer_list<std::string_view> what, size_t limit) const {
        int depth = 0;
        for (; k < limit && k < sig_.size(); k++) {
            const std::string &t = lw_[k];
            if (depth == 0) {
                for (std::string_view w : what) {
                    if (t == w) return k;
                }
            }
            if (t == "(" || t == "[") depth++;
            if ((t == ")" || t == "]") && depth > 0) depth--;
        }
        return limit;
    }

    // The source text of sig tokens [a, b], whitespace collapsed, comments dropped.
    std::string SpanRaw(size_t a, size_t b) const {
        if (a >= sig_.size() || b < a) return "";
        b = std::min(b, sig_.size() - 1);
        std::string out;
        for (size_t k = a; k <= b; k++) {
            const Token &t = toks_[sig_[k]];
            if (k > a) {
                const Token &pt = toks_[sig_[k - 1]];
                bool space = pt.offset + pt.text.size() < t.offset;
                if (t.text == "," || t.text == ";" || t.text == ")" || t.text == "]" || t.text == "." ||
                    t.text == "'" || pt.text == "(" || pt.text == "[" || pt.text == "." || pt.text == "'") {
                    space = false;
                }
                if (pt.text == "," || pt.text == ";" || pt.text == ":" || t.text == ":" || t.text == ":=" ||
                    pt.text == ":=" || t.text == "=>" || pt.text == "=>") {
                    space = true;
                }
                if (space) out += ' ';
            }
            out += std::string(t.text);
        }
        return out;
    }

    static std::string Shorten(std::string s, size_t max) {
        if (s.size() <= max) return s;
        s.resize(max);
        while (!s.empty() && (static_cast<unsigned char>(s.back()) & 0xC0) == 0x80) s.pop_back();
        if (!s.empty()) s.pop_back();
        return s + " ...";
    }

    // GNATdoc: the comment lines right after the declaration ending at sig token `e` (a trailing
    // comment on its last line first), up to a blank line or code.
    std::string DocAfter(size_t e) const {
        if (e >= sig_.size()) return "";
        size_t i = sig_[e] + 1;
        std::string out;
        if (i < toks_.size() && toks_[i].kind == TK::Comment) {
            out = CommentText(toks_[i].text);
            i++;
        }
        if (i >= toks_.size() || toks_[i].kind != TK::Newline) return Trim(out);
        i++;
        while (i < toks_.size() && toks_[i].kind == TK::Comment &&
               (i + 1 >= toks_.size() || toks_[i + 1].kind == TK::Newline)) {
            if (!out.empty()) out += '\n';
            out += CommentText(toks_[i].text);
            i += 2;
        }
        while (!out.empty() && (out.back() == '\n' || out.back() == ' ')) out.pop_back();
        return out;
    }

    // Else the comment lines just above the declaration starting at sig token `k`, when they are not
    // the previous declaration's own (they follow a blank line, or something other than a `;`).
    std::string DocBefore(size_t k) const {
        if (k >= sig_.size()) return "";
        size_t i = sig_[k];
        if (i == 0 || toks_[i - 1].kind != TK::Newline) return "";
        std::vector<const Token *> comments;
        size_t j = i - 1;  // a Newline
        while (j > 0 && toks_[j - 1].kind == TK::Comment && (j - 1 == 0 || toks_[j - 2].kind == TK::Newline)) {
            comments.push_back(&toks_[j - 1]);
            j = j - 1 == 0 ? 0 : j - 2;
            if (j == 0) break;
        }
        if (comments.empty()) return "";
        // What precedes the block: a blank line or the start of the file, or code that does not
        // end a declaration.
        if (j > 0 && toks_[j].kind == TK::Newline) {
            const Token &before = toks_[j - 1];
            if (before.kind != TK::Newline) {
                size_t b = j - 1;
                while (b > 0 && toks_[b].kind == TK::Comment) b--;
                if (toks_[b].kind != TK::Newline && toks_[b].text == ";") return "";
            }
        }
        std::reverse(comments.begin(), comments.end());
        std::string out;
        for (const Token *c : comments) {
            if (!out.empty()) out += '\n';
            out += CommentText(c->text);
        }
        return out;
    }

    std::string DocOf(size_t start, size_t end) const {
        std::string d = DocAfter(end);
        if (d.empty()) d = DocBefore(start);
        return d;
    }

    Decl Start(size_t name_k, DK kind, const std::string &container, const std::string &cdisplay, int depth) const {
        Decl d;
        d.kind = kind;
        const Token &t = Tok(name_k);
        d.name = std::string(t.text);
        d.lname = Lower(d.name);
        d.line = t.line;
        d.col = t.col;
        d.end_col = t.col + static_cast<int>(t.text.size());
        d.end_line = t.line;
        d.container = container;
        d.display_container = cdisplay;
        d.depth = depth;
        return d;
    }

    int Add(Decl d) {
        if (out_->unit.empty() && d.container.empty() && (IsPackageKind(d.kind) || IsSubprogramKind(d.kind))) {
            out_->unit = d.lname;
        }
        out_->decls.push_back(std::move(d));
        return static_cast<int>(out_->decls.size()) - 1;
    }

    static std::string Join(const std::string &a, const std::string &b) { return a.empty() ? b : a + "." + b; }

    void AddLocal(size_t name_k, const std::string &type, bool param, size_t scope_s) {
        if (!want_locals_) return;
        Local l;
        l.name = std::string(Tok(name_k).text);
        l.lname = Lower(l.name);
        l.type = type;
        l.param = param;
        l.decl_tok = sig_[name_k];
        l.scope_s = scope_s;
        locals.push_back(l);
    }

    // A formal part `( A, B : in out T := X; C : access U )` between sig tokens a and b (inclusive).
    void Params(size_t a, size_t b, std::vector<Param> *out, std::vector<size_t> *name_toks) const {
        size_t k = a;
        while (k <= b && k < N()) {
            size_t e = std::min(SkipTo(k, ";"), b + 1);
            const size_t colon = SkipToAny(k, {":"}, e);
            if (colon >= e) {
                k = e + 1;
                continue;
            }
            std::vector<size_t> names;
            for (size_t q = k; q < colon; q++) {
                if (T(q) != ",") names.push_back(q);
            }
            size_t q = colon + 1;
            std::string mode;
            while (q < e && (W(q) == "in" || W(q) == "out" || W(q) == "aliased")) {
                mode += (mode.empty() ? "" : " ") + W(q);
                q++;
            }
            const size_t assign = SkipToAny(q, {":="}, e);
            const std::string type = SpanRaw(q, assign - 1);
            const std::string def = assign < e ? SpanRaw(assign + 1, e - 1) : std::string();
            for (size_t nk : names) {
                Param p;
                p.name = std::string(T(nk));
                p.mode = mode;
                p.type = type;
                p.def = Shorten(def, 60);
                out->push_back(p);
                if (name_toks) name_toks->push_back(nk);
            }
            k = e + 1;
        }
    }

    // One declarative item at p_; false at the end of the declarative part (begin, end, private,
    // exception) or the input.
    bool Item(const std::string &container, const std::string &cdisplay, int depth, Frame *frame, bool in_private,
              bool member) {
        if (p_ >= N()) return false;
        const std::string &w = W(p_);
        if (w == "begin" || w == "end" || w == "private" || w == "exception") return false;
        if (w == "pragma" || w == "use" || w == "with" || w == "limited") {
            p_ = SkipTo(p_, ";") + 1;
            return true;
        }
        if (w == "for") {
            const size_t use = SkipTo(p_, "use");
            if (W(use + 1) == "record") {
                size_t k = use + 2;
                while (k < N() && !(W(k) == "end" && W(k + 1) == "record")) k++;
                p_ = SkipTo(k, ";") + 1;
            } else {
                p_ = SkipTo(p_, ";") + 1;
            }
            return true;
        }
        if (w == "overriding") {
            p_++;
            return true;
        }
        if (w == "not" && W(p_ + 1) == "overriding") {
            p_ += 2;
            return true;
        }
        if (w == "generic") {
            generic_start_ = p_;
            p_++;
            while (p_ < N()) {
                const std::string &g = W(p_);
                if (g == "procedure" || g == "function" || g == "package") break;
                p_ = SkipTo(p_, ";") + 1;
            }
            pending_generic_ = true;
            return true;
        }
        if (w == "procedure" || w == "function") {
            Subprogram(container, cdisplay, depth, frame, in_private, member);
            return true;
        }
        if (w == "package") {
            Package(container, cdisplay, depth, in_private);
            return true;
        }
        if (w == "type") {
            TypeDecl(container, cdisplay, depth, frame, in_private);
            return true;
        }
        if (w == "subtype") {
            SubtypeDecl(container, cdisplay, depth, frame, in_private);
            return true;
        }
        if (w == "task" || w == "protected") {
            TaskOrProtected(container, cdisplay, depth, frame, in_private);
            return true;
        }
        if (w == "entry") {
            Entry(container, cdisplay, depth, frame, in_private);
            return true;
        }
        if (IsName(p_) && (T(p_ + 1) == ":" || T(p_ + 1) == ",")) {
            ObjectDecl(container, cdisplay, depth, frame, in_private, member);
            return true;
        }
        pending_generic_ = false;
        p_ = SkipTo(p_, ";") + 1;
        return true;
    }

    void DeclList(const std::string &container, const std::string &cdisplay, int depth, Frame *frame,
                  bool in_private, bool member) {
        while (p_ < N()) {
            const size_t before = p_;
            if (!Item(container, cdisplay, depth, frame, in_private, member)) return;
            if (p_ == before) p_++;
        }
    }

    // Statements after a `begin`, through the `end ... ;` that closes them (loop parameters, extended
    // return objects and exception choice parameters become locals of `frame`).
    void Statements(Frame *frame, const std::string &container, const std::string &cdisplay, int depth) {
        int nest = 0, paren = 0;
        while (p_ < N()) {
            const std::string &w = W(p_);
            if (w == "(" || w == "[") {
                paren++;
            } else if (w == ")" || w == "]") {
                if (paren > 0) paren--;
            } else if (paren > 0) {
                // inside an expression: if/case/declare expressions have no `end`
            } else if (w == "declare") {
                p_++;
                DeclList(container, cdisplay, depth, frame, false, false);
                continue;  // at the block's `begin`
            } else if (w == "begin" || w == "if" || w == "case" || w == "select" || w == "loop" || w == "do") {
                nest++;
            } else if (w == "end") {
                const std::string &nx = W(p_ + 1);
                if (nx == "if" || nx == "case" || nx == "select" || nx == "loop" || nx == "return" || nx == "record") {
                    nest--;
                    p_ += 2;
                    continue;
                }
                if (nest == 0) {
                    p_ = SkipTo(p_, ";") + 1;
                    return;
                }
                nest--;
            } else if (frame && want_locals_ && w == "for" && IsName(p_ + 1) && (W(p_ + 2) == "in" || W(p_ + 2) == "of")) {
                AddLocal(p_ + 1, "", false, sig_[p_]);
            } else if (frame && want_locals_ && w == "return" && IsName(p_ + 1) && T(p_ + 2) == ":") {
                const size_t e = SkipToAny(p_ + 3, {"do", ";", ":="}, N());
                size_t q = p_ + 3;
                while (W(q) == "aliased" || W(q) == "constant") q++;
                AddLocal(p_ + 1, SpanRaw(q, e - 1), false, sig_[p_]);
            } else if (frame && want_locals_ && w == "when" && IsName(p_ + 1) && T(p_ + 2) == ":") {
                AddLocal(p_ + 1, "Ada.Exceptions.Exception_Occurrence", false, sig_[p_]);
            }
            p_++;
        }
    }

    // Closes the locals a body opened since `first_local`, and records its frame.
    void CloseFrame(Frame &f, size_t first_local) {
        f.e = sig_[std::min(p_ == 0 ? 0 : p_ - 1, N() - 1)];
        for (size_t i = first_local; i < locals.size(); i++) {
            if (locals[i].scope_e == 0) locals[i].scope_e = f.e;
        }
        frames.push_back(f);
    }

    // A body's declarative part and statements, from just after its `is`.
    void Body(int idx, size_t start, const std::string &key, const std::string &kdisplay, int depth,
              const std::vector<Param> &params, const std::vector<size_t> &param_toks, const std::string &result) {
        Frame f;
        f.s = sig_[start];
        f.key = key;
        f.result = result;
        f.decl = idx;
        const size_t first_local = locals.size();
        for (size_t i = 0; i < params.size() && i < param_toks.size(); i++) {
            AddLocal(param_toks[i], params[i].type, true, f.s);
        }
        DeclList(key, kdisplay, depth + 1, &f, false, false);
        if (W(p_) == "begin") {
            p_++;
            Statements(&f, key, kdisplay, depth + 1);
        } else if (W(p_) == "end") {
            p_ = SkipTo(p_, ";") + 1;
        }
        if (idx >= 0) out_->decls[static_cast<size_t>(idx)].end_line = Tok(p_ == 0 ? 0 : p_ - 1).line;
        CloseFrame(f, first_local);
    }

    // A dotted name at sig k (`A.B.C`); returns the index of its last part, sets *text.
    size_t DottedName(size_t k, std::string *text) const {
        *text = std::string(T(k));
        while (T(k + 1) == "." && k + 2 < N() && (IsName(k + 2) || Tok(k + 2).kind == TK::String)) {
            *text += "." + std::string(T(k + 2));
            k += 2;
        }
        return k;
    }

    void Subprogram(const std::string &container, const std::string &cdisplay, int depth, Frame *frame,
                    bool in_private, bool member) {
        const bool generic = pending_generic_;
        pending_generic_ = false;
        const size_t start = generic ? generic_start_ : p_;
        const size_t kw = p_;
        const bool is_function = W(p_) == "function";
        std::string full;
        const size_t name_k = DottedName(p_ + 1, &full);
        size_t q = name_k + 1;
        Decl d = Start(name_k, is_function ? DK::Function : DK::Procedure, container, cdisplay, depth);
        if (full.find('.') != std::string::npos) {  // a child unit: `procedure Pkg.Child`
            d.display_container = Prefix(full);
            d.container = Lower(d.display_container);
        }
        if (Tok(name_k).kind == TK::String) d.lname = Lower(d.name);
        d.member = member;
        d.in_private = in_private;
        d.generic = generic;
        std::vector<size_t> param_toks;
        if (T(q) == "(") {
            const size_t close = SkipTo(q, ")");
            Params(q + 1, close - 1, &d.params, &param_toks);
            d.has_params = true;
            q = close + 1;
        }
        if (is_function && W(q) == "return") {
            const size_t e = SkipToAny(q + 1, {";", "is", "with", "renames"}, N());
            d.type = SpanRaw(q + 1, e - 1);
            q = e;
        }
        d.signature = SpanRaw(kw, q - 1);
        if (!d.params.empty()) d.first = LastSegment(Nominal(d.params.front().type));
        if (W(q) == "with") q = SkipToAny(q, {"is", ";"}, N());
        if (W(q) == "is" && W(q + 1) != "abstract" && W(q + 1) != "null" && W(q + 1) != "separate" &&
            W(q + 1) != "new" && T(q + 1) != "(") {
            // A body.
            d.body = true;
            d.doc = DocBefore(start);
            const int idx = Add(d);
            p_ = q + 1;
            Body(idx, start, Join(d.container, d.lname), Join(d.display_container, d.name), depth, d.params, param_toks,
                 d.type);
            return;
        }
        if (W(q) == "is" && W(q + 1) == "new") {
            const size_t e = SkipToAny(q + 2, {"(", ";", "with"}, N());
            d.type = SpanRaw(q + 2, e - 1);
        }
        const size_t e = SkipTo(q, ";");
        if (frame && !want_locals_ && !member) {
            // Nested in a body of an indexed file: not worth the index.
        }
        d.doc = DocOf(start, e);
        d.end_line = Tok(e).line;
        Add(d);
        p_ = e + 1;
    }

    void Package(const std::string &container, const std::string &cdisplay, int depth, bool in_private) {
        const bool generic = pending_generic_;
        pending_generic_ = false;
        const size_t start = generic ? generic_start_ : p_;
        size_t q = p_ + 1;
        const bool body = W(q) == "body";
        if (body) q++;
        std::string full;
        const size_t name_k = DottedName(q, &full);
        q = name_k + 1;
        Decl d = Start(name_k, DK::Package, container, cdisplay, depth);
        if (full.find('.') != std::string::npos) {
            d.display_container = Prefix(full);
            d.container = Lower(d.display_container);
        }
        d.body = body;
        d.generic = generic;
        d.in_private = in_private;
        if (W(q) == "renames") {
            const size_t e = SkipTo(q, ";");
            d.kind = DK::Instance;
            d.type = SpanRaw(q + 1, e - 1);
            d.signature = SpanRaw(p_, e - 1);
            d.doc = DocOf(start, e);
            Add(d);
            p_ = e + 1;
            return;
        }
        if (W(q) == "with") q = SkipTo(q, "is");
        if (W(q) != "is") {
            p_ = SkipTo(q, ";") + 1;
            return;
        }
        if (W(q + 1) == "new") {
            const size_t e = SkipTo(q, ";");
            const size_t g = SkipToAny(q + 2, {"(", ";", "with"}, N());
            d.kind = DK::Instance;
            d.type = SpanRaw(q + 2, g - 1);
            d.signature = Shorten(SpanRaw(p_, e - 1), 200);
            d.doc = DocOf(start, e);
            Add(d);
            p_ = e + 1;
            return;
        }
        if (W(q + 1) == "separate") {
            p_ = SkipTo(q, ";") + 1;
            return;
        }
        d.signature = SpanRaw(p_, q - 1);
        if (!body) {
            // GNATdoc: a package's comment follows its `is` (then a blank line), else precedes it.
            std::string after = DocAfter(q);
            if (!after.empty()) {
                size_t i = sig_[q] + 1;
                while (i < toks_.size() && toks_[i].kind != TK::Newline) i++;
                i++;
                while (i + 1 < toks_.size() && toks_[i].kind == TK::Comment) i += 2;
                if (i < toks_.size() && toks_[i].kind != TK::Newline) after.clear();
            }
            d.doc = after.empty() ? DocBefore(start) : after;
        }
        const int idx = Add(d);
        const std::string key = Join(d.container, d.lname);
        const std::string kdisplay = Join(d.display_container, d.name);
        p_ = q + 1;
        DeclList(key, kdisplay, depth + 1, nullptr, false, false);
        if (!body && W(p_) == "private") {
            p_++;
            DeclList(key, kdisplay, depth + 1, nullptr, true, false);
        }
        if (W(p_) == "begin") {
            Frame f;
            f.s = sig_[start];
            f.key = key;
            f.decl = idx;
            const size_t first_local = locals.size();
            p_++;
            Statements(&f, key, kdisplay, depth + 1);
            CloseFrame(f, first_local);
        } else if (W(p_) == "end") {
            p_ = SkipTo(p_, ";") + 1;
        }
        out_->decls[static_cast<size_t>(idx)].end_line = Tok(p_ == 0 ? 0 : p_ - 1).line;
    }

    // Record components from sig k (after `record`) to the `end` of `end record`; returns that `end`.
    size_t Components(size_t k, const std::string &key, const std::string &kdisplay, int depth, bool in_private) {
        int cases = 0;
        while (k < N()) {
            const std::string &w = W(k);
            if (w == "end") {
                if (W(k + 1) == "case") {
                    cases--;
                    k = SkipTo(k, ";") + 1;
                    continue;
                }
                return k;
            }
            if (w == "case") {
                cases++;
                k = SkipTo(k, "is") + 1;
                continue;
            }
            if (w == "when") {
                k = SkipTo(k, "=>") + 1;
                continue;
            }
            if (IsName(k) && (T(k + 1) == ":" || T(k + 1) == ",")) {
                const size_t e = SkipTo(k, ";");
                const size_t colon = SkipToAny(k, {":"}, e);
                size_t q = colon + 1;
                while (W(q) == "aliased") q++;
                const size_t assign = SkipToAny(q, {":="}, e);
                const std::string type = SpanRaw(q, assign - 1);
                const std::string doc = DocOf(k, e);
                for (size_t nk = k; nk < colon; nk++) {
                    if (T(nk) == ",") continue;
                    Decl c = Start(nk, DK::Component, key, kdisplay, depth);
                    c.type = type;
                    c.member = true;
                    c.in_private = in_private;
                    c.signature = c.name + " : " + type + (assign < e ? " := " + Shorten(SpanRaw(assign + 1, e - 1), 60) : "");
                    c.doc = doc;
                    Add(c);
                }
                k = e + 1;
                continue;
            }
            k = SkipTo(k, ";") + 1;
        }
        (void)cases;
        return N();
    }

    void Discriminants(size_t open, size_t close, const std::string &key, const std::string &kdisplay, int depth,
                       bool in_private) {
        if (T(open + 1) == "<>") return;
        std::vector<Param> ps;
        std::vector<size_t> toks;
        Params(open + 1, close - 1, &ps, &toks);
        for (size_t i = 0; i < ps.size() && i < toks.size(); i++) {
            Decl c = Start(toks[i], DK::Component, key, kdisplay, depth);
            c.type = ps[i].type;
            c.member = true;
            c.in_private = in_private;
            c.signature = ps[i].Text() + " (discriminant)";
            Add(c);
        }
    }

    void TypeDecl(const std::string &container, const std::string &cdisplay, int depth, Frame *frame, bool in_private) {
        const size_t start = p_;
        const size_t name_k = p_ + 1;
        size_t q = p_ + 2;
        pending_generic_ = false;
        if (!IsName(name_k)) {
            p_ = SkipTo(p_, ";") + 1;
            return;
        }
        Decl d = Start(name_k, DK::Type, container, cdisplay, depth);
        d.in_private = in_private;
        const std::string key = Join(container, d.lname);
        const std::string kdisplay = Join(cdisplay, d.name);
        size_t disc_open = 0, disc_close = 0;
        if (T(q) == "(") {
            disc_open = q;
            disc_close = SkipTo(q, ")");
            q = disc_close + 1;
        }
        if (W(q) != "is") {  // an incomplete declaration: the full one follows
            p_ = SkipTo(q, ";") + 1;
            return;
        }
        q++;
        while (W(q) == "abstract" || W(q) == "tagged" || W(q) == "limited" || W(q) == "synchronized") {
            if (W(q) == "tagged") d.tagged = true;
            q++;
        }
        size_t e = 0;
        size_t sig_end = 0;
        std::vector<Decl> values;
        const std::string &w = W(q);
        if (T(q) == ";") {  // `type T is tagged;`
            p_ = q + 1;
            return;
        }
        if (w == "(") {
            d.def = "enum";
            const size_t close = SkipTo(q, ")");
            for (size_t k = q + 1; k < close; k++) {
                if (!IsName(k)) continue;  // `,`, and character literals (`type Hex is ('0', 'A')`)
                Decl v = Start(k, DK::Value, container, cdisplay, depth + 1);
                v.enum_of = key;
                v.type = d.name;
                v.in_private = in_private;
                v.signature = v.name + " : " + d.name;
                values.push_back(v);
            }
            e = SkipTo(close, ";");
            sig_end = close;
        } else if (w == "record" || (w == "null" && W(q + 1) == "record")) {
            d.def = "record";
            if (w == "record") {
                const int idx = Add(d);
                if (disc_open) Discriminants(disc_open, disc_close, key, kdisplay, depth + 1, in_private);
                const size_t end_k = Components(q + 1, key, kdisplay, depth + 1, in_private);
                e = SkipTo(end_k, ";");
                Decl &dd = out_->decls[static_cast<size_t>(idx)];
                dd.signature = SpanRaw(start, q) + " ... end record";
                dd.doc = DocOf(start, e);
                dd.end_line = Tok(e).line;
                p_ = e + 1;
                return;
            }
            e = SkipTo(q, ";");
            sig_end = e - 1;
        } else if (w == "new") {
            d.def = "derived";
            const size_t pe = SkipToAny(q + 1, {"with", ";", "and", "range", "digits", "delta"}, N());
            d.parent = SpanRaw(q + 1, pe - 1);
            q = pe;
            while (W(q) == "and") q = SkipToAny(q + 1, {"with", ";", "and"}, N());
            if (W(q) == "with") {
                d.tagged = true;
                if (W(q + 1) == "record") {
                    const int idx = Add(d);
                    if (disc_open) Discriminants(disc_open, disc_close, key, kdisplay, depth + 1, in_private);
                    const size_t end_k = Components(q + 2, key, kdisplay, depth + 1, in_private);
                    e = SkipTo(end_k, ";");
                    Decl &dd = out_->decls[static_cast<size_t>(idx)];
                    dd.signature = SpanRaw(start, q + 1) + " ... end record";
                    dd.doc = DocOf(start, e);
                    dd.end_line = Tok(e).line;
                    p_ = e + 1;
                    return;
                }
                if (W(q + 1) == "private") d.def = "private";
            }
            e = SkipTo(q, ";");
            sig_end = e - 1;
        } else if (w == "private") {
            d.def = "private";
            e = SkipTo(q, ";");
            sig_end = e - 1;
        } else if (w == "access" || (w == "not" && W(q + 2) == "access")) {
            d.def = "access";
            size_t a = w == "not" ? q + 3 : q + 1;
            while (W(a) == "all" || W(a) == "constant") a++;
            if (W(a) != "procedure" && W(a) != "function" && W(a) != "protected") {
                const size_t ae = SkipToAny(a, {";", "with"}, N());
                d.designated = SpanRaw(a, ae - 1);
            }
            e = SkipTo(q, ";");
            sig_end = e - 1;
        } else if (w == "array") {
            d.def = "array";
            e = SkipTo(q, ";");
            const size_t of = SkipToAny(q, {"of"}, e);
            if (of < e) {
                size_t a = of + 1;
                while (W(a) == "aliased") a++;
                const size_t ae = SkipToAny(a, {"with", ":="}, e);
                d.element = SpanRaw(a, ae - 1);
            }
            sig_end = e - 1;
        } else if (w == "interface" || ((w == "limited" || w == "task" || w == "protected" || w == "synchronized") &&
                                       W(q + 1) == "interface")) {
            d.def = "interface";
            d.tagged = true;
            e = SkipTo(q, ";");
            sig_end = e - 1;
        } else {
            d.def = "scalar";
            e = SkipTo(q, ";");
            sig_end = e - 1;
        }
        const size_t with = SkipToAny(start, {"with"}, sig_end + 1);
        if (with <= sig_end && d.def != "derived" && d.def != "private") sig_end = with - 1;
        if (d.def == "derived" || d.def == "private") {
            // `with private` / `with null record` stay; aspects after them go.
            size_t k2 = SkipToAny(start, {"with"}, sig_end + 1);
            if (k2 <= sig_end && W(k2 + 1) != "private" && W(k2 + 1) != "null" && W(k2 + 1) != "record") sig_end = k2 - 1;
            else if (k2 <= sig_end) {
                const size_t k3 = SkipToAny(k2 + 1, {"with"}, sig_end + 1);
                if (k3 <= sig_end) sig_end = k3 - 1;
            }
        }
        d.signature = Shorten(SpanRaw(start, sig_end), 400);
        d.doc = DocOf(start, e);
        d.end_line = Tok(e).line;
        (void)frame;
        Add(d);
        if (disc_open) Discriminants(disc_open, disc_close, key, kdisplay, depth + 1, in_private);
        for (Decl &v : values) {
            v.doc = "";
            Add(v);
        }
        p_ = e + 1;
    }

    void SubtypeDecl(const std::string &container, const std::string &cdisplay, int depth, Frame *frame,
                     bool in_private) {
        const size_t start = p_;
        pending_generic_ = false;
        if (!IsName(p_ + 1) || W(p_ + 2) != "is") {
            p_ = SkipTo(p_, ";") + 1;
            return;
        }
        Decl d = Start(p_ + 1, DK::Subtype, container, cdisplay, depth);
        d.in_private = in_private;
        const size_t e = SkipTo(p_, ";");
        size_t q = p_ + 3;
        const size_t te = SkipToAny(q, {"with", ";"}, e + 1);
        d.type = SpanRaw(q, te - 1);
        d.signature = Shorten(SpanRaw(start, te - 1), 300);
        d.doc = DocOf(start, e);
        d.end_line = Tok(e).line;
        (void)frame;
        Add(d);
        p_ = e + 1;
    }

    void ObjectDecl(const std::string &container, const std::string &cdisplay, int depth, Frame *frame,
                    bool in_private, bool member) {
        pending_generic_ = false;
        const size_t start = p_;
        const size_t e = SkipTo(p_, ";");
        const size_t colon = SkipToAny(p_, {":"}, e);
        std::vector<size_t> names;
        for (size_t k = p_; k < colon; k++) {
            if (IsName(k)) names.push_back(k);
        }
        size_t q = colon + 1;
        bool constant = false;
        while (W(q) == "aliased" || W(q) == "constant") {
            if (W(q) == "constant") constant = true;
            q++;
        }
        DK kind = constant ? DK::Constant : DK::Object;
        std::string type;
        size_t te = SkipToAny(q, {":=", "renames", "with"}, e);
        if (W(q) == "exception") {
            kind = DK::Exception;
        } else {
            type = SpanRaw(q, te - 1);
        }
        if (frame) {
            for (size_t nk : names) AddLocal(nk, type, false, sig_[start]);
            p_ = e + 1;
            return;
        }
        const std::string doc = DocOf(start, e);
        for (size_t nk : names) {
            Decl d = Start(nk, kind, container, cdisplay, depth);
            d.type = type;
            d.member = member;
            d.in_private = in_private;
            if (kind == DK::Exception) {
                d.signature = d.name + " : exception";
            } else {
                std::string sig = d.name + " :" + std::string(constant ? " constant" : "") + (type.empty() ? "" : " " + type);
                if (te < e && W(te) == ":=") sig += " := " + Shorten(SpanRaw(te + 1, e - 1), 80);
                if (te < e && W(te) == "renames") sig += " renames " + Shorten(SpanRaw(te + 1, e - 1), 80);
                d.signature = sig;
            }
            d.doc = doc;
            d.end_line = Tok(e).line;
            Add(d);
        }
        p_ = e + 1;
    }

    void Entry(const std::string &container, const std::string &cdisplay, int depth, Frame *frame, bool in_private) {
        pending_generic_ = false;
        const size_t start = p_;
        if (!IsName(p_ + 1)) {
            p_ = SkipTo(p_, ";") + 1;
            return;
        }
        Decl d = Start(p_ + 1, DK::Entry, container, cdisplay, depth);
        d.member = true;
        d.in_private = in_private;
        size_t q = p_ + 2;
        std::vector<size_t> param_toks;
        // A family index `(for I in ...)` or `(1 .. 3)` then the formal part.
        while (T(q) == "(") {
            const size_t close = SkipTo(q, ")");
            const size_t colon = SkipToAny(q + 1, {":"}, close);
            if (colon < close && W(q + 1) != "for") {
                d.params.clear();
                param_toks.clear();
                Params(q + 1, close - 1, &d.params, &param_toks);
                d.has_params = true;
            }
            q = close + 1;
        }
        d.signature = SpanRaw(start, q - 1);
        if (W(q) == "when") q = SkipToAny(q, {"is", ";"}, N());
        if (W(q) == "with") q = SkipToAny(q, {"is", ";"}, N());
        if (W(q) == "is") {
            d.body = true;
            const int idx = Add(d);
            p_ = q + 1;
            Body(idx, start, Join(container, d.lname), Join(cdisplay, d.name), depth, d.params, param_toks, "");
            return;
        }
        const size_t e = SkipTo(q, ";");
        d.doc = DocOf(start, e);
        (void)frame;
        Add(d);
        p_ = e + 1;
    }

    void TaskOrProtected(const std::string &container, const std::string &cdisplay, int depth, Frame *frame,
                         bool in_private) {
        pending_generic_ = false;
        const size_t start = p_;
        const bool is_task = W(p_) == "task";
        size_t q = p_ + 1;
        const bool body = W(q) == "body";
        if (body) q++;
        if (W(q) == "type") q++;
        if (!IsName(q)) {
            p_ = SkipTo(p_, ";") + 1;
            return;
        }
        Decl d = Start(q, is_task ? DK::Task : DK::Protected, container, cdisplay, depth);
        d.in_private = in_private;
        d.body = body;
        d.def = is_task ? "task" : "protected";
        const std::string key = Join(container, d.lname);
        const std::string kdisplay = Join(cdisplay, d.name);
        q++;
        if (T(q) == "(") q = SkipTo(q, ")") + 1;
        if (W(q) == "with") q = SkipToAny(q, {"is", ";"}, N());
        if (T(q) == ";") {
            d.signature = SpanRaw(start, q - 1);
            d.doc = DocOf(start, q);
            Add(d);
            p_ = q + 1;
            return;
        }
        if (W(q) != "is" || W(q + 1) == "separate") {
            p_ = SkipTo(q, ";") + 1;
            return;
        }
        d.signature = SpanRaw(start, q - 1);
        if (!body) d.doc = DocBefore(start);
        const int idx = Add(d);
        p_ = q + 1;
        if (body) {
            if (is_task) {
                Body(idx, start, key, kdisplay, depth, {}, {}, "");
                return;
            }
            DeclList(key, kdisplay, depth + 1, nullptr, false, true);
            if (W(p_) == "end") p_ = SkipTo(p_, ";") + 1;
            out_->decls[static_cast<size_t>(idx)].end_line = Tok(p_ == 0 ? 0 : p_ - 1).line;
            return;
        }
        if (W(p_) == "new") {  // `is new I1 and I2 with`
            const size_t w = SkipTo(p_, "with");
            p_ = w + 1;
        }
        DeclList(key, kdisplay, depth + 1, nullptr, false, true);
        if (W(p_) == "private") {
            p_++;
            DeclList(key, kdisplay, depth + 1, nullptr, true, true);
        }
        if (W(p_) == "end") p_ = SkipTo(p_, ";") + 1;
        out_->decls[static_cast<size_t>(idx)].end_line = Tok(p_ == 0 ? 0 : p_ - 1).line;
        (void)frame;
    }
};

// --- Standard and the predefined library (what every program can name) ------------------------

const char *const kStandardSource = R"ADA(package Standard is
   type Boolean is (False, True);
   --  The type of conditions.
   type Integer is range -2 ** 31 .. 2 ** 31 - 1;
   --  The predefined integer type (32 bits with GNAT).
   subtype Natural is Integer range 0 .. Integer'Last;
   --  The non-negative integers.
   subtype Positive is Integer range 1 .. Integer'Last;
   --  The positive integers.
   type Short_Integer is range -2 ** 15 .. 2 ** 15 - 1;
   --  A 16-bit integer (GNAT).
   type Long_Integer is range -2 ** 63 .. 2 ** 63 - 1;
   --  A 64-bit integer (GNAT on 64-bit targets).
   type Long_Long_Integer is range -2 ** 63 .. 2 ** 63 - 1;
   --  The widest integer type (64 bits with GNAT).
   type Float is digits 6;
   --  The single-precision floating-point type.
   type Long_Float is digits 15;
   --  The double-precision floating-point type (C's double).
   type Long_Long_Float is digits 18;
   --  The widest floating-point type (80-bit extended with GNAT on x86).
   type Character is ('a');
   --  The 8-bit (Latin-1) characters.
   type Wide_Character is ('a');
   --  The 16-bit (BMP) characters.
   type Wide_Wide_Character is ('a');
   --  The 32-bit characters.
   type String is array (Positive range <>) of Character;
   --  An array of Character, indexed from its 'First (usually 1).
   type Wide_String is array (Positive range <>) of Wide_Character;
   --  An array of Wide_Character.
   type Wide_Wide_String is array (Positive range <>) of Wide_Wide_Character;
   --  An array of Wide_Wide_Character.
   type Duration is delta 0.000000001 range -((2 ** 63 - 1) * 0.000000001) .. +((2 ** 63 - 1) * 0.000000001);
   --  A time span in seconds (`delay 0.5;`).
   Constraint_Error : exception;
   --  A range, index, discriminant or null check failed, or arithmetic overflowed.
   Program_Error : exception;
   --  A program error (an elaboration check failed, a function ended without return).
   Storage_Error : exception;
   --  Storage ran out (a stack overflow, a failed allocator).
   Tasking_Error : exception;
   --  Communication with a task failed.
end Standard;
package ASCII is
   --  Names for the ASCII control characters (obsolescent: Ada.Characters.Latin_1 has them all).
   NUL : constant Character := Character'Val (0);
   --  The null character.
   HT : constant Character := Character'Val (9);
   --  Horizontal tab.
   LF : constant Character := Character'Val (10);
   --  Line feed (`Put_Line ("a" & ASCII.LF & "b")`).
   CR : constant Character := Character'Val (13);
   --  Carriage return.
   ESC : constant Character := Character'Val (27);
   --  Escape.
   Quotation : constant Character := '"';
   --  The double quote.
end ASCII;
package Ada is
   --  The root of the predefined library.
end Ada;
package Ada.Text_IO is
   --  Text input and output: standard input and output, and text files.

   type File_Type is limited private;
   --  A text file handle.
   type File_Mode is (In_File, Out_File, Append_File);
   --  How a file is opened.
   type Count is range 0 .. Natural'Last;
   --  A line, column or page count.
   subtype Positive_Count is Count range 1 .. Count'Last;
   --  A line, column or page number.
   procedure Put_Line (Item : String);
   --  Writes Item and a line terminator to standard output.
   procedure Put_Line (File : File_Type; Item : String);
   --  Writes Item and a line terminator to File.
   procedure Put (Item : String);
   --  Writes Item to standard output.
   procedure Put (Item : Character);
   --  Writes one character to standard output.
   procedure Put (File : File_Type; Item : String);
   --  Writes Item to File.
   procedure New_Line (Spacing : Positive_Count := 1);
   --  Writes Spacing line terminators to standard output.
   procedure New_Line (File : File_Type; Spacing : Positive_Count := 1);
   --  Writes Spacing line terminators to File.
   function Get_Line return String;
   --  The next line of standard input, without its terminator.
   function Get_Line (File : File_Type) return String;
   --  The next line of File, without its terminator.
   procedure Get_Line (Item : out String; Last : out Natural);
   --  Reads a line of standard input into Item; Last is the index of its last character.
   procedure Get (Item : out Character);
   --  Reads the next character of standard input.
   procedure Skip_Line (Spacing : Positive_Count := 1);
   --  Skips Spacing lines of standard input.
   function End_Of_File return Boolean;
   --  Whether standard input is at its end.
   function End_Of_File (File : File_Type) return Boolean;
   --  Whether File is at its end.
   procedure Open (File : in out File_Type; Mode : File_Mode; Name : String; Form : String := "");
   --  Opens the existing file Name.
   procedure Create (File : in out File_Type; Mode : File_Mode := Out_File; Name : String := ""; Form : String := "");
   --  Creates (or truncates) the file Name.
   procedure Close (File : in out File_Type);
   --  Closes File.
   function Is_Open (File : File_Type) return Boolean;
   --  Whether File is open.
   procedure Flush;
   --  Flushes standard output.
   function Standard_Output return File_Type;
   --  The standard output file.
   function Standard_Error return File_Type;
   --  The standard error file.
   function Standard_Input return File_Type;
   --  The standard input file.
   procedure Set_Output (File : File_Type);
   --  Makes File the current default output.
   End_Error : exception;
   --  A read past the end of a file.
   Name_Error : exception;
   --  Open or Create was given a file name that cannot be used.
   Use_Error : exception;
   --  An operation the file does not allow.
private
   type File_Type is null record;
end Ada.Text_IO;
package Ada.Integer_Text_IO is
   --  Text input and output of Integer values.
   procedure Put (Item : Integer; Width : Natural := 0; Base : Natural := 10);
   --  Writes Item, right-aligned in Width characters.
   procedure Get (Item : out Integer; Width : Natural := 0);
   --  Reads an integer from standard input.
end Ada.Integer_Text_IO;
package Ada.Float_Text_IO is
   --  Text input and output of Float values.
   procedure Put (Item : Float; Fore : Natural := 2; Aft : Natural := 5; Exp : Natural := 3);
   --  Writes Item with Fore digits before the point, Aft after it and an Exp-digit exponent (0: none).
   procedure Get (Item : out Float; Width : Natural := 0);
   --  Reads a number from standard input.
end Ada.Float_Text_IO;
package Ada.Long_Float_Text_IO is
   --  Text input and output of Long_Float values.
   procedure Put (Item : Long_Float; Fore : Natural := 2; Aft : Natural := 14; Exp : Natural := 3);
   --  Writes Item with Fore digits before the point, Aft after it and an Exp-digit exponent (0: none).
   procedure Get (Item : out Long_Float; Width : Natural := 0);
   --  Reads a number from standard input.
end Ada.Long_Float_Text_IO;
package Ada.Strings is
   --  Common declarations of the string packages.
   type Trim_End is (Left, Right, Both);
   --  Which end(s) Trim removes blanks from.
   type Direction is (Forward, Backward);
   --  The direction Index searches in.
end Ada.Strings;
package Ada.Strings.Fixed is
   --  Operations on fixed-length String values.
   function Trim (Source : String; Side : Trim_End) return String;
   --  Source without its leading (Left), trailing (Right) or both blanks.
   function Index (Source : String; Pattern : String; Going : Direction := Forward) return Natural;
   --  The index of the first occurrence of Pattern in Source, 0 when none.
   function Head (Source : String; Count : Natural; Pad : Character := ' ') return String;
   --  The first Count characters of Source, padded with Pad.
   function Tail (Source : String; Count : Natural; Pad : Character := ' ') return String;
   --  The last Count characters of Source, padded with Pad.
   function Count (Source : String; Pattern : String) return Natural;
   --  The number of occurrences of Pattern in Source.
end Ada.Strings.Fixed;
package Ada.Strings.Unbounded is
   --  Strings of any length, growing as needed.
   type Unbounded_String is private;
   --  A string of any length.
   Null_Unbounded_String : constant Unbounded_String;
   --  The empty string.
   function To_Unbounded_String (Source : String) return Unbounded_String;
   --  Source as an Unbounded_String.
   function To_String (Source : Unbounded_String) return String;
   --  Source as a String.
   function Length (Source : Unbounded_String) return Natural;
   --  The number of characters of Source.
   procedure Append (Source : in out Unbounded_String; New_Item : String);
   --  Appends New_Item to Source.
   function Element (Source : Unbounded_String; Index : Positive) return Character;
   --  The character at Index.
   function Slice (Source : Unbounded_String; Low : Positive; High : Natural) return String;
   --  The characters Low .. High of Source.
private
   type Unbounded_String is null record;
   Null_Unbounded_String : constant Unbounded_String := (null record);
end Ada.Strings.Unbounded;
package Ada.Characters is
end Ada.Characters;
package Ada.Characters.Handling is
   --  Classification and case conversion of characters.
   function Is_Letter (Item : Character) return Boolean;
   --  Whether Item is a letter.
   function Is_Digit (Item : Character) return Boolean;
   --  Whether Item is a decimal digit.
   function Is_Alphanumeric (Item : Character) return Boolean;
   --  Whether Item is a letter or a digit.
   function Is_Upper (Item : Character) return Boolean;
   --  Whether Item is an upper-case letter.
   function Is_Lower (Item : Character) return Boolean;
   --  Whether Item is a lower-case letter.
   function To_Upper (Item : String) return String;
   --  Item in upper case.
   function To_Lower (Item : String) return String;
   --  Item in lower case.
end Ada.Characters.Handling;
package Ada.Numerics is
   --  Mathematical constants.
   Pi : constant := 3.14159_26535_89793_23846_26433_83279_50288_41971_69399_37511;
   --  The ratio of a circle's circumference to its diameter.
   e : constant := 2.71828_18284_59045_23536_02874_71352_66249_77572_47093_69996;
   --  The base of the natural logarithm.
   Argument_Error : exception;
   --  An elementary function was given an argument outside its domain.
end Ada.Numerics;
package Ada.Numerics.Elementary_Functions is
   --  The elementary functions on Float (Long_Elementary_Functions: on Long_Float).
   function Sqrt (X : Float) return Float;
   --  The square root of X.
   function Log (X : Float) return Float;
   --  The natural logarithm of X.
   function Log (X, Base : Float) return Float;
   --  The logarithm of X to Base.
   function Exp (X : Float) return Float;
   --  e raised to X.
   function Sin (X : Float) return Float;
   --  The sine of X (radians).
   function Cos (X : Float) return Float;
   --  The cosine of X (radians).
   function Tan (X : Float) return Float;
   --  The tangent of X (radians).
   function Arctan (Y : Float; X : Float := 1.0) return Float;
   --  The angle (radians) whose tangent is Y / X.
end Ada.Numerics.Elementary_Functions;
package Ada.Numerics.Long_Elementary_Functions is
   --  The elementary functions on Long_Float.
   function Sqrt (X : Long_Float) return Long_Float;
   --  The square root of X.
   function Log (X : Long_Float) return Long_Float;
   --  The natural logarithm of X.
   function Exp (X : Long_Float) return Long_Float;
   --  e raised to X.
   function Sin (X : Long_Float) return Long_Float;
   --  The sine of X (radians).
   function Cos (X : Long_Float) return Long_Float;
   --  The cosine of X (radians).
end Ada.Numerics.Long_Elementary_Functions;
package Ada.Numerics.Float_Random is
   --  A pseudo-random Float generator.
   type Generator is limited private;
   --  A random number generator.
   procedure Reset (Gen : Generator);
   --  Seeds Gen from the clock.
   procedure Reset (Gen : Generator; Initiator : Integer);
   --  Seeds Gen with Initiator.
   function Random (Gen : Generator) return Float;
   --  A value in [0.0, 1.0].
private
   type Generator is null record;
end Ada.Numerics.Float_Random;
package Ada.Command_Line is
   --  The program's command line and exit status.
   function Argument_Count return Natural;
   --  The number of arguments.
   function Argument (Number : Positive) return String;
   --  Argument Number (1-based).
   function Command_Name return String;
   --  The name the program was invoked by.
   type Exit_Status is range 0 .. 255;
   --  A process exit status.
   Success : constant Exit_Status;
   --  Exit status 0.
   Failure : constant Exit_Status;
   --  Exit status 1.
   procedure Set_Exit_Status (Code : Exit_Status);
   --  The status the program exits with.
private
   Success : constant Exit_Status := 0;
   Failure : constant Exit_Status := 1;
end Ada.Command_Line;
package Ada.Exceptions is
   --  Information about exceptions and raising them with a message.
   type Exception_Id is private;
   --  Identifies an exception.
   type Exception_Occurrence is limited private;
   --  One raising of an exception (`when E : others =>`).
   function Exception_Message (X : Exception_Occurrence) return String;
   --  The message the exception was raised with.
   function Exception_Name (X : Exception_Occurrence) return String;
   --  The exception's full name.
   function Exception_Information (X : Exception_Occurrence) return String;
   --  The name, message and (with GNAT) traceback.
   procedure Raise_Exception (E : Exception_Id; Message : String := "");
   --  Raises E with Message.
   procedure Reraise_Occurrence (X : Exception_Occurrence);
   --  Raises X again.
private
   type Exception_Id is null record;
   type Exception_Occurrence is null record;
end Ada.Exceptions;
package Ada.Calendar is
   --  The time of day.
   type Time is private;
   --  A point in time.
   function Clock return Time;
   --  The current time.
private
   type Time is null record;
end Ada.Calendar;
package Ada.Finalization is
   --  Types with user-defined initialization, assignment and finalization.
   type Controlled is abstract tagged private;
   --  A type whose Initialize, Adjust and Finalize are called on creation, assignment and destruction.
   procedure Initialize (Object : in out Controlled);
   --  Called when an object is created without an initial value.
   procedure Adjust (Object : in out Controlled);
   --  Called after an assignment copies the object.
   procedure Finalize (Object : in out Controlled);
   --  Called when the object goes away.
   type Limited_Controlled is abstract tagged limited private;
   --  A limited type whose Initialize and Finalize are called on creation and destruction.
   procedure Initialize (Object : in out Limited_Controlled);
   --  Called when an object is created without an initial value.
   procedure Finalize (Object : in out Limited_Controlled);
   --  Called when the object goes away.
private
   type Controlled is abstract tagged null record;
   type Limited_Controlled is abstract tagged limited null record;
end Ada.Finalization;
package Ada.Containers is
   --  Common declarations of the container packages.
   type Count_Type is range 0 .. 2 ** 31 - 1;
   --  A number of elements.
   type Hash_Type is mod 2 ** 32;
   --  A hash value.
end Ada.Containers;
generic
   type Index_Type is range <>;
   type Element_Type is private;
package Ada.Containers.Vectors is
   --  Growable arrays (`package Int_Vectors is new Ada.Containers.Vectors (Positive, Integer);`).

   type Vector is tagged private;
   --  A growable array of Element_Type indexed by Index_Type (`V (I)`, `for E of V loop`).
   Empty_Vector : constant Vector;
   --  The vector with no elements.
   function Length (Container : Vector) return Count_Type;
   --  The number of elements.
   function Is_Empty (Container : Vector) return Boolean;
   --  Whether there are no elements.
   procedure Clear (Container : in out Vector);
   --  Removes every element.
   function Element (Container : Vector; Index : Index_Type) return Element_Type;
   --  The element at Index.
   procedure Replace_Element (Container : in out Vector; Index : Index_Type; New_Item : Element_Type);
   --  Sets the element at Index.
   procedure Append (Container : in out Vector; New_Item : Element_Type; Count : Count_Type := 1);
   --  Adds New_Item (Count times) at the end.
   procedure Prepend (Container : in out Vector; New_Item : Element_Type; Count : Count_Type := 1);
   --  Adds New_Item (Count times) at the start.
   procedure Insert (Container : in out Vector; Before : Index_Type; New_Item : Element_Type);
   --  Inserts New_Item before the element at Before.
   procedure Delete (Container : in out Vector; Index : Index_Type; Count : Count_Type := 1);
   --  Removes Count elements from Index on.
   procedure Delete_Last (Container : in out Vector; Count : Count_Type := 1);
   --  Removes the last Count elements.
   function First_Index (Container : Vector) return Index_Type;
   --  The index of the first element.
   function Last_Index (Container : Vector) return Index_Type;
   --  The index of the last element.
   function First_Element (Container : Vector) return Element_Type;
   --  The first element.
   function Last_Element (Container : Vector) return Element_Type;
   --  The last element.
   function Find_Index (Container : Vector; Item : Element_Type; Index : Index_Type := Index_Type'First) return Index_Type;
   --  The index of the first element equal to Item from Index on (No_Index when none).
   function Contains (Container : Vector; Item : Element_Type) return Boolean;
   --  Whether some element equals Item.
   procedure Reserve_Capacity (Container : in out Vector; Capacity : Count_Type);
   --  Makes room for Capacity elements.
   procedure Reverse_Elements (Container : in out Vector);
   --  Reverses the order of the elements.
private
   type Vector is tagged null record;
   Empty_Vector : constant Vector := (null record);
end Ada.Containers.Vectors;
generic
   type Index_Type is range <>;
   type Element_Type (<>) is private;
package Ada.Containers.Indefinite_Vectors is
   --  Growable arrays of an indefinite type (String).

   type Vector is tagged private;
   --  A growable array of Element_Type indexed by Index_Type (`V (I)`, `for E of V loop`).
   function Length (Container : Vector) return Count_Type;
   --  The number of elements.
   function Is_Empty (Container : Vector) return Boolean;
   --  Whether there are no elements.
   procedure Clear (Container : in out Vector);
   --  Removes every element.
   function Element (Container : Vector; Index : Index_Type) return Element_Type;
   --  The element at Index.
   procedure Append (Container : in out Vector; New_Item : Element_Type; Count : Count_Type := 1);
   --  Adds New_Item (Count times) at the end.
   function First_Index (Container : Vector) return Index_Type;
   --  The index of the first element.
   function Last_Index (Container : Vector) return Index_Type;
   --  The index of the last element.
   function Contains (Container : Vector; Item : Element_Type) return Boolean;
   --  Whether some element equals Item.
private
   type Vector is tagged null record;
end Ada.Containers.Indefinite_Vectors;
generic
   type Object (<>) is limited private;
   type Name is access Object;
procedure Ada.Unchecked_Deallocation (X : in out Name);
--  Frees the object X designates and sets X to null (instantiate it per access type).
package Interfaces is
   --  The machine's integer types.
   type Integer_8 is range -2 ** 7 .. 2 ** 7 - 1;
   type Integer_16 is range -2 ** 15 .. 2 ** 15 - 1;
   type Integer_32 is range -2 ** 31 .. 2 ** 31 - 1;
   type Integer_64 is range -2 ** 63 .. 2 ** 63 - 1;
   type Unsigned_8 is mod 2 ** 8;
   type Unsigned_16 is mod 2 ** 16;
   type Unsigned_32 is mod 2 ** 32;
   type Unsigned_64 is mod 2 ** 64;
end Interfaces;
)ADA";

const char *const kKeywords[] = {
    "abort", "abs", "abstract", "accept", "access", "aliased", "all", "and", "array", "at", "begin", "body",
    "case", "constant", "declare", "delay", "delta", "digits", "do", "else", "elsif", "end", "entry",
    "exception", "exit", "for", "function", "generic", "goto", "if", "in", "interface", "is", "limited", "loop",
    "mod", "new", "not", "null", "of", "or", "others", "out", "overriding", "package", "parallel", "pragma",
    "private", "procedure", "protected", "raise", "range", "record", "rem", "renames", "requeue", "return",
    "reverse", "select", "separate", "some", "subtype", "synchronized", "tagged", "task", "terminate", "then",
    "type", "until", "use", "when", "while", "with", "xor",
};

struct Attribute {
    const char *name;
    const char *doc;
};

const Attribute kAttributes[] = {
    {"Access", "An access value designating the object or subprogram (accessibility checked)."},
    {"Address", "The address of the object (System.Address)."},
    {"Adjacent", "The machine number next to X towards Towards."},
    {"Aft", "The number of decimal digits after the point a fixed-point type needs."},
    {"Alignment", "The alignment of the object or type, in storage units."},
    {"Ceiling", "The smallest integral value not below X."},
    {"Class", "The class-wide type of a tagged type (T'Class)."},
    {"Component_Size", "The size in bits of the array's components."},
    {"Constrained", "Whether the object's discriminants are fixed."},
    {"Count", "The number of calls queued on an entry."},
    {"Digits", "The number of decimal digits of a floating-point type."},
    {"Enum_Rep", "The representation of an enumeration value (GNAT)."},
    {"Enum_Val", "The enumeration value with a representation (GNAT)."},
    {"First", "The first value of a scalar type, or the first index of an array."},
    {"Floor", "The largest integral value not above X."},
    {"Identity", "The identity of an exception or task."},
    {"Image", "The value as a String (T'Image (X), or X'Image in Ada 2012 and later)."},
    {"Img", "The value as a String (GNAT: X'Img)."},
    {"Last", "The last value of a scalar type, or the last index of an array."},
    {"Length", "The number of elements of an array (of a dimension: A'Length (2))."},
    {"Machine", "X rounded to a machine number."},
    {"Max", "The greater of two values: T'Max (A, B)."},
    {"Min", "The smaller of two values: T'Min (A, B)."},
    {"Mod", "X reduced modulo the modulus of a modular type."},
    {"Modulus", "The modulus of a modular type."},
    {"Pos", "The position number of an enumeration or integer value."},
    {"Pred", "The predecessor of a scalar value."},
    {"Range", "The index range of an array (A'Range), or the range of a scalar type."},
    {"Reduce", "The reduction of the values with a function and an initial value (Ada 2022)."},
    {"Remainder", "The remainder of X by Y, rounded to nearest."},
    {"Round", "X rounded to the nearest value of a fixed-point type."},
    {"Rounding", "X rounded to the nearest integral value, halves away from zero."},
    {"Size", "The size in bits of the object or type."},
    {"Small", "The small of a fixed-point type."},
    {"Storage_Size", "The storage reserved for an access type's pool or a task."},
    {"Succ", "The successor of a scalar value."},
    {"Tag", "The tag of a tagged object or type."},
    {"Terminated", "Whether the task has terminated."},
    {"Truncation", "X with its fractional part dropped."},
    {"Unchecked_Access", "An access value designating the object, without the accessibility check."},
    {"Unrestricted_Access", "An access value without any check (GNAT)."},
    {"Val", "The enumeration or integer value with a position number."},
    {"Valid", "Whether the object holds a valid value of its subtype."},
    {"Value", "The value a String denotes (T'Value (\"42\"))."},
    {"Wide_Image", "The value as a Wide_String."},
    {"Wide_Wide_Image", "The value as a Wide_Wide_String."},
    {"Width", "The longest 'Image of the type's values."},
};

// --- Parsing and the index --------------------------------------------------------------------

std::shared_ptr<FileDecls> ExtractDecls(const std::string &path, const std::vector<Token> &toks) {
    auto fd = std::make_shared<FileDecls>();
    fd->path = path;
    Extractor(toks, fd.get(), false).Run();
    fd->BuildMaps();
    return fd;
}

const FileDecls &StandardDecls() {
    static const std::shared_ptr<FileDecls> sys = [] {
        static const std::string text = kStandardSource;
        static const std::vector<Token> toks = Lex(text);
        auto fd = ExtractDecls("", toks);
        // Standard's own declarations are directly visible everywhere.
        return fd;
    }();
    return *sys;
}

TSParser *Parser() {
    static TSParser *parser = [] {
        TSParser *p = ts_parser_new();
        ts_parser_set_language(p, tree_sitter_ada());
        return p;
    }();
    return parser;
}

std::map<std::string, std::shared_ptr<FileDecls>> &IndexFiles() {
    static std::map<std::string, std::shared_ptr<FileDecls>> files;
    return files;
}

std::shared_ptr<FileDecls> ReadAndExtract(const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return nullptr;
    std::stringstream ss;
    ss << in.rdbuf();
    const std::string text = ss.str();
    const std::vector<Token> toks = Lex(text);
    return ExtractDecls(path, toks);
}

bool IsAdaFile(const fs::path &p) {
    std::string e = p.extension().string();
    for (char &c : e) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return e == ".ads" || e == ".adb" || e == ".ada";
}

// The Ada files under `dir`. Symlinked directories (a nix `result`), build output (build/, obj/,
// lib/, bin/, a CMake build tree, an alire cache), node_modules and hidden directories are not
// entered, and the walk stops after `budget` entries or two seconds.
struct ScanBudget {
    long entries = 200000;
    std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
};

void ScanDir(const fs::path &dir, std::vector<std::string> *out, int depth, ScanBudget *budget) {
    if (depth > 14 || out->size() > 6000 || budget->entries <= 0 ||
        std::chrono::steady_clock::now() > budget->deadline) {
        return;
    }
    std::error_code ec;
    if (depth > 0 && fs::exists(dir / "CMakeCache.txt", ec)) return;
    fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec);
    if (ec) return;
    std::vector<fs::directory_entry> entries;
    for (const auto &e : it) {
        entries.push_back(e);
        if (--budget->entries <= 0) break;
    }
    std::sort(entries.begin(), entries.end(), [](const auto &a, const auto &b) { return a.path() < b.path(); });
    for (const auto &e : entries) {
        const std::string name = e.path().filename().string();
        if (name.empty() || name[0] == '.') continue;
        if (e.is_symlink(ec)) {
            if (IsAdaFile(e.path()) && e.is_regular_file(ec)) out->push_back(e.path().string());
            continue;
        }
        if (e.is_directory(ec)) {
            if (name == "build" || name == "target" || name == "node_modules" || name == "venv" || name == "_deps" ||
                name == "__pycache__" || name == "CMakeFiles" || name == "result" || name == "dist-newstyle" ||
                name == "_build" || name == "zig-out" || name == "zig-cache" || name == "bin" || name == "obj" ||
                name == "lib" || name == "alire" || name == "prefix") {
                continue;
            }
            ScanDir(e.path(), out, depth + 1, budget);
        } else if (IsAdaFile(e.path())) {
            out->push_back(e.path().string());
        }
    }
}

std::string Canonical(const std::string &path) {
    std::error_code ec;
    const fs::path abs = fs::absolute(path, ec);
    if (ec) return path;
    std::string s = abs.lexically_normal().string();
    while (s.size() > 1 && s.back() == '/') s.pop_back();
    return s;
}

std::string RealPath(const std::string &path) {
    std::error_code ec;
    const fs::path r = fs::canonical(path, ec);
    return ec ? path : r.string();
}

std::vector<std::string> SplitPathList(const char *env) {
    std::vector<std::string> out;
    if (!env) return out;
    const std::string s = env;
    size_t start = 0;
    for (size_t i = 0; i <= s.size(); i++) {
        if (i == s.size() || s[i] == ':') {
            if (i > start) out.push_back(s.substr(start, i - start));
            start = i + 1;
        }
    }
    return out;
}

}  // namespace

// --- The document -----------------------------------------------------------------------------

class AdaLspDocument {
public:
    std::vector<std::string> lines;
    std::string text;
    std::string path;
    std::string real;
    std::vector<Token> toks;
    std::vector<size_t> sig;          // code token indices
    std::vector<int> tok2sig;         // token index -> sig index (-1 for comments/newlines)
    std::vector<std::string> lw;      // lower-case identifier text per sig index (raw text otherwise)
    std::vector<size_t> line_first_tok;
    TSTree *tree = nullptr;
    std::shared_ptr<FileDecls> decls;
    std::vector<Local> locals;
    std::vector<Frame> frames;

    AdaLspDocument() = default;
    AdaLspDocument(const AdaLspDocument &) = delete;
    AdaLspDocument &operator=(const AdaLspDocument &) = delete;
    ~AdaLspDocument() {
        if (tree) ts_tree_delete(tree);
    }
};

namespace {

std::string JoinLines(const std::vector<std::string> &lines) {
    std::string out;
    size_t total = 0;
    for (const std::string &l : lines) total += l.size() + 1;
    out.reserve(total);
    for (size_t i = 0; i < lines.size(); i++) {
        if (i) out += '\n';
        out += lines[i];
    }
    return out;
}

struct Ref {
    const FileDecls *file = nullptr;
    int i = -1;
    const Decl &d() const { return file->decls[static_cast<size_t>(i)]; }
    bool builtin() const { return file == &StandardDecls(); }
};

std::vector<const FileDecls *> Files(const AdaLspDocument *doc) {
    std::vector<const FileDecls *> out;
    if (doc) out.push_back(doc->decls.get());
    for (const auto &kv : IndexFiles()) {
        if (doc && !doc->real.empty() && kv.second->real == doc->real) continue;
        out.push_back(kv.second.get());
    }
    out.push_back(&StandardDecls());
    return out;
}

std::vector<Ref> Named(const std::vector<const FileDecls *> &files, const std::string &lname) {
    std::vector<Ref> out;
    for (const FileDecls *f : files) {
        const auto it = f->by_name.find(lname);
        if (it == f->by_name.end()) continue;
        for (int i : it->second) out.push_back({f, i});
    }
    return out;
}

struct Ty {
    std::string name;   // lower-case nominal type (maybe dotted)
    bool meta = false;  // the type itself (a conversion, T'...), not a value
    std::string pkg;    // a package's key (Datamunge., Ada.Text_IO.)
    bool ok() const { return !name.empty() || !pkg.empty(); }
};

struct Resolved {
    const Local *local = nullptr;
    std::vector<Ref> decls;
    std::string type;  // a local's type
};

// Whether the signature lists of two subprograms have the same parameter types.
std::string ProfileKey(const Decl &d) {
    std::string k;
    for (const Param &p : d.params) k += Nominal(p.type) + ";";
    return k + "->" + Nominal(d.type);
}

struct Analyzer {
    const AdaLspDocument *doc;
    std::vector<const FileDecls *> files;

    explicit Analyzer(const AdaLspDocument *d) : doc(d), files(Files(d)) {}

    int NS() const { return doc ? static_cast<int>(doc->sig.size()) : 0; }
    std::string_view T(int k) const {
        return k >= 0 && k < NS() ? doc->toks[doc->sig[static_cast<size_t>(k)]].text : std::string_view();
    }
    const std::string &W(int k) const {
        static const std::string empty;
        return k >= 0 && k < NS() ? doc->lw[static_cast<size_t>(k)] : empty;
    }
    bool IsName(int k) const {
        return k >= 0 && k < NS() && doc->toks[doc->sig[static_cast<size_t>(k)]].kind == TK::Ident &&
               !Reserved().count(doc->lw[static_cast<size_t>(k)]);
    }
    size_t TokOf(int k) const { return doc->sig[static_cast<size_t>(std::max(0, std::min(k, NS() - 1)))]; }

    int MatchOpen(int close) const {
        const std::string_view c = T(close);
        const std::string_view o = c == ")" ? "(" : "[";
        int depth = 0;
        for (int k = close; k >= 0 && close - k < 4000; k--) {
            if (T(k) == c) depth++;
            if (T(k) == o && --depth == 0) return k;
        }
        return -1;
    }
    int MatchClose(int open) const {
        const std::string_view o = T(open);
        const std::string_view c = o == "(" ? ")" : "]";
        int depth = 0;
        for (int k = open; k < NS() && k - open < 4000; k++) {
            if (T(k) == o) depth++;
            if (T(k) == c && --depth == 0) return k;
        }
        return -1;
    }

    // The innermost body around token index `tok`.
    const Frame *FrameAt(size_t tok) const {
        if (!doc) return nullptr;
        const Frame *best = nullptr;
        for (const Frame &f : doc->frames) {
            if (tok >= f.s && tok <= f.e && (!best || f.s >= best->s)) best = &f;
        }
        return best;
    }

    const Local *LocalAt(size_t tok, const std::string &lname) const {
        if (!doc) return nullptr;
        const Local *best = nullptr;
        for (const Local &l : doc->locals) {
            if (l.lname != lname || tok < l.scope_s || tok > l.scope_e) continue;
            if (!best || l.scope_s >= best->scope_s) best = &l;
        }
        return best;
    }

    // Whether a private-part declaration of `f` is visible from the document (its own file, or
    // the body or a child of its package).
    bool Visible(const FileDecls *f, const Decl &d) const {
        if (!d.in_private) return true;
        if (!doc) return false;
        if (f == doc->decls.get()) return true;
        const std::string &u = doc->decls->unit;
        return !u.empty() && (u == f->unit || StartsWith(u, f->unit + "."));
    }

    // A package's key (`long_float_vectors` -> `ada.containers.vectors` through the instance).
    std::string PackageKey(const std::string &dotted, int depth = 0) const {
        if (dotted.empty() || depth > 8) return "";
        const std::string last = LastSegment(dotted);
        for (const Ref &r : Named(files, last)) {
            const Decl &d = r.d();
            if (!IsPackageKind(d.kind)) continue;
            const std::string k = KeyOf(d);
            if (!(k == dotted || EndsWith(k, "." + dotted))) continue;
            if (d.kind == DK::Instance && !d.type.empty()) {
                const std::string g = PackageKey(Lower(d.type), depth + 1);
                if (!g.empty()) return g;
            }
            return k;
        }
        return "";
    }

    static int TypeRank(const Decl &d) {
        // Prefer the declaration that knows the most: a full view over a private one.
        if (d.def == "private") return 1;
        return 0;
    }

    // A type declaration by (lower-case, maybe dotted) name.
    bool FindType(const std::string &name_in, Ref *out) const {
        if (name_in.empty()) return false;
        std::string name = name_in;
        if (StartsWith(name, "standard.")) name = name.substr(9);
        const std::string last = LastSegment(name);
        const std::string pre = Prefix(name);
        std::string pkg;
        if (!pre.empty()) pkg = PackageKey(pre);
        bool found = false;
        for (const Ref &r : Named(files, last)) {
            const Decl &d = r.d();
            if (!IsTypeKind(d.kind) || d.member || d.body) continue;
            if (!pkg.empty() && d.container != pkg) continue;
            if (!found || TypeRank(d) < TypeRank(out->d())) {
                *out = r;
                found = true;
            }
        }
        if (!found && !pkg.empty()) return FindType(last, out);
        return found;
    }

    // Through subtypes and access types to the type whose members a value has.
    bool BaseType(const std::string &name, Ref *out, int depth = 0) const {
        if (depth > 10) return false;
        Ref r;
        if (!FindType(name, &r)) return false;
        const Decl &d = r.d();
        if (d.kind == DK::Subtype && !d.type.empty()) {
            const std::string t = Nominal(d.type);
            if (t != name && BaseType(QualifyIn(t, r), out, depth + 1)) return true;
        }
        if (d.def == "access" && !d.designated.empty()) {
            const std::string t = Nominal(d.designated);
            if (BaseType(QualifyIn(t, r), out, depth + 1)) return true;
        }
        *out = r;
        return true;
    }

    // A type name written inside declaration `r`'s package, made findable from anywhere: a name
    // relative to the package (`Long_Float_Vectors.Vector`) keeps its package prefix.
    std::string QualifyIn(const std::string &t, const Ref &r) const {
        if (t.find('.') != std::string::npos || r.d().container.empty()) return t;
        // An unqualified name: prefer the one declared beside `r`.
        for (const Ref &c : Named(files, t)) {
            if (IsTypeKind(c.d().kind) && c.d().container == r.d().container && !c.d().member) {
                return r.d().container + "." + t;
            }
        }
        return t;
    }

    // The element type of an array type (or a String's Character).
    std::string ElementOf(const std::string &type) const {
        Ref r;
        if (!BaseType(Nominal(type), &r)) return "";
        if (r.d().def == "array") return r.d().element;
        return "";
    }

    // Every declaration of the type `r` names (its private and full views).
    std::vector<Ref> Views(const Ref &r) const {
        std::vector<Ref> out;
        for (const Ref &c : Named(files, r.d().lname)) {
            if (IsTypeKind(c.d().kind) && c.d().container == r.d().container && !c.d().member) out.push_back(c);
        }
        return out;
    }

    // The members of a value of type `name`: components (and discriminants), and for a tagged type
    // its primitive operations; the parent type's included.
    std::vector<Ref> MembersOfType(const std::string &name) const {
        std::vector<Ref> out;
        std::set<std::string> seen_types, seen_names;
        std::vector<std::string> queue{name};
        bool tagged = false;
        while (!queue.empty() && seen_types.size() < 24) {
            const std::string t = queue.front();
            queue.erase(queue.begin());
            Ref r;
            if (!BaseType(t, &r)) continue;
            const std::string key = KeyOf(r.d());
            if (!seen_types.insert(key).second) continue;
            const std::vector<Ref> views = Views(r);
            for (const Ref &v : views) tagged = tagged || v.d().tagged || !v.d().parent.empty();
            for (const FileDecls *f : files) {
                const auto it = f->by_container.find(key);
                if (it == f->by_container.end()) continue;
                for (int i : it->second) {
                    const Decl &d = f->decls[static_cast<size_t>(i)];
                    if (!d.member || d.body || !Visible(f, d)) continue;
                    if (seen_names.insert(d.lname + "/c").second) out.push_back({f, i});
                }
            }
            if (tagged || r.d().def == "task" || r.d().def == "protected" || r.d().def == "interface") {
                for (const FileDecls *f : files) {
                    const auto it = f->by_first.find(r.d().lname);
                    if (it == f->by_first.end()) continue;
                    for (int i : it->second) {
                        const Decl &d = f->decls[static_cast<size_t>(i)];
                        if (d.container != r.d().container || !Visible(f, d)) continue;
                        // An overriding hides the parent's operation of the same name and profile.
                        std::string profile = d.lname + "/";
                        for (size_t q = 1; q < d.params.size(); q++) profile += Nominal(d.params[q].type) + ";";
                        if (!seen_names.insert(profile + "->" + Nominal(d.type)).second) continue;
                        out.push_back({f, i});
                    }
                }
            }
            for (const Ref &v : views) {
                if (!v.d().parent.empty()) queue.push_back(QualifyIn(Nominal(v.d().parent), v));
            }
        }
        return out;
    }

    // The declarations of a package (and its child packages).
    std::vector<Ref> MembersOfPackage(const std::string &key) const {
        std::vector<Ref> out;
        std::set<std::string> seen;
        for (const FileDecls *f : files) {
            const auto it = f->by_container.find(key);
            if (it == f->by_container.end()) continue;
            for (int i : it->second) {
                const Decl &d = f->decls[static_cast<size_t>(i)];
                if (d.body || d.member || !Visible(f, d)) continue;
                // One entry per declaration: a private type's full view repeats its name.
                if (IsTypeKind(d.kind) && !seen.insert(d.lname).second) continue;
                out.push_back({f, i});
            }
        }
        return out;
    }

    std::vector<Ref> MembersOf(const Ty &ty) const {
        if (!ty.pkg.empty()) return MembersOfPackage(ty.pkg);
        if (ty.meta) return {};
        return MembersOfType(ty.name);
    }

    // The type of a value of declaration `d`.
    Ty ValueOf(const Ref &r) const {
        const Decl &d = r.d();
        Ty t;
        switch (d.kind) {
        case DK::Package:
        case DK::Instance: {
            std::string k = KeyOf(d);
            if (d.kind == DK::Instance) {
                const std::string g = PackageKey(Lower(d.type));
                if (!g.empty()) k = g;
            }
            t.pkg = k;
            return t;
        }
        case DK::Type:
        case DK::Subtype:
        case DK::Task:
        case DK::Protected:
            t.name = KeyOf(d);
            t.meta = true;
            return t;
        case DK::Value:
            t.name = d.enum_of;
            return t;
        case DK::Exception:
        case DK::Procedure:
        case DK::Entry:
            return t;
        default:
            t.name = QualifyIn(Nominal(d.type), r);
            return t;
        }
    }

    int ArgCount(int open) const {
        const int close = MatchClose(open);
        if (close < 0) return -1;
        if (close == open + 1) return 0;
        int n = 1, depth = 0;
        for (int k = open + 1; k < close; k++) {
            if (T(k) == "(" || T(k) == "[") depth++;
            if (T(k) == ")" || T(k) == "]") depth--;
            if (depth == 0 && T(k) == ",") n++;
        }
        return n;
    }

    // The bare type name of the first argument of the call opening at `open` ("" when unknown).
    std::string FirstArgType(int open, int depth) const {
        const int close = MatchClose(open);
        if (close < 0 || close == open + 1) return "";
        int end = open + 1, d = 0;
        for (; end < close; end++) {
            if (T(end) == "(" || T(end) == "[") d++;
            if (T(end) == ")" || T(end) == "]") d--;
            if (d == 0 && (T(end) == "," || T(end) == "=>")) break;
        }
        if (end < close && T(end) == "=>") return "";
        const Ty t = TypeOf(end - 1, depth + 1);
        if (t.name.empty() || t.meta) return "";
        return LastSegment(t.name);
    }

    static int Required(const Decl &d) {
        int r = 0;
        for (const Param &p : d.params) {
            if (p.def.empty()) r++;
        }
        return r;
    }

    // Overloads that accept `nargs` arguments (and whose first parameter has the first argument's
    // type) first.
    static void Rank(std::vector<Ref> *refs, int nargs, const std::string &first = "") {
        if (nargs < 0 && first.empty()) return;
        std::stable_sort(refs->begin(), refs->end(), [nargs, &first](const Ref &a, const Ref &b) {
            auto score = [nargs, &first](const Decl &d) {
                int s = 0;
                if (!IsSubprogramKind(d.kind) ||
                    (nargs >= 0 && nargs >= Required(d) && nargs <= static_cast<int>(d.params.size()))) {
                    s += 2;
                }
                if (!first.empty() && d.first == first) s += 1;
                return s;
            };
            return score(a.d()) > score(b.d());
        });
    }

    // What the name at sig index k (not after a `.`) refers to.
    Resolved ResolveName(int k) const {
        Resolved r;
        const std::string &w = W(k);
        const size_t tok = TokOf(k);
        if (const Local *l = LocalAt(tok, w)) {
            r.local = l;
            r.type = l->type;
            return r;
        }
        // Declarations nested in the enclosing bodies first.
        std::vector<Ref> nested, specs, bodies;
        std::set<std::string> frame_keys;
        for (const Frame &f : doc ? doc->frames : std::vector<Frame>()) {
            if (tok >= f.s && tok <= f.e) frame_keys.insert(f.key);
        }
        for (const Ref &ref : Named(files, w)) {
            const Decl &d = ref.d();
            if (d.member) continue;
            if (frame_keys.count(d.container) && ref.file == (doc ? doc->decls.get() : nullptr)) {
                nested.push_back(ref);
            } else if (d.body) {
                bodies.push_back(ref);
            } else {
                specs.push_back(ref);
            }
        }
        if (!nested.empty()) {
            r.decls = nested;
        } else if (!specs.empty()) {
            r.decls = specs;
        } else {
            r.decls = bodies;
        }
        return r;
    }

    // The type of the postfix expression ending at sig index k.
    Ty TypeOf(int k, int depth = 0) const {
        Ty none;
        if (k < 0 || depth > 40) return none;
        const std::string_view t = T(k);
        if (t == ")") {
            const int m = MatchOpen(k);
            if (m < 0) return none;
            const int callee = m - 1;
            if (callee >= 1 && T(callee - 1) == "'") {  // T'Image (X), T'Value (S), T'Max (A, B)
                const std::string &a = W(callee);
                Ty v;
                if (a == "image" || a == "wide_image" || a == "img") {
                    v.name = "string";
                } else if (a == "max" || a == "min" || a == "value" || a == "succ" || a == "pred" || a == "val") {
                    const Ty base = TypeOf(callee - 2, depth + 1);
                    v.name = base.name;
                }
                return v;
            }
            if (callee >= 0 && T(callee) == "'") {  // a qualified expression T'(...)
                Ty v = TypeOf(callee - 1, depth + 1);
                v.meta = false;
                return v;
            }
            if (callee >= 0 && IsName(callee)) {
                const bool prefixed = callee >= 2 && T(callee - 1) == ".";
                std::vector<Ref> refs = DeclsAt(callee, depth + 1);
                if (!refs.empty()) {
                    const int nargs = ArgCount(m);
                    Rank(&refs, prefixed && IsPrefixCall(callee, depth + 1) ? nargs + 1 : nargs,
                         prefixed ? std::string() : FirstArgType(m, depth));
                    const Ref &front = refs.front();
                    if (IsTypeKind(front.d().kind)) {  // a conversion: T (X)
                        Ty v;
                        v.name = KeyOf(front.d());
                        return v;
                    }
                    if (front.d().kind == DK::Function) return ValueOf(front);
                    // An object called with an index: an array element.
                    const Ty base = ValueOf(front);
                    Ty v;
                    v.name = Nominal(ElementOf(base.name));
                    return v;
                }
                const Resolved res = prefixed ? Resolved() : ResolveName(callee);
                if (res.local) {
                    Ty v;
                    v.name = Nominal(ElementOf(Nominal(res.type)));
                    return v;
                }
                return none;
            }
            if (callee >= 0 && (T(callee) == ")" || T(callee) == "]")) {
                const Ty base = TypeOf(callee, depth + 1);
                Ty v;
                v.name = Nominal(ElementOf(base.name));
                return v;
            }
            return none;
        }
        if (!IsName(k) && W(k) != "all") return none;
        if (k >= 1 && T(k - 1) == "'") {
            const std::string &a = W(k);
            Ty v;
            if (a == "image" || a == "img" || a == "wide_image") v.name = "string";
            if (a == "first" || a == "last" || a == "succ" || a == "pred") v = TypeOf(k - 2, depth + 1), v.meta = false;
            return v;
        }
        if (k >= 2 && T(k - 1) == ".") {
            const Ty recv = TypeOf(k - 2, depth + 1);
            if (!recv.ok()) return none;
            if (W(k) == "all") return recv;
            std::vector<Ref> ms;
            for (const Ref &m : MembersOf(recv)) {
                if (m.d().lname == W(k)) ms.push_back(m);
            }
            if (ms.empty()) return none;
            Rank(&ms, T(k + 1) == "(" ? ArgCount(k + 1) + (recv.pkg.empty() ? 1 : 0) : (recv.pkg.empty() ? 1 : 0));
            return ValueOf(ms.front());
        }
        const Resolved r = ResolveName(k);
        if (r.local) {
            Ty v;
            v.name = Nominal(r.type);
            return v;
        }
        if (r.decls.empty()) return none;
        std::vector<Ref> refs = r.decls;
        Rank(&refs, T(k + 1) == "(" ? ArgCount(k + 1) : 0);
        return ValueOf(refs.front());
    }

    // Whether the name at sig k (after a `.`) is a call in prefix notation (`Obj.Op`), whose first
    // parameter is the object.
    bool IsPrefixCall(int k, int depth = 0) const {
        if (!(k >= 2 && T(k - 1) == ".")) return false;
        const Ty recv = TypeOf(k - 2, depth);
        return recv.ok() && recv.pkg.empty() && !recv.meta;
    }

    // The declarations the name at sig k refers to (members after a `.`; else ResolveName's decls).
    std::vector<Ref> DeclsAt(int k, int depth = 0) const {
        if (k >= 2 && T(k - 1) == ".") {
            const Ty recv = TypeOf(k - 2, depth);
            std::vector<Ref> out;
            if (!recv.ok()) return out;
            for (const Ref &m : MembersOf(recv)) {
                if (m.d().lname == W(k)) out.push_back(m);
            }
            return out;
        }
        return ResolveName(k).decls;
    }
};

std::string DeclMarkdown(const Decl &d) {
    std::string out = "```ada\n" + d.signature + "\n```";
    if (!d.display_container.empty() && d.kind != DK::Value) {
        const char *rel = d.member ? " of* `" : " in* `";
        out += "\n\n*" + std::string(KindWord(d.kind)) + rel + d.display_container + "`";
    } else if (d.kind == DK::Value) {
        out += "\n\n*literal of* `" + d.type + "`";
    }
    const std::string md = RenderDoc(d.doc);
    if (!md.empty()) out += "\n\n" + md;
    return out;
}

AdaLspKind CompletionKind(const Decl &d) {
    switch (d.kind) {
    case DK::Package:
    case DK::Instance: return AdaLspKind::Module;
    case DK::Task:
    case DK::Protected: return AdaLspKind::Class;
    case DK::Type:
        if (d.def == "record") return AdaLspKind::Struct;
        if (d.def == "enum") return AdaLspKind::Enum;
        if (d.def == "interface") return AdaLspKind::Interface;
        return AdaLspKind::Class;
    case DK::Subtype: return AdaLspKind::Class;
    case DK::Procedure:
    case DK::Function: return d.first.empty() ? AdaLspKind::Function : AdaLspKind::Method;
    case DK::Entry: return AdaLspKind::Method;
    case DK::Component: return AdaLspKind::Field;
    case DK::Object: return AdaLspKind::Variable;
    case DK::Constant: return AdaLspKind::Constant;
    case DK::Exception: return AdaLspKind::Event;
    case DK::Value: return AdaLspKind::EnumMember;
    }
    return AdaLspKind::Text;
}

AdaLspSymbolKind SymbolKind(const Decl &d) {
    switch (d.kind) {
    case DK::Package:
    case DK::Instance: return AdaLspSymbolKind::Package;
    case DK::Task:
    case DK::Protected: return AdaLspSymbolKind::Class;
    case DK::Type:
        if (d.def == "record") return AdaLspSymbolKind::Struct;
        if (d.def == "enum") return AdaLspSymbolKind::Enum;
        if (d.def == "interface") return AdaLspSymbolKind::Interface;
        return AdaLspSymbolKind::Class;
    case DK::Subtype: return AdaLspSymbolKind::TypeParameter;
    case DK::Procedure:
    case DK::Function: return d.member ? AdaLspSymbolKind::Method : AdaLspSymbolKind::Function;
    case DK::Entry: return AdaLspSymbolKind::Method;
    case DK::Component: return AdaLspSymbolKind::Field;
    case DK::Object: return AdaLspSymbolKind::Variable;
    case DK::Constant: return AdaLspSymbolKind::Constant;
    case DK::Exception: return AdaLspSymbolKind::Event;
    case DK::Value: return AdaLspSymbolKind::EnumMember;
    }
    return AdaLspSymbolKind::Variable;
}

const char *OutlineKind(const Decl &d) {
    if (d.kind == DK::Type && d.def == "record") return "record";
    if (d.kind == DK::Type && d.def == "enum") return "enum";
    return KindWord(d.kind);
}

// The token index containing (line, col), or the identifier ending right there; -1 when none.
int TokenAt(const AdaLspDocument &doc, int line, int col, bool *inside) {
    *inside = false;
    if (line < 0 || static_cast<size_t>(line) >= doc.line_first_tok.size()) return -1;
    int best = -1;
    for (size_t i = doc.line_first_tok[static_cast<size_t>(line)]; i < doc.toks.size(); i++) {
        const Token &t = doc.toks[i];
        if (t.line > line) break;
        if (t.kind == TK::Newline) {
            if (t.line == line) break;
            continue;
        }
        const int end = t.col + static_cast<int>(t.text.size());
        if (t.line == line && col >= t.col && col < end) {
            *inside = true;
            return static_cast<int>(i);
        }
        if (t.line == line && col == end && t.kind == TK::Ident) best = static_cast<int>(i);
    }
    return best;
}

// The sig index of the identifier (or operator symbol) at (line, col), or -1.
int NameAt(const AdaLspDocument &doc, int line, int col) {
    bool inside = false;
    const int ti = TokenAt(doc, line, col, &inside);
    if (ti < 0) return -1;
    const int k = doc.tok2sig[static_cast<size_t>(ti)];
    if (k < 0 || doc.toks[static_cast<size_t>(ti)].kind != TK::Ident) return -1;
    return k;
}

// The document's declaration whose name is the token at sig k, or -1.
int DeclAtSite(const AdaLspDocument &doc, int k) {
    const Token &t = doc.toks[doc.sig[static_cast<size_t>(k)]];
    const auto it = doc.decls->by_name.find(doc.lw[static_cast<size_t>(k)]);
    if (it == doc.decls->by_name.end()) return -1;
    for (int i : it->second) {
        const Decl &d = doc.decls->decls[static_cast<size_t>(i)];
        if (d.line == t.line && d.col == t.col) return i;
    }
    return -1;
}

bool SameFamily(DK a, DK b) {
    if (IsSubprogramKind(a) && IsSubprogramKind(b)) return a == b;
    if (IsPackageKind(a) && IsPackageKind(b)) return true;
    return a == b && (a == DK::Task || a == DK::Protected);
}

// The declarations a declaration pairs with: a body's spec, or a spec's body (the .adb beside an
// .ads), matching the parameter profile when overloads share the name.
std::vector<Ref> Counterparts(const Analyzer &a, const FileDecls *file, const Decl &d) {
    std::vector<Ref> out;
    if (!(IsSubprogramKind(d.kind) || d.kind == DK::Package || d.kind == DK::Task || d.kind == DK::Protected)) {
        return out;
    }
    for (const FileDecls *f : a.files) {
        const auto it = f->by_name.find(d.lname);
        if (it == f->by_name.end()) continue;
        for (int i : it->second) {
            const Decl &o = f->decls[static_cast<size_t>(i)];
            if ((f == file && &o == &d) || !SameFamily(o.kind, d.kind) || o.body == d.body) continue;
            if (o.container != d.container) continue;
            if (o.kind == DK::Instance) continue;
            out.push_back({f, i});
        }
    }
    if (IsSubprogramKind(d.kind) && out.size() > 1) {
        const std::string key = ProfileKey(d);
        std::vector<Ref> same;
        for (const Ref &r : out) {
            if (ProfileKey(r.d()) == key) same.push_back(r);
        }
        if (same.empty()) {
            for (const Ref &r : out) {
                if (r.d().params.size() == d.params.size()) same.push_back(r);
            }
        }
        if (!same.empty()) out = same;
    }
    return out;
}

Resolved ResolveAt(const Analyzer &a, int k) {
    const int site = DeclAtSite(*a.doc, k);
    if (site >= 0) {
        // A declaration site: a body resolves to its spec (which holds the doc) first.
        Resolved r;
        const Ref self_ref{a.doc->decls.get(), site};
        if (self_ref.d().body) {
            for (const Ref &c : Counterparts(a, a.doc->decls.get(), self_ref.d())) r.decls.push_back(c);
        }
        r.decls.push_back(self_ref);
        return r;
    }
    if (k >= 2 && a.T(k - 1) == ".") {
        Resolved r;
        r.decls = a.DeclsAt(k);
        return r;
    }
    // An `end Name;`: the unit it ends.
    return a.ResolveName(k);
}

}  // namespace

// --- The API ----------------------------------------------------------------------------------------

std::shared_ptr<const AdaLspDocument> AdaLspAnalyze(const std::vector<std::string> &lines, const std::string &path) {
    auto doc = std::make_shared<AdaLspDocument>();
    doc->lines = lines;
    if (doc->lines.empty()) doc->lines.emplace_back();
    doc->path = path.empty() ? std::string() : Canonical(path);
    doc->real = path.empty() ? std::string() : RealPath(doc->path);
    doc->text = JoinLines(doc->lines);
    doc->toks = Lex(doc->text);
    doc->tok2sig.assign(doc->toks.size(), -1);
    for (size_t i = 0; i < doc->toks.size(); i++) {
        if (IsCodeTok(doc->toks[i])) {
            doc->tok2sig[i] = static_cast<int>(doc->sig.size());
            doc->sig.push_back(i);
            doc->lw.push_back(doc->toks[i].kind == TK::Ident ? Lower(doc->toks[i].text) : std::string(doc->toks[i].text));
        }
    }
    doc->line_first_tok.assign(doc->lines.size() + 1, doc->toks.size());
    for (size_t i = doc->toks.size(); i-- > 0;) {
        const int l = doc->toks[i].line;
        if (l >= 0 && static_cast<size_t>(l) < doc->line_first_tok.size()) doc->line_first_tok[static_cast<size_t>(l)] = i;
    }
    for (size_t l = doc->line_first_tok.size() - 1; l-- > 0;) {
        doc->line_first_tok[l] = std::min(doc->line_first_tok[l], doc->line_first_tok[l + 1]);
    }
    doc->tree = ts_parser_parse_string(Parser(), nullptr, doc->text.data(), static_cast<uint32_t>(doc->text.size()));
    auto fd = std::make_shared<FileDecls>();
    fd->path = doc->path;
    fd->real = doc->real;
    Extractor ex(doc->toks, fd.get(), true);
    ex.Run();
    fd->BuildMaps();
    doc->locals = std::move(ex.locals);
    doc->frames = std::move(ex.frames);
    doc->decls = fd;
    return doc;
}

void AdaLspSetWorkspace(const std::vector<std::string> &roots) {
    auto &index = IndexFiles();
    index.clear();
    // MEP_ADA_PATH first: the binding a workspace uses is what completion needs most.
    std::vector<std::string> all_roots = SplitPathList(std::getenv("MEP_ADA_PATH"));
    for (const std::string &r : roots) all_roots.push_back(r);
    std::vector<std::string> files;
    std::set<std::string> seen_roots, seen_real;
    ScanBudget budget;
    for (const std::string &r : all_roots) {
        if (r.empty()) continue;
        const std::string c = Canonical(r);
        if (!seen_roots.insert(RealPath(c)).second) continue;
        std::error_code ec;
        if (fs::is_directory(c, ec)) {
            ScanDir(c, &files, 0, &budget);
        } else if (fs::is_regular_file(c, ec)) {
            files.push_back(c);
        }
    }
    for (const std::string &f : files) {
        const std::string c = Canonical(f);
        const std::string real = RealPath(c);
        if (index.count(c) || !seen_real.insert(real).second) continue;
        auto fd = ReadAndExtract(c);
        if (!fd) continue;
        fd->path = c;
        fd->real = real;
        index[c] = fd;
    }
}

void AdaLspIndexFile(const std::string &path) {
    std::string c = Canonical(path);
    auto fd = ReadAndExtract(c);
    if (!fd) return;
    fd->real = RealPath(c);
    for (const auto &kv : IndexFiles()) {
        if (kv.second->real == fd->real) c = kv.first;
    }
    fd->path = c;
    IndexFiles()[c] = fd;
}

size_t AdaLspIndexSize() {
    size_t n = 0;
    for (const auto &kv : IndexFiles()) n += kv.second->decls.size();
    return n;
}

std::string AdaLspDocFor(const std::string &name_in, const AdaLspDocument *doc) {
    std::string name = Trim(name_in);
    const size_t paren = name.find('(');
    if (paren != std::string::npos) name = Trim(name.substr(0, paren));
    if (name.empty()) return std::string();
    const Analyzer a(doc);
    const std::string lname = Lower(name);
    const std::string last = LastSegment(lname);
    const std::string prefix = Prefix(lname);
    std::vector<Ref> hits;
    std::set<std::pair<const FileDecls *, int>> seen;
    auto add = [&](const Ref &r) {
        if (seen.insert({r.file, r.i}).second) hits.push_back(r);
    };
    if (!prefix.empty()) {
        // Pkg.Name: a package's member; Type.Name: a type's component or primitive operation.
        const std::string pkg = a.PackageKey(prefix);
        if (!pkg.empty()) {
            for (const Ref &r : a.MembersOfPackage(pkg)) {
                if (r.d().lname == last) add(r);
            }
        }
        if (hits.empty()) {
            for (const Ref &r : a.MembersOfType(prefix)) {
                if (r.d().lname == last) add(r);
            }
        }
        if (hits.empty() && doc && prefix.find('.') == std::string::npos) {
            // `df.select`: a local's member, through its declared type.
            std::string type;
            for (const Local &l : doc->locals) {
                if (l.lname == prefix && !l.type.empty()) type = l.type;
            }
            if (!type.empty() && Nominal(type) != prefix) return AdaLspDocFor(Nominal(type) + "." + last, doc);
        }
    } else {
        for (const Ref &r : Named(a.files, last)) {
            if (r.d().body) continue;
            add(r);
        }
        if (hits.empty()) {
            for (const Ref &r : Named(a.files, last)) add(r);
        }
    }
    if (hits.empty()) return std::string();
    std::stable_sort(hits.begin(), hits.end(), [](const Ref &x, const Ref &y) {
        auto rank = [](const Decl &d) { return IsPackageKind(d.kind) ? 0 : IsTypeKind(d.kind) ? 1 : 2; };
        return rank(x.d()) < rank(y.d());
    });
    std::string out;
    int shown = 0;
    std::set<std::string> listed;
    for (const Ref &h : hits) {
        if (shown >= 12) break;
        const Decl &d = h.d();
        if (!out.empty()) out += "\n\n---\n\n";
        out += DeclMarkdown(d);
        shown++;
        std::vector<Ref> members;
        if (IsPackageKind(d.kind) && !d.body) {
            const std::string key = d.kind == DK::Instance ? a.PackageKey(Lower(d.type)) : KeyOf(d);
            if (!key.empty()) members = a.MembersOfPackage(key);
        } else if (IsTypeKind(d.kind) && listed.insert(KeyOf(d)).second) {
            members = a.MembersOfType(KeyOf(d));
        }
        std::string list;
        int n = 0;
        for (const Ref &m : members) {
            if (n++ >= 300) break;
            const std::string s = FirstSentence(m.d().doc);
            list += "- `" + m.d().signature + "`" + (s.empty() ? "" : " — " + s) + "\n";
        }
        if (!list.empty()) out += "\n\n**Members**\n\n" + list;
    }
    while (!out.empty() && out.back() == '\n') out.pop_back();
    return out;
}

std::vector<AdaLspOutlineRow> AdaLspOutline(const AdaLspDocument &doc) {
    std::vector<AdaLspOutlineRow> out;
    for (const Decl &d : doc.decls->decls) {
        AdaLspOutlineRow r;
        r.kind = OutlineKind(d);
        r.name = d.name;
        r.qualified = Qualified(d);
        r.signature = d.signature;
        r.summary = FirstSentence(d.doc);
        r.line = d.line;
        r.depth = d.depth;
        out.push_back(r);
    }
    return out;
}

std::vector<AdaLspDiagnostic> AdaLspDiagnostics(const AdaLspDocument &doc) {
    std::vector<AdaLspDiagnostic> out;
    if (!doc.tree) return out;
    std::function<void(TSNode, int)> walk = [&](TSNode n, int depth) {
        if (out.size() >= 100 || depth > 500) return;
        if (ts_node_is_missing(n)) {
            AdaLspDiagnostic d;
            const TSPoint p = ts_node_start_point(n);
            d.range = {static_cast<int>(p.row), static_cast<int>(p.column), static_cast<int>(p.row),
                       static_cast<int>(p.column)};
            d.code = "missing";
            d.message = std::string("syntax error: missing '") + ts_node_type(n) + "'";
            out.push_back(d);
            return;
        }
        if (ts_node_is_error(n)) {
            // Recovery can wrap a whole unit in one ERROR; a nested ERROR or MISSING is the spot.
            if (ts_node_end_point(n).row > ts_node_start_point(n).row) {
                bool nested = false;
                const uint32_t cc = ts_node_child_count(n);
                for (uint32_t i = 0; i < cc && !nested; i++) {
                    const TSNode c = ts_node_child(n, i);
                    nested = ts_node_is_error(c) || ts_node_is_missing(c) || ts_node_has_error(c);
                }
                if (nested) {
                    for (uint32_t i = 0; i < cc; i++) walk(ts_node_child(n, i), depth + 1);
                    return;
                }
            }
            AdaLspDiagnostic d;
            const TSPoint a = ts_node_start_point(n), b = ts_node_end_point(n);
            d.range = {static_cast<int>(a.row), static_cast<int>(a.column), static_cast<int>(b.row),
                       static_cast<int>(b.column)};
            const std::string &l = doc.lines[std::min<size_t>(a.row, doc.lines.size() - 1)];
            if (d.range.end_line > d.range.line) {
                d.range.end_line = d.range.line;
                d.range.end_col = static_cast<int>(l.size());
            }
            d.code = "syntax-error";
            const std::string near = Trim(l.substr(std::min<size_t>(a.column, l.size()), 30));
            d.message = near.empty() ? "syntax error" : "syntax error near `" + near + "`";
            out.push_back(d);
            return;
        }
        if (!ts_node_has_error(n)) return;
        const uint32_t count = ts_node_child_count(n);
        for (uint32_t i = 0; i < count; i++) walk(ts_node_child(n, i), depth + 1);
    };
    walk(ts_tree_root_node(doc.tree), 0);
    return out;
}

std::vector<AdaLspDiagnostic> AdaLspGnatLint(const std::vector<std::string> &lines, const std::string &path,
                                             bool *ran) {
    std::vector<AdaLspDiagnostic> out;
    if (ran) *ran = false;
#if !defined(_WIN32)
    if (const char *off = std::getenv("MEP_ADA_LINT")) {
        if (std::string(off) == "0") return out;
    }
    std::string gcc;
    if (const char *env = std::getenv("MEP_GNAT_GCC")) {
        if (*env && access(env, X_OK) == 0) gcc = env;
    }
    if (gcc.empty()) {
        // GNAT's gcc is the one beside gnatmake (the gcc first on PATH may have no Ada front end).
        for (const std::string &dir : SplitPathList(std::getenv("PATH"))) {
            if (access((dir + "/gnatmake").c_str(), X_OK) == 0 && access((dir + "/gcc").c_str(), X_OK) == 0) {
                gcc = dir + "/gcc";
                break;
            }
        }
    }
    if (gcc.empty()) return out;
    char dir_tmpl[] = "/tmp/mep-ada-lint-XXXXXX";
    if (!mkdtemp(dir_tmpl)) return out;
    std::string base = path.empty() ? std::string("main.adb") : fs::path(path).filename().string();
    std::string ext = fs::path(base).extension().string();
    for (char &c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (ext != ".ads" && ext != ".adb") base = fs::path(base).stem().string() + ".adb";
    std::string safe;
    for (char c : base) safe += (std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '_' || c == '-') ? c : '_';
    const std::string file = std::string(dir_tmpl) + "/" + safe;
    {
        std::ofstream o(file, std::ios::binary);
        o << JoinLines(lines) << "\n";
    }
    const std::string cmd = "cd '" + std::string(dir_tmpl) + "' && '" + gcc + "' -c -gnats -gnat2022 '" + safe + "' 2>&1";
    std::string result;
    int status = -1;
    if (FILE *p = popen(cmd.c_str(), "r")) {
        char buf[512];
        size_t got;
        while ((got = std::fread(buf, 1, sizeof buf, p)) > 0) result.append(buf, got);
        status = pclose(p);
    }
    unlink(file.c_str());
    rmdir(dir_tmpl);
    // It ran when it exited 0 or reported on the file (not when it could not start).
    if (ran) *ran = status == 0 || result.find(safe + ":") != std::string::npos;
    // "main.adb:3:07: error: missing operand"
    std::istringstream in(result);
    std::string line;
    while (std::getline(in, line) && out.size() < 20) {
        if (!StartsWith(line, safe + ":")) continue;
        const std::string rest = line.substr(safe.size() + 1);
        int ln = 0, col = 0;
        char sev[16] = {0};
        if (std::sscanf(rest.c_str(), "%d:%d: %15[a-z]:", &ln, &col, sev) != 3) continue;
        const std::string severity = sev;
        if (severity != "error" && severity != "warning") continue;
        const size_t m = rest.find(severity + ":");
        AdaLspDiagnostic d;
        const int l = std::max(0, std::min(ln - 1, static_cast<int>(lines.size()) - 1));
        const int c = std::max(0, col - 1);
        d.range = {l, c, l, static_cast<int>(lines.empty() ? 0 : lines[static_cast<size_t>(l)].size())};
        if (d.range.end_col < c) d.range.end_col = c;
        d.severity = severity == "error" ? AdaLspSeverity::Error : AdaLspSeverity::Warning;
        d.code = "gnat";
        d.message = "gnat: " + Trim(rest.substr(m + severity.size() + 1));
        out.push_back(d);
    }
#else
    (void)lines;
    (void)path;
#endif
    return out;
}

std::string AdaLspFormatDiagnostic(const std::string &path, const AdaLspDiagnostic &d) {
    const char *sev = d.severity == AdaLspSeverity::Error         ? "error"
                      : d.severity == AdaLspSeverity::Warning     ? "warning"
                      : d.severity == AdaLspSeverity::Information ? "info"
                                                                  : "hint";
    return path + ":" + std::to_string(d.range.line + 1) + ":" + std::to_string(d.range.col + 1) + ": " + sev + ": " +
           d.message + " [" + d.code + "]";
}

bool AdaLspDiagnosticFails(const AdaLspDiagnostic &d) {
    return d.severity == AdaLspSeverity::Error || d.severity == AdaLspSeverity::Warning;
}

std::vector<AdaLspCompletionItem> AdaLspCompletions(const AdaLspDocument &doc, int line, int col) {
    std::vector<AdaLspCompletionItem> out;
    if (line < 0 || static_cast<size_t>(line) >= doc.lines.size()) return out;
    const std::string &l = doc.lines[static_cast<size_t>(line)];
    col = std::max(0, std::min(col, static_cast<int>(l.size())));
    int ws = col;
    while (ws > 0 && IsIdentChar(static_cast<unsigned char>(l[static_cast<size_t>(ws - 1)]))) ws--;
    const std::string prefix = l.substr(static_cast<size_t>(ws), static_cast<size_t>(col - ws));
    // Inside a string, character literal or comment: nothing.
    {
        bool inside = false;
        const int at = TokenAt(doc, line, col > 0 ? col - 1 : 0, &inside);
        if (at >= 0 && inside) {
            const Token &t = doc.toks[static_cast<size_t>(at)];
            const bool closed_before = (t.kind == TK::String || t.kind == TK::Char) &&
                                       t.col + static_cast<int>(t.text.size()) == col && t.text.size() > 1;
            if ((t.kind == TK::String || t.kind == TK::Char || t.kind == TK::Comment) && !closed_before) return out;
        }
    }
    size_t cur_tok = doc.line_first_tok[static_cast<size_t>(line)];
    while (cur_tok < doc.toks.size() && doc.toks[cur_tok].line == line && doc.toks[cur_tok].col < col &&
           doc.toks[cur_tok].kind != TK::Newline) {
        cur_tok++;
    }
    std::set<std::string> seen;
    auto add = [&](const std::string &label, AdaLspKind kind, const std::string &detail, const std::string &docs) {
        if (!prefix.empty() && !LowerStartsWith(label, prefix)) return;
        if (!seen.insert(Lower(label) + "\x01" + detail).second) return;
        if (out.size() >= 400) return;
        AdaLspCompletionItem it;
        it.label = label;
        it.insert_text = label;
        it.kind = kind;
        it.detail = detail;
        it.documentation = docs;
        it.replace_start = ws;
        it.replace_end = col;
        out.push_back(it);
    };
    auto add_decl = [&](const Decl &d) { add(d.name, CompletionKind(d), d.signature, RenderDoc(d.doc)); };
    const Analyzer a(&doc);
    int k = ws - 1;
    while (k >= 0 && (l[static_cast<size_t>(k)] == ' ' || l[static_cast<size_t>(k)] == '\t')) k--;
    // After a tick: attributes.
    if (k >= 0 && l[static_cast<size_t>(k)] == '\'') {
        bool inside = false;
        const int tick = TokenAt(doc, line, k, &inside);
        if (tick >= 0 && doc.toks[static_cast<size_t>(tick)].kind == TK::Punct) {
            for (const Attribute &at : kAttributes) add(at.name, AdaLspKind::Property, "attribute", at.doc);
        }
        return out;
    }
    // After `.`: members.
    if (k >= 0 && l[static_cast<size_t>(k)] == '.' && !(k > 0 && l[static_cast<size_t>(k - 1)] == '.')) {
        bool inside = false;
        const int dot_tok = TokenAt(doc, line, k, &inside);
        if (dot_tok < 0) return out;
        const int dk = doc.tok2sig[static_cast<size_t>(dot_tok)];
        if (dk < 1) return out;
        const Ty recv = a.TypeOf(dk - 1);
        if (!recv.ok()) return out;
        for (const Ref &r : a.MembersOf(recv)) {
            const Decl &d = r.d();
            if (d.kind == DK::Value && !recv.pkg.empty()) continue;  // literals come with their type
            add_decl(d);
        }
        if (!recv.pkg.empty()) {
            // The package's enumeration literals too (they are its declarations).
            for (const Ref &r : a.MembersOfPackage(recv.pkg)) {
                if (r.d().kind == DK::Value) add_decl(r.d());
            }
        }
        return out;
    }
    // Locals in scope.
    for (const Local &lc : doc.locals) {
        if (cur_tok < lc.scope_s || cur_tok > lc.scope_e) continue;
        add(lc.name, AdaLspKind::Variable, lc.type, "");
    }
    // Declarations: the document's, the index's (once something is typed), Standard's.
    for (const FileDecls *file : a.files) {
        const bool own = file == doc.decls.get();
        if (!own && prefix.empty()) continue;
        for (const Decl &d : file->decls) {
            if (d.member) continue;
            if (d.body && !own) continue;
            if (!own && !a.Visible(file, d)) continue;
            add_decl(d);
        }
    }
    for (const char *kw : kKeywords) add(kw, AdaLspKind::Keyword, "", "");
    return out;
}

AdaLspHoverInfo AdaLspHover(const AdaLspDocument &doc, int line, int col) {
    AdaLspHoverInfo info;
    const int k = NameAt(doc, line, col);
    if (k < 0) return info;
    const Token &t = doc.toks[doc.sig[static_cast<size_t>(k)]];
    info.range = {t.line, t.col, t.line, t.col + static_cast<int>(t.text.size())};
    const Analyzer a(&doc);
    if (k >= 1 && a.T(k - 1) == "'") {
        for (const Attribute &at : kAttributes) {
            if (Lower(at.name) == a.W(k)) {
                info.text = "```ada\n'" + std::string(at.name) + "\n```\n\n" + at.doc;
                info.found = true;
                return info;
            }
        }
        return info;
    }
    Resolved r = ResolveAt(a, k);
    if (r.local) {
        info.text = "```ada\n" + r.local->name + " : " + (r.local->param ? "" : "") + r.type + "\n```" +
                    (r.local->param ? "\n\n*parameter*" : "");
        if (r.type.empty()) info.text = "```ada\n" + r.local->name + "\n```";
        info.found = true;
        return info;
    }
    if (r.decls.empty()) return info;
    const bool prefixed = k >= 2 && a.T(k - 1) == "." && a.IsPrefixCall(k);
    const int nargs = a.T(k + 1) == "(" ? a.ArgCount(k + 1) : 0;
    a.Rank(&r.decls, prefixed ? nargs + 1 : nargs,
           (!prefixed && a.T(k + 1) == "(") ? a.FirstArgType(k + 1, 0) : std::string());
    std::string text;
    int shown = 0;
    for (const Ref &ref : r.decls) {
        if (shown >= 3) break;
        if (!text.empty()) text += "\n\n---\n\n";
        text += DeclMarkdown(ref.d());
        shown++;
        if (shown == 1 && r.decls.size() > 1 && IsSubprogramKind(ref.d().kind)) {
            size_t more = 0;
            for (size_t i = 1; i < r.decls.size(); i++) more += IsSubprogramKind(r.decls[i].d().kind) ? 1 : 0;
            if (more > 0) {
                text += "\n\n(+" + std::to_string(more) + " more overload" + (more == 1 ? "" : "s") + ")";
                break;
            }
        }
    }
    info.text = text;
    info.found = true;
    return info;
}

AdaLspSignatureHelp AdaLspSignatureAt(const AdaLspDocument &doc, int line, int col) {
    AdaLspSignatureHelp sh;
    if (line < 0 || static_cast<size_t>(line) >= doc.lines.size()) return sh;
    int last = -1;
    for (size_t i = 0; i < doc.sig.size(); i++) {
        const Token &t = doc.toks[doc.sig[i]];
        if (t.line > line || (t.line == line && t.col >= col)) break;
        last = static_cast<int>(i);
    }
    const Analyzer a(&doc);
    int depth = 0, commas = 0, open = -1;
    std::string named;  // `Name =>` of the argument being written
    for (int k = last; k >= 0 && last - k < 3000; k--) {
        const std::string_view t = a.T(k);
        if (t == ")" || t == "]") depth++;
        if (t == "(" || t == "[") {
            if (depth == 0) {
                if (t == "(") open = k;
                break;
            }
            depth--;
        }
        if (depth == 0 && t == "," ) commas++;
        if (depth == 0 && t == "=>" && commas == 0 && a.IsName(k - 1)) named = a.W(k - 1);
        if (depth == 0 && (t == ";" || a.W(k) == "begin" || a.W(k) == "then" || a.W(k) == "loop" || a.W(k) == "is")) break;
    }
    if (open < 1 || !a.IsName(open - 1)) return sh;
    const bool prefixed = a.IsPrefixCall(open - 1);
    std::vector<Ref> fns;
    for (const Ref &r : a.DeclsAt(open - 1)) {
        if (IsSubprogramKind(r.d().kind) && r.d().has_params) fns.push_back(r);
    }
    if (fns.empty()) return sh;
    const size_t skip = prefixed ? 1 : 0;
    const Ref *best = &fns.front();
    for (const Ref &r : fns) {
        if (r.d().params.size() > static_cast<size_t>(commas) + skip) {
            best = &r;
            break;
        }
    }
    const Decl &d = best->d();
    std::string label = d.name + " (";
    for (size_t p = skip; p < d.params.size(); p++) {
        if (p > skip) label += "; ";
        const std::string text = d.params[p].Text();
        label += text;
        sh.params.push_back(text);
    }
    label += ")";
    if (d.kind == DK::Function) label += " return " + d.type;
    sh.label = label;
    sh.documentation = RenderDoc(d.doc);
    if (fns.size() > 1) {
        sh.documentation += (sh.documentation.empty() ? "" : "\n\n") + std::string("(") + std::to_string(fns.size()) +
                            " overloads)";
    }
    int active = commas;
    if (!named.empty()) {
        for (size_t p = skip; p < d.params.size(); p++) {
            if (Lower(d.params[p].name) == named) active = static_cast<int>(p - skip);
        }
    }
    sh.active_param = std::min(active, std::max(0, static_cast<int>(sh.params.size()) - 1));
    sh.found = true;
    return sh;
}

std::vector<AdaLspLocation> AdaLspDefinition(const AdaLspDocument &doc, int line, int col) {
    std::vector<AdaLspLocation> out;
    const int k = NameAt(doc, line, col);
    if (k < 0) return out;
    const Analyzer a(&doc);
    auto loc_of = [&](const Ref &ref) {
        AdaLspLocation loc;
        loc.path = ref.file == doc.decls.get() ? std::string() : ref.file->path;
        loc.range = {ref.d().line, ref.d().col, ref.d().line, ref.d().end_col};
        return loc;
    };
    // On a declaration: its counterpart (spec <-> body).
    const int site = DeclAtSite(doc, k);
    if (site >= 0) {
        const Ref here{doc.decls.get(), site};
        for (const Ref &c : Counterparts(a, doc.decls.get(), here.d())) out.push_back(loc_of(c));
        return out;
    }
    Resolved r = ResolveAt(a, k);
    if (r.local) {
        const Token &t = doc.toks[r.local->decl_tok];
        out.push_back({"", {t.line, t.col, t.line, t.col + static_cast<int>(t.text.size())}});
        return out;
    }
    const bool prefixed = k >= 2 && a.T(k - 1) == "." && a.IsPrefixCall(k);
    const int nargs = a.T(k + 1) == "(" ? a.ArgCount(k + 1) : -1;
    a.Rank(&r.decls, nargs < 0 ? -1 : (prefixed ? nargs + 1 : nargs),
           (!prefixed && a.T(k + 1) == "(") ? a.FirstArgType(k + 1, 0) : std::string());
    for (const Ref &ref : r.decls) {
        if (ref.builtin()) continue;
        out.push_back(loc_of(ref));
        if (out.size() >= 12) break;
    }
    return out;
}

std::vector<AdaLspReference> AdaLspReferences(const AdaLspDocument &doc, int line, int col) {
    std::vector<AdaLspReference> out;
    const int k = NameAt(doc, line, col);
    if (k < 0) return out;
    const Analyzer a(&doc);
    const Resolved target = ResolveAt(a, k);
    const std::string lname = a.W(k);
    std::set<std::pair<int, int>> decl_pos;
    for (const Decl &d : doc.decls->decls) {
        if (d.lname == lname) decl_pos.insert({d.line, d.col});
    }
    for (int i = 0; i < a.NS(); i++) {
        if (a.W(i) != lname || !a.IsName(i)) continue;
        const size_t tok = doc.sig[static_cast<size_t>(i)];
        const bool after_dot = i >= 2 && a.T(i - 1) == ".";
        if (target.local) {
            if (tok < target.local->scope_s || tok > target.local->scope_e || after_dot) continue;
            if (a.LocalAt(tok, lname) != target.local) continue;
        } else if (!after_dot && a.LocalAt(tok, lname) != nullptr) {
            continue;  // a local of the same name
        }
        const Token &t = doc.toks[tok];
        AdaLspReference ref;
        ref.range = {t.line, t.col, t.line, t.col + static_cast<int>(t.text.size())};
        ref.is_definition = decl_pos.count({t.line, t.col}) > 0 || (target.local && tok == target.local->decl_tok);
        out.push_back(ref);
    }
    return out;
}

AdaLspRenameTarget AdaLspPrepareRename(const AdaLspDocument &doc, int line, int col) {
    AdaLspRenameTarget t;
    const int k = NameAt(doc, line, col);
    if (k < 0) return t;
    const Token &tok = doc.toks[doc.sig[static_cast<size_t>(k)]];
    if (IsReservedWord(tok.text)) return t;
    const Analyzer a(&doc);
    if (k >= 1 && a.T(k - 1) == "'") return t;  // an attribute
    const Resolved r = ResolveAt(a, k);
    if (!r.local) {
        bool own = false;
        for (const Ref &ref : r.decls) own = own || ref.file == doc.decls.get();
        if (!own) return t;  // declared elsewhere (the binding, Standard): renaming here would break it
    }
    t.found = true;
    t.range = {tok.line, tok.col, tok.line, tok.col + static_cast<int>(tok.text.size())};
    t.placeholder = std::string(tok.text);
    return t;
}

std::vector<AdaLspTextEdit> AdaLspRename(const AdaLspDocument &doc, int line, int col, const std::string &new_name,
                                         std::string *error) {
    std::vector<AdaLspTextEdit> edits;
    error->clear();
    bool ok = !new_name.empty() && std::isalpha(static_cast<unsigned char>(new_name[0]));
    for (size_t i = 0; i < new_name.size(); i++) {
        const char c = new_name[i];
        ok = ok && IsIdentChar(static_cast<unsigned char>(c));
        if (c == '_' && (i + 1 == new_name.size() || new_name[i + 1] == '_')) ok = false;  // no trailing or double _
    }
    if (!ok || IsReservedWord(new_name)) {
        *error = "not an Ada identifier: " + new_name;
        return edits;
    }
    const AdaLspRenameTarget t = AdaLspPrepareRename(doc, line, col);
    if (!t.found) {
        *error = "nothing to rename here (declared outside this file?)";
        return edits;
    }
    for (const AdaLspReference &r : AdaLspReferences(doc, line, col)) edits.push_back({r.range, new_name});
    return edits;
}

std::vector<AdaLspSymbol> AdaLspSymbols(const AdaLspDocument &doc) {
    std::vector<AdaLspSymbol> out;
    std::map<std::string, int> scope_index;  // container key -> symbol
    for (const Decl &d : doc.decls->decls) {
        AdaLspSymbol s;
        s.name = d.name;
        s.detail = d.signature;
        s.kind = SymbolKind(d);
        const int end_line = std::max(d.end_line, d.line);
        const int end_col = end_line < static_cast<int>(doc.lines.size())
                                ? static_cast<int>(doc.lines[static_cast<size_t>(end_line)].size())
                                : d.end_col;
        s.range = {d.line, 0, end_line, end_line == d.line ? std::max(end_col, d.end_col) : end_col};
        s.sel_range = {d.line, d.col, d.line, d.end_col};
        const std::string parent_key = d.kind == DK::Value ? d.enum_of : d.container;
        const auto it = scope_index.find(parent_key);
        if (it != scope_index.end()) s.parent = it->second;
        if (IsPackageKind(d.kind) || IsTypeKind(d.kind) || IsSubprogramKind(d.kind)) {
            scope_index[KeyOf(d)] = static_cast<int>(out.size());
        }
        out.push_back(s);
    }
    return out;
}

std::vector<AdaLspFold> AdaLspFolds(const AdaLspDocument &doc) {
    std::vector<AdaLspFold> out;
    if (doc.tree) {
        static const std::unordered_set<std::string> kFoldTypes = {
            "package_declaration", "generic_package_declaration", "package_body", "subprogram_body",
            "subprogram_declaration", "expression_function_declaration", "full_type_declaration",
            "private_extension_declaration", "task_type_declaration", "single_task_declaration", "task_body",
            "protected_type_declaration", "single_protected_declaration", "protected_body", "entry_body",
            "block_statement", "if_statement", "case_statement", "loop_statement", "extended_return_statement",
            "selective_accept", "accept_statement", "exception_handler", "record_aggregate",
            "positional_array_aggregate", "named_array_aggregate", "actual_parameter_part", "formal_part",
        };
        std::set<std::pair<int, int>> seen;
        std::function<void(TSNode, int)> walk = [&](TSNode n, int depth) {
            if (depth > 200) return;
            const TSPoint a = ts_node_start_point(n), b = ts_node_end_point(n);
            if (b.row > a.row && kFoldTypes.count(ts_node_type(n))) {
                int end = static_cast<int>(b.row);
                if (b.column == 0 && end > static_cast<int>(a.row)) end--;
                if (end > static_cast<int>(a.row) && seen.insert({static_cast<int>(a.row), end}).second) {
                    out.push_back({static_cast<int>(a.row), end, ""});
                }
            }
            const uint32_t count = ts_node_named_child_count(n);
            for (uint32_t i = 0; i < count; i++) walk(ts_node_named_child(n, i), depth + 1);
        };
        walk(ts_tree_root_node(doc.tree), 0);
    }
    // Runs of comment lines, and of context clauses (with/use) at the top.
    int run_start = -1, run_end = -1;
    for (size_t i = 0; i < doc.toks.size(); i++) {
        const Token &t = doc.toks[i];
        if (t.kind != TK::Comment) continue;
        const bool alone = i == 0 || doc.toks[i - 1].kind == TK::Newline;
        if (!alone) continue;
        if (run_end == t.line - 1) {
            run_end = t.line;
        } else {
            if (run_end > run_start && run_start >= 0) out.push_back({run_start, run_end, "comment"});
            run_start = run_end = t.line;
        }
    }
    if (run_end > run_start && run_start >= 0) out.push_back({run_start, run_end, "comment"});
    int ctx_start = -1, ctx_end = -1;
    for (size_t k = 0; k < doc.sig.size(); k++) {
        const std::string &w = doc.lw[k];
        const Token &t = doc.toks[doc.sig[k]];
        if (w == "with" || w == "use" || w == "limited" || (w == "private" && k + 1 < doc.sig.size() && doc.lw[k + 1] == "with")) {
            if (ctx_start < 0) ctx_start = t.line;
            while (k < doc.sig.size() && doc.lw[k] != ";") k++;
            if (k < doc.sig.size()) ctx_end = doc.toks[doc.sig[k]].line;
            continue;
        }
        break;
    }
    if (ctx_start >= 0 && ctx_end > ctx_start) out.push_back({ctx_start, ctx_end, "imports"});
    std::sort(out.begin(), out.end(), [](const AdaLspFold &x, const AdaLspFold &y) {
        return x.start_line != y.start_line ? x.start_line < y.start_line : x.end_line > y.end_line;
    });
    return out;
}
