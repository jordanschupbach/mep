// The analysis half of mep's own PHP language server: see php_lsp.h.
//
// A document is lexed with php_format.h's lexer, whose tokens give the
// declarations (a token walk: namespaces and their `use` imports, classes,
// interfaces, traits, enums and their members, functions, constants, each
// with its header as written, its types, parameters and PHPDoc), the
// expressions around the cursor and the folds; it is also parsed with the
// vendored tree-sitter-php grammar for the syntax errors. Declarations of
// the workspace's other .php files and of MEP_PHP_PATH live in a
// process-wide index (the same token walk, file by file), cheap enough to
// read a generated 50k-line binding at startup.
#include "php_lsp.h"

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

#include "php_format.h"

extern "C" const TSLanguage *tree_sitter_php(void);

namespace fs = std::filesystem;

namespace {

using phpfmt::Lower;
using phpfmt::Token;
using phpfmt::TokKind;

std::string Trim(std::string_view s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) a++;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) b--;
    return std::string(s.substr(a, b - a));
}

bool IEquals(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); i++) {
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) return false;
    }
    return true;
}

bool IsIdentChar(unsigned char c) { return std::isalnum(c) || c == '_' || c >= 0x80; }

bool StartsWith(std::string_view s, std::string_view p) { return s.size() >= p.size() && s.substr(0, p.size()) == p; }

// Collapses whitespace; no space after `(` / `[` or before `)` / `]` / `,`.
std::string Collapse(std::string_view s) {
    std::string out;
    bool space = false;
    for (char c : s) {
        if (c == '\t' || c == '\n' || c == '\r' || c == ' ') {
            space = !out.empty();
            continue;
        }
        if (space && !(c == ')' || c == ',' || c == ']') && out.back() != '(' && out.back() != '[') out += ' ';
        space = false;
        out += c;
    }
    return out;
}

std::string LastSegment(const std::string &name) {
    const size_t p = name.rfind('\\');
    return p == std::string::npos ? name : name.substr(p + 1);
}

std::string StripLeadingSlash(std::string s) {
    while (!s.empty() && s[0] == '\\') s.erase(0, 1);
    return s;
}

const std::unordered_set<std::string> &ScalarTypes() {
    static const std::unordered_set<std::string> k = {
        "int", "integer", "float", "double", "string", "bool", "boolean", "array", "iterable", "callable", "void",
        "null", "mixed", "never", "false", "true", "object", "resource", "list", "non-empty-list", "non-empty-array",
        "class-string", "positive-int", "negative-int", "non-empty-string", "numeric", "scalar", "array-key",
        "numeric-string", "callable-string", "literal-string", "key-of", "value-of",
    };
    return k;
}

// --- Declarations ---------------------------------------------------------------------------

enum class DK { Namespace, Class, Interface, Trait, Enum, Function, Method, Property, Const, ClassConst, EnumCase };

bool IsTypeKind(DK k) { return k == DK::Class || k == DK::Interface || k == DK::Trait || k == DK::Enum; }
bool IsMemberKind(DK k) { return k == DK::Method || k == DK::Property || k == DK::ClassConst || k == DK::EnumCase; }

const char *KindWord(DK k) {
    switch (k) {
    case DK::Namespace: return "namespace";
    case DK::Class: return "class";
    case DK::Interface: return "interface";
    case DK::Trait: return "trait";
    case DK::Enum: return "enum";
    case DK::Function: return "function";
    case DK::Method: return "method";
    case DK::Property: return "property";
    case DK::Const: return "const";
    case DK::ClassConst: return "const";
    case DK::EnumCase: return "case";
    }
    return "";
}

struct Param {
    std::string name;  // with its $
    std::string type;
    std::string text;
    bool variadic = false;
};

// The namespace and imports in force over a range of lines.
struct Region {
    int start_line = 0, end_line = 1 << 30;
    std::string ns;
    std::map<std::string, std::string> uses;       // lower alias -> FQN (classes)
    std::map<std::string, std::string> func_uses;  // use function
};

struct Decl {
    DK kind = DK::Function;
    std::string name;       // simple name (properties without their $)
    std::string container;  // members: the class's FQN; others: the namespace
    std::string qualified;  // Ns\Class, Ns\Class::member, Ns\func
    std::string signature;
    std::string type;       // return type / property type / const type / enum backing type
    std::string doc;        // the /** */ comment as written
    std::vector<std::string> bases;  // classes: extends, implements and used traits (FQNs)
    std::vector<Param> params;
    std::string visibility;  // public protected private ("" = public)
    bool is_static = false;
    int region = 0;  // index into FileDecls::regions
    PhpLspRange range, sel;
    int depth = 0;
    int parent = -1;
};

struct FileDecls {
    std::string path;
    std::string real;  // the resolved path: one file reached through two names is indexed once
    std::vector<Decl> decls;
    std::vector<Region> regions;
    std::unordered_multimap<std::string, int> by_name;       // lower simple name
    std::unordered_multimap<std::string, int> by_container;  // lower container
    void BuildMaps() {
        by_name.clear();
        by_container.clear();
        for (size_t i = 0; i < decls.size(); i++) {
            by_name.emplace(Lower(decls[i].name), static_cast<int>(i));
            if (IsMemberKind(decls[i].kind)) by_container.emplace(Lower(decls[i].container), static_cast<int>(i));
        }
    }
    const Region &RegionAt(int line) const {
        static const Region kNone;
        const Region *best = nullptr;
        for (const Region &r : regions) {
            if (line >= r.start_line && line <= r.end_line) best = &r;
        }
        return best ? *best : (regions.empty() ? kNone : regions.front());
    }
};

// Resolves a class name as written in `r` to its fully qualified name (no leading \).
std::string ResolveClassName(const Region &r, const std::string &written) {
    if (written.empty()) return written;
    if (written[0] == '\\') return written.substr(1);
    const std::string lw = Lower(written);
    if (ScalarTypes().count(lw) || lw == "self" || lw == "static" || lw == "parent") return written;
    const size_t bs = written.find('\\');
    const std::string first = bs == std::string::npos ? written : written.substr(0, bs);
    if (StartsWith(lw, "namespace\\")) return r.ns.empty() ? written.substr(10) : r.ns + "\\" + written.substr(10);
    const auto it = r.uses.find(Lower(first));
    if (it != r.uses.end()) return bs == std::string::npos ? it->second : it->second + written.substr(bs);
    return r.ns.empty() ? written : r.ns + "\\" + written;
}

// --- The token walk -------------------------------------------------------------------------

class Extractor {
public:
    Extractor(const std::string &text, const std::vector<Token> &toks, FileDecls *out)
        : text_(text), toks_(toks), out_(out) {}

    void Run() {
        Region top;
        out_->regions.push_back(top);
        region_ = 0;
        size_t i = 0;
        const size_t n = toks_.size();
        while (i < n) i = Statement(i, -1, "", 0);
        // Close the last region.
        if (!out_->regions.empty()) out_->regions.back().end_line = 1 << 30;
    }

private:
    const std::string &text_;
    const std::vector<Token> &toks_;
    FileDecls *out_;
    int region_ = 0;
    int ns_brace_depth_ = -1;  // brace depth of a braced namespace body, -1 if none

    bool Sig(size_t i) const {
        const TokKind k = toks_[i].kind;
        return k != TokKind::Newline && k != TokKind::Comment && k != TokKind::DocComment &&
               k != TokKind::InlineHtml && k != TokKind::OpenTag && k != TokKind::CloseTag;
    }
    size_t Next(size_t i) const {
        i++;
        while (i < toks_.size() && !Sig(i)) i++;
        return i;
    }
    bool Op(size_t i, const char *op) const {
        return i < toks_.size() && toks_[i].kind == TokKind::Operator && toks_[i].text == op;
    }
    bool Kw(size_t i, const char *kw) const {
        return i < toks_.size() && toks_[i].kind == TokKind::Keyword && IEquals(toks_[i].text, kw);
    }
    std::string Ns() const { return out_->regions[static_cast<size_t>(region_)].ns; }
    const Region &Reg() const { return out_->regions[static_cast<size_t>(region_)]; }

    // Index after the bracket matching the opener at i.
    size_t SkipGroup(size_t i) const {
        int d = 0;
        for (; i < toks_.size(); i++) {
            if (toks_[i].kind != TokKind::Operator) continue;
            const std::string_view t = toks_[i].text;
            if (t == "(" || t == "[" || t == "{" || t == "#[") d++;
            else if (t == ")" || t == "]" || t == "}") {
                if (--d <= 0) return i + 1;
            }
        }
        return i;
    }

    // Index of the next `;` or `{` at the current level (or a closing `}`).
    size_t SkipStatement(size_t i) const {
        while (i < toks_.size()) {
            if (toks_[i].kind == TokKind::Operator) {
                const std::string_view t = toks_[i].text;
                if (t == ";") return i + 1;
                if (t == "(" || t == "[" || t == "#[") {
                    i = SkipGroup(i);
                    continue;
                }
                if (t == "{") return SkipGroup(i);
                if (t == "}") return i;
            }
            i++;
        }
        return i;
    }

    std::string Slice(size_t from, size_t to_end) const {  // [tok from, end of tok to_end]
        if (from >= toks_.size()) return std::string();
        const size_t a = toks_[from].offset;
        const size_t b = toks_[to_end].offset + toks_[to_end].text.size();
        return Collapse(std::string_view(text_).substr(a, b > a ? b - a : 0));
    }

    PhpLspRange RangeOf(size_t tok) const {
        const Token &t = toks_[tok];
        return {t.line, t.col, t.line, t.col + static_cast<int>(t.text.size())};
    }

    int Add(Decl d, size_t name_tok, size_t start_tok, size_t end_tok) {
        d.sel = RangeOf(name_tok);
        d.range = {toks_[start_tok].line, toks_[start_tok].col, toks_[end_tok].end_line,
                   toks_[end_tok].col + static_cast<int>(toks_[end_tok].text.size())};
        d.region = region_;
        out_->decls.push_back(std::move(d));
        return static_cast<int>(out_->decls.size() - 1);
    }

    // The /** */ comment right before token i (attributes and modifiers may sit between).
    std::string DocBefore(size_t i) const {
        size_t j = i;
        while (j > 0) {
            j--;
            const Token &t = toks_[j];
            if (t.kind == TokKind::Newline || t.kind == TokKind::Comment) continue;
            if (t.kind == TokKind::DocComment) return std::string(t.text);
            if (t.kind == TokKind::Keyword || t.kind == TokKind::Name || t.kind == TokKind::Variable) {
                const std::string k = Lower(t.text);
                if (k == "public" || k == "protected" || k == "private" || k == "static" || k == "abstract" ||
                    k == "final" || k == "readonly" || k == "var") {
                    continue;
                }
            }
            if (t.kind == TokKind::Operator && t.text == "]") {
                // an attribute: skip back to its #[
                int d = 0;
                while (j > 0) {
                    const Token &u = toks_[j];
                    if (u.kind == TokKind::Operator && u.text == "]") d++;
                    if (u.kind == TokKind::Operator && (u.text == "[" || u.text == "#[")) {
                        if (--d == 0) break;
                    }
                    j--;
                }
                continue;
            }
            return std::string();
        }
        return std::string();
    }

    // Parses `use ...;` imports at token i (on `use`); returns the index after the statement.
    size_t UseStatement(size_t i) {
        Region &r = out_->regions[static_cast<size_t>(region_)];
        size_t j = Next(i);
        std::string kind;  // "", "function", "const"
        if (Kw(j, "function") || Kw(j, "const")) {
            kind = Lower(toks_[j].text);
            j = Next(j);
        } else if (j < toks_.size() && toks_[j].kind == TokKind::Name &&
                   (IEquals(toks_[j].text, "function") || IEquals(toks_[j].text, "const"))) {
            kind = Lower(toks_[j].text);
            j = Next(j);
        }
        auto add = [&](const std::string &fqn, const std::string &alias, const std::string &k) {
            const std::string full = StripLeadingSlash(fqn);
            const std::string a = alias.empty() ? LastSegment(full) : alias;
            if (k == "function") r.func_uses[Lower(a)] = full;
            else if (k.empty()) r.uses[Lower(a)] = full;
        };
        std::string prefix;
        while (j < toks_.size() && !Op(j, ";")) {
            if (toks_[j].kind == TokKind::Name || toks_[j].kind == TokKind::Keyword) {
                std::string name(toks_[j].text);
                size_t k = Next(j);
                if (Op(k, "\\") && Op(Next(k), "{")) {
                    // group: use A\B\{C, D as E};
                    prefix = StripLeadingSlash(name) + "\\";
                    k = Next(Next(k));
                    while (k < toks_.size() && !Op(k, "}")) {
                        std::string ik;
                        if (Kw(k, "function") || Kw(k, "const")) {
                            ik = Lower(toks_[k].text);
                            k = Next(k);
                        }
                        if (k < toks_.size() && (toks_[k].kind == TokKind::Name || toks_[k].kind == TokKind::Keyword)) {
                            std::string member(toks_[k].text);
                            std::string alias;
                            size_t m = Next(k);
                            if (Kw(m, "as")) {
                                m = Next(m);
                                if (m < toks_.size()) alias = std::string(toks_[m].text);
                                m = Next(m);
                            }
                            add(prefix + member, alias, ik.empty() ? kind : ik);
                            k = m;
                        } else {
                            k = Next(k);
                        }
                        if (Op(k, ",")) k = Next(k);
                    }
                    j = Next(k);
                    continue;
                }
                std::string alias;
                if (Kw(k, "as")) {
                    k = Next(k);
                    if (k < toks_.size()) alias = std::string(toks_[k].text);
                    k = Next(k);
                }
                add(name, alias, kind);
                j = k;
                continue;
            }
            j = Next(j);
        }
        return j < toks_.size() ? j + 1 : j;
    }

    // Parameters between the ( at i and its ); returns the index after the ).
    size_t Params(size_t i, std::vector<Param> *out, std::vector<std::pair<Param, size_t>> *promoted) {
        size_t end = SkipGroup(i);  // after )
        size_t j = Next(i);
        while (j < end - 1) {
            // one parameter: up to a comma at depth 0
            size_t k = j;
            size_t last = j;
            int d = 0;
            while (k < end - 1) {
                if (toks_[k].kind == TokKind::Operator) {
                    const std::string_view t = toks_[k].text;
                    if (t == "(" || t == "[" || t == "{" || t == "#[") d++;
                    else if (t == ")" || t == "]" || t == "}") d--;
                    else if (t == "," && d == 0) break;
                }
                if (Sig(k)) last = k;
                k++;
            }
            Param p;
            bool promote = false;
            size_t name_tok = 0;
            std::string type;
            size_t a = j;
            if (Op(a, "#[")) a = Next(SkipGroup(a) - 1);
            size_t text_start = a;
            for (size_t m = a; m <= last && m < end; m = Next(m)) {
                const Token &t = toks_[m];
                if (t.kind == TokKind::Keyword) {
                    const std::string kw = Lower(t.text);
                    if (kw == "public" || kw == "protected" || kw == "private" || kw == "readonly") {
                        promote = true;
                        if (m == text_start) text_start = Next(m);
                        continue;
                    }
                }
                if (t.kind == TokKind::Variable) {
                    p.name = std::string(t.text);
                    name_tok = m;
                    break;
                }
                if (t.kind == TokKind::Operator && t.text == "...") {
                    p.variadic = true;
                    continue;
                }
                if (t.kind == TokKind::Operator && t.text == "&") {
                    if (Next(m) < end && toks_[Next(m)].kind == TokKind::Variable) continue;
                }
                type += std::string(t.text);
            }
            p.type = type;
            if (!p.name.empty()) {
                p.text = Slice(text_start, last);
                out->push_back(p);
                if (promote && promoted) promoted->push_back({p, name_tok});
            }
            j = k < end - 1 ? Next(k) : end;
        }
        return end;
    }

    // A return / declared type after `:` at i (i on the ':'): the type text and the index after it.
    size_t TypeAfter(size_t i, std::string *type) const {
        size_t j = Next(i);
        while (j < toks_.size()) {
            const Token &t = toks_[j];
            if (t.kind == TokKind::Name || t.kind == TokKind::Keyword ||
                (t.kind == TokKind::Operator && (t.text == "?" || t.text == "|" || t.text == "&" || t.text == "(" ||
                                                 t.text == ")"))) {
                if (t.kind == TokKind::Operator && t.text == ")" && type->find('(') == std::string::npos) break;
                *type += std::string(t.text);
                j = Next(j);
                continue;
            }
            break;
        }
        return j;
    }

    // A function or method at i (on `function`); returns the index after it.
    size_t Function(size_t i, size_t start, const std::string &mods, int parent, const std::string &container,
                    int depth, DK kind, const std::string &doc) {
        size_t j = Next(i);
        if (Op(j, "&")) j = Next(j);
        if (j >= toks_.size() || (toks_[j].kind != TokKind::Name && toks_[j].kind != TokKind::Keyword)) {
            return SkipStatement(i);  // a closure
        }
        const size_t name_tok = j;
        Decl d;
        d.kind = kind;
        d.name = std::string(toks_[j].text);
        d.doc = doc;
        d.container = container;
        d.parent = parent;
        d.depth = depth;
        const std::string lm = " " + mods + " ";
        d.is_static = lm.find(" static ") != std::string::npos;
        if (lm.find(" private ") != std::string::npos) d.visibility = "private";
        else if (lm.find(" protected ") != std::string::npos) d.visibility = "protected";
        j = Next(j);
        std::vector<std::pair<Param, size_t>> promoted;
        size_t after = j;
        if (Op(j, "(")) after = Params(j, &d.params, kind == DK::Method && IEquals(d.name, "__construct") ? &promoted : nullptr);
        size_t sig_end = after > 0 ? after - 1 : after;
        size_t k = after;
        if (Op(k, ":")) {
            k = TypeAfter(k, &d.type);
            sig_end = k;
            while (sig_end > 0 && !Sig(sig_end)) sig_end--;
            if (!Sig(sig_end) || sig_end >= toks_.size()) sig_end = after - 1;
            else if (k < toks_.size() && sig_end == k) sig_end = k - 1;
        }
        // sig_end: the last token of the header
        {
            size_t s = k;
            if (s > 0) s--;
            while (s > start && !Sig(s)) s--;
            sig_end = s;
        }
        d.signature = Slice(start, sig_end);
        d.qualified = kind == DK::Method ? container + "::" + d.name : (container.empty() ? d.name : container + "\\" + d.name);
        size_t end_tok = sig_end;
        size_t next = k;
        if (Op(k, "{")) {
            next = SkipGroup(k);
            end_tok = next - 1;
        } else if (Op(k, ";")) {
            next = k + 1;
            end_tok = k;
        } else {
            next = SkipStatement(k);
            end_tok = next > 0 ? next - 1 : 0;
        }
        if (end_tok >= toks_.size()) end_tok = toks_.size() - 1;
        const int idx = Add(std::move(d), name_tok, start, end_tok);
        for (const auto &pp : promoted) {
            Decl prop;
            prop.kind = DK::Property;
            prop.name = pp.first.name.substr(1);
            prop.type = pp.first.type;
            prop.container = container;
            prop.qualified = container + "::$" + prop.name;
            prop.signature = pp.first.text;
            prop.parent = parent;
            prop.depth = depth;
            Add(std::move(prop), pp.second, pp.second, pp.second);
        }
        (void)idx;
        return next;
    }

    // A class-like declaration at i (on class/interface/trait/enum).
    size_t ClassLike(size_t i, size_t start, int depth, const std::string &doc) {
        const std::string kw = Lower(toks_[i].text);
        size_t j = Next(i);
        if (j >= toks_.size() || (toks_[j].kind != TokKind::Name && toks_[j].kind != TokKind::Keyword)) {
            return SkipStatement(i);
        }
        const size_t name_tok = j;
        Decl d;
        d.kind = kw == "class" ? DK::Class : kw == "interface" ? DK::Interface : kw == "trait" ? DK::Trait : DK::Enum;
        d.name = std::string(toks_[j].text);
        d.container = Ns();
        d.qualified = d.container.empty() ? d.name : d.container + "\\" + d.name;
        d.doc = doc;
        d.depth = depth;
        j = Next(j);
        if (d.kind == DK::Enum && Op(j, ":")) j = TypeAfter(j, &d.type);
        std::string mode;
        while (j < toks_.size() && !Op(j, "{") && !Op(j, ";")) {
            if (Kw(j, "extends") || Kw(j, "implements")) {
                mode = Lower(toks_[j].text);
            } else if (toks_[j].kind == TokKind::Name && !mode.empty()) {
                d.bases.push_back(ResolveClassName(Reg(), std::string(toks_[j].text)));
            }
            j = Next(j);
        }
        size_t header_end = j;
        while (header_end > start && (header_end >= toks_.size() || !Sig(header_end) || Op(header_end, "{"))) header_end--;
        d.signature = Slice(start, header_end);
        if (!Op(j, "{")) {
            const int idx = Add(std::move(d), name_tok, start, header_end);
            (void)idx;
            return j + 1;
        }
        const size_t body_end = SkipGroup(j);  // after }
        const std::string fqn = d.qualified;
        const int idx = Add(std::move(d), name_tok, start, body_end - 1);
        // The body.
        size_t k = Next(j);
        while (k < body_end - 1) k = Member(k, body_end - 1, idx, fqn, depth + 1);
        return body_end;
    }

    // One member of a class body at i (body ends at `close`, its `}`).
    size_t Member(size_t i, size_t close, int parent, const std::string &cls, int depth) {
        if (i >= close) return close;
        if (!Sig(i)) return i + 1;
        const size_t start = i;
        const std::string doc = DocBefore(i);
        std::string mods;
        size_t j = i;
        while (Op(j, "#[")) j = Next(SkipGroup(j) - 1);
        const size_t decl_start = j;
        while (j < close && toks_[j].kind == TokKind::Keyword) {
            const std::string k = Lower(toks_[j].text);
            if (k == "public" || k == "protected" || k == "private" || k == "static" || k == "abstract" ||
                k == "final" || k == "readonly" || k == "var") {
                mods += (mods.empty() ? "" : " ") + k;
                j = Next(j);
                continue;
            }
            break;
        }
        (void)start;
        if (Kw(j, "function")) return Function(j, decl_start, mods, parent, cls, depth, DK::Method, doc);
        if (Kw(j, "use")) {
            // traits
            size_t k = Next(j);
            while (k < close && !Op(k, ";") && !Op(k, "{")) {
                if (toks_[k].kind == TokKind::Name) {
                    out_->decls[static_cast<size_t>(parent)].bases.push_back(ResolveClassName(Reg(), std::string(toks_[k].text)));
                }
                k = Next(k);
            }
            return Op(k, "{") ? SkipGroup(k) : k + 1;
        }
        if (Kw(j, "case")) {
            size_t k = Next(j);
            if (k < close && (toks_[k].kind == TokKind::Name || toks_[k].kind == TokKind::Keyword)) {
                Decl d;
                d.kind = DK::EnumCase;
                d.name = std::string(toks_[k].text);
                d.container = cls;
                d.qualified = cls + "::" + d.name;
                d.doc = doc;
                d.parent = parent;
                d.depth = depth;
                const size_t end = SkipStatement(k);
                d.signature = Slice(j, end > 0 && Op(end - 1, ";") ? end - 2 : k);
                Add(std::move(d), k, decl_start, k);
                return end;
            }
            return SkipStatement(j);
        }
        if (Kw(j, "const")) {
            size_t k = Next(j);
            std::string type;
            // const [type] NAME = value, NAME2 = value;
            size_t n2 = Next(k);
            if (k < close && !Op(n2, "=") && (toks_[k].kind == TokKind::Name || toks_[k].kind == TokKind::Keyword)) {
                type = std::string(toks_[k].text);
                k = n2;
            }
            while (k < close) {
                if (toks_[k].kind == TokKind::Name || toks_[k].kind == TokKind::Keyword) {
                    Decl d;
                    d.kind = DK::ClassConst;
                    d.name = std::string(toks_[k].text);
                    d.container = cls;
                    d.qualified = cls + "::" + d.name;
                    d.type = type;
                    d.doc = doc;
                    d.parent = parent;
                    d.depth = depth;
                    d.is_static = true;
                    if (mods.find("private") != std::string::npos) d.visibility = "private";
                    else if (mods.find("protected") != std::string::npos) d.visibility = "protected";
                    // value: up to , or ; at depth 0
                    size_t v = Next(k);
                    size_t last = k;
                    while (v < close && !Op(v, ",") && !Op(v, ";")) {
                        if (Op(v, "(") || Op(v, "[")) {
                            last = SkipGroup(v) - 1;
                            v = Next(last);
                            continue;
                        }
                        last = v;
                        v = Next(v);
                    }
                    d.signature = "const " + (type.empty() ? "" : type + " ") + Slice(k, last);
                    if (d.signature.size() > 160) d.signature = d.signature.substr(0, 157) + "...";
                    Add(std::move(d), k, decl_start, last);
                    k = v;
                }
                if (Op(k, ";")) return k + 1;
                k = Next(k);
            }
            return close;
        }
        // A property: [type] $a [= x], $b;
        size_t k = j;
        std::string type;
        while (k < close && toks_[k].kind != TokKind::Variable && !Op(k, ";") && !Op(k, "{") && !Op(k, "}")) {
            type += std::string(toks_[k].text);
            k = Next(k);
        }
        if (k < close && toks_[k].kind == TokKind::Variable) {
            while (k < close) {
                if (toks_[k].kind == TokKind::Variable) {
                    Decl d;
                    d.kind = DK::Property;
                    d.name = std::string(toks_[k].text.substr(1));
                    d.container = cls;
                    d.qualified = cls + "::$" + d.name;
                    d.type = type;
                    d.doc = doc;
                    d.parent = parent;
                    d.depth = depth;
                    d.is_static = mods.find("static") != std::string::npos;
                    if (mods.find("private") != std::string::npos) d.visibility = "private";
                    else if (mods.find("protected") != std::string::npos) d.visibility = "protected";
                    size_t v = Next(k);
                    size_t last = k;
                    while (v < close && !Op(v, ",") && !Op(v, ";")) {
                        if (Op(v, "(") || Op(v, "[")) {
                            last = SkipGroup(v) - 1;
                            v = Next(last);
                            continue;
                        }
                        last = v;
                        v = Next(v);
                    }
                    d.signature = Collapse((mods.empty() ? "" : mods + " ") + (type.empty() ? "" : type + " ")) + Slice(k, last);
                    if (d.signature.size() > 160) d.signature = d.signature.substr(0, 157) + "...";
                    Add(std::move(d), k, decl_start, last);
                    k = v;
                }
                if (Op(k, ";")) return k + 1;
                if (k >= close) break;
                k = Next(k);
            }
            return close;
        }
        const size_t e = SkipStatement(j);
        return e > i ? e : i + 1;
    }

    // One statement at the namespace/file level at i; `close` the enclosing } (or -1).
    size_t Statement(size_t i, int close_unused, const std::string &unused, int depth) {
        (void)close_unused;
        (void)unused;
        if (i >= toks_.size()) return i;
        if (!Sig(i)) return i + 1;
        const Token &t = toks_[i];
        if (t.kind == TokKind::Operator && t.text == "}") {
            if (ns_brace_depth_ >= 0) {
                // end of a braced namespace
                ns_brace_depth_ = -1;
                Region &r = out_->regions[static_cast<size_t>(region_)];
                r.end_line = t.line;
                Region top;
                top.start_line = t.line + 1;
                out_->regions.push_back(top);
                region_ = static_cast<int>(out_->regions.size() - 1);
            }
            return i + 1;
        }
        if (t.kind == TokKind::Keyword) {
            const std::string k = Lower(t.text);
            if (k == "namespace") {
                size_t j = Next(i);
                if (j < toks_.size() && toks_[j].kind == TokKind::Operator && toks_[j].text == "\\") {
                    return SkipStatement(i);  // namespace\foo() expression
                }
                std::string name;
                size_t name_tok = j;
                if (j < toks_.size() && toks_[j].kind == TokKind::Name) {
                    name = StripLeadingSlash(std::string(toks_[j].text));
                    j = Next(j);
                }
                Region &cur = out_->regions[static_cast<size_t>(region_)];
                cur.end_line = t.line - 1;
                Region r;
                r.start_line = t.line;
                r.ns = name;
                out_->regions.push_back(r);
                region_ = static_cast<int>(out_->regions.size() - 1);
                if (!name.empty()) {
                    Decl d;
                    d.kind = DK::Namespace;
                    d.name = LastSegment(name);
                    d.qualified = name;
                    d.container = name.find('\\') == std::string::npos ? "" : name.substr(0, name.rfind('\\'));
                    d.signature = "namespace " + name;
                    d.doc = DocBefore(i);
                    size_t end_tok = name_tok;
                    if (Op(j, "{")) {
                        const size_t e = SkipGroup(j);
                        end_tok = e - 1;
                    }
                    if (end_tok >= toks_.size()) end_tok = toks_.size() - 1;
                    Add(std::move(d), name_tok, i, end_tok);
                }
                if (Op(j, "{")) {
                    ns_brace_depth_ = 1;
                    return j + 1;
                }
                return Op(j, ";") ? j + 1 : j;
            }
            if (k == "use") return UseStatement(i);
            const std::string doc = DocBefore(i);
            size_t j = i;
            size_t start = i;
            while (j < toks_.size() && toks_[j].kind == TokKind::Keyword &&
                   (IEquals(toks_[j].text, "abstract") || IEquals(toks_[j].text, "final") ||
                    IEquals(toks_[j].text, "readonly"))) {
                j = Next(j);
            }
            if (Kw(j, "class") || Kw(j, "interface") || Kw(j, "trait") || Kw(j, "enum")) {
                return ClassLike(j, start, depth, doc);
            }
            if (Kw(j, "function")) return Function(j, start, "", -1, Ns(), depth, DK::Function, doc);
            if (k == "const") {
                size_t m = Next(i);
                while (m < toks_.size() && !Op(m, ";")) {
                    if (toks_[m].kind == TokKind::Name || toks_[m].kind == TokKind::Keyword) {
                        Decl d;
                        d.kind = DK::Const;
                        d.name = std::string(toks_[m].text);
                        d.container = Ns();
                        d.qualified = d.container.empty() ? d.name : d.container + "\\" + d.name;
                        d.doc = doc;
                        size_t v = Next(m), last = m;
                        while (v < toks_.size() && !Op(v, ",") && !Op(v, ";")) {
                            if (Op(v, "(") || Op(v, "[")) {
                                last = SkipGroup(v) - 1;
                                v = Next(last);
                                continue;
                            }
                            last = v;
                            v = Next(v);
                        }
                        d.signature = "const " + Slice(m, last);
                        Add(std::move(d), m, i, last);
                        m = v;
                        if (Op(m, ";")) break;
                    }
                    m = Next(m);
                }
                return m < toks_.size() ? m + 1 : m;
            }
        }
        // `enum` is a soft keyword (the lexer gives a Name): enum E [: type] {
        if (t.kind == TokKind::Name && IEquals(t.text, "enum")) {
            const size_t j = Next(i);
            if (j < toks_.size() && toks_[j].kind == TokKind::Name) {
                const size_t k = Next(j);
                if (Op(k, "{") || Op(k, ":") || Kw(k, "implements")) return ClassLike(i, i, depth, DocBefore(i));
            }
        }
        // `#[...]` attributes before a declaration
        if (t.kind == TokKind::Operator && t.text == "#[") return SkipGroup(i);
        // define('NAME', value);
        if (t.kind == TokKind::Name && IEquals(t.text, "define") && Op(Next(i), "(")) {
            const size_t p = Next(i);
            const size_t s = Next(p);
            const size_t end = SkipGroup(p);
            if (s < toks_.size() && toks_[s].kind == TokKind::String && toks_[s].text.size() >= 2) {
                Decl d;
                d.kind = DK::Const;
                d.name = std::string(toks_[s].text.substr(1, toks_[s].text.size() - 2));
                d.container = "";
                d.qualified = d.name;
                d.doc = DocBefore(i);
                d.signature = Slice(i, end - 1);
                if (d.signature.size() > 160) d.signature = d.signature.substr(0, 157) + "...";
                Add(std::move(d), s, i, end - 1);
            }
            return SkipStatement(i);
        }
        const size_t e = SkipStatement(i);
        return e > i ? e : i + 1;
    }
};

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
    std::string text;
    size_t n = 0;
    for (const auto &l : lines) n += l.size() + 1;
    text.reserve(n);
    for (size_t i = 0; i < lines.size(); i++) {
        text += lines[i];
        if (i + 1 < lines.size()) text += '\n';
    }
    return text;
}

std::shared_ptr<FileDecls> ExtractDecls(const std::string &path, const std::string &text, const std::vector<Token> &toks) {
    auto fd = std::make_shared<FileDecls>();
    fd->path = path;
    Extractor(text, toks, fd.get()).Run();
    fd->BuildMaps();
    return fd;
}

TSParser *Parser() {
    static TSParser *parser = [] {
        TSParser *p = ts_parser_new();
        ts_parser_set_language(p, tree_sitter_php());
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
    const std::vector<Token> toks = phpfmt::Lex(text);
    return ExtractDecls(path, text, toks);
}

bool IsPhpFile(const fs::path &p) {
    const std::string e = p.extension().string();
    return e == ".php" || e == ".phpt" || e == ".inc" || e == ".php8" || e == ".phtml";
}

// The .php files under `dir`. Symlinked directories (a nix `result`, a venv's lib64), build output
// (build/, target/, a CMake build tree), node_modules and hidden directories are not entered, and the
// walk stops after `budget` entries or two seconds, so a workspace on a slow disk still opens quickly.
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
            if (IsPhpFile(e.path()) && e.is_regular_file(ec)) out->push_back(e.path().string());
            continue;
        }
        if (e.is_directory(ec)) {
            if (name == "build" || name == "target" || name == "node_modules" || name == "venv" || name == "_deps" ||
                name == "__pycache__" || name == "CMakeFiles" || name == "result" || name == "dist-newstyle" ||
                name == "_build" || name == "zig-out" || name == "zig-cache" || name == "bin" || name == "obj") {
                continue;
            }
            ScanDir(e.path(), out, depth + 1, budget);
        } else if (IsPhpFile(e.path())) {
            out->push_back(e.path().string());
        }
    }
}

// An absolute, normalized path; symlinks are kept, so a definition opens the file under the
// name the editor knows the workspace by.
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

// --- PHPDoc to Markdown -------------------------------------------------------------------

struct DocTag {
    std::string tag;   // param, return, throws, var, see, deprecated, ...
    std::string type;
    std::string name;  // $x for @param / @var
    std::string text;
};

struct ParsedDoc {
    std::string description;
    std::vector<DocTag> tags;
};

// The comment's lines without /** */ and leading `*`.
std::vector<std::string> DocLines(const std::string &doc) {
    std::vector<std::string> out;
    std::string s = doc;
    if (StartsWith(s, "/**")) s = s.substr(3);
    if (s.size() >= 2 && s.compare(s.size() - 2, 2, "*/") == 0) s = s.substr(0, s.size() - 2);
    std::istringstream in(s);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        size_t k = 0;
        while (k < line.size() && (line[k] == ' ' || line[k] == '\t')) k++;
        if (k < line.size() && line[k] == '*') {
            k++;
            if (k < line.size() && line[k] == ' ') k++;
            line = line.substr(k);
        } else {
            line = line.substr(k);
        }
        while (!line.empty() && (line.back() == ' ' || line.back() == '\t')) line.pop_back();
        out.push_back(line);
    }
    while (!out.empty() && out.front().empty()) out.erase(out.begin());
    while (!out.empty() && out.back().empty()) out.pop_back();
    return out;
}

// A PHPDoc type at the start of `s` (balanced <> () {}), returning it and leaving the rest in *rest.
std::string TakeType(const std::string &s, std::string *rest) {
    size_t i = 0;
    int d = 0;
    while (i < s.size()) {
        const char c = s[i];
        if (c == '<' || c == '(' || c == '{' || c == '[') d++;
        else if (c == '>' || c == ')' || c == '}' || c == ']') d--;
        else if ((c == ' ' || c == '\t') && d <= 0) break;
        i++;
    }
    std::string type = s.substr(0, i);  // s may alias *rest
    *rest = Trim(s.substr(i));
    return type;
}

ParsedDoc ParseDoc(const std::string &doc) {
    ParsedDoc p;
    if (doc.empty()) return p;
    const std::vector<std::string> lines = DocLines(doc);
    bool in_tags = false;
    bool in_fence = false;
    for (const std::string &l : lines) {
        const std::string t = Trim(l);
        if (StartsWith(t, "```")) in_fence = !in_fence;
        if (!in_fence && StartsWith(t, "@") && t.size() > 1 && std::isalpha(static_cast<unsigned char>(t[1]))) {
            in_tags = true;
            DocTag tag;
            size_t sp = t.find_first_of(" \t");
            tag.tag = t.substr(1, sp == std::string::npos ? std::string::npos : sp - 1);
            std::string rest = sp == std::string::npos ? "" : Trim(t.substr(sp));
            const std::string tg = Lower(tag.tag);
            if (tg == "param" || tg == "var" || tg == "property" || tg == "property-read" || tg == "phpstan-param" ||
                tg == "psalm-param") {
                if (!rest.empty() && rest[0] != '$') tag.type = TakeType(rest, &rest);
                if (!rest.empty() && (rest[0] == '$' || StartsWith(rest, "...$") || StartsWith(rest, "&$"))) {
                    size_t e = rest.find_first_of(" \t");
                    tag.name = rest.substr(0, e);
                    rest = e == std::string::npos ? "" : Trim(rest.substr(e));
                    while (!tag.name.empty() && tag.name[0] != '$') tag.name.erase(0, 1);
                }
                tag.text = rest;
            } else if (tg == "return" || tg == "throws" || tg == "phpstan-return" || tg == "psalm-return") {
                tag.type = TakeType(rest, &rest);
                tag.text = rest;
            } else {
                tag.text = rest;
            }
            p.tags.push_back(tag);
            continue;
        }
        if (in_tags && !p.tags.empty()) {
            if (!t.empty()) p.tags.back().text += (p.tags.back().text.empty() ? "" : " ") + t;
            continue;
        }
        p.description += l + "\n";
    }
    while (!p.description.empty() && (p.description.back() == '\n' || p.description.back() == ' ')) {
        p.description.pop_back();
    }
    return p;
}

std::string FirstSentence(const std::string &doc) {
    const ParsedDoc p = ParseDoc(doc);
    std::string s;
    for (char c : p.description) {
        if (c == '\n') {
            if (!s.empty() && s.back() == ' ') break;  // paragraph end
            s += ' ';
            continue;
        }
        s += c;
    }
    s = Trim(s);
    for (size_t i = 0; i + 1 < s.size(); i++) {
        if (s[i] == '.' && s[i + 1] == ' ') return s.substr(0, i + 1);
    }
    if (s.size() > 200) s = s.substr(0, 197) + "...";
    return s;
}

const DocTag *FindTag(const ParsedDoc &p, const char *tag, const std::string &name = "") {
    for (const DocTag &t : p.tags) {
        if (!IEquals(t.tag, tag)) continue;
        if (!name.empty() && t.name != name) continue;
        return &t;
    }
    return nullptr;
}

std::string RenderDoc(const std::string &doc) {
    const ParsedDoc p = ParseDoc(doc);
    std::string out = p.description;
    std::string params, returns, throws_, see, other;
    for (const DocTag &t : p.tags) {
        const std::string tg = Lower(t.tag);
        if (tg == "param") {
            params += "\n- `" + (t.name.empty() ? std::string("?") : t.name) + "`" +
                      (t.type.empty() ? "" : " `" + t.type + "`") + (t.text.empty() ? "" : " -- " + t.text);
        } else if (tg == "return") {
            returns += "\n**Returns** `" + t.type + "`" + (t.text.empty() ? "" : " -- " + t.text) + "\n";
        } else if (tg == "throws") {
            throws_ += "\n- `" + t.type + "`" + (t.text.empty() ? "" : " -- " + t.text);
        } else if (tg == "see") {
            see += (see.empty() ? "" : ", ") + std::string("`") + t.text + "`";
        } else if (tg == "deprecated") {
            other += "\n**Deprecated**" + (t.text.empty() ? std::string() : ": " + t.text) + "\n";
        } else if (tg == "internal") {
            other += "\n*Internal.*\n";
        } else if (tg == "var") {
            other += "\n**Type** `" + t.type + "`" + (t.text.empty() ? "" : " -- " + t.text) + "\n";
        } else if (tg == "template" || tg == "since" || tg == "example" || tg == "link" || tg == "author") {
            other += "\n*@" + t.tag + "* " + t.text + "\n";
        }
    }
    if (!params.empty()) out += "\n\n**Parameters**\n" + params;
    if (!returns.empty()) out += "\n" + returns;
    if (!throws_.empty()) out += "\n**Throws**\n" + throws_;
    if (!other.empty()) out += "\n" + other;
    if (!see.empty()) out += "\n\n**See** " + see;
    // tidy: at most one blank line in a row
    std::string tidy;
    int nl = 0;
    for (char c : out) {
        if (c == '\n') {
            if (++nl > 2) continue;
        } else {
            nl = 0;
        }
        tidy += c;
    }
    return Trim(tidy);
}

}  // namespace

// --- The document -----------------------------------------------------------------------------

class PhpLspDocument {
public:
    std::vector<std::string> lines;
    std::string text;
    std::string path;
    std::string real;
    std::vector<Token> toks;
    std::vector<size_t> line_first_tok;  // first token index at or after each line
    TSTree *tree = nullptr;
    std::shared_ptr<FileDecls> decls;

    PhpLspDocument() = default;
    PhpLspDocument(const PhpLspDocument &) = delete;
    PhpLspDocument &operator=(const PhpLspDocument &) = delete;
    ~PhpLspDocument() {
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
    const Region &region() const { return file->regions[static_cast<size_t>(d().region)]; }
    bool operator==(const Ref &o) const { return file == o.file && index == o.index; }
};

// The searchable files: the document first, then every indexed file but the document's own.
std::vector<const FileDecls *> Files(const PhpLspDocument &doc) {
    std::vector<const FileDecls *> out;
    out.push_back(doc.decls.get());
    for (const auto &kv : IndexFiles()) {
        if (!doc.real.empty() && kv.second->real == doc.real) continue;
        out.push_back(kv.second.get());
    }
    return out;
}

std::vector<Ref> Lookup(const std::vector<const FileDecls *> &files, bool by_container, const std::string &key_in) {
    std::vector<Ref> out;
    const std::string key = Lower(key_in);
    for (const FileDecls *f : files) {
        const auto &map = by_container ? f->by_container : f->by_name;
        auto range = map.equal_range(key);
        std::vector<int> idx;
        for (auto it = range.first; it != range.second; ++it) idx.push_back(it->second);
        std::sort(idx.begin(), idx.end());
        for (int i : idx) out.push_back({f, i});
    }
    return out;
}

std::vector<Ref> Named(const PhpLspDocument &doc, const std::string &name) { return Lookup(Files(doc), false, name); }

bool EndsWithParts(const std::string &qualified, const std::string &name) {
    if (name.empty() || qualified.size() < name.size()) return false;
    if (!IEquals(std::string_view(qualified).substr(qualified.size() - name.size()), name)) return false;
    if (qualified.size() == name.size()) return true;
    const char c = qualified[qualified.size() - name.size() - 1];
    return c == '\\' || c == ':';
}

// The class (interface, trait, enum) with fully qualified name `fqn`; else one with its simple name.
Ref ClassNamed(const PhpLspDocument &doc, const std::string &fqn_in) {
    const std::string fqn = StripLeadingSlash(fqn_in);
    if (fqn.empty()) return {};
    const std::string simple = LastSegment(fqn);
    Ref fallback;
    for (const Ref &r : Named(doc, simple)) {
        if (!IsTypeKind(r.d().kind)) continue;
        if (IEquals(r.d().qualified, fqn)) return r;
        if (!fallback.ok()) fallback = r;
    }
    return fallback;
}

// The first class-like component of a type (`?T`, `T|null`, `static`, `list<T>` is not one).
// `self_cls` stands for self/static/$this.
std::string ClassOfType(const std::string &type_in, const Region &r, const std::string &self_cls,
                        bool *is_list = nullptr) {
    std::string type = Trim(type_in);
    if (is_list) *is_list = false;
    if (type.empty()) return std::string();
    // split top-level | and &
    std::vector<std::string> parts;
    int d = 0;
    std::string cur;
    for (char c : type) {
        if (c == '<' || c == '(' || c == '{') d++;
        if (c == '>' || c == ')' || c == '}') d--;
        if ((c == '|' || c == '&') && d == 0) {
            parts.push_back(cur);
            cur.clear();
            continue;
        }
        cur += c;
    }
    parts.push_back(cur);
    for (std::string p : parts) {
        p = Trim(p);
        while (!p.empty() && (p[0] == '?' || p[0] == '(')) p.erase(0, 1);
        while (!p.empty() && p.back() == ')') p.pop_back();
        bool list = false;
        if (p.size() > 2 && p.compare(p.size() - 2, 2, "[]") == 0) {
            p = p.substr(0, p.size() - 2);
            list = true;
        }
        const size_t lt = p.find('<');
        if (lt != std::string::npos) {
            const std::string head = Lower(p.substr(0, lt));
            std::string inner = p.substr(lt + 1);
            if (!inner.empty() && inner.back() == '>') inner.pop_back();
            if (head == "list" || head == "array" || head == "iterable" || head == "non-empty-list" ||
                head == "non-empty-array" || head == "\\traversable" || head == "traversable" || head == "generator" ||
                head == "\\generator") {
                // the value type: the last top-level comma part
                int dd = 0;
                size_t cut = 0;
                for (size_t k = 0; k < inner.size(); k++) {
                    if (inner[k] == '<') dd++;
                    if (inner[k] == '>') dd--;
                    if (inner[k] == ',' && dd == 0) cut = k + 1;
                }
                const std::string value = Trim(inner.substr(cut));
                if (is_list) {
                    const std::string c = ClassOfType(value, r, self_cls);
                    if (!c.empty()) {
                        *is_list = true;
                        return c;
                    }
                }
                continue;
            }
            p = p.substr(0, lt);
        }
        const std::string lp = Lower(p);
        if (lp.empty() || lp == "null" || lp == "false" || lp == "true") continue;
        if (lp == "self" || lp == "static" || lp == "$this") {
            if (self_cls.empty()) continue;
            if (list && !is_list) continue;
            if (is_list) *is_list = list;
            return self_cls;
        }
        if (ScalarTypes().count(lp)) continue;
        if (list && !is_list) continue;
        if (is_list) *is_list = list;
        return ResolveClassName(r, p);
    }
    return std::string();
}

// Members of a class, its parents, interfaces and traits.
void CollectMembers(const PhpLspDocument &doc, const Ref &cls, int depth, std::set<std::string> *seen,
                    std::vector<Ref> *out) {
    if (!cls.ok() || depth > 8) return;
    if (!seen->insert(Lower(cls.d().qualified)).second) return;
    // The class may be split over files only in odd setups; the members come from its container key.
    for (const Ref &m : Lookup(Files(doc), true, cls.d().qualified)) out->push_back(m);
    for (const std::string &b : cls.d().bases) {
        const Ref base = ClassNamed(doc, b);
        CollectMembers(doc, base, depth + 1, seen, out);
    }
}

std::vector<Ref> MembersOf(const PhpLspDocument &doc, const Ref &cls) {
    std::vector<Ref> out;
    std::set<std::string> seen;
    CollectMembers(doc, cls, 0, &seen, &out);
    return out;
}

std::vector<Ref> MembersNamed(const PhpLspDocument &doc, const Ref &cls, const std::string &name, bool property) {
    std::vector<Ref> out;
    for (const Ref &m : MembersOf(doc, cls)) {
        const Decl &d = m.d();
        if (property) {
            if (d.kind == DK::Property && d.name == name) out.push_back(m);
        } else if (d.kind == DK::Method) {
            if (IEquals(d.name, name)) out.push_back(m);
        } else if (d.name == name) {
            out.push_back(m);
        }
    }
    return out;
}

// The innermost declaration (of the wanted kinds) of the document whose range holds `line`.
Ref Enclosing(const PhpLspDocument &doc, int line, bool (*want)(DK)) {
    Ref best;
    const FileDecls *f = doc.decls.get();
    for (size_t i = 0; i < f->decls.size(); i++) {
        const Decl &d = f->decls[i];
        if (line < d.range.line || line > d.range.end_line) continue;
        if (want && !want(d.kind)) continue;
        if (!best.ok() || d.range.line >= best.d().range.line) best = {f, static_cast<int>(i)};
    }
    return best;
}

bool IsFunctionKind(DK k) { return k == DK::Function || k == DK::Method; }

// --- Tokens around the cursor --------------------------------------------------------------

bool SigTok(const Token &t) {
    return t.kind != TokKind::Newline && t.kind != TokKind::Comment && t.kind != TokKind::DocComment &&
           t.kind != TokKind::InlineHtml && t.kind != TokKind::OpenTag && t.kind != TokKind::CloseTag;
}
bool IsOpTok(const Token &t, const char *op) { return t.kind == TokKind::Operator && t.text == op; }

int PrevSig(const PhpLspDocument &doc, int i) {
    for (int j = i - 1; j >= 0; j--) {
        if (SigTok(doc.toks[static_cast<size_t>(j)])) return j;
    }
    return -1;
}
int NextSig(const PhpLspDocument &doc, int i) {
    for (size_t j = static_cast<size_t>(i) + 1; j < doc.toks.size(); j++) {
        if (SigTok(doc.toks[j])) return static_cast<int>(j);
    }
    return -1;
}

// The index of the token holding (line, col), or the last token ending at or before it (-1 if none).
int TokenAt(const PhpLspDocument &doc, int line, int col, bool *inside) {
    *inside = false;
    if (line < 0 || static_cast<size_t>(line) >= doc.line_first_tok.size()) return -1;
    size_t i = doc.line_first_tok[static_cast<size_t>(line)];
    // A multi-line token starting on an earlier line may hold the position.
    int best = -1;
    if (i > 0) {
        const Token &p = doc.toks[i - 1];
        if (p.end_line >= line) {
            best = static_cast<int>(i - 1);
            *inside = true;
        }
    }
    for (; i < doc.toks.size() && doc.toks[i].line == line; i++) {
        const Token &t = doc.toks[i];
        if (t.kind == TokKind::Newline) break;
        if (t.col > col) break;
        best = static_cast<int>(i);
        *inside = col < t.col + static_cast<int>(t.text.size()) || (t.end_line > t.line);
        if (col == t.col + static_cast<int>(t.text.size())) *inside = false;
    }
    if (best < 0 && i > 0) best = static_cast<int>(i) - 1;
    return best;
}

// The matching ( or [ for the closer at i, walking back.
int MatchOpen(const PhpLspDocument &doc, int close) {
    int d = 0;
    for (int j = close; j >= 0; j--) {
        const Token &t = doc.toks[static_cast<size_t>(j)];
        if (t.kind != TokKind::Operator) continue;
        if (t.text == ")" || t.text == "]" || t.text == "}") d++;
        else if (t.text == "(" || t.text == "[" || t.text == "{" || t.text == "#[") {
            if (--d == 0) return j;
        }
    }
    return -1;
}

int MatchClose(const PhpLspDocument &doc, int open) {
    int d = 0;
    for (size_t j = static_cast<size_t>(open); j < doc.toks.size(); j++) {
        const Token &t = doc.toks[j];
        if (t.kind != TokKind::Operator) continue;
        if (t.text == "(" || t.text == "[" || t.text == "{" || t.text == "#[") d++;
        else if (t.text == ")" || t.text == "]" || t.text == "}") {
            if (--d == 0) return static_cast<int>(j);
        }
    }
    return -1;
}

// --- Types of expressions ------------------------------------------------------------------------

struct Ty {
    std::string cls;  // FQN of a class, or ""
    bool list = false;  // an array/list of cls
    bool ok() const { return !cls.empty(); }
};

struct Ctx {
    const PhpLspDocument &doc;
    const Region &region;
    std::string self_cls;  // the enclosing class's FQN
};

Ty TypeOfMemberDecl(const PhpLspDocument &doc, const Ref &m) {
    const Decl &d = m.d();
    const Region &r = m.region();
    const std::string self = d.container;
    std::string type = d.type;
    const ParsedDoc pd = ParseDoc(d.doc);
    if (d.kind == DK::Method || d.kind == DK::Function) {
        const DocTag *ret = FindTag(pd, "return");
        bool list = false;
        std::string c = ClassOfType(type, r, IsMemberKind(d.kind) ? self : std::string(), &list);
        if (ret) {
            bool dl = false;
            const std::string dc = ClassOfType(ret->type, r, IsMemberKind(d.kind) ? self : std::string(), &dl);
            if (!dc.empty() && (c.empty() || dl)) return {dc, dl};
        }
        return {c, list};
    }
    if (d.kind == DK::Property) {
        const DocTag *var = FindTag(pd, "var");
        bool list = false;
        std::string c = ClassOfType(type, r, self, &list);
        if (var) {
            bool dl = false;
            const std::string dc = ClassOfType(var->type, r, self, &dl);
            if (!dc.empty() && (c.empty() || dl)) return {dc, dl};
        }
        return {c, list};
    }
    if (d.kind == DK::EnumCase) return {d.container, false};
    if (d.kind == DK::ClassConst) {
        return {ClassOfType(type, r, self), false};
    }
    (void)doc;
    return {};
}

Ty TypeOfVariable(const Ctx &c, int at, const std::string &var, int depth);

// The type of the expression chain starting at token `s` and ending at token `e` (inclusive).
Ty TypeOfRange(const Ctx &c, int s, int e, int depth) {
    if (depth > 12 || s < 0 || e < s) return {};
    const PhpLspDocument &doc = c.doc;
    auto T = [&](int i) -> const Token & { return doc.toks[static_cast<size_t>(i)]; };
    int i = s;
    while (i <= e && !SigTok(T(i))) i++;
    if (i > e) return {};
    Ty cur;
    // The head.
    if (IsOpTok(T(i), "(")) {
        const int close = MatchClose(doc, i);
        if (close < 0 || close > e) return {};
        cur = TypeOfRange(c, i + 1, close - 1, depth + 1);
        i = NextSig(doc, close);
    } else if (T(i).kind == TokKind::Keyword && IEquals(T(i).text, "new")) {
        const int n = NextSig(doc, i);
        if (n < 0 || n > e) return {};
        if (T(n).kind == TokKind::Name) {
            const std::string lw = Lower(T(n).text);
            cur.cls = lw == "self" || lw == "static" ? c.self_cls : ResolveClassName(c.region, std::string(T(n).text));
        } else if (T(n).kind == TokKind::Keyword && IEquals(T(n).text, "static")) {
            cur.cls = c.self_cls;
        }
        i = NextSig(doc, n);
        if (i >= 0 && i <= e && IsOpTok(T(i), "(")) {
            const int close = MatchClose(doc, i);
            i = close < 0 ? -1 : NextSig(doc, close);
        }
        // `new X(...)->m()` needs parentheses before PHP 8.4; both work here.
    } else if (T(i).kind == TokKind::Keyword && IEquals(T(i).text, "clone")) {
        return TypeOfRange(c, NextSig(doc, i), e, depth + 1);
    } else if (T(i).kind == TokKind::Variable) {
        if (T(i).text == "$this") {
            cur.cls = c.self_cls;
        } else {
            cur = TypeOfVariable(c, i, std::string(T(i).text), depth + 1);
        }
        i = NextSig(doc, i);
    } else if (T(i).kind == TokKind::Name || (T(i).kind == TokKind::Keyword && (IEquals(T(i).text, "static")))) {
        const std::string name(T(i).text);
        const int n = NextSig(doc, i);
        if (n >= 0 && n <= e && IsOpTok(T(n), "::")) {
            const std::string lw = Lower(name);
            if (lw == "self" || lw == "static") cur.cls = c.self_cls;
            else if (lw == "parent") {
                const Ref self = ClassNamed(doc, c.self_cls);
                if (self.ok() && !self.d().bases.empty()) cur.cls = self.d().bases.front();
            } else {
                cur.cls = ResolveClassName(c.region, name);
            }
            // The static access is handled by the loop (cur is the class itself; `::` marks static).
            i = n;
            Ty cls = cur;
            // static member
            const int m = NextSig(doc, i);
            if (m < 0 || m > e) return {};
            const Ref ref = ClassNamed(doc, cls.cls);
            if (T(m).kind == TokKind::Name || T(m).kind == TokKind::Keyword) {
                const std::string mname(T(m).text);
                const int after = NextSig(doc, m);
                if (IEquals(mname, "class")) return {};
                const bool call = after >= 0 && after <= e && IsOpTok(T(after), "(");
                std::vector<Ref> ms = MembersNamed(doc, ref, mname, false);
                cur = ms.empty() ? Ty{} : TypeOfMemberDecl(doc, ms.front());
                if (call) {
                    const int close = MatchClose(doc, after);
                    i = close < 0 ? -1 : NextSig(doc, close);
                } else {
                    i = after;
                }
            } else if (T(m).kind == TokKind::Variable) {
                std::vector<Ref> ms = MembersNamed(doc, ref, std::string(T(m).text.substr(1)), true);
                cur = ms.empty() ? Ty{} : TypeOfMemberDecl(doc, ms.front());
                i = NextSig(doc, m);
            } else {
                return {};
            }
        } else if (n >= 0 && n <= e && IsOpTok(T(n), "(")) {
            // a function call
            std::string fq = name;
            const auto fu = c.region.func_uses.find(Lower(name));
            if (fu != c.region.func_uses.end()) fq = fu->second;
            Ref best;
            for (const Ref &r : Named(doc, LastSegment(fq))) {
                if (r.d().kind != DK::Function) continue;
                if (!best.ok() || EndsWithParts(r.d().qualified, StripLeadingSlash(fq))) best = r;
            }
            if (best.ok()) cur = TypeOfMemberDecl(doc, best);
            const int close = MatchClose(doc, n);
            i = close < 0 ? -1 : NextSig(doc, close);
        } else {
            return {};
        }
    } else {
        return {};
    }
    // The chain.
    while (i >= 0 && i <= e) {
        if (IsOpTok(T(i), "[")) {
            const int close = MatchClose(doc, i);
            if (close < 0) return {};
            if (cur.list) cur.list = false;
            else cur = {};
            i = NextSig(doc, close);
            continue;
        }
        const bool arrow = IsOpTok(T(i), "->") || IsOpTok(T(i), "?->");
        const bool colons = IsOpTok(T(i), "::");
        if (!arrow && !colons) break;
        const int m = NextSig(doc, i);
        if (m < 0 || m > e || !cur.ok() || cur.list) return {};
        const Ref ref = ClassNamed(doc, cur.cls);
        if (!ref.ok()) return {};
        const int after = NextSig(doc, m);
        const bool call = after >= 0 && after <= e && IsOpTok(T(after), "(");
        std::vector<Ref> ms;
        if (T(m).kind == TokKind::Variable && colons) {
            ms = MembersNamed(doc, ref, std::string(T(m).text.substr(1)), true);
        } else if (T(m).kind == TokKind::Name || T(m).kind == TokKind::Keyword) {
            ms = MembersNamed(doc, ref, std::string(T(m).text), arrow && !call);
            if (ms.empty() && arrow && !call) ms = MembersNamed(doc, ref, std::string(T(m).text), false);
        }
        if (ms.empty()) return {};
        // a method found when looking for a property: only when called
        cur = TypeOfMemberDecl(doc, ms.front());
        if (call) {
            const int close = MatchClose(doc, after);
            i = close < 0 ? -1 : NextSig(doc, close);
        } else {
            i = after;
        }
    }
    return cur;
}

// Where variable scopes start: the enclosing function's body (or the file).
int ScopeStart(const Ctx &c, int at) {
    const PhpLspDocument &doc = c.doc;
    if (at < 0) return 0;
    const int line = doc.toks[static_cast<size_t>(at)].line;
    const Ref fn = Enclosing(doc, line, IsFunctionKind);
    if (!fn.ok()) return 0;
    const int l = fn.d().range.line;
    if (l < 0 || static_cast<size_t>(l) >= doc.line_first_tok.size()) return 0;
    return static_cast<int>(doc.line_first_tok[static_cast<size_t>(l)]);
}

// The end of the expression starting at s: the token before `;` / `,` / `)` at depth 0.
int ExprEnd(const PhpLspDocument &doc, int s) {
    int d = 0;
    int last = s;
    for (size_t j = static_cast<size_t>(s); j < doc.toks.size(); j++) {
        const Token &t = doc.toks[j];
        if (!SigTok(t)) continue;
        if (t.kind == TokKind::Operator) {
            const std::string_view x = t.text;
            if (x == "(" || x == "[" || x == "{") d++;
            else if (x == ")" || x == "]" || x == "}") {
                if (d == 0) break;
                d--;
            } else if (d == 0 && (x == ";" || x == "," || x == "=>" || x == "??" || x == "?" || x == ":" ||
                                  x == "||" || x == "&&" || x == "." || x == "+" || x == "-" || x == "*" ||
                                  x == "/" || x == "=")) {
                break;
            }
        } else if (d == 0 && t.kind == TokKind::Keyword && (IEquals(t.text, "as") || IEquals(t.text, "instanceof"))) {
            break;
        }
        last = static_cast<int>(j);
    }
    return last;
}

Ty TypeOfVariable(const Ctx &c, int at, const std::string &var, int depth) {
    if (depth > 12) return {};
    const PhpLspDocument &doc = c.doc;
    if (var == "$this") return {c.self_cls, false};
    auto T = [&](int i) -> const Token & { return doc.toks[static_cast<size_t>(i)]; };
    const int scope = ScopeStart(c, at);
    // Parameters of the enclosing function: its declaration.
    for (int j = at; j >= scope; j--) {
        const Token &t = T(j);
        if (t.kind == TokKind::DocComment) {
            // @var Type $var
            const ParsedDoc pd = ParseDoc(std::string(t.text));
            for (const DocTag &tag : pd.tags) {
                if (!IEquals(tag.tag, "var") || (!tag.name.empty() && tag.name != var)) continue;
                if (tag.name.empty()) {
                    // `/** @var T */ $x = ...` : the variable right after the comment
                    const int n = NextSig(doc, j);
                    if (n < 0 || T(n).text != var) continue;
                }
                bool list = false;
                const std::string cls = ClassOfType(tag.type, c.region, c.self_cls, &list);
                if (!cls.empty()) return {cls, list};
            }
            continue;
        }
        if (t.kind != TokKind::Variable || t.text != var) continue;
        const int n = NextSig(doc, j);
        const int p = PrevSig(doc, j);
        // $var = expr
        if (n >= 0 && IsOpTok(T(n), "=")) {
            const int s = NextSig(doc, n);
            if (s >= 0) {
                if (T(s).kind == TokKind::Operator && T(s).text == "&") {
                    const int s2 = NextSig(doc, s);
                    if (s2 >= 0) {
                        Ty ty = TypeOfRange(c, s2, ExprEnd(doc, s2), depth + 1);
                        if (ty.ok()) return ty;
                    }
                } else {
                    Ty ty = TypeOfRange(c, s, ExprEnd(doc, s), depth + 1);
                    if (ty.ok()) return ty;
                }
            }
            continue;
        }
        // foreach (EXPR as $var) / as $k => $var
        if (p >= 0) {
            int as_tok = -1;
            if (T(p).kind == TokKind::Keyword && IEquals(T(p).text, "as")) as_tok = p;
            else if (IsOpTok(T(p), "&")) {
                const int pp = PrevSig(doc, p);
                if (pp >= 0 && T(pp).kind == TokKind::Keyword && IEquals(T(pp).text, "as")) as_tok = pp;
            } else if (IsOpTok(T(p), "=>")) {
                const int k = PrevSig(doc, p);
                const int pk = k >= 0 ? PrevSig(doc, k) : -1;
                if (pk >= 0 && T(pk).kind == TokKind::Keyword && IEquals(T(pk).text, "as")) as_tok = pk;
            }
            if (as_tok >= 0) {
                // find `foreach (` before
                int open = -1;
                int d = 0;
                for (int k = as_tok - 1; k >= scope; k--) {
                    if (IsOpTok(T(k), ")") || IsOpTok(T(k), "]")) d++;
                    if (IsOpTok(T(k), "(") || IsOpTok(T(k), "[")) {
                        if (d == 0) {
                            open = k;
                            break;
                        }
                        d--;
                    }
                }
                if (open >= 0) {
                    const int s = NextSig(doc, open);
                    Ty ty = TypeOfRange(c, s, PrevSig(doc, as_tok), depth + 1);
                    if (ty.ok() && ty.list) return {ty.cls, false};
                }
                continue;
            }
            // a typed parameter or catch: (Type $var / , Type $var / ?Type $var / A|B $var
            int k = p;
            std::string type;
            while (k >= scope && (T(k).kind == TokKind::Name || T(k).kind == TokKind::Keyword ||
                                  IsOpTok(T(k), "?") || IsOpTok(T(k), "|") || IsOpTok(T(k), "&") ||
                                  IsOpTok(T(k), "..."))) {
                if (T(k).kind == TokKind::Keyword) {
                    const std::string kw = Lower(T(k).text);
                    if (kw == "public" || kw == "private" || kw == "protected" || kw == "readonly") {
                        k = PrevSig(doc, k);
                        break;
                    }
                }
                if (!IsOpTok(T(k), "...") && !(IsOpTok(T(k), "&") && k == p)) type = std::string(T(k).text) + type;
                k = PrevSig(doc, k);
            }
            while (k >= scope && T(k).kind == TokKind::Keyword) k = PrevSig(doc, k);
            if (!type.empty() && k >= 0 && (IsOpTok(T(k), "(") || IsOpTok(T(k), ","))) {
                const std::string cls = ClassOfType(type, c.region, c.self_cls);
                if (!cls.empty()) return {cls, false};
            }
        }
    }
    // @param of the enclosing function's doc comment.
    const int line = at >= 0 ? T(at).line : 0;
    const Ref fn = Enclosing(doc, line, IsFunctionKind);
    if (fn.ok()) {
        const ParsedDoc pd = ParseDoc(fn.d().doc);
        const DocTag *tag = FindTag(pd, "param", var);
        if (tag) {
            bool list = false;
            const std::string cls = ClassOfType(tag->type, c.region, c.self_cls, &list);
            if (!cls.empty()) return {cls, list};
        }
        for (const Param &prm : fn.d().params) {
            if (prm.name != var) continue;
            const std::string cls = ClassOfType(prm.type, c.region, c.self_cls);
            if (!cls.empty()) return {cls, prm.variadic};
        }
    }
    return {};
}

Ctx CtxAt(const PhpLspDocument &doc, int line) {
    const Region &r = doc.decls->RegionAt(line);
    const Ref cls = Enclosing(doc, line, IsTypeKind);
    return Ctx{doc, r, cls.ok() ? cls.d().qualified : std::string()};
}

// The start of the receiver chain ending at token `end` (inclusive), walking back.
int ChainStart(const PhpLspDocument &doc, int end) {
    auto T = [&](int i) -> const Token & { return doc.toks[static_cast<size_t>(i)]; };
    int i = end;
    for (;;) {
        if (i < 0) return -1;
        int head = i;
        const Token &t = T(i);
        if (IsOpTok(t, ")") || IsOpTok(t, "]")) {
            const int open = MatchOpen(doc, i);
            if (open < 0) return -1;
            const int p = PrevSig(doc, open);
            if (IsOpTok(t, ")") && (p < 0 || !(T(p).kind == TokKind::Name || T(p).kind == TokKind::Variable ||
                                                (T(p).kind == TokKind::Keyword) || IsOpTok(T(p), ")") ||
                                                IsOpTok(T(p), "]")))) {
                head = open;  // a parenthesized expression
            } else if (IsOpTok(t, "]") && (p < 0 || !(T(p).kind == TokKind::Variable || T(p).kind == TokKind::Name ||
                                                       IsOpTok(T(p), ")") || IsOpTok(T(p), "]")))) {
                return -1;
            } else {
                i = p;
                continue;
            }
        } else if (t.kind == TokKind::Variable || t.kind == TokKind::Name ||
                   (t.kind == TokKind::Keyword && IEquals(t.text, "static"))) {
            head = i;
        } else {
            return -1;
        }
        const int p = PrevSig(doc, head);
        // A variable after `->` is a dynamic property (`$o->$name`), rare next to an unfinished
        // `$a->` on the line above, so a variable starts the chain unless it is `X::$prop`.
        // Likewise a `->` ending a line before the head (chains put the arrow first on a line).
        const bool var_head = T(head).kind == TokKind::Variable;
        const bool dangling = p >= 0 && T(p).line < T(head).line;
        if (p >= 0 && !dangling &&
            (IsOpTok(T(p), "::") || (!var_head && (IsOpTok(T(p), "->") || IsOpTok(T(p), "?->"))))) {
            i = PrevSig(doc, p);
            continue;
        }
        if (p >= 0 && T(p).kind == TokKind::Keyword && IEquals(T(p).text, "new")) return p;
        return head;
    }
}

std::string DeclMarkdown(const Decl &d) {
    std::string out = "```php\n" + d.signature + "\n```";
    const std::string body = RenderDoc(d.doc);
    if (!body.empty()) out += "\n\n" + body;
    if (!d.container.empty() && IsMemberKind(d.kind)) out += "\n\n*in* `" + d.container + "`";
    return out;
}

PhpLspKind CompletionKind(const Decl &d) {
    switch (d.kind) {
    case DK::Namespace: return PhpLspKind::Module;
    case DK::Class: return PhpLspKind::Class;
    case DK::Interface: return PhpLspKind::Interface;
    case DK::Trait: return PhpLspKind::Class;
    case DK::Enum: return PhpLspKind::Enum;
    case DK::Function: return PhpLspKind::Function;
    case DK::Method: return IEquals(d.name, "__construct") ? PhpLspKind::Constructor : PhpLspKind::Method;
    case DK::Property: return PhpLspKind::Property;
    case DK::Const: return PhpLspKind::Constant;
    case DK::ClassConst: return PhpLspKind::Constant;
    case DK::EnumCase: return PhpLspKind::EnumMember;
    }
    return PhpLspKind::Text;
}

PhpLspSymbolKind SymbolKind(const Decl &d) {
    switch (d.kind) {
    case DK::Namespace: return PhpLspSymbolKind::Namespace;
    case DK::Class: return PhpLspSymbolKind::Class;
    case DK::Interface: return PhpLspSymbolKind::Interface;
    case DK::Trait: return PhpLspSymbolKind::Class;
    case DK::Enum: return PhpLspSymbolKind::Enum;
    case DK::Function: return PhpLspSymbolKind::Function;
    case DK::Method: return IEquals(d.name, "__construct") ? PhpLspSymbolKind::Constructor : PhpLspSymbolKind::Method;
    case DK::Property: return PhpLspSymbolKind::Property;
    case DK::Const: return PhpLspSymbolKind::Constant;
    case DK::ClassConst: return PhpLspSymbolKind::Constant;
    case DK::EnumCase: return PhpLspSymbolKind::EnumMember;
    }
    return PhpLspSymbolKind::Variable;
}

// What the name at a token refers to.
std::vector<Ref> ResolveTokenRefs(const PhpLspDocument &doc, int ti) {
    std::vector<Ref> out;
    if (ti < 0) return out;
    auto T = [&](int i) -> const Token & { return doc.toks[static_cast<size_t>(i)]; };
    const Token &t = T(ti);
    const Ctx c = CtxAt(doc, t.line);
    const int p = PrevSig(doc, ti);
    const int n = NextSig(doc, ti);
    const bool member_arrow = p >= 0 && (IsOpTok(T(p), "->") || IsOpTok(T(p), "?->"));
    const bool member_static = p >= 0 && IsOpTok(T(p), "::");
    if ((member_arrow || member_static) && (t.kind == TokKind::Name || t.kind == TokKind::Keyword ||
                                            (member_static && t.kind == TokKind::Variable))) {
        const int recv_end = PrevSig(doc, p);
        const int start = ChainStart(doc, recv_end);
        Ty recv;
        if (start >= 0) recv = TypeOfRange(c, start, recv_end, 0);
        if (member_static && start == recv_end && T(recv_end).kind == TokKind::Name) {
            const std::string lw = Lower(T(recv_end).text);
            if (lw == "self" || lw == "static") recv.cls = c.self_cls;
            else if (lw == "parent") {
                const Ref self = ClassNamed(doc, c.self_cls);
                if (self.ok() && !self.d().bases.empty()) recv.cls = self.d().bases.front();
            } else {
                recv.cls = ResolveClassName(c.region, std::string(T(recv_end).text));
            }
            recv.list = false;
        }
        if (!recv.ok() || recv.list) {
            // Unknown receiver: any member of that name (methods, then properties).
            const std::string name = t.kind == TokKind::Variable ? std::string(t.text.substr(1)) : std::string(t.text);
            for (const Ref &r : Named(doc, name)) {
                if (IsMemberKind(r.d().kind)) out.push_back(r);
                if (out.size() >= 8) break;
            }
            return out;
        }
        const Ref cls = ClassNamed(doc, recv.cls);
        const bool call = n >= 0 && IsOpTok(T(n), "(");
        if (t.kind == TokKind::Variable) return MembersNamed(doc, cls, std::string(t.text.substr(1)), true);
        out = MembersNamed(doc, cls, std::string(t.text), member_arrow && !call);
        if (out.empty()) out = MembersNamed(doc, cls, std::string(t.text), !(member_arrow && !call));
        return out;
    }
    if (t.kind == TokKind::Name) {
        const std::string name(t.text);
        const std::string lw = Lower(name);
        const bool call = n >= 0 && IsOpTok(T(n), "(");
        const bool after_new = p >= 0 && T(p).kind == TokKind::Keyword && IEquals(T(p).text, "new");
        if (call && !after_new) {
            // a function
            std::string fq = name;
            const auto fu = c.region.func_uses.find(lw);
            if (fu != c.region.func_uses.end()) fq = fu->second;
            const std::string want = StripLeadingSlash(fq);
            const std::string in_ns = c.region.ns.empty() ? want : c.region.ns + "\\" + want;
            for (const Ref &r : Named(doc, LastSegment(want))) {
                if (r.d().kind != DK::Function) continue;
                if (IEquals(r.d().qualified, in_ns) || IEquals(r.d().qualified, want)) out.insert(out.begin(), r);
                else out.push_back(r);
            }
            if (!out.empty()) return out;
        }
        // a class name (new X, X::, type hints, extends, use statements)
        if (lw == "self" || lw == "static") {
            const Ref r = ClassNamed(doc, c.self_cls);
            if (r.ok()) out.push_back(r);
            return out;
        }
        // In a `use` statement the name is already fully qualified.
        bool in_use = false;
        for (int k = p; k >= 0; k = PrevSig(doc, k)) {
            const Token &u = T(k);
            if (u.kind == TokKind::Keyword && IEquals(u.text, "use")) {
                in_use = true;
                break;
            }
            if (u.kind == TokKind::Operator && (u.text == ";" || u.text == "}" || u.text == "{" || u.text == "(")) {
                if (u.text == "{") continue;  // group use
                break;
            }
            if (u.line < t.line - 20) break;
        }
        const std::string fqn = in_use ? StripLeadingSlash(name) : ResolveClassName(c.region, name);
        const Ref r = ClassNamed(doc, fqn);
        if (r.ok()) {
            out.push_back(r);
            return out;
        }
        // a constant or namespace
        for (const Ref &x : Named(doc, LastSegment(name))) {
            if (x.d().kind == DK::Const || x.d().kind == DK::Namespace || x.d().kind == DK::Function) out.push_back(x);
            if (out.size() >= 8) break;
        }
        return out;
    }
    return out;
}

}  // namespace

// --- Public API ---------------------------------------------------------------------------------

std::shared_ptr<const PhpLspDocument> PhpLspAnalyze(const std::vector<std::string> &lines, const std::string &path) {
    auto doc = std::make_shared<PhpLspDocument>();
    doc->lines = lines;
    if (doc->lines.empty()) doc->lines.emplace_back();
    doc->path = path.empty() ? std::string() : Canonical(path);
    doc->real = path.empty() ? std::string() : RealPath(doc->path);
    doc->text = JoinLines(doc->lines);
    doc->toks = phpfmt::Lex(doc->text);
    doc->line_first_tok.assign(doc->lines.size() + 1, doc->toks.size());
    for (size_t i = doc->toks.size(); i-- > 0;) {
        const int l = doc->toks[i].line;
        if (l >= 0 && static_cast<size_t>(l) < doc->line_first_tok.size()) doc->line_first_tok[static_cast<size_t>(l)] = i;
    }
    for (size_t l = doc->line_first_tok.size() - 1; l-- > 0;) {
        doc->line_first_tok[l] = std::min(doc->line_first_tok[l], doc->line_first_tok[l + 1]);
    }
    doc->tree = ts_parser_parse_string(Parser(), nullptr, doc->text.data(), static_cast<uint32_t>(doc->text.size()));
    doc->decls = ExtractDecls(doc->path, doc->text, doc->toks);
    return doc;
}

void PhpLspSetWorkspace(const std::vector<std::string> &roots) {
    auto &index = IndexFiles();
    index.clear();
    std::vector<std::string> all_roots;
    // MEP_PHP_PATH first: the binding a workspace uses is what completion needs most.
    if (const char *env = std::getenv("MEP_PHP_PATH")) {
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

void PhpLspIndexFile(const std::string &path) {
    std::string c = Canonical(path);
    auto fd = ReadAndExtract(c);
    if (!fd) return;
    fd->real = RealPath(c);
    for (const auto &kv : IndexFiles()) {
        if (kv.second->real == fd->real) c = kv.first;  // keep the name it was indexed under
    }
    fd->path = c;
    IndexFiles()[c] = fd;
}

size_t PhpLspIndexSize() {
    size_t n = 0;
    for (const auto &kv : IndexFiles()) n += kv.second->decls.size();
    return n;
}

std::string PhpLspDocFor(const std::string &name_in, const PhpLspDocument *doc) {
    std::string name = Trim(name_in);
    // DataFrame->select, DataFrame::select(), $df->select, \Datamunge\DataFrame
    const size_t arrow = name.find("->");
    if (arrow != std::string::npos) name = name.substr(0, arrow) + "::" + name.substr(arrow + 2);
    while (!name.empty() && (name.back() == ')' || name.back() == '(')) name.pop_back();
    name = StripLeadingSlash(name);
    if (!name.empty() && name[0] == '$') {
        const size_t cc = name.find("::");
        name = cc == std::string::npos ? name.substr(1) : name.substr(cc + 2);
    }
    if (name.empty()) return std::string();
    std::vector<const FileDecls *> files;
    if (doc) files.push_back(doc->decls.get());
    for (const auto &kv : IndexFiles()) {
        if (doc && !doc->real.empty() && kv.second->real == doc->real) continue;
        files.push_back(kv.second.get());
    }
    // Class::member: the member of that class (or its parents).
    std::string owner, member = name;
    const size_t cc = name.find("::");
    if (cc != std::string::npos) {
        owner = name.substr(0, cc);
        member = name.substr(cc + 2);
    }
    if (!member.empty() && member[0] == '$') member = member.substr(1);
    std::vector<Ref> hits;
    std::set<std::string> seen;
    auto add = [&](const Ref &r) {
        if (!seen.insert(Lower(r.d().qualified) + "\n" + r.d().signature).second) return;
        hits.push_back(r);
    };
    if (!owner.empty()) {
        // owner may be a short or qualified class name
        for (const Ref &r : Lookup(files, false, LastSegment(owner))) {
            if (!IsTypeKind(r.d().kind) || !EndsWithParts(r.d().qualified, owner)) continue;
            // the class and its bases
            std::vector<std::string> queue{r.d().qualified};
            std::set<std::string> visited;
            while (!queue.empty() && visited.size() < 16) {
                const std::string q = queue.back();
                queue.pop_back();
                if (!visited.insert(Lower(q)).second) continue;
                for (const Ref &m : Lookup(files, true, q)) {
                    if (IEquals(m.d().name, member)) add(m);
                }
                for (const Ref &c : Lookup(files, false, LastSegment(q))) {
                    if (IsTypeKind(c.d().kind) && IEquals(c.d().qualified, q)) {
                        for (const std::string &b : c.d().bases) queue.push_back(b);
                    }
                }
            }
        }
    } else {
        for (const Ref &r : Lookup(files, false, LastSegment(member))) {
            if (EndsWithParts(r.d().qualified, member) || IEquals(r.d().name, member)) add(r);
        }
    }
    std::stable_sort(hits.begin(), hits.end(), [](const Ref &a, const Ref &b) {
        const int ra = IsTypeKind(a.d().kind) ? 0 : a.d().kind == DK::Function ? 1 : a.d().kind == DK::Namespace ? 3 : 2;
        const int rb = IsTypeKind(b.d().kind) ? 0 : b.d().kind == DK::Function ? 1 : b.d().kind == DK::Namespace ? 3 : 2;
        return ra < rb;
    });
    std::string out;
    int shown = 0;
    std::set<std::string> listed;
    for (const Ref &r : hits) {
        const Decl &d = r.d();
        if (d.kind == DK::Namespace && !listed.insert(Lower(d.qualified)).second) continue;
        if (++shown > 20) break;
        if (!out.empty()) out += "\n\n---\n\n";
        out += "## " + d.qualified + "\n\n" + DeclMarkdown(d);
        if (IsTypeKind(d.kind)) {
            std::vector<std::pair<std::string, std::string>> rows;
            std::set<std::string> member_seen;
            for (const Ref &m : Lookup(files, true, d.qualified)) {
                if (m.d().visibility == "private") continue;
                if (!member_seen.insert(m.d().signature).second) continue;
                rows.emplace_back(m.d().signature, FirstSentence(m.d().doc));
            }
            if (!rows.empty()) {
                out += "\n\n**Members**\n";
                for (const auto &row : rows) out += "\n- `" + row.first + "`" + (row.second.empty() ? "" : ": " + row.second);
            }
        }
    }
    return out;
}

std::vector<PhpLspOutlineRow> PhpLspOutline(const PhpLspDocument &doc) {
    std::vector<PhpLspOutlineRow> rows;
    for (const Decl &d : doc.decls->decls) {
        PhpLspOutlineRow r;
        r.kind = KindWord(d.kind);
        r.name = d.kind == DK::Property ? "$" + d.name : d.name;
        r.qualified = d.qualified;
        r.signature = d.signature;
        r.summary = FirstSentence(d.doc);
        r.line = d.sel.line;
        r.depth = d.depth;
        rows.push_back(r);
    }
    return rows;
}

std::vector<PhpLspDiagnostic> PhpLspDiagnostics(const PhpLspDocument &doc) {
    std::vector<PhpLspDiagnostic> out;
    if (!doc.tree) return out;
    std::function<void(TSNode, int)> walk = [&](TSNode n, int depth) {
        if (out.size() >= 100 || depth > 500) return;
        if (ts_node_is_missing(n)) {
            PhpLspDiagnostic d;
            const TSPoint p = ts_node_start_point(n);
            d.range = {static_cast<int>(p.row), static_cast<int>(p.column), static_cast<int>(p.row),
                       static_cast<int>(p.column)};
            d.code = "missing";
            d.message = std::string("syntax error: missing ") + ts_node_type(n);
            out.push_back(d);
            return;
        }
        if (ts_node_is_error(n)) {
            PhpLspDiagnostic d;
            const TSPoint a = ts_node_start_point(n), b = ts_node_end_point(n);
            d.range = {static_cast<int>(a.row), static_cast<int>(a.column), static_cast<int>(b.row),
                       static_cast<int>(b.column)};
            const std::string &l = doc.lines[std::min<size_t>(a.row, doc.lines.size() - 1)];
            if (d.range.end_line > d.range.line) {  // underline the first line only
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

std::vector<PhpLspDiagnostic> PhpLspPhpLint(const std::vector<std::string> &lines) {
    std::vector<PhpLspDiagnostic> out;
#if !defined(_WIN32)
    if (const char *off = std::getenv("MEP_PHP_LINT")) {
        if (std::string(off) == "0") return out;
    }
    // php on PATH?
    std::string php;
    if (const char *path = std::getenv("PATH")) {
        std::string s = path;
        size_t start = 0;
        for (size_t i = 0; i <= s.size(); i++) {
            if (i == s.size() || s[i] == ':') {
                const std::string cand = s.substr(start, i - start) + "/php";
                if (i > start && access(cand.c_str(), X_OK) == 0) {
                    php = cand;
                    break;
                }
                start = i + 1;
            }
        }
    }
    if (php.empty()) return out;
    char tmpl[] = "/tmp/mep-php-lint-XXXXXX";
    const int fd = mkstemp(tmpl);
    if (fd < 0) return out;
    const std::string text = JoinLines(lines);
    const ssize_t wrote = write(fd, text.data(), text.size());
    close(fd);
    if (wrote != static_cast<ssize_t>(text.size())) {
        unlink(tmpl);
        return out;
    }
    const std::string cmd = "'" + php + "' -n -l -d display_errors=stderr '" + std::string(tmpl) + "' 2>&1";
    std::string result;
    if (FILE *p = popen(cmd.c_str(), "r")) {
        char buf[512];
        size_t got;
        while ((got = std::fread(buf, 1, sizeof buf, p)) > 0) result.append(buf, got);
        pclose(p);
    }
    unlink(tmpl);
    // "PHP Parse error:  syntax error, unexpected token "}" in /tmp/x on line 3"
    std::istringstream in(result);
    std::string line;
    while (std::getline(in, line)) {
        const size_t pe = line.find("error:");
        const size_t on = line.rfind(" on line ");
        if (pe == std::string::npos || on == std::string::npos) continue;
        const int ln = std::atoi(line.c_str() + on + 9) - 1;
        std::string msg = Trim(line.substr(pe + 6));
        const size_t in_pos = msg.rfind(" in /tmp/mep-php-lint-");
        if (in_pos != std::string::npos) msg = msg.substr(0, in_pos);
        PhpLspDiagnostic d;
        const int l = std::max(0, std::min(ln, static_cast<int>(lines.size()) - 1));
        d.range = {l, 0, l, static_cast<int>(lines.empty() ? 0 : lines[static_cast<size_t>(l)].size())};
        d.code = "php-lint";
        d.message = "php -l: " + msg;
        out.push_back(d);
        break;
    }
#else
    (void)lines;
#endif
    return out;
}

std::string PhpLspFormatDiagnostic(const std::string &path, const PhpLspDiagnostic &d) {
    const char *sev = d.severity == PhpLspSeverity::Error         ? "error"
                      : d.severity == PhpLspSeverity::Warning     ? "warning"
                      : d.severity == PhpLspSeverity::Information ? "info"
                                                                  : "hint";
    return path + ":" + std::to_string(d.range.line + 1) + ":" + std::to_string(d.range.col + 1) + ": " + sev + ": " +
           d.message + " [" + d.code + "]";
}

bool PhpLspDiagnosticFails(const PhpLspDiagnostic &d) {
    return d.severity == PhpLspSeverity::Error || d.severity == PhpLspSeverity::Warning;
}

namespace {

const char *const kKeywords[] = {
    "abstract", "and", "array", "as", "break", "callable", "case", "catch", "class", "clone", "const", "continue",
    "declare", "default", "do", "echo", "else", "elseif", "empty", "enum", "extends", "false", "final", "finally",
    "fn", "for", "foreach", "function", "global", "if", "implements", "include", "include_once", "instanceof",
    "insteadof", "interface", "isset", "list", "match", "namespace", "new", "null", "or", "print", "private",
    "protected", "public", "readonly", "require", "require_once", "return", "self", "static", "switch", "throw",
    "trait", "true", "try", "unset", "use", "while", "xor", "yield",
};

// Common PHP functions (completion only).
const char *const kBuiltins[] = {
    "abs", "array_filter", "array_key_exists", "array_keys", "array_map", "array_merge", "array_pop", "array_push",
    "array_reduce", "array_reverse", "array_search", "array_shift", "array_slice", "array_sum", "array_unique",
    "array_values", "ceil", "count", "date", "define", "dirname", "explode", "fdiv", "file_exists",
    "file_get_contents", "file_put_contents", "floor", "fopen", "fclose", "fwrite", "getenv", "implode",
    "in_array", "intdiv", "is_array", "is_float", "is_infinite", "is_int", "is_nan", "is_null", "is_numeric",
    "is_string", "iterator_to_array", "json_decode", "json_encode", "ksort", "log", "max", "min", "number_format",
    "preg_match", "preg_replace", "preg_split", "printf", "print_r", "range", "round", "rtrim", "sort", "sprintf",
    "sqrt", "str_contains", "str_ends_with", "str_pad", "str_repeat", "str_replace", "str_starts_with", "strlen",
    "strtolower", "strtoupper", "substr", "trim", "usort", "var_dump", "var_export",
};

bool Visible(const Decl &m, const std::string &self_cls) {
    if (m.visibility.empty() || m.visibility == "public") return true;
    if (self_cls.empty()) return false;
    if (m.visibility == "private") return IEquals(m.container, self_cls);
    return true;
}

}  // namespace

std::vector<PhpLspCompletionItem> PhpLspCompletions(const PhpLspDocument &doc, int line, int col) {
    std::vector<PhpLspCompletionItem> out;
    if (line < 0 || static_cast<size_t>(line) >= doc.lines.size()) return out;
    const std::string &l = doc.lines[static_cast<size_t>(line)];
    col = std::max(0, std::min(col, static_cast<int>(l.size())));
    // The word being typed.
    int ws = col;
    while (ws > 0 && (IsIdentChar(static_cast<unsigned char>(l[static_cast<size_t>(ws - 1)])) ||
                      l[static_cast<size_t>(ws - 1)] == '\\')) {
        ws--;
    }
    bool dollar = ws > 0 && l[static_cast<size_t>(ws - 1)] == '$';
    if (dollar) ws--;
    const std::string prefix = l.substr(static_cast<size_t>(ws), static_cast<size_t>(col - ws));
    // What precedes it.
    int b = ws;
    while (b > 0 && (l[static_cast<size_t>(b - 1)] == ' ' || l[static_cast<size_t>(b - 1)] == '\t')) b--;
    std::string before2 = b >= 2 ? l.substr(static_cast<size_t>(b - 2), 2) : std::string();
    std::string before3 = b >= 3 ? l.substr(static_cast<size_t>(b - 3), 3) : std::string();
    const bool arrow = before2 == "->";
    const bool colons = before2 == "::";
    const Ctx c = CtxAt(doc, line);
    std::set<std::string> seen;
    auto push = [&](const std::string &label, const std::string &insert, PhpLspKind kind, const std::string &detail,
                    const std::string &docs) {
        if (!seen.insert(label).second) return;
        PhpLspCompletionItem it;
        it.label = label;
        it.insert_text = insert;
        it.kind = kind;
        it.detail = detail;
        it.documentation = docs;
        it.replace_start = ws;
        it.replace_end = col;
        out.push_back(it);
    };
    auto prefix_ok = [&](const std::string &label) {
        if (prefix.empty()) return true;
        std::string p = prefix;
        if (!p.empty() && p[0] == '$') p = p.substr(1);
        std::string lab = label;
        if (!lab.empty() && lab[0] == '$') lab = lab.substr(1);
        return lab.size() >= p.size() && IEquals(std::string_view(lab).substr(0, p.size()), p);
    };
    if (arrow || colons) {
        // The receiver: the chain ending right before the operator.
        bool inside = false;
        const int op_col = b - 2;
        int ti = TokenAt(doc, line, op_col, &inside);
        // ti should be the operator token itself
        if (ti >= 0 && !(IsOpTok(doc.toks[static_cast<size_t>(ti)], "->") ||
                         IsOpTok(doc.toks[static_cast<size_t>(ti)], "?->") ||
                         IsOpTok(doc.toks[static_cast<size_t>(ti)], "::"))) {
            // `?->`: the token starts one column earlier
            ti = TokenAt(doc, line, op_col - 1, &inside);
        }
        if (ti < 0) return out;
        const int recv_end = PrevSig(doc, ti);
        if (recv_end < 0) return out;
        const int start = ChainStart(doc, recv_end);
        Ty recv;
        bool static_access = false;
        if (colons && start == recv_end && doc.toks[static_cast<size_t>(recv_end)].kind == TokKind::Name) {
            const std::string w(doc.toks[static_cast<size_t>(recv_end)].text);
            const std::string lw = Lower(w);
            static_access = lw != "parent";
            if (lw == "self" || lw == "static") recv.cls = c.self_cls;
            else if (lw == "parent") {
                const Ref self = ClassNamed(doc, c.self_cls);
                if (self.ok() && !self.d().bases.empty()) recv.cls = self.d().bases.front();
            } else {
                recv.cls = ResolveClassName(c.region, w);
            }
        } else if (start >= 0) {
            recv = TypeOfRange(c, start, recv_end, 0);
            static_access = colons;
        }
        if (!recv.ok() || recv.list) return out;
        const Ref cls = ClassNamed(doc, recv.cls);
        if (!cls.ok()) return out;
        std::vector<Ref> members = MembersOf(doc, cls);
        for (const Ref &m : members) {
            const Decl &d = m.d();
            if (!Visible(d, c.self_cls)) continue;
            if (IEquals(d.name, "__construct") || (StartsWith(d.name, "__") && d.kind == DK::Method)) continue;
            std::string label, insert;
            if (arrow) {
                if (d.kind == DK::ClassConst || d.kind == DK::EnumCase) continue;
                if (d.kind == DK::Property && d.is_static) continue;
                label = d.name;
                insert = d.name;
            } else {
                if (static_access) {
                    if (d.kind == DK::Property && !d.is_static) continue;
                    if (d.kind == DK::Method && !d.is_static) continue;
                }
                label = d.kind == DK::Property ? "$" + d.name : d.name;
                insert = label;
            }
            if (!prefix_ok(label)) continue;
            push(label, insert, CompletionKind(d), d.signature, RenderDoc(d.doc));
        }
        if (colons && prefix_ok("class")) push("class", "class", PhpLspKind::Keyword, "the class name as a string", "");
        return out;
    }
    if (dollar) {
        // Variables in scope.
        bool inside = false;
        const int ti = TokenAt(doc, line, std::max(0, ws - 1), &inside);
        const int scope = ScopeStart(c, std::max(ti, 0));
        if (!c.self_cls.empty()) push("$this", "$this", PhpLspKind::Variable, c.self_cls, "");
        const Ref fn = Enclosing(doc, line, IsFunctionKind);
        if (fn.ok()) {
            for (const Param &p : fn.d().params) {
                if (prefix_ok(p.name)) push(p.name, p.name, PhpLspKind::Variable, p.text, "");
            }
        }
        const size_t end = doc.line_first_tok[std::min(static_cast<size_t>(line) + 1, doc.line_first_tok.size() - 1)];
        for (size_t j = static_cast<size_t>(scope); j < end && j < doc.toks.size(); j++) {
            const Token &t = doc.toks[j];
            if (t.kind != TokKind::Variable) continue;
            if (t.line == line && t.col == ws) continue;  // the one being typed
            const std::string v(t.text);
            if (!prefix_ok(v)) continue;
            push(v, v, PhpLspKind::Variable, "", "");
        }
        for (const char *g : {"$_GET", "$_POST", "$_SERVER", "$_ENV", "$GLOBALS", "$argv", "$argc"}) {
            if (prefix_ok(g)) push(g, g, PhpLspKind::Variable, "superglobal", "");
        }
        return out;
    }
    const bool after_new = before3 == "new" && (b < 4 || !IsIdentChar(static_cast<unsigned char>(l[static_cast<size_t>(b - 4)])));
    // Names: classes, functions, constants of the document and the index; keywords; builtins.
    const std::string simple_prefix = LastSegment(prefix);
    size_t budget = 400;
    for (const FileDecls *f : Files(doc)) {
        for (const Decl &d : f->decls) {
            if (IsMemberKind(d.kind) || d.kind == DK::Namespace) continue;
            if (after_new && d.kind != DK::Class) continue;
            if (!prefix_ok(d.name)) continue;
            if (simple_prefix.empty() && !prefix.empty()) continue;
            push(d.name, d.name, CompletionKind(d), d.qualified, RenderDoc(d.doc));
            if (out.size() >= budget) break;
        }
        if (out.size() >= budget) break;
    }
    if (!after_new) {
        for (const char *fn : kBuiltins) {
            if (prefix_ok(fn)) push(fn, fn, PhpLspKind::Function, "PHP function", "");
        }
        for (const char *kw : kKeywords) {
            if (prefix_ok(kw)) push(kw, kw, PhpLspKind::Keyword, "", "");
        }
    }
    return out;
}

PhpLspHoverInfo PhpLspHover(const PhpLspDocument &doc, int line, int col) {
    PhpLspHoverInfo info;
    bool inside = false;
    const int ti = TokenAt(doc, line, col, &inside);
    if (ti < 0) return info;
    const Token &t = doc.toks[static_cast<size_t>(ti)];
    if (!inside && !(col == t.col + static_cast<int>(t.text.size()) && t.line == line)) return info;
    if (t.kind != TokKind::Name && t.kind != TokKind::Variable && t.kind != TokKind::Keyword) return info;
    info.range = {t.line, t.col, t.line, t.col + static_cast<int>(t.text.size())};
    // A declaration's own name.
    for (const Decl &d : doc.decls->decls) {
        if (d.sel.line == t.line && d.sel.col == t.col) {
            info.found = true;
            info.text = DeclMarkdown(d);
            return info;
        }
    }
    if (t.kind == TokKind::Variable) {
        const int p = PrevSig(doc, ti);
        if (!(p >= 0 && IsOpTok(doc.toks[static_cast<size_t>(p)], "::"))) {
            const Ctx c = CtxAt(doc, t.line);
            const Ty ty = TypeOfVariable(c, ti, std::string(t.text), 0);
            if (t.text == "$this" && !c.self_cls.empty()) {
                info.found = true;
                info.text = "```php\n$this: " + c.self_cls + "\n```";
                return info;
            }
            if (ty.ok()) {
                info.found = true;
                info.text = "```php\n" + std::string(t.text) + ": " + ty.cls + (ty.list ? "[]" : "") + "\n```";
                const Ref cls = ClassNamed(doc, ty.cls);
                if (cls.ok()) {
                    const std::string first = FirstSentence(cls.d().doc);
                    if (!first.empty()) info.text += "\n\n" + first;
                }
                return info;
            }
            return info;
        }
    }
    const std::vector<Ref> refs = ResolveTokenRefs(doc, ti);
    if (refs.empty()) return info;
    info.found = true;
    std::set<std::string> shown;
    for (const Ref &r : refs) {
        if (!shown.insert(r.d().signature).second) continue;
        if (!info.text.empty()) info.text += "\n\n---\n\n";
        info.text += DeclMarkdown(r.d());
        if (shown.size() >= 3) break;
    }
    return info;
}

PhpLspSignatureHelp PhpLspSignatureAt(const PhpLspDocument &doc, int line, int col) {
    PhpLspSignatureHelp sh;
    bool inside = false;
    int ti = TokenAt(doc, line, col, &inside);
    if (ti < 0) return sh;
    // If the cursor is right after a `(`, that token counts; otherwise walk back to the unclosed one.
    int commas = 0;
    int d = 0;
    int open = -1;
    for (int j = ti; j >= 0 && j > ti - 4000; j--) {
        const Token &t = doc.toks[static_cast<size_t>(j)];
        if (t.line == line && t.col >= col && j == ti && !(IsOpTok(t, "(") && t.col < col)) {
            if (!(t.col < col)) continue;
        }
        if (t.kind != TokKind::Operator) continue;
        if (t.text == ")" || t.text == "]" || t.text == "}") d++;
        else if (t.text == "(" || t.text == "[" || t.text == "{") {
            if (d == 0) {
                if (t.text == "(") open = j;
                break;
            }
            d--;
        } else if (t.text == "," && d == 0) {
            commas++;
        } else if (t.text == ";" && d == 0) {
            break;
        }
    }
    if (open < 0) return sh;
    const int callee = PrevSig(doc, open);
    if (callee < 0) return sh;
    std::vector<Ref> refs;
    const Token &ct = doc.toks[static_cast<size_t>(callee)];
    const int pc = PrevSig(doc, callee);
    if (ct.kind == TokKind::Name && pc >= 0 && doc.toks[static_cast<size_t>(pc)].kind == TokKind::Keyword &&
        IEquals(doc.toks[static_cast<size_t>(pc)].text, "new")) {
        // new X( -> X::__construct
        const Ctx c = CtxAt(doc, ct.line);
        const std::string w(ct.text);
        const std::string lw = Lower(w);
        const Ref cls = ClassNamed(doc, lw == "self" || lw == "static" ? c.self_cls : ResolveClassName(c.region, w));
        refs = MembersNamed(doc, cls, "__construct", false);
    } else if (ct.kind == TokKind::Name || ct.kind == TokKind::Keyword) {
        refs = ResolveTokenRefs(doc, callee);
    }
    for (const Ref &r : refs) {
        const Decl &dd = r.d();
        if (dd.kind != DK::Method && dd.kind != DK::Function) continue;
        std::string label = dd.name + "(";
        std::vector<std::string> params;
        for (size_t k = 0; k < dd.params.size(); k++) {
            if (k) label += ", ";
            params.push_back(dd.params[k].text);
            label += dd.params[k].text;
        }
        label += ")";
        if (!dd.type.empty()) label += ": " + dd.type;
        sh.found = true;
        sh.label = label;
        sh.params = params;
        sh.documentation = RenderDoc(dd.doc);
        sh.active_param = commas;
        if (!dd.params.empty() && dd.params.back().variadic && commas >= static_cast<int>(dd.params.size())) {
            sh.active_param = static_cast<int>(dd.params.size()) - 1;
        }
        // The active parameter's own @param line first.
        if (sh.active_param < static_cast<int>(dd.params.size())) {
            const ParsedDoc pd = ParseDoc(dd.doc);
            const DocTag *tag = FindTag(pd, "param", dd.params[static_cast<size_t>(sh.active_param)].name);
            if (tag && !tag->text.empty()) {
                sh.documentation = "`" + tag->name + "`: " + tag->text + "\n\n" + sh.documentation;
            }
        }
        return sh;
    }
    return sh;
}

std::vector<PhpLspLocation> PhpLspDefinition(const PhpLspDocument &doc, int line, int col) {
    std::vector<PhpLspLocation> out;
    bool inside = false;
    const int ti = TokenAt(doc, line, col, &inside);
    if (ti < 0) return out;
    const Token &t = doc.toks[static_cast<size_t>(ti)];
    if (t.kind == TokKind::Variable) {
        const int p = PrevSig(doc, ti);
        if (!(p >= 0 && IsOpTok(doc.toks[static_cast<size_t>(p)], "::"))) {
            // The first assignment or parameter in scope.
            const Ctx c = CtxAt(doc, t.line);
            const int scope = ScopeStart(c, ti);
            for (int j = scope; j <= ti; j++) {
                const Token &u = doc.toks[static_cast<size_t>(j)];
                if (u.kind == TokKind::Variable && u.text == t.text) {
                    out.push_back({"", {u.line, u.col, u.line, u.col + static_cast<int>(u.text.size())}});
                    return out;
                }
            }
            return out;
        }
    }
    for (const Ref &r : ResolveTokenRefs(doc, ti)) {
        const std::string path = r.file == doc.decls.get() ? std::string() : r.file->path;
        out.push_back({path, r.d().sel});
        if (out.size() >= 8) break;
    }
    return out;
}

std::vector<PhpLspReference> PhpLspReferences(const PhpLspDocument &doc, int line, int col) {
    std::vector<PhpLspReference> out;
    bool inside = false;
    const int ti = TokenAt(doc, line, col, &inside);
    if (ti < 0) return out;
    const Token &t = doc.toks[static_cast<size_t>(ti)];
    if (t.kind != TokKind::Variable && t.kind != TokKind::Name) return out;
    size_t from = 0, to = doc.toks.size();
    const bool is_var = t.kind == TokKind::Variable;
    if (is_var) {
        const Ref fn = Enclosing(doc, t.line, IsFunctionKind);
        if (fn.ok() && t.text != "$this") {
            from = doc.line_first_tok[static_cast<size_t>(fn.d().range.line)];
            const size_t el = static_cast<size_t>(fn.d().range.end_line) + 1;
            to = el < doc.line_first_tok.size() ? doc.line_first_tok[el] : doc.toks.size();
        }
    }
    bool first = true;
    for (size_t j = from; j < to; j++) {
        const Token &u = doc.toks[j];
        if (u.kind != t.kind) continue;
        const bool same = is_var ? u.text == t.text : IEquals(u.text, t.text);
        if (!same) continue;
        PhpLspReference r;
        r.range = {u.line, u.col, u.line, u.col + static_cast<int>(u.text.size())};
        if (is_var) {
            r.is_definition = first;
        } else {
            for (const Decl &d : doc.decls->decls) {
                if (d.sel.line == u.line && d.sel.col == u.col) r.is_definition = true;
            }
        }
        first = false;
        out.push_back(r);
    }
    // A property: `$this->name` uses the name without its $ (and the declaration has it).
    return out;
}

PhpLspRenameTarget PhpLspPrepareRename(const PhpLspDocument &doc, int line, int col) {
    PhpLspRenameTarget t;
    bool inside = false;
    const int ti = TokenAt(doc, line, col, &inside);
    if (ti < 0) return t;
    const Token &tok = doc.toks[static_cast<size_t>(ti)];
    if ((tok.kind != TokKind::Variable && tok.kind != TokKind::Name) || tok.text == "$this") return t;
    if (tok.kind == TokKind::Name && tok.text.find('\\') != std::string_view::npos) return t;
    t.found = true;
    t.range = {tok.line, tok.col, tok.line, tok.col + static_cast<int>(tok.text.size())};
    t.placeholder = std::string(tok.text);
    return t;
}

std::vector<PhpLspTextEdit> PhpLspRename(const PhpLspDocument &doc, int line, int col, const std::string &new_name,
                                         std::string *error) {
    std::vector<PhpLspTextEdit> edits;
    const PhpLspRenameTarget t = PhpLspPrepareRename(doc, line, col);
    if (!t.found) {
        *error = "nothing to rename here";
        return edits;
    }
    const bool var = !t.placeholder.empty() && t.placeholder[0] == '$';
    std::string name = new_name;
    if (var && (name.empty() || name[0] != '$')) name = "$" + name;
    const size_t s = var ? 1 : 0;
    bool valid = name.size() > s && (std::isalpha(static_cast<unsigned char>(name[s])) || name[s] == '_' ||
                                     static_cast<unsigned char>(name[s]) >= 0x80);
    for (size_t k = s; valid && k < name.size(); k++) valid = IsIdentChar(static_cast<unsigned char>(name[k]));
    if (!valid) {
        *error = "not a valid PHP name: " + new_name;
        return edits;
    }
    if (!var && phpfmt::IsKeyword(name)) {
        *error = name + " is a reserved word";
        return edits;
    }
    for (const PhpLspReference &r : PhpLspReferences(doc, line, col)) edits.push_back({r.range, name});
    return edits;
}

std::vector<PhpLspSymbol> PhpLspSymbols(const PhpLspDocument &doc) {
    std::vector<PhpLspSymbol> out;
    for (const Decl &d : doc.decls->decls) {
        PhpLspSymbol s;
        s.name = d.kind == DK::Property ? "$" + d.name : d.name;
        s.detail = d.signature.size() > 120 ? d.signature.substr(0, 117) + "..." : d.signature;
        s.kind = SymbolKind(d);
        s.range = d.range;
        s.sel_range = d.sel;
        s.parent = d.parent;
        out.push_back(s);
    }
    return out;
}

std::vector<PhpLspFold> PhpLspFolds(const PhpLspDocument &doc) {
    std::vector<PhpLspFold> out;
    std::vector<size_t> stack;
    int use_start = -1, use_end = -1;
    for (size_t i = 0; i < doc.toks.size(); i++) {
        const Token &t = doc.toks[i];
        if ((t.kind == TokKind::Comment || t.kind == TokKind::DocComment) && t.end_line > t.line) {
            out.push_back({t.line, t.end_line, "comment"});
            continue;
        }
        if (t.kind == TokKind::Keyword && IEquals(t.text, "use") && t.col == 0) {
            if (use_start < 0 || t.line > use_end + 1) {
                if (use_start >= 0 && use_end > use_start) out.push_back({use_start, use_end, "imports"});
                use_start = t.line;
            }
            use_end = t.line;
        }
        if (t.kind != TokKind::Operator) continue;
        if (t.text == "{" || t.text == "(" || t.text == "[") {
            stack.push_back(i);
        } else if ((t.text == "}" || t.text == ")" || t.text == "]") && !stack.empty()) {
            const Token &o = doc.toks[stack.back()];
            stack.pop_back();
            // fold up to the line before the closer
            if (t.line - 1 > o.line) out.push_back({o.line, t.line - 1, ""});
        }
    }
    if (use_start >= 0 && use_end > use_start) out.push_back({use_start, use_end, "imports"});
    std::sort(out.begin(), out.end(), [](const PhpLspFold &a, const PhpLspFold &b) {
        return a.start_line != b.start_line ? a.start_line < b.start_line : a.end_line > b.end_line;
    });
    // one fold per start line (the outermost)
    std::vector<PhpLspFold> uniq;
    for (const PhpLspFold &f : out) {
        if (!uniq.empty() && uniq.back().start_line == f.start_line) continue;
        uniq.push_back(f);
    }
    return uniq;
}

std::vector<PhpLspTextEdit> PhpLspFormat(const std::vector<std::string> &lines, int indent, std::string *error,
                                         int first_line, int last_line) {
    std::vector<PhpLspTextEdit> edits;
    const std::string text = JoinLines(lines);
    phpfmt::Options opts;
    if (indent > 0 && indent <= 16) opts.indent = indent;
    const phpfmt::Result r = phpfmt::Format(text, opts);
    if (!r.ok) {
        *error = r.error_line > 0 ? "line " + std::to_string(r.error_line) + ": " + r.error : r.error;
        return edits;
    }
    const std::vector<std::string> out = SplitLines(r.text);
    const size_t common = std::min(out.size(), lines.size());
    for (size_t i = 0; i < common; i++) {
        if (first_line >= 0 && (static_cast<int>(i) < first_line || static_cast<int>(i) > last_line)) continue;
        std::string old = lines[i];
        if (!old.empty() && old.back() == '\r') old.pop_back();
        if (out[i] == old) continue;
        edits.push_back({{static_cast<int>(i), 0, static_cast<int>(i), static_cast<int>(old.size())}, out[i]});
    }
    if (out.size() < lines.size() && first_line < 0) {
        // Trailing blank lines removed: delete from the end of the last kept line.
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
