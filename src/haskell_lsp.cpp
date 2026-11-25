// The analysis half of mep's own Haskell language server (haskell_lsp.h).
#include "haskell_lsp.h"

#include <tree_sitter/api.h>

#include <algorithm>
#include <cctype>
#include <chrono>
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

#include "haskell_lsp_stdlib.h"

extern "C" const TSLanguage *tree_sitter_haskell(void);

namespace fs = std::filesystem;

namespace {

// --- Small helpers ----------------------------------------------------------------------------

std::string Trim(std::string_view s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) a++;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) b--;
    return std::string(s.substr(a, b - a));
}

std::string Collapse(std::string_view s) {
    std::string out;
    bool space = false;
    for (char c : s) {
        if (std::isspace(static_cast<unsigned char>(c))) {
            space = !out.empty();
        } else {
            if (space) out += ' ';
            space = false;
            out += c;
        }
    }
    return out;
}

bool LowerStartsWith(std::string_view s, std::string_view p) {
    if (p.size() > s.size()) return false;
    for (size_t i = 0; i < p.size(); i++) {
        if (std::tolower(static_cast<unsigned char>(s[i])) != std::tolower(static_cast<unsigned char>(p[i]))) return false;
    }
    return true;
}

bool IsIdStart(unsigned char c) { return std::isalpha(c) || c == '_' || c >= 0x80; }
bool IsIdChar(unsigned char c) { return std::isalnum(c) || c == '_' || c == '\'' || c >= 0x80; }
bool IsSymChar(unsigned char c) { return c != 0 && std::strchr("!#$%&*+./<=>?@\\^|-~:", c) != nullptr; }
bool IsUpperStart(std::string_view s) { return !s.empty() && std::isupper(static_cast<unsigned char>(s[0])); }

// --- The lexer ------------------------------------------------------------------------------------

enum class TK { VarId, ConId, VarSym, ConSym, Keyword, ROp, Special, Number, String, Char, Comment, Pragma, Cpp };

struct Tok {
    TK kind = TK::Special;
    std::string_view text;  // the whole token (`M.x` for a qualified name)
    std::string_view qual;  // `M` (`Data.Map`), "" when unqualified
    std::string_view name;  // `x`: the last segment
    int line = 0, col = 0, end_line = 0, end_col = 0;
    size_t off = 0;
    bool first = false;  // the first code token on its line
};

bool IsCode(const Tok &t) { return t.kind != TK::Comment && t.kind != TK::Pragma && t.kind != TK::Cpp; }
bool IsName(const Tok &t) { return t.kind == TK::VarId || t.kind == TK::ConId || t.kind == TK::VarSym || t.kind == TK::ConSym; }

const std::unordered_set<std::string_view> &Keywords() {
    static const std::unordered_set<std::string_view> k = {
        "case", "class", "data", "default", "deriving", "do", "else", "foreign", "if", "import", "in", "infix",
        "infixl", "infixr", "instance", "let", "module", "newtype", "of", "then", "type", "where", "_", "mdo",
    };
    return k;
}

const std::unordered_set<std::string_view> &ReservedOps() {
    static const std::unordered_set<std::string_view> k = {"..", ":", "::", "=", "\\", "|", "<-", "->", "@", "~", "=>"};
    return k;
}

std::vector<Tok> Lex(std::string_view s) {
    std::vector<Tok> out;
    out.reserve(s.size() / 4);
    size_t i = 0;
    int line = 0;
    size_t line_start = 0;
    const size_t n = s.size();
    auto push = [&](TK kind, size_t a, size_t b, int l0, size_t ls0) {
        Tok t;
        t.kind = kind;
        t.text = s.substr(a, b - a);
        t.name = t.text;
        t.off = a;
        t.line = l0;
        t.col = static_cast<int>(a - ls0);
        t.end_line = line;
        t.end_col = static_cast<int>(b - line_start);
        out.push_back(t);
        return &out.back();
    };
    while (i < n) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c == '\n') {
            i++;
            line++;
            line_start = i;
            continue;
        }
        if (c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v') {
            i++;
            continue;
        }
        const size_t a = i;
        const int l0 = line;
        const size_t ls0 = line_start;
        // CPP (`#if`, `#define`) and a shebang: a `#` in column 0 starts a directive line.
        if (c == '#' && i == line_start && i + 1 < n && (std::isalpha(static_cast<unsigned char>(s[i + 1])) || s[i + 1] == '!')) {
            while (i < n && s[i] != '\n') {
                if (s[i] == '\\' && i + 1 < n && s[i + 1] == '\n') {
                    i += 2;
                    line++;
                    line_start = i;
                    continue;
                }
                i++;
            }
            push(TK::Cpp, a, i, l0, ls0);
            continue;
        }
        if (c == '{' && i + 1 < n && s[i + 1] == '-') {
            const bool pragma = i + 2 < n && s[i + 2] == '#';
            int depth = 0;
            while (i < n) {
                if (s[i] == '{' && i + 1 < n && s[i + 1] == '-') {
                    depth++;
                    i += 2;
                } else if (s[i] == '-' && i + 1 < n && s[i + 1] == '}') {
                    depth--;
                    i += 2;
                    if (depth == 0) break;
                } else {
                    if (s[i] == '\n') {
                        line++;
                        line_start = i + 1;
                    }
                    i++;
                }
            }
            push(pragma ? TK::Pragma : TK::Comment, a, i, l0, ls0);
            continue;
        }
        if (IsSymChar(c)) {
            size_t j = i;
            while (j < n && IsSymChar(static_cast<unsigned char>(s[j]))) j++;
            bool dashes = j - i >= 2;
            for (size_t k = i; k < j && dashes; k++) dashes = s[k] == '-';
            if (dashes) {
                while (i < n && s[i] != '\n') i++;
                push(TK::Comment, a, i, l0, ls0);
                continue;
            }
            i = j;
            const std::string_view op = s.substr(a, j - a);
            push(ReservedOps().count(op) ? TK::ROp : op[0] == ':' ? TK::ConSym : TK::VarSym, a, j, l0, ls0);
            continue;
        }
        if (IsIdStart(c)) {
            // A name, qualified by any number of `Conid.` segments.
            size_t seg = i;  // start of the current segment
            for (;;) {
                size_t j = seg;
                while (j < n && IsIdChar(static_cast<unsigned char>(s[j]))) j++;
                const bool upper = std::isupper(static_cast<unsigned char>(s[seg])) != 0;
                if (upper && j + 1 < n && s[j] == '.') {
                    const unsigned char d = static_cast<unsigned char>(s[j + 1]);
                    if (IsIdStart(d)) {
                        seg = j + 1;
                        continue;
                    }
                    if (IsSymChar(d)) {
                        // A qualified operator: `M.+`, `P.>>=`.
                        size_t k = j + 1;
                        while (k < n && IsSymChar(static_cast<unsigned char>(s[k]))) k++;
                        i = k;
                        Tok *t = push(s[j + 1] == ':' ? TK::ConSym : TK::VarSym, a, k, l0, ls0);
                        t->qual = s.substr(a, j - a);
                        t->name = s.substr(j + 1, k - j - 1);
                        goto next;
                    }
                }
                i = j;
                {
                    const std::string_view whole = s.substr(a, j - a);
                    const std::string_view last = s.substr(seg, j - seg);
                    TK kind = upper ? TK::ConId : TK::VarId;
                    if (seg == a && Keywords().count(whole)) kind = TK::Keyword;
                    Tok *t = push(kind, a, j, l0, ls0);
                    if (seg > a) t->qual = s.substr(a, seg - a - 1);
                    t->name = last;
                }
                break;
            }
            continue;
        }
        if (std::isdigit(c)) {
            i++;
            while (i < n && (std::isalnum(static_cast<unsigned char>(s[i])) || s[i] == '_' ||
                             (s[i] == '.' && i + 1 < n && std::isdigit(static_cast<unsigned char>(s[i + 1]))) ||
                             ((s[i] == '+' || s[i] == '-') && (s[i - 1] == 'e' || s[i - 1] == 'E') &&
                              !(s[a] == '0' && i > a + 1 && (s[a + 1] == 'x' || s[a + 1] == 'X'))))) {
                i++;
            }
            push(TK::Number, a, i, l0, ls0);
            continue;
        }
        if (c == '"') {
            i++;
            while (i < n && s[i] != '"') {
                if (s[i] == '\\' && i + 1 < n) {
                    if (std::isspace(static_cast<unsigned char>(s[i + 1]))) {
                        // A string gap: `\` whitespace `\`.
                        i++;
                        while (i < n && std::isspace(static_cast<unsigned char>(s[i]))) {
                            if (s[i] == '\n') {
                                line++;
                                line_start = i + 1;
                            }
                            i++;
                        }
                        if (i < n && s[i] == '\\') i++;
                        continue;
                    }
                    i += 2;
                    continue;
                }
                if (s[i] == '\n') break;
                i++;
            }
            if (i < n && s[i] == '"') i++;
            push(TK::String, a, i, l0, ls0);
            continue;
        }
        if (c == '\'') {
            // 'x', '\n', '\'' -- else a Template Haskell quote ('name, ''Type).
            size_t j = i + 1;
            if (j < n && s[j] == '\\') {
                j++;
                while (j < n && s[j] != '\'' && s[j] != '\n' && j - i < 12) j++;
            } else if (j < n && s[j] != '\n') {
                j++;
                while (j < n && (static_cast<unsigned char>(s[j]) & 0xC0) == 0x80) j++;
            }
            if (j < n && s[j] == '\'' && j > i + 1) {
                i = j + 1;
                push(TK::Char, a, i, l0, ls0);
                continue;
            }
            i++;
            push(TK::Special, a, i, l0, ls0);
            continue;
        }
        i++;
        push(TK::Special, a, i, l0, ls0);
    next:;
    }
    int last_line = -1;
    for (Tok &t : out) {
        if (!IsCode(t)) continue;
        t.first = t.line != last_line;
        last_line = t.end_line;
    }
    return out;
}

// --- Haddock -> Markdown -----------------------------------------------------------------------

// Haddock's escapes (\/ \' \@ \< \* \_ ...) undone.
std::string Unescape(std::string_view s) {
    std::string out;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '\\' && i + 1 < s.size() && std::strchr("\\/'`\"@<>*_#$", s[i + 1])) {
            out += s[++i];
        } else {
            out += s[i];
        }
    }
    return out;
}

std::string Code(const std::string &s) {
    if (s.find('`') == std::string::npos) return "`" + s + "`";
    return "`` " + s + " ``";
}

std::string InlineHaddock(std::string_view s) {
    std::string out;
    for (size_t i = 0; i < s.size(); i++) {
        const char c = s[i];
        if (c == '\\' && i + 1 < s.size()) {
            if (s[i + 1] == '(' || s[i + 1] == '[') {
                // \( math \) / \[ math \]: shown as code.
                const char *close = s[i + 1] == '(' ? "\\)" : "\\]";
                const size_t end = s.find(close, i + 2);
                if (end != std::string_view::npos) {
                    out += Code(Trim(s.substr(i + 2, end - i - 2)));
                    i = end + 1;
                    continue;
                }
            }
            const char e = s[i + 1];
            if (std::strchr("\\/'`\"@<>_#$", e)) {
                if (e == '`' || e == '_') out += '\\';
                out += e;
                i++;
                continue;
            }
            if (e == '*') {
                out += "\\*";
                i++;
                continue;
            }
            out += c;
            continue;
        }
        if (c == '@') {
            size_t j = i + 1;
            while (j < s.size() && !(s[j] == '@' && s[j - 1] != '\\')) j++;
            if (j < s.size()) {
                out += Code(Unescape(s.substr(i + 1, j - i - 1)));
                i = j;
                continue;
            }
        }
        // 'ident', 'M.ident', t'Type', v'value'.
        if (c == '\'' || ((c == 't' || c == 'v') && i + 1 < s.size() && s[i + 1] == '\'' &&
                          (i == 0 || !IsIdChar(static_cast<unsigned char>(s[i - 1]))))) {
            const size_t q = c == '\'' ? i : i + 1;
            if (c == '\'' && i > 0 && IsIdChar(static_cast<unsigned char>(s[i - 1]))) {
                out += c;
                continue;
            }
            size_t j = q + 1;
            while (j < s.size() && (IsIdChar(static_cast<unsigned char>(s[j])) || s[j] == '.' || IsSymChar(static_cast<unsigned char>(s[j]))) &&
                   s[j] != '\'') {
                j++;
            }
            if (j < s.size() && s[j] == '\'' && j > q + 1) {
                out += Code(std::string(s.substr(q + 1, j - q - 1)));
                i = j;
                continue;
            }
            out += c;
            continue;
        }
        // "Module.Name": a module reference.
        if (c == '"') {
            size_t j = i + 1;
            while (j < s.size() && (IsIdChar(static_cast<unsigned char>(s[j])) || s[j] == '.')) j++;
            if (j < s.size() && s[j] == '"' && j > i + 1 && std::isupper(static_cast<unsigned char>(s[i + 1])) &&
                s.substr(i + 1, j - i - 1).find(' ') == std::string_view::npos) {
                out += Code(std::string(s.substr(i + 1, j - i - 1)));
                i = j;
                continue;
            }
        }
        if (c == '_' && i + 1 < s.size() && s[i + 1] == '_') {
            const size_t end = s.find("__", i + 2);
            if (end != std::string_view::npos && end > i + 2) {
                out += "**" + InlineHaddock(s.substr(i + 2, end - i - 2)) + "**";
                i = end + 1;
                continue;
            }
        }
        if (c == '/' && i + 1 < s.size() && !std::isspace(static_cast<unsigned char>(s[i + 1])) &&
            (i == 0 || !IsIdChar(static_cast<unsigned char>(s[i - 1])))) {
            const size_t end = s.find('/', i + 1);
            if (end != std::string_view::npos && end > i + 1 && s.substr(i + 1, end - i - 1).find('\n') == std::string_view::npos &&
                (end + 1 >= s.size() || !IsIdChar(static_cast<unsigned char>(s[end + 1])))) {
                out += "*" + InlineHaddock(s.substr(i + 1, end - i - 1)) + "*";
                i = end;
                continue;
            }
        }
        if (c == '<' && i + 1 < s.size() && std::isalpha(static_cast<unsigned char>(s[i + 1]))) {
            const size_t end = s.find('>', i + 1);
            const std::string_view inner = end == std::string_view::npos ? std::string_view() : s.substr(i + 1, end - i - 1);
            if (inner.find("://") != std::string_view::npos) {
                const size_t sp = inner.find(' ');
                if (sp == std::string_view::npos) {
                    out += "<" + std::string(inner) + ">";
                } else {
                    out += "[" + Trim(inner.substr(sp + 1)) + "](" + std::string(inner.substr(0, sp)) + ")";
                }
                i = end;
                continue;
            }
        }
        if (c == '*') {
            out += "\\*";
            continue;
        }
        if (c == '#' && i + 1 < s.size()) {
            // #anchor#: dropped.
            const size_t end = s.find('#', i + 1);
            if (end != std::string_view::npos && end > i + 1 &&
                s.substr(i + 1, end - i - 1).find_first_of(" \n") == std::string_view::npos) {
                i = end;
                continue;
            }
        }
        out += c;
    }
    return out;
}

std::string RenderHaddock(const std::string &raw) {
    std::vector<std::string> lines;
    {
        std::string cur;
        for (char c : raw) {
            if (c == '\n') {
                lines.push_back(cur);
                cur.clear();
            } else {
                cur += c;
            }
        }
        lines.push_back(cur);
    }
    std::string out, para;
    auto flush = [&]() {
        if (Trim(para).empty()) {
            para.clear();
            return;
        }
        if (!out.empty()) out += "\n\n";
        out += InlineHaddock(Trim(para));
        para.clear();
    };
    auto block = [&](const std::string &code, const char *lang = "haskell") {
        flush();
        if (!out.empty()) out += "\n\n";
        out += std::string("```") + lang + "\n" + code + "```";
    };
    for (size_t i = 0; i < lines.size(); i++) {
        const std::string t = Trim(lines[i]);
        if (t.empty()) {
            flush();
            continue;
        }
        if (t.rfind(">>>", 0) == 0) {
            // An example: the prompts and the results up to the next blank line.
            std::string code;
            while (i < lines.size() && !Trim(lines[i]).empty()) code += Trim(lines[i++]) + "\n";
            i--;
            block(code);
            continue;
        }
        if (t[0] == '>' && (t.size() == 1 || t[1] == ' ')) {
            std::string code;
            while (i < lines.size()) {
                const std::string u = Trim(lines[i]);
                if (u.empty() || u[0] != '>' || (u.size() > 1 && u[1] != ' ')) break;
                code += (u.size() > 2 ? u.substr(2) : std::string()) + "\n";
                i++;
            }
            i--;
            block(code);
            continue;
        }
        if (t == "@") {
            std::string code;
            for (i++; i < lines.size() && Trim(lines[i]) != "@"; i++) code += Unescape(lines[i]) + "\n";
            block(code, "");
            continue;
        }
        if (t[0] == '=' ) {
            size_t k = 0;
            while (k < t.size() && t[k] == '=') k++;
            if (k < t.size() && t[k] == ' ') {
                flush();
                if (!out.empty()) out += "\n\n";
                out += "**" + InlineHaddock(Trim(t.substr(k))) + "**";
                continue;
            }
        }
        if ((t[0] == '*' || t[0] == '-') && t.size() > 1 && t[1] == ' ') {
            flush();
            out += (out.empty() ? "" : "\n") + std::string("- ") + InlineHaddock(Trim(t.substr(2)));
            continue;
        }
        if (!para.empty()) para += '\n';
        para += t;
    }
    flush();
    // A bullet list joins the paragraph before it with a blank line.
    return out;
}

std::string FirstSentence(const std::string &raw) {
    std::string text;
    for (char c : raw) {
        if (c == '\n') {
            if (!text.empty() && text.back() == ' ') break;  // paragraph end
            text += ' ';
        } else {
            text += c;
        }
    }
    text = Collapse(text);
    size_t end = text.size();
    for (size_t i = 0; i + 1 < text.size(); i++) {
        if (text[i] == '.' && text[i + 1] == ' ') {
            end = i + 1;
            break;
        }
    }
    std::string s = text.substr(0, end);
    if (s.size() > 200) s = s.substr(0, 197) + "...";
    return InlineHaddock(s);
}

// A comment token's text without its markers: `-- | x` -> (`|`, "x").
char HaddockMarker(std::string_view t, std::string *body) {
    if (t.rfind("{-", 0) == 0) {
        std::string_view in = t.substr(2, t.size() >= 4 ? t.size() - 4 : 0);
        const std::string s = Trim(in);
        if (!s.empty() && (s[0] == '|' || s[0] == '^' || s[0] == '$')) {
            *body = Trim(std::string_view(s).substr(1));
            // Strip a common indentation from the block's lines.
            return s[0];
        }
        *body = s;
        return 0;
    }
    size_t i = 0;
    while (i < t.size() && t[i] == '-') i++;
    std::string_view rest = t.substr(i);
    const std::string r = Trim(rest);
    if (!r.empty() && (r[0] == '|' || r[0] == '^' || r[0] == '$' || r[0] == '*')) {
        *body = Trim(std::string_view(r).substr(1));
        return r[0];
    }
    *body = rest.size() > 0 && rest[0] == ' ' ? std::string(rest.substr(1)) : std::string(rest);
    while (!body->empty() && std::isspace(static_cast<unsigned char>(body->back()))) body->pop_back();
    return 0;
}

// --- Declarations -----------------------------------------------------------------------------

enum class DK { Module, Function, Data, Newtype, Type, Family, Class, Method, Instance, Constructor, Field, Pattern, Foreign };

const char *KindWord(DK k) {
    switch (k) {
    case DK::Module: return "module";
    case DK::Function: return "function";
    case DK::Data: return "data";
    case DK::Newtype: return "newtype";
    case DK::Type: return "type";
    case DK::Family: return "family";
    case DK::Class: return "class";
    case DK::Method: return "method";
    case DK::Instance: return "instance";
    case DK::Constructor: return "constructor";
    case DK::Field: return "field";
    case DK::Pattern: return "pattern";
    case DK::Foreign: return "foreign";
    }
    return "";
}

bool IsTypeKind(DK k) { return k == DK::Data || k == DK::Newtype || k == DK::Type || k == DK::Family || k == DK::Class; }

struct Arg {
    std::string type;
    std::string doc;
};

struct Decl {
    DK kind = DK::Function;
    std::string name;
    std::string container;  // a constructor's type, a field's constructor's type, a method's class
    std::string signature;  // `name :: Type`, `data T a`, `class Ctx => C a`
    std::string type;       // the type after `::`
    std::vector<Arg> args;  // the argument types (context dropped) and their `-- ^` docs
    std::string result;
    std::string result_doc;  // the result type's `-- ^` comment
    std::string doc;  // Haddock markup
    int line = 0, col = 0, end_col = 0;
    int end_line = 0;
    int def_line = -1, def_col = -1;  // the first equation of a signed function
    bool has_sig = false;
};

struct Import {
    std::string module, alias;
    bool qualified = false, hiding = false, has_list = false, list_has_subs = false;
    std::vector<std::string> names;
    int line = 0, col = 0, end_col = 0;
};

struct Reexport {
    std::string qual;  // the alias or module the item is qualified with
    std::string name;  // "" for `module X`
};

struct FileDecls {
    std::string path, real;
    std::string module;
    std::string module_doc;
    int module_line = -1, module_col = 0;
    std::vector<Import> imports;
    std::vector<Reexport> reexports;
    std::vector<Decl> decls;
    std::unordered_map<std::string, std::vector<int>> by_name;
    bool no_prelude = false;

    void BuildMaps() {
        by_name.clear();
        for (size_t i = 0; i < decls.size(); i++) {
            if (decls[i].kind == DK::Instance || decls[i].kind == DK::Module) continue;
            by_name[decls[i].name].push_back(static_cast<int>(i));
        }
    }
};

struct Local {
    std::string name;
    size_t tok = 0;               // its binding token (index into Tok vector)
    size_t scope_s = 0, scope_e = 0;  // token range it is visible in
    std::string type;             // from a local signature, if any
};

// --- The declaration walk ---------------------------------------------------------------------

class Extractor {
public:
    Extractor(std::string_view text, const std::vector<Tok> &toks, FileDecls *out, bool want_locals)
        : text_(text), toks_(toks), out_(out), want_locals_(want_locals) {
        for (size_t i = 0; i < toks_.size(); i++) {
            if (IsCode(toks_[i])) code_.push_back(i);
        }
    }

    std::vector<Local> locals;

    void Run() {
        out_->no_prelude = text_.find("NoImplicitPrelude") != std::string_view::npos;
        if (code_.empty()) return;
        // The body's column: the first token after the module header's `where`, else the first token.
        size_t start = 0;
        int body_col = T(0).col;
        if (T(0).kind == TK::Keyword && T(0).text == "module") {
            for (size_t k = 1; k < code_.size(); k++) {
                if (T(k).kind == TK::Keyword && T(k).text == "where") {
                    body_col = k + 1 < code_.size() ? T(k + 1).col : 0;
                    break;
                }
            }
            body_col = std::min(body_col, T(0).col);
            if (body_col < 0) body_col = 0;
        }
        (void)start;
        std::vector<std::pair<size_t, size_t>> chunks;
        size_t cs = 0;
        for (size_t k = 1; k <= code_.size(); k++) {
            if (k == code_.size() || (T(k).first && T(k).col <= body_col)) {
                chunks.push_back({cs, k});
                cs = k;
            }
        }
        for (const auto &c : chunks) Chunk(c.first, c.second);
    }

private:
    std::string_view text_;
    const std::vector<Tok> &toks_;
    FileDecls *out_;
    bool want_locals_;
    std::vector<size_t> code_;
    std::unordered_map<std::string, int> fn_index_;  // top-level function name -> decl

    const Tok &T(size_t k) const { return toks_[code_[k]]; }
    bool Is(size_t k, size_t e, std::string_view s) const { return k < e && T(k).text == s; }
    bool IsKw(size_t k, size_t e, std::string_view s) const { return k < e && T(k).kind == TK::Keyword && T(k).text == s; }

    // The source text of code tokens [a, b), whitespace collapsed (comments dropped).
    std::string Join(size_t a, size_t b) const {
        std::string s;
        for (size_t k = a; k < b; k++) {
            const Tok &t = T(k);
            if (k > a) {
                const Tok &p = T(k - 1);
                const bool gap = t.off > p.off + p.text.size();
                const bool tight_open = p.text == "(" || p.text == "[" || p.text == "(#";
                const bool tight_close = t.text == ")" || t.text == "]" || t.text == ",";
                if (gap && !tight_open && !tight_close) s += ' ';
                if (!gap && t.text == "," ) {
                }
            }
            s += std::string(t.text);
        }
        return s;
    }

    // The Haddock comment just before code token k (`-- |` lines or `{-| -}`), or "".
    std::string PreDoc(size_t k) const {
        const size_t hi = code_[k];
        const size_t lo = k == 0 ? 0 : code_[k - 1] + 1;
        // Walk back over the comments between the previous code token and this one.
        std::vector<size_t> group;
        for (size_t i = hi; i-- > lo;) {
            const Tok &c = toks_[i];
            if (c.kind == TK::Pragma) continue;
            if (c.kind != TK::Comment) break;
            group.push_back(i);
            std::string body;
            const char m = HaddockMarker(c.text, &body);
            if (m == '|') {
                std::string doc;
                for (size_t g = group.size(); g-- > 0;) {
                    std::string b;
                    HaddockMarker(toks_[group[g]].text, &b);
                    if (toks_[group[g]].text.rfind("{-", 0) == 0) b = BlockBody(toks_[group[g]]);
                    if (!doc.empty()) doc += '\n';
                    doc += b;
                }
                return Trim(doc);
            }
            if (m != 0) return std::string();
        }
        return std::string();
    }

    // A `{-| ... -}` block's text, its common indentation removed.
    static std::string BlockBody(const Tok &t) {
        std::string_view in = t.text.substr(2, t.text.size() >= 4 ? t.text.size() - 4 : 0);
        size_t i = 0;
        while (i < in.size() && std::isspace(static_cast<unsigned char>(in[i]))) i++;
        if (i < in.size() && (in[i] == '|' || in[i] == '^')) in = in.substr(i + 1);
        std::vector<std::string> lines;
        std::string cur;
        for (char c : in) {
            if (c == '\n') {
                lines.push_back(cur);
                cur.clear();
            } else {
                cur += c;
            }
        }
        lines.push_back(cur);
        size_t indent = std::string::npos;
        for (size_t l = 1; l < lines.size(); l++) {
            const size_t f = lines[l].find_first_not_of(" \t");
            if (f != std::string::npos) indent = std::min(indent, f);
        }
        std::string out = Trim(lines[0]);
        for (size_t l = 1; l < lines.size(); l++) {
            out += '\n';
            if (indent != std::string::npos && lines[l].size() >= indent) out += lines[l].substr(indent);
            else out += Trim(lines[l]);
        }
        return Trim(out);
    }

    // The `-- ^` comment after code token k (before the next code token), or "".
    std::string PostDoc(size_t k) const {
        const size_t lo = code_[k] + 1;
        const size_t hi = k + 1 < code_.size() ? code_[k + 1] : toks_.size();
        std::string doc;
        bool in = false;
        for (size_t i = lo; i < hi; i++) {
            const Tok &c = toks_[i];
            if (c.kind != TK::Comment) continue;
            std::string body;
            const char m = HaddockMarker(c.text, &body);
            if (m == '^') {
                if (in) break;
                in = true;
                doc = c.text.rfind("{-", 0) == 0 ? BlockBody(c) : body;
            } else if (in && m == 0) {
                doc += "\n" + body;
            } else if (in) {
                break;
            }
        }
        return Trim(doc);
    }

    Decl &Add(DK kind, const std::string &name, size_t name_k, size_t s, size_t e) {
        Decl d;
        d.kind = kind;
        d.name = name;
        const Tok &t = T(name_k);
        d.line = t.line;
        d.col = t.col;
        d.end_col = t.end_line == t.line ? t.end_col : t.col + static_cast<int>(t.text.size());
        d.end_line = e > s ? T(e - 1).end_line : t.line;
        out_->decls.push_back(d);
        return out_->decls.back();
    }

    // The index after the bracket matching the one at k (or e).
    size_t Skip(size_t k, size_t e) const {
        int depth = 0;
        for (; k < e; k++) {
            const std::string_view x = T(k).text;
            if (T(k).kind == TK::Special && (x == "(" || x == "[" || x == "{")) depth++;
            if (T(k).kind == TK::Special && (x == ")" || x == "]" || x == "}")) {
                if (--depth <= 0) return k + 1;
            }
        }
        return e;
    }

    // Splits a type (code tokens [a, b) plus the comments among them) into its arguments.
    void SplitType(size_t a, size_t b, Decl *d) const {
        d->args.clear();
        d->result.clear();
        d->result_doc.clear();
        if (a >= b) return;
        std::vector<std::pair<size_t, size_t>> pieces;  // code token ranges
        std::vector<std::string> docs;
        int depth = 0;
        size_t ps = a;
        for (size_t k = a; k < b; k++) {
            const Tok &t = T(k);
            if (t.kind == TK::Special && (t.text == "(" || t.text == "[" || t.text == "{")) depth++;
            if (t.kind == TK::Special && (t.text == ")" || t.text == "]" || t.text == "}")) depth--;
            if (depth == 0 && t.kind == TK::ROp && t.text == "=>") {
                pieces.clear();
                docs.clear();
                ps = k + 1;
                continue;
            }
            if (depth == 0 && t.kind == TK::VarId && t.text == "forall") {
                size_t j = k + 1;
                while (j < b && T(j).text != "." && T(j).text != "->") j++;
                if (j < b && T(j).text == ".") {
                    k = j;
                    ps = j + 1;
                    continue;
                }
            }
            if (depth == 0 && t.kind == TK::ROp && t.text == "->") {
                pieces.push_back({ps, k});
                docs.push_back(DocsIn(ps, k + 1));
                ps = k + 1;
            }
        }
        pieces.push_back({ps, b});
        docs.push_back(DocsIn(ps, b));
        for (size_t p = 0; p + 1 < pieces.size(); p++) d->args.push_back({Join(pieces[p].first, pieces[p].second), docs[p]});
        d->result = Join(pieces.back().first, pieces.back().second);
        d->result_doc = docs.back();
    }

    // The `-- ^` comment among code tokens [a, b) (after token a.. up to b's first token).
    std::string DocsIn(size_t a, size_t b) const {
        for (size_t k = a; k < b; k++) {
            const std::string d = PostDoc(k);
            if (!d.empty()) return d;
        }
        return std::string();
    }

    void Chunk(size_t s, size_t e) {
        const Tok &t0 = T(s);
        if (t0.kind == TK::Keyword) {
            const std::string_view w = t0.text;
            if (w == "module") return Module(s, e);
            if (w == "import") return ImportDecl(s, e);
            if (w == "data" || w == "newtype") return Data(s, e);
            if (w == "type") return TypeDecl(s, e);
            if (w == "class") return Class(s, e);
            if (w == "instance") return Instance(s, e);
            if (w == "foreign") return Foreign(s, e);
            if (w == "deriving" || w == "infix" || w == "infixl" || w == "infixr" || w == "default") return;
        }
        if (t0.kind == TK::VarId && t0.text == "pattern" && s + 1 < e && T(s + 1).kind == TK::ConId) return PatternSyn(s, e);
        Binding(s, e, nullptr);
    }

    void Module(size_t s, size_t e) {
        size_t k = s + 1;
        if (k >= e || T(k).kind != TK::ConId) return;
        out_->module = std::string(T(k).text);
        out_->module_line = T(k).line;
        out_->module_col = T(k).col;
        out_->module_doc = PreDoc(s);
        Decl &d = Add(DK::Module, out_->module, k, s, e);
        d.signature = "module " + out_->module;
        d.doc = out_->module_doc;
        k++;
        if (!Is(k, e, "(")) return;
        const size_t close = Skip(k, e);
        // Items: `R.x`, `R.T(..)`, `module X` re-export what another module declares.
        size_t item = k + 1;
        int depth = 0;
        for (size_t j = k + 1; j < close; j++) {
            const std::string_view x = T(j).text;
            if (x == "(" || x == "[") depth++;
            if (x == ")" || x == "]") depth--;
            if ((x == "," && depth == 0) || j + 1 == close) {
                if (item < j || j + 1 == close) {
                    const Tok &it = T(item);
                    if (it.kind == TK::Keyword && it.text == "module" && item + 1 < close) {
                        out_->reexports.push_back({std::string(T(item + 1).text), ""});
                    } else if (it.kind == TK::VarId && it.text == "type" && item + 1 < close && !T(item + 1).qual.empty()) {
                        out_->reexports.push_back({std::string(T(item + 1).qual), std::string(T(item + 1).name)});
                    } else if (IsName(it) && !it.qual.empty()) {
                        out_->reexports.push_back({std::string(it.qual), std::string(it.name)});
                    } else if (it.text == "(" && item + 1 < close && !T(item + 1).qual.empty()) {
                        out_->reexports.push_back({std::string(T(item + 1).qual), std::string(T(item + 1).name)});
                    }
                }
                item = j + 1;
            }
        }
    }

    void ImportDecl(size_t s, size_t e) {
        Import im;
        size_t k = s + 1;
        if (k < e && T(k).kind == TK::VarId && T(k).text == "safe") k++;
        if (k < e && T(k).kind == TK::VarId && T(k).text == "qualified") {
            im.qualified = true;
            k++;
        }
        if (k < e && T(k).kind == TK::String) k++;
        if (k >= e || T(k).kind != TK::ConId) return;
        im.module = std::string(T(k).text);
        im.line = T(k).line;
        im.col = T(k).col;
        im.end_col = T(k).end_col;
        k++;
        if (k < e && T(k).kind == TK::VarId && T(k).text == "qualified") {
            im.qualified = true;
            k++;
        }
        if (k + 1 < e && T(k).kind == TK::VarId && T(k).text == "as") {
            im.alias = std::string(T(k + 1).text);
            k += 2;
        }
        if (k < e && T(k).kind == TK::VarId && T(k).text == "hiding") {
            im.hiding = true;
            k++;
        }
        if (Is(k, e, "(")) {
            im.has_list = true;
            const size_t close = Skip(k, e);
            int depth = 0;
            for (size_t j = k + 1; j + 1 < close; j++) {
                const std::string_view x = T(j).text;
                if (x == "(") {
                    depth++;
                    if (depth == 1 && j > k + 1 && IsName(T(j - 1))) im.list_has_subs = true;
                }
                if (x == ")") depth--;
                if (depth == 0 && IsName(T(j))) im.names.emplace_back(T(j).name);
                if (depth == 1 && T(j - 1).text == "(" && j >= 2 && T(j - 2).text != ")" && IsName(T(j)) &&
                    (T(j).kind == TK::VarSym || T(j).kind == TK::ConSym)) {
                    im.names.emplace_back(T(j).name);  // (<+>)
                }
            }
        }
        out_->imports.push_back(im);
    }

    void Data(size_t s, size_t e) {
        const bool newtype = T(s).text == "newtype";
        size_t k = s + 1;
        if (k < e && T(k).kind == TK::VarId && T(k).text == "family") {
            if (k + 1 < e && T(k + 1).kind == TK::ConId) {
                Decl &d = Add(DK::Family, std::string(T(k + 1).name), k + 1, s, e);
                d.signature = Join(s, e);
                d.doc = PreDoc(s);
            }
            return;
        }
        if (IsKw(k, e, "instance")) return;
        // The header: up to `=` or `where` (GADT syntax) or `deriving`.
        size_t h = k;
        int depth = 0;
        for (; h < e; h++) {
            const Tok &t = T(h);
            if (t.text == "(" || t.text == "[") depth++;
            if (t.text == ")" || t.text == "]") depth--;
            if (depth == 0 && ((t.kind == TK::ROp && t.text == "=") || (t.kind == TK::Keyword && (t.text == "where" || t.text == "deriving")))) break;
        }
        size_t name_k = k;
        for (size_t j = k; j < h; j++) {
            if (T(j).kind == TK::ROp && T(j).text == "=>") name_k = j + 1;
        }
        while (name_k < h && T(name_k).kind != TK::ConId) name_k++;
        if (name_k >= h) return;
        const std::string tname = std::string(T(name_k).name);
        Decl &d = Add(newtype ? DK::Newtype : DK::Data, tname, name_k, s, e);
        d.signature = Join(s, h);
        d.doc = PreDoc(s);
        if (h >= e) return;
        if (T(h).text == "where") {
            // GADT constructors: `Con1, Con2 :: Type` at the start of their lines.
            for (size_t j = h + 1; j < e; j++) {
                if (!(T(j).first || T(j - 1).text == "{" || T(j - 1).text == ";" || j == h + 1)) continue;
                std::vector<size_t> names;
                size_t m = j;
                while (m < e && (T(m).kind == TK::ConId || T(m).text == ",")) {
                    if (T(m).kind == TK::ConId) names.push_back(m);
                    m++;
                }
                if (names.empty() || !(m < e && T(m).text == "::")) continue;
                size_t te = m + 1;
                while (te < e && !(T(te).first && T(te).col <= T(j).col)) te++;
                for (size_t nk : names) {
                    Decl &c = Add(DK::Constructor, std::string(T(nk).name), nk, j, te);
                    c.container = tname;
                    c.type = Join(m + 1, te);
                    c.signature = std::string(T(nk).name) + " :: " + c.type;
                    c.doc = PreDoc(j);
                    SplitType(m + 1, te, &c);
                }
                j = te - 1;
            }
            return;
        }
        if (T(h).text != "=") return;
        // Constructors, split at `|`, up to `deriving`.
        size_t cs = h + 1;
        depth = 0;
        for (size_t j = h + 1; j <= e; j++) {
            const bool end = j == e || (depth == 0 && T(j).kind == TK::Keyword && T(j).text == "deriving");
            if (!end) {
                const std::string_view x = T(j).text;
                if (x == "(" || x == "[" || x == "{") depth++;
                if (x == ")" || x == "]" || x == "}") depth--;
            }
            if (end || (depth == 0 && T(j).kind == TK::ROp && T(j).text == "|")) {
                Constructor(cs, j, tname);
                cs = j + 1;
                if (end) break;
            }
        }
    }

    void Constructor(size_t a, size_t b, const std::string &tname) {
        if (a >= b) return;
        size_t k = a;
        // forall a. Ctx =>
        if (T(k).kind == TK::VarId && T(k).text == "forall") {
            while (k < b && T(k).text != ".") k++;
            k++;
        }
        for (size_t j = k; j < b; j++) {
            if (T(j).kind == TK::ROp && T(j).text == "=>") k = j + 1;
        }
        if (k >= b) return;
        size_t name_k = k;
        std::string cname;
        if (T(k).kind == TK::ConId) {
            cname = std::string(T(k).name);
        } else if (T(k).text == "(" && k + 2 < b && T(k + 1).kind == TK::ConSym) {
            name_k = k + 1;
            cname = std::string(T(k + 1).name);
        } else {
            for (size_t j = k; j < b; j++) {
                if (T(j).kind == TK::ConSym) {
                    name_k = j;
                    cname = std::string(T(j).name);
                    break;
                }
            }
        }
        if (cname.empty()) return;
        Decl &c = Add(DK::Constructor, cname, name_k, a, b);
        c.container = tname;
        c.doc = PreDoc(a);
        // A constructor's `-- ^` follows its last token (before `|` or `deriving`).
        if (c.doc.empty()) c.doc = PostDoc(b - 1);
        const size_t cidx = out_->decls.size() - 1;
        if (name_k + 1 < b && T(name_k + 1).text == "{") {
            const size_t close = Skip(name_k + 1, b);
            out_->decls[cidx].signature = cname + " { ... }";
            // Fields: `a, b :: T` separated by `,` at depth 1.
            size_t fs = name_k + 2;
            int depth = 0;
            for (size_t j = name_k + 2; j < close; j++) {
                const std::string_view x = T(j).text;
                const bool last = j + 1 == close;
                if (!last && (x == "(" || x == "[" || x == "{")) depth++;
                if (!last && (x == ")" || x == "]" || x == "}")) depth--;
                if ((depth == 0 && x == ",") || last) {
                    Field(fs, j, tname, cname);
                    fs = j + 1;
                }
            }
            std::string fields;
            for (size_t i = cidx + 1; i < out_->decls.size(); i++) {
                if (!fields.empty()) fields += ", ";
                fields += out_->decls[i].signature;
            }
            out_->decls[cidx].signature = cname + " { " + fields + " }";
            out_->decls[cidx].type = tname;
        } else {
            out_->decls[cidx].signature = Join(a, b);
            // The constructor as a function: `Con :: A -> B -> T`.
            std::string ty;
            if (T(k).kind == TK::ConId) {
                size_t j = name_k + 1;
                while (j < b) {
                    size_t n = j + 1;
                    if (T(j).text == "(" || T(j).text == "[") n = Skip(j, b);
                    out_->decls[cidx].args.push_back({Join(j, n), PostDoc(n - 1) == out_->decls[cidx].doc ? std::string() : std::string()});
                    ty += Join(j, n) + " -> ";
                    j = n;
                }
            }
            out_->decls[cidx].type = ty + tname;
            out_->decls[cidx].result = tname;
        }
    }

    void Field(size_t a, size_t b, const std::string &tname, const std::string &cname) {
        size_t dc = a;
        while (dc < b && !(T(dc).kind == TK::ROp && T(dc).text == "::")) dc++;
        if (dc >= b) return;
        const std::string type = Join(dc + 1, b);
        // The `-- ^` after the field's type (before the next `,` or `}`), else `-- |` before it.
        std::string doc = PostDoc(b - 1);
        if (doc.empty()) doc = PreDoc(a);
        for (size_t j = a; j < dc; j++) {
            if (T(j).kind != TK::VarId) continue;
            Decl &f = Add(DK::Field, std::string(T(j).name), j, a, b);
            f.container = tname;
            f.type = cname + " -> " + type;
            f.signature = std::string(T(j).name) + " :: " + type;
            f.args.push_back({cname, ""});
            f.result = type;
            f.doc = doc;
        }
    }

    void TypeDecl(size_t s, size_t e) {
        size_t k = s + 1;
        if (k < e && T(k).kind == TK::VarId && (T(k).text == "family" || T(k).text == "role")) {
            if (T(k).text == "role") return;
            if (k + 1 < e && T(k + 1).kind == TK::ConId) {
                Decl &d = Add(DK::Family, std::string(T(k + 1).name), k + 1, s, e);
                size_t h = k + 1;
                while (h < e && T(h).text != "where") h++;
                d.signature = Join(s, h);
                d.doc = PreDoc(s);
            }
            return;
        }
        if (IsKw(k, e, "instance")) return;
        while (k < e && T(k).kind != TK::ConId && T(k).text != "=") k++;
        if (k >= e || T(k).kind != TK::ConId) return;
        Decl &d = Add(DK::Type, std::string(T(k).name), k, s, e);
        d.signature = Join(s, e);
        if (d.signature.size() > 300) d.signature = d.signature.substr(0, 297) + "...";
        d.doc = PreDoc(s);
    }

    void Class(size_t s, size_t e) {
        size_t h = s + 1;
        while (h < e && !(T(h).kind == TK::Keyword && T(h).text == "where")) h++;
        size_t name_k = s + 1;
        for (size_t j = s + 1; j < h; j++) {
            if (T(j).kind == TK::ROp && T(j).text == "=>") name_k = j + 1;
        }
        while (name_k < h && T(name_k).kind != TK::ConId) name_k++;
        if (name_k >= h) return;
        const std::string cname = std::string(T(name_k).name);
        Decl &d = Add(DK::Class, cname, name_k, s, e);
        d.signature = Join(s, h);
        d.doc = PreDoc(s);
        Members(h + 1, e, cname, DK::Method);
    }

    // A class's or instance's body: method signatures (and, for locals, the equations).
    void Members(size_t a, size_t e, const std::string &owner, DK kind) {
        if (a >= e) return;
        const int col = T(a).col;
        size_t ms = a;
        for (size_t j = a + 1; j <= e; j++) {
            if (j == e || (T(j).first && T(j).col <= col)) {
                if (kind == DK::Method) {
                    if (T(ms).kind == TK::Keyword && (T(ms).text == "type" || T(ms).text == "data")) {
                        size_t n = ms + 1;
                        if (n < j && T(n).kind == TK::VarId && T(n).text == "family") n++;
                        if (n < j && T(n).kind == TK::ConId) {
                            Decl &f = Add(DK::Family, std::string(T(n).name), n, ms, j);
                            f.container = owner;
                            f.signature = Join(ms, j);
                            f.doc = PreDoc(ms);
                        }
                    } else {
                        Signature(ms, j, owner, DK::Method);
                    }
                }
                if (want_locals_) Locals(ms, j);
                ms = j;
            }
        }
    }

    void Instance(size_t s, size_t e) {
        size_t h = s + 1;
        while (h < e && !(T(h).kind == TK::Keyword && T(h).text == "where")) h++;
        size_t name_k = s + 1;
        for (size_t j = s + 1; j < h; j++) {
            if (T(j).kind == TK::ROp && T(j).text == "=>") name_k = j + 1;
        }
        while (name_k < h && T(name_k).kind != TK::ConId) name_k++;
        if (name_k >= h) return;
        Decl &d = Add(DK::Instance, Join(name_k, h), name_k, s, e);
        d.signature = Join(s, h);
        d.end_col = T(h - 1).end_col;
        d.doc = PreDoc(s);
        Members(h + 1, e, d.name, DK::Instance);
    }

    void Foreign(size_t s, size_t e) {
        for (size_t j = s + 1; j + 1 < e; j++) {
            if (T(j).kind == TK::VarId && T(j + 1).kind == TK::ROp && T(j + 1).text == "::") {
                Decl &d = Add(DK::Foreign, std::string(T(j).name), j, s, e);
                d.type = Join(j + 2, e);
                d.signature = std::string(T(j).name) + " :: " + d.type;
                d.has_sig = true;
                d.doc = PreDoc(s);
                SplitType(j + 2, e, &d);
                return;
            }
        }
    }

    void PatternSyn(size_t s, size_t e) {
        const std::string name = std::string(T(s + 1).name);
        for (Decl &d : out_->decls) {
            if (d.kind == DK::Pattern && d.name == name) {
                if (d.def_line < 0) {
                    d.def_line = T(s + 1).line;
                    d.def_col = T(s + 1).col;
                }
                return;
            }
        }
        Decl &d = Add(DK::Pattern, name, s + 1, s, e);
        d.doc = PreDoc(s);
        if (s + 2 < e && T(s + 2).text == "::") {
            d.type = Join(s + 3, e);
            d.signature = "pattern " + name + " :: " + d.type;
            d.has_sig = true;
            SplitType(s + 3, e, &d);
        } else {
            d.signature = Join(s, std::min(e, s + 12));
        }
    }

    // `a, b :: T` at [s, e): a signature for each name. True if it was one.
    bool Signature(size_t s, size_t e, const std::string &owner, DK kind) {
        std::vector<size_t> names;
        size_t k = s;
        while (k < e) {
            if (T(k).kind == TK::VarId && T(k).qual.empty()) {
                names.push_back(k);
                k++;
            } else if (T(k).text == "(" && k + 2 < e && (T(k + 1).kind == TK::VarSym || T(k + 1).kind == TK::ConSym) &&
                       T(k + 2).text == ")") {
                names.push_back(k + 1);
                k += 3;
            } else {
                break;
            }
            if (k < e && T(k).text == ",") {
                k++;
                continue;
            }
            break;
        }
        if (names.empty() || !(k < e && T(k).kind == TK::ROp && T(k).text == "::")) return false;
        const std::string type = Join(k + 1, e);
        const std::string doc = PreDoc(s);
        for (size_t nk : names) {
            const std::string name = std::string(T(nk).name);
            const bool op = T(nk).kind == TK::VarSym || T(nk).kind == TK::ConSym;
            Decl *d = nullptr;
            if (kind == DK::Function) {
                const auto it = fn_index_.find(name);
                if (it != fn_index_.end()) d = &out_->decls[static_cast<size_t>(it->second)];
            }
            if (!d) {
                d = &Add(kind, name, nk, s, e);
                if (kind == DK::Function) fn_index_[name] = static_cast<int>(out_->decls.size() - 1);
            } else {
                // An equation came first: the signature is the declaration.
                d->def_line = d->line;
                d->def_col = d->col;
                d->line = T(nk).line;
                d->col = T(nk).col;
                d->end_col = T(nk).end_col;
            }
            d->container = owner;
            d->type = type;
            d->signature = (op ? "(" + name + ")" : name) + " :: " + type;
            d->has_sig = true;
            if (!doc.empty()) d->doc = doc;
            d->end_line = std::max(d->end_line, T(e - 1).end_line);
            SplitType(k + 1, e, d);
        }
        return true;
    }

    // A top-level signature or equation.
    void Binding(size_t s, size_t e, const std::string *owner) {
        (void)owner;
        if (Signature(s, e, "", DK::Function)) {
            if (want_locals_) Locals(s, e);
            return;
        }
        // The equation's name: `f x y`, `(<+>) a b`, `a <+> b`, ``a `op` b``.
        size_t eq = s;
        int depth = 0;
        for (; eq < e; eq++) {
            const std::string_view x = T(eq).text;
            if (x == "(" || x == "[" || x == "{") depth++;
            if (x == ")" || x == "]" || x == "}") depth--;
            if (depth == 0 && T(eq).kind == TK::ROp && (x == "=" || x == "|")) break;
        }
        if (eq < e) {
            size_t name_k = e;
            if (T(s).kind == TK::VarId && T(s).qual.empty() &&
                !(s + 1 < eq && (T(s + 1).kind == TK::VarSym || T(s + 1).kind == TK::ConSym || T(s + 1).text == "`"))) {
                name_k = s;
            } else if (T(s).text == "(" && s + 2 < eq && T(s + 1).kind == TK::VarSym && T(s + 2).text == ")") {
                name_k = s + 1;
            } else {
                depth = 0;
                for (size_t j = s; j < eq; j++) {
                    const std::string_view x = T(j).text;
                    if (x == "(" || x == "[") depth++;
                    if (x == ")" || x == "]") depth--;
                    if (depth != 0) continue;
                    if (T(j).kind == TK::VarSym) {
                        name_k = j;
                        break;
                    }
                    if (x == "`" && j + 1 < eq && T(j + 1).kind == TK::VarId) {
                        name_k = j + 1;
                        break;
                    }
                }
            }
            if (name_k < e) {
                const std::string name = std::string(T(name_k).name);
                const auto it = fn_index_.find(name);
                if (it == fn_index_.end()) {
                    Decl &d = Add(DK::Function, name, name_k, s, e);
                    d.signature = Join(s, eq);
                    d.doc = PreDoc(s);
                    fn_index_[name] = static_cast<int>(out_->decls.size() - 1);
                } else {
                    Decl &d = out_->decls[static_cast<size_t>(it->second)];
                    if (d.def_line < 0 && d.has_sig) {
                        d.def_line = T(name_k).line;
                        d.def_col = T(name_k).col;
                    }
                    d.end_line = std::max(d.end_line, T(e - 1).end_line);
                }
            }
        }
        if (want_locals_) Locals(s, e);
    }

    // The statement or binding start before token k: the first token of its line, or the token after
    // `let`/`where`/`do`/`of`/`{`/`;`; `stops` adds tokens that also end the walk.
    size_t StartBefore(size_t k, size_t s, std::initializer_list<std::string_view> stops) const {
        int depth = 0;
        size_t j = k;
        while (j > s) {
            const Tok &p = T(j - 1);
            const std::string_view x = p.text;
            if (p.kind == TK::Special && (x == ")" || x == "]" || x == "}")) depth++;
            if (p.kind == TK::Special && (x == "(" || x == "[" || x == "{")) {
                if (depth == 0) return j;
                depth--;
            }
            if (depth == 0) {
                if (p.kind == TK::Keyword && (x == "let" || x == "where" || x == "do" || x == "of" || x == "mdo")) return j;
                if (x == ";") return j;
                for (std::string_view st : stops) {
                    if (x == st && (p.kind == TK::ROp || p.kind == TK::Special)) return j;
                }
                if (T(j - 1).first && depth == 0) return j - 1;
            }
            j--;
        }
        return s;
    }

    void Bind(size_t a, size_t b, size_t s, size_t e) {
        for (size_t j = a; j < b; j++) {
            const Tok &t = T(j);
            if (t.kind != TK::VarId || !t.qual.empty()) continue;
            if (j + 1 < b && T(j + 1).kind == TK::ROp && T(j + 1).text == "=" ) {
                // a record pattern's field: `C {f = x}`
                bool in_braces = false;
                int d = 0;
                for (size_t q = j; q-- > a;) {
                    if (T(q).text == "}") d++;
                    if (T(q).text == "{") {
                        if (d == 0) {
                            in_braces = true;
                            break;
                        }
                        d--;
                    }
                }
                if (in_braces) continue;
            }
            Local l;
            l.name = std::string(t.name);
            l.tok = code_[j];
            l.scope_s = code_[s];
            l.scope_e = code_[e - 1];
            locals.push_back(l);
        }
    }

    // The names [s, e) binds: equation arguments, where/let bindings, `<-` binds, lambda and case patterns.
    void Locals(size_t s, size_t e) {
        const size_t first_local = locals.size();
        for (size_t k = s; k < e; k++) {
            const Tok &t = T(k);
            if (t.kind == TK::ROp && t.text == "=") {
                // Skip an `=` inside braces (record construction/update).
                int d = 0;
                bool braces = false;
                for (size_t q = k; q-- > s;) {
                    const std::string_view x = T(q).text;
                    if (T(q).first && q < k && d == 0 && !(x == "," || x == "}")) {
                        // reached the line start without an open brace
                    }
                    if (x == "}") d++;
                    if (x == "{") {
                        if (d == 0) {
                            braces = true;
                            break;
                        }
                        d--;
                    }
                    if (T(q).first) break;
                }
                if (braces) continue;
                size_t a = StartBefore(k, s, {});
                if (a < k && T(a).kind == TK::ROp && T(a).text == "|") continue;  // a guard's `=`
                size_t b = a;
                while (b < k && !(T(b).kind == TK::ROp && T(b).text == "|")) b++;
                if (a < b && T(a).kind == TK::VarId && b > a + 1 && T(a + 1).kind == TK::ROp && T(a + 1).text == "::") continue;
                // The declaration's own name (a top-level or method equation) is not a local.
                if (a == s && b > a + 1 && T(a).kind == TK::VarId && T(a + 1).kind != TK::VarSym && T(a + 1).text != "`") a++;
                if (a == s + 1 && b > a + 1 && T(s).text == "(" && T(s + 1).kind == TK::VarSym) a += 2;
                Bind(a, b, s, e);
            } else if (t.kind == TK::ROp && t.text == "<-") {
                const size_t a = StartBefore(k, s, {"|", ","});
                Bind(a, k, s, e);
            } else if (t.kind == TK::ROp && t.text == "\\") {
                if (k + 1 < e && T(k + 1).kind == TK::Keyword && T(k + 1).text == "case") continue;
                size_t b = k + 1;
                while (b < e && !(T(b).kind == TK::ROp && T(b).text == "->")) b++;
                Bind(k + 1, b, s, e);
            } else if (t.kind == TK::ROp && t.text == "->") {
                const size_t a = StartBefore(k, s, {"|"});
                if (a > s && T(a - 1).kind == TK::ROp && T(a - 1).text == "|") continue;  // multiway if
                bool skip = false;
                for (size_t j = a; j < k && !skip; j++) {
                    skip = T(j).kind == TK::ROp && (T(j).text == "\\" || T(j).text == "::" || T(j).text == "->" || T(j).text == "=");
                }
                if (skip || a == s) continue;
                Bind(a, k, s, e);
            } else if (t.kind == TK::VarId && t.first && k > s && k + 1 < e && T(k + 1).kind == TK::ROp &&
                       T(k + 1).text == "::") {
                // A local signature: its type for the binding's hover.
                size_t te = k + 2;
                while (te < e && !(T(te).first && T(te).col <= t.col)) te++;
                pending_types_.push_back({std::string(t.name), Join(k + 2, te)});
            }
        }
        for (size_t i = first_local; i < locals.size(); i++) {
            for (const auto &pt : pending_types_) {
                if (pt.first == locals[i].name) locals[i].type = pt.second;
            }
        }
        pending_types_.clear();
    }

    std::vector<std::pair<std::string, std::string>> pending_types_;
};

}  // namespace

// --- The library (haskell_lsp_stdlib.h) ---------------------------------------------------------

namespace {

struct StdIndex {
    std::unordered_map<std::string, std::vector<const HaskellStdEntry *>> by_module;
    std::unordered_map<std::string, std::vector<const HaskellStdEntry *>> by_name;
    std::vector<std::string> modules;
};

const StdIndex &Std() {
    static const StdIndex idx = [] {
        StdIndex s;
        for (size_t i = 0; i < kHaskellStdCount; i++) {
            const HaskellStdEntry &e = kHaskellStd[i];
            if (s.by_module.find(e.module) == s.by_module.end()) s.modules.emplace_back(e.module);
            s.by_module[e.module].push_back(&e);
            s.by_name[e.name].push_back(&e);
        }
        return s;
    }();
    return idx;
}

// Library modules mep knows under another name: Data.Map (lazy) and Data.Map.Strict export the same names.
std::string StdModule(const std::string &m) {
    if (m == "Data.Map" || m == "Data.Map.Lazy") return "Data.Map.Strict";
    if (m == "Data.List.NonEmpty") return "";
    if (m == "Data.ByteString.Char8") return "Data.ByteString";
    if (m == "Control.Monad.IO.Class" || m == "Control.Monad.ST") return "";
    return m;
}

const std::vector<const HaskellStdEntry *> &StdOf(const std::string &module) {
    static const std::vector<const HaskellStdEntry *> none;
    const auto it = Std().by_module.find(StdModule(module));
    return it == Std().by_module.end() ? none : it->second;
}

// --- Parsing and the index --------------------------------------------------------------------

std::shared_ptr<FileDecls> ExtractDecls(const std::string &path, std::string_view text) {
    auto fd = std::make_shared<FileDecls>();
    fd->path = path;
    const std::vector<Tok> toks = Lex(text);
    Extractor(text, toks, fd.get(), false).Run();
    fd->BuildMaps();
    return fd;
}

TSParser *Parser() {
    static TSParser *parser = [] {
        TSParser *p = ts_parser_new();
        ts_parser_set_language(p, tree_sitter_haskell());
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
    return ExtractDecls(path, text);
}

bool IsHaskellFile(const fs::path &p) {
    const std::string e = p.extension().string();
    const std::string name = p.filename().string();
    return e == ".hs" || (name.size() > 8 && name.compare(name.size() - 8, 8, ".hs-boot") == 0);
}

// The Haskell files under `dir`. Symlinked directories (a nix `result`), build output (build/,
// dist-newstyle/, .stack-work, a CMake build tree), node_modules and hidden directories are not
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
            if (IsHaskellFile(e.path()) && e.is_regular_file(ec)) out->push_back(e.path().string());
            continue;
        }
        if (e.is_directory(ec)) {
            if (name == "build" || name == "target" || name == "node_modules" || name == "venv" || name == "_deps" ||
                name == "__pycache__" || name == "CMakeFiles" || name == "result" || name == "dist-newstyle" ||
                name == "dist" || name == "_build" || name == "bin" || name == "obj") {
                continue;
            }
            ScanDir(e.path(), out, depth + 1, budget);
        } else if (IsHaskellFile(e.path())) {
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

class HaskellLspDocument {
public:
    std::vector<std::string> lines;
    std::string text;
    std::string path;
    std::string real;
    std::vector<Tok> toks;
    std::vector<size_t> code;      // code token indices
    TSTree *tree = nullptr;
    std::shared_ptr<FileDecls> decls;
    std::vector<Local> locals;

    HaskellLspDocument() = default;
    HaskellLspDocument(const HaskellLspDocument &) = delete;
    HaskellLspDocument &operator=(const HaskellLspDocument &) = delete;
    ~HaskellLspDocument() {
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
};

// What a name resolves to: a local, declarations, library entries, or a module.
struct Target {
    const Local *local = nullptr;
    std::vector<Ref> decls;
    std::vector<const HaskellStdEntry *> std;
    std::string module;  // a module name (import line, qualifier)
    bool any() const { return local || !decls.empty() || !std.empty() || !module.empty(); }
};

// The files a document sees: itself, then the index (minus its own file).
std::vector<const FileDecls *> Files(const HaskellLspDocument *doc) {
    std::vector<const FileDecls *> out;
    if (doc) out.push_back(doc->decls.get());
    for (const auto &kv : IndexFiles()) {
        if (doc && !doc->real.empty() && kv.second->real == doc->real) continue;
        out.push_back(kv.second.get());
    }
    return out;
}

std::vector<const FileDecls *> ModuleFiles(const std::vector<const FileDecls *> &files, const std::string &module) {
    std::vector<const FileDecls *> out;
    for (const FileDecls *f : files) {
        if (!f->module.empty() && f->module == module) out.push_back(f);
    }
    return out;
}

// The modules `qual` names in `file`: its imports `as qual` or of module `qual`.
std::vector<std::string> ModulesFor(const FileDecls &file, const std::string &qual) {
    std::vector<std::string> out;
    for (const Import &im : file.imports) {
        if (im.alias == qual || (im.alias.empty() && im.module == qual) || im.module == qual) {
            if (std::find(out.begin(), out.end(), im.module) == out.end()) out.push_back(im.module);
        }
    }
    if (out.empty()) out.push_back(qual);
    return out;
}

void LookupInModule(const std::vector<const FileDecls *> &files, const std::string &module, const std::string &name,
                    Target *t, int depth) {
    if (depth > 4) return;
    const size_t before = t->decls.size() + t->std.size();
    for (const FileDecls *f : ModuleFiles(files, module)) {
        const auto it = f->by_name.find(name);
        if (it != f->by_name.end()) {
            for (int i : it->second) t->decls.push_back({f, i});
        }
        if (t->decls.size() + t->std.size() > before) continue;
        for (const Reexport &r : f->reexports) {
            if (!r.name.empty() && r.name != name) continue;
            for (const std::string &m : ModulesFor(*f, r.qual)) LookupInModule(files, m, name, t, depth + 1);
        }
    }
    if (t->decls.size() + t->std.size() > before) return;
    for (const HaskellStdEntry *e : StdOf(module)) {
        if (name == e->name) t->std.push_back(e);
    }
}

// Every name module `module` offers (declarations and re-exports), for completion.
void NamesInModule(const std::vector<const FileDecls *> &files, const std::string &module, std::vector<Ref> *decls,
                   std::vector<const HaskellStdEntry *> *std_out, std::set<std::string> *seen_modules) {
    if (!seen_modules->insert(module).second || seen_modules->size() > 12) return;
    for (const FileDecls *f : ModuleFiles(files, module)) {
        for (size_t i = 0; i < f->decls.size(); i++) {
            const DK k = f->decls[i].kind;
            if (k == DK::Module || k == DK::Instance) continue;
            decls->push_back({f, static_cast<int>(i)});
        }
        for (const Reexport &r : f->reexports) {
            for (const std::string &m : ModulesFor(*f, r.qual)) {
                if (r.name.empty()) {
                    NamesInModule(files, m, decls, std_out, seen_modules);
                } else {
                    Target t;
                    LookupInModule(files, m, r.name, &t, 1);
                    for (const Ref &d : t.decls) decls->push_back(d);
                    for (const HaskellStdEntry *e : t.std) std_out->push_back(e);
                }
            }
        }
    }
    for (const HaskellStdEntry *e : StdOf(module)) std_out->push_back(e);
}

bool ImportBrings(const Import &im, const std::string &name) {
    if (im.qualified) return false;
    if (!im.has_list) return true;
    const bool listed = std::find(im.names.begin(), im.names.end(), name) != im.names.end();
    if (im.hiding) return !listed;
    return listed || im.list_has_subs;
}

class Analyzer {
public:
    explicit Analyzer(const HaskellLspDocument &doc) : doc_(doc), files_(Files(&doc)) {}

    const HaskellLspDocument &doc() const { return doc_; }
    const std::vector<const FileDecls *> &files() const { return files_; }
    const Tok &C(size_t k) const { return doc_.toks[doc_.code[k]]; }
    size_t NC() const { return doc_.code.size(); }

    // The local `name` visible at token index `tok`.
    const Local *LocalAt(size_t tok, const std::string &name) const {
        const Local *best = nullptr;
        for (const Local &l : doc_.locals) {
            if (l.name != name || tok < l.scope_s || tok > l.scope_e) continue;
            if (!best || l.tok <= tok) best = &l;
        }
        return best;
    }

    bool HasPrelude() const {
        if (doc_.decls->no_prelude) return false;
        for (const Import &im : doc_.decls->imports) {
            if (im.module == "Prelude") return false;  // handled as an import
        }
        return true;
    }

    // An unqualified name: locals, the document, the unqualified imports, the Prelude; then anywhere.
    void Unqualified(const std::string &name, size_t tok, Target *t, bool include_locals = true) const {
        if (include_locals) {
            t->local = LocalAt(tok, name);
            if (t->local) return;
        }
        const auto it = doc_.decls->by_name.find(name);
        if (it != doc_.decls->by_name.end()) {
            for (int i : it->second) t->decls.push_back({doc_.decls.get(), i});
            return;
        }
        for (const Import &im : doc_.decls->imports) {
            if (!ImportBrings(im, name)) continue;
            LookupInModule(files_, im.module, name, t, 0);
        }
        if (t->decls.empty() && t->std.empty() && HasPrelude()) LookupInModule(files_, "Prelude", name, t, 0);
        if (!t->decls.empty() || !t->std.empty()) return;
        // Not in scope by the imports (a module that is not indexed, a re-export not followed): any match.
        for (const FileDecls *f : files_) {
            const auto jt = f->by_name.find(name);
            if (jt == f->by_name.end()) continue;
            for (int i : jt->second) t->decls.push_back({f, i});
            if (t->decls.size() > 20) break;
        }
        if (!t->decls.empty()) return;
        const auto st = Std().by_name.find(name);
        if (st != Std().by_name.end()) {
            for (const HaskellStdEntry *e : st->second) t->std.push_back(e);
        }
    }

    void Qualified(const std::string &qual, const std::string &name, Target *t) const {
        for (const std::string &m : ModulesFor(*doc_.decls, qual)) LookupInModule(files_, m, name, t, 0);
        if (qual == doc_.decls->module && t->decls.empty()) {
            const auto it = doc_.decls->by_name.find(name);
            if (it != doc_.decls->by_name.end()) {
                for (int i : it->second) t->decls.push_back({doc_.decls.get(), i});
            }
        }
    }

    // What the token at doc.toks[ti] names.
    Target Resolve(size_t ti) const {
        Target t;
        const Tok &tok = doc_.toks[ti];
        if (!IsName(tok)) return t;
        // A module name in an import or the header.
        for (const Import &im : doc_.decls->imports) {
            if (im.line == tok.line && im.col == tok.col) {
                t.module = im.module;
                return t;
            }
        }
        if (doc_.decls->module_line == tok.line && doc_.decls->module_col == tok.col) {
            t.module = doc_.decls->module;
            return t;
        }
        const std::string name(tok.name);
        if (!tok.qual.empty()) {
            Qualified(std::string(tok.qual), name, &t);
            return t;
        }
        // A declaration site: itself.
        for (size_t i = 0; i < doc_.decls->decls.size(); i++) {
            const Decl &d = doc_.decls->decls[i];
            if (d.kind == DK::Module || d.kind == DK::Instance) continue;
            if ((d.line == tok.line && d.col == tok.col) || (d.def_line == tok.line && d.def_col == tok.col)) {
                t.decls.push_back({doc_.decls.get(), static_cast<int>(i)});
                return t;
            }
        }
        Unqualified(name, ti, &t);
        return t;
    }

private:
    const HaskellLspDocument &doc_;
    std::vector<const FileDecls *> files_;
};

// The token (index into doc.toks) covering (line, col), preferring a name; -1 if none.
int TokAt(const HaskellLspDocument &doc, int line, int col) {
    const auto lb = std::lower_bound(doc.toks.begin(), doc.toks.end(), line,
                                     [](const Tok &t, int l) { return t.end_line < l; });
    int best = -1;
    for (auto it = lb; it != doc.toks.end() && it->line <= line; ++it) {
        const Tok &t = *it;
        const bool after_start = t.line < line || t.col <= col;
        const bool before_end = t.end_line > line || col <= t.end_col;
        if (after_start && before_end) {
            const int idx = static_cast<int>(it - doc.toks.begin());
            if (best < 0 || (IsName(t) && !IsName(doc.toks[static_cast<size_t>(best)])) ||
                (col < t.end_col && IsName(t) == IsName(doc.toks[static_cast<size_t>(best)]))) {
                best = idx;
            }
        }
    }
    return best;
}

int NameAt(const HaskellLspDocument &doc, int line, int col) {
    const int k = TokAt(doc, line, col);
    if (k < 0) return -1;
    const Tok &t = doc.toks[static_cast<size_t>(k)];
    if (!IsName(t) || t.kind == TK::Keyword) return -1;
    return k;
}

std::string ArgsMarkdown(const std::vector<Arg> &args) {
    std::string s;
    for (const Arg &a : args) {
        if (a.doc.empty()) continue;
        s += "- " + Code(a.type) + " — " + InlineHaddock(Collapse(a.doc)) + "\n";
    }
    if (s.empty()) return s;
    s.pop_back();
    return "**Arguments**\n\n" + s;
}

std::string DeclMarkdown(const Decl &d, const FileDecls *file) {
    std::string s = "```haskell\n" + d.signature + "\n```";
    if (d.kind == DK::Constructor) s += "\n\nConstructor of " + Code(d.container) + ".";
    if (d.kind == DK::Field) s += "\n\nField of " + Code(d.container) + ".";
    if (d.kind == DK::Method) s += "\n\nMethod of class " + Code(d.container) + ".";
    if (!d.doc.empty()) s += "\n\n" + RenderHaddock(d.doc);
    const std::string args = ArgsMarkdown(d.args);
    if (!args.empty()) s += "\n\n" + args;
    if (!d.result_doc.empty()) s += "\n\n**Returns** " + Code(d.result) + " — " + InlineHaddock(Collapse(d.result_doc));
    if (file && !file->module.empty()) s += "\n\n*" + file->module + "*";
    return s;
}

std::string StdMarkdown(const HaskellStdEntry &e) {
    std::string s = "```haskell\n" + std::string(e.signature) + "\n```";
    if (std::strcmp(e.kind, "method") == 0) s += "\n\nMethod of class " + Code(e.container) + ".";
    if (std::strcmp(e.kind, "constructor") == 0) s += "\n\nConstructor of " + Code(e.container) + ".";
    if (e.doc[0]) s += "\n\n" + RenderHaddock(e.doc);
    s += "\n\n*" + std::string(e.module) + "*";
    return s;
}

// The members a type or class lists in its documentation.
std::string MembersMarkdown(const FileDecls &f, const Decl &d) {
    std::string out;
    int n = 0;
    for (const Decl &m : f.decls) {
        if (m.container != d.name || !(m.kind == DK::Constructor || m.kind == DK::Field || m.kind == DK::Method || m.kind == DK::Family)) continue;
        if (n++ >= 200) break;
        const std::string sum = FirstSentence(m.doc);
        out += "- " + Code(m.kind == DK::Constructor && m.signature.size() > 80 ? m.name : m.signature) +
               (sum.empty() ? "" : " — " + sum) + "\n";
    }
    if (out.empty()) return out;
    out.pop_back();
    const char *title = d.kind == DK::Class ? "**Methods**" : "**Constructors and fields**";
    return std::string(title) + "\n\n" + out;
}

std::string ModuleMarkdown(const std::vector<const FileDecls *> &files, const std::string &module) {
    std::string s = "```haskell\nmodule " + module + "\n```";
    for (const FileDecls *f : ModuleFiles(files, module)) {
        if (!f->module_doc.empty()) {
            s += "\n\n" + RenderHaddock(f->module_doc);
            break;
        }
    }
    if (!StdOf(module).empty()) s += "\n\n(" + std::to_string(StdOf(module).size()) + " names known to mep-haskell-lsp)";
    return s;
}

std::string TargetMarkdown(const Analyzer &a, const Target &t, const Tok *tok) {
    if (!t.module.empty()) return ModuleMarkdown(a.files(), t.module);
    if (t.local) {
        std::string s = "```haskell\n" + t.local->name + (t.local->type.empty() ? "" : " :: " + t.local->type) + "\n```";
        const Tok &b = a.doc().toks[t.local->tok];
        s += "\n\nLocal binding (line " + std::to_string(b.line + 1) + ").";
        (void)tok;
        return s;
    }
    std::string out;
    int shown = 0;
    for (const Ref &r : t.decls) {
        if (shown >= 4) break;
        if (!out.empty()) out += "\n\n---\n\n";
        out += DeclMarkdown(r.d(), r.file);
        shown++;
    }
    for (const HaskellStdEntry *e : t.std) {
        if (shown >= 4) break;
        if (!out.empty()) out += "\n\n---\n\n";
        out += StdMarkdown(*e);
        shown++;
    }
    return out;
}

HaskellLspKind CompletionKind(DK k, const std::string &name) {
    switch (k) {
    case DK::Function:
    case DK::Foreign: return name.empty() || IsIdStart(static_cast<unsigned char>(name[0])) ? HaskellLspKind::Function : HaskellLspKind::Operator;
    case DK::Data:
    case DK::Newtype: return HaskellLspKind::Struct;
    case DK::Type:
    case DK::Family: return HaskellLspKind::TypeParameter;
    case DK::Class: return HaskellLspKind::Interface;
    case DK::Method: return HaskellLspKind::Method;
    case DK::Constructor: return HaskellLspKind::EnumMember;
    case DK::Field: return HaskellLspKind::Field;
    case DK::Pattern: return HaskellLspKind::Constant;
    case DK::Module: return HaskellLspKind::Module;
    case DK::Instance: return HaskellLspKind::Class;
    }
    return HaskellLspKind::Text;
}

HaskellLspKind StdKind(const HaskellStdEntry &e) {
    const std::string k = e.kind;
    if (k == "class") return HaskellLspKind::Interface;
    if (k == "data") return HaskellLspKind::Struct;
    if (k == "type") return HaskellLspKind::TypeParameter;
    if (k == "constructor") return HaskellLspKind::EnumMember;
    if (k == "method") return HaskellLspKind::Method;
    return IsIdStart(static_cast<unsigned char>(e.name[0])) ? HaskellLspKind::Function : HaskellLspKind::Operator;
}

HaskellLspSymbolKind SymbolKind(DK k) {
    switch (k) {
    case DK::Module: return HaskellLspSymbolKind::Module;
    case DK::Function: return HaskellLspSymbolKind::Function;
    case DK::Foreign: return HaskellLspSymbolKind::Function;
    case DK::Data:
    case DK::Newtype: return HaskellLspSymbolKind::Struct;
    case DK::Type:
    case DK::Family: return HaskellLspSymbolKind::TypeParameter;
    case DK::Class: return HaskellLspSymbolKind::Interface;
    case DK::Method: return HaskellLspSymbolKind::Method;
    case DK::Instance: return HaskellLspSymbolKind::Class;
    case DK::Constructor: return HaskellLspSymbolKind::EnumMember;
    case DK::Field: return HaskellLspSymbolKind::Field;
    case DK::Pattern: return HaskellLspSymbolKind::Constant;
    }
    return HaskellLspSymbolKind::Variable;
}

const char *const kKeywords[] = {
    "module", "where", "import", "qualified", "as", "hiding", "data", "newtype", "type", "family", "class",
    "instance", "deriving", "do", "let", "in", "if", "then", "else", "case", "of", "forall", "infixl", "infixr",
    "infix", "foreign", "pattern", "default", "mdo", "via", "stock", "anyclass",
};

}  // namespace

// --- The API ----------------------------------------------------------------------------------------

std::string HaskellLspHaddockToMarkdown(const std::string &haddock) { return RenderHaddock(haddock); }

std::shared_ptr<const HaskellLspDocument> HaskellLspAnalyze(const std::vector<std::string> &lines, const std::string &path) {
    auto doc = std::make_shared<HaskellLspDocument>();
    doc->lines = lines;
    if (doc->lines.empty()) doc->lines.emplace_back();
    doc->path = path.empty() ? std::string() : Canonical(path);
    doc->real = path.empty() ? std::string() : RealPath(doc->path);
    doc->text = JoinLines(doc->lines);
    doc->toks = Lex(doc->text);
    for (size_t i = 0; i < doc->toks.size(); i++) {
        if (IsCode(doc->toks[i])) doc->code.push_back(i);
    }
    doc->tree = ts_parser_parse_string(Parser(), nullptr, doc->text.data(), static_cast<uint32_t>(doc->text.size()));
    auto fd = std::make_shared<FileDecls>();
    fd->path = doc->path;
    fd->real = doc->real;
    Extractor ex(doc->text, doc->toks, fd.get(), true);
    ex.Run();
    fd->BuildMaps();
    doc->locals = std::move(ex.locals);
    doc->decls = fd;
    return doc;
}

void HaskellLspSetWorkspace(const std::vector<std::string> &roots) {
    auto &index = IndexFiles();
    index.clear();
    // MEP_HASKELL_PATH first: the binding a workspace uses is what completion needs most.
    std::vector<std::string> all_roots = SplitPathList(std::getenv("MEP_HASKELL_PATH"));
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

void HaskellLspIndexFile(const std::string &path) {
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

size_t HaskellLspIndexSize() {
    size_t n = 0;
    for (const auto &kv : IndexFiles()) n += kv.second->decls.size();
    return n;
}

std::string HaskellLspDocFor(const std::string &name_in, const HaskellLspDocument *doc) {
    std::string name = Trim(name_in);
    if (name.size() > 2 && name.front() == '(' && name.back() == ')') name = name.substr(1, name.size() - 2);
    if (name.empty()) return std::string();
    const std::vector<const FileDecls *> files = Files(doc);
    // A module name.
    if (!ModuleFiles(files, name).empty() || (std::isupper(static_cast<unsigned char>(name[0])) && !StdOf(name).empty() &&
                                              name.find('.') != std::string::npos)) {
        return ModuleMarkdown(files, name);
    }
    Target t;
    // `Qual.name`: Qual a module, or an import alias of `doc`.
    const std::vector<Tok> toks = Lex(name);
    if (toks.size() == 1 && !toks[0].qual.empty()) {
        const std::string qual(toks[0].qual), last(toks[0].name);
        if (doc) {
            for (const std::string &m : ModulesFor(*doc->decls, qual)) LookupInModule(files, m, last, &t, 0);
        } else {
            LookupInModule(files, qual, last, &t, 0);
        }
        if (t.decls.empty() && t.std.empty()) {
            if (ModuleFiles(files, qual).empty() && StdOf(qual).empty()) {
                // A type's member: `DataFrame.dataFrameSelect`-like names fall back to the last segment.
                name = last;
            } else {
                return std::string();
            }
        }
    }
    if (t.decls.empty() && t.std.empty()) {
        for (const FileDecls *f : files) {
            const auto it = f->by_name.find(name);
            if (it == f->by_name.end()) continue;
            for (int i : it->second) t.decls.push_back({f, i});
        }
        if (t.decls.empty()) {
            const auto st = Std().by_name.find(name);
            if (st != Std().by_name.end()) {
                // The Prelude's first.
                for (const HaskellStdEntry *e : st->second) {
                    if (std::strcmp(e->module, "Prelude") == 0) t.std.push_back(e);
                }
                for (const HaskellStdEntry *e : st->second) {
                    if (std::strcmp(e->module, "Prelude") != 0) t.std.push_back(e);
                }
            }
        }
    }
    std::string out;
    int shown = 0;
    std::stable_sort(t.decls.begin(), t.decls.end(),
                     [](const Ref &a, const Ref &b) { return IsTypeKind(a.d().kind) && !IsTypeKind(b.d().kind); });
    for (const Ref &r : t.decls) {
        if (shown >= 12) break;
        if (!out.empty()) out += "\n\n---\n\n";
        out += DeclMarkdown(r.d(), r.file);
        if (IsTypeKind(r.d().kind)) {
            const std::string members = MembersMarkdown(*r.file, r.d());
            if (!members.empty()) out += "\n\n" + members;
        }
        shown++;
    }
    for (const HaskellStdEntry *e : t.std) {
        if (shown >= 12) break;
        if (!out.empty()) out += "\n\n---\n\n";
        out += StdMarkdown(*e);
        shown++;
    }
    return out;
}

std::vector<HaskellLspOutlineRow> HaskellLspOutline(const HaskellLspDocument &doc) {
    std::vector<HaskellLspOutlineRow> out;
    for (const Decl &d : doc.decls->decls) {
        HaskellLspOutlineRow r;
        r.kind = KindWord(d.kind);
        r.name = d.name;
        r.signature = d.signature;
        r.summary = FirstSentence(d.doc);
        r.line = d.line;
        r.depth = d.kind == DK::Module                                                  ? 0
                  : d.kind == DK::Field                                                  ? 3
                  : (d.kind == DK::Constructor || (!d.container.empty() && d.kind != DK::Field)) ? 2
                                                                                         : 1;
        if (doc.decls->module.empty()) r.depth = std::max(0, r.depth - 1);
        out.push_back(r);
    }
    return out;
}

std::vector<HaskellLspDiagnostic> HaskellLspDiagnostics(const HaskellLspDocument &doc) {
    std::vector<HaskellLspDiagnostic> out;
    if (!doc.tree) return out;
    std::function<void(TSNode, int)> walk = [&](TSNode n, int depth) {
        if (out.size() >= 100 || depth > 500) return;
        if (ts_node_is_missing(n)) {
            HaskellLspDiagnostic d;
            const TSPoint p = ts_node_start_point(n);
            d.range = {static_cast<int>(p.row), static_cast<int>(p.column), static_cast<int>(p.row), static_cast<int>(p.column)};
            d.code = "missing";
            std::string what = ts_node_type(n);
            // The layout scanner's virtual tokens: `_layout_end` and the like.
            if (what.find("layout") != std::string::npos || what == "_cond_layout_semicolon" || what.empty()) what = "end of block";
            else what = "'" + what + "'";
            d.message = "syntax error: missing " + what;
            out.push_back(d);
            return;
        }
        if (ts_node_is_error(n)) {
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
            HaskellLspDiagnostic d;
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

std::string HaskellLspFormatDiagnostic(const std::string &path, const HaskellLspDiagnostic &d) {
    const char *sev = d.severity == HaskellLspSeverity::Error         ? "error"
                      : d.severity == HaskellLspSeverity::Warning     ? "warning"
                      : d.severity == HaskellLspSeverity::Information ? "info"
                                                                      : "hint";
    return path + ":" + std::to_string(d.range.line + 1) + ":" + std::to_string(d.range.col + 1) + ": " + sev + ": " +
           d.message + " [" + d.code + "]";
}

bool HaskellLspDiagnosticFails(const HaskellLspDiagnostic &d) {
    return d.severity == HaskellLspSeverity::Error || d.severity == HaskellLspSeverity::Warning;
}

std::vector<HaskellLspCompletionItem> HaskellLspCompletions(const HaskellLspDocument &doc, int line, int col) {
    std::vector<HaskellLspCompletionItem> out;
    if (line < 0 || static_cast<size_t>(line) >= doc.lines.size()) return out;
    const std::string &l = doc.lines[static_cast<size_t>(line)];
    col = std::max(0, std::min(col, static_cast<int>(l.size())));
    // Inside a string or comment: nothing.
    {
        const int at = TokAt(doc, line, col > 0 ? col - 1 : 0);
        if (at >= 0) {
            const Tok &t = doc.toks[static_cast<size_t>(at)];
            const bool inside = (t.line < line || t.col < col) && (t.end_line > line || col < t.end_col ||
                                                                   (t.kind == TK::Comment && t.text.rfind("--", 0) == 0));
            if (inside && (t.kind == TK::String || t.kind == TK::Comment || t.kind == TK::Char)) return out;
        }
    }
    int ws = col;
    while (ws > 0 && IsIdChar(static_cast<unsigned char>(l[static_cast<size_t>(ws - 1)]))) ws--;
    const std::string prefix = l.substr(static_cast<size_t>(ws), static_cast<size_t>(col - ws));
    // `Qual.prefix`: the qualifier before the dot.
    std::string qual;
    bool record_dot = false;
    if (ws > 0 && l[static_cast<size_t>(ws - 1)] == '.') {
        int q = ws - 1;
        while (q > 0 && (IsIdChar(static_cast<unsigned char>(l[static_cast<size_t>(q - 1)])) || l[static_cast<size_t>(q - 1)] == '.')) q--;
        std::string chain = l.substr(static_cast<size_t>(q), static_cast<size_t>(ws - 1 - q));
        if (!chain.empty() && std::isupper(static_cast<unsigned char>(chain[0]))) {
            qual = chain;
        } else if (!chain.empty() && IsIdStart(static_cast<unsigned char>(chain[0]))) {
            record_dot = true;  // OverloadedRecordDot: `value.field`
        }
    }
    std::set<std::string> seen;
    const size_t limit = 2000;
    auto add = [&](const std::string &label, HaskellLspKind kind, const std::string &detail, const std::string &docs) {
        if (out.size() >= limit) return;
        if (!prefix.empty() && !LowerStartsWith(label, prefix)) return;
        if (!seen.insert(label + "\x01" + detail).second) return;
        HaskellLspCompletionItem it;
        it.label = label;
        it.insert_text = label;
        it.kind = kind;
        it.detail = detail;
        it.documentation = docs;
        it.replace_start = ws;
        it.replace_end = col;
        out.push_back(it);
    };
    auto add_decl = [&](const Ref &r) {
        const Decl &d = r.d();
        std::string docs = d.doc.empty() ? std::string() : RenderHaddock(d.doc);
        if (!r.file->module.empty()) docs += (docs.empty() ? "" : "\n\n") + std::string("*") + r.file->module + "*";
        add(d.name, CompletionKind(d.kind, d.name), d.signature, docs);
    };
    auto add_std = [&](const HaskellStdEntry *e) {
        if (!IsIdStart(static_cast<unsigned char>(e->name[0]))) return;
        std::string docs = e->doc[0] ? RenderHaddock(e->doc) : std::string();
        docs += (docs.empty() ? "" : "\n\n") + std::string("*") + e->module + "*";
        add(e->name, StdKind(*e), e->signature, docs);
    };
    Analyzer a(doc);
    // `import Data.M`: module names.
    {
        const std::string t = Trim(l.substr(0, static_cast<size_t>(col)));
        if (t.rfind("import", 0) == 0 && t.find('(') == std::string::npos && (t.size() == 6 || t[6] == ' ')) {
            int ms = ws;
            while (ms > 0 && (IsIdChar(static_cast<unsigned char>(l[static_cast<size_t>(ms - 1)])) || l[static_cast<size_t>(ms - 1)] == '.')) ms--;
            const std::string mprefix = l.substr(static_cast<size_t>(ms), static_cast<size_t>(col - ms));
            std::set<std::string> mods;
            for (const FileDecls *f : a.files()) {
                if (!f->module.empty()) mods.insert(f->module);
            }
            for (const std::string &m : Std().modules) mods.insert(m);
            for (const std::string &m : mods) {
                if (!LowerStartsWith(m, mprefix) || m == doc.decls->module) continue;
                HaskellLspCompletionItem it;
                it.label = m;
                it.insert_text = m;
                it.kind = HaskellLspKind::Module;
                it.replace_start = ms;
                it.replace_end = col;
                out.push_back(it);
            }
            if (!out.empty() || qual.empty()) {
                for (const char *kw : {"qualified", "as", "hiding"}) {
                    if (!prefix.empty() && LowerStartsWith(kw, prefix)) add(kw, HaskellLspKind::Keyword, "", "");
                }
                return out;
            }
        }
    }
    if (!qual.empty()) {
        std::vector<Ref> decls;
        std::vector<const HaskellStdEntry *> std_entries;
        std::set<std::string> seen_modules;
        for (const std::string &m : ModulesFor(*doc.decls, qual)) NamesInModule(a.files(), m, &decls, &std_entries, &seen_modules);
        if (qual == doc.decls->module) {
            for (size_t i = 0; i < doc.decls->decls.size(); i++) decls.push_back({doc.decls.get(), static_cast<int>(i)});
        }
        for (const Ref &r : decls) {
            if (r.d().kind == DK::Module || r.d().kind == DK::Instance) continue;
            add_decl(r);
        }
        for (const HaskellStdEntry *e : std_entries) add_std(e);
        // Sub-modules: `Data.` -> Map, List, ...
        std::set<std::string> subs;
        for (const std::string &m : Std().modules) {
            if (m.size() > qual.size() + 1 && m.compare(0, qual.size() + 1, qual + ".") == 0) {
                subs.insert(m.substr(qual.size() + 1, m.find('.', qual.size() + 1) - qual.size() - 1));
            }
        }
        for (const std::string &s : subs) add(s, HaskellLspKind::Module, qual + "." + s, "");
        return out;
    }
    if (record_dot) {
        for (const FileDecls *f : a.files()) {
            for (size_t i = 0; i < f->decls.size(); i++) {
                if (f->decls[i].kind == DK::Field) add_decl({f, static_cast<int>(i)});
            }
        }
        return out;
    }
    // Locals in scope.
    size_t cur_tok = static_cast<size_t>(std::lower_bound(doc.toks.begin(), doc.toks.end(), std::make_pair(line, col),
                                                          [](const Tok &t, const std::pair<int, int> &p) {
                                                              return t.line < p.first || (t.line == p.first && t.col < p.second);
                                                          }) -
                                         doc.toks.begin());
    if (cur_tok > 0) cur_tok--;
    for (const Local &lc : doc.locals) {
        if (cur_tok < lc.scope_s || cur_tok > lc.scope_e) continue;
        add(lc.name, HaskellLspKind::Variable, lc.type.empty() ? std::string("local") : lc.name + " :: " + lc.type, "");
    }
    // The document's declarations.
    for (size_t i = 0; i < doc.decls->decls.size(); i++) {
        const Decl &d = doc.decls->decls[i];
        if (d.kind == DK::Module || d.kind == DK::Instance) continue;
        add_decl({doc.decls.get(), static_cast<int>(i)});
    }
    // The unqualified imports and the Prelude.
    {
        std::vector<Ref> decls;
        std::vector<const HaskellStdEntry *> std_entries;
        std::set<std::string> seen_modules;
        for (const Import &im : doc.decls->imports) {
            if (im.qualified) continue;
            std::vector<Ref> d1;
            std::vector<const HaskellStdEntry *> s1;
            NamesInModule(a.files(), im.module, &d1, &s1, &seen_modules);
            for (const Ref &r : d1) {
                if (ImportBrings(im, r.d().name)) decls.push_back(r);
            }
            for (const HaskellStdEntry *e : s1) {
                if (ImportBrings(im, e->name)) std_entries.push_back(e);
            }
        }
        if (a.HasPrelude()) {
            for (const HaskellStdEntry *e : StdOf("Prelude")) std_entries.push_back(e);
        }
        for (const Ref &r : decls) add_decl(r);
        for (const HaskellStdEntry *e : std_entries) add_std(e);
    }
    for (const char *kw : kKeywords) add(kw, HaskellLspKind::Keyword, "", "");
    // Qualifiers: the import aliases.
    for (const Import &im : doc.decls->imports) {
        const std::string q = im.alias.empty() ? im.module : im.alias;
        add(q, HaskellLspKind::Module, "import " + std::string(im.qualified ? "qualified " : "") + im.module, "");
    }
    return out;
}

HaskellLspHoverInfo HaskellLspHover(const HaskellLspDocument &doc, int line, int col) {
    HaskellLspHoverInfo info;
    const int k = NameAt(doc, line, col);
    if (k < 0) return info;
    const Tok &t = doc.toks[static_cast<size_t>(k)];
    Analyzer a(doc);
    // On the qualifier of `M.x`: the module.
    Target target;
    if (!t.qual.empty() && t.line == line && col < t.col + static_cast<int>(t.qual.size())) {
        const std::vector<std::string> mods = ModulesFor(*doc.decls, std::string(t.qual));
        target.module = mods.front();
        info.range = {t.line, t.col, t.line, t.col + static_cast<int>(t.qual.size())};
    } else {
        target = a.Resolve(static_cast<size_t>(k));
        info.range = {t.line, t.col, t.end_line, t.end_col};
    }
    if (!target.any()) return info;
    info.text = TargetMarkdown(a, target, &t);
    info.found = !info.text.empty();
    return info;
}

HaskellLspSignatureHelp HaskellLspSignatureAt(const HaskellLspDocument &doc, int line, int col) {
    HaskellLspSignatureHelp sh;
    if (line < 0 || static_cast<size_t>(line) >= doc.lines.size()) return sh;
    Analyzer a(doc);
    // The last code token before the cursor.
    int last = -1;
    for (size_t i = 0; i < doc.code.size(); i++) {
        const Tok &t = a.C(i);
        if (t.line > line || (t.line == line && t.col >= col)) break;
        last = static_cast<int>(i);
    }
    if (last < 0) return sh;
    const Tok &lt = a.C(static_cast<size_t>(last));
    const bool touching = lt.end_line == line && lt.end_col == col && IsName(lt);
    // Walk back over the application's atoms to its head.
    std::vector<int> atoms;
    int k = last;
    int base_col = -1;
    while (k >= 0 && last - k < 2000) {
        const Tok &t = a.C(static_cast<size_t>(k));
        const std::string_view x = t.text;
        if (t.kind == TK::Special && (x == ")" || x == "]" || x == "}")) {
            int depth = 0, j = k;
            for (; j >= 0; j--) {
                const std::string_view y = a.C(static_cast<size_t>(j)).text;
                if (y == ")" || y == "]" || y == "}") depth++;
                if (y == "(" || y == "[" || y == "{") {
                    if (--depth == 0) break;
                }
            }
            if (j < 0) break;
            atoms.push_back(j);
            k = j - 1;
            continue;
        }
        if (t.kind == TK::Special && (x == "(" || x == "[" || x == "{" || x == "," || x == ";" || x == "`")) break;
        if (t.kind == TK::ROp || t.kind == TK::VarSym || t.kind == TK::ConSym) break;
        if (t.kind == TK::Keyword) break;
        atoms.push_back(k);
        if (t.first) {
            // A continuation line (indented more than the line before) belongs to the same application.
            if (k > 0 && base_col < 0) base_col = t.col;
            const Tok &p = a.C(static_cast<size_t>(k - 1 >= 0 ? k - 1 : 0));
            int prev_first = k - 1;
            while (prev_first > 0 && !a.C(static_cast<size_t>(prev_first)).first) prev_first--;
            if (k == 0 || t.col <= a.C(static_cast<size_t>(prev_first)).col) break;
            (void)p;
        }
        k--;
    }
    if (atoms.empty()) return sh;
    std::reverse(atoms.begin(), atoms.end());
    const Tok &head = a.C(static_cast<size_t>(atoms[0]));
    if (head.kind != TK::VarId && head.kind != TK::ConId) return sh;
    int nargs = static_cast<int>(atoms.size()) - 1;
    if (touching && nargs > 0) nargs--;
    if (touching && nargs == 0 && atoms.size() == 1) return sh;  // still typing the function's name
    const Target target = a.Resolve(doc.code[static_cast<size_t>(atoms[0])]);
    std::string name, type, docs;
    std::vector<Arg> args;
    if (!target.decls.empty()) {
        const Decl &d = target.decls.front().d();
        if (d.args.empty()) return sh;
        name = d.name;
        type = d.type;
        args = d.args;
        docs = d.doc.empty() ? std::string() : RenderHaddock(d.doc);
    } else if (!target.std.empty()) {
        const HaskellStdEntry *e = target.std.front();
        name = e->name;
        const std::string sig = e->signature;
        const size_t dc = sig.find(" :: ");
        if (dc == std::string::npos) return sh;
        type = sig.substr(dc + 4);
        // Split the library type the same way.
        std::string piece;
        int depth = 0;
        std::vector<std::string> pieces;
        for (size_t i = 0; i < type.size(); i++) {
            const char c = type[i];
            if (c == '(' || c == '[') depth++;
            if (c == ')' || c == ']') depth--;
            if (depth == 0 && type.compare(i, 4, " => ") == 0) {
                pieces.clear();
                piece.clear();
                i += 3;
                continue;
            }
            if (depth == 0 && type.compare(i, 4, " -> ") == 0) {
                pieces.push_back(Trim(piece));
                piece.clear();
                i += 3;
                continue;
            }
            piece += c;
        }
        for (const std::string &p : pieces) args.push_back({p, ""});
        if (args.empty()) return sh;
        docs = e->doc[0] ? RenderHaddock(e->doc) : std::string();
    } else {
        return sh;
    }
    const bool op = !IsIdStart(static_cast<unsigned char>(name[0]));
    sh.label = (op ? "(" + name + ")" : name) + " :: " + type;
    // Each argument's offsets in the label: found left to right after the context.
    size_t from = sh.label.find(" :: ") + 4;
    {
        int depth = 0;
        for (size_t i = from; i + 1 < sh.label.size(); i++) {
            const char c = sh.label[i];
            if (c == '(' || c == '[') depth++;
            if (c == ')' || c == ']') depth--;
            if (depth == 0 && sh.label.compare(i, 3, "=> ") == 0) from = i + 3;
        }
    }
    for (const Arg &ar : args) {
        const size_t at = sh.label.find(ar.type, from);
        HaskellLspSignatureHelp::Param p;
        if (at == std::string::npos) {
            p.start = p.end = 0;
        } else {
            p.start = static_cast<int>(at);
            p.end = static_cast<int>(at + ar.type.size());
            from = at + ar.type.size();
        }
        p.doc = ar.doc.empty() ? std::string() : InlineHaddock(Collapse(ar.doc));
        sh.params.push_back(p);
    }
    sh.documentation = docs;
    sh.active_param = std::min(nargs, static_cast<int>(args.size()) - 1);
    sh.found = true;
    return sh;
}

std::vector<HaskellLspLocation> HaskellLspDefinition(const HaskellLspDocument &doc, int line, int col) {
    std::vector<HaskellLspLocation> out;
    const int k = NameAt(doc, line, col);
    if (k < 0) return out;
    Analyzer a(doc);
    const Tok &tok = doc.toks[static_cast<size_t>(k)];
    Target t;
    if (!tok.qual.empty() && tok.line == line && col < tok.col + static_cast<int>(tok.qual.size())) {
        t.module = ModulesFor(*doc.decls, std::string(tok.qual)).front();
    } else {
        t = a.Resolve(static_cast<size_t>(k));
    }
    if (!t.module.empty()) {
        for (const FileDecls *f : ModuleFiles(a.files(), t.module)) {
            if (f == doc.decls.get()) continue;
            out.push_back({f->path, {std::max(0, f->module_line), f->module_col, std::max(0, f->module_line),
                                     f->module_col + static_cast<int>(f->module.size())}});
        }
        return out;
    }
    if (t.local) {
        const Tok &b = doc.toks[t.local->tok];
        out.push_back({"", {b.line, b.col, b.line, b.end_col}});
        return out;
    }
    for (const Ref &r : t.decls) {
        const Decl &d = r.d();
        HaskellLspLocation loc;
        loc.path = r.file == doc.decls.get() ? std::string() : r.file->path;
        // On a signature: its equation; elsewhere the signature (where the documentation is).
        if (r.file == doc.decls.get() && d.line == tok.line && d.col == tok.col && d.def_line >= 0) {
            loc.range = {d.def_line, d.def_col, d.def_line, d.def_col + static_cast<int>(d.name.size())};
        } else {
            loc.range = {d.line, d.col, d.line, d.end_col};
        }
        out.push_back(loc);
        if (out.size() >= 12) break;
    }
    return out;
}

std::vector<HaskellLspReference> HaskellLspReferences(const HaskellLspDocument &doc, int line, int col) {
    std::vector<HaskellLspReference> out;
    const int k = NameAt(doc, line, col);
    if (k < 0) return out;
    Analyzer a(doc);
    const Tok &tok = doc.toks[static_cast<size_t>(k)];
    const Target target = a.Resolve(static_cast<size_t>(k));
    if (!target.module.empty()) return out;
    const std::string name(tok.name);
    std::set<std::pair<int, int>> def_pos;
    for (const Decl &d : doc.decls->decls) {
        if (d.name != name) continue;
        def_pos.insert({d.line, d.col});
        if (d.def_line >= 0) def_pos.insert({d.def_line, d.def_col});
    }
    // The modules the target comes from, for qualified occurrences.
    std::set<std::string> target_modules;
    for (const Ref &r : target.decls) target_modules.insert(r.file->module);
    for (const HaskellStdEntry *e : target.std) target_modules.insert(e->module);
    const bool own = !target.local && !target.decls.empty() && target.decls.front().file == doc.decls.get();
    for (size_t ci = 0; ci < doc.code.size(); ci++) {
        const size_t ti = doc.code[ci];
        const Tok &t = doc.toks[ti];
        if (!IsName(t) || t.name != name) continue;
        if (target.local) {
            if (!t.qual.empty() || ti < target.local->scope_s || ti > target.local->scope_e) continue;
            if (a.LocalAt(ti, name) != target.local) continue;
        } else if (t.qual.empty()) {
            if (a.LocalAt(ti, name) != nullptr) continue;  // a local of the same name
        } else {
            bool match = false;
            for (const std::string &m : ModulesFor(*doc.decls, std::string(t.qual))) {
                match = match || target_modules.count(m) > 0 || (own && m == doc.decls->module);
            }
            if (!match) continue;
        }
        HaskellLspReference ref;
        const int name_col = t.col + (t.qual.empty() ? 0 : static_cast<int>(t.qual.size()) + 1);
        ref.range = {t.line, name_col, t.line, name_col + static_cast<int>(t.name.size())};
        ref.is_definition = (def_pos.count({t.line, t.col}) > 0 && !target.local) || (target.local && ti == target.local->tok);
        out.push_back(ref);
    }
    return out;
}

HaskellLspRenameTarget HaskellLspPrepareRename(const HaskellLspDocument &doc, int line, int col) {
    HaskellLspRenameTarget t;
    const int k = NameAt(doc, line, col);
    if (k < 0) return t;
    const Tok &tok = doc.toks[static_cast<size_t>(k)];
    if (tok.kind == TK::VarSym || tok.kind == TK::ConSym) return t;
    Analyzer a(doc);
    const Target r = a.Resolve(static_cast<size_t>(k));
    if (!r.local) {
        bool own = false;
        for (const Ref &ref : r.decls) own = own || ref.file == doc.decls.get();
        if (!own) return t;  // declared elsewhere (the binding, the library): renaming here would break it
    }
    const int name_col = tok.col + (tok.qual.empty() ? 0 : static_cast<int>(tok.qual.size()) + 1);
    t.found = true;
    t.range = {tok.line, name_col, tok.line, name_col + static_cast<int>(tok.name.size())};
    t.placeholder = std::string(tok.name);
    return t;
}

std::vector<HaskellLspTextEdit> HaskellLspRename(const HaskellLspDocument &doc, int line, int col,
                                                 const std::string &new_name, std::string *error) {
    std::vector<HaskellLspTextEdit> edits;
    error->clear();
    const HaskellLspRenameTarget t = HaskellLspPrepareRename(doc, line, col);
    if (!t.found) {
        *error = "nothing to rename here (declared outside this file?)";
        return edits;
    }
    bool ok = !new_name.empty() && IsIdStart(static_cast<unsigned char>(new_name[0]));
    for (char c : new_name) ok = ok && IsIdChar(static_cast<unsigned char>(c));
    ok = ok && !Keywords().count(new_name) &&
         (std::isupper(static_cast<unsigned char>(new_name[0])) != 0) == (std::isupper(static_cast<unsigned char>(t.placeholder[0])) != 0);
    if (!ok) {
        *error = "not a Haskell " + std::string(IsUpperStart(t.placeholder) ? "constructor/type" : "variable") + " name: " + new_name;
        return edits;
    }
    for (const HaskellLspReference &r : HaskellLspReferences(doc, line, col)) edits.push_back({r.range, new_name});
    return edits;
}

std::vector<HaskellLspSymbol> HaskellLspSymbols(const HaskellLspDocument &doc) {
    std::vector<HaskellLspSymbol> out;
    int module_sym = -1;
    std::map<std::string, int> type_index;  // a type or class name -> its symbol
    int last_constructor = -1;
    for (const Decl &d : doc.decls->decls) {
        HaskellLspSymbol s;
        s.name = d.name;
        s.detail = d.signature;
        s.kind = SymbolKind(d.kind);
        const int end_line = std::max(d.end_line, d.line);
        const int end_col = end_line < static_cast<int>(doc.lines.size()) ? static_cast<int>(doc.lines[static_cast<size_t>(end_line)].size()) : d.end_col;
        s.range = {d.line, 0, end_line, end_line == d.line ? std::max(end_col, d.end_col) : end_col};
        if (d.kind != DK::Module && d.kind != DK::Function && d.kind != DK::Data && d.kind != DK::Newtype &&
            d.kind != DK::Class && d.kind != DK::Instance && d.kind != DK::Type) {
            s.range.col = d.col;
        }
        s.sel_range = {d.line, d.col, d.line, d.end_col};
        if (d.kind == DK::Module) {
            module_sym = static_cast<int>(out.size());
            s.range = {d.line, 0, static_cast<int>(doc.lines.size()) - 1, static_cast<int>(doc.lines.back().size())};
        } else if (d.kind == DK::Field && last_constructor >= 0) {
            s.parent = last_constructor;
        } else if (!d.container.empty() && type_index.count(d.container)) {
            s.parent = type_index[d.container];
        } else {
            s.parent = module_sym;
        }
        if (IsTypeKind(d.kind) || d.kind == DK::Instance) type_index[d.name] = static_cast<int>(out.size());
        if (d.kind == DK::Constructor) last_constructor = static_cast<int>(out.size());
        else if (d.kind != DK::Field) last_constructor = -1;
        out.push_back(s);
    }
    return out;
}

std::vector<HaskellLspFold> HaskellLspFolds(const HaskellLspDocument &doc) {
    std::vector<HaskellLspFold> out;
    std::set<std::pair<int, int>> seen;
    auto add = [&](int a, int b, const std::string &kind) {
        if (b <= a || !seen.insert({a, b}).second) return;
        out.push_back({a, b, kind});
    };
    if (doc.tree) {
        static const std::unordered_set<std::string> kFoldTypes = {
            "exports", "import_list", "data_type", "newtype", "type_family", "data_family", "class", "instance",
            "function", "bind", "signature", "local_binds", "do", "alternatives", "record", "fields", "list",
            "tuple", "class_declarations", "instance_declarations",
        };
        std::function<void(TSNode, int)> walk = [&](TSNode n, int depth) {
            if (depth > 400) return;
            const std::string type = ts_node_type(n);
            if (kFoldTypes.count(type)) {
                int a = static_cast<int>(ts_node_start_point(n).row), b = static_cast<int>(ts_node_end_point(n).row);
                if (ts_node_end_point(n).column == 0 && b > a) b--;
                add(a, b, "");
            }
            const uint32_t cc = ts_node_child_count(n);
            for (uint32_t i = 0; i < cc; i++) walk(ts_node_child(n, i), depth + 1);
        };
        walk(ts_tree_root_node(doc.tree), 0);
    }
    // Runs of imports and of line comments; block comments.
    int imp_s = -1, imp_e = -1;
    for (const Import &im : doc.decls->imports) {
        if (imp_s < 0) imp_s = im.line;
        imp_e = im.line;
    }
    if (imp_s >= 0) add(imp_s, imp_e, "imports");
    int cs = -1, ce = -1;
    for (const Tok &t : doc.toks) {
        if (t.kind != TK::Comment) continue;
        if (t.text.rfind("{-", 0) == 0) {
            add(t.line, t.end_line, "comment");
            continue;
        }
        if (cs >= 0 && t.line == ce + 1) {
            ce = t.line;
            continue;
        }
        if (cs >= 0) add(cs, ce, "comment");
        cs = ce = t.line;
    }
    if (cs >= 0) add(cs, ce, "comment");
    std::sort(out.begin(), out.end(), [](const HaskellLspFold &a, const HaskellLspFold &b) {
        return a.start_line != b.start_line ? a.start_line < b.start_line : a.end_line > b.end_line;
    });
    return out;
}
