// The analysis half of mep's own Dart language server (dart_lsp.h). The
// document is read twice: tree-sitter-dart (grammars/tree-sitter-dart) for
// syntax errors, and a token walk of our own for everything else --
// declarations with their dartdoc comments, imports, locals and their
// scopes -- since tree-sitter-dart keeps a function's signature and body as
// unrelated siblings and has no call node. The same walk reads the
// workspace, MEP_DART_PATH and the libraries a document imports (packages
// through .dart_tool/package_config.json, the SDK's dart: libraries) into
// the index that completion, hover and definition search.
#include "dart_lsp.h"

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

#include "json.h"

extern "C" const TSLanguage *tree_sitter_dart(void);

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

// Dart's reserved words (they never name a declaration), plus the few
// built-in identifiers that start a statement rather than a type.
bool IsReserved(std::string_view w) {
    static const std::unordered_set<std::string_view> k = {
        "assert", "break", "case", "catch", "class", "const", "continue", "default", "do", "else", "enum",
        "extends", "false", "final", "finally", "for", "if", "in", "is", "new", "null", "rethrow", "return",
        "super", "switch", "this", "throw", "true", "try", "var", "void", "while", "with", "await", "yield",
    };
    return k.count(w) > 0;
}

const char *const kKeywords[] = {
    "abstract", "as", "assert", "async", "await", "base", "break", "case", "catch", "class", "const", "continue",
    "covariant", "default", "deferred", "do", "dynamic", "else", "enum", "export", "extends", "extension",
    "external", "factory", "false", "final", "finally", "for", "Function", "get", "hide", "if", "implements",
    "import", "in", "interface", "is", "late", "library", "mixin", "new", "null", "on", "operator", "part",
    "required", "rethrow", "return", "sealed", "set", "show", "static", "super", "switch", "sync", "this",
    "throw", "true", "try", "typedef", "var", "void", "when", "while", "with", "yield",
};

// dart:core's names, for completion when the SDK's sources are not found.
const char *const kCoreNames[] = {
    "BigInt", "bool", "Comparable", "DateTime", "double", "Duration", "Enum", "Error", "Exception", "Function",
    "Future", "int", "Iterable", "Iterator", "List", "Map", "MapEntry", "Never", "Null", "num", "Object",
    "Pattern", "Record", "RegExp", "Runes", "Set", "Sink", "StackTrace", "Stopwatch", "Stream", "String",
    "StringBuffer", "Symbol", "Type", "Uri", "ArgumentError", "RangeError", "StateError", "FormatException",
    "UnimplementedError", "UnsupportedError", "print", "identical", "identityHashCode",
};

// --- The lexer ------------------------------------------------------------------------------

enum class TK { Ident, Number, String, Punct, Comment, Doc };

struct Token {
    TK kind = TK::Punct;
    std::string text;
    int line = 0, col = 0, end_line = 0, end_col = 0;
    size_t off = 0, end_off = 0;
    bool interp = false;  // an identifier or expression token inside a string interpolation
};

class Lexer {
public:
    explicit Lexer(std::string_view text) : s_(text) {}

    std::vector<Token> Run() {
        if (StartsWith(s_, "#!")) {
            while (p_ < s_.size() && s_[p_] != '\n') Adv();
        }
        Tokens(false, 0);
        return std::move(out_);
    }

private:
    std::string_view s_;
    size_t p_ = 0;
    int line_ = 0, col_ = 0;
    std::vector<Token> out_;

    char At(size_t k) const { return p_ + k < s_.size() ? s_[p_ + k] : '\0'; }
    void Adv() {
        if (p_ >= s_.size()) return;
        if (s_[p_] == '\n') {
            line_++;
            col_ = 0;
        } else {
            col_++;
        }
        p_++;
    }
    void Emit(TK kind, size_t start, int line, int col, bool interp) {
        Token t;
        t.kind = kind;
        t.text = std::string(s_.substr(start, p_ - start));
        t.line = line;
        t.col = col;
        t.end_line = line_;
        t.end_col = col_;
        t.off = start;
        t.end_off = p_;
        t.interp = interp;
        out_.push_back(std::move(t));
    }

    // Lexes tokens; inside an interpolation (`interp`), stops at the `}` that closes it.
    void Tokens(bool interp, int depth) {
        if (depth > 64) return;  // pathologically nested interpolations
        int braces = 0;
        while (p_ < s_.size()) {
            const char c = s_[p_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f') {
                Adv();
                continue;
            }
            const size_t start = p_;
            const int line = line_, col = col_;
            if (c == '/' && At(1) == '/') {
                const bool doc = At(2) == '/' && At(3) != '/';
                while (p_ < s_.size() && s_[p_] != '\n') Adv();
                Emit(doc ? TK::Doc : TK::Comment, start, line, col, interp);
                continue;
            }
            if (c == '/' && At(1) == '*') {
                const bool doc = At(2) == '*' && At(3) != '/';
                Adv();
                Adv();
                int nest = 1;
                while (p_ < s_.size() && nest > 0) {
                    if (s_[p_] == '/' && At(1) == '*') {
                        nest++;
                        Adv();
                    } else if (s_[p_] == '*' && At(1) == '/') {
                        nest--;
                        Adv();
                    }
                    Adv();
                }
                Emit(doc ? TK::Doc : TK::Comment, start, line, col, interp);
                continue;
            }
            if ((c == 'r' || c == 'R') && (At(1) == '\'' || At(1) == '"')) {
                Adv();
                String(start, line, col, true, interp, depth);
                continue;
            }
            if (c == '\'' || c == '"') {
                String(start, line, col, false, interp, depth);
                continue;
            }
            if (IsIdentStart(static_cast<unsigned char>(c))) {
                while (p_ < s_.size() && IsIdentChar(static_cast<unsigned char>(s_[p_]))) Adv();
                Emit(TK::Ident, start, line, col, interp);
                continue;
            }
            if (std::isdigit(static_cast<unsigned char>(c)) || (c == '.' && std::isdigit(static_cast<unsigned char>(At(1))))) {
                if (c == '0' && (At(1) == 'x' || At(1) == 'X')) {
                    Adv();
                    Adv();
                    while (p_ < s_.size() && (std::isxdigit(static_cast<unsigned char>(s_[p_])) || s_[p_] == '_')) Adv();
                } else {
                    while (p_ < s_.size()) {
                        const char d = s_[p_];
                        if (std::isdigit(static_cast<unsigned char>(d)) || d == '_') {
                            Adv();
                        } else if (d == '.' && std::isdigit(static_cast<unsigned char>(At(1)))) {
                            Adv();
                        } else if ((d == 'e' || d == 'E') &&
                                   (std::isdigit(static_cast<unsigned char>(At(1))) ||
                                    ((At(1) == '+' || At(1) == '-') && std::isdigit(static_cast<unsigned char>(At(2)))))) {
                            Adv();
                            Adv();
                        } else {
                            break;
                        }
                    }
                }
                Emit(TK::Number, start, line, col, interp);
                continue;
            }
            if (interp && c == '{') braces++;
            if (interp && c == '}') {
                if (braces == 0) return;  // the interpolation's own `}`: the caller consumes it
                braces--;
            }
            static const char *const kOps[] = {
                ">>>=", "...?", "?..", "...", ">>>", "<<=", ">>=", "~/=", "?\?=", "==", "!=", "<=", ">=", "=>", "&&",
                "||", "??", "?.", "..", "++", "--", "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=", "<<", ">>", "~/",
            };
            size_t len = 1;
            for (const char *op : kOps) {
                const size_t n = std::strlen(op);
                if (s_.substr(p_, n) == op) {
                    len = n;
                    break;
                }
            }
            for (size_t k = 0; k < len; k++) Adv();
            Emit(TK::Punct, start, line, col, interp);
        }
    }

    // A string literal from its quote (p_), `start` at its `r` when raw. Interpolations come out as
    // their own tokens between the string's pieces.
    void String(size_t start, int line, int col, bool raw, bool interp, int depth) {
        const char q = s_[p_];
        const bool triple = At(1) == q && At(2) == q;
        for (int k = 0; k < (triple ? 3 : 1); k++) Adv();
        size_t piece = start;
        int pl = line, pc = col;
        while (p_ < s_.size()) {
            const char c = s_[p_];
            if (!triple && c == '\n') break;  // unterminated: the line ends it
            if (!raw && c == '\\') {
                Adv();
                Adv();
                continue;
            }
            if (c == q && (!triple || (At(1) == q && At(2) == q))) {
                for (int k = 0; k < (triple ? 3 : 1); k++) Adv();
                break;
            }
            if (!raw && c == '$' && At(1) == '{') {
                Adv();
                Adv();
                Emit(TK::String, piece, pl, pc, interp);
                Tokens(true, depth + 1);
                piece = p_;
                pl = line_;
                pc = col_;
                if (p_ < s_.size() && s_[p_] == '}') Adv();
                continue;
            }
            if (!raw && c == '$' && (std::isalpha(static_cast<unsigned char>(At(1))) || At(1) == '_')) {
                Adv();
                Emit(TK::String, piece, pl, pc, interp);
                const size_t is = p_;
                const int il = line_, ic = col_;
                while (p_ < s_.size() && (std::isalnum(static_cast<unsigned char>(s_[p_])) || s_[p_] == '_')) Adv();
                Emit(TK::Ident, is, il, ic, true);
                piece = p_;
                pl = line_;
                pc = col_;
                continue;
            }
            Adv();
        }
        Emit(TK::String, piece, pl, pc, interp);
    }
};

// --- Declarations ---------------------------------------------------------------------------

enum class DK {
    Class, Mixin, Enum, Extension, ExtType, Typedef, Function, Method, Getter, Setter, Operator, Constructor,
    Field, Variable, EnumValue,
};

bool IsTypeKind(DK k) {
    return k == DK::Class || k == DK::Mixin || k == DK::Enum || k == DK::Extension || k == DK::ExtType || k == DK::Typedef;
}

const char *KindWord(DK k) {
    switch (k) {
    case DK::Class: return "class";
    case DK::Mixin: return "mixin";
    case DK::Enum: return "enum";
    case DK::Extension: return "extension";
    case DK::ExtType: return "type";
    case DK::Typedef: return "typedef";
    case DK::Function: return "function";
    case DK::Method: return "method";
    case DK::Getter: return "get";
    case DK::Setter: return "set";
    case DK::Operator: return "operator";
    case DK::Constructor: return "constructor";
    case DK::Field: return "field";
    case DK::Variable: return "var";
    case DK::EnumValue: return "value";
    }
    return "";
}

struct Param {
    std::string name, type, text;
    bool named = false, optional = false, required = false;
};

struct Decl {
    DK kind = DK::Variable;
    std::string name;       // a named constructor's own name (`fromJson`); an unnamed one's is its class's
    std::string container;  // the enclosing class, mixin, enum, extension or extension type
    std::string ext_on;     // an extension's `on` type
    std::string signature;
    std::string doc;  // the dartdoc comment, comment markers stripped
    std::string type;  // a function's return type, a variable's or getter's type; a typedef's aliased type
    std::vector<Param> params;
    std::vector<std::string> supers;  // superclass, mixins, interfaces, `on` types (base names)
    bool has_params = false, is_static = false, is_factory = false;
    int line = 0, col = 0, end_col = 0;
    int body_end_line = -1;
    int body_open = -1, body_close = -1;  // token indexes of the body (document only); `=>` bodies end at `;`
    int depth = 0;
};

std::string Qualified(const Decl &d) {
    if (d.container.empty()) return d.name;
    if (d.kind == DK::Constructor && d.name == d.container) return d.name;
    return d.container + "." + d.name;
}

struct Import {
    std::string uri, prefix;
    bool is_export = false;
};

struct FileDecls {
    std::string path, real;
    std::vector<Decl> decls;
    std::vector<Import> imports;
    std::vector<std::string> parts;
    std::unordered_map<std::string, std::vector<int>> by_name, by_container;

    void BuildMaps() {
        by_name.clear();
        by_container.clear();
        for (size_t i = 0; i < decls.size(); i++) {
            by_name[decls[i].name].push_back(static_cast<int>(i));
            if (!decls[i].container.empty()) by_container[decls[i].container].push_back(static_cast<int>(i));
        }
    }
};

struct Local {
    std::string name, type;
    int decl_tok = 0;
    int scope_s = 0, scope_e = 0;  // token range the name is visible in
    int init_s = -1, init_e = -1;  // the initializer's tokens, when the type is inferred
    bool param = false;
    bool element = false;  // `for (final x in xs)`: the type is xs's element type
};

// The dartdoc text of a run of `///` lines or one `/** */` block.
std::string DocBody(const std::string &raw) {
    std::string out;
    if (StartsWith(raw, "/**")) {
        std::string body = raw.substr(3);
        if (body.size() >= 2 && body.compare(body.size() - 2, 2, "*/") == 0) body.resize(body.size() - 2);
        std::istringstream in(body);
        std::string l;
        while (std::getline(in, l)) {
            std::string t = l;
            size_t k = 0;
            while (k < t.size() && (t[k] == ' ' || t[k] == '\t')) k++;
            if (k < t.size() && t[k] == '*') {
                t = t.substr(k + 1);
                if (!t.empty() && t[0] == ' ') t.erase(0, 1);
            } else {
                t = Trim(t);
            }
            out += t + "\n";
        }
    } else {
        std::istringstream in(raw);
        std::string l;
        while (std::getline(in, l)) {
            std::string t = Trim(l);
            if (StartsWith(t, "///")) t = t.substr(3);
            if (!t.empty() && t[0] == ' ') t.erase(0, 1);
            out += t + "\n";
        }
    }
    while (!out.empty() && (out.back() == '\n' || out.back() == ' ')) out.pop_back();
    while (!out.empty() && out.front() == '\n') out.erase(0, 1);
    return out;
}

std::string StringValue(const std::string &lit) {
    std::string s = lit;
    if (!s.empty() && (s[0] == 'r' || s[0] == 'R')) s.erase(0, 1);
    if (s.size() >= 6 && (StartsWith(s, "'''") || StartsWith(s, "\"\"\""))) return s.substr(3, s.size() - 6);
    if (s.size() >= 2) return s.substr(1, s.size() - 2);
    return s;
}

// The name a type is looked up by: `List<int>?` -> List, `ffi.Pointer<T>` -> Pointer.
std::string BaseName(const std::string &type) {
    std::string t = Trim(type);
    const size_t lt = t.find('<');
    if (lt != std::string::npos) t = t.substr(0, lt);
    while (!t.empty() && (t.back() == '?' || t.back() == ' ' || t.back() == '*')) t.pop_back();
    const size_t dot = t.rfind('.');
    if (dot != std::string::npos) t = t.substr(dot + 1);
    return Trim(t);
}

// The type arguments of `Map<String, List<int>>?`: {"String", "List<int>"}.
std::vector<std::string> TypeArgs(const std::string &type) {
    std::vector<std::string> out;
    const size_t lt = type.find('<');
    if (lt == std::string::npos) return out;
    int depth = 0;
    std::string cur;
    for (size_t i = lt + 1; i < type.size(); i++) {
        const char c = type[i];
        if (c == '<' || c == '(') depth++;
        if (c == ')') depth--;
        if (c == '>') {
            if (depth == 0) break;
            depth--;
        }
        if (c == ',' && depth == 0) {
            out.push_back(Trim(cur));
            cur.clear();
            continue;
        }
        cur += c;
    }
    if (!Trim(cur).empty()) out.push_back(Trim(cur));
    return out;
}

// The bracket structure: match[i] is the index of the bracket closing (or opening) token i, -1 for
// anything else or an unmatched one; encl[i] the innermost bracket enclosing token i, -1 at the top.
void MatchBrackets(const std::vector<Token> &toks, std::vector<int> *match, std::vector<int> *encl) {
    match->assign(toks.size(), -1);
    encl->assign(toks.size(), -1);
    std::vector<int> stack;
    for (size_t i = 0; i < toks.size(); i++) {
        const Token &t = toks[i];
        (*encl)[i] = stack.empty() ? -1 : stack.back();
        if (t.kind != TK::Punct || t.text.size() != 1) continue;
        const char c = t.text[0];
        if (c == '(' || c == '[' || c == '{') {
            stack.push_back(static_cast<int>(i));
        } else if (c == ')' || c == ']' || c == '}') {
            const char want = c == ')' ? '(' : c == ']' ? '[' : '{';
            // Close the nearest matching opener; unmatched ones in between are dropped.
            for (size_t k = stack.size(); k-- > 0;) {
                if (toks[static_cast<size_t>(stack[k])].text[0] == want) {
                    (*match)[static_cast<size_t>(stack[k])] = static_cast<int>(i);
                    (*match)[i] = stack[k];
                    stack.resize(k);
                    break;
                }
            }
            (*encl)[i] = stack.empty() ? -1 : stack.back();
        }
    }
}

bool IsP(const Token &t, const char *s) { return t.kind == TK::Punct && t.text == s; }
bool IsW(const Token &t, const char *s) { return t.kind == TK::Ident && t.text == s; }
bool IsComment(const Token &t) { return t.kind == TK::Comment || t.kind == TK::Doc; }

class Extractor {
public:
    Extractor(std::string_view text, const std::vector<Token> &toks, const std::vector<int> &match, FileDecls *fd,
              bool document)
        : text_(text), toks_(toks), match_(match), fd_(fd), document_(document) {}

    std::vector<Local> locals;

    void Run() {
        Members(0, N(), "", Ctx::Top, 0);
        if (document_) {
            for (size_t i = 0; i < fd_->decls.size(); i++) {
                const Decl d = fd_->decls[i];
                if (d.body_open < 0) continue;
                for (const Param &p : d.params) {
                    if (p.name.empty()) continue;
                    Local l;
                    l.name = p.name;
                    l.type = p.type;
                    l.param = true;
                    l.decl_tok = FindNameTok(d, p.name);
                    l.scope_s = d.body_open;
                    l.scope_e = d.body_close;
                    if (l.type.empty() && d.kind == DK::Constructor) l.type = FieldType(d.container, p.name);
                    locals.push_back(l);
                }
                Locals(d.body_open, d.body_close);
            }
        }
    }

private:
    enum class Ctx { Top, Class, Enum, Extension };
    std::string_view text_;
    const std::vector<Token> &toks_;
    const std::vector<int> &match_;
    FileDecls *fd_;
    bool document_;

    int N() const { return static_cast<int>(toks_.size()); }
    const Token &T(int i) const { return toks_[static_cast<size_t>(i)]; }
    int Match(int i) const { return i >= 0 && i < N() ? match_[static_cast<size_t>(i)] : -1; }

    // The next non-comment token at or after i (N() at the end).
    int Sig(int i) const {
        while (i < N() && IsComment(T(i))) i++;
        return i;
    }
    int Next(int i) const { return Sig(i + 1); }

    std::string Src(int a, int b_excl) const {
        if (a >= b_excl || a < 0 || b_excl > N()) return std::string();
        const size_t s = T(a).off, e = T(b_excl - 1).end_off;
        return Collapse(text_.substr(s, e - s));
    }
    // Source text of tokens [a, b) with comments left out.
    std::string SrcNoComments(int a, int b_excl) const {
        std::string out;
        int k = a;
        while (k < b_excl) {
            if (IsComment(T(k))) {
                k++;
                continue;
            }
            int e = k;
            while (e < b_excl && !IsComment(T(e))) e++;
            if (!out.empty()) out += ' ';
            out += Src(k, e);
            k = e;
        }
        return out;
    }

    // Skips `<...>` starting at i (a `<`); returns the index after it.
    int SkipAngles(int i, int limit) const {
        int depth = 0;
        for (int k = i; k < limit; k++) {
            const Token &t = T(k);
            if (t.kind != TK::Punct) continue;
            if (t.text == "<") depth++;
            else if (t.text == ">") depth--;
            else if (t.text == ">>") depth -= 2;
            else if (t.text == ">>>") depth -= 3;
            else if (t.text == "(" || t.text == "[") {
                if (Match(k) > k) k = Match(k);
                continue;
            } else if (t.text == "{" || t.text == ";" || t.text == "=" || t.text == "=>") {
                return k;
            }
            if (depth <= 0) return k + 1;
        }
        return limit;
    }

    // Skips to the `;` (or `,` when `comma`) ending an expression at this level; returns its index.
    int SkipExpr(int i, int limit, bool comma) const {
        for (int k = i; k < limit; k++) {
            const Token &t = T(k);
            if (t.kind != TK::Punct) continue;
            if (t.text == "(" || t.text == "[" || t.text == "{") {
                if (Match(k) > k) {
                    k = Match(k);
                    continue;
                }
                return k;
            }
            if (t.text == ")" || t.text == "]" || t.text == "}") return k;
            if (t.text == ";" || (comma && t.text == ",")) return k;
        }
        return limit;
    }

    int FindNameTok(const Decl &d, const std::string &name) const {
        int from = 0;
        for (int k = 0; k < N(); k++) {
            if (T(k).line == d.line) {
                from = k;
                break;
            }
        }
        for (int k = from; k < N() && k < d.body_open; k++) {
            if (T(k).kind == TK::Ident && T(k).text == name) return k;
        }
        return d.body_open;
    }

    std::string FieldType(const std::string &cls, const std::string &name) const {
        for (const Decl &d : fd_->decls) {
            if (d.container == cls && d.name == name && (d.kind == DK::Field || d.kind == DK::Getter)) return d.type;
        }
        return std::string();
    }

    Decl Make(DK kind, int name_tok, const std::string &container, const std::string &doc, int depth) const {
        Decl d;
        d.kind = kind;
        d.container = container;
        d.doc = doc;
        d.depth = depth;
        if (name_tok >= 0 && name_tok < N()) {
            const Token &t = T(name_tok);
            d.name = t.text;
            d.line = t.line;
            d.col = t.col;
            d.end_col = t.col + static_cast<int>(t.text.size());
        }
        return d;
    }

    // Parameters between parentheses `open` and `close`.
    std::vector<Param> Params(int open, int close) const {
        std::vector<Param> out;
        if (open < 0 || close <= open) return out;
        Split(open + 1, close, false, false, &out);
        return out;
    }

    void Split(int a, int b, bool named, bool optional, std::vector<Param> *out) const {
        int k = a;
        while (k < b) {
            k = Sig(k);
            if (k >= b) break;
            if ((IsP(T(k), "[") || IsP(T(k), "{")) && Match(k) > k && Match(k) <= b) {
                Split(k + 1, Match(k), IsP(T(k), "{"), true, out);
                k = Match(k) + 1;
                continue;
            }
            int e = k;
            while (e < b && !IsP(T(e), ",")) {
                if ((IsP(T(e), "(") || IsP(T(e), "[") || IsP(T(e), "{")) && Match(e) > e && Match(e) < b) {
                    if (e > k && (IsP(T(e), "[") || IsP(T(e), "{")) && !IsP(T(e - 1), "=") && !IsP(T(e - 1), ":")) {
                        // `int a, [int b]`: the group starts a new segment.
                        break;
                    }
                    e = Match(e);
                }
                e++;
            }
            if (e > k) {
                Param p = OneParam(k, e);
                p.named = named;
                p.optional = optional && !p.required;
                if (!p.name.empty() || !p.text.empty()) out->push_back(p);
            }
            k = e < b && IsP(T(e), ",") ? e + 1 : e;
        }
    }

    Param OneParam(int a, int b) const {
        Param p;
        int k = Sig(a);
        // Annotations.
        while (k < b && IsP(T(k), "@")) {
            k = Next(k);
            while (k < b && (T(k).kind == TK::Ident || IsP(T(k), "."))) k = Next(k);
            if (k < b && IsP(T(k), "(") && Match(k) > k) k = Next(Match(k));
        }
        const int text_s = k;
        int stop = b;
        for (int j = k; j < b; j++) {
            if ((IsP(T(j), "(") || IsP(T(j), "[") || IsP(T(j), "{") || IsP(T(j), "<")) && j > k) {
                if (IsP(T(j), "<")) {
                    j = SkipAngles(j, b) - 1;
                } else if (Match(j) > j) {
                    j = Match(j);
                }
                continue;
            }
            if (IsP(T(j), "=") || IsP(T(j), ":")) {
                stop = j;
                break;
            }
        }
        p.text = SrcNoComments(text_s, b);
        // Modifiers.
        while (k < stop && T(k).kind == TK::Ident &&
               (T(k).text == "required" || T(k).text == "covariant" || T(k).text == "final" || T(k).text == "const" ||
                T(k).text == "var")) {
            if (T(k).text == "required") p.required = true;
            k = Next(k);
        }
        // The name: the last identifier at depth 0 before the default.
        int name_tok = -1;
        for (int j = k; j < stop; j++) {
            if (IsP(T(j), "(") && Match(j) > j && Match(j) < stop) {
                j = Match(j);
                continue;
            }
            if (IsP(T(j), "<")) {
                j = SkipAngles(j, stop) - 1;
                continue;
            }
            if (T(j).kind == TK::Ident) name_tok = j;
        }
        if (name_tok < 0) return p;
        p.name = T(name_tok).text;
        int type_e = name_tok;
        if (type_e - 2 >= k && IsP(T(type_e - 1), ".") && (IsW(T(type_e - 2), "this") || IsW(T(type_e - 2), "super"))) {
            type_e -= 2;
        }
        p.type = SrcNoComments(k, type_e);
        // A function-typed parameter `int f(int x)`.
        if (name_tok + 1 < stop && IsP(T(name_tok + 1), "(")) p.type = "Function";
        return p;
    }

    // A literal or constructor call's type, for a variable declared without one.
    std::string GuessType(int a, int b) const {
        int k = Sig(a);
        if (k >= b) return std::string();
        if (IsW(T(k), "const") || IsW(T(k), "new") || IsW(T(k), "await")) k = Next(k);
        if (k >= b) return std::string();
        const Token &t = T(k);
        if (t.kind == TK::String) return "String";
        if (t.kind == TK::Number) {
            return t.text.find('.') != std::string::npos || (t.text.find_first_of("eE") != std::string::npos &&
                                                             !StartsWith(t.text, "0x") && !StartsWith(t.text, "0X"))
                       ? "double"
                       : "int";
        }
        if (IsW(t, "true") || IsW(t, "false")) return "bool";
        if (IsP(t, "<")) {
            const int e = SkipAngles(k, b);
            const std::string args = Src(k, e);
            if (e < b && IsP(T(e), "[")) return "List" + args;
            if (e < b && IsP(T(e), "{")) return (args.find(',') != std::string::npos ? "Map" : "Set") + args;
            return std::string();
        }
        if (IsP(t, "[")) return "List";
        if (IsP(t, "{")) return "Map";
        if (t.kind == TK::Ident && std::isupper(static_cast<unsigned char>(t.text[0]))) {
            int j = Next(k);
            if (j < b && IsP(T(j), "<")) j = SkipAngles(j, b);
            if (j < b && IsP(T(j), "(")) {
                const int after = Next(Match(j));
                if (after >= b || IsP(T(after), ";") || IsP(T(after), ",")) return t.text;
            }
            if (j < b && IsP(T(j), ".")) {
                const int m = Next(j), call = Next(m);
                if (m < b && call < b && IsP(T(call), "(")) {
                    // `T.named(...)`: a named constructor (lower-case) of T, or a static method of unknown type.
                    for (const Decl &d : fd_->decls) {
                        if (d.container == t.text && d.name == T(m).text) {
                            return d.kind == DK::Constructor ? t.text : d.type;
                        }
                    }
                    return std::string();
                }
                // `T.value`: an enum value or static constant of T.
                for (const Decl &d : fd_->decls) {
                    if (d.container == t.text && d.name == T(m).text) return d.type;
                }
            }
        }
        return std::string();
    }

    void Members(int b, int e, const std::string &container, Ctx ctx, int depth) {
        std::string doc;
        int doc_end_line = -100;
        int i = b;
        while (i < e) {
            const Token &t = T(i);
            if (t.kind == TK::Doc) {
                const std::string body = DocBody(t.text);
                if (t.line > doc_end_line + 1 || StartsWith(t.text, "/**")) doc.clear();
                if (!doc.empty()) doc += "\n";
                doc += body;
                doc_end_line = t.end_line;
                i++;
                continue;
            }
            if (t.kind == TK::Comment) {
                i++;
                continue;
            }
            if (IsP(t, ";")) {
                doc.clear();
                i++;
                continue;
            }
            if (IsP(t, "@")) {
                int k = Next(i);
                while (k < e && (T(k).kind == TK::Ident || IsP(T(k), "."))) k = Next(k);
                if (k < e && IsP(T(k), "(") && Match(k) > k) k = Next(Match(k));
                i = k;
                continue;
            }
            const int next = Declaration(i, e, container, ctx, doc, depth);
            doc.clear();
            i = std::max(next, i + 1);
        }
    }

    int Declaration(int i, int e, const std::string &container, Ctx ctx, const std::string &doc, int depth) {
        const int start = i;
        bool is_static = false, is_factory = false, is_const = false;
        static const std::unordered_set<std::string_view> kMods = {
            "abstract", "base", "interface", "sealed", "static", "external", "late", "const", "covariant", "augment",
            "macro", "inline", "final", "factory",
        };
        while (i < e && T(i).kind == TK::Ident && kMods.count(T(i).text)) {
            // `final` and `const` also start a variable; `final class` is a class modifier.
            if (T(i).text == "static") is_static = true;
            if (T(i).text == "factory") is_factory = true;
            if (T(i).text == "const") is_const = true;
            const int n = Next(i);
            // `final`/`const`/`late` followed by `=`/`;` would be a variable named so: not Dart.
            if (n >= e || IsP(T(n), "(") || IsP(T(n), "=") || IsP(T(n), ";") || IsP(T(n), "<") || IsP(T(n), ".")) break;
            i = n;
        }
        if (i >= e) return e;
        const Token &t = T(i);
        if (t.kind != TK::Ident) {
            // Not a declaration: skip a bracketed group or one token.
            if ((IsP(t, "{") || IsP(t, "(") || IsP(t, "[")) && Match(i) > i) return Match(i) + 1;
            return i + 1;
        }
        const std::string &w = t.text;
        if (ctx == Ctx::Top && (w == "import" || w == "export")) {
            Import im;
            im.is_export = w == "export";
            int k = Next(i);
            if (k < e && T(k).kind == TK::String) im.uri = StringValue(T(k).text);
            const int semi = SkipExpr(i, e, false);
            for (int j = k; j < semi; j++) {
                if (IsW(T(j), "as") && j + 1 < semi) im.prefix = T(j + 1).text;
            }
            if (!im.uri.empty()) fd_->imports.push_back(im);
            return semi + 1;
        }
        if (ctx == Ctx::Top && w == "part") {
            const int k = Next(i);
            if (k < e && T(k).kind == TK::String) fd_->parts.push_back(StringValue(T(k).text));
            return SkipExpr(i, e, false) + 1;
        }
        if (ctx == Ctx::Top && w == "library") return SkipExpr(i, e, false) + 1;
        if (w == "class" || (w == "mixin" && !(Next(i) < e && IsW(T(Next(i)), "class")))) {
            return ClassLike(start, i, e, w == "class" ? DK::Class : DK::Mixin, container, doc, depth);
        }
        if (w == "mixin") return ClassLike(start, Next(i), e, DK::Class, container, doc, depth);
        if (w == "enum") return Enum(start, i, e, container, doc, depth);
        if (w == "extension") {
            const int n = Next(i);
            if (n < e && IsW(T(n), "type")) return ExtType(start, n, e, container, doc, depth);
            return Extension(start, i, e, container, doc, depth);
        }
        if (w == "typedef") return Typedef(start, i, e, container, doc, depth);
        return Member(start, i, e, container, ctx, doc, depth, is_static, is_factory, is_const);
    }

    void SetSignature(Decl *d, int start, int end_excl) const {
        std::string s = SrcNoComments(start, end_excl);
        if (s.size() > 400) s = s.substr(0, 400) + " …";
        d->signature = s;
    }

    // Collects the base names after `extends`/`with`/`implements`/`on` in [a, b).
    std::vector<std::string> Supers(int a, int b) const {
        std::vector<std::string> out;
        bool in_clause = false;
        for (int k = a; k < b; k++) {
            const Token &t = T(k);
            if (IsComment(t)) continue;
            if (IsW(t, "extends") || IsW(t, "with") || IsW(t, "implements") || IsW(t, "on")) {
                in_clause = true;
                continue;
            }
            if (IsP(t, "<")) {
                k = SkipAngles(k, b) - 1;
                continue;
            }
            if (IsP(t, "(") && Match(k) > k) {
                k = Match(k);
                continue;
            }
            if (in_clause && t.kind == TK::Ident) {
                // `prefix.Type`: the last segment.
                int j = k;
                while (j + 2 < b && IsP(T(j + 1), ".") && T(j + 2).kind == TK::Ident) j += 2;
                out.push_back(T(j).text);
                k = j;
                // Until the next `,` or clause keyword.
                in_clause = false;
                for (int m = k + 1; m < b; m++) {
                    if (IsP(T(m), "<")) {
                        m = SkipAngles(m, b) - 1;
                        continue;
                    }
                    if (IsP(T(m), ",")) {
                        in_clause = true;
                        k = m;
                        break;
                    }
                    if (T(m).kind == TK::Ident) {
                        k = m - 1;
                        break;
                    }
                }
            }
        }
        return out;
    }

    int ClassLike(int start, int kw, int e, DK kind, const std::string &container, const std::string &doc, int depth) {
        const int name_tok = Next(kw);
        if (name_tok >= e || T(name_tok).kind != TK::Ident) return name_tok;
        int k = Next(name_tok);
        while (k < e && !IsP(T(k), "{") && !IsP(T(k), ";")) {
            if ((IsP(T(k), "(") || IsP(T(k), "[")) && Match(k) > k) k = Match(k);
            k++;
        }
        Decl d = Make(kind, name_tok, container, doc, depth);
        SetSignature(&d, start, k);
        d.supers = Supers(Next(name_tok), k);
        if (k < e && IsP(T(k), "{") && Match(k) > k) {
            d.body_end_line = T(Match(k)).line;
            fd_->decls.push_back(d);
            Members(k + 1, Match(k), d.name, Ctx::Class, depth + 1);
            return Match(k) + 1;
        }
        fd_->decls.push_back(d);
        return k + 1;
    }

    int Enum(int start, int kw, int e, const std::string &container, const std::string &doc, int depth) {
        const int name_tok = Next(kw);
        if (name_tok >= e || T(name_tok).kind != TK::Ident) return name_tok;
        int k = Next(name_tok);
        while (k < e && !IsP(T(k), "{") && !IsP(T(k), ";")) k++;
        Decl d = Make(DK::Enum, name_tok, container, doc, depth);
        SetSignature(&d, start, k);
        d.supers = Supers(Next(name_tok), k);
        if (k >= e || !IsP(T(k), "{") || Match(k) < k) {
            fd_->decls.push_back(d);
            return k + 1;
        }
        const int close = Match(k);
        d.body_end_line = T(close).line;
        fd_->decls.push_back(d);
        // The values, up to `;` or the end.
        std::string vdoc;
        int j = k + 1;
        while (j < close) {
            const Token &t = T(j);
            if (t.kind == TK::Doc) {
                if (!vdoc.empty()) vdoc += "\n";
                vdoc += DocBody(t.text);
                j++;
                continue;
            }
            if (t.kind == TK::Comment || IsP(t, ",")) {
                j++;
                continue;
            }
            if (IsP(t, "@")) {
                int m = Next(j);
                while (m < close && (T(m).kind == TK::Ident || IsP(T(m), "."))) m = Next(m);
                if (m < close && IsP(T(m), "(") && Match(m) > m) m = Next(Match(m));
                j = m;
                continue;
            }
            if (IsP(t, ";")) {
                Members(j + 1, close, d.name, Ctx::Enum, depth + 1);
                break;
            }
            if (t.kind != TK::Ident) {
                j++;
                continue;
            }
            Decl v = Make(DK::EnumValue, j, d.name, vdoc, depth + 1);
            v.type = d.name;
            v.is_static = true;
            int m = Next(j);
            while (m < close && !IsP(T(m), ",") && !IsP(T(m), ";")) {
                if ((IsP(T(m), "(") || IsP(T(m), "[") || IsP(T(m), "{")) && Match(m) > m) m = Match(m);
                m++;
            }
            SetSignature(&v, j, m);
            fd_->decls.push_back(v);
            vdoc.clear();
            j = m;
        }
        return close + 1;
    }

    int Extension(int start, int kw, int e, const std::string &container, const std::string &doc, int depth) {
        int k = Next(kw);
        int name_tok = -1;
        if (k < e && T(k).kind == TK::Ident && T(k).text != "on") {
            name_tok = k;
            k = Next(k);
        }
        while (k < e && !IsW(T(k), "on") && !IsP(T(k), "{")) k++;
        std::string on;
        if (k < e && IsW(T(k), "on")) {
            int j = Next(k);
            while (j + 2 < e && IsP(T(j + 1), ".") && T(j + 2).kind == TK::Ident) j += 2;
            if (j < e) on = T(j).text;
        }
        while (k < e && !IsP(T(k), "{")) k++;
        Decl d = Make(DK::Extension, name_tok >= 0 ? name_tok : kw, container, doc, depth);
        if (name_tok < 0) d.name = "on " + on;
        d.ext_on = on;
        SetSignature(&d, start, k);
        if (k < e && Match(k) > k) {
            d.body_end_line = T(Match(k)).line;
            fd_->decls.push_back(d);
            Members(k + 1, Match(k), d.name, Ctx::Extension, depth + 1);
            return Match(k) + 1;
        }
        fd_->decls.push_back(d);
        return k + 1;
    }

    int ExtType(int start, int type_kw, int e, const std::string &container, const std::string &doc, int depth) {
        int k = Next(type_kw);
        if (k < e && IsW(T(k), "const")) k = Next(k);
        if (k >= e || T(k).kind != TK::Ident) return k;
        const int name_tok = k;
        k = Next(k);
        if (k < e && IsP(T(k), "<")) k = SkipAngles(k, e);
        Decl d = Make(DK::ExtType, name_tok, container, doc, depth);
        int rep_open = -1;
        if (k < e && IsP(T(k), "(") && Match(k) > k) {
            rep_open = k;
            k = Match(k) + 1;
        }
        int body = k;
        while (body < e && !IsP(T(body), "{") && !IsP(T(body), ";")) body++;
        SetSignature(&d, start, body);
        d.supers = Supers(k, body);
        if (body < e && IsP(T(body), "{") && Match(body) > body) d.body_end_line = T(Match(body)).line;
        fd_->decls.push_back(d);
        if (rep_open >= 0) {
            for (const Param &p : Params(rep_open, Match(rep_open))) {
                for (int j = rep_open; j < Match(rep_open); j++) {
                    if (T(j).kind == TK::Ident && T(j).text == p.name) {
                        Decl f = Make(DK::Field, j, d.name, "", depth + 1);
                        f.type = p.type;
                        f.signature = "final " + p.type + " " + p.name;
                        fd_->decls.push_back(f);
                        break;
                    }
                }
            }
        }
        if (body < e && IsP(T(body), "{") && Match(body) > body) {
            Members(body + 1, Match(body), d.name, Ctx::Class, depth + 1);
            return Match(body) + 1;
        }
        return body + 1;
    }

    int Typedef(int start, int kw, int e, const std::string &container, const std::string &doc, int depth) {
        const int semi = SkipExpr(kw, e, false);
        int name_tok = -1;
        int eq = -1;
        for (int k = kw + 1; k < semi; k++) {
            if (IsP(T(k), "=")) {
                eq = k;
                break;
            }
        }
        if (eq >= 0) {
            name_tok = Sig(kw + 1);
        } else {
            for (int k = kw + 1; k < semi; k++) {
                if (IsP(T(k), "(")) {
                    if (k - 1 > kw && T(k - 1).kind == TK::Ident) name_tok = k - 1;
                    break;
                }
                if (IsP(T(k), "<")) k = SkipAngles(k, semi) - 1;
            }
        }
        if (name_tok >= 0 && name_tok < semi && T(name_tok).kind == TK::Ident) {
            Decl d = Make(DK::Typedef, name_tok, container, doc, depth);
            SetSignature(&d, start, semi);
            if (eq >= 0) d.type = SrcNoComments(eq + 1, semi);
            fd_->decls.push_back(d);
        }
        return semi + 1;
    }

    // Skips a function body at k (after the parameters): async markers, an initializer list, a
    // redirection, then `{...}`, `=> expr;` or `;`. Fills the body range; returns the index after it.
    int Body(int k, int e, Decl *d) const {
        k = Sig(k);
        while (k < e && (IsW(T(k), "async") || IsW(T(k), "sync") || IsP(T(k), "*"))) k = Next(k);
        if (k < e && (IsP(T(k), ":") || IsP(T(k), "="))) {
            // Initializers or a redirection, up to the body.
            int j = k + 1;
            while (j < e && !IsP(T(j), "{") && !IsP(T(j), "=>") && !IsP(T(j), ";")) {
                if ((IsP(T(j), "(") || IsP(T(j), "[")) && Match(j) > j) j = Match(j);
                j++;
            }
            k = j;
        }
        if (k >= e) return e;
        if (IsP(T(k), "{") && Match(k) > k) {
            d->body_open = k;
            d->body_close = Match(k);
            d->body_end_line = T(Match(k)).line;
            return Match(k) + 1;
        }
        if (IsP(T(k), "=>")) {
            const int semi = SkipExpr(k + 1, e, false);
            d->body_open = k;
            d->body_close = std::min(semi, e - 1);
            d->body_end_line = T(std::min(semi, N() - 1)).line;
            return semi + 1;
        }
        if (IsP(T(k), ";")) return k + 1;
        return k;
    }

    int Member(int start, int i, int e, const std::string &container, Ctx ctx, const std::string &doc, int depth,
               bool is_static, bool is_factory, bool is_const) {
        // The header up to its terminator.
        int j = i;
        int get_tok = -1, set_tok = -1, op_tok = -1;
        while (j < e) {
            const Token &t = T(j);
            if (IsComment(t)) {
                j++;
                continue;
            }
            if (t.kind == TK::Punct) {
                if (t.text == "<") {
                    j = SkipAngles(j, e);
                    continue;
                }
                if (t.text == "(" || t.text == "=" || t.text == ";" || t.text == "," || t.text == "{" ||
                    t.text == "=>" || t.text == "}" || t.text == ")" || t.text == "]") {
                    break;
                }
            }
            if (t.kind == TK::Ident && j > i - 1) {
                const int n = Next(j);
                const bool name_follows = n < e && T(n).kind == TK::Ident;
                if (t.text == "get" && name_follows && get_tok < 0) get_tok = j;
                if (t.text == "set" && name_follows && set_tok < 0) set_tok = j;
                if (t.text == "operator" && op_tok < 0 && n < e && !IsP(T(n), "(") && !IsP(T(n), "=") &&
                    !IsP(T(n), ";")) {
                    op_tok = j;
                    // The operator's own token(s), up to `(`.
                    int m = n;
                    while (m < e && !IsP(T(m), "(")) m++;
                    j = m;
                    break;
                }
            }
            j++;
        }
        if (j >= e) return e;
        const Token &term = T(j);
        if (op_tok >= 0 && IsP(term, "(") && Match(j) > j) {
            Decl d = Make(DK::Operator, op_tok, container, doc, depth);
            d.name = "operator " + Src(Next(op_tok), j);
            d.type = SrcNoComments(i, op_tok);
            d.params = Params(j, Match(j));
            d.has_params = true;
            SetSignature(&d, start, Match(j) + 1);
            const int end = Body(Match(j) + 1, e, &d);
            fd_->decls.push_back(d);
            return end;
        }
        if (get_tok >= 0 && (IsP(term, "{") || IsP(term, "=>") || IsP(term, ";"))) {
            const int name_tok = Next(get_tok);
            Decl d = Make(DK::Getter, name_tok, container, doc, depth);
            d.type = SrcNoComments(i, get_tok);
            d.is_static = is_static;
            SetSignature(&d, start, name_tok + 1);
            const int end = Body(j, e, &d);
            fd_->decls.push_back(d);
            return end;
        }
        if (IsP(term, "(") && Match(j) > j) {
            int name_tok = j - 1;
            while (name_tok > i && IsComment(T(name_tok))) name_tok--;
            if (name_tok < i || T(name_tok).kind != TK::Ident) return Match(j) + 1;
            DK kind = ctx == Ctx::Top ? DK::Function : DK::Method;
            int type_s = i, type_e = name_tok;
            std::string cname;
            if (set_tok >= 0 && set_tok + 1 <= name_tok) {
                kind = DK::Setter;
                type_e = set_tok;
            } else if (!container.empty() && ctx != Ctx::Top) {
                // `Class(`, `Class.named(`, `factory Class.named(`.
                if (name_tok - 2 >= i && IsP(T(name_tok - 1), ".") && T(name_tok - 2).text == container) {
                    kind = DK::Constructor;
                    type_e = name_tok - 2;
                } else if (T(name_tok).text == container) {
                    kind = DK::Constructor;
                    type_e = name_tok;
                }
            }
            Decl d = Make(kind, name_tok, container, doc, depth);
            d.is_static = is_static;
            d.is_factory = is_factory;
            if (kind == DK::Constructor) {
                d.type = container;
                (void)is_const;
            } else {
                d.type = SrcNoComments(type_s, type_e);
            }
            d.params = Params(j, Match(j));
            d.has_params = true;
            SetSignature(&d, start, Match(j) + 1);
            const int end = Body(Match(j) + 1, e, &d);
            fd_->decls.push_back(d);
            return end;
        }
        if (IsP(term, "=") || IsP(term, ";") || IsP(term, ",")) {
            int name_tok = j - 1;
            while (name_tok > i && IsComment(T(name_tok))) name_tok--;
            if (name_tok < i || T(name_tok).kind != TK::Ident || IsReserved(T(name_tok).text)) {
                return SkipExpr(j, e, false) + 1;
            }
            const DK kind = ctx == Ctx::Top ? DK::Variable : DK::Field;
            int type_s = i;
            while (type_s < name_tok && T(type_s).kind == TK::Ident &&
                   (T(type_s).text == "var" || T(type_s).text == "final" || T(type_s).text == "const" ||
                    T(type_s).text == "late" || T(type_s).text == "static" || T(type_s).text == "covariant" ||
                    T(type_s).text == "external" || T(type_s).text == "abstract")) {
                type_s = Next(type_s);
            }
            const std::string type = SrcNoComments(type_s, name_tok);
            const std::string head = SrcNoComments(start, name_tok);
            int k = j;
            int cur = name_tok;
            while (true) {
                Decl d = Make(kind, cur, container, doc, depth);
                d.is_static = is_static || ctx == Ctx::Top;
                d.type = type;
                int end_init = k;
                if (k < e && IsP(T(k), "=")) {
                    end_init = SkipExpr(k + 1, e, true);
                    if (d.type.empty()) d.type = GuessType(k + 1, end_init);
                    std::string init = SrcNoComments(k + 1, end_init);
                    if (init.size() > 60) init = init.substr(0, 57) + "...";
                    d.signature = head + (head.empty() ? "" : " ") + T(cur).text + " = " + init;
                } else {
                    d.signature = head + (head.empty() ? "" : " ") + T(cur).text;
                }
                fd_->decls.push_back(d);
                k = end_init;
                if (k < e && IsP(T(k), ",")) {
                    const int n = Next(k);
                    if (n < e && T(n).kind == TK::Ident) {
                        cur = n;
                        k = Next(n);
                        continue;
                    }
                }
                break;
            }
            return k < e && IsP(T(k), ";") ? k + 1 : k + 1;
        }
        if ((IsP(term, "{") || IsP(term, "(") || IsP(term, "[")) && Match(j) > j) return Match(j) + 1;
        return j + 1;
    }

    // --- Locals ------------------------------------------------------------------------

    // The type text of a local declaration's type (tokens [a, b)), "" for var/final.
    std::string TypeText(int a, int b) const { return SrcNoComments(a, b); }

    // After a type starting at k: the index past it (`Foo`, `p.Foo<T>?`, `void Function(int)`), or -1.
    int TypeEnd(int k, int limit) const {
        if (k >= limit || T(k).kind != TK::Ident) return -1;
        int j = k;
        while (j + 2 < limit && IsP(T(j + 1), ".") && T(j + 2).kind == TK::Ident) j += 2;
        j++;
        if (j < limit && IsP(T(j), "<")) j = SkipAngles(j, limit);
        if (j < limit && IsW(T(j), "Function") && j + 1 < limit && IsP(T(j + 1), "(") && Match(j + 1) > j) {
            j = Match(j + 1) + 1;
        }
        if (j < limit && IsP(T(j), "?")) j++;
        return j;
    }

    void AddLocal(int name_tok, const std::string &type, int scope_e, int init_s, int init_e, bool element) {
        Local l;
        l.name = T(name_tok).text;
        l.type = type;
        l.decl_tok = name_tok;
        l.scope_s = name_tok;
        l.scope_e = scope_e;
        l.init_s = init_s;
        l.init_e = init_e;
        l.element = element;
        locals.push_back(l);
    }

    // `var x = ..., y;`, `final (a, b) = ...`, `T x = ...` starting at k (after the keyword when kw).
    int VarDecl(int k, int limit, int scope_e, const std::string &declared_type) {
        // A pattern: `var (a, b) = r;`.
        if (k < limit && (IsP(T(k), "(") || IsP(T(k), "[") || IsP(T(k), "{")) && Match(k) > k) {
            const int close = Match(k);
            for (int m = k + 1; m < close; m++) {
                if (T(m).kind == TK::Ident && !IsReserved(T(m).text) && T(m).text != "_" && m + 1 <= close &&
                    (IsP(T(m + 1), ",") || IsP(T(m + 1), ")") || IsP(T(m + 1), "]") || IsP(T(m + 1), "}"))) {
                    AddLocal(m, "", scope_e, -1, -1, false);
                }
            }
            return SkipExpr(close + 1, limit, false);
        }
        while (k < limit && T(k).kind == TK::Ident) {
            const int name_tok = k;
            int n = Next(k);
            int init_s = -1, init_e = -1;
            if (n < limit && IsP(T(n), "=")) {
                init_s = n + 1;
                init_e = SkipExpr(n + 1, limit, true);
                n = init_e;
            }
            AddLocal(name_tok, declared_type, scope_e, init_s, init_e, false);
            if (n < limit && IsP(T(n), ",")) {
                k = Next(n);
                continue;
            }
            return n;
        }
        return k;
    }

    bool StatementStart(int k, int a) const {
        int p = k - 1;
        while (p > a && IsComment(T(p))) p--;
        if (p <= a) return true;
        const Token &t = T(p);
        return IsP(t, "{") || IsP(t, "}") || IsP(t, ";") || IsP(t, ":") || IsW(t, "else") ||
               IsP(t, "=>");
    }

    void Locals(int a, int b) {
        if (a < 0 || b <= a) return;
        // Brace scopes inside [a, b): a stack of enclosing `{` closes.
        std::vector<int> scope_stack{b};
        for (int k = a + 1; k < b; k++) {
            const Token &t = T(k);
            if (IsComment(t)) continue;
            if (IsP(t, "{")) {
                scope_stack.push_back(Match(k) > k ? Match(k) : b);
                continue;
            }
            if (IsP(t, "}")) {
                if (scope_stack.size() > 1) scope_stack.pop_back();
                continue;
            }
            const int scope_e = scope_stack.back();
            if (t.kind == TK::Ident && !t.interp && StatementStart(k, a)) {
                if (t.text == "var" || t.text == "final" || t.text == "const" || t.text == "late") {
                    int m = Next(k);
                    if (t.text == "late" && m < b && (IsW(T(m), "final") || IsW(T(m), "var"))) m = Next(m);
                    std::string type;
                    const int te = TypeEnd(m, b);
                    if (te > m && te < b && T(te).kind == TK::Ident) {
                        type = TypeText(m, te);
                        m = te;
                    }
                    k = std::max(k, VarDecl(m, b, scope_e, type) - 1);
                    continue;
                }
                if (!IsReserved(t.text) && t.text != "return" && t.text != "yield" && t.text != "throw") {
                    const int te = TypeEnd(k, b);
                    if (te > k && te < b && T(te).kind == TK::Ident && !IsReserved(T(te).text)) {
                        const int after = Next(te);
                        if (after < b && (IsP(T(after), "=") || IsP(T(after), ";") || IsP(T(after), ","))) {
                            k = std::max(k, VarDecl(te, b, scope_e, TypeText(k, te)) - 1);
                            continue;
                        }
                        if (after < b && IsP(T(after), "(") && Match(after) > after) {
                            // A local function: its name, then its parameters for its body.
                            const int body = Next(Match(after));
                            if (body < b && (IsP(T(body), "{") || IsP(T(body), "=>") || IsW(T(body), "async"))) {
                                Local l;
                                l.name = T(te).text;
                                l.type = TypeText(k, te);
                                l.decl_tok = te;
                                l.scope_s = te;
                                l.scope_e = scope_e;
                                locals.push_back(l);
                                ClosureParams(after, b);
                            }
                        }
                    } else if (te == k + 1 && te < b && IsP(T(te), "(") && Match(te) > te) {
                        // `name(params) {` without a return type: a local function only when a body follows.
                        const int body = Next(Match(te));
                        if (body < b && IsP(T(body), "{") && !IsReserved(t.text)) {
                            int p = k - 1;
                            while (p > a && IsComment(T(p))) p--;
                            if (p >= a && (IsP(T(p), "{") || IsP(T(p), "}") || IsP(T(p), ";"))) {
                                Local l;
                                l.name = t.text;
                                l.decl_tok = k;
                                l.scope_s = k;
                                l.scope_e = scope_e;
                                locals.push_back(l);
                            }
                        }
                    }
                }
            }
            if (IsW(t, "for")) {
                const int open = Next(k);
                if (open < b && IsP(T(open), "(") && Match(open) > open) {
                    const int close = Match(open);
                    int body_end = Next(close);
                    if (body_end < b && IsP(T(body_end), "{") && Match(body_end) > body_end) {
                        body_end = Match(body_end);
                    } else {
                        body_end = SkipExpr(body_end, b, false);
                    }
                    int m = Next(open);
                    std::string type;
                    if (m < close && (IsW(T(m), "var") || IsW(T(m), "final"))) m = Next(m);
                    const int te = TypeEnd(m, close);
                    if (te > m && te < close && T(te).kind == TK::Ident && !IsW(T(te), "in")) {
                        type = TypeText(m, te);
                        m = te;
                    }
                    if (m < close && (IsP(T(m), "(") || IsP(T(m), "[")) && Match(m) > m) {
                        for (int q = m + 1; q < Match(m); q++) {
                            if (T(q).kind == TK::Ident && !IsReserved(T(q).text) &&
                                (IsP(T(q + 1), ",") || IsP(T(q + 1), ")") || IsP(T(q + 1), "]"))) {
                                AddLocal(q, "", body_end, -1, -1, false);
                            }
                        }
                    } else if (m < close && T(m).kind == TK::Ident && !IsReserved(T(m).text)) {
                        const int n = Next(m);
                        if (n < close && IsW(T(n), "in")) {
                            AddLocal(m, type, body_end, n + 1, close, type.empty());
                        } else if (n < close && (IsP(T(n), "=") || IsP(T(n), ";") || IsP(T(n), ","))) {
                            VarDecl(m, close, body_end, type);
                        }
                    }
                }
            }
            if (IsW(t, "catch")) {
                const int open = Next(k);
                if (open < b && IsP(T(open), "(") && Match(open) > open) {
                    const int close = Match(open);
                    const int body = Next(close);
                    const int end = body < b && Match(body) > body ? Match(body) : scope_e;
                    int idx = 0;
                    for (int q = open + 1; q < close; q++) {
                        if (T(q).kind == TK::Ident) {
                            AddLocal(q, idx == 1 ? "StackTrace" : "", end, -1, -1, false);
                            idx++;
                        }
                    }
                }
            }
            if (IsP(t, "(") && Match(k) > k) {
                int p = k - 1;
                while (p > a && IsComment(T(p))) p--;
                const Token &prev = T(p);
                const bool call_like = (prev.kind == TK::Ident && !IsW(prev, "return") && !IsW(prev, "await") &&
                                        !IsW(prev, "yield") && !IsW(prev, "else") && !IsW(prev, "in")) ||
                                       IsP(prev, ")") || IsP(prev, "]") || IsP(prev, ">");
                if (!call_like) {
                    int after = Next(Match(k));
                    while (after < b && (IsW(T(after), "async") || IsW(T(after), "sync") || IsP(T(after), "*"))) {
                        after = Next(after);
                    }
                    if (after < b && (IsP(T(after), "=>") || IsP(T(after), "{"))) ClosureParams(k, b);
                }
            }
        }
    }

    // A closure's (or local function's) parameters at `open`, visible in its body.
    void ClosureParams(int open, int b) {
        const int close = Match(open);
        int after = Next(close);
        while (after < b && (IsW(T(after), "async") || IsW(T(after), "sync") || IsP(T(after), "*"))) after = Next(after);
        int end;
        if (after < b && IsP(T(after), "{") && Match(after) > after) {
            end = Match(after);
        } else {
            end = SkipExpr(after + 1, b, true);
        }
        for (const Param &p : Params(open, close)) {
            if (p.name.empty()) continue;
            for (int q = open + 1; q < close; q++) {
                if (T(q).kind == TK::Ident && T(q).text == p.name) {
                    Local l;
                    l.name = p.name;
                    l.type = p.type;
                    l.param = true;
                    l.decl_tok = q;
                    l.scope_s = open;
                    l.scope_e = end;
                    locals.push_back(l);
                    break;
                }
            }
        }
    }
};

TSParser *Parser() {
    static TSParser *parser = [] {
        TSParser *p = ts_parser_new();
        ts_parser_set_language(p, tree_sitter_dart());
        return p;
    }();
    return parser;
}

// --- Files, the index and imported libraries ------------------------------------------------

std::shared_ptr<FileDecls> ExtractText(const std::string &path, const std::string &text) {
    auto fd = std::make_shared<FileDecls>();
    fd->path = path;
    const std::vector<Token> toks = Lexer(text).Run();
    std::vector<int> match, encl;
    MatchBrackets(toks, &match, &encl);
    Extractor(text, toks, match, fd.get(), false).Run();
    fd->BuildMaps();
    return fd;
}

std::shared_ptr<FileDecls> ReadAndExtract(const std::string &path) {
    bool ok = false;
    const std::string text = ReadWhole(path, &ok);
    if (!ok) return nullptr;
    return ExtractText(path, text);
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

std::map<std::string, std::shared_ptr<FileDecls>> &IndexFiles() {
    static std::map<std::string, std::shared_ptr<FileDecls>> files;
    return files;
}

// Libraries read for imports (packages, the SDK), by canonical path, kept across workspace changes.
std::map<std::string, std::shared_ptr<FileDecls>> &LibraryCache() {
    static std::map<std::string, std::shared_ptr<FileDecls>> files;
    return files;
}

bool IsDartFile(const fs::path &p) { return p.extension() == ".dart"; }

struct ScanBudget {
    long entries = 200000;
    std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
};

// The .dart files under `dir`. Symlinked directories, build output (build/, .dart_tool/ -- hidden --,
// a CMake build tree), node_modules and hidden directories are not entered, and the walk stops after
// `budget` entries or two seconds.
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
            if (IsDartFile(e.path()) && e.is_regular_file(ec)) out->push_back(e.path().string());
            continue;
        }
        if (e.is_directory(ec)) {
            if (name == "build" || name == "target" || name == "node_modules" || name == "venv" || name == "_deps" ||
                name == "__pycache__" || name == "CMakeFiles" || name == "result" ||
                name == "_build" || name == "obj" || name == "Pods") {
                continue;
            }
            ScanDir(e.path(), out, depth + 1, budget);
        } else if (IsDartFile(e.path())) {
            out->push_back(e.path().string());
        }
    }
}

// The dart executable: MEP_DART, else the first `dart` on PATH; "" when there is none.
std::string DartExe() {
#if defined(_WIN32)
    return std::string();
#else
    if (const char *env = std::getenv("MEP_DART")) {
        if (*env && access(env, X_OK) == 0) return env;
    }
    if (const char *path = std::getenv("PATH")) {
        const std::string s = path;
        size_t start = 0;
        for (size_t i = 0; i <= s.size(); i++) {
            if (i == s.size() || s[i] == ':') {
                const std::string cand = s.substr(start, i - start) + "/dart";
                if (i > start && access(cand.c_str(), X_OK) == 0) return cand;
                start = i + 1;
            }
        }
    }
    return std::string();
#endif
}

// The SDK's lib/ directory: MEP_DART_SDK/lib, else the one beside the dart executable.
const std::string &SdkLib() {
    static const std::string dir = [] {
        std::error_code ec;
        if (const char *env = std::getenv("MEP_DART_SDK")) {
            const fs::path p = fs::path(env) / "lib";
            if (fs::exists(p / "core" / "core.dart", ec)) return p.string();
        }
        const std::string exe = DartExe();
        if (exe.empty()) return std::string();
        const fs::path real = fs::canonical(exe, ec);
        if (ec) return std::string();
        // bin/dart -> lib; a flutter checkout keeps it at bin/cache/dart-sdk.
        for (const fs::path &cand : {real.parent_path().parent_path() / "lib",
                                      real.parent_path() / "cache" / "dart-sdk" / "lib"}) {
            if (fs::exists(cand / "core" / "core.dart", ec)) return cand.string();
        }
        return std::string();
    }();
    return dir;
}

// Package name -> its lib/ directory, for a document in `dir`.
std::map<std::string, std::string> Packages(const std::string &dir) {
    static std::map<std::string, std::map<std::string, std::string>> cache;
    const auto hit = cache.find(dir);
    if (hit != cache.end()) return hit->second;
    std::map<std::string, std::string> out;
    std::error_code ec;
    fs::path d = dir;
    for (int up = 0; up < 40 && !d.empty(); up++) {
        const fs::path config = d / ".dart_tool" / "package_config.json";
        if (fs::exists(config, ec)) {
            bool ok = false;
            const std::string text = ReadWhole(config.string(), &ok);
            Json j;
            if (ok && Json::Parse(text, &j)) {
                for (const Json &p : j.get("packages").items()) {
                    std::string root = p.get("rootUri").as_string();
                    const std::string pkg_uri = p.get("packageUri").as_string("lib/");
                    fs::path rp;
                    if (StartsWith(root, "file://")) {
                        rp = root.substr(7);
                    } else {
                        rp = (d / ".dart_tool" / root);
                    }
                    rp = (rp / pkg_uri).lexically_normal();
                    out[p.get("name").as_string()] = rp.string();
                }
            }
            break;
        }
        const fs::path pubspec = d / "pubspec.yaml";
        if (fs::exists(pubspec, ec)) {
            // No package_config (pub get not run): the package itself and its `path:` dependencies.
            bool ok = false;
            const std::string text = ReadWhole(pubspec.string(), &ok);
            std::istringstream in(text);
            std::string line, dep;
            bool in_deps = false;
            while (std::getline(in, line)) {
                const std::string t = Trim(line);
                const size_t indent = line.find_first_not_of(' ');
                if (StartsWith(line, "name:")) out[Trim(line.substr(5))] = (d / "lib").string();
                if (indent == 0 && !t.empty()) in_deps = StartsWith(t, "dependencies:") || StartsWith(t, "dev_dependencies:");
                if (!in_deps || indent == std::string::npos || indent == 0) continue;
                if (indent == 2 && t.back() == ':') dep = t.substr(0, t.size() - 1);
                if (indent > 2 && StartsWith(t, "path:") && !dep.empty()) {
                    std::string p = Trim(t.substr(5));
                    if (p.size() >= 2 && (p[0] == '\'' || p[0] == '"')) p = p.substr(1, p.size() - 2);
                    out[dep] = ((d / p) / "lib").lexically_normal().string();
                }
            }
            break;
        }
        if (d == d.parent_path()) break;
        d = d.parent_path();
    }
    cache[dir] = out;
    return out;
}

std::shared_ptr<FileDecls> LoadLibrary(const std::string &path) {
    const std::string c = Canonical(path);
    auto &cache = LibraryCache();
    const auto it = cache.find(c);
    if (it != cache.end()) return it->second;
    auto fd = ReadAndExtract(c);
    if (fd) {
        fd->path = c;
        fd->real = RealPath(c);
    }
    cache[c] = fd;
    return fd;
}

// The file a URI names, from a file in `dir`; "" when it cannot be found.
std::string ResolveUri(const std::string &uri, const std::string &dir) {
    std::error_code ec;
    if (StartsWith(uri, "dart:")) {
        if (SdkLib().empty()) return std::string();
        std::string lib = uri.substr(5);
        const fs::path p = fs::path(SdkLib()) / lib / (lib + ".dart");
        return fs::exists(p, ec) ? p.string() : std::string();
    }
    if (StartsWith(uri, "package:")) {
        const std::string rest = uri.substr(8);
        const size_t slash = rest.find('/');
        if (slash == std::string::npos || dir.empty()) return std::string();
        const auto pkgs = Packages(dir);
        const auto it = pkgs.find(rest.substr(0, slash));
        if (it == pkgs.end()) return std::string();
        const fs::path p = fs::path(it->second) / rest.substr(slash + 1);
        return fs::exists(p, ec) ? p.lexically_normal().string() : std::string();
    }
    if (uri.find(':') != std::string::npos || dir.empty()) return std::string();
    const fs::path p = (fs::path(dir) / uri).lexically_normal();
    return fs::exists(p, ec) ? p.string() : std::string();
}

// A library and what comes with it: its parts and (transitively) its exports.
void AddLibrary(const std::string &path, std::vector<std::shared_ptr<FileDecls>> *out, std::set<std::string> *seen,
                int depth) {
    if (path.empty() || depth > 6 || !seen->insert(Canonical(path)).second) return;
    auto fd = LoadLibrary(path);
    if (!fd) return;
    out->push_back(fd);
    const std::string dir = fs::path(fd->path).parent_path().string();
    for (const std::string &part : fd->parts) AddLibrary(ResolveUri(part, dir), out, seen, depth + 1);
    for (const Import &im : fd->imports) {
        if (im.is_export) AddLibrary(ResolveUri(im.uri, dir), out, seen, depth + 1);
    }
}

// --- Dartdoc to Markdown ------------------------------------------------------------------

// `[Name]` / `[Name.member]` (a dartdoc reference, not a Markdown link) reads as `Name`; code
// spans and fences are left alone.
std::string RenderDoc(const std::string &doc) {
    std::string out;
    out.reserve(doc.size());
    bool fence = false;
    std::istringstream in(doc);
    std::string line;
    bool first = true;
    while (std::getline(in, line)) {
        if (!first) out += '\n';
        first = false;
        if (StartsWith(Trim(line), "```")) {
            fence = !fence;
            out += line;
            if (fence && Trim(line) == "```") out += "dart";
            continue;
        }
        if (fence) {
            out += line;
            continue;
        }
        bool code = false;
        for (size_t i = 0; i < line.size(); i++) {
            const char c = line[i];
            if (c == '`') code = !code;
            if (!code && c == '[') {
                const size_t e = line.find(']', i + 1);
                if (e != std::string::npos && e > i + 1 && (e + 1 >= line.size() || (line[e + 1] != '(' && line[e + 1] != '['))) {
                    const std::string inner = line.substr(i + 1, e - i - 1);
                    bool ref = true;
                    for (const char ch : inner) {
                        if (!(IsIdentChar(static_cast<unsigned char>(ch)) || ch == '.' || ch == '<' || ch == '>')) ref = false;
                    }
                    if (ref) {
                        out += '`' + inner + '`';
                        i = e;
                        continue;
                    }
                }
            }
            out += c;
        }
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

std::string DeclMarkdown(const Decl &d) {
    std::string out = "```dart\n" + d.signature + "\n```";
    if (!d.container.empty() && d.kind != DK::EnumValue) {
        out += "\n\n*" + std::string(KindWord(d.kind)) + " of `" + d.container + "`*";
    } else if (d.kind == DK::EnumValue) {
        out += "\n\n*value of `" + d.container + "`*";
    }
    if (!d.doc.empty()) out += "\n\n" + RenderDoc(d.doc);
    return out;
}

}  // namespace

// --- The document -------------------------------------------------------------------------------

class DartLspDocument {
public:
    std::vector<std::string> lines;
    std::string text;
    std::string path, real, dir;
    std::vector<Token> toks;
    std::vector<int> match, encl;
    TSTree *tree = nullptr;
    std::shared_ptr<FileDecls> decls;
    std::vector<std::shared_ptr<FileDecls>> libs;  // imported libraries (and dart:core), parts, exports
    std::vector<Local> locals;

    DartLspDocument() = default;
    DartLspDocument(const DartLspDocument &) = delete;
    DartLspDocument &operator=(const DartLspDocument &) = delete;
    ~DartLspDocument() {
        if (tree) ts_tree_delete(tree);
    }
};

namespace {

using Doc = DartLspDocument;

int NT(const Doc &doc) { return static_cast<int>(doc.toks.size()); }
const Token &TokAt(const Doc &doc, int i) { return doc.toks[static_cast<size_t>(i)]; }
int MatchOf(const Doc &doc, int i) { return i >= 0 && i < NT(doc) ? doc.match[static_cast<size_t>(i)] : -1; }

struct Ref {
    const FileDecls *file = nullptr;
    int index = -1;
    bool ok() const { return file && index >= 0; }
    const Decl &d() const { return file->decls[static_cast<size_t>(index)]; }
    bool operator==(const Ref &o) const { return file == o.file && index == o.index; }
};

// The document, its libraries, then the workspace index (each file once, the document's own file
// only as the document).
std::vector<const FileDecls *> Files(const Doc &doc) {
    std::vector<const FileDecls *> out;
    std::set<std::string> seen;
    out.push_back(doc.decls.get());
    if (!doc.real.empty()) seen.insert(doc.real);
    for (const auto &l : doc.libs) {
        if (l && seen.insert(l->real.empty() ? l->path : l->real).second) out.push_back(l.get());
    }
    for (const auto &kv : IndexFiles()) {
        if (seen.insert(kv.second->real.empty() ? kv.second->path : kv.second->real).second) out.push_back(kv.second.get());
    }
    return out;
}

std::vector<Ref> Named(const Doc &doc, const std::string &name) {
    std::vector<Ref> out;
    for (const FileDecls *f : Files(doc)) {
        const auto it = f->by_name.find(name);
        if (it == f->by_name.end()) continue;
        for (const int i : it->second) out.push_back({f, i});
    }
    return out;
}

// --- Tokens around the cursor ---------------------------------------------------------------

int PrevSig(const Doc &doc, int i) {
    for (int k = i - 1; k >= 0; k--) {
        if (!IsComment(TokAt(doc, k))) return k;
    }
    return -1;
}

int NextSig(const Doc &doc, int i) {
    for (int k = i + 1; k < NT(doc); k++) {
        if (!IsComment(TokAt(doc, k))) return k;
    }
    return NT(doc);
}

// The token covering (line, col); `*inside` when the position is strictly inside it (or at its end
// for an identifier, so a cursor just after a name still finds it).
int TokenAt(const Doc &doc, int line, int col, bool *inside) {
    *inside = false;
    int lo = 0, hi = NT(doc);
    while (lo < hi) {
        const int mid = (lo + hi) / 2;
        const Token &t = TokAt(doc, mid);
        if (t.end_line < line || (t.end_line == line && t.end_col <= col)) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    // lo: the first token ending after the position.
    const int from = std::max(0, lo - 1), to = std::min(NT(doc), lo + 2);
    for (int k = from; k < to; k++) {
        const Token &t = TokAt(doc, k);
        const bool after_start = t.line < line || (t.line == line && t.col <= col);
        const bool before_end = t.end_line > line || (t.end_line == line && t.end_col > col);
        if (after_start && before_end) {
            *inside = true;
            return k;
        }
    }
    // Just after an identifier (the cursor at the end of a name), unless another token starts there.
    for (int k = from; k < to; k++) {
        const Token &t = TokAt(doc, k);
        if (t.kind == TK::Ident && t.end_line == line && t.end_col == col) return k;
    }
    return -1;
}

// The first token at or after (line, col).
int TokenIndexAt(const Doc &doc, int line, int col) {
    int lo = 0, hi = NT(doc);
    while (lo < hi) {
        const int mid = (lo + hi) / 2;
        const Token &t = TokAt(doc, mid);
        if (t.line < line || (t.line == line && t.col < col)) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return lo;
}

// The class-like declaration whose body holds token i: its name, "" at the top level.
const Decl *EnclosingTypeDecl(const Doc &doc, int i) {
    const Decl *best = nullptr;
    const Token &t = TokAt(doc, std::min(i, NT(doc) - 1));
    for (const Decl &d : doc.decls->decls) {
        if (!IsTypeKind(d.kind) || d.kind == DK::Typedef || d.body_end_line < 0) continue;
        const bool after = d.line < t.line || (d.line == t.line && d.col <= t.col);
        if (after && d.body_end_line >= t.line && (!best || d.line >= best->line)) best = &d;
    }
    return best;
}

std::string EnclosingType(const Doc &doc, int i) {
    if (NT(doc) == 0) return std::string();
    const Decl *d = EnclosingTypeDecl(doc, i);
    if (!d) return std::string();
    return d->kind == DK::Extension ? d->ext_on : d->name;
}

const Local *LocalAt(const Doc &doc, int at, const std::string &name) {
    const Local *best = nullptr;
    for (const Local &l : doc.locals) {
        if (l.name != name) continue;
        if (at < l.scope_s || at > l.scope_e) continue;
        if (!l.param && at < l.decl_tok) continue;
        if (!best || l.scope_s >= best->scope_s) best = &l;
    }
    return best;
}

// --- Types ------------------------------------------------------------------------------------

struct Ty {
    std::string name;  // the type's text: `List<int>?`
    bool meta = false;  // a type itself (`DataFrame.` -> statics and constructors), not an instance
    std::string prefix;  // an import prefix (`math.` -> that library's declarations)
    bool ok() const { return !name.empty() || !prefix.empty(); }
};

std::string StripNullable(std::string t) {
    t = Trim(t);
    while (!t.empty() && t.back() == '?') t.pop_back();
    return t;
}

// The element type of an iterable: `List<T>`, `Iterable<T>`, `Set<T>`, `Stream<T>` -> T.
std::string ElementOf(const std::string &type) {
    const std::string b = BaseName(type);
    const auto args = TypeArgs(type);
    if (b == "String") return "String";
    if (b == "Map") return args.size() == 2 ? "MapEntry<" + args[0] + ", " + args[1] + ">" : "MapEntry";
    if (!args.empty() && (b == "List" || b == "Iterable" || b == "Set" || b == "Stream" || b == "Queue")) return args[0];
    return std::string();
}

// `x[i]`'s type: List<T> -> T, Map<K, V> -> V?.
std::string IndexOf(const std::string &type) {
    const std::string b = BaseName(type);
    const auto args = TypeArgs(type);
    if (b == "List" && !args.empty()) return args[0];
    if (b == "Map" && args.size() == 2) return args[1] + "?";
    if (b == "String") return "String";
    return std::string();
}

struct Analyzer {
    const Doc &doc;
    int guard = 0;

    bool IsTypeName(const std::string &name) {
        if (name.empty()) return false;
        for (const Ref &r : Named(doc, name)) {
            if (IsTypeKind(r.d().kind) && r.d().kind != DK::Extension) return true;
        }
        return false;
    }

    const Decl *TypeDecl(const std::string &name) {
        for (const Ref &r : Named(doc, name)) {
            if (IsTypeKind(r.d().kind) && r.d().kind != DK::Extension) return &r.d();
        }
        return nullptr;
    }

    // Members of a type (by base name), its supertypes', and extensions on them.
    std::vector<Ref> MembersOf(const std::string &type_in) {
        std::vector<Ref> out;
        std::set<std::string> visited;
        std::vector<std::string> work{BaseName(type_in)};
        const auto files = Files(doc);
        while (!work.empty() && visited.size() < 40) {
            const std::string t = work.back();
            work.pop_back();
            if (t.empty() || !visited.insert(t).second) continue;
            for (const FileDecls *f : files) {
                const auto it = f->by_container.find(t);
                if (it != f->by_container.end()) {
                    for (const int i : it->second) out.push_back({f, i});
                }
                const auto nt = f->by_name.find(t);
                if (nt == f->by_name.end()) continue;
                for (const int i : nt->second) {
                    const Decl &d = f->decls[static_cast<size_t>(i)];
                    if (d.kind == DK::Typedef && !d.type.empty()) work.push_back(BaseName(d.type));
                    if (!IsTypeKind(d.kind)) continue;
                    for (const std::string &s : d.supers) work.push_back(s);
                }
            }
            // Extensions on t.
            for (const FileDecls *f : files) {
                for (const Decl &d : f->decls) {
                    if (d.kind != DK::Extension || d.ext_on != t) continue;
                    const auto it = f->by_container.find(d.name);
                    if (it == f->by_container.end()) continue;
                    for (const int i : it->second) out.push_back({f, i});
                }
            }
            if (visited.size() == 1 && t != "Object") work.insert(work.begin(), "Object");
        }
        return out;
    }

    std::vector<Ref> MemberNamed(const std::string &type, const std::string &name) {
        std::vector<Ref> out;
        for (const Ref &r : MembersOf(type)) {
            if (r.d().name == name) out.push_back(r);
        }
        return out;
    }

    // Top-level declarations of the libraries imported with `prefix`.
    std::vector<const FileDecls *> PrefixFiles(const std::string &prefix) {
        std::vector<const FileDecls *> out;
        for (const Import &im : doc.decls->imports) {
            if (im.prefix != prefix) continue;
            std::vector<std::shared_ptr<FileDecls>> libs;
            std::set<std::string> seen;
            AddLibrary(ResolveUri(im.uri, doc.dir), &libs, &seen, 0);
            for (const auto &l : libs) out.push_back(l.get());
        }
        return out;
    }

    bool IsPrefix(const std::string &name) {
        for (const Import &im : doc.decls->imports) {
            if (im.prefix == name) return true;
        }
        return false;
    }

    std::string LocalType(const Local &l) {
        if (!l.type.empty()) return l.type;
        if (l.init_s < 0 || ++guard > 60) return std::string();
        const Ty t = Eval(l.init_s, l.init_e);
        if (t.meta) return std::string();
        return l.element ? ElementOf(t.name) : t.name;
    }

    // The type a declaration yields when used as a value (`x`, `f()` when `call`).
    Ty DeclValue(const Decl &d, bool call) {
        Ty t;
        switch (d.kind) {
        case DK::Class:
        case DK::Mixin:
        case DK::Enum:
        case DK::ExtType:
        case DK::Typedef:
            t.name = d.name;
            t.meta = !call;
            return t;
        case DK::Constructor:
            t.name = d.container;
            return t;
        case DK::Function:
        case DK::Method:
        case DK::Operator:
            t.name = call ? d.type : "Function";
            return t;
        default:
            t.name = d.type;
            return t;
        }
    }

    // The type of the expression in tokens [s, e): a primary and its selectors.
    Ty Eval(int s, int e) {
        Ty cur;
        if (++guard > 200) return cur;
        int k = s;
        while (k < e && IsComment(TokAt(doc, k))) k++;
        bool await = false;
        while (k < e && (IsW(TokAt(doc, k), "await") || IsW(TokAt(doc, k), "const") || IsW(TokAt(doc, k), "new"))) {
            if (TokAt(doc, k).text == "await") await = true;
            k = NextSig(doc, k);
        }
        if (k >= e) return cur;
        const Token &t = TokAt(doc, k);
        if (t.kind == TK::String) {
            cur.name = "String";
            // Adjacent string pieces and interpolations.
            while (k + 1 < e && (TokAt(doc, k + 1).kind == TK::String || TokAt(doc, k + 1).interp)) k++;
            k++;
        } else if (t.kind == TK::Number) {
            cur.name = t.text.find('.') != std::string::npos ? "double" : "int";
            k++;
        } else if (IsW(t, "true") || IsW(t, "false")) {
            cur.name = "bool";
            k++;
        } else if (IsW(t, "this")) {
            cur.name = EnclosingType(doc, k);
            k++;
        } else if (IsW(t, "super")) {
            const Decl *td = EnclosingTypeDecl(doc, k);
            if (td && !td->supers.empty()) cur.name = td->supers[0];
            k++;
        } else if (IsP(t, "(") && MatchOf(doc, k) > k) {
            cur = Eval(k + 1, MatchOf(doc, k));
            k = MatchOf(doc, k) + 1;
        } else if (IsP(t, "[") && MatchOf(doc, k) > k) {
            cur.name = "List";
            k = MatchOf(doc, k) + 1;
        } else if (IsP(t, "<")) {
            int j = k, depth = 0;
            for (; j < e; j++) {
                if (IsP(TokAt(doc, j), "<")) depth++;
                if (IsP(TokAt(doc, j), ">")) depth--;
                if (IsP(TokAt(doc, j), ">>")) depth -= 2;
                if (depth <= 0) break;
            }
            std::string args;
            for (int m = k; m <= j && m < e; m++) args += TokAt(doc, m).text == ">>" ? ">>" : TokAt(doc, m).text;
            const int open = j + 1;
            if (open < e && IsP(TokAt(doc, open), "[")) cur.name = "List" + args;
            else if (open < e && IsP(TokAt(doc, open), "{")) cur.name = (args.find(',') != std::string::npos ? "Map" : "Set") + args;
            k = open < e && MatchOf(doc, open) > open ? MatchOf(doc, open) + 1 : e;
        } else if (IsP(t, "{") && MatchOf(doc, k) > k) {
            cur.name = "Map";
            k = MatchOf(doc, k) + 1;
        } else if (t.kind == TK::Ident) {
            const std::string &name = t.text;
            int n = NextSig(doc, k);
            int call = -1;
            if (n < e && IsP(TokAt(doc, n), "<")) {
                // Explicit type arguments of a call: `f<int>(`.
                int j = n, depth = 0;
                for (; j < e; j++) {
                    if (IsP(TokAt(doc, j), "<")) depth++;
                    if (IsP(TokAt(doc, j), ">")) depth--;
                    if (IsP(TokAt(doc, j), ">>")) depth -= 2;
                    if (depth <= 0) break;
                }
                if (j + 1 < e && IsP(TokAt(doc, j + 1), "(")) n = j + 1;
            }
            if (n < e && IsP(TokAt(doc, n), "(")) call = n;
            const Local *l = LocalAt(doc, k, name);
            if (l) {
                cur.name = LocalType(*l);
                if (call >= 0) cur.name.clear();
            } else if (IsPrefix(name)) {
                cur.prefix = name;
            } else {
                // Members of the enclosing type, then top-level declarations.
                std::vector<Ref> refs;
                const std::string self = EnclosingType(doc, k);
                if (!self.empty()) refs = MemberNamed(self, name);
                if (refs.empty()) {
                    for (const Ref &r : Named(doc, name)) {
                        if (r.d().container.empty() || IsTypeKind(r.d().kind)) refs.push_back(r);
                    }
                }
                // A type wins over a same-named constructor.
                const Ref *best = nullptr;
                for (const Ref &r : refs) {
                    if (IsTypeKind(r.d().kind)) {
                        best = &r;
                        break;
                    }
                }
                if (!best && !refs.empty()) best = &refs.front();
                if (best) cur = DeclValue(best->d(), call >= 0);
            }
            k = call >= 0 && MatchOf(doc, call) > call ? MatchOf(doc, call) + 1 : k + 1;
        } else {
            return cur;
        }
        if (await) {
            const std::string b = BaseName(cur.name);
            if ((b == "Future" || b == "FutureOr") && !TypeArgs(cur.name).empty()) cur.name = TypeArgs(cur.name)[0];
        }
        return Selectors(cur, k, e);
    }

    Ty Selectors(Ty cur, int k, int e) {
        while (k < e && cur.ok()) {
            const Token &t = TokAt(doc, k);
            if (IsComment(t)) {
                k++;
                continue;
            }
            if (IsP(t, "!")) {
                cur.name = StripNullable(cur.name);
                k++;
                continue;
            }
            if ((IsP(t, ".") || IsP(t, "?.")) && k + 1 < e && TokAt(doc, NextSig(doc, k)).kind == TK::Ident) {
                const int m = NextSig(doc, k);
                const std::string &name = TokAt(doc, m).text;
                int n = NextSig(doc, m);
                if (n < e && IsP(TokAt(doc, n), "<")) {
                    int j = n, depth = 0;
                    for (; j < e; j++) {
                        if (IsP(TokAt(doc, j), "<")) depth++;
                        if (IsP(TokAt(doc, j), ">")) depth--;
                        if (depth <= 0) break;
                    }
                    if (j + 1 < e && IsP(TokAt(doc, j + 1), "(")) n = j + 1;
                }
                const bool call = n < e && IsP(TokAt(doc, n), "(");
                Ty next;
                if (!cur.prefix.empty()) {
                    for (const FileDecls *f : PrefixFiles(cur.prefix)) {
                        const auto it = f->by_name.find(name);
                        if (it == f->by_name.end()) continue;
                        for (const int i : it->second) {
                            const Decl &d = f->decls[static_cast<size_t>(i)];
                            if (!d.container.empty()) continue;
                            next = DeclValue(d, call);
                            break;
                        }
                        if (next.ok()) break;
                    }
                } else {
                    const bool meta = cur.meta;
                    for (const Ref &r : MemberNamed(cur.name, name)) {
                        const Decl &d = r.d();
                        if (meta && !(d.is_static || d.kind == DK::Constructor || d.kind == DK::EnumValue)) continue;
                        if (!meta && (d.kind == DK::Constructor)) continue;
                        next = DeclValue(d, call);
                        break;
                    }
                    if (!next.ok() && !meta) next.name = BuiltinMemberType(cur.name, name);
                }
                cur = next;
                k = call && MatchOf(doc, n) > n ? MatchOf(doc, n) + 1 : m + 1;
                continue;
            }
            if ((IsP(t, "..") || IsP(t, "?..")) ) {
                // A cascade keeps its target's type: skip to its end.
                return cur;
            }
            if (IsP(t, "[") && MatchOf(doc, k) > k) {
                cur.name = IndexOf(cur.name);
                cur.meta = false;
                k = MatchOf(doc, k) + 1;
                continue;
            }
            if (IsW(t, "as")) {
                std::string type;
                int j = NextSig(doc, k);
                while (j < e && (TokAt(doc, j).kind == TK::Ident || IsP(TokAt(doc, j), ".") || IsP(TokAt(doc, j), "?"))) {
                    type += TokAt(doc, j).text;
                    j++;
                }
                cur.name = type;
                cur.meta = false;
                k = j;
                continue;
            }
            break;
        }
        return cur;
    }

    // A few members of dart:core types, for when the SDK sources are not found.
    static std::string BuiltinMemberType(const std::string &type, const std::string &name) {
        const std::string b = BaseName(type);
        if (name == "toString") return "String";
        if (name == "hashCode") return "int";
        if (name == "runtimeType") return "Type";
        if (b == "String" && (name == "length" || name == "indexOf" || name == "codeUnitAt")) return "int";
        if (b == "String" && (name == "toUpperCase" || name == "toLowerCase" || name == "trim" || name == "substring" ||
                              name == "replaceAll" || name == "padLeft" || name == "padRight")) {
            return "String";
        }
        if ((b == "List" || b == "Set" || b == "Iterable" || b == "Map") && name == "length") return "int";
        if ((b == "List" || b == "Set" || b == "Iterable") && (name == "first" || name == "last" || name == "single")) {
            return ElementOf(type);
        }
        if ((b == "List" || b == "Set" || b == "Iterable") && name == "toList") return "List<" + ElementOf(type) + ">";
        return std::string();
    }

    // The receiver of the `.`/`?.`/`..` at token `dot`.
    Ty ReceiverType(int dot) {
        Ty none;
        if (dot <= 0) return none;
        const bool cascade = IsP(TokAt(doc, dot), "..") || IsP(TokAt(doc, dot), "?..");
        int k = PrevSig(doc, dot);
        int start = -1;
        if (cascade) {
            // The cascade's target: back to where the expression starts, then up to its first `..`.
            int j = k;
            while (j >= 0) {
                const Token &t = TokAt(doc, j);
                if ((IsP(t, ")") || IsP(t, "]") || IsP(t, "}")) && MatchOf(doc, j) >= 0 && MatchOf(doc, j) < j) {
                    j = MatchOf(doc, j) - 1;
                    continue;
                }
                if (IsP(t, ";") || IsP(t, "{") || IsP(t, "}") || IsP(t, "(") || IsP(t, "[") || IsP(t, ",") ||
                    IsP(t, "=") || IsP(t, "=>") || IsW(t, "return") || IsP(t, ":")) {
                    break;
                }
                j--;
            }
            start = j + 1;
            int first = dot;
            for (int m = start; m < dot; m++) {
                if ((IsP(TokAt(doc, m), "..") || IsP(TokAt(doc, m), "?..")) && TokAt(doc, m).kind == TK::Punct) {
                    first = m;
                    break;
                }
                if (MatchOf(doc, m) > m) m = MatchOf(doc, m);
            }
            Ty t = Eval(start, first);
            t.meta = false;
            return t;
        }
        // Back over the chain: names, calls, indexes, `!`, `.`/`?.`.
        while (k >= 0) {
            const Token &t = TokAt(doc, k);
            if ((IsP(t, ")") || IsP(t, "]")) && MatchOf(doc, k) >= 0 && MatchOf(doc, k) < k) {
                const int open = MatchOf(doc, k);
                const int before = PrevSig(doc, open);
                if (IsP(t, ")") && before >= 0 &&
                    (TokAt(doc, before).kind == TK::Ident || IsP(TokAt(doc, before), ">")) &&
                    !IsW(TokAt(doc, before), "return") && !IsW(TokAt(doc, before), "await")) {
                    k = before;
                    if (IsP(TokAt(doc, k), ">")) {
                        // `f<T>(...)`: back over the type arguments.
                        int depth = 0;
                        while (k >= 0) {
                            if (IsP(TokAt(doc, k), ">")) depth++;
                            if (IsP(TokAt(doc, k), "<")) depth--;
                            if (depth == 0) break;
                            k--;
                        }
                        k = PrevSig(doc, k);
                    }
                    start = k;
                } else if (IsP(t, "]") && before >= 0 &&
                           (TokAt(doc, before).kind == TK::Ident || IsP(TokAt(doc, before), ")") ||
                            IsP(TokAt(doc, before), "]") || IsP(TokAt(doc, before), "!"))) {
                    k = before;
                    continue;
                } else {
                    start = open;
                    break;
                }
            } else if (t.kind == TK::Ident || t.kind == TK::String || t.kind == TK::Number) {
                start = k;
            } else if (IsP(t, "!")) {
                k = PrevSig(doc, k);
                continue;
            } else {
                break;
            }
            const int p = PrevSig(doc, start);
            if (p >= 0 && (IsP(TokAt(doc, p), ".") || IsP(TokAt(doc, p), "?."))) {
                k = PrevSig(doc, p);
                continue;
            }
            break;
        }
        if (start < 0) return none;
        if (TokAt(doc, start).kind == TK::String) {
            Ty s;
            s.name = "String";
            return Selectors(s, NextSig(doc, start), dot);
        }
        return Eval(start, dot);
    }
};

// --- Resolution -------------------------------------------------------------------------------

struct Resolved {
    const Local *local = nullptr;
    std::vector<Ref> decls;
    std::string type;  // a local's
};

Resolved Resolve(const Doc &doc, int ti) {
    Resolved out;
    if (ti < 0 || ti >= NT(doc)) return out;
    const Token &t = TokAt(doc, ti);
    if (t.kind != TK::Ident) return out;
    const std::string &name = t.text;
    Analyzer a{doc};
    const int p = PrevSig(doc, ti);
    if (p >= 0 && (IsP(TokAt(doc, p), ".") || IsP(TokAt(doc, p), "?.") || IsP(TokAt(doc, p), "..") ||
                   IsP(TokAt(doc, p), "?.."))) {
        const Ty recv = a.ReceiverType(p);
        if (!recv.prefix.empty()) {
            for (const FileDecls *f : a.PrefixFiles(recv.prefix)) {
                const auto it = f->by_name.find(name);
                if (it == f->by_name.end()) continue;
                for (const int i : it->second) {
                    if (f->decls[static_cast<size_t>(i)].container.empty()) out.decls.push_back({f, i});
                }
            }
            return out;
        }
        if (recv.ok()) {
            for (const Ref &r : a.MemberNamed(recv.name, name)) {
                const Decl &d = r.d();
                if (recv.meta && !(d.is_static || d.kind == DK::Constructor || d.kind == DK::EnumValue)) continue;
                if (!recv.meta && d.kind == DK::Constructor) continue;
                out.decls.push_back(r);
            }
            if (!out.decls.empty()) return out;
        }
        // An unknown receiver: any member of that name.
        for (const Ref &r : Named(doc, name)) {
            if (!r.d().container.empty() && !IsTypeKind(r.d().kind)) out.decls.push_back(r);
            if (out.decls.size() >= 12) break;
        }
        return out;
    }
    // A named argument `name:` -> nothing of its own; a local; the enclosing type's members; top level.
    if (const Local *l = LocalAt(doc, ti, name)) {
        out.local = l;
        out.type = a.LocalType(*l);
        return out;
    }
    const std::string self = EnclosingType(doc, ti);
    if (!self.empty()) {
        out.decls = a.MemberNamed(self, name);
        if (!out.decls.empty()) return out;
    }
    std::vector<Ref> types, others;
    for (const Ref &r : Named(doc, name)) {
        const Decl &d = r.d();
        if (IsTypeKind(d.kind)) {
            types.push_back(r);
        } else if (d.container.empty()) {
            others.push_back(r);
        }
    }
    out.decls = types;
    for (const Ref &r : others) out.decls.push_back(r);
    // `Class(...)`: the class, then its unnamed constructor.
    const int n = NextSig(doc, ti);
    if (!types.empty() && n < NT(doc) && IsP(TokAt(doc, n), "(")) {
        for (const Ref &r : a.MembersOf(name)) {
            if (r.d().kind == DK::Constructor && r.d().name == name && r.d().container == name) out.decls.push_back(r);
        }
    }
    return out;
}

DartLspKind CompletionKind(const Decl &d) {
    switch (d.kind) {
    case DK::Class: return DartLspKind::Class;
    case DK::Mixin: return DartLspKind::Interface;
    case DK::Enum: return DartLspKind::Enum;
    case DK::Extension: return DartLspKind::Module;
    case DK::ExtType: return DartLspKind::Struct;
    case DK::Typedef: return DartLspKind::TypeParameter;
    case DK::Function: return DartLspKind::Function;
    case DK::Method: return DartLspKind::Method;
    case DK::Getter:
    case DK::Setter: return DartLspKind::Property;
    case DK::Operator: return DartLspKind::Operator;
    case DK::Constructor: return DartLspKind::Constructor;
    case DK::Field: return DartLspKind::Field;
    case DK::Variable: return DartLspKind::Variable;
    case DK::EnumValue: return DartLspKind::EnumMember;
    }
    return DartLspKind::Text;
}

DartLspSymbolKind SymbolKind(const Decl &d) {
    switch (d.kind) {
    case DK::Class: return DartLspSymbolKind::Class;
    case DK::Mixin: return DartLspSymbolKind::Interface;
    case DK::Enum: return DartLspSymbolKind::Enum;
    case DK::Extension: return DartLspSymbolKind::Namespace;
    case DK::ExtType: return DartLspSymbolKind::Struct;
    case DK::Typedef: return DartLspSymbolKind::TypeParameter;
    case DK::Function: return DartLspSymbolKind::Function;
    case DK::Method: return DartLspSymbolKind::Method;
    case DK::Getter:
    case DK::Setter: return DartLspSymbolKind::Property;
    case DK::Operator: return DartLspSymbolKind::Operator;
    case DK::Constructor: return DartLspSymbolKind::Constructor;
    case DK::Field: return DartLspSymbolKind::Field;
    case DK::Variable: return DartLspSymbolKind::Variable;
    case DK::EnumValue: return DartLspSymbolKind::EnumMember;
    }
    return DartLspSymbolKind::Variable;
}

std::string ParamsLabel(const Decl &d, std::vector<std::string> *params) {
    std::string label = "(";
    bool in_opt = false, in_named = false;
    for (size_t i = 0; i < d.params.size(); i++) {
        const Param &p = d.params[i];
        if (i) label += ", ";
        if (p.named && !in_named) {
            label += "{";
            in_named = true;
        } else if (p.optional && !p.named && !in_opt) {
            label += "[";
            in_opt = true;
        }
        label += p.text;
        if (params) params->push_back(p.text);
    }
    if (in_named) label += "}";
    if (in_opt) label += "]";
    return label + ")";
}

}  // namespace

// --- Public API ---------------------------------------------------------------------------------

std::shared_ptr<const DartLspDocument> DartLspAnalyze(const std::vector<std::string> &lines, const std::string &path) {
    auto doc = std::make_shared<DartLspDocument>();
    doc->lines = lines;
    if (doc->lines.empty()) doc->lines.emplace_back();
    doc->path = path.empty() ? std::string() : Canonical(path);
    doc->real = path.empty() ? std::string() : RealPath(doc->path);
    doc->dir = path.empty() ? std::string() : fs::path(doc->path).parent_path().string();
    doc->text = JoinLines(doc->lines);
    doc->toks = Lexer(doc->text).Run();
    MatchBrackets(doc->toks, &doc->match, &doc->encl);
    doc->tree = ts_parser_parse_string(Parser(), nullptr, doc->text.data(), static_cast<uint32_t>(doc->text.size()));
    auto fd = std::make_shared<FileDecls>();
    fd->path = doc->path;
    fd->real = doc->real;
    Extractor ex(doc->text, doc->toks, doc->match, fd.get(), true);
    ex.Run();
    fd->BuildMaps();
    doc->locals = std::move(ex.locals);
    doc->decls = fd;
    // The libraries it imports, dart:core, and the files its own `part`s name.
    std::set<std::string> seen;
    if (!doc->real.empty()) seen.insert(doc->path);
    if (!SdkLib().empty()) AddLibrary((fs::path(SdkLib()) / "core" / "core.dart").string(), &doc->libs, &seen, 0);
    for (const Import &im : fd->imports) AddLibrary(ResolveUri(im.uri, doc->dir), &doc->libs, &seen, 0);
    for (const std::string &part : fd->parts) AddLibrary(ResolveUri(part, doc->dir), &doc->libs, &seen, 0);
    return doc;
}

void DartLspSetWorkspace(const std::vector<std::string> &roots) {
    auto &index = IndexFiles();
    index.clear();
    std::vector<std::string> all_roots;
    // MEP_DART_PATH first: the binding a workspace uses is what completion needs most.
    if (const char *env = std::getenv("MEP_DART_PATH")) {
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
        // A file already read as an imported library is shared, not read again.
        const auto lib = LibraryCache().find(c);
        std::shared_ptr<FileDecls> fd = lib != LibraryCache().end() && lib->second ? lib->second : ReadAndExtract(c);
        if (!fd) continue;
        fd->path = c;
        fd->real = real;
        index[c] = fd;
    }
}

void DartLspIndexFile(const std::string &path) {
    std::string c = Canonical(path);
    auto fd = ReadAndExtract(c);
    if (!fd) return;
    fd->real = RealPath(c);
    for (const auto &kv : IndexFiles()) {
        if (kv.second->real == fd->real) c = kv.first;
    }
    fd->path = c;
    IndexFiles()[c] = fd;
    // A library read for an import is re-read too.
    auto &cache = LibraryCache();
    if (cache.count(c)) cache[c] = fd;
}

size_t DartLspIndexSize() {
    size_t n = 0;
    for (const auto &kv : IndexFiles()) n += kv.second->decls.size();
    return n;
}

std::string DartLspDocFor(const std::string &name_in, const DartLspDocument *doc) {
    std::string name = Trim(name_in);
    const size_t paren = name.find('(');
    if (paren != std::string::npos) name = name.substr(0, paren);
    if (name.empty()) return std::string();
    std::vector<const FileDecls *> files;
    if (doc) {
        files = Files(*doc);
    } else {
        std::set<std::string> seen;
        for (const auto &kv : IndexFiles()) {
            if (seen.insert(kv.second->real).second) files.push_back(kv.second.get());
        }
        for (const auto &kv : LibraryCache()) {
            if (kv.second && seen.insert(kv.second->real).second) files.push_back(kv.second.get());
        }
    }
    const size_t dot = name.rfind('.');
    const std::string last = dot == std::string::npos ? name : name.substr(dot + 1);
    const std::string prefix = dot == std::string::npos ? std::string() : name.substr(0, dot);
    std::vector<std::pair<const FileDecls *, int>> hits;
    std::set<std::string> shown_sigs;
    for (const FileDecls *f : files) {
        const auto it = f->by_name.find(last);
        if (it == f->by_name.end()) continue;
        for (const int i : it->second) {
            const Decl &d = f->decls[static_cast<size_t>(i)];
            if (!prefix.empty()) {
                const std::string &c = d.container;
                const bool ends = c == prefix || (c.size() > prefix.size() &&
                                                  c.compare(c.size() - prefix.size(), prefix.size(), prefix) == 0 &&
                                                  c[c.size() - prefix.size() - 1] == '.');
                if (!ends) continue;
            }
            hits.push_back({f, i});
        }
    }
    if (hits.empty() && !prefix.empty() && prefix.find('.') == std::string::npos &&
        std::islower(static_cast<unsigned char>(prefix[0]))) {
        // `df.select`: a variable's member, through its type when the document gives one, else any
        // member of that name.
        std::string type;
        if (doc) {
            Analyzer a{*doc};
            for (const Local &l : doc->locals) {
                if (l.name == prefix) {
                    type = a.LocalType(l);
                    if (!type.empty()) break;
                }
            }
            if (type.empty()) {
                const auto it = doc->decls->by_name.find(prefix);
                if (it != doc->decls->by_name.end()) type = doc->decls->decls[static_cast<size_t>(it->second.front())].type;
            }
        }
        const std::string bare = BaseName(type);
        if (!bare.empty() && std::isupper(static_cast<unsigned char>(bare[0]))) {
            if (doc) {
                Analyzer a{*doc};
                std::string out;
                for (const Ref &r : a.MemberNamed(bare, last)) {
                    if (!out.empty()) out += "\n\n---\n\n";
                    out += DeclMarkdown(r.d());
                }
                if (!out.empty()) return out;
            }
            const std::string typed = DartLspDocFor(bare + "." + last, doc);
            if (!typed.empty()) return typed;
        }
        return DartLspDocFor(last, doc);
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
        if (!shown_sigs.insert(d.container + "\x01" + d.signature).second) continue;
        if (!out.empty()) out += "\n\n---\n\n";
        out += DeclMarkdown(d);
        shown++;
        if (IsTypeKind(d.kind) && d.kind != DK::Typedef) {
            // Its members, one line each.
            std::string members;
            int n = 0;
            for (const FileDecls *f : files) {
                const auto it = f->by_container.find(d.name);
                if (it == f->by_container.end()) continue;
                for (const int i : it->second) {
                    const Decl &m = f->decls[static_cast<size_t>(i)];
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

std::vector<DartLspOutlineRow> DartLspOutline(const DartLspDocument &doc) {
    std::vector<DartLspOutlineRow> out;
    for (const Decl &d : doc.decls->decls) {
        DartLspOutlineRow r;
        r.kind = KindWord(d.kind);
        r.name = d.kind == DK::Constructor && d.name != d.container ? d.container + "." + d.name : d.name;
        r.qualified = Qualified(d);
        r.signature = d.signature;
        r.summary = FirstSentence(d.doc);
        r.line = d.line;
        r.depth = d.depth;
        out.push_back(r);
    }
    return out;
}

std::vector<DartLspDiagnostic> DartLspDiagnostics(const DartLspDocument &doc) {
    std::vector<DartLspDiagnostic> out;
    if (!doc.tree) return out;
    std::function<void(TSNode, int)> walk = [&](TSNode n, int depth) {
        if (out.size() >= 100 || depth > 500) return;
        if (ts_node_is_missing(n)) {
            DartLspDiagnostic d;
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
            DartLspDiagnostic d;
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

std::vector<DartLspDiagnostic> DartLspAnalyzerLint(const std::string &path, bool *ran) {
    std::vector<DartLspDiagnostic> out;
    if (ran) *ran = false;
#if !defined(_WIN32)
    if (const char *off = std::getenv("MEP_DART_LINT")) {
        if (std::string(off) == "0") return out;
    }
    if (path.empty()) return out;
    const std::string dart = DartExe();
    if (dart.empty()) return out;
    const std::string file = Canonical(path);
    std::error_code ec;
    if (!fs::is_regular_file(file, ec)) return out;
    bool ok = false;
    const std::vector<std::string> lines = SplitLines(ReadWhole(file, &ok));
    std::string quoted;
    for (const char c : file) {
        if (c == '\'') quoted += "'\\''";
        else quoted += c;
    }
    std::string dq;
    for (const char c : dart) {
        if (c == '\'') dq += "'\\''";
        else dq += c;
    }
    const std::string cmd = "'" + dq + "' analyze --format=machine '" + quoted + "' 2>&1";
    std::string result;
    int status = -1;
    if (FILE *p = popen(cmd.c_str(), "r")) {
        char buf[4096];
        size_t got;
        while ((got = std::fread(buf, 1, sizeof buf, p)) > 0) result.append(buf, got);
        status = pclose(p);
    }
    // 0 clean, 1-3 infos/warnings/errors found; anything else (64: usage) means it did not check.
    const bool exited = status >= 0 && WIFEXITED(status) && WEXITSTATUS(status) <= 3;
    if (ran) *ran = exited;
    if (!exited) return out;
    // ERROR|COMPILE_TIME_ERROR|UNDEFINED_FUNCTION|/abs/file.dart|3|3|11|The function 'f' isn't defined.
    std::istringstream in(result);
    std::string line;
    const std::string real = RealPath(file);
    while (std::getline(in, line) && out.size() < 100) {
        std::vector<std::string> f;
        size_t start = 0;
        for (int k = 0; k < 7; k++) {
            const size_t bar = line.find('|', start);
            if (bar == std::string::npos) break;
            f.push_back(line.substr(start, bar - start));
            start = bar + 1;
        }
        if (f.size() != 7) continue;
        f.push_back(line.substr(start));
        if (f[3] != file && f[3] != real) continue;
        DartLspDiagnostic d;
        const int ln = std::max(0, std::atoi(f[4].c_str()) - 1);
        const int col = std::max(0, std::atoi(f[5].c_str()) - 1);
        const int len = std::max(0, std::atoi(f[6].c_str()));
        const int l = std::min(ln, std::max(0, static_cast<int>(lines.size()) - 1));
        const int width = lines.empty() ? 0 : static_cast<int>(lines[static_cast<size_t>(l)].size());
        d.range = {l, col, l, std::max(col, std::min(col + len, width))};
        d.severity = f[0] == "ERROR"     ? DartLspSeverity::Error
                     : f[0] == "WARNING" ? DartLspSeverity::Warning
                                         : DartLspSeverity::Information;
        std::string code = f[2];
        for (char &c : code) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        d.code = code;
        d.message = f[7];
        d.unnecessary = code.find("unused") != std::string::npos || code == "dead_code";
        d.deprecated = code.find("deprecated") != std::string::npos;
        out.push_back(d);
    }
#else
    (void)path;
#endif
    return out;
}

std::string DartLspFormatDiagnostic(const std::string &path, const DartLspDiagnostic &d) {
    const char *sev = d.severity == DartLspSeverity::Error         ? "error"
                      : d.severity == DartLspSeverity::Warning     ? "warning"
                      : d.severity == DartLspSeverity::Information ? "info"
                                                                   : "hint";
    return path + ":" + std::to_string(d.range.line + 1) + ":" + std::to_string(d.range.col + 1) + ": " + sev + ": " +
           d.message + " [" + d.code + "]";
}

bool DartLspDiagnosticFails(const DartLspDiagnostic &d) {
    return d.severity == DartLspSeverity::Error || d.severity == DartLspSeverity::Warning;
}

std::vector<DartLspCompletionItem> DartLspCompletions(const DartLspDocument &doc, int line, int col) {
    std::vector<DartLspCompletionItem> out;
    if (line < 0 || static_cast<size_t>(line) >= doc.lines.size()) return out;
    const std::string &l = doc.lines[static_cast<size_t>(line)];
    col = std::max(0, std::min(col, static_cast<int>(l.size())));
    int ws = col;
    while (ws > 0 && IsIdentChar(static_cast<unsigned char>(l[static_cast<size_t>(ws - 1)]))) ws--;
    const std::string prefix = l.substr(static_cast<size_t>(ws), static_cast<size_t>(col - ws));
    // Inside a string (not an interpolation) or a comment: nothing.
    {
        bool inside = false;
        const int at = TokenAt(doc, line, col > 0 ? col - 1 : 0, &inside);
        if (at >= 0 && inside) {
            const Token &t = TokAt(doc, at);
            const bool closed_before = t.kind == TK::String && t.end_line == line && t.end_col == col &&
                                       t.text.size() >= 2 && (t.text.back() == '\'' || t.text.back() == '"');
            if ((t.kind == TK::String || IsComment(t)) && !closed_before) return out;
        }
    }
    const int cur_tok = TokenIndexAt(doc, line, col);
    std::set<std::string> seen;
    auto add = [&](const std::string &label, const std::string &insert, DartLspKind kind, const std::string &detail,
                   const std::string &docs) {
        if (!prefix.empty() && !LowerStartsWith(label, prefix)) return;
        if (!seen.insert(label).second) return;
        if (out.size() >= 400) return;
        DartLspCompletionItem it;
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
        if (d.kind == DK::Operator || d.name.empty() || StartsWith(d.name, "on ")) return;
        add(d.name, d.name, CompletionKind(d), d.signature, RenderDoc(d.doc));
    };
    // After `.`, `?.` or `..`: members.
    int dot = -1;
    {
        int k = ws - 1;
        while (k >= 0 && (l[static_cast<size_t>(k)] == ' ' || l[static_cast<size_t>(k)] == '\t')) k--;
        if (k >= 0 && l[static_cast<size_t>(k)] == '.') {
            bool in2 = false;
            dot = TokenAt(doc, line, k, &in2);
            if (dot >= 0 && !(IsP(TokAt(doc, dot), ".") || IsP(TokAt(doc, dot), "?.") || IsP(TokAt(doc, dot), "..") ||
                              IsP(TokAt(doc, dot), "?.."))) {
                dot = -1;
            }
        }
    }
    if (dot >= 0) {
        Analyzer a{doc};
        const Ty recv = a.ReceiverType(dot);
        if (!recv.prefix.empty()) {
            for (const FileDecls *f : a.PrefixFiles(recv.prefix)) {
                for (const Decl &d : f->decls) {
                    if (d.container.empty() && !StartsWith(d.name, "_")) add_decl(d);
                }
            }
            return out;
        }
        if (!recv.ok()) return out;
        for (const Ref &r : a.MembersOf(recv.name)) {
            const Decl &d = r.d();
            if (recv.meta) {
                if (!(d.is_static || d.kind == DK::Constructor || d.kind == DK::EnumValue)) continue;
                if (d.kind == DK::Constructor && d.name == d.container) continue;  // `T.T` is not a thing
            } else if (d.is_static || d.kind == DK::Constructor || d.kind == DK::EnumValue) {
                continue;
            }
            add_decl(d);
        }
        if (!recv.meta) {
            for (const char *m : {"toString", "hashCode", "runtimeType", "noSuchMethod"}) {
                add(m, m, std::string(m) == "toString" || std::string(m) == "noSuchMethod" ? DartLspKind::Method : DartLspKind::Property, "", "");
            }
        }
        return out;
    }
    // Locals in scope.
    {
        Analyzer a{doc};
        for (const Local &lc : doc.locals) {
            if (cur_tok < lc.scope_s || cur_tok > lc.scope_e) continue;
            if (!lc.param && cur_tok <= lc.decl_tok) continue;
            add(lc.name, lc.name, DartLspKind::Variable, a.LocalType(lc), "");
        }
    }
    // Members of the enclosing type.
    const std::string self = EnclosingType(doc, std::min(cur_tok, std::max(0, NT(doc) - 1)));
    if (!self.empty()) {
        Analyzer a{doc};
        for (const Ref &r : a.MembersOf(self)) {
            if (r.d().kind == DK::Constructor) continue;
            add_decl(r.d());
        }
    }
    // Import prefixes.
    for (const Import &im : doc.decls->imports) {
        if (!im.prefix.empty()) add(im.prefix, im.prefix, DartLspKind::Module, "import '" + im.uri + "' as " + im.prefix, "");
    }
    // Declarations: the document's, its libraries' and (once something is typed) the index's.
    const auto files = Files(doc);
    for (size_t fi = 0; fi < files.size(); fi++) {
        const FileDecls *f = files[fi];
        const bool own = fi == 0;
        bool imported = false;
        for (const auto &lib : doc.libs) imported = imported || lib.get() == f;
        if (!own && !imported && prefix.empty()) continue;
        for (const Decl &d : f->decls) {
            if (!d.container.empty() || d.kind == DK::Extension) continue;
            if (!own && StartsWith(d.name, "_")) continue;
            add_decl(d);
        }
    }
    for (const char *k : kKeywords) add(k, k, DartLspKind::Keyword, "", "");
    for (const char *k : kCoreNames) {
        add(k, k, std::islower(static_cast<unsigned char>(k[0])) && std::string(k) != "int" && std::string(k) != "double" &&
                          std::string(k) != "num" && std::string(k) != "bool"
                      ? DartLspKind::Function
                      : DartLspKind::Class,
            "", "");
    }
    return out;
}

DartLspHoverInfo DartLspHover(const DartLspDocument &doc, int line, int col) {
    DartLspHoverInfo info;
    bool inside = false;
    const int ti = TokenAt(doc, line, col, &inside);
    if (ti < 0) return info;
    const Token &t = TokAt(doc, ti);
    if (t.kind != TK::Ident) return info;
    info.range = {t.line, t.col, t.line, t.col + static_cast<int>(t.text.size())};
    const Resolved r = Resolve(doc, ti);
    if (r.local) {
        info.text = "```dart\n" + std::string(r.local->param ? "(parameter) " : "(local) ") +
                    (r.type.empty() ? "var" : r.type) + " " + r.local->name + "\n```";
        info.found = true;
        return info;
    }
    if (r.decls.empty()) {
        for (const char *k : kKeywords) {
            if (t.text == k) return info;
        }
        return info;
    }
    std::string text;
    std::set<std::string> shown;
    for (const Ref &ref : r.decls) {
        if (shown.size() >= 3) break;
        if (!shown.insert(ref.d().container + "\x01" + ref.d().signature).second) continue;
        if (!text.empty()) text += "\n\n---\n\n";
        text += DeclMarkdown(ref.d());
    }
    info.text = text;
    info.found = true;
    return info;
}

DartLspSignatureHelp DartLspSignatureAt(const DartLspDocument &doc, int line, int col) {
    DartLspSignatureHelp sh;
    if (line < 0 || static_cast<size_t>(line) >= doc.lines.size()) return sh;
    const int i = TokenIndexAt(doc, line, col) - 1;
    // The innermost unclosed `(` before the cursor.
    int depth = 0, commas = 0;
    int open = -1, arg_start = i + 1;
    for (int k = i; k >= 0; k--) {
        const Token &t = TokAt(doc, k);
        if (IsP(t, ")") || IsP(t, "]") || IsP(t, "}")) depth++;
        if (IsP(t, "(") || IsP(t, "[") || IsP(t, "{")) {
            if (depth == 0) {
                if (IsP(t, "(")) open = k;
                break;
            }
            depth--;
        }
        if (depth == 0 && IsP(t, ",")) {
            if (commas == 0) arg_start = k + 1;
            commas++;
        }
        if (t.line < line - 40) break;
    }
    if (open < 0) return sh;
    if (commas == 0) arg_start = open + 1;
    int callee = PrevSig(doc, open);
    if (callee >= 0 && IsP(TokAt(doc, callee), ">")) {
        int d = 0;
        while (callee >= 0) {
            if (IsP(TokAt(doc, callee), ">")) d++;
            if (IsP(TokAt(doc, callee), "<")) d--;
            if (d == 0) break;
            callee--;
        }
        callee = PrevSig(doc, callee);
    }
    if (callee < 0 || TokAt(doc, callee).kind != TK::Ident) return sh;
    const Resolved r = Resolve(doc, callee);
    std::vector<Ref> fns;
    for (const Ref &ref : r.decls) {
        if (ref.d().has_params) fns.push_back(ref);
    }
    if (fns.empty()) return sh;
    const Decl &d = fns.front().d();
    std::string name = d.kind == DK::Constructor ? (d.name == d.container ? d.name : d.container + "." + d.name) : d.name;
    sh.label = name + ParamsLabel(d, &sh.params);
    if (!d.type.empty() && d.kind != DK::Constructor) sh.label += " → " + d.type;
    sh.documentation = RenderDoc(d.doc);
    // A named argument picks its parameter; else the positional one by its index.
    int active = commas;
    const int a0 = NextSig(doc, arg_start - 1);
    if (a0 < NT(doc) && TokAt(doc, a0).kind == TK::Ident && NextSig(doc, a0) < NT(doc) && IsP(TokAt(doc, NextSig(doc, a0)), ":")) {
        for (size_t p = 0; p < d.params.size(); p++) {
            if (d.params[p].named && d.params[p].name == TokAt(doc, a0).text) active = static_cast<int>(p);
        }
    } else {
        int positional = 0;
        for (size_t p = 0; p < d.params.size(); p++) {
            if (d.params[p].named) continue;
            if (positional == commas) {
                active = static_cast<int>(p);
                break;
            }
            positional++;
        }
    }
    sh.active_param = std::min(active, std::max(0, static_cast<int>(d.params.size()) - 1));
    sh.found = true;
    return sh;
}

std::vector<DartLspLocation> DartLspDefinition(const DartLspDocument &doc, int line, int col) {
    std::vector<DartLspLocation> out;
    bool inside = false;
    const int ti = TokenAt(doc, line, col, &inside);
    if (ti < 0) return out;
    const Resolved r = Resolve(doc, ti);
    if (r.local) {
        const Token &t = TokAt(doc, r.local->decl_tok);
        out.push_back({"", {t.line, t.col, t.line, t.col + static_cast<int>(t.text.size())}});
        return out;
    }
    std::set<std::string> seen;
    for (const Ref &ref : r.decls) {
        const Decl &d = ref.d();
        DartLspLocation loc;
        loc.path = ref.file == doc.decls.get() ? std::string() : ref.file->path;
        loc.range = {d.line, d.col, d.line, d.end_col};
        if (!seen.insert(loc.path + ":" + std::to_string(d.line) + ":" + std::to_string(d.col)).second) continue;
        out.push_back(loc);
        if (out.size() >= 12) break;
    }
    return out;
}

std::vector<DartLspReference> DartLspReferences(const DartLspDocument &doc, int line, int col) {
    std::vector<DartLspReference> out;
    bool inside = false;
    const int ti = TokenAt(doc, line, col, &inside);
    if (ti < 0) return out;
    const Token &t = TokAt(doc, ti);
    if (t.kind != TK::Ident || IsReserved(t.text)) return out;
    const std::string name = t.text;
    const Resolved r = Resolve(doc, ti);
    int s = 0, e = NT(doc);
    int def_tok = -1;
    if (r.local) {
        s = std::min(r.local->scope_s, r.local->decl_tok);
        e = std::min(r.local->scope_e + 1, NT(doc));
        def_tok = r.local->decl_tok;
    }
    for (int i = s; i < e; i++) {
        const Token &x = TokAt(doc, i);
        if (x.kind != TK::Ident || x.text != name) continue;
        if (r.local) {
            const int p = PrevSig(doc, i);
            if (p >= 0 && (IsP(TokAt(doc, p), ".") || IsP(TokAt(doc, p), "?.") || IsP(TokAt(doc, p), ".."))) continue;
            if (i != def_tok && LocalAt(doc, i, name) != r.local) continue;
        }
        DartLspReference ref;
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

DartLspRenameTarget DartLspPrepareRename(const DartLspDocument &doc, int line, int col) {
    DartLspRenameTarget t;
    bool inside = false;
    const int ti = TokenAt(doc, line, col, &inside);
    if (ti < 0) return t;
    const Token &tok = TokAt(doc, ti);
    if (tok.kind != TK::Ident || IsReserved(tok.text)) return t;
    t.found = true;
    t.range = {tok.line, tok.col, tok.line, tok.col + static_cast<int>(tok.text.size())};
    t.placeholder = tok.text;
    return t;
}

std::vector<DartLspTextEdit> DartLspRename(const DartLspDocument &doc, int line, int col, const std::string &new_name,
                                           std::string *error) {
    std::vector<DartLspTextEdit> edits;
    const DartLspRenameTarget t = DartLspPrepareRename(doc, line, col);
    if (!t.found) {
        *error = "nothing to rename here";
        return edits;
    }
    bool valid = !new_name.empty() && IsIdentStart(static_cast<unsigned char>(new_name[0])) && !IsReserved(new_name);
    for (const char c : new_name) valid = valid && IsIdentChar(static_cast<unsigned char>(c));
    if (!valid) {
        *error = "`" + new_name + "` is not a Dart identifier";
        return edits;
    }
    for (const DartLspReference &r : DartLspReferences(doc, line, col)) edits.push_back({r.range, new_name});
    return edits;
}

std::vector<DartLspSymbol> DartLspSymbols(const DartLspDocument &doc) {
    std::vector<DartLspSymbol> out;
    std::map<std::string, int> type_index;  // type name -> symbol index
    for (const Decl &d : doc.decls->decls) {
        DartLspSymbol s;
        s.name = d.kind == DK::Constructor && d.name != d.container ? d.container + "." + d.name : d.name;
        if (d.kind == DK::Extension && StartsWith(d.name, "on ")) s.name = "extension " + d.name;
        s.detail = d.signature;
        s.kind = SymbolKind(d);
        const int end_line = d.body_end_line >= 0 ? d.body_end_line : d.line;
        const std::string &el = doc.lines[std::min<size_t>(static_cast<size_t>(end_line), doc.lines.size() - 1)];
        s.range = {d.line, 0, end_line, static_cast<int>(el.size())};
        s.sel_range = {d.line, d.col, d.line, d.end_col};
        const auto it = type_index.find(d.container);
        s.parent = it == type_index.end() ? -1 : it->second;
        if (IsTypeKind(d.kind)) type_index[d.name] = static_cast<int>(out.size());
        out.push_back(s);
    }
    return out;
}

std::vector<DartLspFold> DartLspFolds(const DartLspDocument &doc) {
    std::vector<DartLspFold> out;
    for (int i = 0; i < NT(doc); i++) {
        const Token &t = TokAt(doc, i);
        if (!(IsP(t, "{") || IsP(t, "(") || IsP(t, "["))) continue;
        const int m = MatchOf(doc, i);
        if (m <= i) continue;
        const int a = t.line, b = TokAt(doc, m).line;
        if (b > a) out.push_back({a, b - 1 > a ? b - 1 : b, ""});
    }
    // Comment runs and block comments, import runs.
    int run_start = -1, run_end = -1;
    int imp_start = -1, imp_end = -1;
    auto flush = [&](int &s, int &e, const char *kind) {
        if (s >= 0 && e > s) out.push_back({s, e, kind});
        s = e = -1;
    };
    int prev_line = -1;
    for (int i = 0; i < NT(doc); i++) {
        const Token &t = TokAt(doc, i);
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
        if (first_on_line && (IsW(t, "import") || IsW(t, "export") || IsW(t, "part"))) {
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
    std::sort(out.begin(), out.end(), [](const DartLspFold &x, const DartLspFold &y) {
        return x.start_line != y.start_line ? x.start_line < y.start_line : x.end_line > y.end_line;
    });
    std::vector<DartLspFold> uniq;
    for (const DartLspFold &f : out) {
        if (!uniq.empty() && uniq.back().start_line == f.start_line) continue;
        uniq.push_back(f);
    }
    return uniq;
}

bool DartLspCanFormat() { return !DartExe().empty(); }

std::string DartLspFormatText(const std::string &text, std::string *error, const std::string &path) {
#if defined(_WIN32)
    (void)text;
    (void)path;
    *error = "dart format is not available on this platform";
    return std::string();
#else
    const std::string dart = DartExe();
    if (dart.empty()) {
        *error = "dart format: no dart executable on PATH (or in MEP_DART)";
        return std::string();
    }
    char dir_tmpl[] = "/tmp/mep-dart-format-XXXXXX";
    if (!mkdtemp(dir_tmpl)) {
        *error = "dart format: cannot create a temporary directory";
        return std::string();
    }
    const std::string in_path = std::string(dir_tmpl) + "/in.dart";
    const std::string err_path = std::string(dir_tmpl) + "/err";
    {
        std::ofstream o(in_path, std::ios::binary);
        o << text;
    }
    auto quote = [](const std::string &s) {
        std::string q = "'";
        for (const char c : s) {
            if (c == '\'') q += "'\\''";
            else q += c;
        }
        return q + "'";
    };
    // The real path, when there is one: dart format finds the package (language version, page width) by it.
    const std::string name = path.empty() ? std::string("input.dart") : Canonical(path);
    const std::string cmd = quote(dart) + " format --stdin-name=" + quote(name) + " < " + quote(in_path) + " 2> " + quote(err_path);
    std::string result;
    int status = -1;
    if (FILE *p = popen(cmd.c_str(), "r")) {
        char buf[8192];
        size_t got;
        while ((got = std::fread(buf, 1, sizeof buf, p)) > 0) result.append(buf, got);
        status = pclose(p);
    }
    bool ok = false;
    const std::string err = ReadWhole(err_path, &ok);
    unlink(in_path.c_str());
    unlink(err_path.c_str());
    rmdir(dir_tmpl);
    if (status < 0 || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        // "line 2, column 1 of input.dart: Expected an identifier."
        std::string msg;
        std::istringstream in(err);
        std::string l;
        while (std::getline(in, l)) {
            if (StartsWith(l, "line ")) {
                msg = l;
                const size_t of = msg.find(" of " + name);
                if (of != std::string::npos) msg.erase(of, 4 + name.size());
                break;
            }
        }
        if (msg.empty()) msg = Trim(err.substr(0, err.find('\n')));
        *error = "dart format: " + (msg.empty() ? std::string("failed") : msg);
        return std::string();
    }
    return result;
#endif
}

std::vector<DartLspTextEdit> DartLspFormat(const std::vector<std::string> &lines, std::string *error,
                                           const std::string &path) {
    std::vector<DartLspTextEdit> edits;
    std::string text = JoinLines(lines);
    const std::string formatted = DartLspFormatText(text, error, path);
    if (!error->empty()) return edits;
    std::vector<std::string> out = SplitLines(formatted);
    // The output ends in a newline: its last "line" is empty, as is the input's when it ended in one.
    if (!out.empty() && out.back().empty() && !(lines.size() > 0 && lines.back().empty())) out.pop_back();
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
