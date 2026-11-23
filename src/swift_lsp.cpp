// The analysis half of mep's own Swift language server: see swift_lsp.h.
//
// A document is lexed with swift_format.h's lexer, whose tokens give the
// declarations (a token walk: types, extensions and their members,
// functions, properties, enum cases, each with its header as written, its
// parameters, types and DocC comment), the locals of function bodies and
// closures with their scopes, the expressions around the cursor and the
// folds; it is also parsed with the vendored tree-sitter-swift grammar for
// the syntax errors. Declarations of the workspace's other .swift files and
// of MEP_SWIFT_PATH live in a process-wide index (the same token walk, file
// by file), cheap enough to read a generated 60k-line binding at startup.
#include "swift_lsp.h"

#include <tree_sitter/api.h>

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <set>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "swift_format.h"

extern "C" const TSLanguage *tree_sitter_swift(void);

namespace fs = std::filesystem;

namespace {

using swiftfmt::Token;
using swiftfmt::TokKind;

std::string Trim(std::string_view s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) a++;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) b--;
    return std::string(s.substr(a, b - a));
}

bool IsIdentChar(unsigned char c) { return std::isalnum(c) || c == '_' || c >= 0x80; }

bool StartsWith(std::string_view s, std::string_view p) { return s.size() >= p.size() && s.substr(0, p.size()) == p; }

// Whitespace runs (also newlines) collapsed to one space; no space after ( [ < or before ) ] > , :.
std::string Collapse(std::string_view s) {
    std::string out;
    bool space = false;
    for (const char c : s) {
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            space = !out.empty();
            continue;
        }
        if (space && !(out.back() == '(' || out.back() == '[' || c == ')' || c == ']' || c == ',')) out += ' ';
        space = false;
        out += c;
    }
    return out;
}

bool LowerStartsWith(std::string_view s, std::string_view p) {
    if (s.size() < p.size()) return false;
    for (size_t i = 0; i < p.size(); i++) {
        if (std::tolower(static_cast<unsigned char>(s[i])) != std::tolower(static_cast<unsigned char>(p[i]))) return false;
    }
    return true;
}

std::string LastSegment(const std::string &name) {
    const size_t dot = name.rfind('.');
    return dot == std::string::npos ? name : name.substr(dot + 1);
}

// --- Declarations ---------------------------------------------------------------------------

enum class DK {
    Class, Struct, Enum, Actor, Protocol, Extension, Func, Init, Deinit, Subscript, Var, Let, Case, Typealias,
    Associatedtype, Import, Macro,
};

bool IsTypeKind(DK k) {
    return k == DK::Class || k == DK::Struct || k == DK::Enum || k == DK::Actor || k == DK::Protocol || k == DK::Typealias ||
           k == DK::Associatedtype;
}
bool IsNominal(DK k) { return k == DK::Class || k == DK::Struct || k == DK::Enum || k == DK::Actor || k == DK::Protocol; }
bool IsFuncKind(DK k) { return k == DK::Func || k == DK::Init || k == DK::Subscript || k == DK::Macro; }

const char *KindWord(DK k) {
    switch (k) {
        case DK::Class: return "class";
        case DK::Struct: return "struct";
        case DK::Enum: return "enum";
        case DK::Actor: return "actor";
        case DK::Protocol: return "protocol";
        case DK::Extension: return "extension";
        case DK::Func: return "func";
        case DK::Init: return "init";
        case DK::Deinit: return "deinit";
        case DK::Subscript: return "subscript";
        case DK::Var: return "var";
        case DK::Let: return "let";
        case DK::Case: return "case";
        case DK::Typealias: return "typealias";
        case DK::Associatedtype: return "associatedtype";
        case DK::Import: return "import";
        case DK::Macro: return "macro";
    }
    return "";
}

struct Param {
    std::string label;  // the argument label ("_" for none)
    std::string name;
    std::string type;
    bool has_default = false;
    std::string Text() const {
        std::string s = label == name ? name : label + " " + name;
        if (!type.empty()) s += ": " + type;
        if (has_default) s += " = ...";
        return s;
    }
};

struct Decl {
    DK kind = DK::Func;
    std::string name;
    std::string container;  // the enclosing type's qualified name ("" at the top level)
    std::string signature;  // the header as written, whitespace collapsed, attributes left out
    std::string type;       // property: its type; func/subscript: its return type; typealias: its value
    std::string doc;        // the DocC comment's text (markers stripped)
    std::vector<Param> params;
    std::vector<std::string> inherits;  // types and extensions: the inheritance list
    bool is_static = false;
    bool has_params = false;  // func/init/subscript/case with a parameter list
    int line = 0, col = 0, end_col = 0;  // the name's position
    int body_line = -1, body_end_line = -1;
    size_t init_s = 0, init_e = 0;  // a property's initializer tokens (document only)
    int depth = 0;
};

std::string Qualified(const Decl &d) { return d.container.empty() ? d.name : d.container + "." + d.name; }

struct FileDecls {
    std::string path;
    std::string real;
    std::vector<Decl> decls;
    std::unordered_map<std::string, std::vector<int>> by_name;
    std::unordered_map<std::string, std::vector<int>> by_container;  // by the container's last segment
    void BuildMaps() {
        by_name.clear();
        by_container.clear();
        for (size_t i = 0; i < decls.size(); i++) {
            by_name[decls[i].name].push_back(static_cast<int>(i));
            by_container[LastSegment(decls[i].container)].push_back(static_cast<int>(i));
        }
    }
};

// A local binding in a function body or closure (document only).
struct Local {
    std::string name;
    std::string type;          // as written, "" when inferred
    size_t init_s = 0, init_e = 0;  // the initializer's tokens (when no type)
    bool unwrap = false;       // if let / guard let: the initializer's type unwrapped
    bool element = false;      // for x in xs: the element type of the initializer
    bool param = false;
    size_t decl_tok = 0;       // the name's token
    size_t scope_s = 0, scope_e = 0;  // visible in these tokens
    size_t body_tok = SIZE_MAX;       // scoped to the block whose `{` is this token (if/for bodies)
    std::string doc;
};

// A bracket pair of the document (folds, scopes).
struct Frame {
    char ch = '{';
    size_t open = 0, close = 0;  // token indices
    int kind = 0;                // 0 block/closure, 1 type body, 2 function body
    std::string container;       // the enclosing type's qualified name inside it
    int decl = -1;               // the declaration it is the body of
};

// --- The token walk -------------------------------------------------------------------------

bool IsP(const Token &t, const char *s) { return t.kind == TokKind::Punct && t.text == s; }
bool IsKw(const Token &t, const char *s) { return t.kind == TokKind::Keyword && t.text == s; }
bool IsWord(const Token &t, const char *s) {
    return (t.kind == TokKind::Identifier || t.kind == TokKind::Keyword) && t.text == s;
}
bool IsName(const Token &t) { return t.kind == TokKind::Identifier; }
bool IsComment(const Token &t) { return t.kind == TokKind::Comment || t.kind == TokKind::DocComment; }
bool IsOpTok(const Token &t, const char *s) { return t.kind == TokKind::Operator && t.text == s; }

std::string Unticked(std::string_view s) {
    if (s.size() >= 2 && s.front() == '`' && s.back() == '`') return std::string(s.substr(1, s.size() - 2));
    return std::string(s);
}

const std::unordered_set<std::string_view> &Modifiers() {
    static const std::unordered_set<std::string_view> k = {
        "public", "private", "fileprivate", "internal", "open", "static", "final", "override", "mutating",
        "nonmutating", "lazy", "weak", "unowned", "required", "convenience", "dynamic", "optional", "indirect",
        "nonisolated", "isolated", "distributed", "prefix", "postfix", "infix", "package", "consuming", "borrowing",
        "__consuming", "unsafe",
    };
    return k;
}

// The DocC comment's text: `///` and `/** */` markers and the common leading `*` stripped.
std::string DocText(const std::vector<std::string_view> &comments) {
    std::vector<std::string> lines;
    for (std::string_view c : comments) {
        if (StartsWith(c, "///")) {
            std::string_view l = c.substr(3);
            if (!l.empty() && l[0] == ' ') l.remove_prefix(1);
            lines.emplace_back(l);
            continue;
        }
        std::string_view b = c;
        if (StartsWith(b, "/**")) b.remove_prefix(3);
        if (b.size() >= 2 && b.substr(b.size() - 2) == "*/") b.remove_suffix(2);
        size_t start = 0;
        while (start <= b.size()) {
            size_t nl = b.find('\n', start);
            if (nl == std::string_view::npos) nl = b.size();
            std::string_view l = b.substr(start, nl - start);
            size_t k = 0;
            while (k < l.size() && (l[k] == ' ' || l[k] == '\t')) k++;
            if (k < l.size() && l[k] == '*') {
                k++;
                if (k < l.size() && l[k] == ' ') k++;
            }
            l.remove_prefix(std::min(k, l.size()));
            lines.emplace_back(l);
            if (nl == b.size()) break;
            start = nl + 1;
        }
    }
    for (std::string &l : lines) {
        while (!l.empty() && (l.back() == ' ' || l.back() == '\t' || l.back() == '\r')) l.pop_back();
    }
    while (!lines.empty() && lines.front().empty()) lines.erase(lines.begin());
    while (!lines.empty() && lines.back().empty()) lines.pop_back();
    std::string out;
    for (size_t i = 0; i < lines.size(); i++) {
        if (i) out += '\n';
        out += lines[i];
    }
    return out;
}

class Extractor {
public:
    Extractor(std::string_view text, const std::vector<Token> &toks, FileDecls *out, bool locals)
        : text_(text), t_(toks), out_(out), want_locals_(locals) {}

    std::vector<Local> locals;
    std::vector<Frame> frames;

    void Run() {
        struct Open {
            size_t frame;
        };
        std::vector<Open> stack;
        bool stmt_start = true;
        for (size_t i = 0; i < t_.size(); i++) {
            const Token &tk = t_[i];
            if (tk.kind == TokKind::Newline || tk.kind == TokKind::Directive) {
                stmt_start = true;
                continue;
            }
            if (IsComment(tk)) continue;
            const Frame *top = stack.empty() ? nullptr : &frames[stack.back().frame];
            const int ctx = top ? (top->ch == '{' ? top->kind : -1) : 1;  // -1: inside ( or [
            const std::string container = top ? top->container : std::string();
            if (IsP(tk, "{") || IsP(tk, "(") || IsP(tk, "[")) {
                Frame f;
                f.ch = tk.text[0];
                f.open = i;
                f.close = t_.size();
                f.container = container;
                if (f.ch == '{') {
                    const auto pend = pending_.find(i);
                    if (pend != pending_.end()) {
                        f.kind = pend->second.kind;
                        f.decl = pend->second.decl;
                        if (f.kind == 1) f.container = pend->second.container;
                        if (f.decl >= 0) out_->decls[static_cast<size_t>(f.decl)].body_line = tk.line;
                    } else if (want_locals_) {
                        ClosureParams(i, frames.size());
                    }
                }
                frames.push_back(f);
                frame_by_open_[i] = frames.size() - 1;
                stack.push_back({frames.size() - 1});
                stmt_start = f.ch == '{';
                continue;
            }
            if (IsP(tk, "}") || IsP(tk, ")") || IsP(tk, "]")) {
                if (!stack.empty()) {
                    Frame &f = frames[stack.back().frame];
                    f.close = i;
                    if (f.decl >= 0) out_->decls[static_cast<size_t>(f.decl)].body_end_line = tk.line;
                    const size_t key = kOpen(stack.back().frame);
                    for (Local &l : locals) {
                        if (l.scope_e == key) l.scope_e = i;
                    }
                    stack.pop_back();
                }
                stmt_start = tk.text == "}";
                continue;
            }
            if (IsP(tk, ";")) {
                stmt_start = true;
                continue;
            }
            if (!stmt_start || ctx < 0) continue;
            stmt_start = false;
            const size_t frame_idx = stack.empty() ? SIZE_MAX : stack.back().frame;
            if (ctx == 2 || ctx == 0) {
                // A function body or block: local bindings, and nested functions/types as declarations.
                if (want_locals_) i = LocalStatement(i, frame_idx);
                continue;
            }
            const size_t r = Declaration(i, container, top && top->kind == 1);
            // A script's top-level statements bind locals too (if let, for, do { }).
            if (r == i && !top && want_locals_) {
                i = LocalStatement(i, SIZE_MAX);
            } else {
                i = r;
            }
        }
        for (Local &l : locals) {
            if (l.body_tok != SIZE_MAX) {
                const auto it = frame_by_open_.find(l.body_tok);
                l.scope_e = it == frame_by_open_.end() ? t_.size() : frames[it->second].close;
            }
            // Unclosed frames (and the top level) end at the end.
            if (l.scope_e >= kOpenBase) l.scope_e = t_.size();
        }
    }

private:
    std::string_view text_;
    const std::vector<Token> &t_;
    FileDecls *out_;
    bool want_locals_;
    struct Pending {
        int kind;
        int decl;
        std::string container;
    };
    std::unordered_map<size_t, Pending> pending_;  // a `{` token -> what it is the body of
    std::unordered_map<size_t, size_t> frame_by_open_;  // an opening token -> its frame

    static constexpr size_t kOpenBase = static_cast<size_t>(1) << 60;
    static size_t kOpen(size_t frame) { return frame == SIZE_MAX ? kOpenBase : kOpenBase + frame + 1; }

    size_t NextSig(size_t i) const {
        while (i < t_.size() && (t_[i].kind == TokKind::Newline || IsComment(t_[i]))) i++;
        return i;
    }
    // The next token on the same line (comments skipped), or t_.size().
    size_t NextOnLine(size_t i) const {
        while (i < t_.size() && IsComment(t_[i])) i++;
        if (i < t_.size() && t_[i].kind == TokKind::Newline) return t_.size();
        return i;
    }

    std::string Slice(size_t s, size_t e) const {
        if (s >= e || s >= t_.size()) return std::string();
        const size_t a = t_[s].offset;
        const size_t b = t_[e - 1].offset + t_[e - 1].text.size();
        return Collapse(text_.substr(a, b - a));
    }

    // Index after the bracket matching the opener at `i` (( [ { or <).
    size_t SkipBalanced(size_t i) const {
        if (i >= t_.size()) return i;
        if (t_[i].kind == TokKind::Operator && t_[i].text[0] == '<') {
            int depth = 0;
            for (size_t j = i; j < t_.size(); j++) {
                const Token &t = t_[j];
                if (t.kind == TokKind::Operator) {
                    for (const char c : t.text) {
                        if (c == '<') depth++;
                        if (c == '>') depth--;
                    }
                    if (depth <= 0) return j + 1;
                } else if (IsP(t, "{") || IsP(t, ";")) {
                    return j;  // not a generic clause after all
                }
            }
            return t_.size();
        }
        int depth = 0;
        for (size_t j = i; j < t_.size(); j++) {
            const Token &t = t_[j];
            if (IsP(t, "(") || IsP(t, "[") || IsP(t, "{")) depth++;
            if (IsP(t, ")") || IsP(t, "]") || IsP(t, "}")) {
                if (--depth == 0) return j + 1;
            }
        }
        return t_.size();
    }

    // The doc comment ending right before token `i` (with only attributes between).
    std::string DocBefore(size_t i) const {
        std::vector<std::string_view> parts;
        size_t j = i;
        int newlines = 0;
        while (j > 0) {
            const Token &t = t_[j - 1];
            if (t.kind == TokKind::Newline) {
                if (++newlines > 1) break;  // a blank line
                j--;
                continue;
            }
            if (t.kind == TokKind::DocComment) {
                parts.push_back(t.text);
                newlines = 0;
                j--;
                continue;
            }
            break;
        }
        std::reverse(parts.begin(), parts.end());
        return DocText(parts);
    }

    // The end of a statement/expression starting at `i`: a newline at bracket depth 0 not
    // followed by a continuation, `;`, a `,` at depth 0 (when stop_comma), or a closer.
    size_t ExprEnd(size_t i, bool stop_comma, bool stop_brace) const {
        int depth = 0;
        size_t j = i;
        while (j < t_.size()) {
            const Token &t = t_[j];
            if (IsP(t, "(") || IsP(t, "[")) {
                depth++;
            } else if (IsP(t, "{")) {
                if (depth == 0 && stop_brace) return j;
                j = SkipBalanced(j);
                continue;
            } else if (IsP(t, ")") || IsP(t, "]") || IsP(t, "}")) {
                if (depth == 0) return j;
                depth--;
            } else if (depth == 0 && (IsP(t, ";") || (stop_comma && IsP(t, ",")))) {
                return j;
            } else if (depth == 0 && t.kind == TokKind::Newline) {
                // Continues when the next line starts with `.member` or a binary operator, or this
                // line ended with one.
                size_t prev = j;
                while (prev > i && IsComment(t_[prev - 1])) prev--;
                const size_t n = NextSig(j);
                const bool prev_op = prev > i && t_[prev - 1].kind == TokKind::Operator && t_[prev - 1].text != "?" &&
                                     t_[prev - 1].text != "!";
                const bool next_chain = n < t_.size() && (IsP(t_[n], ".") || (t_[n].kind == TokKind::Operator &&
                                                                              t_[n].text != "!" && t_[n].text != "?"));
                const bool list = (!stop_comma && prev > i && IsP(t_[prev - 1], ",")) ||
                                  (stop_brace && n < t_.size() && (IsP(t_[n], "{") || IsKw(t_[n], "else")));
                if (!prev_op && !next_chain && !list) return j;
            } else if (depth == 0 && t.kind == TokKind::Directive) {
                return j;
            }
            j++;
        }
        return j;
    }

    // Parameters of the ( at `i`; returns the index after its ).
    size_t Params(size_t i, std::vector<Param> *out) const {
        const size_t close = SkipBalanced(i);
        size_t j = i + 1;
        while (j < close - 1) {
            // One parameter: [label] name : type [= default], up to a comma at depth 0.
            size_t e = j;
            int depth = 0;
            while (e < close - 1) {
                const Token &t = t_[e];
                if (IsP(t, "(") || IsP(t, "[") || IsP(t, "{")) depth++;
                if (IsP(t, ")") || IsP(t, "]") || IsP(t, "}")) depth--;
                if (t.kind == TokKind::Operator) {
                    for (const char c : t.text) {
                        if (c == '<') depth++;
                        if (c == '>' && t.text != "->") depth--;
                    }
                }
                if (depth == 0 && IsP(t, ",")) break;
                e++;
            }
            std::vector<size_t> words;
            size_t colon = e;
            for (size_t k = j; k < e; k++) {
                if (IsP(t_[k], ":")) {
                    colon = k;
                    break;
                }
                if (t_[k].kind == TokKind::Identifier || t_[k].kind == TokKind::Keyword) words.push_back(k);
            }
            if (!words.empty()) {
                Param p;
                p.name = Unticked(t_[words.back()].text);
                p.label = words.size() >= 2 ? Unticked(t_[words[words.size() - 2]].text) : p.name;
                size_t te = e;
                for (size_t k = colon; k < e; k++) {
                    if (IsOpTok(t_[k], "=")) {
                        te = k;
                        p.has_default = true;
                        break;
                    }
                }
                if (colon < e) p.type = Slice(colon + 1, te);
                out->push_back(p);
            }
            j = e + 1;
        }
        return close;
    }

    // Skips attributes (with their arguments) and modifiers from `i`; sets *is_static.
    size_t SkipPrefix(size_t i, bool *is_static) const {
        size_t j = i;
        while (j < t_.size()) {
            const Token &t = t_[j];
            if (t.kind == TokKind::Newline || IsComment(t)) {
                j++;
                continue;
            }
            if (t.kind == TokKind::Attribute) {
                j++;
                if (j < t_.size() && IsP(t_[j], "(") && t_[j].offset == t.offset + t.text.size()) j = SkipBalanced(j);
                continue;
            }
            if ((t.kind == TokKind::Identifier || t.kind == TokKind::Keyword) && Modifiers().count(t.text)) {
                // `open`/`optional`/... are also ordinary names: a modifier is followed by another word.
                const size_t n = NextSig(j + 1);
                if (n >= t_.size() || !(t_[n].kind == TokKind::Identifier || t_[n].kind == TokKind::Keyword)) {
                    if (!(n < t_.size() && IsP(t_[n], "("))) return j;
                }
                if (t.text == "static") *is_static = true;
                j++;
                if (j < t_.size() && IsP(t_[j], "(") && t_[j].offset == t.offset + t.text.size()) j = SkipBalanced(j);
                continue;
            }
            if (IsKw(t, "class")) {
                const size_t n = NextSig(j + 1);
                if (n < t_.size() && (IsKw(t_[n], "func") || IsKw(t_[n], "var") || IsKw(t_[n], "let") ||
                                      IsKw(t_[n], "subscript") || IsKw(t_[n], "typealias") ||
                                      (t_[n].kind == TokKind::Identifier && Modifiers().count(t_[n].text)))) {
                    *is_static = true;
                    j++;
                    continue;
                }
            }
            return j;
        }
        return j;
    }

    Decl Start(DK kind, size_t first, size_t name_tok, const std::string &container, bool is_static) const {
        Decl d;
        d.kind = kind;
        d.container = container;
        d.is_static = is_static;
        if (name_tok < t_.size()) {
            d.name = Unticked(t_[name_tok].text);
            d.line = t_[name_tok].line;
            d.col = t_[name_tok].col;
            d.end_col = d.col + static_cast<int>(t_[name_tok].text.size());
        }
        d.doc = DocBefore(first);
        return d;
    }

    // The first token of the header proper (after attributes on their own lines).
    size_t HeaderStart(size_t i) const {
        size_t j = i;
        while (j < t_.size()) {
            if (t_[j].kind == TokKind::Attribute) {
                size_t k = j + 1;
                if (k < t_.size() && IsP(t_[k], "(") && t_[k].offset == t_[j].offset + t_[j].text.size()) k = SkipBalanced(k);
                j = k;
                while (j < t_.size() && (t_[j].kind == TokKind::Newline || IsComment(t_[j]))) j++;
                continue;
            }
            break;
        }
        return j;
    }

    size_t Push(Decl d) {
        out_->decls.push_back(std::move(d));
        return out_->decls.size() - 1;
    }

    // A declaration at `i` in a type body or at the top level; returns the last token it used.
    size_t Declaration(size_t i, const std::string &container, bool in_type) {
        bool is_static = false;
        const size_t hs = HeaderStart(i);
        const size_t k = SkipPrefix(i, &is_static);
        if (k >= t_.size()) return i;
        const Token &kw = t_[k];
        auto header_end = [&](size_t from, bool *body) {
            // Up to the body's `{` at depth 0, or the end of the line(s).
            size_t j = from;
            int depth = 0;
            *body = false;
            while (j < t_.size()) {
                const Token &t = t_[j];
                if (IsP(t, "(") || IsP(t, "[")) depth++;
                if (IsP(t, ")") || IsP(t, "]")) {
                    if (depth == 0) return j;
                    depth--;
                }
                if (depth == 0 && IsP(t, "{")) {
                    *body = true;
                    return j;
                }
                if (depth == 0 && (IsP(t, "}") || IsP(t, ";"))) return j;
                if (depth == 0 && t.kind == TokKind::Newline) {
                    // A header continues onto the next line when it starts with `where`, `->`,
                    // `throws`, `{` or a `,`/`:` list.
                    size_t p = j;
                    while (p > from && IsComment(t_[p - 1])) p--;
                    const size_t n = NextSig(j);
                    if (n >= t_.size()) return j;
                    const Token &nt = t_[n];
                    const bool cont = IsP(nt, "{") || IsKw(nt, "where") || IsOpTok(nt, "->") || IsKw(nt, "throws") ||
                                      IsWord(nt, "async") || IsKw(nt, "rethrows") || IsP(nt, ",") ||
                                      IsP(nt, ":") || (p > from && (IsP(t_[p - 1], ",") || IsP(t_[p - 1], ":") ||
                                                                    IsOpTok(t_[p - 1], "->")));
                    if (!cont) return j;
                    j = n;
                    continue;
                }
                j++;
            }
            return j;
        };
        const std::string_view w = kw.text;
        DK kind;
        if (IsKw(kw, "class") || IsKw(kw, "struct") || IsKw(kw, "enum") || IsKw(kw, "protocol") ||
            IsKw(kw, "extension") || (IsWord(kw, "actor") && NextSig(k + 1) < t_.size() && IsName(t_[NextSig(k + 1)]))) {
            kind = w == "class" ? DK::Class : w == "struct" ? DK::Struct : w == "enum" ? DK::Enum
                 : w == "protocol" ? DK::Protocol : w == "extension" ? DK::Extension : DK::Actor;
            size_t n = NextSig(k + 1);
            if (n >= t_.size() || !(IsName(t_[n]) || t_[n].kind == TokKind::Keyword)) return k;
            // extension A.B: the name is the whole path.
            size_t name_end = n + 1;
            while (name_end + 1 < t_.size() && IsP(t_[name_end], ".") &&
                   (IsName(t_[name_end + 1]) || t_[name_end + 1].kind == TokKind::Keyword)) {
                name_end += 2;
            }
            Decl d = Start(kind, i, n, container, false);
            if (kind == DK::Extension) {
                d.name.clear();
                for (size_t q = n; q < name_end; q++) d.name += std::string(t_[q].text);
            }
            bool body = false;
            const size_t he = header_end(name_end, &body);
            // The inheritance list: after `:` up to `where` / `{`.
            size_t q = name_end;
            if (q < he && t_[q].kind == TokKind::Operator && t_[q].text[0] == '<') q = SkipBalanced(q);
            if (q < he && IsP(t_[q], ":")) {
                size_t s = q + 1;
                int depth = 0;
                for (size_t r = q + 1; r <= he; r++) {
                    const bool end = r == he || IsKw(t_[r], "where");
                    if (r < he && t_[r].kind == TokKind::Operator) {
                        for (const char c : t_[r].text) {
                            if (c == '<') depth++;
                            if (c == '>') depth--;
                        }
                    }
                    if (end || (depth == 0 && IsP(t_[r], ","))) {
                        std::string base = Slice(s, r);
                        if (!base.empty()) d.inherits.push_back(base);
                        s = r + 1;
                        if (end) break;
                    }
                }
            }
            d.signature = Slice(hs, he);
            const std::string inner = kind == DK::Extension ? d.name : (container.empty() ? d.name : container + "." + d.name);
            const int idx = static_cast<int>(Push(std::move(d)));
            if (body) pending_[he] = {1, idx, inner};
            return body ? he - 1 : he;
        }
        if (IsKw(kw, "func") || IsKw(kw, "init") || IsKw(kw, "subscript") || IsKw(kw, "deinit") ||
            (IsWord(kw, "macro") && NextSig(k + 1) < t_.size() && IsName(t_[NextSig(k + 1)]))) {
            kind = w == "func" ? DK::Func : w == "init" ? DK::Init : w == "subscript" ? DK::Subscript
                 : w == "deinit" ? DK::Deinit : DK::Macro;
            size_t n = k;
            if (kind == DK::Func || kind == DK::Macro) {
                n = NextSig(k + 1);
                if (n >= t_.size()) return k;
            }
            Decl d = Start(kind, i, n, container, is_static);
            if (kind == DK::Init) d.name = "init";
            size_t q = n + 1;
            if (kind == DK::Init && q < t_.size() && t_[q].kind == TokKind::Operator && (t_[q].text == "?" || t_[q].text == "!")) q++;
            if (q < t_.size() && t_[q].kind == TokKind::Operator && t_[q].text[0] == '<') q = SkipBalanced(q);
            if (q < t_.size() && IsP(t_[q], "(")) {
                d.has_params = true;
                q = Params(q, &d.params);
            }
            bool body = false;
            const size_t he = header_end(q, &body);
            for (size_t r = q; r < he; r++) {
                if (IsOpTok(t_[r], "->")) {
                    size_t e = he;
                    for (size_t s = r + 1; s < he; s++) {
                        if (IsKw(t_[s], "where")) {
                            e = s;
                            break;
                        }
                    }
                    d.type = Slice(r + 1, e);
                    break;
                }
            }
            if (kind == DK::Init) {
                d.type = container;
                if (n + 1 < t_.size() && IsOpTok(t_[n + 1], "?")) d.type += "?";
            }
            d.signature = Slice(hs, he);
            const int idx = static_cast<int>(Push(std::move(d)));
            if (body) pending_[he] = {2, idx, std::string()};
            return body ? he - 1 : he;
        }
        if (IsKw(kw, "var") || IsKw(kw, "let")) {
            kind = w == "var" ? DK::Var : DK::Let;
            size_t n = NextSig(k + 1);
            size_t last = k;
            while (n < t_.size()) {
                std::vector<size_t> names;
                size_t q = n;
                if (IsP(t_[n], "(")) {
                    q = SkipBalanced(n);
                    for (size_t r = n + 1; r + 1 < q; r++) {
                        if (IsName(t_[r])) names.push_back(r);
                    }
                } else if (IsName(t_[n]) || t_[n].kind == TokKind::Keyword) {
                    names.push_back(n);
                    q = n + 1;
                } else {
                    break;
                }
                std::string type;
                size_t init_s = 0, init_e = 0;
                bool body = false;
                size_t he = q;
                size_t eq = SIZE_MAX;
                if (q < t_.size() && IsP(t_[q], ":")) {
                    // The type: up to `=`, `{`, `,` or the end of the line at depth 0.
                    size_t e = q + 1;
                    int depth = 0;
                    while (e < t_.size()) {
                        const Token &t = t_[e];
                        if (IsP(t, "(") || IsP(t, "[")) depth++;
                        if (IsP(t, ")") || IsP(t, "]")) {
                            if (depth == 0) break;
                            depth--;
                        }
                        if (t.kind == TokKind::Operator) {
                            for (const char c : t.text) {
                                if (c == '<') depth++;
                                if (c == '>' && t.text != "->") depth--;
                            }
                        }
                        if (depth <= 0 && (IsOpTok(t, "=") || IsP(t, "{") || IsP(t, ",") || IsP(t, ";") ||
                                           IsP(t, "}") || t.kind == TokKind::Newline || IsComment(t))) {
                            break;
                        }
                        e++;
                    }
                    type = Slice(q + 1, e);
                    he = e;
                }
                const size_t sig_end = he;
                if (he < t_.size() && IsOpTok(t_[he], "=")) {
                    eq = he;
                    init_s = he + 1;
                    init_e = ExprEnd(he + 1, true, false);
                    he = init_e;
                } else if (he < t_.size() && IsP(t_[he], "{")) {
                    body = true;
                }
                for (const size_t nt : names) {
                    Decl d = Start(kind, i, nt, container, is_static);
                    d.type = type;
                    d.init_s = init_s;
                    d.init_e = init_e;
                    d.signature = Slice(hs, sig_end);
                    if (names.size() > 1) d.signature = std::string(w) + " " + d.name + (type.empty() ? "" : ": " + type);
                    const int idx = static_cast<int>(Push(std::move(d)));
                    if (body) pending_[he] = {2, idx, std::string()};
                }
                // The walk goes on into the initializer (closures in it are frames of their own).
                last = body ? he - 1 : eq != SIZE_MAX ? eq + 1 : he;
                if (body || eq != SIZE_MAX) break;
                if (he < t_.size() && IsP(t_[he], ",")) {
                    n = NextSig(he + 1);
                    continue;
                }
                break;
            }
            return last > k ? last - 1 : k;
        }
        if (IsKw(kw, "case") && in_type) {
            size_t n = NextSig(k + 1);
            size_t last = k;
            while (n < t_.size() && (IsName(t_[n]) || t_[n].kind == TokKind::Keyword)) {
                Decl d = Start(DK::Case, i, n, container, true);
                size_t q = n + 1;
                if (q < t_.size() && IsP(t_[q], "(")) {
                    d.has_params = true;
                    q = Params(q, &d.params);
                }
                if (q < t_.size() && IsOpTok(t_[q], "=")) q = ExprEnd(q + 1, true, false);
                d.signature = "case " + Slice(n, q);
                d.type = container;
                Push(std::move(d));
                last = q;
                if (q < t_.size() && IsP(t_[q], ",")) {
                    n = NextSig(q + 1);
                    continue;
                }
                break;
            }
            return last > k ? last - 1 : k;
        }
        if (IsKw(kw, "typealias") || IsKw(kw, "associatedtype")) {
            const size_t n = NextSig(k + 1);
            if (n >= t_.size()) return k;
            Decl d = Start(w == "typealias" ? DK::Typealias : DK::Associatedtype, i, n, container, false);
            const size_t e = ExprEnd(n + 1, false, true);
            for (size_t q = n + 1; q < e; q++) {
                if (IsOpTok(t_[q], "=")) {
                    d.type = Slice(q + 1, e);
                    break;
                }
            }
            d.signature = Slice(hs, e);
            Push(std::move(d));
            return e > k ? e - 1 : k;
        }
        if (IsKw(kw, "import") && container.empty()) {
            size_t n = NextSig(k + 1);
            // import struct Foo.Bar / import Foo
            if (n < t_.size() && t_[n].kind == TokKind::Keyword && n + 1 < t_.size()) n = NextSig(n + 1);
            if (n >= t_.size() || !IsName(t_[n])) return k;
            Decl d = Start(DK::Import, i, n, container, false);
            size_t e = n + 1;
            while (e + 1 < t_.size() && IsP(t_[e], ".") && IsName(t_[e + 1])) e += 2;
            d.signature = Slice(hs, e);
            Push(std::move(d));
            return e - 1;
        }
        return i;
    }

    // Closure parameters after the `{` at `i`: `{ x, y in`, `{ (x: T, y) in`, `{ [weak self] x in`.
    void ClosureParams(size_t i, size_t frame) {
        size_t j = NextSig(i + 1);
        if (j < t_.size() && IsP(t_[j], "[")) j = NextSig(SkipBalanced(j));  // a capture list
        std::vector<std::pair<size_t, std::string>> names;
        if (j < t_.size() && IsP(t_[j], "(")) {
            std::vector<Param> ps;
            const size_t close = Params(j, &ps);
            size_t r = j + 1;
            for (const Param &p : ps) {
                for (; r < close; r++) {
                    if (IsName(t_[r]) && t_[r].text == p.name) break;
                }
                if (r < close) names.push_back({r, p.type});
            }
            j = close;
        } else {
            while (j < t_.size() && IsName(t_[j])) {
                names.push_back({j, std::string()});
                j++;
                if (j < t_.size() && IsP(t_[j], ",")) {
                    j++;
                    continue;
                }
                break;
            }
        }
        // throws / async / -> T before `in`
        while (j < t_.size() && !IsKw(t_[j], "in") && t_[j].kind != TokKind::Newline && !IsP(t_[j], "{") &&
               !IsP(t_[j], "}") && (IsKw(t_[j], "throws") || IsWord(t_[j], "async") || IsOpTok(t_[j], "->") ||
                                    IsName(t_[j]) || IsP(t_[j], "?") || t_[j].kind == TokKind::Operator)) {
            j++;
        }
        if (j >= t_.size() || !IsKw(t_[j], "in")) return;
        for (const auto &nt : names) {
            Local l;
            l.name = Unticked(t_[nt.first].text);
            l.type = nt.second;
            l.param = true;
            l.decl_tok = nt.first;
            l.scope_s = i;
            l.scope_e = kOpen(frame);
            locals.push_back(l);
        }
    }

    // A statement in a function body at `i`: let/var bindings, if/guard/while let, for-in, nested
    // declarations. Returns the last token it used (the walk continues after it).
    size_t LocalStatement(size_t i, size_t frame) {
        bool is_static = false;
        const size_t k = SkipPrefix(i, &is_static);
        if (k >= t_.size()) return i;
        const Token &kw = t_[k];
        if (IsKw(kw, "let") || IsKw(kw, "var")) {
            size_t n = NextSig(k + 1);
            size_t last = k;
            while (n < t_.size()) {
                std::vector<size_t> names;
                size_t q = n;
                if (IsP(t_[n], "(")) {
                    q = SkipBalanced(n);
                    for (size_t r = n + 1; r + 1 < q; r++) {
                        if (IsName(t_[r])) names.push_back(r);
                    }
                } else if (IsName(t_[n])) {
                    names.push_back(n);
                    q = n + 1;
                } else {
                    break;
                }
                Local proto;
                if (q < t_.size() && IsP(t_[q], ":")) {
                    size_t e = q + 1;
                    int depth = 0;
                    while (e < t_.size()) {
                        const Token &t = t_[e];
                        if (IsP(t, "(") || IsP(t, "[")) depth++;
                        if (IsP(t, ")") || IsP(t, "]")) {
                            if (depth == 0) break;
                            depth--;
                        }
                        if (t.kind == TokKind::Operator) {
                            for (const char c : t.text) {
                                if (c == '<') depth++;
                                if (c == '>' && t.text != "->") depth--;
                            }
                        }
                        if (depth <= 0 && (IsOpTok(t, "=") || IsP(t, "{") || IsP(t, ",") || IsP(t, ";") || IsP(t, "}") ||
                                           t.kind == TokKind::Newline)) {
                            break;
                        }
                        e++;
                    }
                    proto.type = Slice(q + 1, e);
                    q = e;
                }
                size_t eq = SIZE_MAX;
                if (q < t_.size() && IsOpTok(t_[q], "=")) {
                    eq = q;
                    proto.init_s = q + 1;
                    proto.init_e = ExprEnd(q + 1, true, false);
                    q = proto.init_e;
                }
                for (const size_t nt : names) {
                    Local l = proto;
                    if (names.size() > 1) {
                        l.type.clear();
                        l.init_s = l.init_e = 0;
                    }
                    l.name = Unticked(t_[nt].text);
                    l.decl_tok = nt;
                    l.scope_s = nt;
                    l.scope_e = kOpen(frame);
                    l.doc = DocBefore(i);
                    locals.push_back(l);
                }
                last = eq != SIZE_MAX ? eq + 1 : q;
                if (eq != SIZE_MAX) break;
                if (q < t_.size() && IsP(t_[q], ",")) {
                    n = NextSig(q + 1);
                    continue;
                }
                break;
            }
            return last > k ? last - 1 : k;
        }
        if (IsKw(kw, "if") || IsKw(kw, "guard") || IsKw(kw, "while")) {
            // Condition bindings up to the body's `{`.
            const bool guard = IsKw(kw, "guard");
            const size_t body = ExprEnd(k + 1, false, true);
            size_t j = k + 1;
            std::vector<Local> found;
            while (j < body) {
                if ((IsKw(t_[j], "let") || IsKw(t_[j], "var")) && j + 1 < body && IsName(t_[j + 1])) {
                    Local l;
                    l.name = Unticked(t_[j + 1].text);
                    l.decl_tok = j + 1;
                    size_t q = j + 2;
                    if (q < body && IsP(t_[q], ":")) {
                        size_t e = q + 1;
                        while (e < body && !IsOpTok(t_[e], "=") && !IsP(t_[e], ",")) e++;
                        l.type = Slice(q + 1, e);
                        q = e;
                    }
                    if (q < body && IsOpTok(t_[q], "=")) {
                        l.init_s = q + 1;
                        l.init_e = ExprEnd(q + 1, true, true);
                        l.init_e = std::min(l.init_e, body);
                        l.unwrap = true;
                        q = l.init_e;
                    } else if (l.type.empty()) {
                        // `if let x {`: the outer x, unwrapped.
                        l.init_s = j + 1;
                        l.init_e = j + 2;
                        l.unwrap = true;
                    }
                    found.push_back(l);
                    j = q;
                    continue;
                }
                j++;
            }
            for (Local &l : found) {
                if (guard) {
                    l.scope_s = body;
                    l.scope_e = kOpen(frame);
                } else {
                    l.scope_s = body;
                    l.body_tok = body;
                }
                locals.push_back(l);
            }
            return k;
        }
        if (IsKw(kw, "for")) {
            // for [case] [let] pattern in expr {
            size_t j = NextSig(k + 1);
            if (j < t_.size() && IsKw(t_[j], "case")) j = NextSig(j + 1);
            if (j < t_.size() && (IsKw(t_[j], "let") || IsKw(t_[j], "var"))) j = NextSig(j + 1);
            std::vector<size_t> names;
            size_t q = j;
            if (j < t_.size() && IsP(t_[j], "(")) {
                q = SkipBalanced(j);
                for (size_t r = j + 1; r + 1 < q; r++) {
                    if (IsName(t_[r])) names.push_back(r);
                }
            } else if (j < t_.size() && IsName(t_[j])) {
                names.push_back(j);
                q = j + 1;
            }
            std::string type;
            if (q < t_.size() && IsP(t_[q], ":")) {
                size_t e = q + 1;
                while (e < t_.size() && !IsKw(t_[e], "in")) e++;
                type = Slice(q + 1, e);
                q = e;
            }
            if (q >= t_.size() || !IsKw(t_[q], "in")) return k;
            const size_t body = ExprEnd(q + 1, false, true);
            for (const size_t nt : names) {
                Local l;
                l.name = Unticked(t_[nt].text);
                l.decl_tok = nt;
                l.type = names.size() == 1 ? type : std::string();
                if (names.size() == 1 && type.empty()) {
                    l.init_s = q + 1;
                    l.init_e = body;
                    l.element = true;
                }
                l.scope_s = body;
                l.body_tok = body;
                locals.push_back(l);
            }
            return q;
        }
        if (IsKw(kw, "catch")) {
            const size_t body = ExprEnd(k + 1, false, true);
            Local l;
            l.name = "error";
            l.type = "Error";
            l.decl_tok = k;
            l.scope_s = body;
            l.body_tok = body;
            for (size_t j = k + 1; j < body; j++) {
                if (IsKw(t_[j], "let") && j + 1 < body && IsName(t_[j + 1])) {
                    l.name = Unticked(t_[j + 1].text);
                    l.decl_tok = j + 1;
                    l.type.clear();
                    for (size_t r = j + 2; r + 1 < body; r++) {
                        if (IsKw(t_[r], "as")) l.type = Slice(r + 1, body);
                    }
                    if (l.type.empty()) l.type = "Error";
                }
            }
            locals.push_back(l);
            return k;
        }
        // Nested functions and types are declarations of the document (no container).
        if (IsKw(kw, "func") || IsKw(kw, "struct") || IsKw(kw, "class") || IsKw(kw, "enum")) {
            const size_t before = out_->decls.size();
            const size_t r = Declaration(i, std::string(), false);
            for (size_t d = before; d < out_->decls.size(); d++) out_->decls[d].depth = -1;  // local
            // The function's parameters are locals of its body.
            return r;
        }
        return i;
    }
};

// The parameters of a function declaration become locals of its body (document only); the
// Extractor records the body frames, so this runs after the walk.
void ParamLocals(const FileDecls &fd, const std::vector<Token> &toks, const std::vector<Frame> &frames,
                 std::vector<Local> *locals) {
    for (const Frame &f : frames) {
        if (f.kind != 2 || f.decl < 0) continue;
        const Decl &d = fd.decls[static_cast<size_t>(f.decl)];
        for (const Param &p : d.params) {
            Local l;
            l.name = p.name;
            l.type = p.type;
            l.param = true;
            l.scope_s = f.open;
            l.scope_e = f.close;
            // The parameter's own token, for definition: search the header backwards.
            l.decl_tok = f.open;
            for (size_t j = f.open; j-- > 0;) {
                if (toks[j].line < d.line) break;
                if (toks[j].kind == TokKind::Identifier && toks[j].text == p.name) {
                    l.decl_tok = j;
                    break;
                }
            }
            locals->push_back(l);
        }
        // Accessors of a property: `newValue` in set, `oldValue` in didSet.
    }
}

std::vector<std::string> SplitLines(const std::string &text) {
    std::vector<std::string> lines;
    std::string cur;
    for (char c : text) {
        if (c == '\n') {
            if (!cur.empty() && cur.back() == '\r') cur.pop_back();
            lines.push_back(cur);
            cur.clear();
        } else {
            cur += c;
        }
    }
    if (!cur.empty() && cur.back() == '\r') cur.pop_back();
    lines.push_back(cur);
    return lines;
}

std::string JoinLines(const std::vector<std::string> &lines) {
    std::string out;
    size_t n = 0;
    for (const std::string &l : lines) n += l.size() + 1;
    out.reserve(n);
    for (size_t i = 0; i < lines.size(); i++) {
        if (i) out += '\n';
        out += lines[i];
    }
    return out;
}

// String tokens with interpolations split into literal parts (kind String) and the code tokens
// of each `\( ... )`, so completion, hover and the rest see the code inside a string.
std::vector<Token> SplitInterpolations(std::string_view text, const std::vector<Token> &toks, int depth = 0) {
    std::vector<Token> out;
    out.reserve(toks.size());
    for (const Token &t : toks) {
        if (t.kind != TokKind::String || depth > 8 || t.text.find('\\') == std::string_view::npos) {
            out.push_back(t);
            continue;
        }
        const std::string_view s = t.text;
        size_t hashes = 0;
        while (hashes < s.size() && s[hashes] == '#') hashes++;
        size_t part = 0;  // the start of the current literal part (offset in s)
        size_t j = hashes;
        int line = t.line, col = t.col;  // the position of s[j]
        auto advance = [&](size_t to) {
            for (; j < to && j < s.size(); j++) {
                if (s[j] == '\n') {
                    line++;
                    col = 0;
                } else {
                    col++;
                }
            }
        };
        int part_line = t.line, part_col = t.col;
        bool any = false;
        while (j < s.size()) {
            if (s[j] != '\\') {
                advance(j + 1);
                continue;
            }
            size_t q = j + 1;
            size_t h = 0;
            while (h < hashes && q < s.size() && s[q] == '#') {
                h++;
                q++;
            }
            if (h != hashes || q >= s.size() || s[q] != '(') {
                advance(q + 1);
                continue;
            }
            // `\(` at j: lex what follows up to the matching `)`.
            advance(q + 1);  // past `(`
            const size_t code_start = q + 1;
            const std::string_view rest = s.substr(code_start);
            const std::vector<Token> sub = swiftfmt::Lex(rest);
            int pd = 0;
            size_t close = std::string_view::npos;
            std::vector<Token> code;
            for (const Token &c : sub) {
                if (c.kind == TokKind::Punct && c.text == "(") pd++;
                if (c.kind == TokKind::Punct && c.text == ")") {
                    if (pd == 0) {
                        close = c.offset;
                        break;
                    }
                    pd--;
                }
                Token a = c;
                a.offset = t.offset + code_start + c.offset;
                a.line = line + c.line;
                a.end_line = line + c.end_line;
                a.col = c.line == 0 ? col + c.col : c.col;
                code.push_back(a);
            }
            if (close == std::string_view::npos) break;
            // The literal part up to and including `\(`.
            Token lit = t;
            lit.text = s.substr(part, code_start - part);
            lit.offset = t.offset + part;
            lit.line = part_line;
            lit.col = part_col;
            lit.end_line = line;
            out.push_back(lit);
            const std::vector<Token> inner = SplitInterpolations(text, code, depth + 1);
            out.insert(out.end(), inner.begin(), inner.end());
            advance(code_start + close);
            part = j;
            part_line = line;
            part_col = col;
            advance(j + 1);  // past `)`
            any = true;
        }
        if (!any) {
            out.push_back(t);
            continue;
        }
        Token lit = t;
        lit.text = s.substr(part);
        lit.offset = t.offset + part;
        lit.line = part_line;
        lit.col = part_col;
        lit.end_line = t.end_line;
        out.push_back(lit);
    }
    return out;
}

std::shared_ptr<FileDecls> ExtractDecls(const std::string &path, std::string_view text, const std::vector<Token> &toks) {
    auto fd = std::make_shared<FileDecls>();
    fd->path = path;
    Extractor(text, toks, fd.get(), false).Run();
    fd->BuildMaps();
    return fd;
}

TSParser *Parser() {
    static TSParser *parser = [] {
        TSParser *p = ts_parser_new();
        ts_parser_set_language(p, tree_sitter_swift());
        return p;
    }();
    return parser;
}

// --- The index ------------------------------------------------------------------------------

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
    const std::vector<Token> toks = swiftfmt::Lex(text);
    return ExtractDecls(path, text, toks);
}

bool IsSwiftFile(const fs::path &p) { return p.extension() == ".swift"; }

// The .swift files under `dir`. Symlinked directories (a nix `result`, a venv's lib64), build output
// (build/, target/, .build/, a CMake build tree), node_modules and hidden directories are not
// entered, and the walk stops after `budget` entries or two seconds, so a workspace on a slow disk
// still opens quickly.
struct ScanBudget {
    long entries = 200000;
    std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
};

void ScanDir(const fs::path &dir, std::vector<std::string> *out, int depth, ScanBudget *budget) {
    if (depth > 14 || out->size() > 6000 || budget->entries <= 0 || std::chrono::steady_clock::now() > budget->deadline) {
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
            if (IsSwiftFile(e.path()) && e.is_regular_file(ec)) out->push_back(e.path().string());
            continue;
        }
        if (e.is_directory(ec)) {
            if (name == "build" || name == "target" || name == "node_modules" || name == "venv" || name == "_deps" ||
                name == "__pycache__" || name == "CMakeFiles" || name == "result" || name == "dist-newstyle" ||
                name == "_build" || name == "zig-out" || name == "zig-cache" || name == "bin" || name == "obj" ||
                name == "DerivedData" || name == "Pods" || name == "Carthage") {
                continue;
            }
            ScanDir(e.path(), out, depth + 1, budget);
        } else if (IsSwiftFile(e.path())) {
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

// --- DocC to Markdown -------------------------------------------------------------------------

// ``Symbol`` (a DocC symbol link) reads as `Symbol`.
std::string RenderDoc(const std::string &doc) {
    std::string out;
    out.reserve(doc.size());
    for (size_t i = 0; i < doc.size(); i++) {
        if (doc.compare(i, 2, "``") == 0 && doc.compare(i, 3, "```") != 0) {
            const size_t e = doc.find("``", i + 2);
            if (e != std::string::npos && doc.find('\n', i) > e) {
                out += '`';
                out += doc.substr(i + 2, e - i - 2);
                out += '`';
                i = e + 1;
                continue;
            }
        }
        out += doc[i];
    }
    return out;
}

// The first sentence of the doc's first paragraph.
std::string FirstSentence(const std::string &doc) {
    std::string para;
    std::istringstream in(doc);
    std::string line;
    while (std::getline(in, line)) {
        const std::string t = Trim(line);
        if (t.empty()) {
            if (!para.empty()) break;
            continue;
        }
        if (StartsWith(t, "- ") || StartsWith(t, "```") || StartsWith(t, "#")) break;
        if (!para.empty()) para += ' ';
        para += t;
    }
    for (size_t i = 0; i + 1 < para.size(); i++) {
        if (para[i] == '.' && para[i + 1] == ' ') return RenderDoc(para.substr(0, i + 1));
    }
    return RenderDoc(para);
}

}  // namespace

// --- The document -----------------------------------------------------------------------------

class SwiftLspDocument {
public:
    std::vector<std::string> lines;
    std::string text;
    std::string path;
    std::string real;
    std::vector<Token> toks;
    std::vector<size_t> line_first_tok;  // first token index at or after each line
    TSTree *tree = nullptr;
    std::shared_ptr<FileDecls> decls;
    std::vector<Local> locals;
    std::vector<Frame> frames;

    SwiftLspDocument() = default;
    SwiftLspDocument(const SwiftLspDocument &) = delete;
    SwiftLspDocument &operator=(const SwiftLspDocument &) = delete;
    ~SwiftLspDocument() {
        if (tree) ts_tree_delete(tree);
    }
};

namespace {

// A declaration somewhere: in the document or in the index.
struct Ref {
    const FileDecls *file = nullptr;
    int index = -1;
    bool ok() const { return file && index >= 0; }
    const Decl &d() const { return file->decls[static_cast<size_t>(index)]; }
    bool operator==(const Ref &o) const { return file == o.file && index == o.index; }
};

std::vector<const FileDecls *> Files(const SwiftLspDocument &doc) {
    std::vector<const FileDecls *> out;
    out.push_back(doc.decls.get());
    for (const auto &kv : IndexFiles()) {
        if (!doc.real.empty() && kv.second->real == doc.real) continue;
        out.push_back(kv.second.get());
    }
    return out;
}

std::vector<Ref> Named(const SwiftLspDocument &doc, const std::string &name) {
    std::vector<Ref> out;
    for (const FileDecls *f : Files(doc)) {
        const auto it = f->by_name.find(name);
        if (it == f->by_name.end()) continue;
        for (const int i : it->second) out.push_back({f, i});
    }
    return out;
}

// --- Types ------------------------------------------------------------------------------------

std::string Unwrap(std::string t) {
    t = Trim(t);
    while (!t.empty() && (t.back() == '?' || t.back() == '!')) t.pop_back();
    if (StartsWith(t, "Optional<") && !t.empty() && t.back() == '>') t = t.substr(9, t.size() - 10);
    if (StartsWith(t, "some ")) t = t.substr(5);
    if (StartsWith(t, "any ")) t = t.substr(4);
    if (StartsWith(t, "inout ")) t = t.substr(6);
    if (StartsWith(t, "__owned ")) t = t.substr(8);
    if (t.size() >= 2 && t.front() == '(' && t.back() == ')' && t.find(',') == std::string::npos) t = Trim(t.substr(1, t.size() - 2));
    return t;
}

// The element type of a collection type: [T] -> T, [K: V] -> V, Array<T>/Set<T>/ArraySlice<T> -> T.
std::string ElementOf(const std::string &type_in) {
    const std::string t = Unwrap(type_in);
    if (t.size() >= 2 && t.front() == '[' && t.back() == ']') {
        const std::string inner = t.substr(1, t.size() - 2);
        int depth = 0;
        for (size_t i = 0; i < inner.size(); i++) {
            const char c = inner[i];
            if (c == '[' || c == '(' || c == '<') depth++;
            if (c == ']' || c == ')' || c == '>') depth--;
            if (c == ':' && depth == 0) return Trim(inner.substr(i + 1));
        }
        return Trim(inner);
    }
    for (const char *g : {"Array<", "Set<", "ArraySlice<", "ContiguousArray<"}) {
        if (StartsWith(t, g) && t.back() == '>') return Trim(t.substr(std::strlen(g), t.size() - std::strlen(g) - 1));
    }
    if (t == "String" || t == "Substring") return "Character";
    return std::string();
}

// The nominal name to look members up by: generic arguments and a module prefix dropped.
std::string NominalOf(const std::string &type_in) {
    std::string t = Unwrap(type_in);
    if (t.empty()) return t;
    if (t.front() == '[') return ElementOf(t).empty() ? t : (t.find(':') != std::string::npos ? "Dictionary" : "Array");
    const size_t lt = t.find('<');
    if (lt != std::string::npos) t = t.substr(0, lt);
    return t;
}

// A type as the context knows it: the type itself (meta) or a value of it.
struct Ty {
    std::string name;  // as written ("DataFrame?", "[Double]")
    bool meta = false;
    bool ok() const { return !name.empty(); }
};

// Built-in members of the standard library's commonest types, for completion and chaining.
struct Builtin {
    const char *type;
    const char *name;
    const char *sig;
    const char *result;  // "$E" the element type, "$S" the receiver
    bool func;
};

const Builtin kBuiltins[] = {
    {"String", "count", "var count: Int", "Int", false},
    {"String", "isEmpty", "var isEmpty: Bool", "Bool", false},
    {"String", "first", "var first: Character?", "Character?", false},
    {"String", "last", "var last: Character?", "Character?", false},
    {"String", "hasPrefix", "func hasPrefix(_ prefix: String) -> Bool", "Bool", true},
    {"String", "hasSuffix", "func hasSuffix(_ suffix: String) -> Bool", "Bool", true},
    {"String", "contains", "func contains(_ other: String) -> Bool", "Bool", true},
    {"String", "lowercased", "func lowercased() -> String", "String", true},
    {"String", "uppercased", "func uppercased() -> String", "String", true},
    {"String", "split", "func split(separator: Character, maxSplits: Int = Int.max, omittingEmptySubsequences: Bool = true) -> [Substring]", "[Substring]", true},
    {"String", "replacingOccurrences", "func replacingOccurrences(of target: String, with replacement: String) -> String", "String", true},
    {"String", "trimmingCharacters", "func trimmingCharacters(in set: CharacterSet) -> String", "String", true},
    {"String", "append", "mutating func append(_ other: String)", "", true},
    {"String", "removeFirst", "mutating func removeFirst() -> Character", "Character", true},
    {"String", "removeLast", "mutating func removeLast() -> Character", "Character", true},
    {"String", "dropFirst", "func dropFirst(_ k: Int = 1) -> Substring", "Substring", true},
    {"String", "dropLast", "func dropLast(_ k: Int = 1) -> Substring", "Substring", true},
    {"String", "prefix", "func prefix(_ maxLength: Int) -> Substring", "Substring", true},
    {"String", "suffix", "func suffix(_ maxLength: Int) -> Substring", "Substring", true},
    {"String", "firstIndex", "func firstIndex(of element: Character) -> String.Index?", "String.Index?", true},
    {"String", "index", "func index(after i: String.Index) -> String.Index", "String.Index", true},
    {"String", "padding", "func padding(toLength newLength: Int, withPad padString: String, startingAt padIndex: Int) -> String", "String", true},
    {"String", "utf8", "var utf8: String.UTF8View", "String.UTF8View", false},
    {"Array", "count", "var count: Int", "Int", false},
    {"Array", "isEmpty", "var isEmpty: Bool", "Bool", false},
    {"Array", "first", "var first: Element?", "$E?", false},
    {"Array", "last", "var last: Element?", "$E?", false},
    {"Array", "indices", "var indices: Range<Int>", "Range<Int>", false},
    {"Array", "append", "mutating func append(_ newElement: Element)", "", true},
    {"Array", "insert", "mutating func insert(_ newElement: Element, at i: Int)", "", true},
    {"Array", "remove", "mutating func remove(at index: Int) -> Element", "$E", true},
    {"Array", "removeAll", "mutating func removeAll()", "", true},
    {"Array", "contains", "func contains(_ element: Element) -> Bool", "Bool", true},
    {"Array", "map", "func map<T>(_ transform: (Element) throws -> T) rethrows -> [T]", "", true},
    {"Array", "compactMap", "func compactMap<T>(_ transform: (Element) throws -> T?) rethrows -> [T]", "", true},
    {"Array", "flatMap", "func flatMap<S>(_ transform: (Element) throws -> S) rethrows -> [S.Element]", "", true},
    {"Array", "filter", "func filter(_ isIncluded: (Element) throws -> Bool) rethrows -> [Element]", "$S", true},
    {"Array", "reduce", "func reduce<Result>(_ initialResult: Result, _ nextPartialResult: (Result, Element) throws -> Result) rethrows -> Result", "", true},
    {"Array", "sorted", "func sorted() -> [Element]", "$S", true},
    {"Array", "reversed", "func reversed() -> [Element]", "$S", true},
    {"Array", "enumerated", "func enumerated() -> EnumeratedSequence<[Element]>", "", true},
    {"Array", "joined", "func joined(separator: String = \"\") -> String", "String", true},
    {"Array", "firstIndex", "func firstIndex(of element: Element) -> Int?", "Int?", true},
    {"Array", "max", "func max() -> Element?", "$E?", true},
    {"Array", "min", "func min() -> Element?", "$E?", true},
    {"Array", "prefix", "func prefix(_ maxLength: Int) -> ArraySlice<Element>", "$S", true},
    {"Array", "dropFirst", "func dropFirst(_ k: Int = 1) -> ArraySlice<Element>", "$S", true},
    {"Array", "forEach", "func forEach(_ body: (Element) throws -> Void) rethrows", "", true},
    {"Dictionary", "count", "var count: Int", "Int", false},
    {"Dictionary", "isEmpty", "var isEmpty: Bool", "Bool", false},
    {"Dictionary", "keys", "var keys: Dictionary<Key, Value>.Keys", "", false},
    {"Dictionary", "values", "var values: Dictionary<Key, Value>.Values", "", false},
    {"Dictionary", "removeValue", "mutating func removeValue(forKey key: Key) -> Value?", "", true},
    {"Double", "isNaN", "var isNaN: Bool", "Bool", false},
    {"Double", "isInfinite", "var isInfinite: Bool", "Bool", false},
    {"Double", "isFinite", "var isFinite: Bool", "Bool", false},
    {"Double", "magnitude", "var magnitude: Double", "Double", false},
    {"Double", "rounded", "func rounded() -> Double", "Double", true},
    {"Double", "squareRoot", "func squareRoot() -> Double", "Double", true},
    {"Double", "description", "var description: String", "String", false},
    {"Int", "description", "var description: String", "String", false},
    {"Int", "magnitude", "var magnitude: UInt", "UInt", false},
    {"Int", "isMultiple", "func isMultiple(of other: Int) -> Bool", "Bool", true},
};

// --- Tokens around the cursor --------------------------------------------------------------

bool SigTok(const Token &t) { return t.kind != TokKind::Newline && !IsComment(t); }

int PrevSig(const SwiftLspDocument &doc, int i) {
    i--;
    while (i >= 0 && !SigTok(doc.toks[static_cast<size_t>(i)])) i--;
    return i;
}

int NextSigTok(const SwiftLspDocument &doc, int i) {
    i++;
    while (i < static_cast<int>(doc.toks.size()) && !SigTok(doc.toks[static_cast<size_t>(i)])) i++;
    return i;
}

// The token containing (line, col), or the one ending at col; -1 when none. *inside: col is within it.
int TokenAt(const SwiftLspDocument &doc, int line, int col, bool *inside) {
    if (inside) *inside = false;
    if (line < 0 || static_cast<size_t>(line) >= doc.line_first_tok.size()) return -1;
    size_t i = doc.line_first_tok[static_cast<size_t>(line)];
    // A multi-line token starting on an earlier line.
    if (i > 0 && doc.toks[i - 1].end_line >= line && doc.toks[i - 1].line < line) {
        if (inside) *inside = true;
        return static_cast<int>(i - 1);
    }
    int best = -1;
    for (; i < doc.toks.size() && doc.toks[i].line == line; i++) {
        const Token &t = doc.toks[i];
        if (t.kind == TokKind::Newline) break;
        const int end = t.col + static_cast<int>(t.text.size());
        if (col >= t.col && col < end) {
            if (inside) *inside = true;
            return static_cast<int>(i);
        }
        if (col == end) best = static_cast<int>(i);
    }
    return best;
}

int MatchOpen(const SwiftLspDocument &doc, int close) {
    int depth = 0;
    for (int i = close; i >= 0; i--) {
        const Token &t = doc.toks[static_cast<size_t>(i)];
        if (IsP(t, ")") || IsP(t, "]") || IsP(t, "}")) depth++;
        if (IsP(t, "(") || IsP(t, "[") || IsP(t, "{")) {
            if (--depth == 0) return i;
        }
    }
    return -1;
}

int MatchClose(const SwiftLspDocument &doc, int open) {
    int depth = 0;
    for (size_t i = static_cast<size_t>(open); i < doc.toks.size(); i++) {
        const Token &t = doc.toks[i];
        if (IsP(t, "(") || IsP(t, "[") || IsP(t, "{")) depth++;
        if (IsP(t, ")") || IsP(t, "]") || IsP(t, "}")) {
            if (--depth == 0) return static_cast<int>(i);
        }
    }
    return static_cast<int>(doc.toks.size());
}

// The innermost type body around token `at`: its container name ("" when none).
std::string EnclosingType(const SwiftLspDocument &doc, size_t at) {
    const Frame *best = nullptr;
    for (const Frame &f : doc.frames) {
        if (f.kind == 1 && f.open < at && at <= f.close) {
            if (!best || f.open > best->open) best = &f;
        }
    }
    return best ? best->container : std::string();
}

// The visible local named `name` at token `at` (the innermost, latest), or nullptr.
const Local *LocalAt(const SwiftLspDocument &doc, size_t at, const std::string &name) {
    const Local *best = nullptr;
    for (const Local &l : doc.locals) {
        if (l.name != name) continue;
        if (at < l.scope_s || at > l.scope_e) continue;
        if (!l.param && at < l.decl_tok) continue;
        if (!best || l.scope_s >= best->scope_s) best = &l;
    }
    return best;
}

// --- Members ----------------------------------------------------------------------------------

struct Analyzer {
    const SwiftLspDocument &doc;
    int budget = 4000;  // inference steps, against pathological input

    // Whether `name` names a type (declared somewhere, or a well-known library type).
    bool IsTypeName(const std::string &name) const {
        if (name.empty()) return false;
        for (const Ref &r : Named(doc, LastSegment(name))) {
            if (IsTypeKind(r.d().kind)) return true;
        }
        static const std::unordered_set<std::string> lib = {
            "String", "Int", "Double", "Float", "Bool", "Character", "Array", "Dictionary", "Set", "Optional",
            "Int32", "Int64", "UInt", "UInt8", "UInt32", "UInt64", "Substring", "Error", "Result", "Range",
        };
        return lib.count(name) > 0;
    }

    // The declarations of type `type` (not extensions); a dotted name must match the end of the
    // declaration's qualified name.
    std::vector<Ref> TypeDecls(const std::string &type) const {
        std::vector<Ref> out;
        const std::string last = LastSegment(type);
        for (const Ref &r : Named(doc, last)) {
            if (!IsTypeKind(r.d().kind)) continue;
            if (type.find('.') != std::string::npos) {
                const std::string q = Qualified(r.d());
                const bool ends = q == type || (q.size() > type.size() && q.compare(q.size() - type.size(), type.size(), type) == 0 &&
                                                q[q.size() - type.size() - 1] == '.');
                if (!ends) continue;
            }
            out.push_back(r);
        }
        return out;
    }

    // Every member of `type`: its own, its extensions', what it inherits (depth-limited).
    void CollectMembers(const std::string &type_in, int depth, std::set<std::string> *seen, std::vector<Ref> *out) const {
        std::string type = NominalOf(type_in);
        if (type.empty() || depth > 8 || !seen->insert(type).second) return;
        // A typealias: its value's members.
        for (const Ref &r : TypeDecls(type)) {
            if (r.d().kind == DK::Typealias && !r.d().type.empty()) CollectMembers(r.d().type, depth + 1, seen, out);
        }
        const std::string last = LastSegment(type);
        std::vector<std::string> bases;
        for (const FileDecls *f : Files(doc)) {
            const auto it = f->by_container.find(last);
            if (it != f->by_container.end()) {
                for (const int i : it->second) {
                    const Decl &d = f->decls[static_cast<size_t>(i)];
                    if (d.depth < 0) continue;
                    out->push_back({f, i});
                }
            }
            const auto nt = f->by_name.find(last);
            if (nt == f->by_name.end()) continue;
            for (const int i : nt->second) {
                const Decl &d = f->decls[static_cast<size_t>(i)];
                if ((IsNominal(d.kind) || d.kind == DK::Extension) && !d.inherits.empty()) {
                    for (const std::string &b : d.inherits) bases.push_back(b);
                }
            }
        }
        for (const std::string &b : bases) CollectMembers(b, depth + 1, seen, out);
    }

    std::vector<Ref> MembersOf(const std::string &type) const {
        std::vector<Ref> out;
        std::set<std::string> seen;
        CollectMembers(type, 0, &seen, &out);
        return out;
    }

    std::vector<Ref> MembersNamed(const std::string &type, const std::string &name) const {
        std::vector<Ref> out;
        for (const Ref &r : MembersOf(type)) {
            if (r.d().name == name) out.push_back(r);
        }
        return out;
    }

    const Builtin *BuiltinMember(const std::string &type, const std::string &name) const {
        const std::string n = NominalOf(type);
        for (const Builtin &b : kBuiltins) {
            if (n == b.type && name == b.name) return &b;
        }
        return nullptr;
    }

    std::string BuiltinResult(const Builtin &b, const std::string &recv) const {
        std::string r = b.result;
        if (r == "$S") return Unwrap(recv);
        if (StartsWith(r, "$E")) {
            const std::string e = ElementOf(recv);
            if (e.empty()) return std::string();
            return e + r.substr(2);
        }
        return r;
    }

    // The type of a member access/call result.
    std::string ResultOf(const Decl &d, const std::string &recv) const {
        std::string t = d.type;
        if (d.kind == DK::Case) return d.container;
        if (d.kind == DK::Init) return d.container.empty() ? NominalOf(recv) : d.container;
        if (IsTypeKind(d.kind) || d.kind == DK::Extension) return Qualified(d);
        if (t.empty() && (d.kind == DK::Var || d.kind == DK::Let) && d.init_s < d.init_e && d.depth >= 0) {
            // An inferred property type (document declarations only carry token ranges).
            return std::string();
        }
        if (t == "Self" || t == "Self?" || t == "Self!") t = NominalOf(recv) + t.substr(4);
        return t;
    }

    // --- Expressions ---------------------------------------------------------------------------

    // The start of the postfix expression ending at token `end` (inclusive).
    int ChainStart(int end) const {
        int i = end;
        while (i >= 0) {
            const Token &t = doc.toks[static_cast<size_t>(i)];
            if (IsP(t, ")") || IsP(t, "]") || IsP(t, "}")) {
                const int o = MatchOpen(doc, i);
                if (o < 0) return i + 1;
                i = o;
                // A call's callee / a subscript's base before the bracket.
                const int p = PrevSig(doc, i);
                if (p >= 0 && doc.toks[static_cast<size_t>(p)].line == t.line) {
                    const Token &pt = doc.toks[static_cast<size_t>(p)];
                    if (IsName(pt) || IsP(pt, ")") || IsP(pt, "]") || IsP(pt, "}") ||
                        (pt.kind == TokKind::Keyword && (pt.text == "self" || pt.text == "init" || pt.text == "Self" || pt.text == "super")) ||
                        (pt.kind == TokKind::Operator && (pt.text == "?" || pt.text == "!" || pt.text[0] == '>'))) {
                        if (pt.kind == TokKind::Operator && pt.text[0] == '>') {
                            // Generic arguments: T<X>(...)
                            int q = p;
                            int depth = 0;
                            while (q >= 0) {
                                const Token &gt = doc.toks[static_cast<size_t>(q)];
                                if (gt.kind == TokKind::Operator) {
                                    for (const char c : gt.text) {
                                        if (c == '>') depth++;
                                        if (c == '<') depth--;
                                    }
                                    if (depth <= 0) break;
                                }
                                q--;
                            }
                            if (q <= 0) return o;
                            i = q - 1;
                            continue;
                        }
                        i = p;
                        continue;
                    }
                }
                return i;
            }
            if (IsName(t) || t.kind == TokKind::String || t.kind == TokKind::Number || t.kind == TokKind::Pound ||
                (t.kind == TokKind::Keyword && (t.text == "self" || t.text == "Self" || t.text == "super" || t.text == "init" ||
                                                t.text == "true" || t.text == "false" || t.text == "nil"))) {
                const int p = PrevSig(doc, i);
                if (p >= 0 && IsP(doc.toks[static_cast<size_t>(p)], ".")) {
                    i = p - 1;
                    // `.foo` with nothing before it: an implicit member.
                    const int pp = i;
                    if (pp < 0) return p;
                    const Token &before = doc.toks[static_cast<size_t>(pp)];
                    if (!SigTok(before)) {
                        // The previous line's chain: `x\n    .foo`.
                        const int q = PrevSig(doc, p);
                        if (q < 0) return p;
                        i = q;
                        continue;
                    }
                    if (before.kind == TokKind::Operator && before.text != "?" && before.text != "!") return p;
                    if (IsP(before, "(") || IsP(before, "[") || IsP(before, "{") || IsP(before, ",") || IsP(before, ":")) return p;
                    if (before.kind == TokKind::Keyword && before.text != "self" && before.text != "super" && before.text != "Self" &&
                        before.text != "init") {
                        return p;
                    }
                    continue;
                }
                return i;
            }
            if (t.kind == TokKind::Operator && (t.text == "?" || t.text == "!")) {
                i--;
                continue;
            }
            if (IsP(t, ".")) {
                i--;
                continue;
            }
            return i + 1;
        }
        return 0;
    }

    Ty LocalType(const Local &l, int depth) {
        if (!l.type.empty()) return {l.type, false};
        if (l.init_s >= l.init_e) return {};
        Ty t = TypeOfRange(static_cast<int>(l.init_s), static_cast<int>(l.init_e), depth + 1);
        if (t.meta) return {};
        if (l.unwrap) t.name = Unwrap(t.name);
        if (l.element) {
            const std::string e = ElementOf(t.name);
            t.name = e;
            // xs.enumerated() and friends: unknown element.
        }
        return t;
    }

    // The type a name has where it is used at token `at` (not after `.`).
    Ty NameType(const std::string &name, size_t at, bool call, int depth) {
        if (name == "self") {
            const std::string c = EnclosingType(doc, at);
            return c.empty() ? Ty{} : Ty{c, false};
        }
        if (name == "Self") {
            const std::string c = EnclosingType(doc, at);
            return c.empty() ? Ty{} : Ty{c, true};
        }
        if (const Local *l = LocalAt(doc, at, name)) {
            if (call) return {};
            return LocalType(*l, depth);
        }
        // A member of the enclosing type (implicit self).
        const std::string self = EnclosingType(doc, at);
        if (!self.empty()) {
            for (const Ref &r : MembersNamed(self, name)) {
                const Decl &d = r.d();
                if (call != (IsFuncKind(d.kind) || d.kind == DK::Case)) continue;
                const std::string t = ResultOf(d, self);
                if (!t.empty()) return {t, false};
                if ((d.kind == DK::Var || d.kind == DK::Let) && r.file == doc.decls.get() && d.init_s < d.init_e) {
                    return TypeOfRange(static_cast<int>(d.init_s), static_cast<int>(d.init_e), depth + 1);
                }
            }
        }
        if (IsTypeName(name)) {
            return {name, !call};
        }
        for (const Ref &r : Named(doc, name)) {
            const Decl &d = r.d();
            if (!d.container.empty() && d.depth >= 0) continue;
            if (call && IsFuncKind(d.kind) && !d.type.empty()) return {d.type, false};
            if (!call && (d.kind == DK::Var || d.kind == DK::Let)) {
                if (!d.type.empty()) return {d.type, false};
                if (r.file == doc.decls.get() && d.init_s < d.init_e) {
                    return TypeOfRange(static_cast<int>(d.init_s), static_cast<int>(d.init_e), depth + 1);
                }
            }
        }
        return {};
    }

    // The type of the member `name` of `recv` (called or not).
    Ty MemberType(const Ty &recv, const std::string &name, bool call, int depth) {
        if (name == "self") return recv;
        if (recv.meta && name == "init") return {Unwrap(recv.name), false};
        if (recv.meta && name == "Type") return recv;
        const std::vector<Ref> ms = MembersNamed(recv.name, name);
        for (const Ref &r : ms) {
            const Decl &d = r.d();
            if (IsTypeKind(d.kind)) return {Qualified(d), true};
            if (call != (IsFuncKind(d.kind) || (d.kind == DK::Case && d.has_params))) {
                if (!(call && (d.kind == DK::Var || d.kind == DK::Let))) continue;  // a closure property
            }
            if (recv.meta && !(d.is_static || d.kind == DK::Case || d.kind == DK::Init)) continue;
            const std::string t = ResultOf(d, recv.name);
            if (!t.empty()) return {t, false};
            if ((d.kind == DK::Var || d.kind == DK::Let) && r.file == doc.decls.get() && d.init_s < d.init_e) {
                return TypeOfRange(static_cast<int>(d.init_s), static_cast<int>(d.init_e), depth + 1);
            }
        }
        if (!recv.meta) {
            if (const Builtin *b = BuiltinMember(recv.name, name)) {
                const std::string t = BuiltinResult(*b, recv.name);
                if (!t.empty()) return {t, false};
            }
        }
        return {};
    }

    // Skips `try`, `try?`, `try!`, `await` at `s`.
    int SkipEffects(int s, int e) const {
        while (s < e) {
            const Token &t = doc.toks[static_cast<size_t>(s)];
            if (IsKw(t, "try") || IsKw(t, "await") || IsWord(t, "consume") || IsWord(t, "copy")) {
                s++;
                if (s < e && doc.toks[static_cast<size_t>(s)].kind == TokKind::Operator &&
                    (doc.toks[static_cast<size_t>(s)].text == "?" || doc.toks[static_cast<size_t>(s)].text == "!")) {
                    s++;
                }
                continue;
            }
            if (!SigTok(t)) {
                s++;
                continue;
            }
            break;
        }
        return s;
    }

    // The type of the expression in tokens [s, e).
    Ty TypeOfRange(int s, int e, int depth) {
        if (depth > 24 || --budget < 0) return {};
        s = SkipEffects(s, e);
        if (s >= e) return {};
        Ty cur;
        int i = s;
        const Token &t0 = doc.toks[static_cast<size_t>(i)];
        auto next_is = [&](int at, const char *p) {
            const int n = NextSigTok(doc, at);
            return n < e && IsP(doc.toks[static_cast<size_t>(n)], p) && doc.toks[static_cast<size_t>(n)].line == doc.toks[static_cast<size_t>(at)].line;
        };
        if (IsName(t0) || IsKw(t0, "self") || IsKw(t0, "Self") || IsKw(t0, "super")) {
            const std::string name = Unticked(t0.text);
            int j = i;
            // Generic arguments: Array<Int>(...)
            const int n = NextSigTok(doc, j);
            if (n < e && doc.toks[static_cast<size_t>(n)].kind == TokKind::Operator && doc.toks[static_cast<size_t>(n)].text == "<" &&
                IsTypeName(name)) {
                int depth2 = 0;
                int q = n;
                for (; q < e; q++) {
                    const Token &gt = doc.toks[static_cast<size_t>(q)];
                    if (gt.kind == TokKind::Operator) {
                        for (const char c : gt.text) {
                            if (c == '<') depth2++;
                            if (c == '>') depth2--;
                        }
                        if (depth2 <= 0) break;
                    }
                }
                j = q;
            }
            const bool call = next_is(j, "(") || (next_is(j, "{") && !IsTypeName(name));
            if (IsKw(t0, "super")) {
                const std::string self = EnclosingType(doc, static_cast<size_t>(i));
                for (const Ref &r : TypeDecls(self)) {
                    if (!r.d().inherits.empty()) cur = {r.d().inherits.front(), false};
                }
            } else {
                cur = NameType(name, static_cast<size_t>(i), call, depth);
                if (call && IsTypeName(name)) cur = {name, false};
            }
            i = j + 1;
        } else if (t0.kind == TokKind::String) {
            cur = {"String", false};
            i++;
        } else if (t0.kind == TokKind::Number) {
            const std::string_view v = t0.text;
            const bool hex = StartsWith(v, "0x");
            cur = {(v.find('.') != std::string_view::npos || (!hex && (v.find('e') != std::string_view::npos || v.find('E') != std::string_view::npos)))
                       ? "Double"
                       : "Int",
                   false};
            i++;
        } else if (IsKw(t0, "true") || IsKw(t0, "false")) {
            cur = {"Bool", false};
            i++;
        } else if (IsP(t0, "[")) {
            const int close = MatchClose(doc, i);
            // [T]() / [K: V](): an empty collection of that type.
            if (close + 1 < e && IsP(doc.toks[static_cast<size_t>(close + 1)], "(")) {
                std::string text;
                for (int q = i; q <= close; q++) text += std::string(doc.toks[static_cast<size_t>(q)].text) + (IsP(doc.toks[static_cast<size_t>(q)], ":") ? " " : "");
                cur = {text, false};
                i = MatchClose(doc, close + 1) + 1;
            } else {
                // An array literal: [first element's type].
                const int fe = NextSigTok(doc, i);
                if (fe < close) {
                    int ee = fe;
                    int d = 0;
                    for (; ee < close; ee++) {
                        const Token &x = doc.toks[static_cast<size_t>(ee)];
                        if (IsP(x, "(") || IsP(x, "[") || IsP(x, "{")) d++;
                        if (IsP(x, ")") || IsP(x, "]") || IsP(x, "}")) d--;
                        if (d == 0 && (IsP(x, ",") || IsP(x, ":"))) break;
                    }
                    const Ty el = TypeOfRange(fe, ee, depth + 1);
                    if (el.ok() && !el.meta) cur = {"[" + el.name + "]", false};
                }
                i = close + 1;
            }
        } else if (IsP(t0, "(")) {
            const int close = MatchClose(doc, i);
            cur = TypeOfRange(i + 1, close, depth + 1);
            i = close + 1;
        } else {
            return {};
        }
        // Suffixes.
        while (i < e && cur.ok()) {
            const Token &t = doc.toks[static_cast<size_t>(i)];
            if (!SigTok(t)) {
                // A chain continues on the next line with `.member`.
                const int n = NextSigTok(doc, i - 1);
                if (n < e && IsP(doc.toks[static_cast<size_t>(n)], ".")) {
                    i = n;
                    continue;
                }
                break;
            }
            if (IsP(t, ".")) {
                const int n = i + 1;
                if (n >= e) break;
                const Token &m = doc.toks[static_cast<size_t>(n)];
                if (!(IsName(m) || m.kind == TokKind::Keyword || m.kind == TokKind::Number)) break;
                const bool call = next_is(n, "(") || next_is(n, "{");
                cur = MemberType(cur, Unticked(m.text), call, depth);
                i = n + 1;
                continue;
            }
            if (IsP(t, "(") || IsP(t, "{")) {
                i = MatchClose(doc, i) + 1;
                continue;
            }
            if (IsP(t, "[")) {
                const std::string el = ElementOf(cur.name);
                Ty sub;
                if (!el.empty()) {
                    sub = {el, false};
                } else {
                    for (const Ref &r : MembersNamed(cur.name, "subscript")) {
                        if (!r.d().type.empty()) {
                            sub = {r.d().type, false};
                            break;
                        }
                    }
                }
                cur = sub;
                i = MatchClose(doc, i) + 1;
                continue;
            }
            if (t.kind == TokKind::Operator && (t.text == "!" || t.text == "?")) {
                cur.name = Unwrap(cur.name);
                i++;
                continue;
            }
            if (IsKw(t, "as")) {
                int q = i + 1;
                if (q < e && doc.toks[static_cast<size_t>(q)].kind == TokKind::Operator) q++;
                std::string text;
                for (; q < e && SigTok(doc.toks[static_cast<size_t>(q)]); q++) text += std::string(doc.toks[static_cast<size_t>(q)].text);
                cur = {text, false};
                break;
            }
            if (t.kind == TokKind::Operator && t.text == "??") {
                cur.name = Unwrap(cur.name);
                break;
            }
            break;
        }
        return cur;
    }

    // The type of the receiver whose `.` is token `dot`.
    Ty ReceiverType(int dot) {
        const int end = PrevSig(doc, dot);
        if (end < 0) return {};
        // `x\n    .foo`: the newline between is fine, PrevSig skips it.
        const int s = ChainStart(end);
        if (s > end) return {};
        return TypeOfRange(s, end + 1, 0);
    }
};

std::string DeclMarkdown(const Decl &d) {
    std::string out = "```swift\n" + d.signature + "\n```";
    if (!d.container.empty() && d.depth >= 0 && d.kind != DK::Extension) out += "\n\n(in `" + d.container + "`)";
    if (!d.doc.empty()) out += "\n\n" + RenderDoc(d.doc);
    return out;
}

SwiftLspKind CompletionKind(const Decl &d) {
    switch (d.kind) {
        case DK::Class: case DK::Actor: return SwiftLspKind::Class;
        case DK::Struct: return SwiftLspKind::Struct;
        case DK::Enum: return SwiftLspKind::Enum;
        case DK::Protocol: return SwiftLspKind::Interface;
        case DK::Extension: return SwiftLspKind::Module;
        case DK::Func: case DK::Macro: return d.container.empty() ? SwiftLspKind::Function : SwiftLspKind::Method;
        case DK::Init: return SwiftLspKind::Constructor;
        case DK::Deinit: return SwiftLspKind::Method;
        case DK::Subscript: return SwiftLspKind::Method;
        case DK::Var: return d.container.empty() ? SwiftLspKind::Variable : SwiftLspKind::Property;
        case DK::Let: return d.container.empty() ? SwiftLspKind::Constant : SwiftLspKind::Property;
        case DK::Case: return SwiftLspKind::EnumMember;
        case DK::Typealias: case DK::Associatedtype: return SwiftLspKind::TypeParameter;
        case DK::Import: return SwiftLspKind::Module;
    }
    return SwiftLspKind::Text;
}

SwiftLspSymbolKind SymbolKind(const Decl &d) {
    switch (d.kind) {
        case DK::Class: case DK::Actor: return SwiftLspSymbolKind::Class;
        case DK::Struct: return SwiftLspSymbolKind::Struct;
        case DK::Enum: return SwiftLspSymbolKind::Enum;
        case DK::Protocol: return SwiftLspSymbolKind::Interface;
        case DK::Extension: return SwiftLspSymbolKind::Namespace;
        case DK::Func: case DK::Macro: return d.container.empty() ? SwiftLspSymbolKind::Function : SwiftLspSymbolKind::Method;
        case DK::Init: case DK::Deinit: return SwiftLspSymbolKind::Constructor;
        case DK::Subscript: return SwiftLspSymbolKind::Method;
        case DK::Var: return d.container.empty() ? SwiftLspSymbolKind::Variable : SwiftLspSymbolKind::Property;
        case DK::Let: return d.container.empty() ? SwiftLspSymbolKind::Constant : SwiftLspSymbolKind::Property;
        case DK::Case: return SwiftLspSymbolKind::EnumMember;
        case DK::Typealias: case DK::Associatedtype: return SwiftLspSymbolKind::TypeParameter;
        case DK::Import: return SwiftLspSymbolKind::Module;
    }
    return SwiftLspSymbolKind::Variable;
}

// What the identifier at token `ti` refers to: declarations, or a local.
struct Resolved {
    std::vector<Ref> decls;
    const Local *local = nullptr;
    std::string type;  // a local's type (when known)
};

// The number of arguments of the call whose `(` is token `open` (0 for `()`).
int ArgCount(const SwiftLspDocument &doc, int open) {
    const int close = MatchClose(doc, open);
    int n = 0, depth = 0;
    bool any = false;
    for (int i = open + 1; i < close; i++) {
        const Token &t = doc.toks[static_cast<size_t>(i)];
        if (!SigTok(t)) continue;
        any = true;
        if (IsP(t, "(") || IsP(t, "[") || IsP(t, "{")) depth++;
        if (IsP(t, ")") || IsP(t, "]") || IsP(t, "}")) depth--;
        if (depth == 0 && IsP(t, ",")) n++;
    }
    return any ? n + 1 : 0;
}

// Overloads ordered by how well they take `nargs` arguments.
void RankOverloads(std::vector<Ref> *refs, int nargs) {
    if (nargs < 0) return;
    std::stable_sort(refs->begin(), refs->end(), [nargs](const Ref &a, const Ref &b) {
        auto score = [nargs](const Decl &d) {
            if (!d.has_params) return 2;
            const int n = static_cast<int>(d.params.size());
            int required = 0;
            for (const Param &p : d.params) required += p.has_default ? 0 : 1;
            if (nargs >= required && nargs <= n) return nargs == n ? 0 : 1;
            return 3;
        };
        return score(a.d()) < score(b.d());
    });
}

Resolved Resolve(const SwiftLspDocument &doc, int ti) {
    Resolved res;
    if (ti < 0) return res;
    const Token &t = doc.toks[static_cast<size_t>(ti)];
    if (!(IsName(t) || IsKw(t, "init") || IsKw(t, "self") || IsKw(t, "Self"))) return res;
    const std::string name = Unticked(t.text);
    Analyzer a{doc};
    const int prev = PrevSig(doc, ti);
    const int next = NextSigTok(doc, ti);
    const bool call = next < static_cast<int>(doc.toks.size()) && IsP(doc.toks[static_cast<size_t>(next)], "(") &&
                      doc.toks[static_cast<size_t>(next)].line == t.line;
    const int nargs = call ? ArgCount(doc, next) : -1;
    // A declaration's own name: itself.
    for (size_t i = 0; i < doc.decls->decls.size(); i++) {
        const Decl &d = doc.decls->decls[i];
        if (d.line == t.line && d.col == t.col && d.name == name) {
            res.decls.push_back({doc.decls.get(), static_cast<int>(i)});
            return res;
        }
    }
    if (prev >= 0 && IsP(doc.toks[static_cast<size_t>(prev)], ".")) {
        const Ty recv = a.ReceiverType(prev);
        if (!recv.ok()) {
            // Unknown receiver: any member of that name (a fallback, overloads included).
            for (const Ref &r : Named(doc, name)) {
                if (!r.d().container.empty()) res.decls.push_back(r);
            }
            if (res.decls.size() > 12) res.decls.resize(12);
            RankOverloads(&res.decls, nargs);
            return res;
        }
        if (recv.meta && name == "init") {
            res.decls = a.MembersNamed(recv.name, "init");
        } else {
            for (const Ref &r : a.MembersNamed(recv.name, name)) {
                if (call && !(IsFuncKind(r.d().kind) || r.d().kind == DK::Case || IsTypeKind(r.d().kind))) continue;
                res.decls.push_back(r);
            }
            if (res.decls.empty()) res.decls = a.MembersNamed(recv.name, name);
        }
        RankOverloads(&res.decls, nargs);
        return res;
    }
    if (const Local *l = LocalAt(doc, static_cast<size_t>(ti), name)) {
        res.local = l;
        res.type = a.LocalType(*l, 0).name;
        return res;
    }
    const std::string self = EnclosingType(doc, static_cast<size_t>(ti));
    if (!self.empty()) {
        for (const Ref &r : a.MembersNamed(self, name)) res.decls.push_back(r);
        if (!res.decls.empty()) {
            RankOverloads(&res.decls, nargs);
            return res;
        }
    }
    // A type: with a call, its initializers.
    std::vector<Ref> types = a.TypeDecls(name);
    if (!types.empty()) {
        if (call) {
            std::vector<Ref> inits = a.MembersNamed(name, "init");
            RankOverloads(&inits, nargs);
            if (!inits.empty()) {
                res.decls = inits;
                for (const Ref &r : types) res.decls.push_back(r);
                return res;
            }
        }
        res.decls = types;
        return res;
    }
    for (const Ref &r : Named(doc, name)) {
        const Decl &d = r.d();
        if (!d.container.empty() && d.depth >= 0) continue;
        if (d.kind == DK::Import) continue;
        res.decls.push_back(r);
    }
    RankOverloads(&res.decls, nargs);
    return res;
}

const char *const kKeywords[] = {
    "associatedtype", "actor", "as", "async", "await", "break", "case", "catch", "class", "continue", "default",
    "defer", "deinit", "do", "else", "enum", "extension", "fallthrough", "false", "fileprivate", "final", "for",
    "func", "guard", "if", "import", "in", "init", "inout", "internal", "is", "lazy", "let", "mutating", "nil",
    "open", "override", "private", "protocol", "public", "repeat", "rethrows", "return", "self", "Self", "some",
    "static", "struct", "subscript", "super", "switch", "throw", "throws", "true", "try", "typealias", "var",
    "weak", "where", "while",
};

const char *const kLibraryTypes[] = {
    "String", "Int", "Double", "Float", "Bool", "Character", "Array", "Dictionary", "Set", "Optional",
    "Int32", "Int64", "UInt", "UInt8", "Substring", "Error", "Result", "Range", "Void", "Any", "AnyObject",
    "print", "debugPrint", "abs", "min", "max", "zip", "stride", "fatalError", "precondition", "assert",
};

}  // namespace

// --- Public API ---------------------------------------------------------------------------------

std::shared_ptr<const SwiftLspDocument> SwiftLspAnalyze(const std::vector<std::string> &lines, const std::string &path) {
    auto doc = std::make_shared<SwiftLspDocument>();
    doc->lines = lines;
    if (doc->lines.empty()) doc->lines.emplace_back();
    doc->path = path.empty() ? std::string() : Canonical(path);
    doc->real = path.empty() ? std::string() : RealPath(doc->path);
    doc->text = JoinLines(doc->lines);
    doc->toks = SplitInterpolations(doc->text, swiftfmt::Lex(doc->text));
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
    Extractor ex(doc->text, doc->toks, fd.get(), true);
    ex.Run();
    fd->BuildMaps();
    doc->locals = std::move(ex.locals);
    doc->frames = std::move(ex.frames);
    ParamLocals(*fd, doc->toks, doc->frames, &doc->locals);
    doc->decls = fd;
    return doc;
}

void SwiftLspSetWorkspace(const std::vector<std::string> &roots) {
    auto &index = IndexFiles();
    index.clear();
    std::vector<std::string> all_roots;
    // MEP_SWIFT_PATH first: the binding a workspace uses is what completion needs most.
    if (const char *env = std::getenv("MEP_SWIFT_PATH")) {
        const std::string s = env;
        size_t start = 0;
        for (size_t i = 0; i <= s.size(); i++) {
            if (i == s.size() || s[i] == ':') {
                if (i > start) all_roots.push_back(s.substr(start, i - start));
                start = i + 1;
            }
        }
    }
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

void SwiftLspIndexFile(const std::string &path) {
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

size_t SwiftLspIndexSize() {
    size_t n = 0;
    for (const auto &kv : IndexFiles()) n += kv.second->decls.size();
    return n;
}

std::string SwiftLspDocFor(const std::string &name_in, const SwiftLspDocument *doc) {
    std::string name = Trim(name_in);
    while (!name.empty() && (name.back() == ')' || name.back() == '(')) name.pop_back();
    // select(_:) -> select
    const size_t paren = name.find('(');
    if (paren != std::string::npos) name = name.substr(0, paren);
    if (name.empty()) return std::string();
    std::vector<const FileDecls *> files;
    if (doc) files.push_back(doc->decls.get());
    for (const auto &kv : IndexFiles()) {
        if (doc && !doc->real.empty() && kv.second->real == doc->real) continue;
        files.push_back(kv.second.get());
    }
    const std::string last = LastSegment(name);
    const std::string prefix = name.size() > last.size() ? name.substr(0, name.size() - last.size() - 1) : std::string();
    std::vector<std::pair<const FileDecls *, int>> hits;
    for (const FileDecls *f : files) {
        const auto it = f->by_name.find(last);
        if (it == f->by_name.end()) continue;
        for (const int i : it->second) {
            const Decl &d = f->decls[static_cast<size_t>(i)];
            if (d.kind == DK::Import || d.depth < 0) continue;
            if (!prefix.empty()) {
                // The container must end with the prefix (a module prefix may be dropped).
                const std::string &c = d.container;
                const bool ends = c == prefix || (c.size() > prefix.size() && c.compare(c.size() - prefix.size(), prefix.size(), prefix) == 0 &&
                                                  c[c.size() - prefix.size() - 1] == '.');
                const bool module = c.empty() && prefix.find('.') == std::string::npos;  // Datamunge.DataFrame
                if (!ends && !module) continue;
            }
            hits.push_back({f, i});
        }
    }
    if (hits.empty() && !prefix.empty() && prefix.find('.') == std::string::npos &&
        std::islower(static_cast<unsigned char>(prefix[0]))) {
        // `df.select`: a variable's member -- through its declared type when the document gives
        // one, else any member of that name.
        std::string type;
        if (doc) {
            for (const Local &l : doc->locals) {
                if (l.name == prefix && !l.type.empty()) type = l.type;
            }
            if (type.empty()) {
                const auto it = doc->decls->by_name.find(prefix);
                if (it != doc->decls->by_name.end()) {
                    for (const int i : it->second) {
                        const Decl &d = doc->decls->decls[static_cast<size_t>(i)];
                        if (!d.type.empty()) type = d.type;
                    }
                }
            }
        }
        std::string bare;
        for (const char c : type) {
            if (c == '<' || c == '?' || c == '!') break;
            if (c != ' ') bare += c;
        }
        if (!bare.empty() && std::isupper(static_cast<unsigned char>(bare[0]))) {
            std::string typed = SwiftLspDocFor(bare + "." + last, doc);
            if (!typed.empty()) return typed;
        }
        return SwiftLspDocFor(last, doc);
    }
    if (hits.empty()) return std::string();
    // Types first, then the rest.
    std::stable_sort(hits.begin(), hits.end(), [](const auto &a, const auto &b) {
        return IsTypeKind(a.first->decls[static_cast<size_t>(a.second)].kind) &&
               !IsTypeKind(b.first->decls[static_cast<size_t>(b.second)].kind);
    });
    std::string out;
    int shown = 0;
    for (const auto &h : hits) {
        if (shown >= 12) break;
        const Decl &d = h.first->decls[static_cast<size_t>(h.second)];
        if (!out.empty()) out += "\n\n---\n\n";
        out += DeclMarkdown(d);
        shown++;
        if (IsNominal(d.kind)) {
            // Its members, one line each.
            const std::string q = Qualified(d);
            std::string members;
            int n = 0;
            for (const FileDecls *f : files) {
                const auto it = f->by_container.find(d.name);
                if (it == f->by_container.end()) continue;
                for (const int i : it->second) {
                    const Decl &m = f->decls[static_cast<size_t>(i)];
                    if (m.container != q && LastSegment(m.container) != d.name) continue;
                    if (n++ >= 200) break;
                    const std::string s = FirstSentence(m.doc);
                    members += "- `" + m.signature + "`" + (s.empty() ? "" : " — " + s) + "\n";
                }
            }
            if (!members.empty()) out += "\n\n**Members**\n\n" + members;
        }
    }
    while (!out.empty() && out.back() == '\n') out.pop_back();
    return out;
}

std::vector<SwiftLspOutlineRow> SwiftLspOutline(const SwiftLspDocument &doc) {
    std::vector<SwiftLspOutlineRow> out;
    for (const Decl &d : doc.decls->decls) {
        if (d.kind == DK::Import || d.depth < 0) continue;
        SwiftLspOutlineRow r;
        r.kind = KindWord(d.kind);
        r.name = d.name;
        r.qualified = Qualified(d);
        r.signature = d.signature;
        r.summary = FirstSentence(d.doc);
        r.line = d.line;
        r.depth = d.container.empty() ? 0 : static_cast<int>(std::count(d.container.begin(), d.container.end(), '.')) + 1;
        out.push_back(r);
    }
    return out;
}

std::vector<SwiftLspDiagnostic> SwiftLspDiagnostics(const SwiftLspDocument &doc) {
    std::vector<SwiftLspDiagnostic> out;
    if (!doc.tree) return out;
    std::function<void(TSNode, int)> walk = [&](TSNode n, int depth) {
        if (out.size() >= 100 || depth > 500) return;
        if (ts_node_is_missing(n)) {
            // tree-sitter-swift recovers from `{ _ in () }` (valid Swift) by inserting a `!`;
            // no Swift syntax requires a `!`, so a missing one is never the user's error.
            if (std::string_view(ts_node_type(n)) == "!") return;
            SwiftLspDiagnostic d;
            const TSPoint p = ts_node_start_point(n);
            d.range = {static_cast<int>(p.row), static_cast<int>(p.column), static_cast<int>(p.row), static_cast<int>(p.column)};
            d.code = "missing";
            std::string what = ts_node_type(n);
            if (what.size() > 1 && what[0] == '_') what = what.substr(1);
            d.message = "syntax error: missing " + what;
            out.push_back(d);
            return;
        }
        if (ts_node_is_error(n)) {
            SwiftLspDiagnostic d;
            const TSPoint a = ts_node_start_point(n), b = ts_node_end_point(n);
            d.range = {static_cast<int>(a.row), static_cast<int>(a.column), static_cast<int>(b.row), static_cast<int>(b.column)};
            const std::string &l = doc.lines[std::min<size_t>(a.row, doc.lines.size() - 1)];
            if (d.range.end_line > d.range.line) {
                d.range.end_line = d.range.line;
                d.range.end_col = static_cast<int>(l.size());
            }
            d.code = "syntax-error";
            std::string near = Trim(l.substr(std::min<size_t>(a.column, l.size()), 30));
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

std::vector<SwiftLspDiagnostic> SwiftLspSwiftcLint(const std::vector<std::string> &lines, bool *ran) {
    std::vector<SwiftLspDiagnostic> out;
    if (ran) *ran = false;
#if !defined(_WIN32)
    if (const char *off = std::getenv("MEP_SWIFT_LINT")) {
        if (std::string(off) == "0") return out;
    }
    std::string swiftc;
    if (const char *env = std::getenv("MEP_SWIFTC")) {
        if (*env && access(env, X_OK) == 0) swiftc = env;
    }
    if (swiftc.empty()) {
        if (const char *path = std::getenv("PATH")) {
            const std::string s = path;
            size_t start = 0;
            for (size_t i = 0; i <= s.size(); i++) {
                if (i == s.size() || s[i] == ':') {
                    const std::string cand = s.substr(start, i - start) + "/swiftc";
                    if (i > start && access(cand.c_str(), X_OK) == 0) {
                        swiftc = cand;
                        break;
                    }
                    start = i + 1;
                }
            }
        }
    }
    if (swiftc.empty()) return out;
    char dir_tmpl[] = "/tmp/mep-swift-lint-XXXXXX";
    if (!mkdtemp(dir_tmpl)) return out;
    const std::string file = std::string(dir_tmpl) + "/main.swift";
    {
        std::ofstream o(file, std::ios::binary);
        o << JoinLines(lines);
    }
    const std::string cmd = "'" + swiftc + "' -parse '" + file + "' 2>&1";
    std::string result;
    int status = -1;
    if (FILE *p = popen(cmd.c_str(), "r")) {
        char buf[512];
        size_t got;
        while ((got = std::fread(buf, 1, sizeof buf, p)) > 0) result.append(buf, got);
        status = pclose(p);
    }
    unlink(file.c_str());
    // It ran when it exited 0 or reported errors in the file (not when it could not start).
    if (ran) *ran = status == 0 || result.find(file + ":") != std::string::npos;
    rmdir(dir_tmpl);
    // "/tmp/mep-swift-lint-XXXX/main.swift:3:5: error: expected expression"
    std::istringstream in(result);
    std::string line;
    while (std::getline(in, line) && out.size() < 20) {
        if (!StartsWith(line, file + ":")) continue;
        const std::string rest = line.substr(file.size() + 1);
        int ln = 0, col = 0;
        char sev[16] = {0};
        if (std::sscanf(rest.c_str(), "%d:%d: %15[a-z]:", &ln, &col, sev) != 3) continue;
        const std::string severity = sev;
        if (severity != "error" && severity != "warning") continue;
        const size_t m = rest.find(severity + ":");
        SwiftLspDiagnostic d;
        const int l = std::max(0, std::min(ln - 1, static_cast<int>(lines.size()) - 1));
        const int c = std::max(0, col - 1);
        d.range = {l, c, l, static_cast<int>(lines.empty() ? 0 : lines[static_cast<size_t>(l)].size())};
        if (d.range.end_col < c) d.range.end_col = c;
        d.severity = severity == "error" ? SwiftLspSeverity::Error : SwiftLspSeverity::Warning;
        d.code = "swiftc";
        d.message = "swiftc: " + Trim(rest.substr(m + severity.size() + 1));
        out.push_back(d);
    }
#else
    (void)lines;
#endif
    return out;
}

std::string SwiftLspFormatDiagnostic(const std::string &path, const SwiftLspDiagnostic &d) {
    const char *sev = d.severity == SwiftLspSeverity::Error         ? "error"
                      : d.severity == SwiftLspSeverity::Warning     ? "warning"
                      : d.severity == SwiftLspSeverity::Information ? "info"
                                                                    : "hint";
    return path + ":" + std::to_string(d.range.line + 1) + ":" + std::to_string(d.range.col + 1) + ": " + sev + ": " +
           d.message + " [" + d.code + "]";
}

bool SwiftLspDiagnosticFails(const SwiftLspDiagnostic &d) {
    return d.severity == SwiftLspSeverity::Error || d.severity == SwiftLspSeverity::Warning;
}

std::vector<SwiftLspCompletionItem> SwiftLspCompletions(const SwiftLspDocument &doc, int line, int col) {
    std::vector<SwiftLspCompletionItem> out;
    if (line < 0 || static_cast<size_t>(line) >= doc.lines.size()) return out;
    const std::string &l = doc.lines[static_cast<size_t>(line)];
    col = std::max(0, std::min(col, static_cast<int>(l.size())));
    // The word being typed.
    int ws = col;
    while (ws > 0 && IsIdentChar(static_cast<unsigned char>(l[static_cast<size_t>(ws - 1)]))) ws--;
    const std::string prefix = l.substr(static_cast<size_t>(ws), static_cast<size_t>(col - ws));
    // Inside a string or comment: nothing.
    {
        bool inside = false;
        const int at = TokenAt(doc, line, col > 0 ? col - 1 : 0, &inside);
        if (at >= 0 && inside) {
            const Token &t = doc.toks[static_cast<size_t>(at)];
            const bool closed_before = t.kind == TokKind::String && t.line == line && t.end_line == line &&
                                       t.col + static_cast<int>(t.text.size()) == col;
            if ((t.kind == TokKind::String || IsComment(t)) && !closed_before) return out;
        }
    }
    // The cursor's token position: the first token at or after it.
    size_t cur_tok = doc.line_first_tok[static_cast<size_t>(line)];
    while (cur_tok < doc.toks.size() && doc.toks[cur_tok].line == line && doc.toks[cur_tok].col < col &&
           doc.toks[cur_tok].kind != TokKind::Newline) {
        cur_tok++;
    }
    std::set<std::string> seen;
    auto add = [&](const std::string &label, const std::string &insert, SwiftLspKind kind, const std::string &detail,
                   const std::string &docs) {
        if (!prefix.empty() && !LowerStartsWith(label, prefix)) return;
        if (!seen.insert(label + "\x01" + detail).second) return;
        if (out.size() >= 300) return;
        SwiftLspCompletionItem it;
        it.label = label;
        it.insert_text = insert;
        it.kind = kind;
        it.detail = detail;
        it.documentation = docs;
        it.replace_start = ws;
        it.replace_end = col;
        out.push_back(it);
    };
    auto add_decl = [&](const Decl &d) {
        std::string label = d.name;
        if (d.kind == DK::Init) label = "init";
        if (d.has_params && d.kind != DK::Subscript) {
            std::string args;
            for (const Param &p : d.params) {
                args += p.label == "_" ? "_" : p.label;
                args += ":";
            }
            label += "(" + args + ")";
        }
        add(label, d.kind == DK::Init ? std::string("init") : d.name, CompletionKind(d), d.signature,
            RenderDoc(d.doc));
    };
    // After `.`: members.
    int dot = -1;
    {
        int k = ws - 1;
        while (k >= 0 && (l[static_cast<size_t>(k)] == ' ' || l[static_cast<size_t>(k)] == '\t')) k--;
        if (k >= 0 && l[static_cast<size_t>(k)] == '.') {
            bool in2 = false;
            dot = TokenAt(doc, line, k, &in2);
            if (dot >= 0 && !IsP(doc.toks[static_cast<size_t>(dot)], ".")) dot = -1;
        } else if (k < 0 && line > 0) {
            // `.` at the start of a continued line is handled by the token below.
        }
    }
    if (dot >= 0) {
        Analyzer a{doc};
        const Ty recv = a.ReceiverType(dot);
        if (!recv.ok()) return out;
        for (const Ref &r : a.MembersOf(recv.name)) {
            const Decl &d = r.d();
            if (d.kind == DK::Deinit || d.kind == DK::Extension) continue;
            if (recv.meta) {
                if (!(d.is_static || d.kind == DK::Case || d.kind == DK::Init || IsTypeKind(d.kind))) continue;
            } else {
                if (d.is_static || d.kind == DK::Init || d.kind == DK::Subscript || IsTypeKind(d.kind)) continue;
            }
            add_decl(d);
        }
        if (!recv.meta) {
            const std::string n = NominalOf(recv.name);
            for (const Builtin &b : kBuiltins) {
                if (n == b.type) add(b.name, b.name, b.func ? SwiftLspKind::Method : SwiftLspKind::Property, b.sig, "");
            }
        }
        return out;
    }
    // Locals in scope.
    for (const Local &lc : doc.locals) {
        if (cur_tok <= lc.scope_s || cur_tok > lc.scope_e) continue;
        if (!lc.param && cur_tok <= lc.decl_tok) continue;
        Analyzer a{doc};
        const std::string type = a.LocalType(lc, 0).name;
        add(lc.name, lc.name, SwiftLspKind::Variable, type, "");
    }
    // Members of the enclosing type.
    const std::string self = EnclosingType(doc, cur_tok);
    if (!self.empty()) {
        Analyzer a{doc};
        for (const Ref &r : a.MembersOf(self)) {
            if (r.d().kind == DK::Init || r.d().kind == DK::Deinit) continue;
            add_decl(r.d());
        }
    }
    // Declarations of the document and the index (top level and types).
    for (const FileDecls *f : Files(doc)) {
        for (const Decl &d : f->decls) {
            if (d.kind == DK::Import || d.kind == DK::Extension) continue;
            if (!d.container.empty() && !IsTypeKind(d.kind)) continue;
            if (prefix.empty() && f != doc.decls.get()) continue;  // the index only once something is typed
            add_decl(d);
        }
    }
    for (const char *k : kKeywords) add(k, k, SwiftLspKind::Keyword, "", "");
    for (const char *k : kLibraryTypes) add(k, k, std::islower(static_cast<unsigned char>(k[0])) ? SwiftLspKind::Function : SwiftLspKind::Struct, "", "");
    return out;
}

SwiftLspHoverInfo SwiftLspHover(const SwiftLspDocument &doc, int line, int col) {
    SwiftLspHoverInfo info;
    bool inside = false;
    const int ti = TokenAt(doc, line, col, &inside);
    if (ti < 0) return info;
    const Token &t = doc.toks[static_cast<size_t>(ti)];
    if (!(IsName(t) || IsKw(t, "init") || IsKw(t, "self") || IsKw(t, "Self"))) return info;
    const Resolved r = Resolve(doc, ti);
    info.range = {t.line, t.col, t.line, t.col + static_cast<int>(t.text.size())};
    if (r.local) {
        info.text = "```swift\n" + std::string(r.local->param ? "(parameter) " : "let ") + r.local->name +
                    (r.type.empty() ? "" : ": " + r.type) + "\n```";
        if (!r.local->doc.empty()) info.text += "\n\n" + RenderDoc(r.local->doc);
        info.found = true;
        return info;
    }
    if (r.decls.empty()) return info;
    std::string text;
    int shown = 0;
    for (const Ref &ref : r.decls) {
        if (shown >= 3) break;
        if (!text.empty()) text += "\n\n---\n\n";
        text += DeclMarkdown(ref.d());
        shown++;
        // One declaration with documentation is enough when it is the best overload.
        if (shown == 1 && !ref.d().doc.empty() && r.decls.size() > 1 && IsFuncKind(ref.d().kind)) {
            const size_t more = r.decls.size() - 1;
            text += "\n\n(+" + std::to_string(more) + " more overload" + (more == 1 ? "" : "s") + ")";
            break;
        }
    }
    info.text = text;
    info.found = true;
    return info;
}

SwiftLspSignatureHelp SwiftLspSignatureAt(const SwiftLspDocument &doc, int line, int col) {
    SwiftLspSignatureHelp sh;
    if (line < 0 || static_cast<size_t>(line) >= doc.lines.size()) return sh;
    // The token before the cursor.
    int i = -1;
    for (size_t k = 0; k < doc.toks.size(); k++) {
        const Token &t = doc.toks[k];
        if (t.line > line || (t.line == line && t.col >= col)) break;
        i = static_cast<int>(k);
    }
    // The innermost unclosed `(` before the cursor.
    int depth = 0, commas = 0;
    int open = -1;
    for (int k = i; k >= 0; k--) {
        const Token &t = doc.toks[static_cast<size_t>(k)];
        if (IsP(t, ")") || IsP(t, "]") || IsP(t, "}")) depth++;
        if (IsP(t, "(") || IsP(t, "[") || IsP(t, "{")) {
            if (depth == 0) {
                if (IsP(t, "(")) open = k;
                break;
            }
            depth--;
        }
        if (depth == 0 && IsP(t, ",")) commas++;
        if (doc.toks[static_cast<size_t>(k)].line < line - 30) break;
    }
    if (open < 0) return sh;
    const int callee = PrevSig(doc, open);
    if (callee < 0) return sh;
    const Token &ct = doc.toks[static_cast<size_t>(callee)];
    if (!(IsName(ct) || IsKw(ct, "init") || IsKw(ct, "super") || IsKw(ct, "self"))) return sh;
    Resolved r = Resolve(doc, callee);
    std::vector<Ref> fns;
    for (const Ref &ref : r.decls) {
        if (ref.d().has_params) fns.push_back(ref);
    }
    if (fns.empty()) return sh;
    // The overload with enough parameters for the arguments so far.
    const Ref *best = &fns.front();
    for (const Ref &ref : fns) {
        if (static_cast<int>(ref.d().params.size()) > commas) {
            best = &ref;
            break;
        }
    }
    const Decl &d = best->d();
    std::string label = (d.kind == DK::Init ? (d.container.empty() ? "init" : LastSegment(d.container)) : d.name) + "(";
    for (size_t p = 0; p < d.params.size(); p++) {
        if (p) label += ", ";
        const std::string text = d.params[p].Text();
        label += text;
        sh.params.push_back(text);
    }
    label += ")";
    if (!d.type.empty() && d.kind != DK::Init && d.kind != DK::Case) label += " -> " + d.type;
    sh.label = label;
    sh.documentation = RenderDoc(d.doc);
    sh.active_param = std::min(commas, std::max(0, static_cast<int>(d.params.size()) - 1));
    sh.found = true;
    return sh;
}

std::vector<SwiftLspLocation> SwiftLspDefinition(const SwiftLspDocument &doc, int line, int col) {
    std::vector<SwiftLspLocation> out;
    bool inside = false;
    const int ti = TokenAt(doc, line, col, &inside);
    if (ti < 0) return out;
    const Resolved r = Resolve(doc, ti);
    if (r.local) {
        const Token &t = doc.toks[r.local->decl_tok];
        out.push_back({"", {t.line, t.col, t.line, t.col + static_cast<int>(t.text.size())}});
        return out;
    }
    for (const Ref &ref : r.decls) {
        const Decl &d = ref.d();
        SwiftLspLocation loc;
        loc.path = ref.file == doc.decls.get() ? std::string() : ref.file->path;
        loc.range = {d.line, d.col, d.line, d.end_col};
        out.push_back(loc);
        if (out.size() >= 12) break;
    }
    return out;
}

std::vector<SwiftLspReference> SwiftLspReferences(const SwiftLspDocument &doc, int line, int col) {
    std::vector<SwiftLspReference> out;
    bool inside = false;
    const int ti = TokenAt(doc, line, col, &inside);
    if (ti < 0) return out;
    const Token &t = doc.toks[static_cast<size_t>(ti)];
    if (!IsName(t)) return out;
    const std::string name = Unticked(t.text);
    const Resolved r = Resolve(doc, ti);
    size_t s = 0, e = doc.toks.size();
    size_t def_tok = SIZE_MAX;
    if (r.local) {
        s = std::min(r.local->scope_s, r.local->decl_tok);
        e = std::min(r.local->scope_e + 1, doc.toks.size());
        def_tok = r.local->decl_tok;
    }
    for (size_t i = s; i < e; i++) {
        const Token &x = doc.toks[i];
        if (!IsName(x) || Unticked(x.text) != name) continue;
        if (r.local) {
            // Not a member of something else (`other.name`), and the same binding.
            const int p = PrevSig(doc, static_cast<int>(i));
            if (p >= 0 && IsP(doc.toks[static_cast<size_t>(p)], ".")) continue;
            if (i != def_tok && LocalAt(doc, i, name) != r.local) continue;
        }
        SwiftLspReference ref;
        ref.range = {x.line, x.col, x.line, x.col + static_cast<int>(x.text.size())};
        bool is_def = i == def_tok;
        for (const Decl &d : doc.decls->decls) {
            if (d.line == x.line && d.col == x.col) is_def = true;
        }
        ref.is_definition = is_def;
        out.push_back(ref);
    }
    return out;
}

SwiftLspRenameTarget SwiftLspPrepareRename(const SwiftLspDocument &doc, int line, int col) {
    SwiftLspRenameTarget t;
    bool inside = false;
    const int ti = TokenAt(doc, line, col, &inside);
    if (ti < 0) return t;
    const Token &tok = doc.toks[static_cast<size_t>(ti)];
    if (!IsName(tok) || tok.text[0] == '$') return t;
    t.found = true;
    t.range = {tok.line, tok.col, tok.line, tok.col + static_cast<int>(tok.text.size())};
    t.placeholder = Unticked(tok.text);
    return t;
}

std::vector<SwiftLspTextEdit> SwiftLspRename(const SwiftLspDocument &doc, int line, int col, const std::string &new_name,
                                             std::string *error) {
    std::vector<SwiftLspTextEdit> edits;
    const SwiftLspRenameTarget t = SwiftLspPrepareRename(doc, line, col);
    if (!t.found) {
        *error = "nothing to rename here";
        return edits;
    }
    bool valid = !new_name.empty() && (std::isalpha(static_cast<unsigned char>(new_name[0])) || new_name[0] == '_' ||
                                       static_cast<unsigned char>(new_name[0]) >= 0x80);
    for (const char c : new_name) valid = valid && IsIdentChar(static_cast<unsigned char>(c));
    if (!valid) {
        *error = "`" + new_name + "` is not a Swift identifier";
        return edits;
    }
    const std::string text = swiftfmt::IsKeyword(new_name) ? "`" + new_name + "`" : new_name;
    for (const SwiftLspReference &r : SwiftLspReferences(doc, line, col)) edits.push_back({r.range, text});
    return edits;
}

std::vector<SwiftLspSymbol> SwiftLspSymbols(const SwiftLspDocument &doc) {
    std::vector<SwiftLspSymbol> out;
    std::map<std::string, int> type_index;  // qualified type name -> symbol index
    for (const Decl &d : doc.decls->decls) {
        if (d.kind == DK::Import || d.depth < 0) continue;
        SwiftLspSymbol s;
        s.name = d.kind == DK::Extension ? "extension " + d.name : d.name;
        s.detail = d.signature;
        s.kind = SymbolKind(d);
        const int end_line = d.body_end_line >= 0 ? d.body_end_line : d.line;
        const std::string &el = doc.lines[std::min<size_t>(static_cast<size_t>(end_line), doc.lines.size() - 1)];
        s.range = {d.line, 0, end_line, static_cast<int>(el.size())};
        s.sel_range = {d.line, d.col, d.line, d.end_col};
        const auto it = type_index.find(d.container);
        s.parent = it == type_index.end() ? -1 : it->second;
        if (IsNominal(d.kind) || d.kind == DK::Extension) {
            type_index[d.kind == DK::Extension ? d.name : Qualified(d)] = static_cast<int>(out.size());
        }
        out.push_back(s);
    }
    return out;
}

std::vector<SwiftLspFold> SwiftLspFolds(const SwiftLspDocument &doc) {
    std::vector<SwiftLspFold> out;
    for (const Frame &f : doc.frames) {
        if (f.close >= doc.toks.size()) continue;
        const int a = doc.toks[f.open].line, b = doc.toks[f.close].line;
        if (b > a) out.push_back({a, b - 1 > a ? b - 1 : b, ""});
    }
    // Comment runs and block comments, import runs.
    int run_start = -1, run_end = -1;
    int imp_start = -1, imp_end = -1;
    auto flush = [&](int &s, int &e, const char *kind) {
        if (s >= 0 && e > s) out.push_back({s, e, kind});
        s = e = -1;
    };
    for (size_t i = 0; i < doc.toks.size(); i++) {
        const Token &t = doc.toks[i];
        if (t.kind == TokKind::Newline) continue;
        const bool first_on_line = i == 0 || doc.toks[i - 1].kind == TokKind::Newline;
        if (IsComment(t) && t.end_line > t.line) out.push_back({t.line, t.end_line, "comment"});
        if (IsComment(t) && first_on_line && t.line == t.end_line) {
            if (run_start >= 0 && t.line == run_end + 1) {
                run_end = t.line;
            } else {
                flush(run_start, run_end, "comment");
                run_start = run_end = t.line;
            }
        } else if (first_on_line && !IsComment(t)) {
            flush(run_start, run_end, "comment");
        }
        if (first_on_line && IsKw(t, "import")) {
            if (imp_start >= 0 && t.line <= imp_end + 2) {
                imp_end = t.line;
            } else {
                flush(imp_start, imp_end, "imports");
                imp_start = imp_end = t.line;
            }
        } else if (first_on_line && t.kind != TokKind::Directive && !IsComment(t)) {
            flush(imp_start, imp_end, "imports");
        }
    }
    flush(run_start, run_end, "comment");
    flush(imp_start, imp_end, "imports");
    std::sort(out.begin(), out.end(), [](const SwiftLspFold &x, const SwiftLspFold &y) {
        return x.start_line != y.start_line ? x.start_line < y.start_line : x.end_line > y.end_line;
    });
    std::vector<SwiftLspFold> uniq;
    for (const SwiftLspFold &f : out) {
        if (!uniq.empty() && uniq.back().start_line == f.start_line) continue;
        uniq.push_back(f);
    }
    return uniq;
}

std::vector<SwiftLspTextEdit> SwiftLspFormat(const std::vector<std::string> &lines, int indent, std::string *error,
                                             int first_line, int last_line) {
    std::vector<SwiftLspTextEdit> edits;
    const std::string text = JoinLines(lines);
    swiftfmt::Options opts;
    if (indent > 0 && indent <= 16) opts.indent = indent;
    const swiftfmt::Result r = swiftfmt::Format(text, opts);
    if (!r.ok) {
        *error = r.error_line > 0 ? "line " + std::to_string(r.error_line) + ": " + r.error : r.error;
        return edits;
    }
    const std::vector<std::string> out = SplitLines(r.text);
    // r.text ends in a newline: its last "line" is empty, as is the input's when it ended in one.
    const size_t common = std::min(out.size(), lines.size());
    for (size_t i = 0; i < common; i++) {
        if (first_line >= 0 && (static_cast<int>(i) < first_line || static_cast<int>(i) > last_line)) continue;
        std::string old = lines[i];
        if (!old.empty() && old.back() == '\r') old.pop_back();
        if (out[i] == old) continue;
        edits.push_back({{static_cast<int>(i), 0, static_cast<int>(i), static_cast<int>(old.size())}, out[i]});
    }
    if (out.size() < lines.size() && first_line < 0) {
        const int keep = static_cast<int>(out.size()) - 1;
        const int last = static_cast<int>(lines.size()) - 1;
        edits.push_back({{keep, static_cast<int>(out[static_cast<size_t>(keep)].size()), last,
                          static_cast<int>(lines[static_cast<size_t>(last)].size())},
                         ""});
    } else if (out.size() > lines.size() && first_line < 0) {
        const int last = static_cast<int>(lines.size()) - 1;
        std::string add;
        for (size_t i = lines.size(); i < out.size(); i++) add += "\n" + out[i];
        edits.push_back({{last, static_cast<int>(lines[static_cast<size_t>(last)].size()), last,
                          static_cast<int>(lines[static_cast<size_t>(last)].size())},
                         add});
    }
    return edits;
}
