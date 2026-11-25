// The analysis half of mep's own Objective-C language server (objc_lsp.h).
// The document is read twice: tree-sitter-objc (grammars/tree-sitter-objc)
// for syntax errors, and a token walk of our own for everything else --
// declarations with their doc comments, imports, locals and their scopes --
// since the tree keeps a method's selector parts as unlabelled siblings and
// a binding's 37k-line header is read faster by a lexer than by a parser.
// The same walk reads the workspace, MEP_OBJC_PATH, the headers a document
// #imports and a built-in Foundation vocabulary (kFoundation below) into the
// index that completion, hover and definition search.
#include "objc_lsp.h"

#include <tree_sitter/api.h>

#include <algorithm>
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
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#if !defined(_WIN32)
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "m_dialect.h"

extern "C" const TSLanguage *tree_sitter_objc(void);

namespace fs = std::filesystem;

namespace {

// --- Text helpers ---------------------------------------------------------------------------

std::string Trim(std::string_view s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) a++;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) b--;
    return std::string(s.substr(a, b - a));
}

bool IsIdentStart(unsigned char c) { return std::isalpha(c) || c == '_' || c == '$' || c >= 0x80; }
bool IsIdentChar(unsigned char c) { return std::isalnum(c) || c == '_' || c == '$' || c >= 0x80; }

bool StartsWith(std::string_view s, std::string_view p) { return s.size() >= p.size() && s.substr(0, p.size()) == p; }
bool EndsWith(std::string_view s, std::string_view p) {
    return s.size() >= p.size() && s.substr(s.size() - p.size()) == p;
}

// Runs of whitespace (newlines included) collapsed to one space.
std::string Collapse(std::string_view s) {
    std::string out;
    bool space = false;
    for (const char c : s) {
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

bool LowerStartsWith(std::string_view s, std::string_view p) {
    if (s.size() < p.size()) return false;
    for (size_t i = 0; i < p.size(); i++) {
        if (std::tolower(static_cast<unsigned char>(s[i])) != std::tolower(static_cast<unsigned char>(p[i]))) return false;
    }
    return true;
}

std::vector<std::string> SplitLines(const std::string &text) {
    std::vector<std::string> lines;
    std::string cur;
    for (const char c : text) {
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
    for (size_t i = 0; i < lines.size(); i++) {
        if (i) out += '\n';
        out += lines[i];
    }
    return out;
}

std::string ReadWhole(const std::string &path, bool *ok) {
    std::ifstream in(path, std::ios::binary);
    *ok = static_cast<bool>(in);
    if (!in) return std::string();
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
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

std::string ShellQuote(const std::string &s) {
    std::string o = "'";
    for (const char c : s) {
        if (c == '\'') {
            o += "'\\''";
        } else {
            o += c;
        }
    }
    return o + "'";
}

// The first executable named `name` on PATH, or `env`'s value when that is set; "" when none.
std::string FindTool(const char *env, const char *name) {
#if defined(_WIN32)
    (void)env;
    (void)name;
    return std::string();
#else
    if (env) {
        if (const char *v = std::getenv(env)) {
            if (*v && access(v, X_OK) == 0) return v;
        }
    }
    for (const std::string &dir : SplitPathList(std::getenv("PATH"))) {
        const std::string cand = dir + "/" + name;
        if (access(cand.c_str(), X_OK) == 0) return cand;
    }
    return std::string();
#endif
}

// Runs `cmd` through the shell (stdin from `input` when non-null), returns its stdout and stderr.
std::string RunCapture(const std::string &cmd, int *status) {
    std::string result;
    *status = -1;
#if !defined(_WIN32)
    if (FILE *p = popen(cmd.c_str(), "r")) {
        char buf[4096];
        size_t got;
        while ((got = std::fread(buf, 1, sizeof buf, p)) > 0) result.append(buf, got);
        *status = pclose(p);
    }
#else
    (void)cmd;
#endif
    return result;
}

// C, Objective-C and the qualifiers both use: never a declaration's name.
bool IsReserved(std::string_view w) {
    static const std::unordered_set<std::string_view> k = {
        "auto", "break", "case", "char", "const", "continue", "default", "do", "double", "else", "enum", "extern",
        "float", "for", "goto", "if", "inline", "int", "long", "register", "restrict", "return", "short", "signed",
        "sizeof", "static", "struct", "switch", "typedef", "union", "unsigned", "void", "volatile", "while",
        "_Bool", "_Complex", "_Atomic", "typeof", "__typeof__", "__typeof", "__attribute__", "__attribute",
        "in", "out", "inout", "bycopy", "byref", "oneway", "self", "super", "nil", "Nil", "YES", "NO", "NULL",
        "true", "false", "__block", "__weak", "__strong", "__unsafe_unretained", "__autoreleasing", "__kindof",
        "_Nullable", "_Nonnull", "_Null_unspecified", "nullable", "nonnull", "null_unspecified", "__bridge",
        "__bridge_transfer", "__bridge_retained", "__auto_type", "__covariant", "__contravariant",
    };
    return k.count(w) > 0;
}

// Words that qualify a type but are not it.
bool IsQualifier(std::string_view w) {
    static const std::unordered_set<std::string_view> k = {
        "const", "volatile", "restrict", "static", "extern", "inline", "register", "__block", "__weak", "__strong",
        "__unsafe_unretained", "__autoreleasing", "__kindof", "_Nullable", "_Nonnull", "_Null_unspecified",
        "nullable", "nonnull", "null_unspecified", "_Nullable_result", "__nullable", "__nonnull", "in", "out",
        "inout", "bycopy", "byref", "oneway", "__covariant", "__contravariant", "signed", "unsigned", "__unused",
        "__attribute__", "__attribute",
    };
    return k.count(w) > 0;
}

const char *const kKeywords[] = {
    "auto", "break", "case", "char", "const", "continue", "default", "do", "double", "else", "enum", "extern",
    "float", "for", "goto", "if", "inline", "int", "long", "register", "return", "short", "signed", "sizeof",
    "static", "struct", "switch", "typedef", "union", "unsigned", "void", "volatile", "while", "self", "super",
    "nil", "Nil", "YES", "NO", "NULL", "id", "instancetype", "Class", "SEL", "IMP", "BOOL", "in", "__block",
    "__weak", "__strong", "__kindof", "__auto_type", "nullable", "nonnull", "_Nullable", "_Nonnull", "typeof",
};

const char *const kAtKeywords[] = {
    "interface", "implementation", "protocol", "end", "property", "synthesize", "dynamic", "class", "optional",
    "required", "public", "private", "protected", "package", "selector", "encode", "autoreleasepool", "try",
    "catch", "finally", "throw", "synchronized", "import", "available", "compatibility_alias",
};

// --- The lexer ------------------------------------------------------------------------------

enum class TK { Ident, AtWord, Number, String, Char, Punct, Comment, Doc, Preproc };

struct Token {
    TK kind = TK::Punct;
    std::string text;
    int line = 0, col = 0, end_line = 0, end_col = 0;
    size_t off = 0, end_off = 0;
};

class Lexer {
public:
    explicit Lexer(std::string_view text) : s_(text) {}

    std::vector<Token> Run() {
        std::vector<Token> out;
        out.reserve(s_.size() / 4);
        bool line_start = true;
        while (pos_ < s_.size()) {
            const char c = s_[pos_];
            if (c == '\n') {
                Advance(1);
                line_start = true;
                continue;
            }
            if (c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v') {
                Advance(1);
                continue;
            }
            if (c == '\\' && pos_ + 1 < s_.size() && (s_[pos_ + 1] == '\n' || s_[pos_ + 1] == '\r')) {
                Advance(1);
                continue;
            }
            Token t;
            t.off = pos_;
            t.line = line_;
            t.col = col_;
            if (c == '#' && line_start) {
                // A preprocessor line, continuations included (a comment inside ends it at the line end).
                while (pos_ < s_.size() && s_[pos_] != '\n') {
                    if (s_[pos_] == '\\' && pos_ + 1 < s_.size() && s_[pos_ + 1] == '\n') {
                        Advance(2);
                        continue;
                    }
                    if (s_[pos_] == '/' && pos_ + 1 < s_.size() && s_[pos_ + 1] == '*') {
                        const size_t close = s_.find("*/", pos_ + 2);
                        Advance((close == std::string_view::npos ? s_.size() : close + 2) - pos_);
                        continue;
                    }
                    if (s_[pos_] == '/' && pos_ + 1 < s_.size() && s_[pos_ + 1] == '/') {
                        while (pos_ < s_.size() && s_[pos_] != '\n') Advance(1);
                        break;
                    }
                    Advance(1);
                }
                t.kind = TK::Preproc;
            } else if (c == '/' && pos_ + 1 < s_.size() && s_[pos_ + 1] == '/') {
                const bool doc = pos_ + 2 < s_.size() && (s_[pos_ + 2] == '/' || s_[pos_ + 2] == '!') &&
                                 !(pos_ + 3 < s_.size() && s_[pos_ + 2] == '/' && s_[pos_ + 3] == '/');
                while (pos_ < s_.size() && s_[pos_] != '\n') Advance(1);
                t.kind = doc ? TK::Doc : TK::Comment;
            } else if (c == '/' && pos_ + 1 < s_.size() && s_[pos_ + 1] == '*') {
                const bool doc = pos_ + 2 < s_.size() && (s_[pos_ + 2] == '*' || s_[pos_ + 2] == '!') &&
                                 !(pos_ + 3 < s_.size() && s_[pos_ + 3] == '/');
                const size_t close = s_.find("*/", pos_ + 2);
                Advance((close == std::string_view::npos ? s_.size() : close + 2) - pos_);
                t.kind = doc ? TK::Doc : TK::Comment;
            } else if (c == '@' && pos_ + 1 < s_.size() && s_[pos_ + 1] == '"') {
                Advance(1);
                LexString('"');
                t.kind = TK::String;
            } else if (c == '@' && pos_ + 1 < s_.size() && IsIdentStart(static_cast<unsigned char>(s_[pos_ + 1]))) {
                Advance(1);
                while (pos_ < s_.size() && IsIdentChar(static_cast<unsigned char>(s_[pos_]))) Advance(1);
                t.kind = TK::AtWord;
            } else if (c == '"') {
                LexString('"');
                t.kind = TK::String;
            } else if (c == '\'') {
                LexString('\'');
                t.kind = TK::Char;
            } else if (IsIdentStart(static_cast<unsigned char>(c))) {
                // L"..", u8"..": a prefixed string.
                size_t e = pos_;
                while (e < s_.size() && IsIdentChar(static_cast<unsigned char>(s_[e]))) e++;
                if (e < s_.size() && (s_[e] == '"' || s_[e] == '\'') && e - pos_ <= 2 &&
                    (s_[pos_] == 'L' || s_[pos_] == 'u' || s_[pos_] == 'U')) {
                    Advance(e - pos_);
                    LexString(s_[pos_]);
                    t.kind = TK::String;
                } else {
                    Advance(e - pos_);
                    t.kind = TK::Ident;
                }
            } else if (std::isdigit(static_cast<unsigned char>(c)) ||
                       (c == '.' && pos_ + 1 < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_ + 1])))) {
                while (pos_ < s_.size()) {
                    const char d = s_[pos_];
                    if (std::isalnum(static_cast<unsigned char>(d)) || d == '.' || d == '_' || d == '\'') {
                        const bool exp = (d == 'e' || d == 'E' || d == 'p' || d == 'P');
                        Advance(1);
                        if (exp && pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) Advance(1);
                    } else {
                        break;
                    }
                }
                t.kind = TK::Number;
            } else {
                static const char *const kOps[] = {"...", "<<=", ">>=", "->", "++", "--", "<<", ">>", "<=", ">=", "==",
                                                   "!=", "&&", "||", "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=",
                                                   "::"};
                size_t n = 1;
                for (const char *op : kOps) {
                    const size_t len = std::strlen(op);
                    if (s_.compare(pos_, len, op) == 0) {
                        n = len;
                        break;
                    }
                }
                Advance(n);
                t.kind = TK::Punct;
            }
            t.end_off = pos_;
            t.end_line = line_;
            t.end_col = col_;
            t.text = std::string(s_.substr(t.off, t.end_off - t.off));
            line_start = t.kind == TK::Comment || t.kind == TK::Doc ? line_start : false;
            if (t.kind == TK::Preproc) line_start = false;
            out.push_back(std::move(t));
        }
        return out;
    }

private:
    std::string_view s_;
    size_t pos_ = 0;
    int line_ = 0, col_ = 0;

    void Advance(size_t n) {
        for (size_t i = 0; i < n && pos_ < s_.size(); i++) {
            if (s_[pos_] == '\n') {
                line_++;
                col_ = 0;
            } else {
                col_++;
            }
            pos_++;
        }
    }

    void LexString(char q) {
        Advance(1);
        while (pos_ < s_.size() && s_[pos_] != q && s_[pos_] != '\n') {
            if (s_[pos_] == '\\' && pos_ + 1 < s_.size()) {
                Advance(2);
                continue;
            }
            Advance(1);
        }
        if (pos_ < s_.size() && s_[pos_] == q) Advance(1);
    }
};

bool IsComment(const Token &t) { return t.kind == TK::Comment || t.kind == TK::Doc; }

// --- Declarations ---------------------------------------------------------------------------

enum class DK { Class, Category, Protocol, Method, Property, Ivar, Function, Struct, Enum, EnumConst, Typedef,
                Macro, Variable, Field };

const char *KindWord(DK k) {
    switch (k) {
        case DK::Class: return "class";
        case DK::Category: return "category";
        case DK::Protocol: return "protocol";
        case DK::Method: return "method";
        case DK::Property: return "property";
        case DK::Ivar: return "ivar";
        case DK::Function: return "function";
        case DK::Struct: return "struct";
        case DK::Enum: return "enum";
        case DK::EnumConst: return "constant";
        case DK::Typedef: return "typedef";
        case DK::Macro: return "macro";
        case DK::Variable: return "variable";
        case DK::Field: return "field";
    }
    return "";
}

struct Param {
    std::string keyword;  // "names" (no colon), "" for an unnamed part
    std::string type;     // "NSArray<NSString *> *"
    std::string name;
};

struct Decl {
    DK kind = DK::Variable;
    std::string name;       // a method's selector (`initWithValues:names:`), a category's class name
    std::string container;  // the class / protocol a member belongs to (a category's members: its class)
    std::string category;   // a category's name ("" for a class extension)
    std::string super_name;
    std::vector<std::string> protocols;
    std::string type;  // a property's, ivar's or variable's type; a method's or function's return type
    std::vector<Param> params;
    bool class_member = false;  // a + method or a class property
    bool definition = false;    // in an @implementation / a function with a body
    bool variadic = false;
    std::string signature;
    std::string doc;
    int line = 0, col = 0, end_col = 0;  // the name (a selector's first part)
    int start_line = 0, start_col = 0, last_line = 0, last_col = 0;  // the whole declaration
    int depth = 0;
};

std::string Qualified(const Decl &d) {
    if (d.kind == DK::Method) return std::string(d.class_member ? "+[" : "-[") + d.container + " " + d.name + "]";
    if (!d.container.empty()) return d.container + "." + d.name;
    return d.name;
}

struct Local {
    std::string name;
    std::string type;  // as written; "" when inferred
    int init_tok = -1;  // the initializer's first significant token (for `id` / __auto_type)
    int decl_tok = 0;   // significant-token index of the name
    int scope_end = 0;  // significant-token index where the scope closes
    int line = 0, col = 0;
};

struct FileDecls {
    std::string path, real;
    std::vector<Decl> decls;
    std::vector<std::string> imports;  // `"DM.h"` or `<Foundation/Foundation.h>` as written
    std::unordered_map<std::string, std::vector<int>> by_name;
    std::unordered_map<std::string, std::vector<int>> by_container;
    void BuildMaps() {
        by_name.clear();
        by_container.clear();
        for (size_t i = 0; i < decls.size(); i++) {
            const Decl &d = decls[i];
            by_name[d.name].push_back(static_cast<int>(i));
            if (!d.container.empty() && d.kind != DK::Category) by_container[d.container].push_back(static_cast<int>(i));
        }
    }
};

// A `///` or `/** */` comment's text, markers removed.
std::string DocBody(const std::string &raw) {
    std::string out;
    if (StartsWith(raw, "/*")) {
        std::string body = raw.substr(3, raw.size() >= 5 ? raw.size() - 5 : 0);
        for (const std::string &l : SplitLines(body)) {
            std::string t = l;
            size_t i = 0;
            while (i < t.size() && (t[i] == ' ' || t[i] == '\t')) i++;
            if (i < t.size() && t[i] == '*' && !(i + 1 < t.size() && t[i + 1] == '/')) {
                i++;
                if (i < t.size() && t[i] == ' ') i++;
                t = t.substr(i);
            } else {
                t = t.substr(std::min(i, t.size()));
            }
            out += t + "\n";
        }
    } else {
        std::string t = raw.substr(3);
        if (!t.empty() && t[0] == '<') t = t.substr(1);
        if (!t.empty() && t[0] == ' ') t = t.substr(1);
        out = t + "\n";
    }
    return out;
}

// A type's class name: `NSArray<NSString *> * _Nullable` -> NSArray, `__kindof DMObject *` -> DMObject.
std::string BaseName(const std::string &type) {
    std::string t = type;
    const size_t lt = t.find('<');
    std::string first;
    size_t i = 0;
    while (i < t.size()) {
        if (lt != std::string::npos && i >= lt) break;
        if (IsIdentStart(static_cast<unsigned char>(t[i]))) {
            size_t e = i;
            while (e < t.size() && IsIdentChar(static_cast<unsigned char>(t[e]))) e++;
            const std::string w = t.substr(i, e - i);
            if (!IsQualifier(w) && w != "struct" && w != "enum" && w != "union") return w;
            i = e;
        } else {
            i++;
        }
    }
    return first;
}

// `NSArray<NSString *> *` -> the first type argument's class (NSString), "" when none.
std::string ElementOf(const std::string &type) {
    const size_t lt = type.find('<');
    if (lt == std::string::npos) return std::string();
    return BaseName(type.substr(lt + 1));
}

// Brackets matched over the significant tokens: match[i] is the partner of a bracket ((), [], {}), -1 if none.
void MatchBrackets(const std::vector<Token> &toks, const std::vector<int> &sig, std::vector<int> *match) {
    match->assign(sig.size(), -1);
    std::vector<int> stack;
    for (size_t k = 0; k < sig.size(); k++) {
        const Token &t = toks[static_cast<size_t>(sig[k])];
        if (t.kind != TK::Punct || t.text.size() != 1) continue;
        const char c = t.text[0];
        if (c == '(' || c == '[' || c == '{') {
            stack.push_back(static_cast<int>(k));
        } else if (c == ')' || c == ']' || c == '}') {
            const char open = c == ')' ? '(' : c == ']' ? '[' : '{';
            // Pop to the matching opener (an unbalanced inner bracket is dropped).
            for (size_t s = stack.size(); s-- > 0;) {
                if (toks[static_cast<size_t>(sig[static_cast<size_t>(stack[s])])].text[0] == open) {
                    (*match)[static_cast<size_t>(stack[s])] = static_cast<int>(k);
                    (*match)[k] = stack[s];
                    stack.resize(s);
                    break;
                }
            }
        }
    }
}

// The significant tokens of a text (no comments or preprocessor lines), their bracket partners, and
// the doc comment right above each.
struct Stream {
    std::string text;
    std::vector<Token> toks;
    std::vector<int> sig;    // indices into toks
    std::vector<int> match;  // over sig
    void Build(std::string t) {
        text = std::move(t);
        toks = Lexer(text).Run();
        sig.clear();
        for (size_t i = 0; i < toks.size(); i++) {
            if (!IsComment(toks[i]) && toks[i].kind != TK::Preproc) sig.push_back(static_cast<int>(i));
        }
        MatchBrackets(toks, sig, &match);
    }
    int n() const { return static_cast<int>(sig.size()); }
    const Token &T(int k) const { return toks[static_cast<size_t>(sig[static_cast<size_t>(k)])]; }
    bool Is(int k, std::string_view w) const { return k >= 0 && k < n() && T(k).text == w; }
    int Match(int k) const { return k >= 0 && k < n() ? match[static_cast<size_t>(k)] : -1; }
    // The doc comment immediately above token index `ti` (into toks): `///` lines on consecutive lines, or
    // one `/** */` block, ending on the line just above (or the same line).
    std::string DocAboveTok(int ti) const {
        int i = ti - 1;
        int want_line = toks[static_cast<size_t>(ti)].line;
        std::vector<const Token *> parts;
        while (i >= 0) {
            const Token &c = toks[static_cast<size_t>(i)];
            if (c.kind != TK::Doc) break;
            if (c.end_line < want_line - 1) break;
            if (StartsWith(c.text, "///<") || StartsWith(c.text, "//!<")) break;
            parts.push_back(&c);
            want_line = c.line;
            if (StartsWith(c.text, "/*")) break;
            i--;
        }
        std::string out;
        for (size_t p = parts.size(); p-- > 0;) out += DocBody(parts[p]->text);
        return out;
    }
    std::string DocAbove(int k) const { return k >= 0 && k < n() ? DocAboveTok(sig[static_cast<size_t>(k)]) : ""; }
    // A trailing `///<` / `/**<` comment on the line of significant token k (an enum constant's, a
    // property's): the first such comment after it, before the next line's code.
    std::string DocAfter(int k) const {
        if (k < 0 || k >= n()) return std::string();
        const int line = T(k).end_line;
        for (size_t i = static_cast<size_t>(sig[static_cast<size_t>(k)]) + 1; i < toks.size(); i++) {
            const Token &c = toks[i];
            if (c.line != line) break;
            if (c.kind == TK::Doc && (StartsWith(c.text, "///<") || StartsWith(c.text, "/**<") ||
                                      StartsWith(c.text, "//!<"))) {
                std::string body = c.text;
                body.erase(3, 1);  // the `<`
                return DocBody(body);
            }
        }
        return std::string();
    }
    // The source text of significant tokens [a, b), whitespace collapsed.
    std::string Text(int a, int b) const {
        if (a >= b || a < 0 || b > n()) return std::string();
        const size_t from = T(a).off, to = T(b - 1).end_off;
        // Comments inside are dropped.
        std::string out;
        size_t at = from;
        for (int ti = sig[static_cast<size_t>(a)]; ti <= sig[static_cast<size_t>(b - 1)]; ti++) {
            const Token &t = toks[static_cast<size_t>(ti)];
            if (IsComment(t) || t.kind == TK::Preproc) {
                out += text.substr(at, t.off - at) + " ";
                at = t.end_off;
            }
        }
        out += text.substr(at, to - at);
        return Collapse(out);
    }
};

bool IsAllCapsMacro(const std::string &w) {
    if (w.size() < 3) return false;
    bool upper = false;
    for (const char c : w) {
        if (std::islower(static_cast<unsigned char>(c))) return false;
        if (std::isupper(static_cast<unsigned char>(c))) upper = true;
    }
    return upper;
}

class Extractor {
public:
    Extractor(const Stream &s, FileDecls *fd, bool want_locals) : s_(s), fd_(fd), want_locals_(want_locals) {}

    std::vector<Local> locals;

    void Run() {
        Preprocessor();
        int k = 0;
        const int n = s_.n();
        while (k < n) {
            const int before = k;
            const Token &t = s_.T(k);
            if (t.kind == TK::AtWord) {
                if (t.text == "@interface" || t.text == "@implementation") {
                    k = ParseInterface(k);
                } else if (t.text == "@protocol") {
                    k = ParseProtocol(k);
                } else if (t.text == "@class" || t.text == "@compatibility_alias") {
                    k = SkipTo(k, ";") + 1;
                } else if (t.text == "@import") {
                    const int e = SkipTo(k, ";");
                    fd_->imports.push_back("@" + s_.Text(k + 1, e));
                    k = e + 1;
                } else {
                    k++;
                }
            } else if (t.kind == TK::Punct && (t.text == "}" || t.text == ")" || t.text == "]" || t.text == ";")) {
                k++;
            } else {
                k = ParseCDecl(k, s_.n(), "");
            }
            if (k <= before) k = before + 1;
        }
    }

private:
    const Stream &s_;
    FileDecls *fd_;
    bool want_locals_;

    const Token &T(int k) const { return s_.T(k); }
    bool Is(int k, std::string_view w) const { return s_.Is(k, w); }
    bool IsIdent(int k) const { return k >= 0 && k < s_.n() && T(k).kind == TK::Ident; }

    // The index of the next `w` at bracket depth 0 from k (n when none).
    int SkipTo(int k, std::string_view w, int limit = -1) const {
        const int n = limit < 0 ? s_.n() : limit;
        while (k < n) {
            if (T(k).text == w) return k;
            const int m = s_.Match(k);
            if (m > k && (T(k).text == "(" || T(k).text == "[" || T(k).text == "{")) {
                k = m + 1;
                continue;
            }
            if (T(k).kind == TK::AtWord && (T(k).text == "@end" || T(k).text == "@interface" ||
                                           T(k).text == "@implementation") && w == ";") {
                return k;
            }
            k++;
        }
        return n;
    }

    void SetRange(Decl *d, int a, int b) const {
        const Token &first = T(a);
        const Token &last = T(std::max(a, std::min(b, s_.n() - 1)));
        d->start_line = first.line;
        d->start_col = first.col;
        d->last_line = last.end_line;
        d->last_col = last.end_col;
    }

    void SetName(Decl *d, int k) const {
        d->line = T(k).line;
        d->col = T(k).col;
        d->end_col = T(k).end_col;
    }

    int Add(Decl d) {
        fd_->decls.push_back(std::move(d));
        return static_cast<int>(fd_->decls.size()) - 1;
    }

    void Preprocessor() {
        for (size_t i = 0; i < s_.toks.size(); i++) {
            const Token &t = s_.toks[i];
            if (t.kind != TK::Preproc) continue;
            std::string body = Trim(t.text.substr(1));
            if (StartsWith(body, "import") || StartsWith(body, "include")) {
                const size_t a = body.find_first_of("<\"");
                if (a != std::string::npos) {
                    const char close = body[a] == '<' ? '>' : '"';
                    const size_t b = body.find(close, a + 1);
                    if (b != std::string::npos) fd_->imports.push_back(body.substr(a, b - a + 1));
                }
                continue;
            }
            if (!StartsWith(body, "define")) continue;
            size_t p = 6;
            while (p < body.size() && (body[p] == ' ' || body[p] == '\t')) p++;
            size_t e = p;
            while (e < body.size() && IsIdentChar(static_cast<unsigned char>(body[e]))) e++;
            if (e == p) continue;
            Decl d;
            d.kind = DK::Macro;
            d.name = body.substr(p, e - p);
            if (StartsWith(d.name, "__") || EndsWith(d.name, "_H") || EndsWith(d.name, "_H_") ||
                EndsWith(d.name, "_INCLUDED")) {
                continue;  // include guards and reserved names
            }
            std::string sig = Collapse(body);
            for (size_t q = 0; (q = sig.find("\\ ", q)) != std::string::npos;) sig.erase(q, 1);
            if (sig.size() > 160) sig = sig.substr(0, 157) + "...";
            d.signature = "#" + sig;
            d.doc = s_.DocAboveTok(static_cast<int>(i));
            d.line = t.line;
            const size_t col = t.text.find(d.name);
            d.col = t.col + static_cast<int>(col == std::string::npos ? 0 : col);
            d.end_col = d.col + static_cast<int>(d.name.size());
            d.start_line = t.line;
            d.start_col = t.col;
            d.last_line = t.end_line;
            d.last_col = t.end_col;
            Add(std::move(d));
        }
    }

    // `@interface Name : Super <P, Q> { ivars } members @end`, its categories and class extensions,
    // and `@implementation Name { ivars } methods @end`. Returns the index after @end.
    int ParseInterface(int k) {
        const bool impl = T(k).text == "@implementation";
        const int start = k;
        const std::string doc = s_.DocAbove(k);
        k++;
        if (!IsIdent(k)) return k;
        Decl d;
        d.kind = DK::Class;
        d.name = T(k).text;
        d.definition = impl;
        d.doc = doc;
        SetName(&d, k);
        k++;
        if (Is(k, "<") && !impl) {
            // Generic parameters of a class declaration (`@interface Box<T> : NSObject`), not the
            // protocols of a root class (`@interface Root <P>`).
            int j = k;
            while (j < s_.n() && !Is(j, ">")) j++;
            if (Is(j + 1, ":") || Is(j + 1, "(")) k = j + 1;
        }
        if (Is(k, ":") && IsIdent(k + 1)) {
            d.super_name = T(k + 1).text;
            k += 2;
            if (Is(k, "<")) {
                int j = k;
                while (j < s_.n() && !Is(j, ">")) j++;
                // `: NSObject <NSCopying>` -- protocols, read below.
                if (j < s_.n()) {
                    bool generic = false;
                    for (int q = k + 1; q < j; q++) generic = generic || Is(q, "*");
                    if (generic) k = j + 1;
                }
            }
        }
        if (Is(k, "(")) {
            const int m = s_.Match(k);
            d.kind = DK::Category;
            d.category = IsIdent(k + 1) && m == k + 2 ? T(k + 1).text : "";
            k = m > k ? m + 1 : k + 1;
        }
        if (Is(k, "<")) {
            int j = k + 1;
            while (j < s_.n() && !Is(j, ">")) {
                if (IsIdent(j)) d.protocols.push_back(T(j).text);
                j++;
            }
            k = j + 1;
        }
        d.signature = s_.Text(start, k);
        const int self_index = Add(d);
        const std::string container = d.name;
        if (Is(k, "{")) {
            const int m = s_.Match(k);
            if (m > k) {
                ParseIvars(k + 1, m, container);
                k = m + 1;
            }
        }
        k = ParseMembers(k, container, impl, d.kind == DK::Category ? d.category : std::string());
        Decl &self = fd_->decls[static_cast<size_t>(self_index)];
        SetRange(&self, start, std::min(k, s_.n()) - 1);
        if (Is(k, "@end")) {
            SetRange(&fd_->decls[static_cast<size_t>(self_index)], start, k);
            k++;
        }
        return k;
    }

    int ParseProtocol(int k) {
        const int start = k;
        const std::string doc = s_.DocAbove(k);
        k++;
        if (!IsIdent(k)) return k;
        if (Is(k + 1, ";") || Is(k + 1, ",")) return SkipTo(k, ";") + 1;  // a forward declaration
        Decl d;
        d.kind = DK::Protocol;
        d.name = T(k).text;
        d.doc = doc;
        SetName(&d, k);
        k++;
        if (Is(k, "<")) {
            int j = k + 1;
            while (j < s_.n() && !Is(j, ">")) {
                if (IsIdent(j)) d.protocols.push_back(T(j).text);
                j++;
            }
            k = j + 1;
        }
        d.signature = s_.Text(start, k);
        const int self_index = Add(d);
        k = ParseMembers(k, d.name, false, std::string());
        SetRange(&fd_->decls[static_cast<size_t>(self_index)], start, std::min(k, s_.n() - 1));
        if (Is(k, "@end")) k++;
        return k;
    }

    int ParseMembers(int k, const std::string &container, bool impl, const std::string &category) {
        const int n = s_.n();
        while (k < n) {
            const Token &t = T(k);
            if (t.kind == TK::AtWord) {
                if (t.text == "@end") return k;
                if (t.text == "@interface" || t.text == "@implementation" || t.text == "@protocol") return k;
                if (t.text == "@property") {
                    k = ParseProperty(k, container, impl);
                } else if (t.text == "@synthesize" || t.text == "@dynamic") {
                    k = SkipTo(k, ";") + 1;
                } else {
                    k++;
                }
                continue;
            }
            if (t.kind == TK::Punct && (t.text == "-" || t.text == "+")) {
                k = ParseMethod(k, container, impl, category);
                continue;
            }
            if (t.kind == TK::Punct && (t.text == ";" || t.text == "}" || t.text == ")")) {
                k++;
                continue;
            }
            const int before = k;
            k = ParseCDecl(k, n, container);
            if (k <= before) k = before + 1;
        }
        return k;
    }

    // `{ @private int _a; NSString *_b; }`
    void ParseIvars(int a, int b, const std::string &container) {
        int k = a;
        while (k < b) {
            if (T(k).kind == TK::AtWord) {
                k++;
                continue;
            }
            const int e = SkipTo(k, ";", b);
            int name = -1;
            for (int q = k; q < e; q++) {
                if (Is(q, "[") || Is(q, ":")) break;
                if (IsIdent(q) && !IsQualifier(T(q).text) && !IsAllCapsMacro(T(q).text)) name = q;
            }
            if (name > k) {
                Decl d;
                d.kind = DK::Ivar;
                d.name = T(name).text;
                d.container = container;
                d.type = s_.Text(k, name);
                d.signature = s_.Text(k, e);
                d.doc = s_.DocAbove(k);
                if (d.doc.empty()) d.doc = s_.DocAfter(e);
                d.depth = 1;
                SetName(&d, name);
                SetRange(&d, k, e);
                Add(std::move(d));
            }
            k = e + 1;
        }
    }

    // Trailing attributes of a declaration: `__attribute__((...))`, `NS_SWIFT_NAME(x)`, `NS_DESIGNATED_INITIALIZER`.
    int StripAttributes(int a, int e) const {
        while (e > a) {
            if (Is(e - 1, ")")) {
                const int m = s_.Match(e - 1);
                if (m > a && IsIdent(m - 1) && (IsAllCapsMacro(T(m - 1).text) || StartsWith(T(m - 1).text, "__"))) {
                    e = m - 1;
                    continue;
                }
                break;
            }
            if (IsIdent(e - 1) && IsAllCapsMacro(T(e - 1).text) && e - 1 > a) {
                e--;
                continue;
            }
            break;
        }
        return e;
    }

    int ParseProperty(int k, const std::string &container, bool impl) {
        const int start = k;
        const std::string doc = s_.DocAbove(k);
        k++;
        Decl d;
        d.kind = DK::Property;
        d.container = container;
        d.definition = impl;
        d.doc = doc;
        d.depth = 1;
        if (Is(k, "(")) {
            const int m = s_.Match(k);
            for (int q = k + 1; q < m; q++) {
                if (Is(q, "class")) d.class_member = true;
            }
            k = m > k ? m + 1 : k + 1;
        }
        const int e = SkipTo(k, ";");
        int stop = StripAttributes(k, e);
        int name = -1;
        // A block or function pointer: `void (^handler)(int)`.
        for (int q = k; q + 2 < stop; q++) {
            if (Is(q, "(") && (Is(q + 1, "^") || Is(q + 1, "*")) && IsIdent(q + 2)) {
                name = q + 2;
                break;
            }
        }
        if (name < 0) {
            for (int q = stop - 1; q >= k; q--) {
                if (IsIdent(q) && !IsQualifier(T(q).text)) {
                    name = q;
                    break;
                }
            }
        }
        if (name >= k) {
            d.name = T(name).text;
            d.type = name + 1 < stop && Is(name - 1, "^") ? s_.Text(k, stop) : s_.Text(k, name);
            d.signature = s_.Text(start, e);
            if (d.doc.empty()) d.doc = s_.DocAfter(e);
            SetName(&d, name);
            SetRange(&d, start, e);
            Add(std::move(d));
        }
        return e + 1;
    }

    // `- (ret)kw1:(T1)a1 kw2:(T2)a2, ... attrs;` or `... { body }`.
    int ParseMethod(int k, const std::string &container, bool impl, const std::string &category) {
        const int start = k;
        Decl d;
        d.kind = DK::Method;
        d.class_member = T(k).text == "+";
        d.container = container;
        d.category = category;
        d.doc = s_.DocAbove(k);
        d.depth = 1;
        k++;
        if (Is(k, "(")) {
            const int m = s_.Match(k);
            if (m < 0) return k + 1;
            d.type = s_.Text(k + 1, m);
            k = m + 1;
        } else {
            d.type = "id";
        }
        std::string selector;
        int name_tok = -1;
        const int n = s_.n();
        while (k < n) {
            if (IsIdent(k) && Is(k + 1, ":")) {
                Param p;
                p.keyword = T(k).text;
                if (name_tok < 0) name_tok = k;
                k += 2;
                if (Is(k, "(")) {
                    const int m = s_.Match(k);
                    if (m < 0) break;
                    p.type = s_.Text(k + 1, m);
                    k = m + 1;
                } else {
                    p.type = "id";
                }
                if (IsIdent(k)) {
                    p.name = T(k).text;
                    k++;
                }
                selector += p.keyword + ":";
                d.params.push_back(p);
                continue;
            }
            if (Is(k, ":") && !d.params.empty()) {
                Param p;
                k++;
                if (Is(k, "(")) {
                    const int m = s_.Match(k);
                    if (m < 0) break;
                    p.type = s_.Text(k + 1, m);
                    k = m + 1;
                }
                if (IsIdent(k)) {
                    p.name = T(k).text;
                    k++;
                }
                selector += ":";
                d.params.push_back(p);
                continue;
            }
            if (d.params.empty() && IsIdent(k)) {
                name_tok = k;
                selector = T(k).text;
                k++;
            }
            break;
        }
        if (name_tok < 0) return k;
        if (Is(k, ",") && Is(k + 1, "...")) {
            d.variadic = true;
            k += 2;
        }
        d.name = selector;
        SetName(&d, name_tok);
        // The signature: the declaration up to its attributes.
        int e = k;
        while (e < n && !Is(e, ";") && !Is(e, "{") && !Is(e, "-") && !Is(e, "+") && T(e).kind != TK::AtWord) {
            const int m = s_.Match(e);
            e = m > e ? m + 1 : e + 1;
        }
        d.signature = s_.Text(start, k);
        int end = e;
        if (Is(e, "{")) {
            const int m = s_.Match(e);
            d.definition = true;
            if (want_locals_ && m > e) {
                std::vector<Local> params;
                for (const Param &p : d.params) {
                    if (p.name.empty()) continue;
                    Local l;
                    l.name = p.name;
                    l.type = p.type;
                    l.decl_tok = e;
                    l.scope_end = m;
                    // The parameter's own position: find it in the header.
                    for (int q = start; q < e; q++) {
                        if (IsIdent(q) && T(q).text == p.name && !Is(q + 1, ":")) {
                            l.decl_tok = q;
                            l.line = T(q).line;
                            l.col = T(q).col;
                        }
                    }
                    locals.push_back(l);
                }
                CollectLocals(e, m);
            }
            end = m > e ? m : e;
        } else if (impl && Is(e, ";")) {
            // `- (void)f; {` (an old style): a declaration in an implementation.
        }
        SetRange(&d, start, end);
        Add(std::move(d));
        return Is(end, "{") || Is(end, ";") || Is(end, "}") ? end + 1 : end;
    }

    // A C declaration or definition at k (top level or in an @interface): a typedef, struct/enum, function,
    // or variables. Returns the index after it.
    int ParseCDecl(int k, int limit, const std::string &container) {
        const int n = std::min(limit, s_.n());
        const Token &first = T(k);
        // A bare macro alone on its line (NS_ASSUME_NONNULL_BEGIN, a project's EXPORT_BEGIN).
        if (first.kind == TK::Ident && IsAllCapsMacro(first.text) && (k + 1 >= n || T(k + 1).line > first.line) &&
            (k == 0 || T(k - 1).line < first.line)) {
            return k + 1;
        }
        // The extent: to `;`, or through a function body.
        int e = k;
        bool saw_paren = false, saw_assign = false;
        int body = -1;
        while (e < n) {
            const Token &t = T(e);
            if (t.kind == TK::AtWord && e > k) break;
            if (t.text == ";") break;
            if (t.text == "=") saw_assign = true;
            if (t.text == "(") saw_paren = true;
            if (t.text == "{") {
                const int m = s_.Match(e);
                if (saw_paren && !saw_assign && !Is(k, "typedef") && !Is(k, "struct") && !Is(k, "enum") &&
                    !Is(k, "union")) {
                    body = e;
                    e = m > e ? m : n - 1;
                    break;
                }
                e = m > e ? m + 1 : e + 1;
                continue;
            }
            const int m = s_.Match(e);
            e = m > e && (t.text == "(" || t.text == "[") ? m + 1 : e + 1;
        }
        const int stop = std::min(e, n);
        const std::string doc = s_.DocAbove(k);
        if (Is(k, "typedef")) {
            ParseTypedef(k, stop, doc);
        } else if ((Is(k, "enum") || Is(k, "struct") || Is(k, "union")) && IsIdent(k + 1) && Is(k + 2, "{")) {
            Decl d;
            d.kind = Is(k, "enum") ? DK::Enum : DK::Struct;
            d.name = T(k + 1).text;
            d.doc = doc;
            d.signature = s_.Text(k, k + 2);
            SetName(&d, k + 1);
            SetRange(&d, k, stop);
            const int m = s_.Match(k + 2);
            Add(d);
            if (m > k + 2) Members(d.kind, d.name, k + 3, m);
        } else {
            ParseFunctionOrVariables(k, stop, body, doc, container);
        }
        return stop < n && (Is(stop, ";") || Is(stop, "}")) ? stop + 1 : stop;
    }

    // Enum constants or struct fields in (a, b).
    void Members(DK kind, const std::string &owner, int a, int b) {
        if (kind == DK::Enum) {
            int k = a;
            while (k < b) {
                if (IsIdent(k)) {
                    Decl d;
                    d.kind = DK::EnumConst;
                    d.name = T(k).text;
                    d.container = owner;
                    d.type = owner;
                    d.doc = s_.DocAbove(k);
                    int e = k;
                    while (e < b && !Is(e, ",")) {
                        const int m = s_.Match(e);
                        e = m > e ? m + 1 : e + 1;
                    }
                    d.signature = s_.Text(k, StripAttributes(k, e));
                    if (d.doc.empty()) d.doc = s_.DocAfter(e < b ? e : e - 1);
                    d.depth = 1;
                    SetName(&d, k);
                    SetRange(&d, k, e - 1);
                    Add(std::move(d));
                    k = e + 1;
                    continue;
                }
                k++;
            }
            return;
        }
        int k = a;
        while (k < b) {
            const int e = SkipTo(k, ";", b);
            int name = -1;
            for (int q = k; q < e; q++) {
                if (Is(q, "[") || Is(q, ":")) break;
                if (Is(q, "{")) {
                    const int m = s_.Match(q);
                    if (m > q) q = m;
                    continue;
                }
                if (IsIdent(q) && !IsQualifier(T(q).text)) name = q;
            }
            if (name > k) {
                Decl d;
                d.kind = DK::Field;
                d.name = T(name).text;
                d.container = owner;
                d.type = s_.Text(k, name);
                d.signature = s_.Text(k, e);
                d.doc = s_.DocAbove(k);
                if (d.doc.empty()) d.doc = s_.DocAfter(e);
                d.depth = 1;
                SetName(&d, name);
                SetRange(&d, k, e);
                Add(std::move(d));
            }
            k = e + 1;
        }
    }

    void ParseTypedef(int k, int e, const std::string &doc) {
        static const std::unordered_set<std::string> kEnumMacros = {
            "NS_ENUM", "NS_OPTIONS", "NS_CLOSED_ENUM", "NS_ERROR_ENUM", "CF_ENUM", "CF_OPTIONS", "CF_CLOSED_ENUM"};
        Decl d;
        d.doc = doc;
        if (IsIdent(k + 1) && kEnumMacros.count(T(k + 1).text) && Is(k + 2, "(")) {
            const int m = s_.Match(k + 2);
            int name = -1;
            for (int q = k + 3; q < m; q++) {
                if (Is(q, ",") && IsIdent(q + 1)) name = q + 1;
            }
            if (name < 0) return;
            d.kind = DK::Enum;
            d.name = T(name).text;
            d.type = s_.Text(k + 3, name - 1);
            d.signature = s_.Text(k, m + 1);
            SetName(&d, name);
            SetRange(&d, k, e);
            Add(d);
            if (Is(m + 1, "{")) {
                const int b = s_.Match(m + 1);
                if (b > m + 1) Members(DK::Enum, d.name, m + 2, b);
            }
            return;
        }
        if ((Is(k + 1, "enum") || Is(k + 1, "struct") || Is(k + 1, "union"))) {
            int open = k + 2;
            if (IsIdent(open)) open++;
            if (Is(open, ":")) {  // enum Name : Type {
                while (open < e && !Is(open, "{")) open++;
            }
            int after = open;
            if (Is(open, "{")) {
                const int m = s_.Match(open);
                after = m > open ? m + 1 : open + 1;
            }
            int name = -1;
            for (int q = after; q < e; q++) {
                if (IsIdent(q) && !IsQualifier(T(q).text)) {
                    name = q;
                    break;
                }
            }
            if (name < 0 && IsIdent(k + 2)) name = k + 2;
            if (name < 0) return;
            d.kind = Is(k + 1, "enum") ? DK::Enum : DK::Struct;
            d.name = T(name).text;
            d.signature = Is(open, "{") ? s_.Text(k, open) + " { ... } " + T(name).text : s_.Text(k, e);
            SetName(&d, name);
            SetRange(&d, k, e);
            Add(d);
            if (Is(open, "{")) {
                const int m = s_.Match(open);
                if (m > open) Members(d.kind, d.name, open + 1, m);
            }
            return;
        }
        // A block or function pointer type: `typedef void (^Callback)(int);`, else the last name.
        int name = -1;
        for (int q = k + 1; q + 2 < e; q++) {
            if (Is(q, "(") && (Is(q + 1, "^") || Is(q + 1, "*")) && IsIdent(q + 2)) {
                name = q + 2;
                break;
            }
        }
        if (name < 0) {
            const int stop = StripAttributes(k + 1, e);
            for (int q = stop - 1; q > k; q--) {
                if (IsIdent(q) && !IsQualifier(T(q).text)) {
                    name = q;
                    break;
                }
            }
        }
        if (name < 0) return;
        d.kind = DK::Typedef;
        d.name = T(name).text;
        d.type = s_.Text(k + 1, name);
        d.signature = s_.Text(k, e);
        SetName(&d, name);
        SetRange(&d, k, e);
        Add(std::move(d));
    }

    void ParseFunctionOrVariables(int k, int e, int body, const std::string &doc, const std::string &container) {
        // A function: the first `(` at depth 0 right after a name that follows a type.
        int paren = -1;
        for (int q = k; q < e && q < s_.n(); q++) {
            if (Is(q, "(")) {
                paren = q;
                break;
            }
            if (Is(q, "=") || Is(q, "[") || Is(q, "{")) break;
        }
        if (paren > k + 0 && IsIdent(paren - 1) && paren - 1 > k && !IsReserved(T(paren - 1).text) &&
            !Is(paren - 2, "^")) {
            const int name = paren - 1;
            // A macro call standing alone (`FOO(x);`) has no type before it.
            bool type_before = false;
            for (int q = k; q < name; q++) {
                if (T(q).kind == TK::Ident || Is(q, "*")) type_before = true;
            }
            if (!type_before) return;
            const int close = s_.Match(paren);
            if (close < 0) return;
            Decl d;
            d.kind = DK::Function;
            d.name = T(name).text;
            d.doc = doc;
            d.definition = body >= 0;
            std::string ret;
            for (int q = k; q < name; q++) {
                const std::string &w = T(q).text;
                if (w == "static" || w == "extern" || w == "inline" || w == "__inline" || w == "__inline__" ||
                    StartsWith(w, "FOUNDATION_EXPORT") || w == "GS_EXPORT") {
                    continue;
                }
                if (!ret.empty() && (IsIdentChar(static_cast<unsigned char>(ret.back())) || ret.back() == '*') &&
                    !(w == "*" && ret.back() == '*')) {
                    ret += ' ';
                }
                ret += w;
            }
            d.type = ret;
            // Parameters.
            int a = paren + 1;
            while (a < close) {
                int b = a;
                while (b < close && !Is(b, ",")) {
                    const int m = s_.Match(b);
                    b = m > b ? m + 1 : b + 1;
                }
                if (Is(a, "...")) {
                    d.variadic = true;
                } else if (b > a && !(b == a + 1 && Is(a, "void"))) {
                    Param p;
                    int pname = -1;
                    for (int q = a; q < b; q++) {
                        if (Is(q, "(") && (Is(q + 1, "^") || Is(q + 1, "*")) && IsIdent(q + 2)) {
                            pname = q + 2;
                            break;
                        }
                    }
                    if (pname < 0 && b - 1 > a && IsIdent(b - 1) && !IsQualifier(T(b - 1).text)) pname = b - 1;
                    p.name = pname >= 0 ? T(pname).text : "";
                    p.type = pname >= 0 && !Is(pname - 1, "^") && !Is(pname - 1, "*") ? s_.Text(a, pname)
                                                                                      : s_.Text(a, b);
                    if (pname >= 0 && (Is(pname - 1, "^") || (Is(pname - 1, "*") && Is(pname - 2, "(")))) {
                        p.type = s_.Text(a, b);
                    }
                    d.params.push_back(p);
                    if (want_locals_ && body >= 0 && pname >= 0) {
                        Local l;
                        l.name = p.name;
                        l.type = p.type;
                        l.decl_tok = pname;
                        l.scope_end = s_.Match(body);
                        l.line = T(pname).line;
                        l.col = T(pname).col;
                        locals.push_back(l);
                    }
                }
                a = b + 1;
            }
            int sig_end = close + 1;
            d.signature = s_.Text(k, sig_end);
            SetName(&d, name);
            SetRange(&d, k, body >= 0 ? s_.Match(body) : e);
            d.depth = container.empty() ? 0 : 1;
            Add(std::move(d));
            if (want_locals_ && body >= 0) CollectLocals(body, s_.Match(body));
            return;
        }
        if (body >= 0) return;
        // Variables: `extern NSString *const DMVersion;`, `static int counter = 0, other;`.
        int a = k;
        const std::string sig_all = s_.Text(k, e);
        std::string base;
        bool first = true;
        while (a < e) {
            int b = a;
            while (b < e && !Is(b, ",")) {
                const int m = s_.Match(b);
                b = m > b ? m + 1 : b + 1;
            }
            int stop = b;
            for (int q = a; q < b; q++) {
                if (Is(q, "=") || Is(q, "[")) {
                    stop = q;
                    break;
                }
            }
            stop = StripAttributes(a, stop);
            int name = -1;
            for (int q = stop - 1; q >= a; q--) {
                if (IsIdent(q) && !IsQualifier(T(q).text)) {
                    name = q;
                    break;
                }
            }
            if (name < 0 || (first && name == a)) return;  // a lone word: not a declaration
            if (IsReserved(T(name).text) || T(name).text == "return") return;
            if (first) base = s_.Text(a, name);
            Decl d;
            d.kind = DK::Variable;
            d.name = T(name).text;
            d.type = first ? base : BaseName(base) + " " + s_.Text(a, name);
            d.doc = doc;
            d.signature = sig_all;
            d.container = container.empty() ? "" : "";
            SetName(&d, name);
            SetRange(&d, k, e);
            Add(std::move(d));
            first = false;
            a = b + 1;
        }
    }

    // The locals declared in the body (open, close): declarations, for-loop variables, block and
    // @catch parameters.
    void CollectLocals(int open, int close) {
        std::vector<int> stack;
        stack.push_back(open);
        auto scope_of = [&](int /*at*/) -> int {
            for (size_t s = stack.size(); s-- > 0;) {
                const int o = stack[s];
                if (Is(o, "{")) return s_.Match(o) > o ? s_.Match(o) : close;
                // `for (int i = ...)`, `^(id obj)`, `@catch (E *e)`: the statement or block after the parens.
                const int m = s_.Match(o);
                if (m > o && (Is(o - 1, "for") || Is(o - 1, "^") || Is(o - 1, "@catch") || Is(o - 1, "while"))) {
                    int after = m + 1;
                    if (IsIdent(after) && Is(o - 1, "^")) after++;
                    if (Is(after, "{")) return s_.Match(after) > after ? s_.Match(after) : close;
                    return SkipTo(after, ";", close);
                }
            }
            return close;
        };
        static const std::unordered_set<std::string> kTypeWords = {
            "int", "char", "short", "long", "float", "double", "unsigned", "signed", "void", "_Bool", "bool",
            "id", "__auto_type", "instancetype", "Class", "SEL", "BOOL", "IMP", "size_t", "struct", "enum"};
        for (int j = open + 1; j < close; j++) {
            const Token &t = T(j);
            if (t.kind == TK::Punct && (t.text == "{" || t.text == "(" || t.text == "[")) {
                stack.push_back(j);
                continue;
            }
            if (t.kind == TK::Punct && (t.text == "}" || t.text == ")" || t.text == "]")) {
                if (stack.size() > 1) stack.pop_back();
                continue;
            }
            if (t.kind != TK::Ident) continue;
            // The token before a declaration's type.
            const int prev = j - 1;
            const bool at_start = Is(prev, "{") || Is(prev, ";") || Is(prev, "}") || Is(prev, "(") || Is(prev, ",") ||
                                  (IsIdent(prev) && IsQualifier(T(prev).text) && T(prev).text != "in") ||
                                  Is(prev, ")") ;
            if (!at_start) continue;
            if (IsQualifier(t.text)) continue;
            if (IsReserved(t.text) && !kTypeWords.count(t.text)) continue;
            if (Is(prev, ",") || Is(prev, "(")) {
                // Only a parameter list (block, @catch) or a for-loop header declares there.
                const int o = stack.back();
                if (!(Is(o, "(") && (Is(o - 1, "^") || Is(o - 1, "@catch") || Is(o - 1, "for")))) continue;
                if (Is(prev, ",") && Is(o - 1, "for")) continue;
            }
            if (Is(prev, ")")) {
                // `^(...) {` is handled by `{`; a cast `(T)x` is no declaration.
                continue;
            }
            // type [<...>] {* qualifiers} name terminator
            int q = j + 1;
            if (t.text == "struct" || t.text == "enum") {
                if (!IsIdent(q)) continue;
                q++;
            }
            while (IsIdent(q) && (T(q).text == "int" || T(q).text == "long" || T(q).text == "short" ||
                                  T(q).text == "char" || T(q).text == "double")) {
                q++;  // unsigned long long, long double
            }
            if (Is(q, "<")) {
                int depth = 0;
                int r = q;
                for (; r < close; r++) {
                    if (Is(r, "<")) depth++;
                    if (Is(r, ">")) {
                        if (--depth == 0) break;
                    }
                    if (Is(r, ">>")) {
                        depth -= 2;
                        if (depth <= 0) break;
                    }
                    if (Is(r, ";") || Is(r, "{") || Is(r, "=")) break;
                }
                if (!(Is(r, ">") || Is(r, ">>"))) continue;
                q = r + 1;
            }
            while (Is(q, "*") || (IsIdent(q) && IsQualifier(T(q).text))) q++;
            if (!IsIdent(q) || IsReserved(T(q).text)) continue;
            const int name = q;
            const int o = stack.back();
            const bool in_params = Is(o, "(") && (Is(o - 1, "^") || Is(o - 1, "@catch"));
            const bool ok = Is(name + 1, "=") || Is(name + 1, ";") || Is(name + 1, "[") || Is(name + 1, "in") ||
                            (Is(name + 1, ",") && !Is(o, "[")) || (Is(name + 1, ")") && in_params);
            if (!ok) continue;
            // `x * y;`: an expression, when the "type" is a known local.
            Local l;
            l.name = T(name).text;
            l.type = s_.Text(j, name);
            l.decl_tok = name;
            l.scope_end = scope_of(name);
            l.line = T(name).line;
            l.col = T(name).col;
            if (Is(name + 1, "=")) l.init_tok = name + 2;
            locals.push_back(l);
            // More declarators: `int a = 1, b;`
            if (!in_params && !(Is(o, "(") && Is(o - 1, "for") && Is(name + 1, "in"))) {
                int r = name + 1;
                while (r < close && !Is(r, ";")) {
                    if (Is(r, ",")) {
                        int s = r + 1;
                        while (Is(s, "*")) s++;
                        if (IsIdent(s) && (Is(s + 1, "=") || Is(s + 1, ",") || Is(s + 1, ";") || Is(s + 1, "["))) {
                            Local l2;
                            l2.name = T(s).text;
                            l2.type = BaseName(l.type) + (s > r + 1 ? " *" : "");
                            l2.decl_tok = s;
                            l2.scope_end = l.scope_end;
                            l2.line = T(s).line;
                            l2.col = T(s).col;
                            if (Is(s + 1, "=")) l2.init_tok = s + 2;
                            locals.push_back(l2);
                        }
                    }
                    const int m = s_.Match(r);
                    r = m > r && (Is(r, "(") || Is(r, "[") || Is(r, "{")) ? m + 1 : r + 1;
                }
            }
            j = name;
        }
    }
};

// --- Doc comments -----------------------------------------------------------------------------

// A Doxygen/HeaderDoc comment as Markdown: its text, @code/@endcode blocks as code, @brief's text,
// and the @param / @return / @throws / @see / @note tags (with their continuation lines) as lists.
std::string RenderDoc(const std::string &raw) {
    if (Trim(raw).empty()) return "";
    std::string body, params, returns, throws, see, other;
    std::string *cur = nullptr;  // the tag a continuation line extends
    bool in_code = false;
    for (const std::string &l : SplitLines(raw)) {
        const std::string t = Trim(l);
        if (in_code) {
            if (t == "@endcode" || t == "\\endcode" || t == "```") {
                body += "```\n";
                in_code = false;
            } else {
                body += l + "\n";
            }
            continue;
        }
        if (t == "@code" || t == "\\code" || StartsWith(t, "@code{") || StartsWith(t, "```")) {
            body += "\n```\n";
            in_code = true;
            cur = nullptr;
            continue;
        }
        if ((StartsWith(t, "@") || StartsWith(t, "\\")) && t.size() > 1 && std::isalpha(static_cast<unsigned char>(t[1]))) {
            size_t sp = t.find_first_of(" \t");
            const std::string tag = t.substr(1, sp == std::string::npos ? std::string::npos : sp - 1);
            const std::string rest = sp == std::string::npos ? "" : Trim(t.substr(sp + 1));
            if (tag == "param" || tag == "throws" || tag == "exception" || tag == "throw") {
                std::string r = rest;
                if (StartsWith(r, "[")) {  // @param[in] name
                    const size_t c = r.find(']');
                    r = c == std::string::npos ? r : Trim(r.substr(c + 1));
                }
                const size_t sp2 = r.find_first_of(" \t");
                const std::string name = sp2 == std::string::npos ? r : r.substr(0, sp2);
                const std::string text = sp2 == std::string::npos ? "" : Trim(r.substr(sp2 + 1));
                std::string &list = tag == "param" ? params : throws;
                list += "- `" + name + "`" + (text.empty() ? "" : " — " + text) + "\n";
                cur = &list;
            } else if (tag == "return" || tag == "returns" || tag == "result") {
                returns += rest;
                cur = &returns;
            } else if (tag == "see" || tag == "sa") {
                see += "- `" + rest + "`\n";
                cur = nullptr;
            } else if (tag == "brief" || tag == "abstract" || tag == "discussion" || tag == "details") {
                body += rest + "\n";
                cur = nullptr;
            } else {
                other += "**@" + tag + "** " + rest + "\n";
                cur = &other;
            }
            continue;
        }
        if (cur && !t.empty()) {
            if (cur == &returns) {
                returns += " " + t;
            } else if (!cur->empty() && cur->back() == '\n') {
                cur->back() = ' ';
                *cur += t + "\n";
            }
            continue;
        }
        cur = nullptr;
        body += t.empty() ? "\n" : l + "\n";
    }
    if (in_code) body += "```\n";
    std::string out = body;
    if (!params.empty()) out += "\n**Parameters**\n\n" + params;
    if (!returns.empty()) out += "\n**Returns** " + Collapse(returns) + "\n";
    if (!throws.empty()) out += "\n**Throws**\n\n" + throws;
    if (!see.empty()) out += "\n**See also**\n\n" + see;
    if (!other.empty()) out += "\n" + other;
    // Runs of blank lines collapsed; no blank lines at the ends.
    std::string tidy;
    int blank = 0;
    for (const std::string &l : SplitLines(out)) {
        if (Trim(l).empty()) {
            if (++blank > 1 || tidy.empty()) continue;
        } else {
            blank = 0;
        }
        tidy += l + "\n";
    }
    while (!tidy.empty() && (tidy.back() == '\n' || tidy.back() == ' ')) tidy.pop_back();
    return tidy;
}

// The first sentence of the doc's first paragraph.
std::string FirstSentence(const std::string &raw) {
    std::string para;
    for (const std::string &line : SplitLines(raw)) {
        std::string t = Trim(line);
        if (StartsWith(t, "@brief ") || StartsWith(t, "\\brief ")) t = Trim(t.substr(7));
        if (t.empty()) {
            if (!para.empty()) break;
            continue;
        }
        if (StartsWith(t, "@") || StartsWith(t, "\\") || StartsWith(t, "```")) break;
        if (!para.empty()) para += ' ';
        para += t;
    }
    for (size_t i = 0; i + 1 < para.size(); i++) {
        if (para[i] == '.' && para[i + 1] == ' ') return para.substr(0, i + 1);
    }
    return para;
}

// --- The built-in Foundation vocabulary ---------------------------------------------------------

// What completion and hover know of Foundation and the C library without reading the system's
// headers (GNUstep's are spread over a store path and lean on macros a token walk cannot see):
// the classes, protocols, functions and types programs use most, in the same syntax as a project's
// headers, read by the same walk.
const char *const kFoundation = R"objc(
/// The C type of Objective-C booleans: `YES` or `NO`.
typedef signed char BOOL;
/// A signed integer as wide as a pointer.
typedef long NSInteger;
/// An unsigned integer as wide as a pointer.
typedef unsigned long NSUInteger;
/// A floating-point value as wide as a pointer.
typedef double CGFloat;
/// An interval: a start location and a length.
typedef struct _NSRange { NSUInteger location; NSUInteger length; } NSRange;
/// The time in seconds.
typedef double NSTimeInterval;
/// The result of a comparison.
typedef NS_ENUM(NSInteger, NSComparisonResult) { NSOrderedAscending = -1, NSOrderedSame, NSOrderedDescending };
/// Options of a string comparison or search.
typedef NS_OPTIONS(NSUInteger, NSStringCompareOptions) { NSCaseInsensitiveSearch = 1, NSLiteralSearch = 2, NSBackwardsSearch = 4, NSAnchoredSearch = 8, NSNumericSearch = 64 };
/// A string encoding.
typedef NS_ENUM(NSUInteger, NSStringEncoding) { NSASCIIStringEncoding = 1, NSUTF8StringEncoding = 4, NSISOLatin1StringEncoding = 5, NSUTF16StringEncoding = 10 };
/// The value `NSNotFound`: no index was found.
static const NSInteger NSNotFound = 0x7fffffffffffffffL;

/// Logs a message to the console (stderr), with a timestamp and the process name.
/// @param format A format string: printf's directives plus `%@` for an object's description.
void NSLog(NSString *format, ...);
/// A range with the location and length.
NSRange NSMakeRange(NSUInteger location, NSUInteger length);
/// The name of a class.
NSString *NSStringFromClass(Class aClass);
/// The class with a name, or nil.
Class NSClassFromString(NSString *aClassName);
/// The name of a selector.
NSString *NSStringFromSelector(SEL aSelector);
/// The selector with a name.
SEL NSSelectorFromString(NSString *aSelectorName);
/// A range as a string, `{location, length}`.
NSString *NSStringFromRange(NSRange range);
/// The largest location in the range plus one.
NSUInteger NSMaxRange(NSRange range);

/// Writes formatted output to stdout.
int printf(const char *format, ...);
/// Writes formatted output to a stream.
int fprintf(FILE *stream, const char *format, ...);
/// Writes formatted output to a buffer of `size` bytes.
int snprintf(char *str, size_t size, const char *format, ...);
/// Writes a string and a newline to stdout.
int puts(const char *s);
/// Allocates `size` bytes.
void *malloc(size_t size);
/// Allocates `count` zeroed elements of `size` bytes.
void *calloc(size_t count, size_t size);
/// Frees memory malloc allocated.
void free(void *ptr);
/// The length of a C string.
size_t strlen(const char *s);
/// Compares two C strings.
int strcmp(const char *a, const char *b);
/// Ends the process with a status.
void exit(int status);

/// The root protocol: what every object answers.
@protocol NSObject
/// Whether the receiver and an object are equal.
- (BOOL)isEqual:(id)object;
/// A hash code for the receiver.
@property (readonly) NSUInteger hash;
/// The receiver's class.
- (Class)class;
/// The receiver's superclass.
@property (readonly) Class superclass;
/// Whether the receiver is an instance of a class or of a subclass.
- (BOOL)isKindOfClass:(Class)aClass;
/// Whether the receiver is an instance of exactly a class.
- (BOOL)isMemberOfClass:(Class)aClass;
/// Whether the receiver implements or inherits a method.
- (BOOL)respondsToSelector:(SEL)aSelector;
/// Whether the receiver conforms to a protocol.
- (BOOL)conformsToProtocol:(Protocol *)aProtocol;
/// Sends a message to the receiver.
- (id)performSelector:(SEL)aSelector;
/// Sends a message with an argument to the receiver.
- (id)performSelector:(SEL)aSelector withObject:(id)object;
/// A string that describes the receiver (what `%@` prints).
@property (readonly, copy) NSString *description;
/// A string that describes the receiver in the debugger.
@property (readonly, copy) NSString *debugDescription;
@end

/// The root class of most Objective-C class hierarchies.
@interface NSObject <NSObject>
/// A new instance of the receiving class, uninitialized.
+ (instancetype)alloc;
/// A new instance: `[[Class alloc] init]`.
+ (instancetype)new;
/// The class object.
+ (Class)class;
/// The superclass of the receiving class.
+ (Class)superclass;
/// Whether the receiving class is a subclass of a class.
+ (BOOL)isSubclassOfClass:(Class)aClass;
/// Whether instances of the receiving class respond to a selector.
+ (BOOL)instancesRespondToSelector:(SEL)aSelector;
/// A string that describes the receiving class.
+ (NSString *)description;
/// Initializes a newly allocated object.
- (instancetype)init;
/// A copy of the receiver (NSCopying).
- (id)copy;
/// A mutable copy of the receiver (NSMutableCopying).
- (id)mutableCopy;
@end

/// Objects that can be copied.
@protocol NSCopying
- (id)copyWithZone:(NSZone *)zone;
@end

/// Collections that `for (x in collection)` can enumerate.
@protocol NSFastEnumeration
@end

/// An immutable Unicode string.
@interface NSString : NSObject <NSCopying>
/// A string made by a format: printf's directives plus `%@`.
+ (instancetype)stringWithFormat:(NSString *)format, ...;
/// A string copied from a NUL-terminated UTF-8 C string.
+ (instancetype)stringWithUTF8String:(const char *)nullTerminatedCString;
/// A string with the characters of another string.
+ (instancetype)stringWithString:(NSString *)string;
/// The contents of a file, read with an encoding.
+ (instancetype)stringWithContentsOfFile:(NSString *)path encoding:(NSStringEncoding)enc error:(NSError **)error;
/// An empty string.
+ (instancetype)string;
/// Initializes a string made by a format.
- (instancetype)initWithFormat:(NSString *)format, ...;
/// Initializes a string made by a format and a va_list.
- (instancetype)initWithFormat:(NSString *)format arguments:(va_list)argList;
/// Initializes a string from a NUL-terminated UTF-8 C string.
- (instancetype)initWithUTF8String:(const char *)nullTerminatedCString;
/// Initializes a string from bytes in an encoding.
- (instancetype)initWithData:(NSData *)data encoding:(NSStringEncoding)encoding;
/// The number of UTF-16 code units.
@property (readonly) NSUInteger length;
/// A NUL-terminated UTF-8 C string; valid while the string is.
@property (readonly) const char *UTF8String;
/// The string's value as a double.
@property (readonly) double doubleValue;
/// The string's value as an int.
@property (readonly) int intValue;
/// The string's value as an NSInteger.
@property (readonly) NSInteger integerValue;
/// The string's value as a BOOL.
@property (readonly) BOOL boolValue;
/// The string in lower case.
@property (readonly, copy) NSString *lowercaseString;
/// The string in upper case.
@property (readonly, copy) NSString *uppercaseString;
/// The UTF-16 code unit at an index.
- (unichar)characterAtIndex:(NSUInteger)index;
/// A string with another appended.
- (NSString *)stringByAppendingString:(NSString *)aString;
/// A string with a formatted string appended.
- (NSString *)stringByAppendingFormat:(NSString *)format, ...;
/// A string with every occurrence of a target replaced.
- (NSString *)stringByReplacingOccurrencesOfString:(NSString *)target withString:(NSString *)replacement;
/// A string with the characters in a set removed from both ends.
- (NSString *)stringByTrimmingCharactersInSet:(NSCharacterSet *)set;
/// The characters from an index to the end.
- (NSString *)substringFromIndex:(NSUInteger)from;
/// The characters up to an index.
- (NSString *)substringToIndex:(NSUInteger)to;
/// The characters in a range.
- (NSString *)substringWithRange:(NSRange)range;
/// The substrings between occurrences of a separator.
- (NSArray<NSString *> *)componentsSeparatedByString:(NSString *)separator;
/// Whether the string equals another, by their characters.
- (BOOL)isEqualToString:(NSString *)aString;
/// Whether the string starts with a prefix.
- (BOOL)hasPrefix:(NSString *)str;
/// Whether the string ends with a suffix.
- (BOOL)hasSuffix:(NSString *)str;
/// Whether the string contains another.
- (BOOL)containsString:(NSString *)str;
/// The range of the first occurrence of a string; location NSNotFound if none.
- (NSRange)rangeOfString:(NSString *)searchString;
/// Compares with another string.
- (NSComparisonResult)compare:(NSString *)string;
/// The string's bytes in an encoding.
- (NSData *)dataUsingEncoding:(NSStringEncoding)encoding;
/// Writes the string to a file.
- (BOOL)writeToFile:(NSString *)path atomically:(BOOL)useAuxiliaryFile encoding:(NSStringEncoding)enc error:(NSError **)error;
@end

/// A string that can be changed.
@interface NSMutableString : NSString
/// An empty mutable string with room for a number of characters.
+ (instancetype)stringWithCapacity:(NSUInteger)capacity;
/// Appends a string.
- (void)appendString:(NSString *)aString;
/// Appends a formatted string.
- (void)appendFormat:(NSString *)format, ...;
/// Inserts a string at an index.
- (void)insertString:(NSString *)aString atIndex:(NSUInteger)loc;
/// Removes the characters in a range.
- (void)deleteCharactersInRange:(NSRange)range;
/// Replaces the whole contents.
- (void)setString:(NSString *)aString;
@end

/// A set of Unicode characters, for searching and trimming strings.
@interface NSCharacterSet : NSObject
/// Spaces, tabs and newlines.
+ (NSCharacterSet *)whitespaceAndNewlineCharacterSet;
/// Spaces and tabs.
+ (NSCharacterSet *)whitespaceCharacterSet;
/// Decimal digits.
+ (NSCharacterSet *)decimalDigitCharacterSet;
@end

/// An immutable ordered collection of objects (`@[a, b]`).
@interface NSArray<ObjectType> : NSObject <NSCopying, NSFastEnumeration>
/// An empty array.
+ (instancetype)array;
/// An array of one object.
+ (instancetype)arrayWithObject:(ObjectType)anObject;
/// An array of the objects, nil-terminated.
+ (instancetype)arrayWithObjects:(ObjectType)firstObj, ...;
/// An array with the objects of another.
+ (instancetype)arrayWithArray:(NSArray<ObjectType> *)array;
/// The number of objects.
@property (readonly) NSUInteger count;
/// The first object, or nil when empty.
@property (readonly) ObjectType firstObject;
/// The last object, or nil when empty.
@property (readonly) ObjectType lastObject;
/// The object at an index (`array[i]`); raises NSRangeException past the end.
- (ObjectType)objectAtIndex:(NSUInteger)index;
/// The lowest index of an object equal to one; NSNotFound if none.
- (NSUInteger)indexOfObject:(ObjectType)anObject;
/// Whether the array contains an object equal to one.
- (BOOL)containsObject:(ObjectType)anObject;
/// A new array with an object appended.
- (NSArray<ObjectType> *)arrayByAddingObject:(ObjectType)anObject;
/// A new array with the objects of another appended.
- (NSArray<ObjectType> *)arrayByAddingObjectsFromArray:(NSArray<ObjectType> *)otherArray;
/// The objects' descriptions joined by a separator.
- (NSString *)componentsJoinedByString:(NSString *)separator;
/// The objects in a range.
- (NSArray<ObjectType> *)subarrayWithRange:(NSRange)range;
/// The objects sorted by a comparator.
- (NSArray<ObjectType> *)sortedArrayUsingComparator:(NSComparator)cmptr;
/// The objects sorted by a selector each answers.
- (NSArray<ObjectType> *)sortedArrayUsingSelector:(SEL)comparator;
/// Calls a block with each object and its index.
- (void)enumerateObjectsUsingBlock:(void (^)(ObjectType obj, NSUInteger idx, BOOL *stop))block;
@end

/// An ordered collection of objects that can be changed.
@interface NSMutableArray<ObjectType> : NSArray<ObjectType>
/// An empty mutable array with room for a number of objects.
+ (instancetype)arrayWithCapacity:(NSUInteger)numItems;
/// Appends an object.
- (void)addObject:(ObjectType)anObject;
/// Appends the objects of another array.
- (void)addObjectsFromArray:(NSArray<ObjectType> *)otherArray;
/// Inserts an object at an index.
- (void)insertObject:(ObjectType)anObject atIndex:(NSUInteger)index;
/// Removes the object at an index.
- (void)removeObjectAtIndex:(NSUInteger)index;
/// Removes every object equal to one.
- (void)removeObject:(ObjectType)anObject;
/// Removes the last object.
- (void)removeLastObject;
/// Removes every object.
- (void)removeAllObjects;
/// Replaces the object at an index.
- (void)replaceObjectAtIndex:(NSUInteger)index withObject:(ObjectType)anObject;
/// Sorts the array in place by a comparator.
- (void)sortUsingComparator:(NSComparator)cmptr;
@end

/// An immutable collection of key-value pairs (`@{key: value}`).
@interface NSDictionary<KeyType, ObjectType> : NSObject <NSCopying, NSFastEnumeration>
/// An empty dictionary.
+ (instancetype)dictionary;
/// A dictionary of the objects and their keys.
+ (instancetype)dictionaryWithObjects:(NSArray<ObjectType> *)objects forKeys:(NSArray<KeyType> *)keys;
/// The number of entries.
@property (readonly) NSUInteger count;
/// The keys, in no particular order.
@property (readonly, copy) NSArray<KeyType> *allKeys;
/// The values, in no particular order.
@property (readonly, copy) NSArray<ObjectType> *allValues;
/// The value of a key (`dict[key]`), or nil.
- (ObjectType)objectForKey:(KeyType)aKey;
/// Calls a block with each key and value.
- (void)enumerateKeysAndObjectsUsingBlock:(void (^)(KeyType key, ObjectType obj, BOOL *stop))block;
@end

/// A collection of key-value pairs that can be changed.
@interface NSMutableDictionary<KeyType, ObjectType> : NSDictionary<KeyType, ObjectType>
/// An empty mutable dictionary with room for a number of entries.
+ (instancetype)dictionaryWithCapacity:(NSUInteger)numItems;
/// Sets the value of a key (`dict[key] = value`).
- (void)setObject:(ObjectType)anObject forKey:(KeyType)aKey;
/// Removes a key and its value.
- (void)removeObjectForKey:(KeyType)aKey;
/// Removes every entry.
- (void)removeAllObjects;
@end

/// An unordered collection of distinct objects.
@interface NSSet<ObjectType> : NSObject <NSCopying, NSFastEnumeration>
/// A set of the objects of an array.
+ (instancetype)setWithArray:(NSArray<ObjectType> *)array;
/// The number of objects.
@property (readonly) NSUInteger count;
/// The objects, in no particular order.
@property (readonly, copy) NSArray<ObjectType> *allObjects;
/// Whether the set contains an object equal to one.
- (BOOL)containsObject:(ObjectType)anObject;
@end

/// A set that can be changed.
@interface NSMutableSet<ObjectType> : NSSet<ObjectType>
/// Adds an object.
- (void)addObject:(ObjectType)object;
/// Removes an object.
- (void)removeObject:(ObjectType)object;
@end

/// An object holding a C scalar (`@42`, `@3.5`, `@YES`, `@(x)`).
@interface NSNumber : NSObject <NSCopying>
/// A number holding a double.
+ (NSNumber *)numberWithDouble:(double)value;
/// A number holding an int.
+ (NSNumber *)numberWithInt:(int)value;
/// A number holding an NSInteger.
+ (NSNumber *)numberWithInteger:(NSInteger)value;
/// A number holding an unsigned long.
+ (NSNumber *)numberWithUnsignedLong:(unsigned long)value;
/// A number holding a BOOL.
+ (NSNumber *)numberWithBool:(BOOL)value;
/// The value as a double.
@property (readonly) double doubleValue;
/// The value as a float.
@property (readonly) float floatValue;
/// The value as an int.
@property (readonly) int intValue;
/// The value as a long.
@property (readonly) long longValue;
/// The value as an NSInteger.
@property (readonly) NSInteger integerValue;
/// The value as an NSUInteger.
@property (readonly) NSUInteger unsignedIntegerValue;
/// The value as a BOOL.
@property (readonly) BOOL boolValue;
/// The value as a string.
@property (readonly, copy) NSString *stringValue;
/// Compares with another number.
- (NSComparisonResult)compare:(NSNumber *)otherNumber;
@end

/// The singleton that stands for nil in collections.
@interface NSNull : NSObject
/// The singleton.
+ (NSNull *)null;
@end

/// A buffer of bytes.
@interface NSData : NSObject <NSCopying>
/// The contents of a file.
+ (instancetype)dataWithContentsOfFile:(NSString *)path;
/// The number of bytes.
@property (readonly) NSUInteger length;
/// The bytes.
@property (readonly) const void *bytes;
@end

/// Information about an error: a domain, a code and a user-info dictionary.
@interface NSError : NSObject <NSCopying>
/// An error with a domain, a code and user info.
+ (instancetype)errorWithDomain:(NSString *)domain code:(NSInteger)code userInfo:(NSDictionary *)dict;
/// The error domain.
@property (readonly, copy) NSString *domain;
/// The error code.
@property (readonly) NSInteger code;
/// The user info.
@property (readonly, copy) NSDictionary *userInfo;
/// A localized description of the error.
@property (readonly, copy) NSString *localizedDescription;
@end

/// An exception: what `@throw` throws and `@catch` catches.
@interface NSException : NSObject <NSCopying>
/// An exception with a name, a reason and user info.
+ (NSException *)exceptionWithName:(NSString *)name reason:(NSString *)reason userInfo:(NSDictionary *)userInfo;
/// Raises an exception with a name and a formatted reason.
+ (void)raise:(NSString *)name format:(NSString *)format, ...;
/// The exception's name.
@property (readonly, copy) NSString *name;
/// The reason it was raised.
@property (readonly, copy) NSString *reason;
/// The user info.
@property (readonly, copy) NSDictionary *userInfo;
/// Raises the exception.
- (void)raise;
@end

/// A point in time.
@interface NSDate : NSObject <NSCopying>
/// The current date and time.
+ (instancetype)date;
/// The seconds since 1970-01-01 00:00:00 UTC.
@property (readonly) NSTimeInterval timeIntervalSince1970;
/// The seconds since another date.
- (NSTimeInterval)timeIntervalSinceDate:(NSDate *)anotherDate;
@end

/// The process: its arguments, environment and host.
@interface NSProcessInfo : NSObject
/// The process's info.
+ (NSProcessInfo *)processInfo;
/// The command-line arguments.
@property (readonly, copy) NSArray<NSString *> *arguments;
/// The environment variables.
@property (readonly, copy) NSDictionary<NSString *, NSString *> *environment;
@end

/// The file system.
@interface NSFileManager : NSObject
/// The shared file manager.
+ (NSFileManager *)defaultManager;
/// Whether a file or directory exists at a path.
- (BOOL)fileExistsAtPath:(NSString *)path;
/// The names in a directory.
- (NSArray<NSString *> *)contentsOfDirectoryAtPath:(NSString *)path error:(NSError **)error;
@end

/// A pool that releases the autoreleased objects when it is drained (`@autoreleasepool { }`).
@interface NSAutoreleasePool : NSObject
- (void)drain;
@end
)objc";

// --- The workspace index -----------------------------------------------------------------------

std::string Canonical(const std::string &path) {
    std::error_code ec;
    fs::path p = fs::absolute(path, ec);
    if (ec) return path;
    return p.lexically_normal().string();
}

std::string RealPath(const std::string &path) {
    std::error_code ec;
    const fs::path r = fs::canonical(path, ec);
    return ec ? path : r.string();
}

std::string ExtOf(const std::string &path) {
    std::string e = fs::path(path).extension().string();
    if (!e.empty() && e[0] == '.') e = e.substr(1);
    for (char &c : e) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return e;
}

std::shared_ptr<FileDecls> ExtractText(const std::string &text, const std::string &path) {
    auto fd = std::make_shared<FileDecls>();
    fd->path = path;
    Stream s;
    s.Build(text);
    Extractor ex(s, fd.get(), false);
    ex.Run();
    fd->BuildMaps();
    return fd;
}

const std::shared_ptr<FileDecls> &Foundation() {
    static const std::shared_ptr<FileDecls> fd = ExtractText(kFoundation, "");
    return fd;
}

std::map<std::string, std::shared_ptr<FileDecls>> &IndexFiles() {
    static std::map<std::string, std::shared_ptr<FileDecls>> files;
    return files;
}

// Headers read for #imports, by canonical path, with the file's modification time.
struct CachedHeader {
    std::shared_ptr<FileDecls> fd;
    fs::file_time_type mtime;
};
std::map<std::string, CachedHeader> &HeaderCache() {
    static std::map<std::string, CachedHeader> files;
    return files;
}

// A file of the index: .mm, a .m that reads as Objective-C, an .h that reads as an Objective-C header.
std::shared_ptr<FileDecls> ReadAndExtract(const std::string &path, bool any_header) {
    bool ok = false;
    const std::string text = ReadWhole(path, &ok);
    if (!ok) return nullptr;
    const std::string ext = ExtOf(path);
    if (!(any_header && ext == "h") && !IsObjcSource(ext, text)) return nullptr;
    return ExtractText(text, path);
}

bool IsCandidate(const fs::path &p) {
    const std::string e = ExtOf(p.string());
    return e == "h" || e == "m" || e == "mm";
}

struct ScanBudget {
    long entries = 200000;
    std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
};

// The .h/.m/.mm files under `dir`. Symlinked directories, build output (build/, a CMake build tree),
// node_modules and hidden directories are not entered, and the walk stops after `budget` entries or
// two seconds.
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
            if (IsCandidate(e.path()) && e.is_regular_file(ec)) out->push_back(e.path().string());
            continue;
        }
        if (e.is_directory(ec)) {
            if (name == "build" || name == "target" || name == "node_modules" || name == "venv" || name == "_deps" ||
                name == "__pycache__" || name == "CMakeFiles" || name == "result" || name == "_build" ||
                name == "obj" || name == "Pods" || name == "DerivedData") {
                continue;
            }
            ScanDir(e.path(), out, depth + 1, budget);
        } else if (IsCandidate(e.path())) {
            out->push_back(e.path().string());
        }
    }
}

// The directories an #import is looked up in after the importing file's own: MEP_OBJC_PATH's
// directories (and the directories of its files).
std::vector<std::string> SearchDirs() {
    std::vector<std::string> out;
    for (const std::string &e : SplitPathList(std::getenv("MEP_OBJC_PATH"))) {
        std::error_code ec;
        if (fs::is_directory(e, ec)) {
            out.push_back(Canonical(e));
        } else if (fs::is_regular_file(e, ec)) {
            out.push_back(fs::path(Canonical(e)).parent_path().string());
        }
    }
    return out;
}

// The file an `#import "x.h"` / `<Dir/x.h>` names: beside the importer, in MEP_OBJC_PATH, or an
// indexed file of that name. "" when none (Foundation's and the C library's headers are not read).
std::string ResolveImport(const std::string &spec, const std::string &dir) {
    if (spec.size() < 3) return std::string();
    const std::string name = spec.substr(1, spec.size() - 2);
    if (spec[0] == '<') {
        for (const char *sys : {"Foundation/", "Cocoa/", "AppKit/", "UIKit/", "objc/", "CoreFoundation/"}) {
            if (StartsWith(name, sys)) return std::string();
        }
    }
    std::error_code ec;
    if (spec[0] == '"' && !dir.empty()) {
        const fs::path p = fs::path(dir) / name;
        if (fs::is_regular_file(p, ec)) return Canonical(p.string());
    }
    for (const std::string &d : SearchDirs()) {
        const fs::path p = fs::path(d) / name;
        if (fs::is_regular_file(p, ec)) return Canonical(p.string());
    }
    // An indexed file with that name (a workspace's include directories need no configuration).
    const std::string tail = "/" + name;
    for (const auto &kv : IndexFiles()) {
        if (EndsWith(kv.first, tail)) return kv.first;
    }
    return std::string();
}

std::shared_ptr<FileDecls> HeaderFor(const std::string &path) {
    std::error_code ec;
    const auto mtime = fs::last_write_time(path, ec);
    auto &cache = HeaderCache();
    const auto it = cache.find(path);
    if (it != cache.end() && !ec && it->second.mtime == mtime) return it->second.fd;
    bool ok = false;
    const std::string text = ReadWhole(path, &ok);
    if (!ok) return nullptr;
    auto fd = ExtractText(text, path);
    fd->real = RealPath(path);
    cache[path] = {fd, mtime};
    return fd;
}

// The headers `fd` imports, transitively (four levels), each once.
void AddImports(const FileDecls &fd, const std::string &dir, std::vector<std::shared_ptr<FileDecls>> *out,
                std::set<std::string> *seen, int depth) {
    if (depth > 4) return;
    for (const std::string &spec : fd.imports) {
        if (spec.empty() || spec[0] == '@') continue;
        const std::string path = ResolveImport(spec, dir);
        if (path.empty() || !seen->insert(RealPath(path)).second) continue;
        auto h = HeaderFor(path);
        if (!h) continue;
        out->push_back(h);
        AddImports(*h, fs::path(path).parent_path().string(), out, seen, depth + 1);
    }
}

}  // namespace

// --- The document -----------------------------------------------------------------------------

class ObjcLspDocument {
public:
    std::vector<std::string> lines;
    std::vector<size_t> line_off;  // byte offset of each line in text
    std::string path, real, dir;
    Stream s;
    TSTree *tree = nullptr;
    std::shared_ptr<FileDecls> decls;
    std::vector<std::shared_ptr<FileDecls>> libs;  // the headers it imports (transitively)
    std::vector<Local> locals;

    ObjcLspDocument() = default;
    ObjcLspDocument(const ObjcLspDocument &) = delete;
    ObjcLspDocument &operator=(const ObjcLspDocument &) = delete;
    ~ObjcLspDocument() {
        if (tree) ts_tree_delete(tree);
    }
};

namespace {

using Doc = ObjcLspDocument;

TSParser *Parser() {
    static TSParser *parser = [] {
        TSParser *p = ts_parser_new();
        ts_parser_set_language(p, tree_sitter_objc());
        return p;
    }();
    return parser;
}

// Every file a lookup searches, in order: the document, its imports, the index (the document's own
// file skipped), the Foundation vocabulary.
void ForEachFile(const Doc *doc, const std::function<bool(const FileDecls &, const std::string &path)> &fn) {
    std::set<std::string> seen;
    if (doc) {
        if (!fn(*doc->decls, "")) return;
        if (!doc->real.empty()) seen.insert(doc->real);
        for (const auto &l : doc->libs) {
            if (!seen.insert(l->real.empty() ? l->path : l->real).second) continue;
            if (!fn(*l, l->path)) return;
        }
    }
    for (const auto &kv : IndexFiles()) {
        const std::string r = kv.second->real.empty() ? kv.first : kv.second->real;
        if (!seen.insert(r).second) continue;
        if (!fn(*kv.second, kv.first)) return;
    }
    fn(*Foundation(), "");
}

struct Hit {
    const Decl *d = nullptr;
    std::string path;  // "" for the document itself (or the built-in vocabulary: builtin true)
    bool builtin = false;
};

std::vector<Hit> FindByName(const Doc *doc, const std::string &name) {
    std::vector<Hit> out;
    const FileDecls *found = Foundation().get();
    ForEachFile(doc, [&](const FileDecls &fd, const std::string &path) {
        const auto it = fd.by_name.find(name);
        if (it == fd.by_name.end()) return true;
        for (const int i : it->second) out.push_back({&fd.decls[static_cast<size_t>(i)], path, &fd == found});
        return true;
    });
    return out;
}

// The class-like declarations (interface, implementation, categories) named `cls`.
std::vector<Hit> ClassDecls(const Doc *doc, const std::string &cls) {
    std::vector<Hit> out;
    for (const Hit &h : FindByName(doc, cls)) {
        if (h.d->kind == DK::Class || h.d->kind == DK::Category || h.d->kind == DK::Protocol) out.push_back(h);
    }
    return out;
}

bool IsClassName(const Doc *doc, const std::string &name) {
    for (const Hit &h : FindByName(doc, name)) {
        if (h.d->kind == DK::Class || h.d->kind == DK::Category) return true;
    }
    return false;
}

std::string SuperOf(const Doc *doc, const std::string &cls) {
    for (const Hit &h : ClassDecls(doc, cls)) {
        if (h.d->kind == DK::Class && !h.d->super_name.empty()) return h.d->super_name;
    }
    return std::string();
}

// Calls fn for every member (method, property, ivar) of `cls`: its own and its categories', its
// protocols', then its superclass chain's. A member is reported once per selector/name and class
// side, the nearest (with a doc comment preferred among one class's declarations) first.
void ForEachMember(const Doc *doc, const std::string &cls,
                   const std::function<void(const Hit &, const std::string &owner)> &fn) {
    std::set<std::string> visited;
    std::vector<std::string> queue = {cls};
    std::set<std::string> reported;
    for (size_t qi = 0; qi < queue.size() && qi < 64; qi++) {
        const std::string c = queue[qi];
        if (c.empty() || !visited.insert(c).second) continue;
        std::vector<Hit> members;
        const FileDecls *found = Foundation().get();
        ForEachFile(doc, [&](const FileDecls &fd, const std::string &path) {
            const auto it = fd.by_container.find(c);
            if (it == fd.by_container.end()) return true;
            for (const int i : it->second) {
                const Decl &d = fd.decls[static_cast<size_t>(i)];
                if (d.kind == DK::Method || d.kind == DK::Property || d.kind == DK::Ivar) {
                    members.push_back({&d, path, &fd == found});
                }
            }
            return true;
        });
        // Declarations with docs first, so a documented interface wins over its implementation.
        std::stable_sort(members.begin(), members.end(),
                         [](const Hit &a, const Hit &b) { return !a.d->doc.empty() && b.d->doc.empty(); });
        for (const Hit &h : members) {
            const std::string key = std::string(h.d->class_member ? "+" : "-") + KindWord(h.d->kind) + h.d->name;
            if (!reported.insert(key).second) continue;
            fn(h, c);
        }
        for (const Hit &h : ClassDecls(doc, c)) {
            for (const std::string &p : h.d->protocols) queue.push_back(p);
            if (!h.d->super_name.empty()) queue.push_back(h.d->super_name);
        }
        if (c != "NSObject" && qi + 1 == queue.size() && ClassDecls(doc, c).empty()) {
            // An unknown class still answers NSObject's messages.
            queue.push_back("NSObject");
        }
    }
}

const Decl *FindMember(const Doc *doc, const std::string &cls, const std::string &name, bool class_side, DK kind,
                       std::string *path = nullptr) {
    const Decl *out = nullptr;
    ForEachMember(doc, cls, [&](const Hit &h, const std::string &) {
        if (out || h.d->kind != kind || h.d->name != name) return;
        if (kind == DK::Method && h.d->class_member != class_side) return;
        out = h.d;
        if (path) *path = h.path;
    });
    return out;
}

// --- Positions and tokens ---------------------------------------------------------------------

size_t OffsetOf(const Doc &doc, int line, int col) {
    if (line < 0) return 0;
    if (static_cast<size_t>(line) >= doc.lines.size()) return doc.s.text.size();
    const size_t l = static_cast<size_t>(line);
    return doc.line_off[l] + std::min(static_cast<size_t>(std::max(col, 0)), doc.lines[l].size());
}

// The significant-token index of the token that touches (line, col): one containing the position, or
// ending at it. -1 when none.
int TokenAt(const Doc &doc, int line, int col) {
    const size_t off = OffsetOf(doc, line, col);
    const Stream &s = doc.s;
    int lo = 0, hi = s.n() - 1, best = -1;
    while (lo <= hi) {
        const int mid = (lo + hi) / 2;
        if (s.T(mid).off <= off) {
            best = mid;
            lo = mid + 1;
        } else {
            hi = mid - 1;
        }
    }
    if (best < 0) return -1;
    if (s.T(best).end_off > off) return best;
    if (s.T(best).end_off == off) {
        // Prefer an identifier ending here to the punctuation after it.
        return best;
    }
    return -1;
}

// The number of significant tokens that end at or before `off`.
int TokensBefore(const Doc &doc, size_t off) {
    const Stream &s = doc.s;
    int lo = 0, hi = s.n();
    while (lo < hi) {
        const int mid = (lo + hi) / 2;
        if (s.T(mid).end_off <= off) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return lo;
}

bool PosLE(int l1, int c1, int l2, int c2) { return l1 < l2 || (l1 == l2 && c1 <= c2); }

bool Contains(const Decl &d, int line, int col) {
    return PosLE(d.start_line, d.start_col, line, col) && PosLE(line, col, d.last_line, d.last_col);
}

// The innermost class / category / protocol declaration (in the document) around a position.
const Decl *EnclosingClass(const Doc &doc, int line, int col) {
    const Decl *out = nullptr;
    for (const Decl &d : doc.decls->decls) {
        if ((d.kind == DK::Class || d.kind == DK::Category || d.kind == DK::Protocol) && Contains(d, line, col)) out = &d;
    }
    return out;
}

const Decl *EnclosingMethod(const Doc &doc, int line, int col) {
    for (const Decl &d : doc.decls->decls) {
        if ((d.kind == DK::Method || d.kind == DK::Function) && d.definition && Contains(d, line, col)) return &d;
    }
    return nullptr;
}

const Local *LocalAt(const Doc &doc, const std::string &name, int k) {
    const Local *best = nullptr;
    for (const Local &l : doc.locals) {
        if (l.name != name || l.decl_tok > k || l.scope_end < k) continue;
        if (!best || l.decl_tok >= best->decl_tok) best = &l;
    }
    return best;
}

std::string SelectorOf(const std::vector<std::string> &parts, bool keyword) {
    if (!keyword && parts.size() == 1) return parts[0];
    std::string s;
    for (const std::string &p : parts) s += p + ":";
    return s;
}

// --- Expression types -----------------------------------------------------------------------------

struct RType {
    std::string cls;   // a class / protocol / struct name; "" when unknown
    std::string full;  // the type as written (for generics: NSArray<NSString *> *)
    bool is_class = false;  // the receiver is the class object itself
};

RType FromType(const std::string &type) {
    RType r;
    r.full = type;
    r.cls = BaseName(type);
    if (r.cls == "instancetype" || r.cls == "void" || r.cls == "id" || r.cls == "__auto_type") r.cls.clear();
    return r;
}

class Typer {
public:
    explicit Typer(const Doc &doc) : doc_(doc), s_(doc.s) {}

    // The last significant-token index of the receiver expression starting at `a` (before `limit`).
    int ReceiverEnd(int a, int limit) const {
        int k = a;
        if (k >= limit) return a - 1;
        // Prefix operators.
        while (k < limit && (s_.Is(k, "*") || s_.Is(k, "&") || s_.Is(k, "!") || s_.Is(k, "-") || s_.Is(k, "~"))) k++;
        if (k >= limit) return limit - 1;
        if (s_.Is(k, "(")) {
            const int m = s_.Match(k);
            if (m < 0 || m >= limit) return limit - 1;
            // A cast `(T *)expr`.
            if (m + 1 < limit && IsPrimaryStart(m + 1) && LooksLikeType(k + 1, m)) return ReceiverEnd(m + 1, limit);
            k = m;
        } else if (s_.Is(k, "[") || s_.Is(k, "{")) {
            const int m = s_.Match(k);
            if (m < 0 || m >= limit) return limit - 1;
            k = m;
        } else if (s_.Is(k, "@") && k + 1 < limit && (s_.Is(k + 1, "[") || s_.Is(k + 1, "{") || s_.Is(k + 1, "("))) {
            const int m = s_.Match(k + 1);
            if (m < 0 || m >= limit) return limit - 1;
            k = m;
        } else if (s_.Is(k, "@")) {
            k++;
        } else if (s_.T(k).kind == TK::String) {
            while (k + 1 < limit && s_.T(k + 1).kind == TK::String) k++;
        }
        // Postfix: .name, ->name, (args), [index].
        while (k + 1 < limit) {
            if ((s_.Is(k + 1, ".") || s_.Is(k + 1, "->")) && k + 2 < limit && s_.T(k + 2).kind == TK::Ident) {
                k += 2;
                continue;
            }
            if (s_.Is(k + 1, "(") || (s_.Is(k + 1, "[") && s_.T(k).kind != TK::Punct)) {
                const int m = s_.Match(k + 1);
                if (m < 0 || m >= limit) return k;
                // `[x foo]` never has a `[` right after its receiver; `a[0]` does.
                k = m;
                continue;
            }
            break;
        }
        return k;
    }

    // The selector parts of the message whose receiver ends at `recv_end`, up to `limit`.
    // `*parts_end` (may be null) gets whether the last part's colon was seen.
    std::vector<std::string> SelectorParts(int recv_end, int limit, std::vector<int> *part_toks = nullptr) const {
        std::vector<std::string> parts;
        int k = recv_end + 1;
        int questions = 0;
        if (k < limit && s_.T(k).kind == TK::Ident && !s_.Is(k + 1, ":")) {
            parts.push_back(s_.T(k).text);
            if (part_toks) part_toks->push_back(k);
            return parts;
        }
        while (k < limit) {
            const Token &t = s_.T(k);
            if (t.text == "?") questions++;
            if (t.kind == TK::Ident && s_.Is(k + 1, ":") && k + 1 < limit) {
                if (questions > 0 && !(k == recv_end + 1)) {
                    // `c ? a : b`: the colon belongs to the conditional.
                    questions--;
                    k += 2;
                    continue;
                }
                parts.push_back(t.text);
                if (part_toks) part_toks->push_back(k);
                k += 2;
                continue;
            }
            if (s_.Is(k, ":") && !parts.empty() && questions == 0 && !(k > 0 && s_.T(k - 1).kind == TK::Ident)) {
                parts.push_back("");  // an unnamed part `:`
                if (part_toks) part_toks->push_back(k);
            } else if (s_.Is(k, ":") && questions > 0) {
                questions--;
            }
            if (t.text == "(" || t.text == "[" || t.text == "{") {
                const int m = s_.Match(k);
                if (m > k && m < limit) {
                    k = m + 1;
                    continue;
                }
            }
            k++;
        }
        return parts;
    }

    // The type of the expression ending at significant-token index `e` (inclusive).
    RType TypeOfEnd(int e, int depth = 0) const {
        RType none;
        if (e < 0 || e >= s_.n() || depth > 24) return none;
        const Token &t = s_.T(e);
        if (t.kind == TK::String) {
            if (t.text[0] == '@') return FromType("NSString *");
            return FromType("const char *");
        }
        if (t.kind == TK::Number) {
            if (s_.Is(e - 1, "@")) return FromType("NSNumber *");
            return none;
        }
        if (t.kind == TK::Ident) {
            if (s_.Is(e - 1, "@")) return FromType("NSNumber *");  // @YES
            if ((s_.Is(e - 1, ".") || s_.Is(e - 1, "->")) && e >= 2) {
                const RType base = TypeOfEnd(e - 2, depth + 1);
                return MemberType(base, t.text, s_.Is(e - 1, "->"));
            }
            // A cast right before: `(DMFoo *)x`.
            if (s_.Is(e - 1, ")")) {
                const int m = s_.Match(e - 1);
                if (m >= 0 && LooksLikeType(m + 1, e - 1)) return FromType(s_.Text(m + 1, e - 1));
            }
            return TypeOfName(t.text, e, depth);
        }
        if (t.text == "]") {
            const int m = s_.Match(e);
            if (m < 0) return none;
            if (s_.Is(m - 1, "@")) return FromType("NSArray *");
            // A subscript `a[i]`: the element type of a generic collection.
            if (m > 0 && (s_.T(m - 1).kind == TK::Ident || s_.Is(m - 1, "]") || s_.Is(m - 1, ")")) &&
                !IsMessageStart(m)) {
                const RType base = TypeOfEnd(m - 1, depth + 1);
                if (base.cls == "NSDictionary" || base.cls == "NSMutableDictionary") {
                    const size_t comma = base.full.find(',');
                    if (comma != std::string::npos) return FromType(base.full.substr(comma + 1));
                }
                const std::string el = ElementOf(base.full);
                return el.empty() ? none : FromType(el + " *");
            }
            return MessageType(m, e, depth);
        }
        if (t.text == "}") {
            const int m = s_.Match(e);
            if (m > 0 && s_.Is(m - 1, "@")) return FromType("NSDictionary *");
            return none;
        }
        if (t.text == ")") {
            const int m = s_.Match(e);
            if (m < 0) return none;
            if (s_.Is(m - 1, "@")) return FromType("NSNumber *");
            if (m > 0 && s_.T(m - 1).kind == TK::Ident && !IsReserved(s_.T(m - 1).text)) {
                // A C function call.
                for (const Hit &h : FindByName(&doc_, s_.T(m - 1).text)) {
                    if (h.d->kind == DK::Function) return FromType(h.d->type);
                }
                return none;
            }
            // Parentheses: the expression inside (a cast in it is read by the ident case).
            return TypeOfEnd(e - 1, depth + 1);
        }
        return none;
    }

    // The type of a message `[recv sel...]` from its brackets.
    RType MessageType(int open, int close, int depth) const {
        RType none;
        const int recv_end = ReceiverEnd(open + 1, close);
        if (recv_end < open + 1) return none;
        const RType recv = TypeOfEnd(recv_end, depth + 1);
        std::vector<int> toks;
        const std::vector<std::string> parts = SelectorParts(recv_end, close, &toks);
        if (parts.empty()) return none;
        const std::string sel = SelectorOf(parts, s_.Is(toks[0] + 1, ":"));
        if (sel == "alloc" || sel == "new" || sel == "init" || StartsWith(sel, "initWith") || sel == "copy" ||
            sel == "autorelease" || sel == "retain" || sel == "self") {
            if (!recv.cls.empty()) {
                RType r = recv;
                r.is_class = false;
                if (r.full.empty() || r.is_class) r.full = recv.cls + " *";
                return r;
            }
        }
        if (sel == "class" && !recv.cls.empty()) {
            RType r = recv;
            r.is_class = true;
            return r;
        }
        if (recv.cls.empty()) {
            // An `id` receiver: the first method of that selector anywhere.
            for (const Hit &h : FindByName(&doc_, sel)) {
                if (h.d->kind == DK::Method) return ResultOf(*h.d, RType());
            }
            return none;
        }
        const Decl *m = FindMember(&doc_, recv.cls, sel, recv.is_class, DK::Method);
        if (!m && recv.is_class) m = FindMember(&doc_, recv.cls, sel, false, DK::Method);  // NSObject's
        if (!m) {
            const Decl *p = FindMember(&doc_, recv.cls, sel, recv.is_class, DK::Property);
            if (p) return ResultOf(*p, recv);
            return none;
        }
        return ResultOf(*m, recv);
    }

    // A method's or property's result type, `instancetype` and generics resolved against the receiver.
    RType ResultOf(const Decl &m, const RType &recv) const {
        std::string type = m.type;
        const std::string base = BaseName(type);
        if (base == "instancetype") {
            RType r;
            r.cls = recv.cls.empty() ? m.container : recv.cls;
            r.full = r.cls + " *";
            return r;
        }
        if (base == "ObjectType") {
            const std::string el = ElementOf(recv.full);
            if (el.empty()) return RType();
            return FromType(el + " *");
        }
        if (base == "KeyType") {
            const std::string el = ElementOf(recv.full);
            return el.empty() ? RType() : FromType(el + " *");
        }
        RType r = FromType(type);
        // NSArray<ObjectType> * in a generic class: substitute the receiver's argument.
        if (r.full.find("ObjectType") != std::string::npos && !ElementOf(recv.full).empty()) {
            std::string f = r.full;
            const size_t at = f.find("ObjectType");
            f.replace(at, 10, ElementOf(recv.full) + " *");
            r.full = f;
        }
        return r;
    }

    // `base.name` / `base->name`: a property, a getter method or a struct field.
    RType MemberType(const RType &base, const std::string &name, bool arrow) const {
        if (base.cls.empty()) {
            if (arrow) return RType();
            // An unknown receiver: the first property of that name anywhere.
            for (const Hit &h : FindByName(&doc_, name)) {
                if (h.d->kind == DK::Property) return FromType(h.d->type);
            }
            return RType();
        }
        if (!arrow) {
            if (const Decl *p = FindMember(&doc_, base.cls, name, base.is_class, DK::Property)) return ResultOf(*p, base);
            if (const Decl *m = FindMember(&doc_, base.cls, name, base.is_class, DK::Method)) return ResultOf(*m, base);
        }
        if (const Decl *iv = FindMember(&doc_, base.cls, name, false, DK::Ivar)) return FromType(iv->type);
        // A struct's field.
        for (const Hit &h : FindByName(&doc_, name)) {
            if (h.d->kind == DK::Field && h.d->container == base.cls) return FromType(h.d->type);
        }
        // A typedef'd struct: `NSRange r; r.location`.
        for (const Hit &h : FindByName(&doc_, base.cls)) {
            if (h.d->kind == DK::Struct) {
                for (const Hit &f : FindByName(&doc_, name)) {
                    if (f.d->kind == DK::Field) return FromType(f.d->type);
                }
            }
        }
        return RType();
    }

    RType TypeOfName(const std::string &name, int k, int depth) const {
        RType none;
        const Token &t = s_.T(k);
        if (name == "self" || name == "super") {
            const Decl *cls = EnclosingClass(doc_, t.line, t.col);
            if (!cls) return none;
            const Decl *m = EnclosingMethod(doc_, t.line, t.col);
            RType r;
            r.cls = name == "super" ? SuperOf(&doc_, cls->name) : cls->name;
            if (r.cls.empty()) r.cls = name == "super" ? "NSObject" : cls->name;
            r.full = r.cls + " *";
            r.is_class = m && m->class_member;
            return r;
        }
        if (const Local *l = LocalAt(doc_, name, k)) {
            const std::string base = BaseName(l->type);
            if ((base == "id" || base == "__auto_type" || l->type.empty()) && l->init_tok >= 0 && depth < 20) {
                // The initializer's type: to the `;` or `,` that ends it.
                int e = l->init_tok;
                while (e < s_.n() && !s_.Is(e, ";") && !s_.Is(e, ",")) {
                    const int m = s_.Match(e);
                    e = m > e && (s_.Is(e, "(") || s_.Is(e, "[") || s_.Is(e, "{")) ? m + 1 : e + 1;
                }
                const RType r = TypeOfEnd(e - 1, depth + 1);
                if (!r.cls.empty()) return r;
            }
            return FromType(l->type);
        }
        // An instance variable or property of the enclosing class (`_name`, or `name` in a method).
        if (const Decl *cls = EnclosingClass(doc_, t.line, t.col)) {
            if (const Decl *iv = FindMember(&doc_, cls->name, name, false, DK::Ivar)) return FromType(iv->type);
            if (StartsWith(name, "_")) {
                if (const Decl *p = FindMember(&doc_, cls->name, name.substr(1), false, DK::Property)) {
                    return FromType(p->type);
                }
            }
        }
        // A class name: the class object.
        for (const Hit &h : FindByName(&doc_, name)) {
            if (h.d->kind == DK::Class || h.d->kind == DK::Category) {
                RType r;
                r.cls = name;
                r.full = name + " *";
                r.is_class = true;
                return r;
            }
            if (h.d->kind == DK::Variable) return FromType(h.d->type);
        }
        return none;
    }

    // Whether the tokens [a, b) read as a type: `DMFoo *`, `NSArray<NSString *> *`, `id`, `double`.
    bool LooksLikeType(int a, int b) const {
        if (a >= b || s_.T(a).kind != TK::Ident) return false;
        static const std::unordered_set<std::string> kPrim = {"int", "char", "short", "long", "float", "double",
                                                               "unsigned", "signed", "void", "id", "BOOL",
                                                               "Class", "SEL", "instancetype", "const", "struct",
                                                               "NSInteger", "NSUInteger", "size_t", "bool"};
        bool star = false;
        for (int k = a; k < b; k++) {
            const Token &t = s_.T(k);
            if (t.kind == TK::Ident || t.text == "*" || t.text == "<" || t.text == ">" || t.text == "," ||
                t.text == "^") {
                star = star || t.text == "*";
                continue;
            }
            return false;
        }
        const std::string &first = s_.T(a).text;
        if (kPrim.count(first) || star) return true;
        // `(DMFoo)x` is unusual; a capitalised single word followed by a primary: likely a typedef cast.
        return b == a + 1 && std::isupper(static_cast<unsigned char>(first[0])) && !IsClassName(&doc_, first);
    }

    bool IsPrimaryStart(int k) const {
        if (k >= s_.n()) return false;
        const Token &t = s_.T(k);
        return t.kind == TK::Ident || t.kind == TK::String || t.kind == TK::Number || t.text == "[" ||
               t.text == "(" || t.text == "@" || t.text == "*" || t.text == "&";
    }

    // Whether the `[` at k opens a message (not a subscript or an array literal).
    bool IsMessageStart(int k) const {
        if (k <= 0) return true;
        const Token &p = s_.T(k - 1);
        if (p.text == "@") return false;
        if (p.kind == TK::Ident) {
            return p.text == "return" || p.text == "case" || p.text == "in" || p.text == "else" || p.text == "do";
        }
        if (p.kind == TK::String || p.kind == TK::Number) return false;
        if (p.text == "]" || p.text == ")") {
            // `[x foo][0]` subscript, but `if (c) [x foo];` and `(T *)[x foo]` are messages.
            if (p.text == ")") {
                const int m = s_.Match(k - 1);
                if (m > 0 && (s_.Is(m - 1, "if") || s_.Is(m - 1, "while") || s_.Is(m - 1, "for") ||
                              s_.Is(m - 1, "switch") || s_.Is(m - 1, "@synchronized"))) {
                    return true;
                }
                if (m >= 0 && LooksLikeType(m + 1, k - 1)) return true;
            }
            return false;
        }
        return true;
    }

private:
    const Doc &doc_;
    const Stream &s_;
};

// The innermost bracket that is open at significant-token index `k` (the tokens before it): its index,
// or -1. Statement ends at depth 0 stop the search.
int OpenBracketBefore(const Doc &doc, int k, const char *which) {
    const Stream &s = doc.s;
    int depth = 0;
    for (int i = k - 1, n = 0; i >= 0 && n < 4000; i--, n++) {
        const Token &t = s.T(i);
        if (t.kind != TK::Punct) {
            if (t.kind == TK::AtWord && depth == 0) return -1;
            continue;
        }
        if (t.text == ")" || t.text == "]" || t.text == "}") {
            depth++;
        } else if (t.text == "(" || t.text == "[" || t.text == "{") {
            if (depth == 0) {
                if (t.text == "{") return -1;
                if (std::strchr(which, t.text[0])) return i;
                if (t.text == "(" && std::strchr(which, '[')) {
                    // A `(` inside a message argument: keep looking for the message only if asked for both.
                    if (!std::strchr(which, '(')) return -1;
                }
                return -1;
            }
            depth--;
        } else if (t.text == ";" && depth == 0) {
            return -1;
        }
    }
    return -1;
}

// The message selector and receiver around significant-token index `k`, for completion and signature help.
struct MessageCtx {
    bool found = false;
    int open = -1;
    int recv_end = -1;
    RType recv;
    std::vector<std::string> parts;  // the keyword parts before k
    std::vector<int> part_toks;
};

MessageCtx MessageAround(const Doc &doc, int k) {
    MessageCtx c;
    const Typer ty(doc);
    int search = k;
    for (int tries = 0; tries < 8; tries++) {
        const int open = OpenBracketBefore(doc, search, "[");
        if (open < 0) return c;
        if (!ty.IsMessageStart(open)) {
            search = open;
            continue;
        }
        c.open = open;
        c.recv_end = ty.ReceiverEnd(open + 1, k);
        if (c.recv_end < open + 1 || c.recv_end >= k) {
            c.recv_end = -1;  // still typing the receiver
            c.found = true;
            return c;
        }
        c.recv = ty.TypeOfEnd(c.recv_end);
        c.parts = ty.SelectorParts(c.recv_end, k, &c.part_toks);
        c.found = true;
        return c;
    }
    return c;
}

std::vector<std::string> SplitSelector(const std::string &sel) {
    std::vector<std::string> parts;
    std::string cur;
    for (const char c : sel) {
        if (c == ':') {
            parts.push_back(cur);
            cur.clear();
        } else {
            cur += c;
        }
    }
    if (!cur.empty()) parts.push_back(cur);
    return parts;
}

// --- Rendering -----------------------------------------------------------------------------------

std::string HoverText(const Decl &d, const std::string &path) {
    std::string sig = d.signature;
    if (d.kind == DK::Class || d.kind == DK::Category || d.kind == DK::Protocol) {
        if (!StartsWith(sig, "@")) sig = "@interface " + d.name;
    }
    std::string out = "```objc\n" + sig + "\n```";
    if (d.kind == DK::Method || d.kind == DK::Property || d.kind == DK::Ivar) {
        out += "\n\n" + std::string(KindWord(d.kind)) + " of `" + d.container + "`";
        if (!d.category.empty()) out += " (" + d.category + ")";
    } else if (d.kind == DK::EnumConst || d.kind == DK::Field) {
        out += "\n\nin `" + d.container + "`";
    }
    const std::string doc = RenderDoc(d.doc);
    if (!doc.empty()) out += "\n\n" + doc;
    if (!path.empty()) out += "\n\n*" + fs::path(path).filename().string() + ":" + std::to_string(d.line + 1) + "*";
    return out;
}

ObjcLspRange NameRange(const Decl &d) { return {d.line, d.col, d.line, d.end_col}; }

ObjcLspKind CompletionKind(const Decl &d) {
    switch (d.kind) {
        case DK::Class: return ObjcLspKind::Class;
        case DK::Category: return ObjcLspKind::Class;
        case DK::Protocol: return ObjcLspKind::Interface;
        case DK::Method: return ObjcLspKind::Method;
        case DK::Property: return ObjcLspKind::Property;
        case DK::Ivar: return ObjcLspKind::Field;
        case DK::Field: return ObjcLspKind::Field;
        case DK::Function: return ObjcLspKind::Function;
        case DK::Struct: return ObjcLspKind::Struct;
        case DK::Enum: return ObjcLspKind::Enum;
        case DK::EnumConst: return ObjcLspKind::EnumMember;
        case DK::Typedef: return ObjcLspKind::TypeParameter;
        case DK::Macro: return ObjcLspKind::Constant;
        case DK::Variable: return ObjcLspKind::Variable;
    }
    return ObjcLspKind::Text;
}

ObjcLspSymbolKind SymbolKind(const Decl &d) {
    switch (d.kind) {
        case DK::Class: return ObjcLspSymbolKind::Class;
        case DK::Category: return ObjcLspSymbolKind::Class;
        case DK::Protocol: return ObjcLspSymbolKind::Interface;
        case DK::Method: return ObjcLspSymbolKind::Method;
        case DK::Property: return ObjcLspSymbolKind::Property;
        case DK::Ivar: return ObjcLspSymbolKind::Field;
        case DK::Field: return ObjcLspSymbolKind::Field;
        case DK::Function: return ObjcLspSymbolKind::Function;
        case DK::Struct: return ObjcLspSymbolKind::Struct;
        case DK::Enum: return ObjcLspSymbolKind::Enum;
        case DK::EnumConst: return ObjcLspSymbolKind::EnumMember;
        case DK::Typedef: return ObjcLspSymbolKind::TypeParameter;
        case DK::Macro: return ObjcLspSymbolKind::Constant;
        case DK::Variable: return ObjcLspSymbolKind::Variable;
    }
    return ObjcLspSymbolKind::Variable;
}

// What the identifier at significant-token index k refers to.
struct Target {
    enum Kind { None, LocalVar, Selector, Member, Global } kind = None;
    const Local *local = nullptr;
    std::string name;      // the identifier, or the full selector
    std::string cls;       // a member's class ("" when the receiver's type is unknown)
    bool class_side = false;
    DK member_kind = DK::Method;
    std::vector<Hit> hits;  // declarations found
};

Target Resolve(const Doc &doc, int k) {
    Target tg;
    const Stream &s = doc.s;
    if (k < 0 || k >= s.n() || s.T(k).kind != TK::Ident) return tg;
    const Token &t = s.T(k);
    const Typer ty(doc);
    tg.name = t.text;
    // A method declaration's selector part: the method declared there.
    for (const Decl &d : doc.decls->decls) {
        if (d.kind != DK::Method) continue;
        if (!PosLE(d.start_line, d.start_col, t.line, t.col) || !PosLE(t.line, t.col, d.last_line, d.last_col)) continue;
        // The header: before the body (`{`) -- a part is an ident followed by `:`, or the unary name.
        bool in_header = d.line == t.line && d.col == t.col;
        for (const Param &p : d.params) in_header = in_header || (p.keyword == t.text && s.Is(k + 1, ":"));
        if (!in_header) continue;
        tg.kind = Target::Selector;
        tg.name = d.name;
        tg.cls = d.container;
        tg.class_side = d.class_member;
        tg.member_kind = DK::Method;
        ForEachMember(&doc, d.container, [&](const Hit &h, const std::string &) {
            if (h.d->kind == DK::Method && h.d->name == d.name && h.d->class_member == d.class_member) tg.hits.push_back(h);
        });
        // Its other declarations (the interface's and the implementation's) besides the nearest.
        for (const Hit &h : FindByName(&doc, d.name)) {
            if (h.d->kind == DK::Method && h.d->container == d.container && h.d->class_member == d.class_member &&
                std::none_of(tg.hits.begin(), tg.hits.end(), [&](const Hit &x) { return x.d == h.d; })) {
                tg.hits.push_back(h);
            }
        }
        return tg;
    }
    // A selector part in a message.
    {
        const MessageCtx mc = MessageAround(doc, k + 1);
        if (mc.found && mc.recv_end >= 0 && k > mc.recv_end) {
            const int close = s.Match(mc.open);
            const int limit = close > k ? close : s.n();
            std::vector<int> toks;
            const std::vector<std::string> parts = ty.SelectorParts(mc.recv_end, limit, &toks);
            if (std::find(toks.begin(), toks.end(), k) != toks.end()) {
                const bool keyword = s.Is(toks[0] + 1, ":");
                tg.kind = Target::Selector;
                tg.name = SelectorOf(parts, keyword);
                tg.cls = mc.recv.cls;
                tg.class_side = mc.recv.is_class;
                if (!tg.cls.empty()) {
                    std::string path;
                    const Decl *m = FindMember(&doc, tg.cls, tg.name, tg.class_side, DK::Method, &path);
                    if (!m && tg.class_side) m = FindMember(&doc, tg.cls, tg.name, false, DK::Method, &path);
                    if (!m && !keyword) m = FindMember(&doc, tg.cls, tg.name, tg.class_side, DK::Property, &path);
                    if (m) {
                        tg.hits.push_back({m, path, false});
                        tg.class_side = m->class_member;
                        // Its other declarations: the implementation's, a redeclaration's.
                        for (const Hit &h : FindByName(&doc, m->name)) {
                            if (h.d != m && h.d->kind == m->kind && h.d->container == m->container &&
                                h.d->class_member == m->class_member) {
                                tg.hits.push_back(h);
                            }
                        }
                    }
                }
                if (tg.hits.empty()) {
                    for (const Hit &h : FindByName(&doc, tg.name)) {
                        if (h.d->kind == DK::Method || (!keyword && h.d->kind == DK::Property)) tg.hits.push_back(h);
                    }
                }
                return tg;
            }
        }
    }
    // A member after `.` / `->`.
    if ((s.Is(k - 1, ".") || s.Is(k - 1, "->")) && k >= 2) {
        const RType base = ty.TypeOfEnd(k - 2);
        tg.kind = Target::Member;
        tg.cls = base.cls;
        tg.member_kind = DK::Property;
        if (!base.cls.empty()) {
            for (const DK kind : {DK::Property, DK::Method, DK::Ivar}) {
                std::string path;
                if (const Decl *d = FindMember(&doc, base.cls, t.text, base.is_class, kind, &path)) {
                    tg.hits.push_back({d, path, false});
                    tg.member_kind = kind;
                    break;
                }
            }
            if (tg.hits.empty()) {
                for (const Hit &h : FindByName(&doc, t.text)) {
                    if (h.d->kind == DK::Field) tg.hits.push_back(h);
                }
            }
        } else {
            for (const Hit &h : FindByName(&doc, t.text)) {
                if (h.d->kind == DK::Property || h.d->kind == DK::Field) tg.hits.push_back(h);
            }
        }
        return tg;
    }
    if (const Local *l = LocalAt(doc, t.text, k)) {
        tg.kind = Target::LocalVar;
        tg.local = l;
        return tg;
    }
    // A property's declaration name, an ivar, or a member used bare inside its class.
    tg.kind = Target::Global;
    if (const Decl *cls = EnclosingClass(doc, t.line, t.col)) {
        for (const DK kind : {DK::Ivar, DK::Property}) {
            std::string path;
            if (const Decl *d = FindMember(&doc, cls->name, t.text, false, kind, &path)) {
                tg.hits.push_back({d, path, false});
                tg.kind = Target::Member;
                tg.cls = cls->name;
                tg.member_kind = kind;
                return tg;
            }
        }
    }
    for (const Hit &h : FindByName(&doc, t.text)) {
        if (h.d->kind == DK::Method || h.d->kind == DK::Property || h.d->kind == DK::Ivar) continue;
        tg.hits.push_back(h);
    }
    // A class: its @interface first.
    std::stable_sort(tg.hits.begin(), tg.hits.end(), [](const Hit &a, const Hit &b) {
        const int ra = a.d->kind == DK::Class && !a.d->definition ? 0 : a.d->kind == DK::Category ? 2 : 1;
        const int rb = b.d->kind == DK::Class && !b.d->definition ? 0 : b.d->kind == DK::Category ? 2 : 1;
        return ra < rb;
    });
    return tg;
}

}  // namespace

// --- Public API ---------------------------------------------------------------------------------

std::shared_ptr<const ObjcLspDocument> ObjcLspAnalyze(const std::vector<std::string> &lines, const std::string &path) {
    auto doc = std::make_shared<ObjcLspDocument>();
    doc->lines = lines;
    if (doc->lines.empty()) doc->lines.emplace_back();
    for (std::string &l : doc->lines) {
        if (!l.empty() && l.back() == '\r') l.pop_back();
    }
    doc->path = path.empty() ? std::string() : Canonical(path);
    doc->real = path.empty() ? std::string() : RealPath(doc->path);
    doc->dir = path.empty() ? std::string() : fs::path(doc->path).parent_path().string();
    size_t off = 0;
    for (const std::string &l : doc->lines) {
        doc->line_off.push_back(off);
        off += l.size() + 1;
    }
    doc->s.Build(JoinLines(doc->lines));
    doc->tree = ts_parser_parse_string(Parser(), nullptr, doc->s.text.data(), static_cast<uint32_t>(doc->s.text.size()));
    auto fd = std::make_shared<FileDecls>();
    fd->path = doc->path;
    fd->real = doc->real;
    Extractor ex(doc->s, fd.get(), true);
    ex.Run();
    fd->BuildMaps();
    doc->locals = std::move(ex.locals);
    doc->decls = fd;
    std::set<std::string> seen;
    if (!doc->real.empty()) seen.insert(doc->real);
    AddImports(*fd, doc->dir, &doc->libs, &seen, 0);
    // An implementation file's own header (Foo.m -> Foo.h), imported or not.
    if (!doc->path.empty() && ExtOf(doc->path) != "h") {
        const std::string h = (fs::path(doc->path).parent_path() / (fs::path(doc->path).stem().string() + ".h")).string();
        std::error_code ec;
        if (fs::is_regular_file(h, ec) && seen.insert(RealPath(h)).second) {
            if (auto hd = HeaderFor(h)) {
                doc->libs.push_back(hd);
                AddImports(*hd, doc->dir, &doc->libs, &seen, 1);
            }
        }
    }
    return doc;
}

void ObjcLspSetWorkspace(const std::vector<std::string> &roots) {
    auto &index = IndexFiles();
    index.clear();
    // MEP_OBJC_PATH first: the binding a workspace uses is what completion needs most.
    std::vector<std::string> all_roots = SplitPathList(std::getenv("MEP_OBJC_PATH"));
    for (const std::string &r : roots) all_roots.push_back(r);
    std::vector<std::pair<std::string, bool>> files;  // path, from MEP_OBJC_PATH as a file (any .h)
    std::set<std::string> seen_roots, seen_real;
    ScanBudget budget;
    for (const std::string &r : all_roots) {
        if (r.empty()) continue;
        const std::string c = Canonical(r);
        if (!seen_roots.insert(RealPath(c)).second) continue;
        std::error_code ec;
        if (fs::is_directory(c, ec)) {
            std::vector<std::string> found;
            ScanDir(c, &found, 0, &budget);
            for (const std::string &f : found) files.push_back({f, false});
        } else if (fs::is_regular_file(c, ec)) {
            files.push_back({c, true});
        }
    }
    for (const auto &[f, any] : files) {
        const std::string c = Canonical(f);
        const std::string real = RealPath(c);
        if (index.count(c) || !seen_real.insert(real).second) continue;
        std::shared_ptr<FileDecls> fd = ReadAndExtract(c, any);
        if (!fd) continue;
        fd->path = c;
        fd->real = real;
        index[c] = fd;
    }
}

void ObjcLspIndexFile(const std::string &path) {
    std::string c = Canonical(path);
    auto fd = ReadAndExtract(c, false);
    const std::string real = RealPath(c);
    for (const auto &kv : IndexFiles()) {
        if (kv.second->real == real) c = kv.first;
    }
    if (!fd) {
        IndexFiles().erase(c);  // no longer Objective-C (a .m rewritten as Octave)
        return;
    }
    fd->path = c;
    fd->real = real;
    IndexFiles()[c] = fd;
    HeaderCache().erase(c);
}

size_t ObjcLspIndexSize() {
    size_t n = 0;
    for (const auto &kv : IndexFiles()) n += kv.second->decls.size();
    return n;
}

std::string ObjcLspDocFor(const std::string &query, const ObjcLspDocument *doc) {
    std::string name = Trim(query);
    std::string cls, member;
    int side = 0;  // 0 either, 1 instance, 2 class
    if ((StartsWith(name, "-[") || StartsWith(name, "+[")) && EndsWith(name, "]")) {
        side = name[0] == '-' ? 1 : 2;
        const std::string inner = Trim(name.substr(2, name.size() - 3));
        const size_t sp = inner.find(' ');
        if (sp != std::string::npos) {
            cls = inner.substr(0, sp);
            member = Trim(inner.substr(sp + 1));
        }
    } else if (name.find(' ') != std::string::npos) {
        const size_t sp = name.find(' ');
        cls = name.substr(0, sp);
        member = Trim(name.substr(sp + 1));
    } else if (name.find('.') != std::string::npos && name.find('.') > 0) {
        const size_t dot = name.find('.');
        cls = name.substr(0, dot);
        member = name.substr(dot + 1);
    }
    std::vector<Hit> hits;
    if (!cls.empty()) {
        ForEachMember(doc, cls, [&](const Hit &h, const std::string &) {
            if (h.d->name != member && h.d->name != member + ":") return;
            if (side == 1 && h.d->class_member) return;
            if (side == 2 && !h.d->class_member) return;
            hits.push_back(h);
        });
    } else {
        for (const Hit &h : FindByName(doc, name)) {
            if (h.d->kind == DK::Method || h.d->kind == DK::Property || h.d->kind == DK::Ivar) continue;
            hits.push_back(h);
        }
        if (hits.empty()) {
            // A bare selector or property name.
            for (const Hit &h : FindByName(doc, name)) hits.push_back(h);
            if (hits.empty() && name.back() != ':') {
                for (const Hit &h : FindByName(doc, name + ":")) hits.push_back(h);
            }
        }
    }
    // One entry per declaration that says something: a class's @interface (not its @implementation,
    // unless that is all there is), a method's documented declaration.
    std::vector<Hit> shown;
    std::set<std::string> keys;
    std::stable_sort(hits.begin(), hits.end(), [](const Hit &a, const Hit &b) {
        const int ra = (a.d->doc.empty() ? 2 : 0) + (a.d->definition ? 1 : 0);
        const int rb = (b.d->doc.empty() ? 2 : 0) + (b.d->definition ? 1 : 0);
        return ra < rb;
    });
    for (const Hit &h : hits) {
        std::string key = std::string(KindWord(h.d->kind)) + "|" + Qualified(*h.d);
        if (h.d->kind == DK::Category) key += "|" + h.d->category;
        if (h.d->kind == DK::Function || h.d->kind == DK::Variable) key += "|" + h.d->signature;
        if (!keys.insert(key).second) continue;
        shown.push_back(h);
        if (shown.size() >= 12) break;
    }
    std::string out;
    for (const Hit &h : shown) {
        if (!out.empty()) out += "\n\n---\n\n";
        out += HoverText(*h.d, h.path);
        if (h.d->kind == DK::Class || h.d->kind == DK::Protocol) {
            // The class's own members (its categories' too), from every file.
            std::string members;
            std::set<std::string> seen;
            size_t count = 0;
            ForEachFile(doc, [&](const FileDecls &fd, const std::string &) {
                const auto it = fd.by_container.find(h.d->name);
                if (it == fd.by_container.end()) return true;
                for (const int i : it->second) {
                    const Decl &m = fd.decls[static_cast<size_t>(i)];
                    if (m.kind != DK::Method && m.kind != DK::Property) continue;
                    const std::string label = m.kind == DK::Property ? (m.class_member ? "+ " : "") + m.name
                                                                     : std::string(m.class_member ? "+ " : "- ") + m.name;
                    if (!seen.insert(label).second) continue;
                    if (++count > 400) continue;
                    const std::string sum = FirstSentence(m.doc);
                    members += "- `" + label + "`" + (sum.empty() ? "" : " — " + sum) + "\n";
                }
                return true;
            });
            if (count > 400) members += "- ... (" + std::to_string(count - 400) + " more)\n";
            if (!members.empty()) out += "\n\n**Members**\n\n" + members;
        }
    }
    while (!out.empty() && out.back() == '\n') out.pop_back();
    return out;
}

std::vector<ObjcLspOutlineRow> ObjcLspOutline(const ObjcLspDocument &doc) {
    std::vector<ObjcLspOutlineRow> out;
    for (const Decl &d : doc.decls->decls) {
        ObjcLspOutlineRow r;
        r.kind = KindWord(d.kind);
        r.name = d.kind == DK::Category ? d.name + "(" + d.category + ")" : d.name;
        r.qualified = Qualified(d);
        r.signature = d.signature;
        r.summary = FirstSentence(d.doc);
        r.line = d.line;
        r.depth = d.depth;
        out.push_back(r);
    }
    return out;
}

std::vector<ObjcLspDiagnostic> ObjcLspDiagnostics(const ObjcLspDocument &doc) {
    std::vector<ObjcLspDiagnostic> out;
    if (!doc.tree) return out;
    std::function<void(TSNode, int)> walk = [&](TSNode n, int depth) {
        if (out.size() >= 100 || depth > 500) return;
        if (ts_node_is_missing(n)) {
            ObjcLspDiagnostic d;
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
            ObjcLspDiagnostic d;
            const TSPoint a = ts_node_start_point(n), b = ts_node_end_point(n);
            d.range = {static_cast<int>(a.row), static_cast<int>(a.column), static_cast<int>(b.row), static_cast<int>(b.column)};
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

namespace {

// The Objective-C runtime flags for this platform: the framework on macOS; else gnustep-config's
// (without its dependency-file and `-I.` flags), else the GNUstep 2.0 runtime's. `link` adds the libraries.
std::string ObjcFlags(bool link) {
#if defined(__APPLE__)
    return link ? "-fobjc-arc -framework Foundation" : "-fobjc-arc";
#else
    const std::string gc = FindTool(nullptr, "gnustep-config");
    if (!gc.empty()) {
        int status = -1;
        std::string out = RunCapture(ShellQuote(gc) + std::string(link ? " --objc-flags --base-libs" : " --objc-flags") +
                                         " 2>/dev/null",
                                     &status);
        if (status == 0) {
            std::string flags;
            std::istringstream in(out);
            std::string w;
            while (in >> w) {
                if (w == "-MMD" || w == "-MP" || w == "-I." || StartsWith(w, "-MF")) continue;
                flags += (flags.empty() ? "" : " ") + w;
            }
            if (link && flags.find("-lgnustep-base") == std::string::npos) flags += " -lgnustep-base";
            if (link && flags.find("-lobjc") == std::string::npos) flags += " -lobjc";
            return flags;
        }
    }
    return link ? "-fobjc-runtime=gnustep-2.0 -fblocks -fobjc-exceptions -lgnustep-base -lobjc"
                : "-fobjc-runtime=gnustep-2.0 -fblocks -fobjc-exceptions";
#endif
}

std::string IncludeFlags(const std::string &file_dir) {
    std::string out;
    if (!file_dir.empty()) out += " -I" + ShellQuote(file_dir);
    for (const std::string &d : SearchDirs()) out += " -I" + ShellQuote(d);
    return out;
}

std::string ClangExe() {
    std::string c = FindTool("MEP_OBJC_CLANG", "clang");
    return c;
}

}  // namespace

std::vector<ObjcLspDiagnostic> ObjcLspClangLint(const std::vector<std::string> &lines, const std::string &path,
                                                bool *ran) {
    std::vector<ObjcLspDiagnostic> out;
    if (ran) *ran = false;
#if !defined(_WIN32)
    const char *on = std::getenv("MEP_OBJC_LINT");
    if (!on || std::string(on) != "1") return out;
    const std::string clang = ClangExe();
    if (clang.empty()) return out;
    char dir_tmpl[] = "/tmp/mep-objc-lint-XXXXXX";
    if (!mkdtemp(dir_tmpl)) return out;
    const std::string in_path = std::string(dir_tmpl) + "/in.m";
    {
        std::ofstream o(in_path, std::ios::binary);
        o << JoinLines(lines) << "\n";
    }
    const std::string dir = path.empty() ? std::string() : fs::path(Canonical(path)).parent_path().string();
    std::string extra;
    if (const char *e = std::getenv("MEP_OBJC_LINT_FLAGS")) extra = std::string(" ") + e;
    const std::string lang = ExtOf(path) == "mm" ? "objective-c++" : "objective-c";
    const std::string cmd = ShellQuote(clang) + " -fsyntax-only -x " + lang + " " + ObjcFlags(false) +
                            IncludeFlags(dir) + extra +
                            " -fno-color-diagnostics -fno-caret-diagnostics -ferror-limit=50 - < " + ShellQuote(in_path) +
                            " 2>&1";
    int status = -1;
    const std::string result = RunCapture(cmd, &status);
    unlink(in_path.c_str());
    rmdir(dir_tmpl);
    if (status < 0) return out;
    if (ran) *ran = true;
    // <stdin>:12:5: error: use of undeclared identifier 'x'
    for (const std::string &l : SplitLines(result)) {
        if (!StartsWith(l, "<stdin>:")) continue;
        size_t p = 8;
        const size_t c1 = l.find(':', p);
        if (c1 == std::string::npos) continue;
        const size_t c2 = l.find(':', c1 + 1);
        if (c2 == std::string::npos) continue;
        const int line = std::atoi(l.substr(p, c1 - p).c_str());
        const int col = std::atoi(l.substr(c1 + 1, c2 - c1 - 1).c_str());
        std::string rest = Trim(l.substr(c2 + 1));
        ObjcLspDiagnostic d;
        if (StartsWith(rest, "error:") || StartsWith(rest, "fatal error:")) {
            d.severity = ObjcLspSeverity::Error;
        } else if (StartsWith(rest, "warning:")) {
            d.severity = ObjcLspSeverity::Warning;
        } else {
            continue;  // notes
        }
        rest = Trim(rest.substr(rest.find(':') + 1));
        if (line <= 0) continue;
        d.range.line = d.range.end_line = std::min(line - 1, static_cast<int>(lines.size()) - 1);
        d.range.col = std::max(col - 1, 0);
        // To the end of the token there.
        const std::string &text = lines[static_cast<size_t>(d.range.line)];
        size_t e = static_cast<size_t>(d.range.col);
        while (e < text.size() && IsIdentChar(static_cast<unsigned char>(text[e]))) e++;
        d.range.end_col = static_cast<int>(std::max(e, static_cast<size_t>(d.range.col) + 1));
        d.code = "clang";
        d.message = rest;
        d.deprecated = rest.find("deprecated") != std::string::npos;
        d.unnecessary = rest.find("unused") != std::string::npos;
        out.push_back(d);
    }
#else
    (void)lines;
    (void)path;
#endif
    return out;
}

std::string ObjcLspFormatDiagnostic(const std::string &path, const ObjcLspDiagnostic &d) {
    const char *sev = d.severity == ObjcLspSeverity::Error     ? "error"
                      : d.severity == ObjcLspSeverity::Warning ? "warning"
                      : d.severity == ObjcLspSeverity::Information ? "info"
                                                                   : "hint";
    return path + ":" + std::to_string(d.range.line + 1) + ":" + std::to_string(d.range.col + 1) + ": " + sev + ": " +
           d.message + " [" + d.code + "]";
}

bool ObjcLspDiagnosticFails(const ObjcLspDiagnostic &d) {
    return d.severity == ObjcLspSeverity::Error || d.severity == ObjcLspSeverity::Warning;
}

// --- Completion -----------------------------------------------------------------------------

std::vector<ObjcLspCompletionItem> ObjcLspCompletions(const ObjcLspDocument &doc, int line, int col) {
    std::vector<ObjcLspCompletionItem> out;
    if (line < 0 || static_cast<size_t>(line) >= doc.lines.size()) return out;
    const std::string &text = doc.lines[static_cast<size_t>(line)];
    col = std::min(std::max(col, 0), static_cast<int>(text.size()));
    int start = col;
    while (start > 0 && IsIdentChar(static_cast<unsigned char>(text[static_cast<size_t>(start - 1)]))) start--;
    const std::string prefix = text.substr(static_cast<size_t>(start), static_cast<size_t>(col - start));
    const int kb = TokensBefore(doc, OffsetOf(doc, line, start));
    const Stream &s = doc.s;
    std::set<std::string> seen;
    auto add = [&](const std::string &label, const std::string &insert, ObjcLspKind kind, const std::string &detail,
                   const std::string &documentation) {
        if (!LowerStartsWith(label, prefix)) return;
        if (!seen.insert(label).second) return;
        ObjcLspCompletionItem it;
        it.label = label;
        it.insert_text = insert;
        it.kind = kind;
        it.detail = detail;
        it.documentation = documentation;
        it.replace_start = start;
        it.replace_end = col;
        out.push_back(std::move(it));
    };
    auto add_decl = [&](const Decl &d, const std::string &label, const std::string &insert) {
        add(label, insert, CompletionKind(d), d.signature, RenderDoc(d.doc));
    };
    // `#import` / `#include`: the directives.
    const std::string trimmed = Trim(text.substr(0, static_cast<size_t>(start)));
    if (trimmed == "#") {
        for (const char *w : {"import", "include", "define", "undef", "if", "ifdef", "ifndef", "elif", "else",
                              "endif", "pragma", "error", "warning"}) {
            add(w, w, ObjcLspKind::Keyword, "", "");
        }
        return out;
    }
    if (!trimmed.empty() && trimmed[0] == '#') return out;
    // `@`: the @-keywords.
    if (start > 0 && text[static_cast<size_t>(start - 1)] == '@') {
        for (const char *w : kAtKeywords) add(w, w, ObjcLspKind::Keyword, "@" + std::string(w), "");
        return out;
    }
    const Typer ty(doc);
    // `receiver.` / `receiver->`: properties (and zero-argument methods), instance variables, fields.
    if (kb > 0 && (s.Is(kb - 1, ".") || s.Is(kb - 1, "->")) && s.T(kb - 1).end_off == OffsetOf(doc, line, start)) {
        const bool arrow = s.Is(kb - 1, "->");
        const RType base = ty.TypeOfEnd(kb - 2);
        if (!base.cls.empty()) {
            std::vector<const Decl *> methods;
            ForEachMember(&doc, base.cls, [&](const Hit &h, const std::string &) {
                const Decl &d = *h.d;
                if (arrow ? d.kind == DK::Ivar : d.kind == DK::Property && d.class_member == base.is_class) {
                    add_decl(d, d.name, d.name);
                } else if (!arrow && d.kind == DK::Method && d.params.empty() && d.class_member == base.is_class &&
                           BaseName(d.type) != "void") {
                    methods.push_back(&d);
                }
            });
            for (const Decl *d : methods) add_decl(*d, d->name, d->name);  // getters after the properties
            for (const Hit &h : FindByName(&doc, base.cls)) {
                if (h.d->kind != DK::Struct && h.d->kind != DK::Typedef) continue;
                ForEachFile(&doc, [&](const FileDecls &fd, const std::string &) {
                    const auto it = fd.by_container.find(h.d->name);
                    if (it == fd.by_container.end()) return true;
                    for (const int i : it->second) {
                        const Decl &f = fd.decls[static_cast<size_t>(i)];
                        if (f.kind == DK::Field) add_decl(f, f.name, f.name);
                    }
                    return true;
                });
            }
        } else if (!arrow && !prefix.empty()) {
            // An unknown receiver: properties of that prefix anywhere.
            ForEachFile(&doc, [&](const FileDecls &fd, const std::string &) {
                for (const Decl &d : fd.decls) {
                    if (d.kind == DK::Property && out.size() < 200) add_decl(d, d.name, d.name);
                }
                return true;
            });
        }
        return out;
    }
    // In a message: its selector.
    const MessageCtx mc = MessageAround(doc, kb);
    if (mc.found && mc.recv_end >= 0) {
        const bool after_receiver = kb - 1 == mc.recv_end;
        const Token *prev = kb > 0 ? &s.T(kb - 1) : nullptr;
        const bool after_argument = !mc.parts.empty() && prev &&
                                    (prev->kind == TK::Ident || prev->kind == TK::Number || prev->kind == TK::String ||
                                     prev->text == "]" || prev->text == ")" || prev->text == "}");
        if (after_receiver || after_argument) {
            std::string typed;
            for (const std::string &p : mc.parts) typed += p + ":";
            auto offer = [&](const Decl &d) {
                if (d.kind != DK::Method && !(d.kind == DK::Property && after_receiver)) return;
                if (d.kind == DK::Method && !StartsWith(d.name, typed)) return;
                if (after_receiver) {
                    const size_t colon = d.name.find(':');
                    const std::string first = colon == std::string::npos ? d.name : d.name.substr(0, colon + 1);
                    // Label: the whole selector (overloads by arity stay apart); inserted: its first part.
                    add_decl(d, d.name, first);
                } else {
                    const std::vector<std::string> parts = SplitSelector(d.name);
                    if (parts.size() <= mc.parts.size()) return;
                    const std::string next = parts[mc.parts.size()] + ":";
                    add(next, next, ObjcLspKind::Method, d.signature, RenderDoc(d.doc));
                }
            };
            if (!mc.recv.cls.empty()) {
                ForEachMember(&doc, mc.recv.cls, [&](const Hit &h, const std::string &) {
                    if (h.d->class_member == mc.recv.is_class) offer(*h.d);
                });
                if (mc.recv.is_class) {
                    // A class object also answers NSObject's instance methods (`[DMFoo class]`); after the rest.
                    ForEachMember(&doc, "NSObject", [&](const Hit &h, const std::string &) {
                        if (!h.d->class_member && h.d->kind == DK::Method) offer(*h.d);
                    });
                }
            } else {
                // An `id` (or unknown) receiver: every method with the typed prefix.
                ForEachFile(&doc, [&](const FileDecls &fd, const std::string &) {
                    for (const Decl &d : fd.decls) {
                        if (out.size() >= 300) return false;
                        if (d.kind == DK::Method && (!prefix.empty() || !typed.empty())) offer(d);
                    }
                    return true;
                });
            }
            return out;
        }
    }
    // Everything else: locals in scope, the enclosing class's members, declarations, keywords.
    for (const Local &l : doc.locals) {
        if (l.decl_tok < kb && l.scope_end >= kb) {
            add(l.name, l.name, ObjcLspKind::Variable, Trim(l.type + " " + l.name), "");
        }
    }
    if (const Decl *cls = EnclosingClass(doc, line, col)) {
        ForEachMember(&doc, cls->name, [&](const Hit &h, const std::string &) {
            if (h.d->kind == DK::Ivar) add_decl(*h.d, h.d->name, h.d->name);
        });
    }
    for (const char *w : {"self", "super"}) add(w, w, ObjcLspKind::Keyword, "", "");
    ForEachFile(&doc, [&](const FileDecls &fd, const std::string &) {
        for (const Decl &d : fd.decls) {
            if (d.kind == DK::Method || d.kind == DK::Property || d.kind == DK::Ivar || d.kind == DK::Field) continue;
            if (d.kind == DK::Category) continue;
            if (out.size() >= 600) return false;
            add_decl(d, d.name, d.name);
        }
        return true;
    });
    for (const char *w : kKeywords) add(w, w, ObjcLspKind::Keyword, "", "");
    return out;
}

ObjcLspHoverInfo ObjcLspHover(const ObjcLspDocument &doc, int line, int col) {
    ObjcLspHoverInfo info;
    const int k = TokenAt(doc, line, col);
    if (k < 0 || doc.s.T(k).kind != TK::Ident) return info;
    const Token &t = doc.s.T(k);
    info.range = {t.line, t.col, t.end_line, t.end_col};
    const Target tg = Resolve(doc, k);
    if (tg.kind == Target::LocalVar) {
        info.found = true;
        info.text = "```objc\n" + Trim(tg.local->type + (tg.local->type.empty() || tg.local->type.back() == '*' ? "" : " ") +
                                       tg.local->name) +
                    "\n```\n\nlocal variable";
        return info;
    }
    if (tg.hits.empty()) return info;
    // The documented declaration, else the first.
    const Hit *best = &tg.hits[0];
    for (const Hit &h : tg.hits) {
        if (!h.d->doc.empty()) {
            best = &h;
            break;
        }
    }
    info.found = true;
    info.text = HoverText(*best->d, best->path);
    return info;
}

ObjcLspSignatureHelp ObjcLspSignatureAt(const ObjcLspDocument &doc, int line, int col) {
    ObjcLspSignatureHelp sh;
    const int k = TokensBefore(doc, OffsetOf(doc, line, col));
    const Stream &s = doc.s;
    const MessageCtx mc = MessageAround(doc, k);
    if (mc.found && mc.recv_end >= 0 && !mc.parts.empty() && s.Is(mc.part_toks[0] + 1, ":")) {
        std::string typed;
        for (const std::string &p : mc.parts) typed += p + ":";
        std::vector<const Decl *> cands;
        auto consider = [&](const Decl &d) {
            if (d.kind == DK::Method && StartsWith(d.name, typed)) cands.push_back(&d);
        };
        if (!mc.recv.cls.empty()) {
            ForEachMember(&doc, mc.recv.cls, [&](const Hit &h, const std::string &) {
                if (h.d->class_member == mc.recv.is_class) consider(*h.d);
            });
        }
        if (cands.empty()) {
            ForEachFile(&doc, [&](const FileDecls &fd, const std::string &) {
                for (const Decl &d : fd.decls) consider(d);
                return cands.size() < 50;
            });
        }
        if (cands.empty()) return sh;
        // The exact selector, else the shortest that goes on.
        const Decl *best = cands[0];
        for (const Decl *d : cands) {
            if (d->name == typed) {
                best = d;
                break;
            }
            if (d->name.size() < best->name.size()) best = d;
        }
        sh.found = true;
        std::string label = std::string(best->class_member ? "+ (" : "- (") + best->type + ")";
        for (size_t i = 0; i < best->params.size(); i++) {
            const Param &p = best->params[i];
            const std::string part = p.keyword + ":(" + p.type + ")" + p.name;
            if (i) label += " ";
            label += part;
            sh.params.push_back(part);
        }
        if (best->variadic) label += ", ...";
        sh.label = label;
        sh.documentation = RenderDoc(best->doc);
        sh.active_param = static_cast<int>(mc.parts.size()) - 1;
        return sh;
    }
    // A C function call.
    const int open = OpenBracketBefore(doc, k, "(");
    if (open <= 0 || s.T(open - 1).kind != TK::Ident) return sh;
    const std::string fname = s.T(open - 1).text;
    for (const Hit &h : FindByName(&doc, fname)) {
        if (h.d->kind != DK::Function) continue;
        const Decl &d = *h.d;
        sh.found = true;
        std::string label = d.type + (d.type.empty() || d.type.back() == '*' ? "" : " ") + d.name + "(";
        for (size_t i = 0; i < d.params.size(); i++) {
            const Param &p = d.params[i];
            std::string part = p.type;
            if (!p.name.empty() && part.find(p.name) == std::string::npos) {
                part += (part.empty() || part.back() == '*' ? "" : " ") + p.name;
            }
            if (i) label += ", ";
            label += part;
            sh.params.push_back(part);
        }
        if (d.variadic) label += d.params.empty() ? "..." : ", ...";
        sh.label = label + ")";
        sh.documentation = RenderDoc(d.doc);
        int commas = 0;
        for (int i = open + 1; i < k; i++) {
            const int m = s.Match(i);
            if ((s.Is(i, "(") || s.Is(i, "[") || s.Is(i, "{")) && m > i && m < k) {
                i = m;
                continue;
            }
            if (s.Is(i, ",")) commas++;
        }
        sh.active_param = commas;
        return sh;
    }
    return sh;
}

std::vector<ObjcLspLocation> ObjcLspDefinition(const ObjcLspDocument &doc, int line, int col) {
    std::vector<ObjcLspLocation> out;
    const int k = TokenAt(doc, line, col);
    if (k < 0) return out;
    // `#import "x.h"` is no token: the line itself.
    const Target tg = Resolve(doc, k);
    if (tg.kind == Target::LocalVar) {
        out.push_back({"", {tg.local->line, tg.local->col, tg.local->line, tg.local->col + static_cast<int>(tg.local->name.size())}});
        return out;
    }
    std::set<std::string> seen;
    for (const Hit &h : tg.hits) {
        if (h.builtin) continue;
        const ObjcLspRange r = NameRange(*h.d);
        const std::string key = h.path + ":" + std::to_string(r.line) + ":" + std::to_string(r.col);
        if (!seen.insert(key).second) continue;
        out.push_back({h.path, r});
    }
    return out;
}

namespace {

// Whether two resolved targets name the same thing.
bool SameTarget(const Target &a, const Target &b) {
    if (a.kind == Target::LocalVar || b.kind == Target::LocalVar) return a.local && a.local == b.local;
    const bool a_member = a.kind == Target::Selector || a.kind == Target::Member;
    const bool b_member = b.kind == Target::Selector || b.kind == Target::Member;
    if (a_member != b_member) return false;
    if (a.name != b.name) return false;
    if (a_member && !a.cls.empty() && !b.cls.empty() && a.cls != b.cls) {
        // A subclass's receiver sends the same message: same if either declares it for the other.
        bool shared = false;
        for (const Hit &ha : a.hits) {
            for (const Hit &hb : b.hits) shared = shared || ha.d == hb.d;
        }
        return shared;
    }
    return true;
}

}  // namespace

std::vector<ObjcLspReference> ObjcLspReferences(const ObjcLspDocument &doc, int line, int col) {
    std::vector<ObjcLspReference> out;
    const int k = TokenAt(doc, line, col);
    if (k < 0 || doc.s.T(k).kind != TK::Ident) return out;
    const Stream &s = doc.s;
    const std::string &word = s.T(k).text;
    const Target tg = Resolve(doc, k);
    if (tg.kind == Target::None) return out;
    int from = 0, to = s.n() - 1;
    if (tg.kind == Target::LocalVar) {
        // The local's scope: from its declaration (a parameter's: the method header) to the scope's end.
        from = 0;
        to = tg.local->scope_end;
    }
    for (int i = from; i <= to && i < s.n(); i++) {
        const Token &t = s.T(i);
        if (t.kind != TK::Ident || t.text != word) continue;
        const Target other = i == k ? tg : Resolve(doc, i);
        if (!SameTarget(tg, other)) continue;
        ObjcLspReference r;
        r.range = {t.line, t.col, t.end_line, t.end_col};
        if (tg.kind == Target::LocalVar) {
            r.is_definition = t.line == tg.local->line && t.col == tg.local->col;
        } else {
            for (const Decl &d : doc.decls->decls) {
                if (d.line == t.line && d.col == t.col) r.is_definition = true;
            }
            // A selector's later keyword parts in its own declaration.
            for (const Decl &d : doc.decls->decls) {
                if (d.kind == DK::Method && Contains(d, t.line, t.col) && !d.definition) r.is_definition = true;
            }
        }
        out.push_back(r);
    }
    return out;
}

ObjcLspRenameTarget ObjcLspPrepareRename(const ObjcLspDocument &doc, int line, int col) {
    ObjcLspRenameTarget rt;
    const int k = TokenAt(doc, line, col);
    if (k < 0) return rt;
    const Token &t = doc.s.T(k);
    if (t.kind != TK::Ident || IsReserved(t.text)) return rt;
    for (const char *w : kKeywords) {
        if (t.text == w) return rt;
    }
    const Target tg = Resolve(doc, k);
    if (tg.kind == Target::None) return rt;
    if (tg.kind != Target::LocalVar) {
        // Foundation's names are not the workspace's to rename.
        if (tg.hits.empty()) return rt;
        for (const Hit &h : tg.hits) {
            if (h.builtin) return rt;
        }
    }
    rt.found = true;
    rt.range = {t.line, t.col, t.end_line, t.end_col};
    rt.placeholder = t.text;
    return rt;
}

std::vector<ObjcLspTextEdit> ObjcLspRename(const ObjcLspDocument &doc, int line, int col, const std::string &new_name,
                                           std::string *error) {
    std::vector<ObjcLspTextEdit> edits;
    const ObjcLspRenameTarget rt = ObjcLspPrepareRename(doc, line, col);
    if (!rt.found) {
        *error = "nothing to rename here";
        return edits;
    }
    bool ok = !new_name.empty() && IsIdentStart(static_cast<unsigned char>(new_name[0]));
    for (const char c : new_name) ok = ok && IsIdentChar(static_cast<unsigned char>(c));
    if (!ok || IsReserved(new_name)) {
        *error = "`" + new_name + "` is not a valid identifier";
        return edits;
    }
    for (const ObjcLspReference &r : ObjcLspReferences(doc, line, col)) edits.push_back({r.range, new_name});
    return edits;
}

std::vector<ObjcLspSymbol> ObjcLspSymbols(const ObjcLspDocument &doc) {
    std::vector<ObjcLspSymbol> out;
    int container = -1, owner = -1;  // the open @interface/@implementation/@protocol; the open enum/struct
    for (const Decl &d : doc.decls->decls) {
        if (d.kind == DK::Macro) continue;
        ObjcLspSymbol sym;
        sym.name = d.kind == DK::Category ? d.name + "(" + d.category + ")" : d.name;
        if (d.kind == DK::Method) sym.name = std::string(d.class_member ? "+" : "-") + d.name;
        sym.detail = d.kind == DK::Method || d.kind == DK::Property || d.kind == DK::Ivar || d.kind == DK::Variable
                         ? d.type
                         : (d.kind == DK::Class && !d.super_name.empty() ? ": " + d.super_name : std::string());
        if (d.kind == DK::Class && d.definition) sym.detail = "implementation";
        sym.kind = SymbolKind(d);
        sym.range = {d.start_line, d.start_col, d.last_line, d.last_col};
        sym.sel_range = NameRange(d);
        if (d.kind == DK::Class || d.kind == DK::Category || d.kind == DK::Protocol) {
            container = static_cast<int>(out.size());
            owner = -1;
        } else if (d.kind == DK::Enum || d.kind == DK::Struct) {
            owner = static_cast<int>(out.size());
        }
        if ((d.kind == DK::EnumConst || d.kind == DK::Field) && owner >= 0) {
            sym.parent = owner;
        } else if (container >= 0 && (d.kind == DK::Method || d.kind == DK::Property || d.kind == DK::Ivar) &&
                   PosLE(out[static_cast<size_t>(container)].range.line, out[static_cast<size_t>(container)].range.col,
                         d.line, d.col) &&
                   PosLE(d.line, d.col, out[static_cast<size_t>(container)].range.end_line,
                         out[static_cast<size_t>(container)].range.end_col)) {
            sym.parent = container;
        }
        out.push_back(sym);
    }
    return out;
}

std::vector<ObjcLspFold> ObjcLspFolds(const ObjcLspDocument &doc) {
    std::vector<ObjcLspFold> out;
    const Stream &s = doc.s;
    for (int i = 0; i < s.n(); i++) {
        const Token &t = s.T(i);
        if (!(t.text == "{" || t.text == "(" || t.text == "[") || t.kind != TK::Punct) continue;
        const int m = s.Match(i);
        if (m <= i) continue;
        const int a = t.line, b = s.T(m).line;
        if (b > a) out.push_back({a, b - 1 > a ? b - 1 : b, ""});
    }
    for (const Decl &d : doc.decls->decls) {
        if ((d.kind == DK::Class || d.kind == DK::Category || d.kind == DK::Protocol) && d.last_line > d.start_line) {
            out.push_back({d.start_line, d.last_line - 1 > d.start_line ? d.last_line - 1 : d.last_line, ""});
        }
    }
    // Comment runs and block comments, import runs.
    int run_start = -1, run_end = -1, imp_start = -1, imp_end = -1;
    auto flush = [&](int &a, int &b, const char *kind) {
        if (a >= 0 && b > a) out.push_back({a, b, kind});
        a = b = -1;
    };
    int prev_line = -1;
    for (const Token &t : s.toks) {
        const bool first_on_line = t.line != prev_line;
        prev_line = t.end_line;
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
        const bool import = t.kind == TK::Preproc && (t.text.find("import") != std::string::npos ||
                                                      t.text.find("include") != std::string::npos) &&
                            t.text.find_first_of("<\"") != std::string::npos;
        if (import) {
            if (imp_start >= 0 && t.line <= imp_end + 2) {
                imp_end = t.line;
            } else {
                flush(imp_start, imp_end, "imports");
                imp_start = imp_end = t.line;
            }
        } else if (first_on_line && !IsComment(t)) {
            flush(imp_start, imp_end, "imports");
        }
    }
    flush(run_start, run_end, "comment");
    flush(imp_start, imp_end, "imports");
    std::sort(out.begin(), out.end(), [](const ObjcLspFold &a, const ObjcLspFold &b) {
        return a.start_line != b.start_line ? a.start_line < b.start_line : a.end_line > b.end_line;
    });
    // One fold per start line (the widest).
    std::vector<ObjcLspFold> uniq;
    for (const ObjcLspFold &f : out) {
        if (!uniq.empty() && uniq.back().start_line == f.start_line) continue;
        uniq.push_back(f);
    }
    return uniq;
}

// --- Formatting ------------------------------------------------------------------------------

bool ObjcLspCanFormat() { return !FindTool("MEP_CLANG_FORMAT", "clang-format").empty(); }

std::string ObjcLspFormatText(const std::string &text, std::string *error, const std::string &path) {
#if defined(_WIN32)
    (void)text;
    (void)path;
    *error = "clang-format is not available on this platform";
    return std::string();
#else
    const std::string cf = FindTool("MEP_CLANG_FORMAT", "clang-format");
    if (cf.empty()) {
        *error = "clang-format: not on PATH (or in MEP_CLANG_FORMAT)";
        return std::string();
    }
    char dir_tmpl[] = "/tmp/mep-objc-format-XXXXXX";
    if (!mkdtemp(dir_tmpl)) {
        *error = "clang-format: cannot create a temporary directory";
        return std::string();
    }
    const std::string in_path = std::string(dir_tmpl) + "/in";
    const std::string err_path = std::string(dir_tmpl) + "/err";
    {
        std::ofstream o(in_path, std::ios::binary);
        o << text;
    }
    // The file's own name: clang-format finds the project's .clang-format by it, and reads .h by content.
    const std::string name = path.empty() ? std::string("input.m") : Canonical(path);
    const std::string cmd = ShellQuote(cf) + " --assume-filename=" + ShellQuote(name) + " < " + ShellQuote(in_path) +
                            " 2> " + ShellQuote(err_path);
    int status = -1;
    const std::string result = RunCapture(cmd, &status);
    bool ok = false;
    const std::string err = ReadWhole(err_path, &ok);
    unlink(in_path.c_str());
    unlink(err_path.c_str());
    rmdir(dir_tmpl);
    if (status < 0 || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        const std::string first = SplitLines(err)[0];
        *error = "clang-format: " + (first.empty() ? std::string("failed") : first);
        return std::string();
    }
    error->clear();
    return result;
#endif
}

std::vector<ObjcLspTextEdit> ObjcLspFormat(const std::vector<std::string> &lines, std::string *error,
                                           const std::string &path) {
    std::vector<ObjcLspTextEdit> edits;
    const std::string formatted = ObjcLspFormatText(JoinLines(lines), error, path);
    if (!error->empty()) return edits;
    std::vector<std::string> out = SplitLines(formatted);
    if (!out.empty() && out.back().empty() && !(lines.size() > 0 && lines.back().empty())) out.pop_back();
    if (out.empty()) out.emplace_back();
    const size_t common = std::min(out.size(), lines.size());
    for (size_t i = 0; i < common; i++) {
        std::string old = lines[i];
        if (!old.empty() && old.back() == '\r') old.pop_back();
        if (out[i] == old) continue;
        edits.push_back({{static_cast<int>(i), 0, static_cast<int>(i), static_cast<int>(old.size())}, out[i]});
    }
    if (out.size() < lines.size()) {
        const int keep = static_cast<int>(out.size()) - 1;
        const int last = static_cast<int>(lines.size()) - 1;
        edits.push_back({{keep, static_cast<int>(out[static_cast<size_t>(keep)].size()), last,
                          static_cast<int>(lines[static_cast<size_t>(last)].size())},
                         ""});
    } else if (out.size() > lines.size()) {
        const int last = static_cast<int>(lines.size()) - 1;
        std::string add;
        for (size_t i = lines.size(); i < out.size(); i++) add += "\n" + out[i];
        edits.push_back({{last, static_cast<int>(lines[static_cast<size_t>(last)].size()), last,
                          static_cast<int>(lines[static_cast<size_t>(last)].size())},
                         add});
    }
    return edits;
}

std::string ObjcLspRunCommand(const std::string &file) {
    const std::string src = Canonical(file);
    const char *xdg = std::getenv("XDG_CACHE_HOME");
    const char *home = std::getenv("HOME");
    const std::string cache = xdg && *xdg ? std::string(xdg) : std::string(home ? home : "/tmp") + "/.cache";
    const std::string dir = cache + "/mep/objc/" + std::to_string(std::hash<std::string>{}(src));
    std::string clang = ClangExe();
    if (clang.empty()) clang = "clang";
    std::string extra;
    if (const char *e = std::getenv("MEP_OBJC_FLAGS")) extra = std::string(" ") + e;
    const std::string bin = dir + "/" + fs::path(src).stem().string();
    // clang reads .m and .mm by their extension; anything else is named Objective-C explicitly
    // (then `-x none`, so that object files and libraries in MEP_OBJC_FLAGS stay what they are).
    const std::string ext = ExtOf(src);
    const std::string source = ext == "m" || ext == "mm" ? ShellQuote(src) : "-x objective-c " + ShellQuote(src) + " -x none";
    return "mkdir -p " + ShellQuote(dir) + " && " + ShellQuote(clang) + " " + source + " " + ObjcFlags(true) +
           IncludeFlags(fs::path(src).parent_path().string()) + extra + " -o " +
           ShellQuote(bin) + " && " + ShellQuote(bin);
}
