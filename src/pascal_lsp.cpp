// The analysis half of mep's own Pascal language server (pascal_lsp.h).
#include "pascal_lsp.h"

#include <tree_sitter/api.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <set>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

#include "pascal_format.h"

extern "C" const TSLanguage *tree_sitter_pascal(void);

namespace fs = std::filesystem;
using pasfmt::Lower;
using pasfmt::Token;
using pasfmt::TokKind;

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

bool StartsWith(std::string_view s, std::string_view p) { return s.size() >= p.size() && s.compare(0, p.size(), p) == 0; }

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

bool IsCodeTok(const Token &t) {
    return t.kind != TokKind::Newline && t.kind != TokKind::Comment && t.kind != TokKind::DocComment &&
           t.kind != TokKind::Directive;
}
bool IsCommentTok(const Token &t) { return t.kind == TokKind::Comment || t.kind == TokKind::DocComment; }

// --- Declarations -----------------------------------------------------------------------------

enum class DK {
    Unit, Program, Class, Record, Object, Interface, Helper, Enum, Type, Function, Procedure, Constructor,
    Destructor, Operator, Property, Field, Var, Const, Value,
};

bool IsTypeKind(DK k) {
    return k == DK::Class || k == DK::Record || k == DK::Object || k == DK::Interface || k == DK::Helper ||
           k == DK::Enum || k == DK::Type;
}
bool IsNominal(DK k) {
    return k == DK::Class || k == DK::Record || k == DK::Object || k == DK::Interface || k == DK::Helper || k == DK::Enum;
}
bool IsRoutineKind(DK k) {
    return k == DK::Function || k == DK::Procedure || k == DK::Constructor || k == DK::Destructor || k == DK::Operator;
}

const char *KindWord(DK k) {
    switch (k) {
    case DK::Unit: return "unit";
    case DK::Program: return "program";
    case DK::Class: return "class";
    case DK::Record: return "record";
    case DK::Object: return "object";
    case DK::Interface: return "interface";
    case DK::Helper: return "helper";
    case DK::Enum: return "enum";
    case DK::Type: return "type";
    case DK::Function: return "function";
    case DK::Procedure: return "procedure";
    case DK::Constructor: return "constructor";
    case DK::Destructor: return "destructor";
    case DK::Operator: return "operator";
    case DK::Property: return "property";
    case DK::Field: return "field";
    case DK::Var: return "var";
    case DK::Const: return "const";
    case DK::Value: return "value";
    }
    return "";
}

struct Param {
    std::string name;
    std::string type;
    std::string modifier;  // var const out constref ""
    std::string def;       // default value
    std::string Text() const {
        std::string s = modifier.empty() ? name : modifier + " " + name;
        if (!type.empty()) s += ": " + type;
        if (!def.empty()) s += " = " + def;
        return s;
    }
};

struct Decl {
    DK kind = DK::Var;
    std::string name;       // as written
    std::string lname;      // lower case
    std::string container;  // lower-case qualified container type ("" at the top level)
    std::string display_container;  // the container as written
    std::string signature;
    std::string type;       // a variable's, field's, property's or routine's result type; an alias's target
    std::vector<Param> params;
    bool has_params = false;
    std::vector<std::string> parents;  // a class's ancestors and interfaces (as written)
    std::string helper_for;            // a helper's extended type (lower case)
    std::string doc;                   // the doc comment, raw (XML or text)
    bool is_static = false;            // `class function`, `class var`
    bool impl = false;                 // a method or routine body in the implementation section
    bool in_interface = false;         // declared in a unit's interface section
    int line = 0, col = 0, end_col = 0;
    int end_line = 0;                  // the last line of the declaration (a class body, a routine body)
    int depth = 0;                     // nesting for the outline
};

struct FileDecls {
    std::string path;
    std::string real;
    std::string unit;  // lower-case unit/program name
    std::vector<Decl> decls;
    std::unordered_map<std::string, std::vector<int>> by_name;       // lname -> decls
    std::unordered_map<std::string, std::vector<int>> by_container;  // container -> decls
    void BuildMaps() {
        by_name.clear();
        by_container.clear();
        for (size_t i = 0; i < decls.size(); i++) {
            by_name[decls[i].lname].push_back(static_cast<int>(i));
            by_container[decls[i].container].push_back(static_cast<int>(i));
        }
    }
};

// A local of a routine (parameter or `var`) or a program-level variable is a Decl; this places locals.
struct Local {
    std::string name, lname, type;
    bool param = false;
    size_t decl_tok = 0;            // token index of its name
    size_t scope_s = 0, scope_e = 0;  // token range of its routine
};

// A routine body: its token range, its class (for Self and unqualified members) and result type.
struct Frame {
    size_t s = 0, e = 0;  // token indices: header start .. final `end`
    std::string cls;      // lower-case class of a method body
    std::string result;   // the result type
    int decl = -1;        // the routine's Decl
};

// --- XML doc comments -> Markdown ------------------------------------------------------------

std::string Entities(std::string s) {
    static const std::pair<const char *, const char *> kEnt[] = {
        {"&lt;", "<"}, {"&gt;", ">"}, {"&quot;", "\""}, {"&apos;", "'"}, {"&amp;", "&"}};
    for (const auto &e : kEnt) {
        size_t at = 0;
        while ((at = s.find(e.first, at)) != std::string::npos) {
            s.replace(at, std::strlen(e.first), e.second);
            at += std::strlen(e.second);
        }
    }
    return s;
}

// The value of attribute `name` in a tag's text (`<param name="X">`).
std::string Attr(const std::string &tag, const char *name) {
    const std::string key = std::string(name) + "=";
    size_t at = tag.find(key);
    if (at == std::string::npos) return "";
    at += key.size();
    if (at >= tag.size()) return "";
    const char q = tag[at];
    if (q != '"' && q != '\'') return "";
    const size_t e = tag.find(q, at + 1);
    return e == std::string::npos ? "" : tag.substr(at + 1, e - at - 1);
}

// Inline XML (<c>, <see cref/>, <b>, <i>, <paramref name/>, <para>) as Markdown; `code` keeps <code> blocks.
std::string InlineXml(const std::string &s) {
    std::string out;
    size_t i = 0;
    while (i < s.size()) {
        if (s[i] != '<') {
            out += s[i++];
            continue;
        }
        const size_t e = s.find('>', i);
        if (e == std::string::npos) {
            out += s.substr(i);
            break;
        }
        const std::string tag = s.substr(i + 1, e - i - 1);
        std::string name;
        for (char c : tag) {
            if (std::isalnum(static_cast<unsigned char>(c)) || c == '/') {
                name += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            } else {
                break;
            }
        }
        i = e + 1;
        if (name == "c" || name == "/c") {
            out += '`';
        } else if (name == "b" || name == "/b" || name == "strong" || name == "/strong") {
            out += "**";
        } else if (name == "i" || name == "/i" || name == "em" || name == "/em") {
            out += '*';
        } else if (name == "see" || name == "seealso") {
            std::string cref = Attr(tag, "cref");
            if (cref.empty()) cref = Attr(tag, "href");
            if (cref.size() > 2 && cref[1] == ':') cref = cref.substr(2);
            if (!cref.empty()) out += "`" + cref + "`";
            if (tag.empty() || tag.back() != '/') {
                // <see cref="X">text</see>: the text follows; drop the closing tag later.
            }
        } else if (name == "paramref" || name == "typeparamref") {
            out += "`" + Attr(tag, "name") + "`";
        } else if (name == "para") {
            if (!out.empty() && out.back() != '\n') out += "\n\n";
        } else if (name == "/para") {
            out += "\n\n";
        } else if (name == "br" || name == "br/") {
            out += "\n";
        } else if (name == "code") {
            const size_t end = s.find("</code>", i);
            std::string body = s.substr(i, end == std::string::npos ? std::string::npos : end - i);
            while (!body.empty() && body.front() == '\n') body.erase(0, 1);
            while (!body.empty() && (body.back() == '\n' || body.back() == ' ')) body.pop_back();
            out += "\n\n```\n" + Entities(body) + "\n```\n\n";
            i = end == std::string::npos ? s.size() : end + 7;
        } else if (name == "list" || name == "/list" || name == "/item" || name == "/description" ||
                   name == "description" || name == "/see" || name == "/seealso") {
        } else if (name == "item") {
            out += "\n- ";
        }
        // Other tags are dropped, their text kept.
    }
    return Entities(out);
}

// Tidies blank runs: at most one blank line, no trailing spaces.
std::string TidyMarkdown(const std::string &s) {
    std::istringstream in(s);
    std::string line, out;
    int blank = 0;
    bool code = false;
    while (std::getline(in, line)) {
        if (StartsWith(Trim(line), "```")) code = !code;
        std::string t = code ? line : Trim(line);
        while (!t.empty() && t.back() == ' ') t.pop_back();
        if (t.empty()) {
            if (++blank > 1 || out.empty()) continue;
        } else {
            blank = 0;
        }
        out += t + "\n";
    }
    while (!out.empty() && (out.back() == '\n')) out.pop_back();
    return out;
}

// The contents of the first <tag ...>...</tag> in `xml` (and its opening tag's text), or false.
bool Element(const std::string &xml, const std::string &tag, size_t from, std::string *open, std::string *body,
             size_t *next) {
    const std::string lo = Lower(xml);
    size_t at = from;
    while (true) {
        at = lo.find("<" + tag, at);
        if (at == std::string::npos) return false;
        const char c = at + 1 + tag.size() < lo.size() ? lo[at + 1 + tag.size()] : '>';
        if (c == '>' || c == ' ' || c == '/') break;
        at++;
    }
    const size_t gt = xml.find('>', at);
    if (gt == std::string::npos) return false;
    *open = xml.substr(at + 1, gt - at - 1);
    if (!open->empty() && open->back() == '/') {
        body->clear();
        *next = gt + 1;
        return true;
    }
    const size_t close = lo.find("</" + tag + ">", gt);
    *body = xml.substr(gt + 1, close == std::string::npos ? std::string::npos : close - gt - 1);
    *next = close == std::string::npos ? xml.size() : close + tag.size() + 3;
    return true;
}

// A doc comment as Markdown: XML documentation (<summary>, <remarks>, <param>, <returns>, <exception>,
// <example>) or plain text.
std::string RenderDoc(const std::string &raw) {
    if (raw.empty()) return "";
    const std::string lo = Lower(raw);
    if (lo.find("<summary") == std::string::npos && lo.find("<param") == std::string::npos &&
        lo.find("<remarks") == std::string::npos && lo.find("<returns") == std::string::npos) {
        return TidyMarkdown(raw);
    }
    std::string out, open, body;
    size_t next = 0;
    if (Element(raw, "summary", 0, &open, &body, &next)) out += InlineXml(body) + "\n\n";
    if (Element(raw, "remarks", 0, &open, &body, &next)) out += InlineXml(body) + "\n\n";
    std::string params;
    for (size_t at = 0; Element(raw, "param", at, &open, &body, &next); at = next) {
        params += "- `" + Attr(open, "name") + "` — " + Collapse(InlineXml(body)) + "\n";
    }
    for (size_t at = 0; Element(raw, "typeparam", at, &open, &body, &next); at = next) {
        params += "- `" + Attr(open, "name") + "` — " + Collapse(InlineXml(body)) + "\n";
    }
    if (!params.empty()) out += "**Parameters**\n\n" + params + "\n";
    if (Element(raw, "returns", 0, &open, &body, &next)) out += "**Returns** " + Collapse(InlineXml(body)) + "\n\n";
    std::string raises;
    for (size_t at = 0; Element(raw, "exception", at, &open, &body, &next); at = next) {
        std::string cref = Attr(open, "cref");
        if (cref.size() > 2 && cref[1] == ':') cref = cref.substr(2);
        raises += "- `" + cref + "` — " + Collapse(InlineXml(body)) + "\n";
    }
    if (!raises.empty()) out += "**Raises**\n\n" + raises + "\n";
    if (Element(raw, "example", 0, &open, &body, &next)) out += "**Example**\n\n" + InlineXml(body) + "\n\n";
    return TidyMarkdown(out);
}

// The first sentence of the doc's first paragraph.
std::string FirstSentence(const std::string &raw) {
    const std::string md = RenderDoc(raw);
    std::string para;
    std::istringstream in(md);
    std::string line;
    while (std::getline(in, line)) {
        const std::string t = Trim(line);
        if (t.empty()) {
            if (!para.empty()) break;
            continue;
        }
        if (StartsWith(t, "- ") || StartsWith(t, "```") || StartsWith(t, "**")) break;
        if (!para.empty()) para += ' ';
        para += t;
    }
    for (size_t i = 0; i + 1 < para.size(); i++) {
        if (para[i] == '.' && para[i + 1] == ' ') return para.substr(0, i + 1);
    }
    return para;
}

// --- The declaration walk ---------------------------------------------------------------------

const std::unordered_set<std::string> &Directives() {
    static const std::unordered_set<std::string> k = {
        "overload", "virtual", "override", "abstract", "static", "cdecl", "stdcall", "safecall", "register",
        "pascal", "inline", "reintroduce", "dynamic", "external", "forward", "deprecated", "platform",
        "experimental", "unimplemented", "message", "dispid", "assembler", "noreturn", "varargs", "final",
        "export", "alias", "public", "far", "near", "local", "nostackframe", "interrupt", "iocheck", "cppdecl",
        "mwpascal", "hardfloat", "softfloat", "ms_abi_default", "ms_abi_cdecl", "sysv_abi_default",
        "sysv_abi_cdecl", "vectorcall", "winapi", "compilerproc", "internproc", "rtlproc", "weakexternal",
        "enumerator", "winapi", "saveregisters", "inherited"};
    return k;
}

bool IsRoutineWord(const std::string &w) {
    return w == "procedure" || w == "function" || w == "constructor" || w == "destructor" || w == "operator";
}
bool IsSectionWord(const std::string &w) {
    return w == "type" || w == "var" || w == "const" || w == "label" || w == "resourcestring" || w == "threadvar";
}
bool IsVisibilityWord(const std::string &w) {
    return w == "private" || w == "protected" || w == "public" || w == "published" || w == "strict" ||
           w == "automated";
}

class Extractor {
public:
    Extractor(std::string_view text, const std::vector<Token> &toks, FileDecls *out, bool want_locals)
        : text_(text), toks_(toks), out_(out), want_locals_(want_locals) {
        sig_.reserve(toks.size() / 2 + 1);
        for (size_t i = 0; i < toks.size(); i++) {
            if (IsCodeTok(toks[i])) sig_.push_back(i);
        }
        lw_.resize(sig_.size());
        for (size_t k = 0; k < sig_.size(); k++) {
            const Token &t = toks_[sig_[k]];
            if (t.kind == TokKind::Identifier) lw_[k] = Lower(t.text);
        }
    }

    std::vector<Local> locals;
    std::vector<Frame> frames;

    void Run() {
        p_ = 0;
        const size_t n = sig_.size();
        while (p_ < n) {
            const size_t before = p_;
            const std::string &w = W(p_);
            if ((w == "unit" || w == "program" || w == "library" || w == "package") && p_ + 1 < n) {
                Decl d = Start(p_ + 1, w == "unit" || w == "package" ? DK::Unit : DK::Program);
                size_t q = p_ + 1;
                std::string name(Text(q));
                while (q + 2 < n && T(q + 1) == "." ) {
                    name += "." + std::string(Text(q + 2));
                    q += 2;
                }
                d.name = name;
                d.lname = Lower(name);
                d.signature = w + " " + name;
                out_->unit = d.lname;
                Add(d);
                p_ = SkipTo(q, ";") + 1;
            } else if (w == "interface" && !(p_ > 0 && T(p_ - 1) == "=")) {
                in_interface_ = true;
                p_++;
            } else if (w == "implementation") {
                in_interface_ = false;
                in_impl_ = true;
                p_++;
            } else if (w == "uses") {
                p_ = SkipTo(p_, ";") + 1;
            } else if (w == "type") {
                p_++;
                TypeSection("", "", 0);
            } else if (w == "var" || w == "threadvar") {
                p_++;
                VarSection("", "", DK::Var, 0, nullptr);
            } else if (w == "const" || w == "resourcestring") {
                p_++;
                VarSection("", "", DK::Const, 0, nullptr);
            } else if (w == "label") {
                p_ = SkipTo(p_, ";") + 1;
            } else if (RoutineAt(p_)) {
                Routine("", "", 0, false);
            } else if (w == "begin") {
                // The main program (or a unit's old-style initialization).
                Frame f;
                f.s = sig_[p_];
                const size_t e = SkipBlock(p_);
                f.e = sig_[std::min(e, n - 1)];
                frames.push_back(f);
                p_ = e + 1;
            } else {
                p_++;
            }
            if (p_ == before) p_++;
        }
    }

private:
    std::string_view text_;
    const std::vector<Token> &toks_;
    FileDecls *out_;
    bool want_locals_;
    std::vector<size_t> sig_;
    std::vector<std::string> lw_;
    size_t p_ = 0;
    std::vector<size_t> last_field_toks_;  // token indices of the names FieldList just declared
    bool in_interface_ = false;
    bool in_impl_ = false;
    const std::string empty_;

    const std::string &W(size_t k) const { return k < lw_.size() ? lw_[k] : empty_; }
    std::string_view Text(size_t k) const { return k < sig_.size() ? toks_[sig_[k]].text : std::string_view(); }
    std::string_view T(size_t k) const { return Text(k); }
    bool IsName(size_t k) const { return k < sig_.size() && toks_[sig_[k]].kind == TokKind::Identifier; }
    const Token &Tok(size_t k) const { return toks_[sig_[std::min(k, sig_.size() - 1)]]; }

    bool RoutineAt(size_t k) const {
        const std::string &w = W(k);
        if (IsRoutineWord(w)) return true;
        return w == "class" && IsRoutineWord(W(k + 1));
    }

    // The index of the first `what` at bracket depth 0 at or after k (sig_.size() when none).
    size_t SkipTo(size_t k, std::string_view what) const {
        int depth = 0;
        for (; k < sig_.size(); k++) {
            const std::string_view t = T(k);
            if (t == "(" || t == "[") depth++;
            if ((t == ")" || t == "]") && depth > 0) depth--;
            if (depth == 0 && t == what) return k;
        }
        return sig_.size();
    }

    // From an opener (`begin`, `asm`, `try`, `case`, `record`, ...) to its `end`.
    size_t SkipBlock(size_t k) const {
        int depth = 0;
        for (; k < sig_.size(); k++) {
            const std::string &w = W(k);
            if (w == "begin" || w == "try" || w == "asm" || w == "record" || w == "object") {
                if (w == "object" && k > 0 && W(k - 1) == "of") continue;
                depth++;
            } else if (w == "case") {
                depth++;
            } else if (w == "class" && k > 0 && T(k - 1) == "=") {
                depth++;
            } else if (w == "end") {
                if (--depth <= 0) return k;
            }
        }
        return sig_.size() - 1;
    }

    // The source text of sig tokens [a, b], whitespace collapsed, comments dropped.
    std::string Span(size_t a, size_t b) const {
        if (a >= sig_.size() || b < a) return "";
        b = std::min(b, sig_.size() - 1);
        std::string out;
        for (size_t k = a; k <= b; k++) {
            const Token &t = toks_[sig_[k]];
            if (k > a) {
                const Token &pt = toks_[sig_[k - 1]];
                const size_t gap_s = pt.offset + pt.text.size();
                bool space = gap_s < t.offset;
                // No space inside brackets or before , ; : ) ] .
                if (t.text == "," || t.text == ";" || t.text == ")" || t.text == "]" || t.text == "." ||
                    pt.text == "(" || pt.text == "[" || pt.text == ".") {
                    space = false;
                }
                if (t.text == ":" && pt.kind == TokKind::Identifier) space = false;
                if (pt.text == ":" || pt.text == "," || pt.text == ";") space = true;
                if (space) out += ' ';
            }
            out += std::string(t.text);
        }
        return out;
    }

    // The doc comment just above sig token k: `///` lines, `{** }`, else plain comments with no blank
    // line between them and the declaration.
    std::string DocAbove(size_t k) const {
        if (k >= sig_.size()) return "";
        size_t i = sig_[k];
        // Attributes `[...]` above the declaration are skipped first.
        std::vector<const Token *> comments;
        int newlines = 0;
        while (i > 0) {
            const Token &t = toks_[i - 1];
            if (t.kind == TokKind::Newline) {
                if (++newlines > 1 && !comments.empty()) {
                    // a blank line ends the block (unless nothing was found yet: then too)
                    break;
                }
                if (newlines > 1) break;
                i--;
                continue;
            }
            if (IsCommentTok(t)) {
                comments.push_back(&t);
                newlines = 0;
                i--;
                continue;
            }
            if (t.kind == TokKind::Directive) {
                i--;
                newlines = 0;
                continue;
            }
            break;
        }
        if (comments.empty()) return "";
        std::reverse(comments.begin(), comments.end());
        bool any_doc = false;
        for (const Token *c : comments) any_doc = any_doc || c->kind == TokKind::DocComment;
        std::string out;
        for (const Token *c : comments) {
            if (any_doc && c->kind != TokKind::DocComment) continue;
            std::string_view s = c->text;
            if (StartsWith(s, "///")) {
                s.remove_prefix(3);
                if (!s.empty() && s[0] == ' ') s.remove_prefix(1);
            } else if (StartsWith(s, "//")) {
                s.remove_prefix(2);
                if (!s.empty() && s[0] == ' ') s.remove_prefix(1);
            } else if (StartsWith(s, "{")) {
                s.remove_prefix(1);
                while (!s.empty() && s[0] == '*') s.remove_prefix(1);
                if (!s.empty() && s.back() == '}') s.remove_suffix(1);
            } else if (StartsWith(s, "(*")) {
                s.remove_prefix(2);
                while (!s.empty() && s[0] == '*') s.remove_prefix(1);
                if (s.size() >= 2) s.remove_suffix(2);
            }
            if (!out.empty()) out += '\n';
            out += std::string(s);
        }
        return Trim(out);
    }

    Decl Start(size_t name_k, DK kind) const {
        Decl d;
        d.kind = kind;
        const Token &t = Tok(name_k);
        d.name = std::string(t.text);
        if (!d.name.empty() && d.name[0] == '&') d.name.erase(0, 1);
        d.lname = Lower(d.name);
        d.line = t.line;
        d.col = t.col;
        d.end_col = t.col + static_cast<int>(t.text.size());
        d.end_line = t.line;
        d.in_interface = in_interface_;
        return d;
    }

    int Add(Decl d) {
        out_->decls.push_back(std::move(d));
        return static_cast<int>(out_->decls.size()) - 1;
    }

    static std::string Qual(const std::string &container_display, const std::string &name) {
        return container_display.empty() ? name : container_display + "." + name;
    }

    // `type` section: `Name[<T>] = ...;` declarations until something else starts.
    void TypeSection(const std::string &container, const std::string &cdisplay, int depth) {
        const size_t n = sig_.size();
        while (p_ < n) {
            const size_t before = p_;
            size_t k = p_;
            if (T(k) == "[") k = SkipTo(k, "]") + 1;  // attributes
            if (W(k) == "generic") k++;
            if (!IsName(k) || pasfmt::IsReserved(Text(k)) || IsSectionWord(W(k)) || IsVisibilityWord(W(k))) return;
            size_t after = k + 1;
            if (T(after) == "<") {
                while (after < n && T(after) != ">") after++;
                after++;
            }
            if (T(after) != "=") return;
            TypeDecl(k, after + 1, container, cdisplay, depth);
            if (p_ == before) p_++;
        }
    }

    void TypeDecl(size_t name_k, size_t k, const std::string &container, const std::string &cdisplay, int depth) {
        const size_t n = sig_.size();
        Decl d = Start(name_k, DK::Type);
        d.container = container;
        d.display_container = cdisplay;
        d.depth = depth;
        d.doc = DocAbove(name_k > 0 && W(name_k - 1) == "generic" ? name_k - 1 : name_k);
        while (W(k) == "type" || W(k) == "packed" || W(k) == "bitpacked") k++;
        const std::string &w = W(k);
        const std::string qual_l = container.empty() ? d.lname : container + "." + d.lname;
        const std::string qual_d = Qual(cdisplay, d.name);
        if ((w == "class" && W(k + 1) == "of")) {
            const size_t e = SkipTo(k, ";");
            d.type = Span(k, e - 1);
            d.signature = d.name + " = " + d.type;
            Add(d);
            p_ = e + 1;
            return;
        }
        if (w == "class" || w == "object" || w == "record" || w == "interface" || w == "dispinterface" ||
            w == "objcclass" || w == "objcprotocol" || w == "objccategory") {
            d.kind = w == "record" ? DK::Record : w == "object" ? DK::Object : (w == "class" || w == "objcclass") ? DK::Class : DK::Interface;
            size_t q = k + 1;
            while (W(q) == "abstract" || W(q) == "sealed") q++;
            if (W(q) == "helper") {
                d.kind = DK::Helper;
                q++;
            }
            if (T(q) == "(") {
                const size_t close = SkipTo(q, ")");
                size_t s = q + 1;
                for (size_t r = q + 1; r <= close && r < n; r++) {
                    if (T(r) == "," || r == close) {
                        if (r > s) d.parents.push_back(Span(s, r - 1));
                        s = r + 1;
                    }
                }
                q = close + 1;
            }
            if (W(q) == "for" && d.kind == DK::Helper) {
                d.helper_for = Lower(Text(q + 1));
                q += 2;
            }
            if (T(q) == ";") {  // a forward declaration, or `EFoo = class(Exception);`
                if (!d.parents.empty() || d.kind == DK::Record) {
                    d.signature = d.name + " = " + Span(k, q - 1);
                    Add(d);
                }
                p_ = q + 1;
                return;
            }
            if (T(q) == "[" && d.kind == DK::Interface) q = SkipTo(q, "]") + 1;  // GUID
            d.signature = d.name + " = " + Span(k, q - 1);
            const int idx = Add(d);
            p_ = q;
            Members(qual_l, qual_d, depth + 1, d.kind == DK::Record);
            // p_ is at `end`
            out_->decls[static_cast<size_t>(idx)].end_line = Tok(p_).line;
            p_ = SkipTo(p_, ";") + 1;
            return;
        }
        if (T(k) == "(") {  // an enumeration
            d.kind = DK::Enum;
            const size_t close = SkipTo(k, ")");
            d.signature = d.name + " = " + (close - k > 12 ? std::string("(...)") : Span(k, close));
            d.end_line = Tok(close).line;
            Add(d);
            for (size_t r = k + 1; r < close; r++) {
                if (IsName(r) && (T(r - 1) == "(" || T(r - 1) == ",")) {
                    Decl v = Start(r, DK::Value);
                    v.container = qual_l;
                    v.display_container = qual_d;
                    v.type = d.name;
                    v.depth = depth + 1;
                    v.doc = DocAbove(r);
                    size_t e = r + 1;
                    while (e < close && T(e) != ",") e++;
                    v.signature = Span(r, e - 1);
                    Add(v);
                    // Unscoped enumerations put their values at the top level too: they are found by name.
                }
            }
            p_ = SkipTo(close, ";") + 1;
            return;
        }
        // An alias, procedural type, set, array, pointer ...
        const size_t e = SkipTo(k, ";");
        size_t last = e;
        // `function(...): T of object;` / `is nested;` / `cdecl;` directives after the `;`.
        if (w == "function" || w == "procedure" || w == "reference") {
            while (last + 1 < n && (Directives().count(W(last + 1)) || W(last + 1) == "is") && !IsSectionWord(W(last + 1))) {
                const size_t e2 = SkipTo(last + 1, ";");
                if (e2 >= n) break;
                last = e2;
            }
        }
        d.type = Span(k, e - 1);
        d.signature = d.name + " = " + d.type;
        Add(d);
        p_ = last + 1;
    }

    // A class/record/object/interface body from p_ to its `end` (p_ left at the `end`).
    void Members(const std::string &container, const std::string &cdisplay, int depth, bool record) {
        const size_t n = sig_.size();
        bool is_static = false;
        while (p_ < n) {
            const size_t before = p_;
            const std::string &w = W(p_);
            if (w == "end") return;
            if (IsVisibilityWord(w)) {
                p_++;
            } else if (T(p_) == "[") {
                p_ = SkipTo(p_, "]") + 1;
            } else if (w == "class" && (IsRoutineWord(W(p_ + 1)) || W(p_ + 1) == "var" || W(p_ + 1) == "property" ||
                                        W(p_ + 1) == "threadvar")) {
                is_static = true;
                p_++;
                continue;
            } else if (w == "var" || w == "threadvar") {
                p_++;
                VarSection(container, cdisplay, DK::Field, depth, nullptr, is_static);
            } else if (w == "const") {
                p_++;
                VarSection(container, cdisplay, DK::Const, depth, nullptr);
            } else if (w == "type") {
                p_++;
                TypeSection(container, cdisplay, depth);
            } else if (IsRoutineWord(w)) {
                Routine(container, cdisplay, depth, true, is_static);
            } else if (w == "property") {
                Property(container, cdisplay, depth, is_static);
            } else if (w == "case" && record) {
                // A variant part: `case [Tag:] Type of label: (fields); ...` up to the record's `end`.
                size_t q = p_ + 1;
                if (T(q + 1) == ":") {
                    Decl f = Start(q, DK::Field);
                    f.container = container;
                    f.display_container = cdisplay;
                    f.depth = depth;
                    const size_t of = q + 2;
                    size_t e = of;
                    while (e < n && W(e) != "of") e++;
                    f.type = Span(of, e - 1);
                    f.signature = f.name + ": " + f.type;
                    Add(f);
                }
                while (q < n && W(q) != "of") q++;
                p_ = q + 1;
                // Labels and parenthesised field lists.
                while (p_ < n && W(p_) != "end") {
                    if (T(p_) == "(") {
                        const size_t close = SkipTo(p_, ")");
                        size_t save_end = close;
                        p_++;
                        while (p_ < save_end) {
                            const size_t b2 = p_;
                            if (IsName(p_) && (T(p_ + 1) == ":" || T(p_ + 1) == ",")) {
                                FieldList(container, cdisplay, depth, false, save_end);
                            }
                            if (p_ == b2) p_++;
                        }
                        p_ = close + 1;
                    } else {
                        p_++;
                    }
                }
                return;
            } else if (IsName(p_) && (T(p_ + 1) == ":" || T(p_ + 1) == ",")) {
                FieldList(container, cdisplay, depth, is_static, n);
            } else {
                p_++;
            }
            is_static = false;
            if (p_ == before) p_++;
        }
    }

    // `A, B: Type [= value];` at p_ (stops at `limit`).
    void FieldList(const std::string &container, const std::string &cdisplay, int depth, bool is_static, size_t limit) {
        const size_t n = std::min(sig_.size(), limit);
        std::vector<size_t> names;
        size_t q = p_;
        while (q < n && IsName(q)) {
            names.push_back(q);
            if (T(q + 1) == ",") {
                q += 2;
            } else {
                q++;
                break;
            }
        }
        if (T(q) != ":") {
            p_ = q;
            return;
        }
        size_t e = q + 1;
        int bd = 0;
        while (e < n) {
            const std::string_view t = T(e);
            if (t == "(" || t == "[") bd++;
            if (t == ")" || t == "]") {
                if (bd == 0) break;
                bd--;
            }
            if (bd == 0 && (t == ";" || t == "=" || W(e) == "end")) break;
            if (W(e) == "record") {
                e = SkipBlock(e) + 1;
                continue;
            }
            e++;
        }
        const std::string type = Span(q + 1, e - 1);
        std::string doc = DocAbove(names.front());
        last_field_toks_.clear();
        for (size_t nk : names) {
            last_field_toks_.push_back(sig_[nk]);
            Decl f = Start(nk, DK::Field);
            f.container = container;
            f.display_container = cdisplay;
            f.type = type;
            f.depth = depth;
            f.doc = doc;
            f.is_static = is_static;
            f.signature = f.name + ": " + type;
            Add(f);
        }
        if (T(e) == "=") e = SkipTo(e, ";");
        p_ = T(e) == ";" ? e + 1 : e;
    }

    void Property(const std::string &container, const std::string &cdisplay, int depth, bool is_static) {
        const size_t n = sig_.size();
        const size_t start = p_;
        Decl d = Start(p_ + 1, DK::Property);
        d.container = container;
        d.display_container = cdisplay;
        d.depth = depth;
        d.is_static = is_static;
        d.doc = DocAbove(start > 0 && W(start - 1) == "class" ? start - 1 : start);
        size_t q = p_ + 2;
        if (T(q) == "[") {
            const size_t close = SkipTo(q, "]");
            Params(q + 1, close, &d.params);
            d.has_params = true;
            q = close + 1;
        }
        size_t e = SkipTo(q, ";");
        if (T(q) == ":") {
            size_t te = q + 1;
            while (te < e && !(W(te) == "read" || W(te) == "write" || W(te) == "index" || W(te) == "default" ||
                               W(te) == "stored" || W(te) == "implements" || W(te) == "nodefault" ||
                               W(te) == "dispid" || W(te) == "readonly" || W(te) == "writeonly")) {
                te++;
            }
            d.type = Span(q + 1, te - 1);
        }
        d.signature = "property " + Span(p_ + 1, e - 1);
        Add(d);
        p_ = e + 1;
        // `default;` after a default array property.
        while (p_ < n && (W(p_) == "default" || Directives().count(W(p_))) && T(p_ + 1) == ";") p_ += 2;
    }

    // Parameters between sig tokens [a, b): `[var|const|out|constref] A, B: T [= d]; ...`.
    void Params(size_t a, size_t b, std::vector<Param> *out) {
        size_t k = a;
        while (k < b) {
            size_t e = k;
            int depth = 0;
            while (e < b) {
                const std::string_view t = T(e);
                if (t == "(" || t == "[") depth++;
                if (t == ")" || t == "]") depth--;
                if (depth == 0 && t == ";") break;
                e++;
            }
            // [k, e) is one group.
            std::string mod;
            size_t q = k;
            if (W(q) == "var" || W(q) == "const" || W(q) == "out" || W(q) == "constref") {
                mod = W(q);
                q++;
            }
            if (T(q) == "[") q = SkipTo(q, "]") + 1;  // [ref]
            std::vector<std::string> names;
            while (q < e && IsName(q)) {
                std::string nm(Text(q));
                if (!nm.empty() && nm[0] == '&') nm.erase(0, 1);
                names.push_back(nm);
                if (T(q + 1) == ",") {
                    q += 2;
                } else {
                    q++;
                    break;
                }
            }
            std::string type, def;
            if (T(q) == ":") {
                size_t te = q + 1;
                while (te < e && T(te) != "=") te++;
                type = Span(q + 1, te - 1);
                if (te < e) def = Span(te + 1, e - 1);
            }
            for (const std::string &nm : names) {
                Param p;
                p.name = nm;
                p.type = type;
                p.modifier = mod;
                p.def = def;
                out->push_back(p);
            }
            k = e + 1;
        }
    }

    // `var`/`const` section (or a class's fields) from p_.
    void VarSection(const std::string &container, const std::string &cdisplay, DK kind, int depth, Frame *frame,
                    bool is_static = false) {
        const size_t n = sig_.size();
        while (p_ < n) {
            const size_t before = p_;
            size_t k = p_;
            if (T(k) == "[") k = SkipTo(k, "]") + 1;
            if (!IsName(k) || pasfmt::IsReserved(Text(k)) || IsSectionWord(W(k)) || IsVisibilityWord(W(k)) ||
                W(k) == "property" || W(k) == "class") {
                return;
            }
            p_ = k;
            if (T(k + 1) == ":" || T(k + 1) == ",") {
                const size_t first_decl = out_->decls.size();
                FieldList(container, cdisplay, depth, is_static, n);
                for (size_t i = first_decl; i < out_->decls.size(); i++) {
                    Decl &d = out_->decls[i];
                    d.kind = kind == DK::Field ? DK::Field : kind;
                    if (kind == DK::Const) d.signature = "const " + d.signature;
                    if (kind == DK::Var) d.signature = "var " + d.signature;
                }
                // Directives after a variable: `cvar; external;`, `public name 'x';`.
                while (p_ < n && (W(p_) == "cvar" || W(p_) == "external" || W(p_) == "public" || W(p_) == "export" ||
                                  W(p_) == "deprecated" || W(p_) == "platform" || W(p_) == "experimental")) {
                    p_ = SkipTo(p_, ";") + 1;
                }
                if (frame && want_locals_) {
                    // Locals: move the declarations out of the file's decls.
                    for (size_t i = first_decl; i < out_->decls.size(); i++) {
                        const Decl &d = out_->decls[i];
                        Local l;
                        l.name = d.name;
                        l.lname = d.lname;
                        l.type = d.type;
                        l.decl_tok = i - first_decl < last_field_toks_.size() ? last_field_toks_[i - first_decl] : 0;
                        l.scope_s = frame->s;
                        locals.push_back(l);
                    }
                }
                if (frame) out_->decls.resize(first_decl);
            } else if (T(k + 1) == "=") {  // const X = value;
                Decl d = Start(k, DK::Const);
                d.container = container;
                d.display_container = cdisplay;
                d.depth = depth;
                d.doc = DocAbove(k);
                const size_t e = SkipTo(k, ";");
                d.signature = "const " + Span(k, e - 1);
                d.type = ConstType(k + 2, e);
                if (frame) {
                    if (want_locals_) {
                        Local l;
                        l.name = d.name;
                        l.lname = d.lname;
                        l.type = d.type;
                        l.decl_tok = sig_[k];
                        l.scope_s = frame->s;
                        locals.push_back(l);
                    }
                } else {
                    Add(d);
                }
                p_ = e + 1;
            } else {
                return;
            }
            if (p_ == before) p_++;
        }
    }

    // The type of a constant's value: a typed constant's `: T` was handled by FieldList; here a literal.
    std::string ConstType(size_t a, size_t e) const {
        if (a + 1 != e) return "";
        const Token &t = Tok(a);
        if (t.kind == TokKind::String || t.kind == TokKind::Char) return "String";
        if (t.kind == TokKind::Number) return t.text.find('.') != std::string_view::npos ? "Double" : "Integer";
        if (W(a) == "true" || W(a) == "false") return "Boolean";
        return "";
    }

    // A routine header at p_ (with `class` before it), then its body when it has one.
    void Routine(const std::string &container, const std::string &cdisplay, int depth, bool in_class,
                 bool is_static = false) {
        const size_t n = sig_.size();
        const size_t start = p_;
        if (W(p_) == "class") {
            is_static = true;
            p_++;
        }
        const std::string kw = W(p_);
        DK kind = kw == "function" ? DK::Function
                  : kw == "procedure" ? DK::Procedure
                  : kw == "constructor" ? DK::Constructor
                  : kw == "destructor" ? DK::Destructor
                                       : DK::Operator;
        size_t q = p_ + 1;
        // The name: A.B.C (and generic <T>), or an operator symbol.
        std::vector<size_t> parts;
        while (q < n) {
            if (IsName(q) || (kind == DK::Operator && !IsName(q) && T(q) != "(")) {
                parts.push_back(q);
                q++;
                if (T(q) == "<") {
                    while (q < n && T(q) != ">") q++;
                    q++;
                }
                if (T(q) == "." && q + 1 < n) {
                    q++;
                    continue;
                }
            }
            break;
        }
        if (parts.empty()) {
            p_ = SkipTo(p_, ";") + 1;
            return;
        }
        Decl d = Start(parts.back(), kind);
        d.is_static = is_static;
        d.depth = depth;
        std::string owner_l, owner_d;
        for (size_t i = 0; i + 1 < parts.size(); i++) {
            owner_d += (owner_d.empty() ? "" : ".") + std::string(Text(parts[i]));
        }
        owner_l = Lower(owner_d);
        if (in_class) {
            d.container = container;
            d.display_container = cdisplay;
        } else if (!owner_l.empty()) {
            d.container = owner_l;
            d.display_container = owner_d;
            d.impl = true;
        } else {
            d.container = container;
            d.display_container = cdisplay;
        }
        if (T(q) == "(") {
            const size_t close = SkipTo(q, ")");
            Params(q + 1, close, &d.params);
            d.has_params = true;
            q = close + 1;
        }
        if (T(q) == ":") {
            const size_t e = SkipTo(q, ";");
            d.type = Span(q + 1, e - 1);
            q = e;
        }
        size_t header_end = SkipTo(q, ";");
        bool bodyless = in_class || in_interface_;
        // Directives.
        size_t r = header_end + 1;
        size_t sig_end = header_end;
        while (r < n) {
            const std::string &dw = W(r);
            if (T(r) == "[") {  // [public, alias: 'x']
                const size_t e = SkipTo(r, "]");
                r = SkipTo(e, ";") + 1;
                continue;
            }
            if (!Directives().count(dw)) break;
            // A field named like a directive (`Message: String`) is not one.
            if (T(r + 1) == ":" || T(r + 1) == ",") break;
            if (dw == "forward" || dw == "external") bodyless = true;
            const size_t e = SkipTo(r, ";");
            if (e >= n) break;
            sig_end = e;
            r = e + 1;
        }
        d.signature = Span(start, header_end - 1);
        (void)sig_end;
        d.doc = DocAbove(start);
        const int idx = Add(d);
        p_ = r;
        if (bodyless) return;
        // The body: local sections, nested routines, then begin/asm ... end.
        Frame f;
        f.s = sig_[start];
        f.cls = d.impl ? owner_l : (in_class ? container : std::string());
        f.result = d.type;
        f.decl = idx;
        const size_t first_param = locals.size();
        if (want_locals_) {
            for (const Param &prm : d.params) {
                Local l;
                l.name = prm.name;
                l.lname = Lower(prm.name);
                l.type = prm.type;
                l.param = true;
                l.decl_tok = sig_[start];
                l.scope_s = f.s;
                locals.push_back(l);
            }
            // Find parameter name tokens for definition jumps.
            for (size_t i = first_param; i < locals.size(); i++) {
                for (size_t k = start; k < header_end; k++) {
                    if (IsName(k) && W(k) == locals[i].lname) {
                        locals[i].decl_tok = sig_[k];
                        break;
                    }
                }
            }
        }
        while (p_ < n) {
            const size_t before = p_;
            const std::string &w = W(p_);
            if (w == "var" || w == "threadvar") {
                p_++;
                VarSection("", "", DK::Var, depth + 1, &f);
            } else if (w == "const" || w == "resourcestring") {
                p_++;
                VarSection("", "", DK::Const, depth + 1, &f);
            } else if (w == "type") {
                p_++;
                const size_t keep = out_->decls.size();
                TypeSection("", "", depth + 1);
                (void)keep;
            } else if (w == "label") {
                p_ = SkipTo(p_, ";") + 1;
            } else if (RoutineAt(p_)) {
                Routine("", "", depth + 1, false);
            } else if (w == "begin" || w == "asm") {
                const size_t e = SkipBlock(p_);
                f.e = sig_[std::min(e, n - 1)];
                out_->decls[static_cast<size_t>(idx)].end_line = Tok(e).line;
                p_ = e + 1;
                if (T(p_) == ";") p_++;
                break;
            } else {
                // Not Pascal we understand: give up on this body.
                f.e = sig_[std::min(p_, n - 1)];
                break;
            }
            if (p_ == before) p_++;
        }
        if (f.e == 0) f.e = sig_[std::min(p_, n - 1)];
        // This routine's parameters and locals (nested routines have set their own).
        for (size_t i = first_param; i < locals.size(); i++) {
            if (locals[i].scope_e == 0) locals[i].scope_e = f.e;
        }
        frames.push_back(f);
    }
};

}  // namespace

// --- System (the routines and classes every program sees) ------------------------------------

namespace {

const char *const kSystemSource = R"PAS(unit System;
interface
type
  /// <summary>The root of every class.</summary>
  TObject = class
  public
    /// <summary>Creates an instance (TObject's constructor does nothing else).</summary>
    constructor Create;
    /// <summary>Destroys the instance; call <c>Free</c> rather than this.</summary>
    destructor Destroy; virtual;
    /// <summary>Destroys the instance when it is not <c>nil</c>.</summary>
    procedure Free;
    /// <summary>The name of the class.</summary>
    class function ClassName: ShortString;
    /// <summary>The class of the instance.</summary>
    function ClassType: TClass;
    /// <summary>Whether the class is <c>AClass</c> or derives from it.</summary>
    class function InheritsFrom(AClass: TClass): Boolean;
    /// <summary>A text form of the instance (the class name unless overridden).</summary>
    function ToString: AnsiString; virtual;
    /// <summary>Whether <c>Obj</c> equals the instance (identity unless overridden).</summary>
    function Equals(Obj: TObject): Boolean; virtual;
    /// <summary>A hash of the instance.</summary>
    function GetHashCode: PtrInt; virtual;
  end;
  /// <summary>The base class of exceptions (SysUtils).</summary>
  Exception = class(TObject)
  public
    /// <summary>An exception with the message <c>Msg</c>.</summary>
    constructor Create(const Msg: String);
    /// <summary>An exception with the message <c>Format(Msg, Args)</c>.</summary>
    constructor CreateFmt(const Msg: String; const Args: array of const);
    /// <summary>The exception's message.</summary>
    property Message: String;
  end;
/// <summary>Writes the arguments (any number, of simple types; <c>X:W:D</c> sets a width and decimals) and a line end to standard output, or to the text file given first.</summary>
procedure WriteLn(const Args: array of const);
/// <summary>Writes the arguments (any number, of simple types) to standard output, or to the text file given first.</summary>
procedure Write(const Args: array of const);
/// <summary>Reads values and then the rest of the line from standard input, or from the text file given first.</summary>
procedure ReadLn(var Args: array of const);
/// <summary>Reads values from standard input, or from the text file given first.</summary>
procedure Read(var Args: array of const);
/// <summary>The number of elements of an array, or of characters of a string.</summary>
function Length(const S: array of const): SizeInt;
/// <summary>Resizes a dynamic array or string to <c>NewLength</c> elements (multi-dimensional arrays take a length per dimension).</summary>
procedure SetLength(var A: array of const; NewLength: SizeInt);
/// <summary>The highest index of an array or string, or the largest value of an ordinal type.</summary>
function High(const X: array of const): SizeInt;
/// <summary>The lowest index of an array or string, or the smallest value of an ordinal type.</summary>
function Low(const X: array of const): SizeInt;
/// <summary>Increments an ordinal variable by <c>N</c> (1 by default).</summary>
procedure Inc(var X: Integer; N: Integer = 1);
/// <summary>Decrements an ordinal variable by <c>N</c> (1 by default).</summary>
procedure Dec(var X: Integer; N: Integer = 1);
/// <summary>The ordinal value of a character, enumeration value or other ordinal.</summary>
function Ord(X: Integer): Int64;
/// <summary>The character with ordinal value <c>X</c>.</summary>
function Chr(X: Byte): Char;
/// <summary>The successor of an ordinal value.</summary>
function Succ(X: Integer): Integer;
/// <summary>The predecessor of an ordinal value.</summary>
function Pred(X: Integer): Integer;
/// <summary><c>Count</c> characters (elements) of <c>S</c> starting at <c>Index</c> (1-based for strings, 0-based for dynamic arrays).</summary>
function Copy(const S: String; Index: SizeInt; Count: SizeInt): String;
/// <summary>The 1-based position of <c>Substr</c> in <c>S</c>, 0 when it does not occur.</summary>
function Pos(const Substr: String; const S: String): SizeInt;
/// <summary>Removes <c>Count</c> characters (elements) of <c>S</c> from <c>Index</c> on.</summary>
procedure Delete(var S: String; Index: SizeInt; Count: SizeInt);
/// <summary>Inserts <c>Source</c> into <c>S</c> at <c>Index</c>.</summary>
procedure Insert(const Source: String; var S: String; Index: SizeInt);
/// <summary>The strings (or dynamic arrays) joined.</summary>
function Concat(const S1: String; const S2: String): String;
/// <summary><c>X</c> rounded towards zero.</summary>
function Trunc(X: Double): Int64;
/// <summary><c>X</c> rounded to the nearest integer (halves to even).</summary>
function Round(X: Double): Int64;
/// <summary>The fractional part of <c>X</c>.</summary>
function Frac(X: Double): Double;
/// <summary>The integral part of <c>X</c>, as a real.</summary>
function Int(X: Double): Double;
/// <summary>The absolute value of <c>X</c>.</summary>
function Abs(X: Double): Double;
/// <summary><c>X * X</c>.</summary>
function Sqr(X: Double): Double;
/// <summary>The square root of <c>X</c>.</summary>
function Sqrt(X: Double): Double;
/// <summary>e raised to <c>X</c>.</summary>
function Exp(X: Double): Double;
/// <summary>The natural logarithm of <c>X</c>.</summary>
function Ln(X: Double): Double;
/// <summary>The sine of <c>X</c> (radians).</summary>
function Sin(X: Double): Double;
/// <summary>The cosine of <c>X</c> (radians).</summary>
function Cos(X: Double): Double;
/// <summary>The arctangent of <c>X</c> (radians).</summary>
function ArcTan(X: Double): Double;
/// <summary>A pseudo-random integer in 0 .. <c>Range</c> - 1; without an argument a real in [0, 1).</summary>
function Random(Range: Int64): Int64;
/// <summary>Seeds the random number generator from the clock.</summary>
procedure Randomize;
/// <summary>Whether a pointer, object or procedural variable is not <c>nil</c>.</summary>
function Assigned(const P: Pointer): Boolean;
/// <summary>Leaves the current routine, setting its result to <c>X</c> when given.</summary>
procedure Exit(const X: array of const);
/// <summary>Ends the program with exit code <c>ExitCode</c>.</summary>
procedure Halt(ExitCode: Integer = 0);
/// <summary>Allocates a variable for a typed pointer.</summary>
procedure New(var P: Pointer);
/// <summary>Frees a variable allocated with <c>New</c>.</summary>
procedure Dispose(var P: Pointer);
/// <summary>The size in bytes of a type or variable.</summary>
function SizeOf(const X: array of const): SizeInt;
/// <summary>Raises EAssertionFailed with <c>Msg</c> when <c>Condition</c> is false (with assertions on).</summary>
procedure Assert(Condition: Boolean; const Msg: String = '');
/// <summary>Adds <c>E</c> to the set <c>S</c>.</summary>
procedure Include(var S: array of const; E: Integer);
/// <summary>Removes <c>E</c> from the set <c>S</c>.</summary>
procedure Exclude(var S: array of const; E: Integer);
/// <summary>Converts the string <c>S</c> to a number in <c>V</c>; <c>Code</c> is 0 or the position of the first bad character.</summary>
procedure Val(const S: String; var V: Double; var Code: Integer);
/// <summary>The upper-case form of a character.</summary>
function UpCase(C: Char): Char;
/// <summary>The decimal text of <c>Value</c> (SysUtils).</summary>
function IntToStr(Value: Int64): String;
/// <summary>The integer written in <c>S</c>; raises EConvertError when it is not one (SysUtils).</summary>
function StrToInt(const S: String): Integer;
/// <summary>The integer written in <c>S</c>, or <c>Default</c> (SysUtils).</summary>
function StrToIntDef(const S: String; Default: Integer): Integer;
/// <summary>The text of <c>Value</c> (SysUtils).</summary>
function FloatToStr(Value: Double): String;
/// <summary>The real written in <c>S</c>; raises EConvertError when it is not one (SysUtils).</summary>
function StrToFloat(const S: String): Double;
/// <summary><c>Fmt</c> with its % specifiers (%d %s %f %.2f %x %g ...) replaced by <c>Args</c> (SysUtils).</summary>
function Format(const Fmt: String; const Args: array of const): String;
/// <summary><c>Value</c> formatted by the pattern <c>Fmt</c> ('0.00', '#,##0') (SysUtils).</summary>
function FormatFloat(const Fmt: String; Value: Double): String;
/// <summary><c>S</c> without leading and trailing blanks and control characters (SysUtils).</summary>
function Trim(const S: String): String;
/// <summary><c>S</c> in upper case (ASCII; SysUtils).</summary>
function UpperCase(const S: String): String;
/// <summary><c>S</c> in lower case (ASCII; SysUtils).</summary>
function LowerCase(const S: String): String;
/// <summary>Whether the strings are equal ignoring case (SysUtils).</summary>
function SameText(const S1: String; const S2: String): Boolean;
/// <summary><c>S</c> with <c>OldPattern</c> replaced by <c>NewPattern</c> (SysUtils).</summary>
function StringReplace(const S: String; const OldPattern: String; const NewPattern: String; Flags: TReplaceFlags): String;
/// <summary>Frees the object in <c>Obj</c> and sets the variable to <c>nil</c> (SysUtils).</summary>
procedure FreeAndNil(var Obj);
/// <summary>Whether the file exists (SysUtils).</summary>
function FileExists(const FileName: String): Boolean;
/// <summary>The greater of <c>A</c> and <c>B</c> (Math).</summary>
function Max(A: Double; B: Double): Double;
/// <summary>The smaller of <c>A</c> and <c>B</c> (Math).</summary>
function Min(A: Double; B: Double): Double;
/// <summary><c>Base</c> raised to <c>Exponent</c> (Math).</summary>
function Power(Base: Double; Exponent: Double): Double;
/// <summary>Whether <c>D</c> is NaN (Math).</summary>
function IsNan(D: Double): Boolean;
/// <summary>Whether <c>D</c> is infinite (Math).</summary>
function IsInfinite(D: Double): Boolean;
/// <summary>The largest integer not above <c>X</c> (Math).</summary>
function Floor(X: Double): Integer;
/// <summary>The smallest integer not below <c>X</c> (Math).</summary>
function Ceil(X: Double): Integer;
/// <summary>The base-10 logarithm of <c>X</c> (Math).</summary>
function Log10(X: Double): Double;
/// <summary>The sum of the values (Math).</summary>
function Sum(const Data: array of Double): Double;
/// <summary>The mean of the values (Math).</summary>
function Mean(const Data: array of Double): Double;
implementation
end.
)PAS";

const char *const kBuiltinTypes[] = {
    "Integer", "Cardinal", "ShortInt", "SmallInt", "LongInt", "Int64", "Byte", "Word", "LongWord", "DWord",
    "QWord", "NativeInt", "NativeUInt", "PtrInt", "PtrUInt", "SizeInt", "SizeUInt", "Int8", "Int16", "Int32",
    "UInt8", "UInt16", "UInt32", "UInt64", "Real", "Single", "Double", "Extended", "Comp", "Currency",
    "Boolean", "ByteBool", "WordBool", "LongBool", "Char", "AnsiChar", "WideChar", "UnicodeChar", "String",
    "AnsiString", "WideString", "UnicodeString", "ShortString", "RawByteString", "UTF8String", "PChar",
    "PAnsiChar", "Pointer", "TClass", "Variant", "Text", "TextFile", "TBytes",
};

const char *const kKeywords[] = {
    "and", "array", "as", "asm", "begin", "case", "class", "const", "constructor", "destructor", "div", "do",
    "downto", "else", "end", "except", "exit", "false", "file", "finalization", "finally", "for", "function",
    "goto", "if", "implementation", "in", "inherited", "initialization", "interface", "is", "label", "mod",
    "nil", "not", "object", "of", "on", "or", "out", "overload", "override", "packed", "private", "procedure",
    "program", "property", "protected", "public", "published", "raise", "record", "repeat", "result", "self",
    "set", "shl", "shr", "specialize", "string", "then", "to", "true", "try", "type", "unit", "until", "uses",
    "var", "virtual", "while", "with", "xor",
};

// --- Parsing and the index --------------------------------------------------------------------

std::shared_ptr<FileDecls> ExtractDecls(const std::string &path, std::string_view text, const std::vector<Token> &toks) {
    auto fd = std::make_shared<FileDecls>();
    fd->path = path;
    Extractor(text, toks, fd.get(), false).Run();
    fd->BuildMaps();
    return fd;
}

const FileDecls &SystemDecls() {
    static const std::shared_ptr<FileDecls> sys = [] {
        static const std::string text = kSystemSource;
        static const std::vector<Token> toks = pasfmt::Lex(text);
        return ExtractDecls("", text, toks);
    }();
    return *sys;
}

TSParser *Parser() {
    static TSParser *parser = [] {
        TSParser *p = ts_parser_new();
        ts_parser_set_language(p, tree_sitter_pascal());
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
    const std::vector<Token> toks = pasfmt::Lex(text);
    return ExtractDecls(path, text, toks);
}

bool IsPascalFile(const fs::path &p) {
    const std::string e = Lower(p.extension().string());
    return e == ".pas" || e == ".pp" || e == ".lpr" || e == ".dpr" || e == ".inc";
}

// The Pascal files under `dir`. Symlinked directories (a nix `result`), build output (build/,
// target/, lib/ and backup/ of Lazarus, a CMake build tree), node_modules and hidden directories
// are not entered, and the walk stops after `budget` entries or two seconds.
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
            if (IsPascalFile(e.path()) && e.is_regular_file(ec)) out->push_back(e.path().string());
            continue;
        }
        if (e.is_directory(ec)) {
            if (name == "build" || name == "target" || name == "node_modules" || name == "venv" || name == "_deps" ||
                name == "__pycache__" || name == "CMakeFiles" || name == "result" || name == "dist-newstyle" ||
                name == "_build" || name == "zig-out" || name == "zig-cache" || name == "bin" || name == "obj" ||
                name == "lib" || name == "backup" || name == "units") {
                continue;
            }
            ScanDir(e.path(), out, depth + 1, budget);
        } else if (IsPascalFile(e.path())) {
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

class PascalLspDocument {
public:
    std::vector<std::string> lines;
    std::string text;
    std::string path;
    std::string real;
    std::vector<Token> toks;
    std::vector<size_t> sig;          // code token indices
    std::vector<int> tok2sig;         // token index -> sig index (-1 for comments/newlines)
    std::vector<std::string> lw;      // lower-case identifier text per sig index ("" otherwise)
    std::vector<size_t> line_first_tok;
    TSTree *tree = nullptr;
    std::shared_ptr<FileDecls> decls;
    std::vector<Local> locals;
    std::vector<Frame> frames;

    PascalLspDocument() = default;
    PascalLspDocument(const PascalLspDocument &) = delete;
    PascalLspDocument &operator=(const PascalLspDocument &) = delete;
    ~PascalLspDocument() {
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
    bool builtin() const { return file == &SystemDecls(); }
};

std::vector<const FileDecls *> Files(const PascalLspDocument &doc) {
    std::vector<const FileDecls *> out;
    out.push_back(doc.decls.get());
    for (const auto &kv : IndexFiles()) {
        if (!doc.real.empty() && kv.second->real == doc.real) continue;
        out.push_back(kv.second.get());
    }
    out.push_back(&SystemDecls());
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

std::string KeyOf(const Decl &d) { return d.container.empty() ? d.lname : d.container + "." + d.lname; }

std::string Qualified(const Decl &d) {
    return d.display_container.empty() ? d.name : d.display_container + "." + d.name;
}

// The bare type name of a type expression, lower case: `specialize TList<T>` -> tlist,
// `datamunge.TDataFrame` -> tdataframe, `^TFoo` stays `^tfoo`.
std::string Nominal(const std::string &type_in) {
    std::string t = Trim(type_in);
    if (LowerStartsWith(t, "specialize ")) t = Trim(t.substr(11));
    std::string out;
    for (char c : t) {
        if (c == '<' || c == ' ' || c == '(' || c == '[' || c == ';') break;
        out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    if (!out.empty() && out[0] != '^') out = LastSegment(out);
    return out;
}

struct Ty {
    std::string name;   // lower-case nominal type, or a type expression (array of ...)
    bool meta = false;  // the type itself (TFoo.Create), not a value
    const FileDecls *unit = nullptr;  // a unit name (datamunge.)
    bool ok() const { return !name.empty() || unit != nullptr; }
};

struct Resolved {
    const Local *local = nullptr;
    std::vector<Ref> decls;
    std::string type;    // a local's type
    bool self = false;   // `Self` / `Result`
};

struct Analyzer {
    const PascalLspDocument &doc;
    std::vector<const FileDecls *> files;

    explicit Analyzer(const PascalLspDocument &d) : doc(d), files(Files(d)) {}

    int NS() const { return static_cast<int>(doc.sig.size()); }
    std::string_view T(int k) const {
        return k >= 0 && k < NS() ? doc.toks[doc.sig[static_cast<size_t>(k)]].text : std::string_view();
    }
    const std::string &W(int k) const {
        static const std::string empty;
        return k >= 0 && k < NS() ? doc.lw[static_cast<size_t>(k)] : empty;
    }
    bool IsName(int k) const {
        return k >= 0 && k < NS() && doc.toks[doc.sig[static_cast<size_t>(k)]].kind == TokKind::Identifier;
    }
    size_t TokOf(int k) const { return doc.sig[static_cast<size_t>(std::max(0, std::min(k, NS() - 1)))]; }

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

    // The innermost routine body around token index `tok`.
    const Frame *FrameAt(size_t tok) const {
        const Frame *best = nullptr;
        for (const Frame &f : doc.frames) {
            if (tok >= f.s && tok <= f.e && (!best || f.s >= best->s)) best = &f;
        }
        return best;
    }

    const Local *LocalAt(size_t tok, const std::string &lname) const {
        const Local *best = nullptr;
        for (const Local &l : doc.locals) {
            if (l.lname != lname || tok < l.scope_s || tok > l.scope_e) continue;
            if (!best || l.scope_s >= best->scope_s) best = &l;
        }
        return best;
    }

    // A type declaration by (lower-case) name; aliases followed.
    bool FindType(const std::string &lname_in, Ref *out, int depth = 0) const {
        if (depth > 8 || lname_in.empty()) return false;
        const std::string lname = LastSegment(lname_in);
        Ref alias;
        bool have_alias = false;
        for (const Ref &r : Named(files, lname)) {
            const Decl &d = r.d();
            if (!IsTypeKind(d.kind)) continue;
            if (d.kind == DK::Type) {
                if (!have_alias) alias = r;
                have_alias = true;
                continue;
            }
            *out = r;
            return true;
        }
        if (have_alias) {
            const std::string target = Nominal(alias.d().type);
            if (!target.empty() && target != lname && target[0] != '^' && !LowerStartsWith(alias.d().type, "array") &&
                FindType(target, out, depth + 1)) {
                return true;
            }
            *out = alias;
            return true;
        }
        return false;
    }

    // The type expression an alias stands for (`TArrayOfDouble` -> `array of Double`).
    std::string Expand(const std::string &type, int depth = 0) const {
        if (depth > 8) return type;
        const std::string n = Nominal(type);
        if (n.empty() || n[0] == '^' || LowerStartsWith(Trim(type), "array")) return type;
        for (const Ref &r : Named(files, n)) {
            if (r.d().kind == DK::Type && !r.d().type.empty() && Nominal(r.d().type) != n) {
                return Expand(r.d().type, depth + 1);
            }
        }
        return type;
    }

    // The element type of an array (or string) type.
    std::string ElementOf(const std::string &type) const {
        const std::string t = Expand(type);
        const std::string lo = Lower(t);
        if (StartsWith(lo, "array")) {
            const size_t of = lo.find(" of ");
            if (of != std::string::npos) return Trim(t.substr(of + 4));
        }
        if (lo == "string" || lo == "ansistring" || lo == "unicodestring" || lo == "shortstring" ||
            lo == "rawbytestring" || lo == "utf8string") {
            return "Char";
        }
        // A default array property.
        Ref r;
        if (FindType(Nominal(t), &r)) {
            for (const Ref &m : MembersOf(KeyOf(r.d()))) {
                if (m.d().kind == DK::Property && m.d().has_params) return m.d().type;
            }
        }
        return "";
    }

    // The members of a type (by its container key), its ancestors' (TObject last for a class) and its helpers'.
    std::vector<Ref> MembersOf(const std::string &key) const {
        std::vector<Ref> out;
        std::set<std::string> seen_types;
        std::set<std::string> seen_names;
        std::vector<std::string> queue{key};
        while (!queue.empty()) {
            const std::string k = queue.front();
            queue.erase(queue.begin());
            if (!seen_types.insert(k).second || seen_types.size() > 32) continue;
            for (const FileDecls *f : files) {
                const auto it = f->by_container.find(k);
                if (it == f->by_container.end()) continue;
                for (int i : it->second) {
                    const Decl &d = f->decls[static_cast<size_t>(i)];
                    if (d.impl) continue;
                    // An override hides the ancestor's member of the same name and parameter count.
                    const std::string id = d.lname + "/" + std::to_string(d.params.size());
                    if (k != key && seen_names.count(id)) continue;
                    seen_names.insert(id);
                    out.push_back({f, i});
                }
            }
            // Ancestors and helpers.
            Ref t;
            const std::string bare = LastSegment(k);
            if (FindType(bare, &t)) {
                const Decl &td = t.d();
                bool has_class_parent = false;
                for (const std::string &p : td.parents) {
                    Ref pr;
                    if (FindType(Nominal(p), &pr)) {
                        if (pr.d().kind == DK::Class || pr.d().kind == DK::Object || pr.d().kind == DK::Interface) {
                            has_class_parent = has_class_parent || pr.d().kind != DK::Interface;
                        }
                        queue.push_back(KeyOf(pr.d()));
                    }
                }
                if (td.kind == DK::Class && !has_class_parent && bare != "tobject") queue.push_back("tobject");
                if (td.kind == DK::Helper && !td.helper_for.empty()) queue.push_back(td.helper_for);
            }
            for (const FileDecls *f : files) {
                for (const Decl &d : f->decls) {
                    (void)d;
                    break;
                }
            }
        }
        // Helpers for the type.
        const std::string bare = LastSegment(key);
        for (const FileDecls *f : files) {
            const auto it = f->by_container.find("");
            if (it == f->by_container.end()) continue;
            for (int i : it->second) {
                const Decl &d = f->decls[static_cast<size_t>(i)];
                if (d.kind != DK::Helper || d.helper_for != bare) continue;
                const auto mt = f->by_container.find(KeyOf(d));
                if (mt == f->by_container.end()) continue;
                for (int j : mt->second) {
                    if (!f->decls[static_cast<size_t>(j)].impl) out.push_back({f, j});
                }
            }
        }
        return out;
    }

    std::vector<Ref> MembersOf(const Ty &ty) const {
        if (ty.unit) {
            std::vector<Ref> out;
            const auto it = ty.unit->by_container.find("");
            if (it != ty.unit->by_container.end()) {
                for (int i : it->second) {
                    const Decl &d = ty.unit->decls[static_cast<size_t>(i)];
                    if (!d.impl && d.kind != DK::Unit && d.kind != DK::Program) out.push_back({ty.unit, i});
                }
            }
            return out;
        }
        Ref t;
        if (!FindType(Nominal(ty.name), &t)) return {};
        return MembersOf(KeyOf(t.d()));
    }

    // The type of a value of declaration `d` (reached through a receiver of type `recv`).
    Ty ValueOf(const Decl &d, const Ty &recv) const {
        Ty t;
        switch (d.kind) {
        case DK::Constructor:
            if (recv.ok() && !recv.unit) {
                t.name = recv.name;
            } else {
                t.name = d.container;
            }
            return t;
        case DK::Class:
        case DK::Record:
        case DK::Object:
        case DK::Interface:
        case DK::Helper:
        case DK::Enum:
        case DK::Type:
            t.name = d.lname;
            t.meta = true;
            return t;
        case DK::Value:
            t.name = Lower(d.type);
            return t;
        case DK::Unit:
        case DK::Program:
            return t;
        default:
            t.name = d.type;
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

    static int Required(const Decl &d) {
        int r = 0;
        for (const Param &p : d.params) {
            if (p.def.empty()) r++;
        }
        return r;
    }

    // Overloads that accept `nargs` arguments first.
    static void Rank(std::vector<Ref> *refs, int nargs) {
        if (nargs < 0) return;
        std::stable_sort(refs->begin(), refs->end(), [nargs](const Ref &a, const Ref &b) {
            auto fits = [nargs](const Decl &d) {
                return !IsRoutineKind(d.kind) || (nargs >= Required(d) && nargs <= static_cast<int>(d.params.size()));
            };
            return fits(a.d()) && !fits(b.d());
        });
    }

    std::vector<Ref> UnitNamed(const std::string &lname) const {
        std::vector<Ref> out;
        for (const FileDecls *f : files) {
            if (f->unit == lname && f != &SystemDecls()) {
                const auto it = f->by_name.find(lname);
                if (it != f->by_name.end()) out.push_back({f, it->second.front()});
            }
        }
        return out;
    }

    // What the name at sig index k (not after a `.`) refers to.
    Resolved ResolveName(int k) const {
        Resolved r;
        const std::string &w = W(k);
        const size_t tok = TokOf(k);
        const Frame *f = FrameAt(tok);
        if (w == "self" && f && !f->cls.empty()) {
            r.self = true;
            r.type = f->cls;
            Ref t;
            if (FindType(f->cls, &t)) r.type = t.d().name;  // as declared, not lower case
            return r;
        }
        if (w == "result" && f && !f->result.empty()) {
            r.self = true;
            r.type = f->result;
            return r;
        }
        if (const Local *l = LocalAt(tok, w)) {
            r.local = l;
            r.type = l->type;
            return r;
        }
        // Members of the method's class (and the class of an enclosing method).
        for (const Frame *ff = f; ff; ff = nullptr) {
            if (ff->cls.empty()) break;
            for (const Ref &m : MembersOf(ff->cls)) {
                if (m.d().lname == w) r.decls.push_back(m);
            }
        }
        if (!r.decls.empty()) return r;
        // Declarations: top level of the document, the index and System; enum values; units.
        std::vector<Ref> later;
        for (const Ref &ref : Named(files, w)) {
            const Decl &d = ref.d();
            if (d.impl) continue;
            if (d.container.empty()) {
                r.decls.push_back(ref);
            } else if (d.kind == DK::Value || (IsTypeKind(d.kind))) {
                later.push_back(ref);
            }
        }
        if (r.decls.empty()) r.decls = later;
        if (r.decls.empty()) {
            // A routine's body without a declaration elsewhere.
            for (const Ref &ref : Named(files, w)) {
                if (ref.d().impl && ref.d().container.empty()) r.decls.push_back(ref);
            }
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
            if (callee >= 0 && (IsName(callee) || T(callee) == ")" || T(callee) == "]") &&
                !(IsName(callee) && pasfmt::IsReserved(T(callee)) && W(callee) != "string")) {
                // A call or a cast.
                if (IsName(callee)) {
                    std::vector<Ref> refs = DeclsAt(callee, depth + 1);
                    if (!refs.empty()) {
                        Rank(&refs, ArgCount(m));
                        const Decl &d = refs.front().d();
                        if (IsTypeKind(d.kind)) {  // a cast: TFoo(x)
                            Ty v;
                            v.name = d.lname;
                            return v;
                        }
                        return ValueOf(d, ReceiverOf(callee, depth + 1));
                    }
                    // A cast to a built-in type, or a local procedural variable.
                    const Resolved res = (callee > 0 && T(callee - 1) == ".") ? Resolved() : ResolveName(callee);
                    if (res.local || res.self) {
                        Ty v;
                        v.name = res.type;
                        return v;
                    }
                    return none;
                }
                return TypeOf(callee, depth + 1);
            }
            // Parentheses.
            Ty inner = TypeOf(k - 1, depth + 1);
            if (k - 2 > m && W(k - 2) == "as") inner.meta = false;
            return inner;
        }
        if (t == "]") {
            const int m = MatchOpen(k);
            if (m <= 0) return none;
            const Ty base = TypeOf(m - 1, depth + 1);
            if (!base.ok() || base.meta) return none;
            Ty v;
            v.name = ElementOf(base.name);
            return v;
        }
        if (t == "^") {
            const Ty base = TypeOf(k - 1, depth + 1);
            std::string e = Expand(base.name);
            Ty v;
            if (!e.empty() && e[0] == '^') v.name = Trim(e.substr(1));
            return v;
        }
        if (!IsName(k)) return none;
        if (k >= 1 && W(k - 1) == "as") {
            Ty v;
            v.name = W(k);
            return v;
        }
        if (W(k) == "inherited") return none;
        if (k >= 2 && T(k - 1) == ".") {
            const Ty recv = TypeOf(k - 2, depth + 1);
            if (!recv.ok()) return none;
            std::vector<Ref> ms;
            for (const Ref &m : MembersOf(recv)) {
                if (m.d().lname == W(k)) ms.push_back(m);
            }
            if (ms.empty()) return none;
            Rank(&ms, T(k + 1) == "(" ? ArgCount(k + 1) : 0);
            return ValueOf(ms.front().d(), recv);
        }
        const Resolved r = ResolveName(k);
        if (r.local || r.self) {
            Ty v;
            v.name = r.type;
            return v;
        }
        if (r.decls.empty()) {
            // A unit name.
            for (const FileDecls *f : files) {
                if (!f->unit.empty() && f->unit == W(k) && f != &SystemDecls()) {
                    Ty u;
                    u.unit = f;
                    return u;
                }
            }
            // A built-in type: a cast or a type name.
            for (const char *bt : kBuiltinTypes) {
                if (Lower(bt) == W(k)) {
                    Ty v;
                    v.name = W(k);
                    v.meta = true;
                    return v;
                }
            }
            return none;
        }
        std::vector<Ref> refs = r.decls;
        Rank(&refs, T(k + 1) == "(" ? ArgCount(k + 1) : 0);
        const Decl &front = refs.front().d();
        if (front.kind == DK::Unit || front.kind == DK::Program) {
            Ty u;
            u.unit = refs.front().file;
            return u;
        }
        return ValueOf(front, Ty());
    }

    // The receiver type of a member name at sig k (after a `.`), or an empty Ty.
    Ty ReceiverOf(int k, int depth) const {
        if (k >= 2 && T(k - 1) == ".") return TypeOf(k - 2, depth);
        return Ty();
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
    std::string out = "```pascal\n" + d.signature + "\n```";
    if (!d.display_container.empty() && d.kind != DK::Value) out += "\n\n*" + std::string(KindWord(d.kind)) + " of* `" + d.display_container + "`";
    const std::string md = RenderDoc(d.doc);
    if (!md.empty()) out += "\n\n" + md;
    return out;
}

PascalLspKind CompletionKind(const Decl &d) {
    switch (d.kind) {
    case DK::Unit:
    case DK::Program: return PascalLspKind::Module;
    case DK::Class:
    case DK::Object:
    case DK::Helper: return PascalLspKind::Class;
    case DK::Record: return PascalLspKind::Struct;
    case DK::Interface: return PascalLspKind::Interface;
    case DK::Enum: return PascalLspKind::Enum;
    case DK::Type: return PascalLspKind::Class;
    case DK::Function:
    case DK::Procedure:
    case DK::Operator: return d.container.empty() ? PascalLspKind::Function : PascalLspKind::Method;
    case DK::Constructor:
    case DK::Destructor: return PascalLspKind::Constructor;
    case DK::Property: return PascalLspKind::Property;
    case DK::Field: return PascalLspKind::Field;
    case DK::Var: return PascalLspKind::Variable;
    case DK::Const: return PascalLspKind::Constant;
    case DK::Value: return PascalLspKind::EnumMember;
    }
    return PascalLspKind::Text;
}

PascalLspSymbolKind SymbolKind(const Decl &d) {
    switch (d.kind) {
    case DK::Unit:
    case DK::Program: return PascalLspSymbolKind::Module;
    case DK::Class:
    case DK::Object:
    case DK::Helper:
    case DK::Type: return PascalLspSymbolKind::Class;
    case DK::Record: return PascalLspSymbolKind::Struct;
    case DK::Interface: return PascalLspSymbolKind::Interface;
    case DK::Enum: return PascalLspSymbolKind::Enum;
    case DK::Function:
    case DK::Procedure: return d.container.empty() ? PascalLspSymbolKind::Function : PascalLspSymbolKind::Method;
    case DK::Operator: return PascalLspSymbolKind::Operator;
    case DK::Constructor:
    case DK::Destructor: return PascalLspSymbolKind::Constructor;
    case DK::Property: return PascalLspSymbolKind::Property;
    case DK::Field: return PascalLspSymbolKind::Field;
    case DK::Var: return PascalLspSymbolKind::Variable;
    case DK::Const: return PascalLspSymbolKind::Constant;
    case DK::Value: return PascalLspSymbolKind::EnumMember;
    }
    return PascalLspSymbolKind::Variable;
}

// The token index containing (line, col), or the identifier ending right there; -1 when none.
int TokenAt(const PascalLspDocument &doc, int line, int col, bool *inside) {
    *inside = false;
    if (line < 0 || static_cast<size_t>(line) >= doc.line_first_tok.size()) return -1;
    int best = -1;
    for (size_t i = doc.line_first_tok[static_cast<size_t>(line)]; i < doc.toks.size(); i++) {
        const Token &t = doc.toks[i];
        if (t.line > line) break;
        if (t.kind == TokKind::Newline) {
            if (t.line == line) break;
            continue;
        }
        const int end = t.col + static_cast<int>(t.text.size());
        if (t.line == line && col >= t.col && col < end) {
            *inside = true;
            return static_cast<int>(i);
        }
        if (t.line == line && col == end && t.kind == TokKind::Identifier) best = static_cast<int>(i);
    }
    // Multi-line comments starting above.
    if (best < 0) {
        for (size_t i = doc.line_first_tok[static_cast<size_t>(line)]; i-- > 0;) {
            const Token &t = doc.toks[i];
            if (t.end_line < line) break;
            if (IsCommentTok(t) && t.end_line >= line) {
                *inside = true;
                return static_cast<int>(i);
            }
        }
    }
    return best;
}

// The sig index of the identifier at (line, col), or -1.
int NameAt(const PascalLspDocument &doc, int line, int col) {
    bool inside = false;
    const int ti = TokenAt(doc, line, col, &inside);
    if (ti < 0) return -1;
    const int k = doc.tok2sig[static_cast<size_t>(ti)];
    if (k < 0 || doc.toks[static_cast<size_t>(ti)].kind != TokKind::Identifier) return -1;
    return k;
}

// The document's declaration whose name is the token at sig k, or -1.
int DeclAtSite(const PascalLspDocument &doc, int k) {
    const Token &t = doc.toks[doc.sig[static_cast<size_t>(k)]];
    const auto it = doc.decls->by_name.find(doc.lw[static_cast<size_t>(k)]);
    if (it == doc.decls->by_name.end()) return -1;
    for (int i : it->second) {
        const Decl &d = doc.decls->decls[static_cast<size_t>(i)];
        if (d.line == t.line && d.col == t.col) return i;
    }
    return -1;
}

// The declarations a declaration site pairs with: a routine body's declarations (in the class,
// or the interface section / a forward declaration), or a declaration's bodies.
std::vector<Ref> Counterparts(const Analyzer &a, const FileDecls *file, const Decl &d) {
    std::vector<Ref> out;
    if (!IsRoutineKind(d.kind)) return out;
    for (const FileDecls *f : a.files) {
        if (d.container.empty() && f != file) continue;  // a plain routine pairs within its unit
        const auto it = f->by_name.find(d.lname);
        if (it == f->by_name.end()) continue;
        for (int i : it->second) {
            const Decl &o = f->decls[static_cast<size_t>(i)];
            if (&o == &d || !IsRoutineKind(o.kind)) continue;
            bool pair = false;
            if (!d.container.empty()) {
                pair = o.container == d.container && o.impl != d.impl;
            } else if (o.container.empty()) {
                // A body has the `impl`-less form too: interface declaration vs implementation body.
                pair = o.in_interface != d.in_interface || o.line != d.line;
                if (d.in_interface == o.in_interface) pair = false;
            }
            if (pair) out.push_back({f, i});
        }
    }
    // The overload with the same parameter count first.
    std::stable_sort(out.begin(), out.end(), [&d](const Ref &x, const Ref &y) {
        return x.d().params.size() == d.params.size() && y.d().params.size() != d.params.size();
    });
    if (out.size() > 1 && out.front().d().params.size() == d.params.size()) {
        std::vector<Ref> same;
        for (const Ref &r : out) {
            if (r.d().params.size() == d.params.size()) same.push_back(r);
        }
        out = same;
    }
    return out;
}

Resolved ResolveAt(const Analyzer &a, int k) {
    const int site = DeclAtSite(a.doc, k);
    if (site >= 0) {
        // A declaration site: a body's header resolves to its declaration (which holds the doc) first.
        Resolved r;
        const Ref self_ref{a.doc.decls.get(), site};
        const Decl &d = self_ref.d();
        if (d.impl || (d.container.empty() && !d.in_interface)) {
            for (const Ref &c : Counterparts(a, a.doc.decls.get(), d)) r.decls.push_back(c);
        }
        r.decls.push_back(self_ref);
        return r;
    }
    if (k >= 2 && a.T(k - 1) == ".") {
        Resolved r;
        r.decls = a.DeclsAt(k);
        return r;
    }
    return a.ResolveName(k);
}

}  // namespace

// --- The API ----------------------------------------------------------------------------------------

std::shared_ptr<const PascalLspDocument> PascalLspAnalyze(const std::vector<std::string> &lines, const std::string &path) {
    auto doc = std::make_shared<PascalLspDocument>();
    doc->lines = lines;
    if (doc->lines.empty()) doc->lines.emplace_back();
    doc->path = path.empty() ? std::string() : Canonical(path);
    doc->real = path.empty() ? std::string() : RealPath(doc->path);
    doc->text = JoinLines(doc->lines);
    doc->toks = pasfmt::Lex(doc->text);
    doc->tok2sig.assign(doc->toks.size(), -1);
    for (size_t i = 0; i < doc->toks.size(); i++) {
        if (IsCodeTok(doc->toks[i])) {
            doc->tok2sig[i] = static_cast<int>(doc->sig.size());
            doc->sig.push_back(i);
            doc->lw.push_back(doc->toks[i].kind == TokKind::Identifier ? Lower(doc->toks[i].text) : std::string());
            if (!doc->lw.back().empty() && doc->lw.back()[0] == '&') doc->lw.back().erase(0, 1);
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
    Extractor ex(doc->text, doc->toks, fd.get(), true);
    ex.Run();
    fd->BuildMaps();
    doc->locals = std::move(ex.locals);
    doc->frames = std::move(ex.frames);
    doc->decls = fd;
    return doc;
}

void PascalLspSetWorkspace(const std::vector<std::string> &roots) {
    auto &index = IndexFiles();
    index.clear();
    // MEP_PASCAL_PATH first: the binding a workspace uses is what completion needs most.
    std::vector<std::string> all_roots = SplitPathList(std::getenv("MEP_PASCAL_PATH"));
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

void PascalLspIndexFile(const std::string &path) {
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

size_t PascalLspIndexSize() {
    size_t n = 0;
    for (const auto &kv : IndexFiles()) n += kv.second->decls.size();
    return n;
}

std::string PascalLspDocFor(const std::string &name_in, const PascalLspDocument *doc) {
    std::string name = Trim(name_in);
    const size_t paren = name.find('(');
    if (paren != std::string::npos) name = name.substr(0, paren);
    if (name.empty()) return std::string();
    std::vector<const FileDecls *> files;
    if (doc) files.push_back(doc->decls.get());
    for (const auto &kv : IndexFiles()) {
        if (doc && !doc->real.empty() && kv.second->real == doc->real) continue;
        files.push_back(kv.second.get());
    }
    files.push_back(&SystemDecls());
    const std::string lname = Lower(name);
    const std::string last = LastSegment(lname);
    const std::string prefix = lname.size() > last.size() ? lname.substr(0, lname.size() - last.size() - 1) : std::string();
    auto container_matches = [&](const Decl &d, const std::string &pre) {
        if (pre.empty()) return true;
        const std::string &c = d.container;
        if (c == pre) return true;
        if (c.size() > pre.size() && c.compare(c.size() - pre.size(), pre.size(), pre) == 0 &&
            c[c.size() - pre.size() - 1] == '.') {
            return true;
        }
        // `DataFrame.select` (the C++ name) for TDataFrame.Select; a unit prefix (datamunge.TDataFrame).
        if (c == "t" + pre) return true;
        return false;
    };
    std::vector<Ref> hits;
    for (const FileDecls *f : files) {
        const bool unit_prefix = !prefix.empty() && f->unit == prefix;
        for (const std::string &key : {last, std::string("t") + last}) {
            const auto it = f->by_name.find(key);
            if (it == f->by_name.end()) continue;
            for (int i : it->second) {
                const Decl &d = f->decls[static_cast<size_t>(i)];
                if (d.impl || d.kind == DK::Unit || d.kind == DK::Program) continue;
                if (key != last && !IsTypeKind(d.kind)) continue;  // `DataFrame` -> TDataFrame only for types
                if (unit_prefix ? !d.container.empty() : !container_matches(d, prefix)) continue;
                hits.push_back({f, i});
            }
            if (!hits.empty()) break;
        }
    }
    if (hits.empty() && !prefix.empty() && prefix.find('.') == std::string::npos && doc) {
        // `df.select`: a variable's member, through its declared type.
        std::string type;
        for (const Local &l : doc->locals) {
            if (l.lname == prefix && !l.type.empty()) type = l.type;
        }
        const auto it = doc->decls->by_name.find(prefix);
        if (type.empty() && it != doc->decls->by_name.end()) {
            for (int i : it->second) {
                if (!doc->decls->decls[static_cast<size_t>(i)].type.empty()) type = doc->decls->decls[static_cast<size_t>(i)].type;
            }
        }
        if (!type.empty() && Nominal(type) != prefix) return PascalLspDocFor(Nominal(type) + "." + last, doc);
    }
    if (hits.empty()) return std::string();
    std::stable_sort(hits.begin(), hits.end(),
                     [](const Ref &a, const Ref &b) { return IsTypeKind(a.d().kind) && !IsTypeKind(b.d().kind); });
    std::string out;
    int shown = 0;
    for (const Ref &h : hits) {
        if (shown >= 12) break;
        const Decl &d = h.d();
        if (!out.empty()) out += "\n\n---\n\n";
        out += DeclMarkdown(d);
        shown++;
        if (IsNominal(d.kind)) {
            const std::string key = KeyOf(d);
            std::string members;
            int n = 0;
            for (const FileDecls *f : files) {
                const auto it = f->by_container.find(key);
                if (it == f->by_container.end()) continue;
                for (int i : it->second) {
                    const Decl &m = f->decls[static_cast<size_t>(i)];
                    if (m.impl) continue;
                    if (n++ >= 300) break;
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

std::vector<PascalLspOutlineRow> PascalLspOutline(const PascalLspDocument &doc) {
    std::vector<PascalLspOutlineRow> out;
    for (const Decl &d : doc.decls->decls) {
        PascalLspOutlineRow r;
        r.kind = KindWord(d.kind);
        r.name = d.impl ? Qualified(d) : d.name;
        r.qualified = Qualified(d);
        r.signature = d.signature;
        r.summary = FirstSentence(d.doc);
        r.line = d.line;
        r.depth = d.impl ? d.depth : d.depth;
        out.push_back(r);
    }
    return out;
}

std::vector<PascalLspDiagnostic> PascalLspDiagnostics(const PascalLspDocument &doc) {
    std::vector<PascalLspDiagnostic> out;
    if (!doc.tree) return out;
    std::function<void(TSNode, int)> walk = [&](TSNode n, int depth) {
        if (out.size() >= 100 || depth > 500) return;
        if (ts_node_is_missing(n)) {
            PascalLspDiagnostic d;
            const TSPoint p = ts_node_start_point(n);
            d.range = {static_cast<int>(p.row), static_cast<int>(p.column), static_cast<int>(p.row),
                       static_cast<int>(p.column)};
            d.code = "missing";
            std::string what = ts_node_type(n);
            if (what.size() > 1 && what[0] == 'k' && std::isupper(static_cast<unsigned char>(what[1]))) {
                what = "'" + Lower(what.substr(1)) + "'";
            } else {
                what = "'" + what + "'";
            }
            d.message = "syntax error: missing " + what;
            out.push_back(d);
            return;
        }
        if (ts_node_is_error(n)) {
            // tree-sitter-pascal's recovery often wraps the whole unit in one ERROR from
            // `program`/`unit` on; a nested ERROR or MISSING inside it is the actual spot.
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
            PascalLspDiagnostic d;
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

std::string PascalLspFormatDiagnostic(const std::string &path, const PascalLspDiagnostic &d) {
    const char *sev = d.severity == PascalLspSeverity::Error         ? "error"
                      : d.severity == PascalLspSeverity::Warning     ? "warning"
                      : d.severity == PascalLspSeverity::Information ? "info"
                                                                     : "hint";
    return path + ":" + std::to_string(d.range.line + 1) + ":" + std::to_string(d.range.col + 1) + ": " + sev + ": " +
           d.message + " [" + d.code + "]";
}

bool PascalLspDiagnosticFails(const PascalLspDiagnostic &d) {
    return d.severity == PascalLspSeverity::Error || d.severity == PascalLspSeverity::Warning;
}

std::vector<PascalLspCompletionItem> PascalLspCompletions(const PascalLspDocument &doc, int line, int col) {
    std::vector<PascalLspCompletionItem> out;
    if (line < 0 || static_cast<size_t>(line) >= doc.lines.size()) return out;
    const std::string &l = doc.lines[static_cast<size_t>(line)];
    col = std::max(0, std::min(col, static_cast<int>(l.size())));
    int ws = col;
    while (ws > 0 && IsIdentChar(static_cast<unsigned char>(l[static_cast<size_t>(ws - 1)]))) ws--;
    const std::string prefix = l.substr(static_cast<size_t>(ws), static_cast<size_t>(col - ws));
    // Inside a string or comment: nothing.
    {
        bool inside = false;
        const int at = TokenAt(doc, line, col > 0 ? col - 1 : 0, &inside);
        if (at >= 0 && inside) {
            const Token &t = doc.toks[static_cast<size_t>(at)];
            const bool closed_before = (t.kind == TokKind::String) && t.line == line &&
                                       t.col + static_cast<int>(t.text.size()) == col && t.text.size() > 1 &&
                                       t.text.back() == '\'';
            if ((t.kind == TokKind::String || IsCommentTok(t) || t.kind == TokKind::Directive) && !closed_before) {
                return out;
            }
        }
    }
    // The cursor's token position.
    size_t cur_tok = doc.line_first_tok[static_cast<size_t>(line)];
    while (cur_tok < doc.toks.size() && doc.toks[cur_tok].line == line && doc.toks[cur_tok].col < col &&
           doc.toks[cur_tok].kind != TokKind::Newline) {
        cur_tok++;
    }
    std::set<std::string> seen;
    auto add = [&](const std::string &label, PascalLspKind kind, const std::string &detail, const std::string &docs) {
        if (!prefix.empty() && !LowerStartsWith(label, prefix)) return;
        if (!seen.insert(Lower(label) + "\x01" + detail).second) return;
        if (out.size() >= 400) return;
        PascalLspCompletionItem it;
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
    Analyzer a(doc);
    // After `.`: members.
    int k = ws - 1;
    while (k >= 0 && (l[static_cast<size_t>(k)] == ' ' || l[static_cast<size_t>(k)] == '\t')) k--;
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
            if (recv.unit) {
                // datamunge.: everything the unit declares.
            } else if (recv.meta) {
                // TFoo.: constructors, class members, nested types, enumeration values.
                if (!(d.is_static || d.kind == DK::Constructor || d.kind == DK::Value || d.kind == DK::Const ||
                      IsTypeKind(d.kind))) {
                    continue;
                }
            } else if (d.kind == DK::Constructor || IsTypeKind(d.kind) || d.kind == DK::Value) {
                continue;
            }
            add_decl(d);
        }
        return out;
    }
    // Locals in scope.
    const Frame *f = a.FrameAt(cur_tok);
    for (const Local &lc : doc.locals) {
        if (cur_tok < lc.scope_s || cur_tok > lc.scope_e) continue;
        add(lc.name, PascalLspKind::Variable, lc.type, "");
    }
    if (f && !f->result.empty()) add("Result", PascalLspKind::Variable, f->result, "");
    if (f && !f->cls.empty()) {
        add("Self", PascalLspKind::Variable, f->cls, "");
        for (const Ref &r : a.MembersOf(f->cls)) add_decl(r.d());
    }
    // Declarations: the document's, the index's (once something is typed), System's.
    for (const FileDecls *file : a.files) {
        const bool own = file == doc.decls.get();
        if (!own && prefix.empty()) continue;
        for (const Decl &d : file->decls) {
            if (d.impl && !own) continue;
            if (d.impl && d.container.empty() == false) continue;
            if (!d.container.empty() && !IsTypeKind(d.kind)) continue;
            add_decl(d);
        }
    }
    for (const char *kw : kKeywords) add(kw, PascalLspKind::Keyword, "", "");
    for (const char *bt : kBuiltinTypes) add(bt, PascalLspKind::Struct, "", "");
    return out;
}

PascalLspHoverInfo PascalLspHover(const PascalLspDocument &doc, int line, int col) {
    PascalLspHoverInfo info;
    const int k = NameAt(doc, line, col);
    if (k < 0) return info;
    const Token &t = doc.toks[doc.sig[static_cast<size_t>(k)]];
    info.range = {t.line, t.col, t.line, t.col + static_cast<int>(t.text.size())};
    Analyzer a(doc);
    Resolved r = ResolveAt(a, k);
    if (r.self) {
        info.text = "```pascal\n" + std::string(t.text) + ": " + r.type + "\n```";
        info.found = true;
        return info;
    }
    if (r.local) {
        info.text = "```pascal\n" + std::string(r.local->param ? "(parameter) " : "var ") + r.local->name +
                    (r.type.empty() ? "" : ": " + r.type) + "\n```";
        info.found = true;
        return info;
    }
    if (r.decls.empty()) {
        for (const char *bt : kBuiltinTypes) {
            if (Lower(bt) == a.W(k)) {
                info.text = "```pascal\ntype " + std::string(bt) + "\n```\n\nA built-in type.";
                info.found = true;
                return info;
            }
        }
        return info;
    }
    a.Rank(&r.decls, a.T(k + 1) == "(" ? a.ArgCount(k + 1) : 0);
    std::string text;
    int shown = 0;
    for (const Ref &ref : r.decls) {
        if (shown >= 3) break;
        if (!text.empty()) text += "\n\n---\n\n";
        text += DeclMarkdown(ref.d());
        shown++;
        if (shown == 1 && r.decls.size() > 1 && IsRoutineKind(ref.d().kind)) {
            const size_t more = r.decls.size() - 1;
            text += "\n\n(+" + std::to_string(more) + " more overload" + (more == 1 ? "" : "s") + ")";
            break;
        }
    }
    info.text = text;
    info.found = true;
    return info;
}

PascalLspSignatureHelp PascalLspSignatureAt(const PascalLspDocument &doc, int line, int col) {
    PascalLspSignatureHelp sh;
    if (line < 0 || static_cast<size_t>(line) >= doc.lines.size()) return sh;
    // The last code token before the cursor.
    int last = -1;
    for (size_t i = 0; i < doc.sig.size(); i++) {
        const Token &t = doc.toks[doc.sig[i]];
        if (t.line > line || (t.line == line && t.col >= col)) break;
        last = static_cast<int>(i);
    }
    Analyzer a(doc);
    int depth = 0, commas = 0, open = -1;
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
        if (depth == 0 && t == ",") commas++;
        if (depth == 0 && (t == ";" || a.W(k) == "begin" || a.W(k) == "then" || a.W(k) == "do")) break;
    }
    if (open < 1 || !a.IsName(open - 1)) return sh;
    std::vector<Ref> fns;
    for (const Ref &r : a.DeclsAt(open - 1)) {
        if (IsRoutineKind(r.d().kind) || (r.d().kind == DK::Property && r.d().has_params)) fns.push_back(r);
    }
    if (fns.empty()) return sh;
    const Ref *best = &fns.front();
    for (const Ref &r : fns) {
        if (static_cast<int>(r.d().params.size()) > commas) {
            best = &r;
            break;
        }
    }
    const Decl &d = best->d();
    std::string label = d.name + "(";
    for (size_t p = 0; p < d.params.size(); p++) {
        if (p) label += "; ";
        const std::string text = d.params[p].Text();
        label += text;
        sh.params.push_back(text);
    }
    label += ")";
    if (!d.type.empty()) label += ": " + d.type;
    sh.label = label;
    sh.documentation = RenderDoc(d.doc);
    if (fns.size() > 1) sh.documentation += (sh.documentation.empty() ? "" : "\n\n") + std::string("(") +
                                            std::to_string(fns.size()) + " overloads)";
    sh.active_param = std::min(commas, std::max(0, static_cast<int>(d.params.size()) - 1));
    sh.found = true;
    return sh;
}

std::vector<PascalLspLocation> PascalLspDefinition(const PascalLspDocument &doc, int line, int col) {
    std::vector<PascalLspLocation> out;
    const int k = NameAt(doc, line, col);
    if (k < 0) return out;
    Analyzer a(doc);
    auto loc_of = [&](const Ref &ref) {
        PascalLspLocation loc;
        loc.path = ref.file == doc.decls.get() ? std::string() : ref.file->path;
        loc.range = {ref.d().line, ref.d().col, ref.d().line, ref.d().end_col};
        return loc;
    };
    // On a declaration: its counterpart (declaration <-> body).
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
    if (r.self) return out;
    a.Rank(&r.decls, a.T(k + 1) == "(" ? a.ArgCount(k + 1) : -1);
    for (const Ref &ref : r.decls) {
        if (ref.builtin()) continue;
        out.push_back(loc_of(ref));
        if (out.size() >= 12) break;
    }
    return out;
}

std::vector<PascalLspReference> PascalLspReferences(const PascalLspDocument &doc, int line, int col) {
    std::vector<PascalLspReference> out;
    const int k = NameAt(doc, line, col);
    if (k < 0) return out;
    Analyzer a(doc);
    const Resolved target = ResolveAt(a, k);
    const std::string lname = a.W(k);
    std::set<std::pair<int, int>> decl_pos;
    for (const Decl &d : doc.decls->decls) {
        if (d.lname == lname) decl_pos.insert({d.line, d.col});
    }
    for (int i = 0; i < a.NS(); i++) {
        if (a.W(i) != lname) continue;
        const size_t tok = doc.sig[static_cast<size_t>(i)];
        if (target.local) {
            if (tok < target.local->scope_s || tok > target.local->scope_e) continue;
            if (!(i >= 2 && a.T(i - 1) == ".")) {
                const Local *l = a.LocalAt(tok, lname);
                if (l != target.local) continue;
            } else {
                continue;
            }
        } else if (!(i >= 2 && a.T(i - 1) == ".") && a.LocalAt(tok, lname) != nullptr) {
            continue;  // a local of the same name
        }
        const Token &t = doc.toks[tok];
        PascalLspReference ref;
        ref.range = {t.line, t.col, t.line, t.col + static_cast<int>(t.text.size())};
        ref.is_definition = decl_pos.count({t.line, t.col}) > 0 || (target.local && tok == target.local->decl_tok);
        out.push_back(ref);
    }
    return out;
}

PascalLspRenameTarget PascalLspPrepareRename(const PascalLspDocument &doc, int line, int col) {
    PascalLspRenameTarget t;
    const int k = NameAt(doc, line, col);
    if (k < 0) return t;
    const Token &tok = doc.toks[doc.sig[static_cast<size_t>(k)]];
    if (pasfmt::IsReserved(tok.text)) return t;
    Analyzer a(doc);
    const Resolved r = ResolveAt(a, k);
    if (!r.local) {
        bool own = false;
        for (const Ref &ref : r.decls) own = own || ref.file == doc.decls.get();
        if (!own) return t;  // declared elsewhere (the binding, System): renaming here would break it
    }
    t.found = true;
    t.range = {tok.line, tok.col, tok.line, tok.col + static_cast<int>(tok.text.size())};
    t.placeholder = std::string(tok.text);
    return t;
}

std::vector<PascalLspTextEdit> PascalLspRename(const PascalLspDocument &doc, int line, int col,
                                               const std::string &new_name, std::string *error) {
    std::vector<PascalLspTextEdit> edits;
    error->clear();
    bool ok = !new_name.empty() && (std::isalpha(static_cast<unsigned char>(new_name[0])) || new_name[0] == '_');
    for (char c : new_name) ok = ok && IsIdentChar(static_cast<unsigned char>(c));
    if (!ok || pasfmt::IsReserved(new_name)) {
        *error = "not a Pascal identifier: " + new_name;
        return edits;
    }
    const PascalLspRenameTarget t = PascalLspPrepareRename(doc, line, col);
    if (!t.found) {
        *error = "nothing to rename here (declared outside this file?)";
        return edits;
    }
    for (const PascalLspReference &r : PascalLspReferences(doc, line, col)) edits.push_back({r.range, new_name});
    return edits;
}

std::vector<PascalLspSymbol> PascalLspSymbols(const PascalLspDocument &doc) {
    std::vector<PascalLspSymbol> out;
    std::map<std::string, int> type_index;  // container key -> symbol
    for (const Decl &d : doc.decls->decls) {
        PascalLspSymbol s;
        s.name = d.impl ? Qualified(d) : d.name;
        s.detail = d.signature;
        s.kind = SymbolKind(d);
        const int end_line = std::max(d.end_line, d.line);
        const int end_col = end_line < static_cast<int>(doc.lines.size()) ? static_cast<int>(doc.lines[static_cast<size_t>(end_line)].size()) : d.end_col;
        s.range = {d.line, 0, end_line, end_line == d.line ? std::max(end_col, d.end_col) : end_col};
        s.sel_range = {d.line, d.col, d.line, d.end_col};
        if (!d.impl && !d.container.empty()) {
            const auto it = type_index.find(d.container);
            if (it != type_index.end()) s.parent = it->second;
        }
        if (IsTypeKind(d.kind)) type_index[KeyOf(d)] = static_cast<int>(out.size());
        out.push_back(s);
    }
    return out;
}

std::vector<PascalLspFold> PascalLspFolds(const PascalLspDocument &doc) {
    std::vector<PascalLspFold> out;
    if (doc.tree) {
        static const std::unordered_set<std::string> kFoldTypes = {
            "interface", "implementation", "initialization", "finalization", "defProc", "block", "asm",
            "declClass", "declIntf", "declHelper", "declTypes", "declVars", "declConsts", "declEnum", "case",
            "try", "if", "ifElse", "for", "foreach", "while", "repeat", "with", "arrInitializer", "recInitializer",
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
    // Runs of comment lines, and block comments spanning lines.
    int run_start = -1, run_end = -1;
    for (size_t i = 0; i < doc.toks.size(); i++) {
        const Token &t = doc.toks[i];
        if (!IsCommentTok(t)) continue;
        if (t.end_line > t.line) out.push_back({t.line, t.end_line, "comment"});
        // A line comment alone on its line.
        const bool alone = i == 0 || doc.toks[i - 1].kind == TokKind::Newline;
        if (!alone || t.end_line > t.line) continue;
        if (run_end == t.line - 1) {
            run_end = t.line;
        } else {
            if (run_end > run_start && run_start >= 0) out.push_back({run_start, run_end, "comment"});
            run_start = run_end = t.line;
        }
    }
    if (run_end > run_start && run_start >= 0) out.push_back({run_start, run_end, "comment"});
    std::sort(out.begin(), out.end(), [](const PascalLspFold &x, const PascalLspFold &y) {
        return x.start_line != y.start_line ? x.start_line < y.start_line : x.end_line > y.end_line;
    });
    return out;
}

std::vector<PascalLspTextEdit> PascalLspFormat(const std::vector<std::string> &lines, int indent, std::string *error,
                                               int first_line, int last_line) {
    std::vector<PascalLspTextEdit> edits;
    error->clear();
    std::string text = JoinLines(lines);
    if (!text.empty() && text.back() != '\n') text += '\n';
    pasfmt::Options opts;
    if (indent > 0 && indent <= 16) opts.indent = indent;
    const pasfmt::Result r = pasfmt::Format(text, opts);
    if (!r.ok) {
        *error = r.error_line > 0 ? "line " + std::to_string(r.error_line) + ": " + r.error : r.error;
        return edits;
    }
    std::vector<std::string> out;
    {
        std::string cur;
        for (char c : r.text) {
            if (c == '\n') {
                out.push_back(cur);
                cur.clear();
            } else {
                cur += c;
            }
        }
        if (!cur.empty()) out.push_back(cur);
    }
    // Line structure never changes except trailing blank lines at the end.
    const size_t n = std::min(lines.size(), out.size());
    for (size_t i = 0; i < n; i++) {
        if (first_line >= 0 && (static_cast<int>(i) < first_line || static_cast<int>(i) > last_line)) continue;
        if (lines[i] != out[i]) {
            PascalLspTextEdit e;
            e.range = {static_cast<int>(i), 0, static_cast<int>(i), static_cast<int>(lines[i].size())};
            e.new_text = out[i];
            edits.push_back(e);
        }
    }
    if (first_line < 0 && lines.size() > out.size()) {
        // Trailing blank lines removed.
        const size_t from = out.size();
        PascalLspTextEdit e;
        const int a = from == 0 ? 0 : static_cast<int>(from) - 1;
        const int ac = from == 0 ? 0 : static_cast<int>(lines[from - 1].size());
        e.range = {a, ac, static_cast<int>(lines.size()) - 1, static_cast<int>(lines.back().size())};
        bool all_blank = true;
        for (size_t i = from; i < lines.size(); i++) all_blank = all_blank && Trim(lines[i]).empty();
        if (all_blank && !(lines.size() == from + 1 && lines.back().empty())) {
            e.new_text = "";
            edits.push_back(e);
        }
    }
    return edits;
}

std::string PascalLspRunCommand(const std::string &file) {
    auto shq = [](const std::string &s) {
        std::string o = "'";
        for (char c : s) {
            if (c == '\'') {
                o += "'\\''";
            } else {
                o += c;
            }
        }
        return o + "'";
    };
    std::string fpc = "fpc";
    if (const char *e = std::getenv("MEP_FPC")) {
        if (*e) fpc = e;
    }
    std::string cache;
    if (const char *x = std::getenv("XDG_CACHE_HOME"); x && *x) {
        cache = x;
    } else if (const char *h = std::getenv("HOME"); h && *h) {
        cache = std::string(h) + "/.cache";
    } else {
        cache = "/tmp";
    }
    const fs::path src = fs::absolute(file);
    // One directory per source file, so units of different programs never collide.
    const std::string key = std::to_string(std::hash<std::string>{}(src.string()));
    const std::string dir = cache + "/mep/pascal/" + src.stem().string() + "-" + key;
    std::string cmd = "mkdir -p " + shq(dir) + " && " + shq(fpc) + " -v0ew -l- -FU" + shq(dir) + " -o" +
                      shq(dir + "/" + src.stem().string());
    cmd += " -Fu" + shq(src.parent_path().string()) + " -Fi" + shq(src.parent_path().string());
    for (const std::string &p : SplitPathList(std::getenv("MEP_PASCAL_PATH"))) {
        std::error_code ec;
        const std::string d = fs::is_directory(p, ec) ? p : fs::path(p).parent_path().string();
        cmd += " -Fu" + shq(d) + " -Fi" + shq(d);
    }
    cmd += " " + shq(src.string()) + " && " + shq(dir + "/" + src.stem().string());
    return cmd;
}
