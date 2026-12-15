// mep's Rust language server, analysis half: see rust_lsp.h.
//
// The document is lexed (rust_lex.h) and its items extracted
// (rust_lsp_index.h); the workspace index holds every other file's items.
// Types are strings ("Result<Option<DataFrame>>"): an expression's type is
// worked out backwards from the token before the cursor's `.` -- a local
// binding, a call through its declared return type, `?`, a field -- and the
// members of a type are its inherent and trait impls' items, its traits'
// provided methods, its Deref target's, and for std types the vocabulary's
// (rust_lsp_vocab.h).
#include "rust_lsp.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <unordered_map>

#include "rust_format.h"
#include "rust_lex.h"
#include "rust_lsp_index.h"
#include "rust_lsp_vocab.h"
#include "rust_parse.h"

using rust::Kw;
using rust::Tok;
using rustlsp::FileIndex;
using rustlsp::Item;
using rustlsp::ItemKind;

class RustLspDocument {
public:
    std::vector<std::string> lines;
    std::string text;
    std::string path;  // canonical, "" if none
    std::vector<uint32_t> line_starts;
    rust::LexResult lex;
    size_t ntok = 0;  // tokens without Eof
    std::shared_ptr<FileIndex> items;
    std::vector<RustLspDiagnostic> diagnostics;

    int LineOf(uint32_t off) const {
        return static_cast<int>(std::upper_bound(line_starts.begin(), line_starts.end(), off) - line_starts.begin()) -
               1;
    }
    int ColOf(uint32_t off) const { return static_cast<int>(off - line_starts[static_cast<size_t>(LineOf(off))]); }
    uint32_t Offset(int line, int col) const {
        if (line < 0) return 0;
        if (static_cast<size_t>(line) >= line_starts.size()) return static_cast<uint32_t>(text.size());
        const uint32_t start = line_starts[static_cast<size_t>(line)];
        const size_t len = lines[static_cast<size_t>(line)].size();
        return start + static_cast<uint32_t>(std::min(static_cast<size_t>(std::max(col, 0)), len));
    }
    const rust::Token &T(size_t i) const { return lex.tokens[std::min(i, lex.tokens.size() - 1)]; }
    RustLspRange RangeOfTok(size_t i) const {
        RustLspRange r;
        r.line = LineOf(T(i).span.lo);
        r.col = ColOf(T(i).span.lo);
        r.end_line = LineOf(T(i).span.hi);
        r.end_col = ColOf(T(i).span.hi);
        return r;
    }
};

namespace {

// --- Small helpers -----------------------------------------------------------------------------------

bool IsWordChar(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }

bool StartsWithI(const std::string &s, const std::string &prefix) {
    if (prefix.size() > s.size()) return false;
    for (size_t i = 0; i < prefix.size(); i++)
        if (std::tolower(static_cast<unsigned char>(s[i])) != std::tolower(static_cast<unsigned char>(prefix[i])))
            return false;
    return true;
}

std::string Trim(const std::string &s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) a++;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) b--;
    return s.substr(a, b - a);
}

std::vector<std::string> SplitPath(const std::string &s) {
    std::vector<std::string> out;
    size_t start = 0;
    for (size_t i = 0; i < s.size(); i++) {
        if (i + 1 < s.size() && s[i] == ':' && s[i + 1] == ':') {
            out.push_back(s.substr(start, i - start));
            start = i + 2;
            i++;
        }
    }
    out.push_back(s.substr(start));
    return out;
}

std::string JoinPath(const std::vector<std::string> &segs, size_t from, size_t to) {
    std::string out;
    for (size_t i = from; i < to && i < segs.size(); i++) {
        if (!out.empty()) out += "::";
        out += segs[i];
    }
    return out;
}

// The first sentence of a doc (its first paragraph, cut at ". ").
std::string Summary(const std::string &doc) {
    std::string para;
    std::istringstream in(doc);
    std::string line;
    while (std::getline(in, line)) {
        const std::string t = Trim(line);
        if (t.empty()) {
            if (!para.empty()) break;
            continue;
        }
        if (t.rfind("```", 0) == 0 || t[0] == '#') {
            if (!para.empty()) break;
            continue;
        }
        if (!para.empty()) para += ' ';
        para += t;
    }
    const size_t dot = para.find(". ");
    if (dot != std::string::npos) para = para.substr(0, dot + 1);
    if (para.size() > 200) para = para.substr(0, 197) + "...";
    for (char &c : para)
        if (c == '\t') c = ' ';
    return para;
}

// --- Types as strings ----------------------------------------------------------------------------------

// Drops `&`, `&mut`, `mut`, lifetimes, `dyn`/`impl` and surrounding space.
std::string NormType(std::string t) {
    t = Trim(t);
    for (;;) {
        if (!t.empty() && t[0] == '&') {
            t = Trim(t.substr(1));
            continue;
        }
        if (!t.empty() && t[0] == '\'') {
            size_t i = 1;
            while (i < t.size() && IsWordChar(t[i])) i++;
            t = Trim(t.substr(i));
            continue;
        }
        bool changed = false;
        for (const char *kw : {"mut ", "dyn ", "impl ", "const "}) {
            if (t.rfind(kw, 0) == 0) {
                t = Trim(t.substr(std::string(kw).size()));
                changed = true;
            }
        }
        if (t.rfind("*const ", 0) == 0 || t.rfind("*mut ", 0) == 0) {
            t = Trim(t.substr(t.find(' ') + 1));
            changed = true;
        }
        if (!changed) break;
    }
    return t;
}

// Top-level comma split of s.
std::vector<std::string> SplitTop(const std::string &s) {
    std::vector<std::string> out;
    int depth = 0;
    size_t start = 0;
    for (size_t i = 0; i < s.size(); i++) {
        const char c = s[i];
        if (c == '<' || c == '(' || c == '[' || c == '{') depth++;
        else if (c == '>' && !(i > 0 && s[i - 1] == '-')) depth--;
        else if (c == ')' || c == ']' || c == '}') depth--;
        else if (c == ',' && depth == 0) {
            out.push_back(Trim(s.substr(start, i - start)));
            start = i + 1;
        }
    }
    const std::string last = Trim(s.substr(start));
    if (!last.empty()) out.push_back(last);
    return out;
}

// "Vec<T>" -> "Vec"; "std::result::Result<T, E>" -> "Result"; "[T]" -> "slice"; "[T; 3]" -> "array";
// "(A, B)" -> "tuple".
std::string TypeHead(const std::string &raw) {
    const std::string t = NormType(raw);
    if (t.empty()) return t;
    if (t[0] == '[') return t.find(';') != std::string::npos ? "array" : "slice";
    if (t[0] == '(') return t == "()" ? "unit" : "tuple";
    size_t end = 0;
    while (end < t.size() && t[end] != '<' && t[end] != ' ' && t[end] != '(') end++;
    std::string path = t.substr(0, end);
    const size_t colon = path.rfind("::");
    if (colon != std::string::npos) path = path.substr(colon + 2);
    return path;
}

// The generic arguments of the outermost type, lifetimes dropped; [T] / [T; N] give {T}.
std::vector<std::string> TypeArgs(const std::string &raw) {
    const std::string t = NormType(raw);
    std::vector<std::string> out;
    if (t.empty()) return out;
    if (t[0] == '[') {
        std::string inner = t.substr(1, t.size() >= 2 ? t.size() - 2 : 0);
        const size_t semi = inner.rfind(';');
        if (semi != std::string::npos) inner = inner.substr(0, semi);
        out.push_back(Trim(inner));
        return out;
    }
    if (t[0] == '(') return SplitTop(t.substr(1, t.size() >= 2 ? t.size() - 2 : 0));
    const size_t lt = t.find('<');
    if (lt == std::string::npos) return out;
    int depth = 0;
    size_t close = std::string::npos;
    for (size_t i = lt; i < t.size(); i++) {
        if (t[i] == '<') {
            depth++;
        } else if (t[i] == '>' && !(i > 0 && t[i - 1] == '-')) {
            if (--depth == 0) {
                close = i;
                break;
            }
        }
    }
    if (close == std::string::npos) close = t.size();
    for (const std::string &a : SplitTop(t.substr(lt + 1, close - lt - 1))) {
        if (!a.empty() && a[0] == '\'') continue;                                             // lifetime
        if (a.find('=') != std::string::npos && a.find("==") == std::string::npos) continue;  // Item = T
        out.push_back(a);
    }
    return out;
}

// Whole-identifier replacement of the names in `map` (path segments other than the first kept).
std::string Subst(const std::string &t, const std::map<std::string, std::string> &map) {
    if (map.empty()) return t;
    std::string out;
    for (size_t i = 0; i < t.size();) {
        if (IsWordChar(t[i]) && (i == 0 || (!IsWordChar(t[i - 1]) && t[i - 1] != '\''))) {
            size_t j = i;
            while (j < t.size() && IsWordChar(t[j])) j++;
            const std::string w = t.substr(i, j - i);
            const bool after_sep = i >= 2 && t[i - 1] == ':' && t[i - 2] == ':';
            const auto it = map.find(w);
            out += (it != map.end() && !after_sep) ? it->second : w;
            i = j;
        } else {
            out += t[i++];
        }
    }
    return out;
}

// The generic parameter names in a declaration's signature ("pub struct Vec<T, A: Allocator = Global>").
std::vector<std::string> SignatureGenerics(const std::string &sig, const std::string &name) {
    std::vector<std::string> out;
    size_t at = sig.find(name);
    while (at != std::string::npos) {
        const size_t after = at + name.size();
        const bool word = (at == 0 || !IsWordChar(sig[at - 1])) && (after >= sig.size() || !IsWordChar(sig[after]));
        if (word) break;
        at = sig.find(name, at + 1);
    }
    if (at == std::string::npos) return out;
    const size_t i = at + name.size();
    if (i >= sig.size() || sig[i] != '<') return out;
    int depth = 0;
    size_t close = i;
    for (; close < sig.size(); close++) {
        if (sig[close] == '<') depth++;
        else if (sig[close] == '>' && sig[close - 1] != '-' && --depth == 0) break;
    }
    for (const std::string &p : SplitTop(sig.substr(i + 1, close - i - 1))) {
        std::string q = p;
        if (q.rfind("const ", 0) == 0) q = q.substr(6);
        if (!q.empty() && q[0] == '\'') continue;
        size_t e = 0;
        while (e < q.size() && IsWordChar(q[e])) e++;
        if (e) out.push_back(q.substr(0, e));
    }
    return out;
}

// The parameter list's closing paren in a fn signature, or npos.
size_t ParamsClose(const std::string &sig, size_t *open_out) {
    const size_t fn = sig.find("fn ");
    const size_t open = sig.find('(', fn == std::string::npos ? 0 : fn);
    if (open == std::string::npos) return std::string::npos;
    if (open_out) *open_out = open;
    int depth = 0;
    for (size_t i = open; i < sig.size(); i++) {
        if (sig[i] == '(') depth++;
        else if (sig[i] == ')' && --depth == 0) return i;
    }
    return std::string::npos;
}

// The return type in a fn signature ("" for none), `where` clause dropped.
std::string SignatureReturn(const std::string &sig) {
    const size_t close = ParamsClose(sig, nullptr);
    if (close == std::string::npos) return std::string();
    const size_t arrow = sig.find("->", close);
    if (arrow == std::string::npos) return std::string();
    std::string ret = sig.substr(arrow + 2);
    const size_t where = ret.find(" where ");
    if (where != std::string::npos) ret = ret.substr(0, where);
    return Trim(ret);
}

// The parameter texts of a fn signature, self dropped.
std::vector<std::string> SignatureParams(const std::string &sig) {
    std::vector<std::string> out;
    size_t open = 0;
    const size_t close = ParamsClose(sig, &open);
    if (close == std::string::npos) return out;
    for (const std::string &p : SplitTop(sig.substr(open + 1, close - open - 1))) {
        const std::string n = NormType(p);
        if (n == "self" || n.rfind("self:", 0) == 0 || n.rfind("self :", 0) == 0) continue;
        out.push_back(p);
    }
    return out;
}

// --- Lookup tables over the index ----------------------------------------------------------------------

struct Ref {
    const Item *item = nullptr;
    const FileIndex *file = nullptr;
};

struct Tables {
    unsigned gen = 0;
    std::vector<std::shared_ptr<FileIndex>> files;
    std::unordered_map<std::string, std::vector<Ref>> by_name;         // free items (owner "") by name
    std::unordered_map<std::string, std::vector<Ref>> members;         // owner -> members
    std::unordered_map<std::string, std::vector<Ref>> impls;           // self type -> impl blocks
    std::unordered_map<std::string, std::vector<Ref>> by_module;       // module path -> free items
    std::unordered_map<std::string, std::vector<Ref>> member_by_name;  // member name -> members
    std::set<std::string> crates;
    size_t count = 0;
};

const Tables &IndexTables() {
    static Tables t;
    if (t.gen == rustlsp::IndexGeneration()) return t;
    t = Tables();
    t.gen = rustlsp::IndexGeneration();
    t.files = rustlsp::IndexedFiles();
    for (const auto &file : t.files) {
        const FileIndex *f = file.get();
        if (!f->crate.empty()) t.crates.insert(f->crate);
        for (const Item &it : f->items) {
            t.count++;
            const Ref r{&it, f};
            if (it.kind == ItemKind::Impl) {
                t.impls[it.name].push_back(r);
            } else if (it.owner.empty()) {
                t.by_name[it.name].push_back(r);
                t.by_module[it.module].push_back(r);
            } else {
                t.members[it.owner].push_back(r);
                t.member_by_name[it.name].push_back(r);
            }
        }
    }
    return t;
}

bool IsTypeKind(ItemKind k) {
    return k == ItemKind::Struct || k == ItemKind::Enum || k == ItemKind::Union || k == ItemKind::Trait ||
           k == ItemKind::TypeAlias;
}

bool IsFnKind(ItemKind k) { return k == ItemKind::Fn || k == ItemKind::Method || k == ItemKind::AssocFn; }

bool IsModuleName(const std::string &s) {
    return s == "crate" || s == "self" || s == "super" || s == "std" || s == "core" || s == "alloc";
}

// A member found for a type: an index item or a std vocabulary entry, with the type
// substitutions (Self, generics) for its signature types.
struct Member {
    Ref ref;
    const RustVocabEntry *vocab = nullptr;
    std::string owner;  // the type it was found on
    std::map<std::string, std::string> subst;
};

struct Binding {
    std::string name;
    size_t tok = 0;                   // the name's token
    std::string type;                 // declared type, if any
    size_t expr_lo = 0, expr_hi = 0;  // initializer tokens [lo, hi)
    int unwrap = 0;                   // 1: inner of a Some/Ok pattern, 2: of Err
    bool iter = false;                // for x in EXPR: the element type
};

// --- The analysis context (document + index) -------------------------------------------------------------

class Ctx {
public:
    explicit Ctx(const RustLspDocument &d) : doc(d), tables(IndexTables()) {}

    const RustLspDocument &doc;
    const Tables &tables;

    // -- Items, document first, then the index (the document's own file skipped) --
    bool FromDoc(const Ref &r) const { return r.file == doc.items.get(); }
    bool Shadowed(const Ref &r) const { return !doc.path.empty() && r.file->path == doc.path && !FromDoc(r); }

    std::vector<Ref> FreeByName(const std::string &name) const {
        std::vector<Ref> out;
        for (const Item &it : doc.items->items)
            if (it.owner.empty() && it.kind != ItemKind::Impl && it.name == name) out.push_back({&it, doc.items.get()});
        const auto f = tables.by_name.find(name);
        if (f != tables.by_name.end())
            for (const Ref &r : f->second)
                if (!Shadowed(r)) out.push_back(r);
        return out;
    }

    std::vector<Ref> MembersOfOwner(const std::string &owner) const {
        std::vector<Ref> out;
        for (const Item &it : doc.items->items)
            if (it.kind != ItemKind::Impl && it.owner == owner) out.push_back({&it, doc.items.get()});
        const auto f = tables.members.find(owner);
        if (f != tables.members.end())
            for (const Ref &r : f->second)
                if (!Shadowed(r)) out.push_back(r);
        return out;
    }

    std::vector<Ref> ImplsOf(const std::string &self) const {
        std::vector<Ref> out;
        for (const Item &it : doc.items->items)
            if (it.kind == ItemKind::Impl && it.name == self) out.push_back({&it, doc.items.get()});
        const auto f = tables.impls.find(self);
        if (f != tables.impls.end())
            for (const Ref &r : f->second)
                if (!Shadowed(r)) out.push_back(r);
        return out;
    }

    const Item *TypeItem(const std::string &name) const {
        for (const Ref &r : FreeByName(name))
            if (IsTypeKind(r.item->kind)) return r.item;
        return nullptr;
    }

    // The vocabulary path a type name means here: a `use` of the document, the prelude, a primitive.
    std::string VocabPath(const std::string &name) const {
        if (name.empty()) return std::string();
        if (name == "slice" || name == "array" || name == "str" || name == "tuple" || name == "unit") return name;
        const auto u = doc.items->uses.find(name);
        if (u != doc.items->uses.end()) return RustVocabCanonicalPath(u->second);
        if (name.find("::") != std::string::npos) return RustVocabCanonicalPath(name);
        for (const RustVocabPreludeName *p : RustVocabPreludeFind(name, 2021))
            if (p->kind != RustVocabKind::Derive && p->kind != RustVocabKind::Macro) return p->path;
        if (const RustVocabEntry *e = RustVocabFind(name))
            if (e->kind == RustVocabKind::Primitive) return e->path;
        for (const std::string &g : doc.items->globs) {  // `use std::collections::*`
            const std::string c = RustVocabCanonicalPath(g + "::" + name);
            if (!c.empty()) return c;
        }
        return std::string();
    }

    std::string ResolveAlias(const std::string &t, int depth = 0) const {
        if (depth > 4) return t;
        const std::string head = TypeHead(t);
        if (head.empty()) return t;
        for (const Ref &r : FreeByName(head)) {
            if (r.item->kind != ItemKind::TypeAlias || r.item->type.empty()) continue;
            std::map<std::string, std::string> m;
            const std::vector<std::string> args = TypeArgs(t);
            for (size_t i = 0; i < r.item->generics.size() && i < args.size(); i++) m[r.item->generics[i]] = args[i];
            const std::string target = Subst(r.item->type, m);
            if (TypeHead(target) == head) return target;  // `type Result<T> = std::result::Result<T, Error>`
            return ResolveAlias(target, depth + 1);
        }
        return t;
    }

    // -- Members of a type --
    void CollectMembers(const std::string &type_in, const std::string &name, std::vector<Member> *out,
                        std::set<std::string> *seen_types, std::set<std::string> *seen_names, int depth = 0) const {
        if (depth > 6) return;
        const std::string type = ResolveAlias(type_in);
        const std::string head = TypeHead(type);
        if (head.empty() || head == "_") return;
        if (!seen_types->insert(head).second) return;
        const std::vector<std::string> args = TypeArgs(type);
        std::map<std::string, std::string> subst;
        subst["Self"] = NormType(type);
        if (const Item *ti = TypeItem(head))
            for (size_t i = 0; i < ti->generics.size() && i < args.size(); i++) subst[ti->generics[i]] = args[i];
        auto take = [&](const std::string &n) { return name.empty() ? seen_names->insert(n).second : n == name; };
        std::string deref_target;
        for (const Ref &r : MembersOfOwner(head)) {
            const Item &it = *r.item;
            if (it.kind == ItemKind::AssocType && it.name == "Target" && it.trait == "Deref") deref_target = it.type;
            if (it.kind == ItemKind::AssocType) continue;
            if (!take(it.name)) continue;
            Member m;
            m.ref = r;
            m.owner = head;
            m.subst = subst;
            out->push_back(m);
        }
        // Provided methods of the traits it implements (declared in the index).
        for (const Ref &impl : ImplsOf(head)) {
            if (impl.item->trait.empty()) continue;
            for (const Ref &r : MembersOfOwner(impl.item->trait)) {
                if (!IsFnKind(r.item->kind) && r.item->kind != ItemKind::AssocConst) continue;
                if (r.item->trait != r.item->owner) continue;  // the trait's own declarations
                if (!take(r.item->name)) continue;
                Member m;
                m.ref = r;
                m.owner = head;
                m.subst = subst;
                out->push_back(m);
            }
        }
        // The standard library.
        const std::string vpath = VocabPath(head);
        if (!vpath.empty()) {
            std::map<std::string, std::string> vsubst;
            vsubst["Self"] = NormType(type);
            std::vector<std::string> gen;
            if (vpath == "slice" || vpath == "array") {
                gen = {"T"};
            } else if (const RustVocabEntry *te = RustVocabFind(vpath)) {
                gen = SignatureGenerics(te->signature, head);
            }
            for (size_t i = 0; i < gen.size() && i < args.size(); i++) vsubst[gen[i]] = args[i];
            for (const RustVocabMemberRef &mr : RustVocabTypeMembers(vpath, false)) {
                const RustVocabEntry *e = mr.entry;
                if (e->kind == RustVocabKind::AssocType) continue;
                if (!take(e->name)) continue;
                Member m;
                m.vocab = e;
                m.owner = vpath;
                m.subst = vsubst;
                out->push_back(m);
            }
            const std::string_view dt = RustVocabDerefTarget(vpath);
            if (deref_target.empty() && !dt.empty()) {
                if (dt == "slice") {
                    deref_target = "[" + (args.empty() ? std::string("T") : args[0]) + "]";  // Vec<T> -> [T]
                } else {
                    deref_target = std::string(dt);
                }
            }
            if ((head == "Box" || head == "Rc" || head == "Arc" || head == "RefMut" || head == "Ref" ||
                 head == "MutexGuard") &&
                !args.empty())
                deref_target = args[0];
        }
        if (!deref_target.empty())
            CollectMembers(Subst(deref_target, subst), name, out, seen_types, seen_names, depth + 1);
    }

    std::vector<Member> Members(const std::string &type, const std::string &name = std::string()) const {
        std::vector<Member> out;
        std::set<std::string> seen_types, seen_names;
        CollectMembers(type, name, &out, &seen_types, &seen_names);
        return out;
    }

    // The type a member's use produces: a field's type, a fn's return type, substituted.
    static std::string MemberType(const Member &m) {
        std::string t;
        if (m.ref.item) {
            const Item &it = *m.ref.item;
            if (IsFnKind(it.kind)) {
                t = it.type.empty() ? "()" : it.type;
            } else if (it.kind == ItemKind::Variant) {
                t = it.owner;
            } else {
                t = it.type;
            }
        } else if (m.vocab) {
            const std::string sig = m.vocab->signature;
            if (m.vocab->kind == RustVocabKind::Method || m.vocab->kind == RustVocabKind::AssocFn) {
                t = SignatureReturn(sig);
                if (t.empty()) t = "()";
            } else if (m.vocab->kind == RustVocabKind::Field || m.vocab->kind == RustVocabKind::AssocConst) {
                const size_t colon = sig.find(':');
                if (colon != std::string::npos) {
                    t = sig.substr(colon + 1);
                    const size_t eq = t.find('=');
                    if (eq != std::string::npos) t = t.substr(0, eq);
                    t = Trim(t);
                }
            } else if (m.vocab->kind == RustVocabKind::Variant) {
                t = "Self";
            }
        }
        return Subst(t, m.subst);
    }

    // -- Tokens --
    size_t TokAtOffset(uint32_t off) const {  // the first token with span.lo >= off
        const auto &toks = doc.lex.tokens;
        const auto it = std::lower_bound(toks.begin(), toks.begin() + static_cast<long>(doc.ntok), off,
                                         [](const rust::Token &t, uint32_t o) { return t.span.lo < o; });
        return static_cast<size_t>(it - toks.begin());
    }
    size_t Partner(size_t i) const {
        if (i >= doc.lex.partner.size()) return i;
        const uint32_t p = doc.lex.partner[i];
        return p == UINT32_MAX ? i : static_cast<size_t>(p);
    }
    bool Is(size_t i, Tok k) const { return i < doc.ntok && doc.T(i).kind == k; }
    bool IsKw(size_t i, Kw k) const { return i < doc.ntok && doc.T(i).kind == Tok::Ident && doc.T(i).kw == k; }
    bool IsIdent(size_t i) const { return i < doc.ntok && doc.T(i).kind == Tok::Ident; }
    bool IsName(size_t i) const {  // an identifier usable as a name (weak keywords included)
        if (!IsIdent(i)) return false;
        const Kw k = doc.T(i).kw;
        return k == Kw::None || doc.T(i).raw || k == Kw::Default || k == Kw::Union || k == Kw::Auto ||
               k == Kw::MacroRules || k == Kw::Raw || k == Kw::Safe || k >= Kw::SymIs;
    }
    std::string Sym(size_t i) const { return std::string(doc.T(i).sym); }
    std::string Text(size_t a, size_t b) const {
        if (a >= b || a >= doc.ntok) return std::string();
        b = std::min(b, doc.ntok);
        return doc.text.substr(doc.T(a).span.lo, doc.T(b - 1).span.hi - doc.T(a).span.lo);
    }

    // -- Locals --
    const Item *EnclosingFn(size_t tok) const {  // the innermost fn of the document holding token `tok`
        const int line = doc.LineOf(doc.T(tok).span.lo);
        const Item *best = nullptr;
        for (const Item &it : doc.items->items) {
            if (!IsFnKind(it.kind)) continue;
            if (it.start_line <= line && line <= it.end_line && (!best || it.start_line >= best->start_line)) best = &it;
        }
        return best;
    }

    // Bindings visible at token `at` (params, lets, for / if-let / closure patterns), in order.
    std::vector<Binding> LocalsAt(size_t at, const Item **fn_out = nullptr) const {
        std::vector<Binding> out;
        const Item *fn = doc.ntok ? EnclosingFn(std::min(at, doc.ntok - 1)) : nullptr;
        if (fn_out) *fn_out = fn;
        if (!fn) return out;
        const size_t name = TokAtOffset(doc.Offset(fn->line, fn->col));
        if (!IsIdent(name)) return out;
        size_t j = name + 1;
        while (j < doc.ntok && !Is(j, Tok::OpenParen)) {
            if (Is(j, Tok::OpenBrace) || Is(j, Tok::Semi)) return out;
            j++;
        }
        if (j >= doc.ntok) return out;
        const size_t pclose = Partner(j);
        if (fn->has_self && !fn->owner.empty()) {
            Binding b;
            b.name = "self";
            b.tok = j;
            b.type = fn->owner;
            out.push_back(b);
        }
        for (const rustlsp::Param &p : fn->params) {
            std::string n = p.name;
            if (n.rfind("mut ", 0) == 0) n = n.substr(4);
            if (n.empty() || !IsWordChar(n[0])) continue;
            for (size_t k = j + 1; k < pclose; k++) {
                if (IsIdent(k) && Sym(k) == n) {
                    Binding b;
                    b.name = n;
                    b.tok = k;
                    b.type = p.type;
                    out.push_back(b);
                    break;
                }
            }
        }
        size_t body = pclose + 1;
        while (body < doc.ntok && !Is(body, Tok::OpenBrace) && !Is(body, Tok::Semi)) {
            if (Is(body, Tok::OpenParen) || Is(body, Tok::OpenBracket)) body = Partner(body);
            body++;
        }
        if (!Is(body, Tok::OpenBrace)) return out;
        std::vector<size_t> scopes;
        // A `for` / `if let` / `while let` binding belongs to the body that follows: its scope
        // starts before the binding, at the body's `{`.
        size_t pending_brace = SIZE_MAX, pending_start = 0;
        const size_t end = std::min(at, Partner(body));
        for (size_t k = body + 1; k < end; k++) {
            const rust::Token &t = doc.T(k);
            if (t.kind == Tok::OpenBrace) {
                if (k == pending_brace) {
                    scopes.push_back(std::min(pending_start, out.size()));
                    pending_brace = SIZE_MAX;
                } else {
                    scopes.push_back(out.size());
                }
                continue;
            }
            if (t.kind == Tok::CloseBrace) {
                if (!scopes.empty()) {
                    out.resize(std::min(out.size(), scopes.back()));
                    scopes.pop_back();
                }
                continue;
            }
            if (IsKw(k, Kw::Let)) {
                if (k > 0 && (IsKw(k - 1, Kw::If) || IsKw(k - 1, Kw::While))) {
                    size_t open = k + 1;  // the body's `{`, not a struct literal's
                    while (open < doc.ntok && !(Is(open, Tok::OpenBrace) && IsBodyBrace(open))) {
                        if (Is(open, Tok::OpenParen) || Is(open, Tok::OpenBracket) || Is(open, Tok::OpenBrace))
                            open = Partner(open);
                        open++;
                    }
                    pending_brace = open;
                    pending_start = out.size();
                }
                ParseLet(k + 1, end, &out);
                continue;
            }
            if (IsKw(k, Kw::For)) {  // for PAT in EXPR {
                size_t in = k + 1;
                while (in < end && !IsKw(in, Kw::In) && !Is(in, Tok::OpenBrace)) in++;
                if (!IsKw(in, Kw::In)) continue;
                size_t open = in + 1;
                while (open < doc.ntok && !Is(open, Tok::OpenBrace)) {
                    if (Is(open, Tok::OpenParen) || Is(open, Tok::OpenBracket)) open = Partner(open);
                    open++;
                }
                pending_brace = open;
                pending_start = out.size();
                if (IsName(k + 1) && in == k + 2) {
                    Binding b;
                    b.name = Sym(k + 1);
                    b.tok = k + 1;
                    b.expr_lo = in + 1;
                    b.expr_hi = open;
                    b.iter = true;
                    out.push_back(b);
                } else {
                    for (size_t q = k + 1; q < in; q++)
                        if (IsName(q) && !Is(q + 1, Tok::OpenParen) && !Is(q + 1, Tok::PathSep)) {
                            Binding b;
                            b.name = Sym(q);
                            b.tok = q;
                            out.push_back(b);
                        }
                }
                continue;
            }
            // Closure parameters: `|a, b: T|` after `(`, `,`, `=`, `move`, `return`, `=>`, `{` or `;`.
            if (t.kind == Tok::Or && k > 0 &&
                (Is(k - 1, Tok::OpenParen) || Is(k - 1, Tok::Comma) || Is(k - 1, Tok::Eq) || IsKw(k - 1, Kw::Move) ||
                 IsKw(k - 1, Kw::Return) || Is(k - 1, Tok::FatArrow) || Is(k - 1, Tok::OpenBrace) ||
                 Is(k - 1, Tok::Semi))) {
                size_t close = k + 1;
                while (close < end && !Is(close, Tok::Or)) {
                    if (Is(close, Tok::OpenParen) || Is(close, Tok::OpenBracket)) close = Partner(close);
                    close++;
                }
                for (size_t q = k + 1; q < close; q++) {
                    if (IsName(q) && (q == k + 1 || Is(q - 1, Tok::Comma) || IsKw(q - 1, Kw::Mut) ||
                                      Is(q - 1, Tok::And) || Is(q - 1, Tok::OpenParen))) {
                        Binding b;
                        b.name = Sym(q);
                        b.tok = q;
                        if (Is(q + 1, Tok::Colon)) {
                            size_t e = q + 2;
                            while (e < close && !Is(e, Tok::Comma)) e++;
                            b.type = Text(q + 2, e);
                        }
                        out.push_back(b);
                    }
                }
                k = close;
                continue;
            }
        }
        return out;
    }

    // In `if let P = EXPR {`, whether this `{` opens the body (not a struct literal).
    bool IsBodyBrace(size_t brace) const {
        if (brace == 0 || !IsIdent(brace - 1)) return true;
        const std::string n = Sym(brace - 1);
        return n.empty() || !std::isupper(static_cast<unsigned char>(n[0]));
    }

    // After `let` (also `if let` / `while let`): the pattern, `: T`, `= EXPR`.
    void ParseLet(size_t k, size_t end, std::vector<Binding> *out) const {
        size_t p = k;  // the pattern ends at a top-level `:`, `=` or `;`
        while (p < end && !Is(p, Tok::Colon) && !Is(p, Tok::Eq) && !Is(p, Tok::Semi)) {
            if (Is(p, Tok::OpenParen) || Is(p, Tok::OpenBracket) || Is(p, Tok::OpenBrace)) p = Partner(p);
            p++;
        }
        std::string type;
        size_t q = p;
        if (Is(p, Tok::Colon)) {
            q = p + 1;
            int angle = 0;
            while (q < doc.ntok && !(angle <= 0 && (Is(q, Tok::Eq) || Is(q, Tok::Semi)))) {
                if (Is(q, Tok::Lt)) angle++;
                else if (Is(q, Tok::Gt)) angle--;
                else if (Is(q, Tok::Shr)) angle -= 2;
                else if (Is(q, Tok::OpenParen) || Is(q, Tok::OpenBracket)) q = Partner(q);
                q++;
            }
            type = Text(p + 1, q);
        }
        size_t expr_lo = 0, expr_hi = 0;
        if (Is(q, Tok::Eq)) {
            expr_lo = q + 1;
            size_t e = expr_lo;
            while (e < doc.ntok && !Is(e, Tok::Semi) && !IsKw(e, Kw::Else) &&
                   !(Is(e, Tok::OpenBrace) && e > expr_lo && IsBodyBrace(e))) {
                if (Is(e, Tok::OpenParen) || Is(e, Tok::OpenBracket) || Is(e, Tok::OpenBrace)) e = Partner(e);
                e++;
            }
            expr_hi = e;
        }
        // Simple patterns: `x`, `mut x`, `ref x`, `Some(x)`, `Ok(x)`, `Err(e)`; others bind untyped names.
        size_t s = k;
        while (s < p && (IsKw(s, Kw::Mut) || IsKw(s, Kw::Ref))) s++;
        if (s + 1 == p && IsName(s)) {
            Binding b;
            b.name = Sym(s);
            b.tok = s;
            b.type = type;
            b.expr_lo = expr_lo;
            b.expr_hi = expr_hi;
            out->push_back(b);
            return;
        }
        if (IsIdent(s) && Is(s + 1, Tok::OpenParen) && Partner(s + 1) + 1 == p) {
            const std::string ctor = Sym(s);
            size_t inner = s + 2;
            while (inner < p && (IsKw(inner, Kw::Mut) || IsKw(inner, Kw::Ref))) inner++;
            if (IsName(inner) && inner + 1 == Partner(s + 1)) {
                Binding b;
                b.name = Sym(inner);
                b.tok = inner;
                b.expr_lo = expr_lo;
                b.expr_hi = expr_hi;
                b.unwrap = ctor == "Err" ? 2 : 1;
                out->push_back(b);
                return;
            }
        }
        for (size_t i = k; i < p; i++) {
            if (IsName(i) && !Is(i + 1, Tok::OpenParen) && !Is(i + 1, Tok::PathSep) && !Is(i + 1, Tok::OpenBrace) &&
                !(i > k && Is(i - 1, Tok::PathSep))) {
                const std::string n = Sym(i);
                if (!n.empty() && std::isupper(static_cast<unsigned char>(n[0]))) continue;  // a const / variant
                Binding b;
                b.name = n;
                b.tok = i;
                out->push_back(b);
            }
        }
    }

    const Binding *FindLocal(const std::vector<Binding> &locals, const std::string &name, size_t before) const {
        for (size_t i = locals.size(); i-- > 0;)
            if (locals[i].name == name && locals[i].tok < before) return &locals[i];
        return nullptr;
    }

    // -- Expression types --
    std::string ElementType(const std::string &t_in) const {
        const std::string t = ResolveAlias(t_in);
        const std::string head = TypeHead(t);
        const std::vector<std::string> args = TypeArgs(t);
        if (head == "HashMap" || head == "BTreeMap") return args.size() >= 2 ? "(" + args[0] + ", " + args[1] + ")" : "";
        if (head == "Range" || head == "RangeInclusive") return args.empty() ? "i32" : args[0];
        if (head == "str" || head == "Chars") return "char";
        if (!args.empty()) return args[0];
        return std::string();
    }

    std::string Unwrap(const std::string &t_in, int which = 1) const {
        const std::string t = ResolveAlias(t_in);
        const std::string head = TypeHead(t);
        const std::vector<std::string> args = TypeArgs(t);
        if (head == "Option" || head == "Result" || head == "Poll") {
            const size_t i = static_cast<size_t>(which - 1);
            return i < args.size() ? args[i] : std::string();
        }
        return std::string();
    }

    // The type of the expression ending at token `i` (tokens before `lo` are not part of it).
    std::string TypeEndingAt(size_t i, size_t lo, int depth = 0) const {
        if (depth > 24 || i >= doc.ntok || i < lo) return std::string();
        const rust::Token &t = doc.T(i);
        switch (t.kind) {
        case Tok::Question: return i > lo ? Unwrap(TypeEndingAt(i - 1, lo, depth + 1)) : std::string();
        case Tok::CloseParen: {
            const size_t open = Partner(i);
            if (open == i || open < lo) return std::string();
            if (open == lo || open == 0) return TypeOfParenthesized(open, i, depth);
            size_t j = open - 1;
            std::string turbofish;
            if (Is(j, Tok::Gt) || Is(j, Tok::Shr)) {  // name::<T>(...)
                int d = 0;
                size_t k = j;
                for (;; k--) {
                    if (Is(k, Tok::Gt)) d++;
                    else if (Is(k, Tok::Shr)) d += 2;
                    else if (Is(k, Tok::Lt)) d--;
                    else if (Is(k, Tok::Shl)) d -= 2;
                    if (d <= 0 || k == lo) break;
                }
                if (k >= lo + 2 && Is(k - 1, Tok::PathSep)) {
                    turbofish = Text(k + 1, j);
                    j = k - 2;
                } else {
                    return std::string();
                }
            }
            if (Is(j, Tok::Bang) && j > lo && IsIdent(j - 1)) return MacroType(Sym(j - 1), open, i, depth);
            if (!IsIdent(j)) return TypeOfParenthesized(open, i, depth);
            const std::string name = Sym(j);
            if (j >= lo + 2 && Is(j - 1, Tok::Dot)) {
                if (!turbofish.empty() &&
                    (name == "collect" || name == "parse" || name == "into" || name == "sum" || name == "product"))
                    return name == "parse" ? "Result<" + turbofish + ", _>" : turbofish;
                return MethodType(TypeEndingAt(j - 2, lo, depth + 1), name);
            }
            if (j >= lo + 2 && Is(j - 1, Tok::PathSep)) return PathCallType(PathBefore(j, lo), i);
            if (IsKw(j, Kw::SelfUpper)) return SelfType(j);
            if (!IsName(j)) return std::string();
            return BareCallType(name, open, i, depth);
        }
        case Tok::CloseBracket: {
            const size_t open = Partner(i);
            if (open >= lo + 2 && Is(open - 1, Tok::Bang) && IsIdent(open - 2) && Sym(open - 2) == "vec") {
                const std::string elem = FirstElemType(open, i, depth);
                return "Vec<" + (elem.empty() ? std::string("_") : elem) + ">";
            }
            if (open > lo && open > 0) {  // indexing
                const std::string base = ResolveAlias(TypeEndingAt(open - 1, lo, depth + 1));
                if (!base.empty()) {
                    const std::string head = TypeHead(base);
                    if (head == "HashMap" || head == "BTreeMap") {
                        const std::vector<std::string> a = TypeArgs(base);
                        return a.size() >= 2 ? a[1] : std::string();
                    }
                    if (head == "String" || head == "str") return "str";
                    return ElementType(base);
                }
                return std::string();
            }
            if (open >= lo) {
                const std::string elem = FirstElemType(open, i, depth);
                return elem.empty() ? std::string() : "[" + elem + "]";
            }
            return std::string();
        }
        case Tok::CloseBrace: {  // a struct literal
            const size_t open = Partner(i);
            if (open > lo && IsIdent(open - 1)) {
                const std::string n = Sym(open - 1);
                if (n == "Self") return SelfType(open - 1);
                if (!n.empty() && std::isupper(static_cast<unsigned char>(n[0]))) return n;
            }
            return std::string();
        }
        case Tok::Literal: {
            switch (t.lit) {
            case rust::LitKind::Str:
            case rust::LitKind::StrRaw: return "&str";
            case rust::LitKind::Integer: return t.suffix.empty() ? "i32" : std::string(t.suffix);
            case rust::LitKind::Float: return t.suffix.empty() ? "f64" : std::string(t.suffix);
            case rust::LitKind::Char: return "char";
            case rust::LitKind::Bool: return "bool";
            case rust::LitKind::Byte: return "u8";
            case rust::LitKind::ByteStr:
            case rust::LitKind::ByteStrRaw: return "&[u8]";
            default: return std::string();
            }
        }
        case Tok::Ident: {
            if (t.kw == Kw::True || t.kw == Kw::False) return "bool";
            if (i > lo && IsKw(i - 1, Kw::As)) return Sym(i);
            if (i >= lo + 2 && Is(i - 1, Tok::Dot)) {  // field access
                if (t.kw == Kw::Await) return std::string();
                const std::string recv = TypeEndingAt(i - 2, lo, depth + 1);
                if (recv.empty()) return std::string();
                for (const Member &m : Members(recv, Sym(i))) {
                    if (m.ref.item && m.ref.item->kind == ItemKind::Field) return MemberType(m);
                    if (m.vocab && m.vocab->kind == RustVocabKind::Field) return MemberType(m);
                }
                return std::string();
            }
            if (i >= lo + 2 && Is(i - 1, Tok::PathSep)) {  // Type::CONST, Enum::Variant
                const std::vector<std::string> segs = PathBefore(i, lo);
                if (segs.size() >= 2) {
                    std::string owner = segs[segs.size() - 2];
                    if (owner == "Self") owner = SelfType(i);
                    for (const Member &m : Members(owner, segs.back())) {
                        const std::string mt = MemberType(m);
                        if (!mt.empty()) return mt;
                    }
                    if (const Item *ti = TypeItem(owner))
                        if (ti->kind == ItemKind::Enum) return owner;
                }
                return std::string();
            }
            if (t.kw == Kw::SelfLower) return SelfType(i);
            if (!IsName(i)) return std::string();
            const std::vector<Binding> locals = LocalsAt(i);
            if (const Binding *b = FindLocal(locals, Sym(i), i)) return BindingType(*b, depth);
            for (const Ref &r : FreeByName(Sym(i))) {
                if (r.item->kind == ItemKind::Const || r.item->kind == ItemKind::Static) return r.item->type;
                if (r.item->kind == ItemKind::Struct) return r.item->name;  // a unit struct
            }
            return std::string();
        }
        default: return std::string();
        }
    }

    std::string BindingType(const Binding &b, int depth) const {
        std::string t = b.type;
        if (t.empty() && b.expr_hi > b.expr_lo && depth < 20) t = TypeEndingAt(b.expr_hi - 1, b.expr_lo, depth + 1);
        if (b.unwrap) t = Unwrap(t, b.unwrap);
        if (b.iter) t = ElementType(t);  // `for x in v` / `v.iter()`: the element of v
        return t;
    }

    std::string SelfType(size_t tok) const {
        const Item *fn = EnclosingFn(tok);
        if (fn && !fn->owner.empty()) return fn->owner;
        const int line = doc.LineOf(doc.T(tok).span.lo);  // in an impl block outside a fn
        const Item *best = nullptr;
        for (const Item &it : doc.items->items)
            if (it.kind == ItemKind::Impl && it.start_line <= line && line <= it.end_line) best = &it;
        return best ? best->name : std::string();
    }

    // The path segments ending at identifier token j (`a::b::c` -> {a, b, c}); generic args skipped.
    std::vector<std::string> PathBefore(size_t j, size_t lo) const {
        std::vector<std::string> segs;
        segs.push_back(Sym(j));
        size_t k = j;
        while (k >= lo + 2 && Is(k - 1, Tok::PathSep)) {
            size_t p = k - 2;
            if (Is(p, Tok::Gt) || Is(p, Tok::Shr)) {  // Vec::<T>::new
                int d = 0;
                for (;; p--) {
                    if (Is(p, Tok::Gt)) d++;
                    else if (Is(p, Tok::Shr)) d += 2;
                    else if (Is(p, Tok::Lt)) d--;
                    if (d <= 0 || p <= lo) break;
                }
                if (p >= lo + 2 && Is(p - 1, Tok::PathSep)) {
                    p -= 2;
                } else {
                    break;
                }
            }
            if (!IsIdent(p)) break;
            segs.insert(segs.begin(), Sym(p));
            k = p;
        }
        return segs;
    }

    std::string TypeOfParenthesized(size_t open, size_t close, int depth) const {
        if (close <= open + 1) return "()";
        for (size_t k = open + 1; k < close; k++) {  // a tuple when there is a top-level comma
            if (Is(k, Tok::OpenParen) || Is(k, Tok::OpenBracket) || Is(k, Tok::OpenBrace)) {
                k = Partner(k);
                continue;
            }
            if (Is(k, Tok::Comma)) return std::string();
        }
        return TypeEndingAt(close - 1, open + 1, depth + 1);
    }

    std::string FirstElemType(size_t open, size_t close, int depth) const {
        size_t e = open + 1;
        while (e < close && !Is(e, Tok::Comma) && !Is(e, Tok::Semi)) {
            if (Is(e, Tok::OpenParen) || Is(e, Tok::OpenBracket) || Is(e, Tok::OpenBrace)) e = Partner(e);
            e++;
        }
        if (e <= open + 1) return std::string();
        return TypeEndingAt(e - 1, open + 1, depth + 1);
    }

    std::string MacroType(const std::string &name, size_t open, size_t close, int depth) const {
        if (name == "format") return "String";
        if (name == "vec") {
            const std::string elem = FirstElemType(open, close, depth);
            return "Vec<" + (elem.empty() ? std::string("_") : elem) + ">";
        }
        if (name == "matches" || name == "cfg") return "bool";
        if (name == "line" || name == "column") return "u32";
        if (name == "file" || name == "stringify" || name == "concat" || name == "env" || name == "include_str")
            return "&str";
        return std::string();
    }

    std::string MethodType(const std::string &recv, const std::string &name) const {
        if (recv.empty()) return std::string();
        for (const Member &m : Members(recv, name)) {
            if (m.ref.item && !IsFnKind(m.ref.item->kind)) continue;
            if (m.vocab && m.vocab->kind != RustVocabKind::Method && m.vocab->kind != RustVocabKind::AssocFn) continue;
            const std::string t = MemberType(m);
            if (!t.empty()) return t;
        }
        if (name == "clone" || name == "to_owned" || name == "as_ref" || name == "borrow") return NormType(recv);
        if (name == "to_string") return "String";
        return std::string();
    }

    std::string PathCallType(const std::vector<std::string> &segs, size_t close) const {
        if (segs.size() < 2) return std::string();
        const std::string fn = segs.back();
        std::string owner = segs[segs.size() - 2];
        if (owner == "Self") owner = SelfType(close);
        for (const Member &m : Members(owner, fn)) {
            if (m.ref.item && m.ref.item->kind == ItemKind::Variant) return owner;
            if (m.vocab && m.vocab->kind == RustVocabKind::Variant) return owner;
            const std::string t = MemberType(m);
            if (!t.empty()) return t;
        }
        if (const Item *ti = TypeItem(owner))
            if (ti->kind == ItemKind::Enum) return owner;  // a tuple variant
        for (const Ref &r : FreeByName(fn))  // a module path: a free fn
            if (IsFnKind(r.item->kind)) return r.item->type.empty() ? "()" : r.item->type;
        const RustVocabEntry *e = RustVocabFind(JoinPath(segs, 0, segs.size()));  // std::fs::read_to_string
        if (!e) {
            const std::string base = VocabPath(segs[0]);
            if (!base.empty()) e = RustVocabFind(base + "::" + JoinPath(segs, 1, segs.size()));
        }
        if (e && (e->kind == RustVocabKind::Fn || e->kind == RustVocabKind::AssocFn)) {
            const std::string t = SignatureReturn(e->signature);
            std::map<std::string, std::string> m;
            m["Self"] = owner;
            return Subst(t.empty() ? "()" : t, m);
        }
        return std::string();
    }

    std::string BareCallType(const std::string &name, size_t open, size_t close, int depth) const {
        if (name == "Some") {
            const std::string inner = TypeOfParenthesized(open, close, depth);
            return "Option<" + (inner.empty() ? std::string("_") : inner) + ">";
        }
        if (name == "Ok") {
            const std::string inner = TypeOfParenthesized(open, close, depth);
            return "Result<" + (inner.empty() ? std::string("_") : inner) + ", _>";
        }
        if (name == "Err") return "Result<_, _>";
        for (const Ref &r : FreeByName(name)) {
            if (IsFnKind(r.item->kind)) return r.item->type.empty() ? "()" : r.item->type;
            if (r.item->kind == ItemKind::Struct) return r.item->name;  // a tuple struct
        }
        const auto u = doc.items->uses.find(name);  // a use-imported std fn
        if (u != doc.items->uses.end())
            if (const RustVocabEntry *e = RustVocabFind(u->second))
                if (e->kind == RustVocabKind::Fn) return SignatureReturn(e->signature);
        if (!name.empty() && std::isupper(static_cast<unsigned char>(name[0]))) return name;
        return std::string();
    }

    // The first token of the expression holding token i (bounds the backwards scans).
    size_t StatementStart(size_t i) const {
        size_t k = i;
        while (k > 0) {
            const rust::Token &t = doc.T(k - 1);
            if (t.kind == Tok::Semi || t.kind == Tok::OpenBrace || t.kind == Tok::CloseBrace) break;
            if (t.kind == Tok::CloseParen || t.kind == Tok::CloseBracket) {
                const size_t p = Partner(k - 1);
                if (p < k - 1) {
                    k = p;
                    continue;
                }
            }
            if (t.kind == Tok::OpenParen || t.kind == Tok::OpenBracket || t.kind == Tok::Comma || t.kind == Tok::Eq ||
                t.kind == Tok::FatArrow)
                break;
            k--;
        }
        return k;
    }

    // -- Resolving the name under the cursor --
    struct Resolved {
        std::vector<Member> members;                // members of a type (or found by name)
        std::vector<Ref> items;                     // free items
        std::vector<const RustVocabEntry *> vocab;  // std items, keywords, macros
        std::vector<Binding> locals;
        int local = -1;  // index into locals
        std::string local_type;
        bool guessed = false;  // members found by name only (the receiver's type unknown)
        bool empty() const { return members.empty() && items.empty() && vocab.empty() && local < 0; }
    };

    void MembersByName(const std::string &name, Resolved *r, size_t limit) const {
        for (const Item &it : doc.items->items)
            if (!it.owner.empty() && it.name == name && it.kind != ItemKind::AssocType && r->members.size() < limit) {
                Member m;
                m.ref = {&it, doc.items.get()};
                m.owner = it.owner;
                r->members.push_back(m);
            }
        const auto f = tables.member_by_name.find(name);
        if (f != tables.member_by_name.end())
            for (const Ref &ref : f->second)
                if (!Shadowed(ref) && ref.item->kind != ItemKind::AssocType && r->members.size() < limit) {
                    Member m;
                    m.ref = ref;
                    m.owner = ref.item->owner;
                    r->members.push_back(m);
                }
        r->guessed = true;
    }

    Resolved ResolveAt(size_t i) const {
        Resolved r;
        if (!IsIdent(i)) return r;
        const rust::Token &t = doc.T(i);
        const std::string name = Sym(i);
        if (!IsName(i) && t.kw != Kw::SelfLower && t.kw != Kw::SelfUpper && t.kw != Kw::Crate &&
            t.kw != Kw::Super) {
            if (const RustVocabEntry *k = RustVocabKeyword(name)) r.vocab.push_back(k);
            return r;
        }
        if (Is(i + 1, Tok::Bang) && !(i > 0 && Is(i - 1, Tok::Dot))) {  // a macro call
            for (const Ref &f : FreeByName(name))
                if (f.item->kind == ItemKind::Macro) r.items.push_back(f);
            if (r.items.empty())
                if (const RustVocabEntry *m = RustVocabMacro(name)) r.vocab.push_back(m);
            return r;
        }
        if (i >= 2 && Is(i - 1, Tok::Dot)) {
            const std::string recv = TypeEndingAt(i - 2, StatementStart(i - 1));
            if (!recv.empty()) r.members = Members(recv, name);
            if (r.members.empty()) MembersByName(name, &r, 8);
            return r;
        }
        if (i >= 2 && Is(i - 1, Tok::PathSep)) {
            ResolvePath(PathBefore(i, 0), i, &r);
            return r;
        }
        // A declaration's own name.
        const int line = doc.LineOf(t.span.lo), col = doc.ColOf(t.span.lo);
        for (const Item &it : doc.items->items) {
            if (it.line == line && it.col == col && it.kind != ItemKind::Impl) {
                if (it.owner.empty()) {
                    r.items.push_back({&it, doc.items.get()});
                } else {
                    Member m;
                    m.ref = {&it, doc.items.get()};
                    m.owner = it.owner;
                    r.members.push_back(m);
                }
                return r;
            }
        }
        if (t.kw == Kw::SelfUpper) {
            const std::string st = SelfType(i);
            for (const Ref &f : FreeByName(st))
                if (IsTypeKind(f.item->kind)) r.items.push_back(f);
            return r;
        }
        r.locals = LocalsAt(i + 1);
        if (const Binding *b = FindLocal(r.locals, name, i + 1)) {
            r.local = static_cast<int>(b - r.locals.data());
            r.local_type = BindingType(*b, 0);
            return r;
        }
        if (t.kw == Kw::SelfLower || t.kw == Kw::Crate || t.kw == Kw::Super) return r;
        ResolveName(name, &r);
        return r;
    }

    // A bare name: the document's items, the workspace's, then std (uses, prelude, primitives).
    void ResolveName(const std::string &name, Resolved *r) const {
        for (const Ref &f : FreeByName(name)) r->items.push_back(f);
        std::stable_sort(r->items.begin(), r->items.end(), [&](const Ref &a, const Ref &b) { return Rank(a) < Rank(b); });
        if (r->items.size() > 6) r->items.resize(6);
        if (!r->items.empty()) return;
        const std::string vp = VocabPath(name);
        if (!vp.empty()) {
            for (const RustVocabEntry *e : RustVocabFindAll(vp)) r->vocab.push_back(e);
            if (!r->vocab.empty()) return;
        }
        for (const RustVocabPreludeName *p : RustVocabPreludeFind(name, 2021)) {
            if (const RustVocabEntry *e = RustVocabFind(p->path)) {
                r->vocab.push_back(e);
                return;
            }
        }
    }

    // Lower is better: the document, items its globs/uses import, other public items, private ones.
    int Rank(const Ref &r) const {
        if (FromDoc(r)) return 0;
        for (const std::string &g : doc.items->globs)
            if (r.item->module == g || r.file->crate == g) return 1;
        for (const auto &u : doc.items->uses)
            if (u.first == r.item->name && TypeHead(u.second) == r.item->name) return 1;
        if (!r.item->is_pub) return 3;
        return 2;
    }

    void ResolvePath(const std::vector<std::string> &segs, size_t tok, Resolved *r) const {
        if (segs.empty()) return;
        const std::string last = segs.back();
        if (segs.size() < 2) {
            ResolveName(last, r);
            return;
        }
        std::string owner = segs[segs.size() - 2];
        if (owner == "Self") owner = SelfType(tok);
        const bool owner_is_module = tables.crates.count(owner) || IsModuleName(owner);
        if (!owner_is_module) {  // a type's member
            r->members = Members(owner, last);
            if (!r->members.empty()) return;
        }
        const std::string want = JoinPath(segs, 0, segs.size() - 1);  // a module's item
        for (const Ref &f : FreeByName(last)) {
            const std::string &mod = f.item->module;
            const bool suffix =
                mod.size() >= want.size() && mod.compare(mod.size() - want.size(), std::string::npos, want) == 0;
            if (suffix || IsModuleName(segs[0]) || f.file->crate == segs[0]) r->items.push_back(f);
        }
        if (!r->items.empty()) return;
        std::vector<const RustVocabEntry *> v = RustVocabFindAll(JoinPath(segs, 0, segs.size()));  // std
        if (v.empty()) {
            const std::string base = VocabPath(segs[0]);
            if (!base.empty()) v = RustVocabFindAll(base + "::" + JoinPath(segs, 1, segs.size()));
        }
        for (const RustVocabEntry *e : v) r->vocab.push_back(e);
    }

    // -- Rendering --
    static std::string Context(const Item &it) {
        std::string ctx = it.module;
        if (!it.owner.empty()) ctx += (ctx.empty() ? "" : "::") + it.owner;
        if (!it.trait.empty() && it.trait != it.owner) ctx += " (impl " + it.trait + ")";
        return ctx;
    }

    static std::string Hover(const Member &m) {
        if (m.ref.item) return Hover(m.ref);
        if (!m.vocab) return std::string();
        std::string out = "```rust\n" + std::string(m.vocab->path) + "\n" + m.vocab->signature + "\n```";
        if (m.vocab->doc[0]) out += "\n\n" + std::string(m.vocab->doc);
        return out;
    }

    static std::string Hover(const Ref &r) {
        const Item &it = *r.item;
        std::string out = "```rust\n";
        const std::string ctx = Context(it);
        if (!ctx.empty()) out += ctx + "\n";
        out += it.signature + "\n```";
        if (!it.doc.empty()) out += "\n\n" + it.doc;
        return out;
    }

    static std::string Hover(const RustVocabEntry *e) {
        std::string out = "```rust\n";
        if (e->kind != RustVocabKind::Keyword) out += std::string(e->path) + "\n";
        out += std::string(e->signature) + "\n```";
        if (e->doc[0]) out += "\n\n" + std::string(e->doc);
        return out;
    }
};

RustLspKind CompletionKind(ItemKind k) {
    switch (k) {
    case ItemKind::Module: return RustLspKind::Module;
    case ItemKind::Struct:
    case ItemKind::Union: return RustLspKind::Struct;
    case ItemKind::Enum: return RustLspKind::Enum;
    case ItemKind::Trait: return RustLspKind::Interface;
    case ItemKind::Fn:
    case ItemKind::AssocFn:
    case ItemKind::Macro: return RustLspKind::Function;
    case ItemKind::Method: return RustLspKind::Method;
    case ItemKind::Const:
    case ItemKind::Static:
    case ItemKind::AssocConst: return RustLspKind::Constant;
    case ItemKind::TypeAlias:
    case ItemKind::AssocType: return RustLspKind::TypeParameter;
    case ItemKind::Field: return RustLspKind::Field;
    case ItemKind::Variant: return RustLspKind::EnumMember;
    case ItemKind::Impl: return RustLspKind::Class;
    }
    return RustLspKind::Text;
}

RustLspKind CompletionKind(RustVocabKind k) {
    switch (k) {
    case RustVocabKind::Module: return RustLspKind::Module;
    case RustVocabKind::Struct:
    case RustVocabKind::Union:
    case RustVocabKind::Primitive: return RustLspKind::Struct;
    case RustVocabKind::Enum: return RustLspKind::Enum;
    case RustVocabKind::Variant: return RustLspKind::EnumMember;
    case RustVocabKind::Trait: return RustLspKind::Interface;
    case RustVocabKind::Fn:
    case RustVocabKind::AssocFn:
    case RustVocabKind::Macro: return RustLspKind::Function;
    case RustVocabKind::Method: return RustLspKind::Method;
    case RustVocabKind::AssocConst:
    case RustVocabKind::Const:
    case RustVocabKind::Static: return RustLspKind::Constant;
    case RustVocabKind::Keyword: return RustLspKind::Keyword;
    case RustVocabKind::Field: return RustLspKind::Field;
    default: return RustLspKind::Text;
    }
}

RustLspSymbolKind SymbolKind(ItemKind k) {
    switch (k) {
    case ItemKind::Module: return RustLspSymbolKind::Module;
    case ItemKind::Struct:
    case ItemKind::Union: return RustLspSymbolKind::Struct;
    case ItemKind::Enum: return RustLspSymbolKind::Enum;
    case ItemKind::Trait: return RustLspSymbolKind::Interface;
    case ItemKind::Impl: return RustLspSymbolKind::Object;
    case ItemKind::Fn:
    case ItemKind::AssocFn:
    case ItemKind::Macro: return RustLspSymbolKind::Function;
    case ItemKind::Method: return RustLspSymbolKind::Method;
    case ItemKind::Const:
    case ItemKind::Static:
    case ItemKind::AssocConst: return RustLspSymbolKind::Constant;
    case ItemKind::TypeAlias:
    case ItemKind::AssocType: return RustLspSymbolKind::TypeParameter;
    case ItemKind::Field: return RustLspSymbolKind::Field;
    case ItemKind::Variant: return RustLspSymbolKind::EnumMember;
    }
    return RustLspSymbolKind::Variable;
}

// The identifier token under (or ending at) the cursor, or doc.ntok.
size_t IdentAt(const RustLspDocument &doc, int line, int col) {
    const uint32_t off = doc.Offset(line, col);
    const auto &toks = doc.lex.tokens;
    auto it = std::upper_bound(toks.begin(), toks.begin() + static_cast<long>(doc.ntok), off,
                               [](uint32_t o, const rust::Token &t) { return o < t.span.lo; });
    if (it == toks.begin()) return doc.ntok;
    --it;
    const size_t i = static_cast<size_t>(it - toks.begin());
    if (doc.T(i).kind == Tok::Ident && off <= doc.T(i).span.hi) return i;
    return doc.ntok;
}

std::string ImplLabel(const Item &it) { return "impl " + (it.trait.empty() ? std::string() : it.trait + " for ") + it.name; }

std::vector<std::string> Words(const RustLspDocument &doc, const std::string &prefix, int line, int start) {
    std::set<std::string> words;
    for (size_t li = 0; li < doc.lines.size(); li++) {
        const std::string &l = doc.lines[li];
        for (size_t i = 0; i < l.size();) {
            if (!IsWordChar(l[i]) || std::isdigit(static_cast<unsigned char>(l[i]))) {
                i++;
                continue;
            }
            size_t j = i;
            while (j < l.size() && IsWordChar(l[j])) j++;
            const bool at_cursor = li == static_cast<size_t>(line) && static_cast<int>(i) == start;
            if (!at_cursor && l.compare(i, prefix.size(), prefix) == 0) words.insert(l.substr(i, j - i));
            i = j;
        }
    }
    return std::vector<std::string>(words.begin(), words.end());
}

std::vector<std::string> SplitLinesText(const std::string &text) {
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

}  // namespace

// --- Analysis ----------------------------------------------------------------------------------------

std::shared_ptr<const RustLspDocument> RustLspAnalyze(const std::vector<std::string> &lines, const std::string &path) {
    auto doc = std::make_shared<RustLspDocument>();
    doc->lines = lines.empty() ? std::vector<std::string>{""} : lines;
    doc->path = path.empty() ? std::string() : rustlsp::Canonical(path);
    for (size_t i = 0; i < doc->lines.size(); i++) {
        doc->line_starts.push_back(static_cast<uint32_t>(doc->text.size()));
        doc->text += doc->lines[i];
        if (i + 1 < doc->lines.size()) doc->text += '\n';
    }
    rust::LexOptions lo;
    doc->lex = rust::lex(doc->text, lo);
    doc->ntok = doc->lex.tokens.empty() ? 0 : doc->lex.tokens.size() - 1;
    std::string crate, module;
    if (!doc->path.empty()) rustlsp::CrateAndModule(doc->path, &crate, &module);
    doc->items = rustlsp::ExtractFile(doc->text, doc->path, crate, module);
    // Diagnostics: the parser's (rustc's messages) -- the first, and those rustc would also report.
    rust::ParseOptions po;
    const auto parsed = rust::parse_file(doc->text, po);
    for (const rust::Diagnostic &d : parsed->diagnostics) {
        if (d.after_fatal && !doc->diagnostics.empty()) continue;
        RustLspDiagnostic out;
        out.range.line = doc->LineOf(d.span.lo);
        out.range.col = doc->ColOf(d.span.lo);
        out.range.end_line = doc->LineOf(d.span.hi);
        out.range.end_col = doc->ColOf(d.span.hi);
        out.severity = RustLspSeverity::Error;
        out.code = "syntax-error";
        out.message = d.message;
        doc->diagnostics.push_back(out);
        if (doc->diagnostics.size() >= 20) break;
    }
    return doc;
}

void RustLspSetWorkspace(const std::vector<std::string> &roots) { rustlsp::SetWorkspace(roots); }
void RustLspEnsureIndexed(const std::string &file) { rustlsp::EnsureIndexedFor(file); }
void RustLspIndexFile(const std::string &path) { rustlsp::IndexFile(path); }
size_t RustLspIndexSize() { return IndexTables().count; }
std::string RustLspCargoCommand(const std::string &file, const std::string &verb) {
    return rustlsp::CargoCommand(file, verb);
}

std::vector<RustLspDiagnostic> RustLspDiagnostics(const RustLspDocument &doc) { return doc.diagnostics; }

std::string RustLspFormatDiagnostic(const std::string &path, const RustLspDiagnostic &d) {
    const char *sev = d.severity == RustLspSeverity::Error         ? "error"
                      : d.severity == RustLspSeverity::Warning     ? "warning"
                      : d.severity == RustLspSeverity::Information ? "info"
                                                                   : "hint";
    return path + ":" + std::to_string(d.range.line + 1) + ":" + std::to_string(d.range.col + 1) + ": " + sev + ": " +
           d.message + " [" + d.code + "]";
}

bool RustLspDiagnosticFails(const RustLspDiagnostic &d) {
    return d.severity == RustLspSeverity::Error || d.severity == RustLspSeverity::Warning;
}

// --- Completion ------------------------------------------------------------------------------------------

std::vector<RustLspCompletionItem> RustLspCompletions(const RustLspDocument &doc, int line, int col) {
    std::vector<RustLspCompletionItem> out;
    if (line < 0 || static_cast<size_t>(line) >= doc.lines.size()) return out;
    const std::string &cur = doc.lines[static_cast<size_t>(line)];
    col = std::max(0, std::min(col, static_cast<int>(cur.size())));
    int start = col;
    while (start > 0 && IsWordChar(cur[static_cast<size_t>(start - 1)])) start--;
    const std::string prefix = cur.substr(static_cast<size_t>(start), static_cast<size_t>(col - start));
    Ctx ctx(doc);
    std::set<std::string> seen;
    auto add = [&](const std::string &label, RustLspKind kind, const std::string &detail, const std::string &docs) {
        if (label.empty() || !StartsWithI(label, prefix) || out.size() >= 800) return;
        if (!seen.insert(label).second) return;
        RustLspCompletionItem it;
        it.label = label;
        it.insert_text = label;
        it.kind = kind;
        it.detail = detail;
        it.documentation = docs;
        it.replace_start = start;
        it.replace_end = col;
        out.push_back(std::move(it));
    };
    // `after_dot`: methods and fields; else (after `Type::`) the associated items, fields excluded.
    // Private items of another crate are left out.
    auto add_member = [&](const Member &m, bool after_dot) {
        if (m.ref.item) {
            const Item &it = *m.ref.item;
            if (after_dot && it.kind != ItemKind::Method && it.kind != ItemKind::Field) return;
            if (!after_dot && it.kind == ItemKind::Field) return;
            if (!it.is_pub && !ctx.FromDoc(m.ref) && m.ref.file->crate != doc.items->crate) return;
            add(it.name, CompletionKind(it.kind), it.signature, it.doc);
        } else if (m.vocab) {
            const RustVocabEntry *e = m.vocab;
            if (after_dot && e->kind != RustVocabKind::Method && e->kind != RustVocabKind::Field) return;
            if (e->deprecated) return;
            add(e->name, CompletionKind(e->kind), e->signature, e->doc);
        }
    };
    const char before = start > 0 ? cur[static_cast<size_t>(start - 1)] : '\0';
    const uint32_t word_off = doc.Offset(line, start);
    // After `.`: the receiver's methods and fields.
    if (before == '.' && !(start >= 2 && cur[static_cast<size_t>(start - 2)] == '.')) {
        const size_t dot = ctx.TokAtOffset(word_off - 1);
        if (dot < doc.ntok && doc.T(dot).kind == Tok::Dot && dot > 0) {
            const std::string recv = ctx.TypeEndingAt(dot - 1, ctx.StatementStart(dot));
            if (!recv.empty()) {
                const std::vector<Member> members = ctx.Members(recv);
                // The type's own methods and fields first, then its traits'.
                for (int pass = 0; pass < 2; pass++)
                    for (const Member &m : members) {
                        const bool via_trait = m.ref.item ? !m.ref.item->trait.empty() : false;
                        if (via_trait == (pass == 1)) add_member(m, true);
                    }
                if (!out.empty()) return out;
            }
        }
        for (const std::string &w : Words(doc, prefix, line, start)) add(w, RustLspKind::Text, "", "");
        return out;
    }
    // After `::`: a type's associated items, a module's items.
    if (before == ':' && start >= 2 && cur[static_cast<size_t>(start - 2)] == ':') {
        const size_t sep = ctx.TokAtOffset(word_off - 2);
        if (sep < doc.ntok && doc.T(sep).kind == Tok::PathSep && sep > 0 && ctx.IsIdent(sep - 1)) {
            const std::vector<std::string> segs = ctx.PathBefore(sep - 1, 0);
            std::string owner = segs.back();
            if (owner == "Self") owner = ctx.SelfType(sep);
            if (!ctx.tables.crates.count(owner) && !IsModuleName(owner)) {
                const std::vector<Member> members = ctx.Members(owner);
                for (int pass = 0; pass < 2; pass++)  // the type's own items first, then its traits'
                    for (const Member &m : members) {
                        const bool via_trait = m.ref.item ? !m.ref.item->trait.empty() : false;
                        if (via_trait == (pass == 1)) add_member(m, false);
                    }
            }
            if (out.empty()) {  // a module path: the workspace's items in it, else std's
                std::string want = JoinPath(segs, 0, segs.size());
                if (IsModuleName(segs[0]) && segs[0] != "std" && segs[0] != "core" && segs[0] != "alloc")
                    want = doc.items->crate + (segs.size() > 1 ? "::" + JoinPath(segs, 1, segs.size()) : "");
                const auto f = ctx.tables.by_module.find(want);
                if (f != ctx.tables.by_module.end())
                    for (const Ref &r : f->second)
                        if ((r.item->is_pub || r.file->crate == doc.items->crate) && !ctx.Shadowed(r))
                            add(r.item->name, CompletionKind(r.item->kind), r.item->signature, r.item->doc);
                for (const Item &it : doc.items->items)
                    if (it.owner.empty() && it.kind != ItemKind::Impl && it.module == want)
                        add(it.name, CompletionKind(it.kind), it.signature, it.doc);
                std::string vp = RustVocabCanonicalPath(JoinPath(segs, 0, segs.size()));
                if (vp.empty()) vp = JoinPath(segs, 0, segs.size());
                for (const RustVocabModuleMember &mm : RustVocabModuleMembers(vp))
                    if (!mm.entry->deprecated)
                        add(std::string(mm.name), CompletionKind(mm.entry->kind), mm.entry->signature, mm.entry->doc);
            }
            return out;
        }
    }
    if (before == '\'') return out;  // lifetimes
    // A bare name: locals, the document's items, imported items, the prelude, keywords, macros.
    std::vector<Binding> locals = ctx.LocalsAt(ctx.TokAtOffset(word_off));
    std::reverse(locals.begin(), locals.end());
    for (const Binding &b : locals) add(b.name, RustLspKind::Variable, b.type, "");
    for (const Item &it : doc.items->items)
        if (it.owner.empty() && it.kind != ItemKind::Impl) add(it.name, CompletionKind(it.kind), it.signature, it.doc);
    for (const auto &u : doc.items->uses) {
        const std::vector<Ref> refs = ctx.FreeByName(TypeHead(u.second));
        if (!refs.empty()) {
            add(u.first, CompletionKind(refs[0].item->kind), refs[0].item->signature, refs[0].item->doc);
        } else if (const RustVocabEntry *e = RustVocabFind(u.second)) {
            add(u.first, CompletionKind(e->kind), e->signature, e->doc);
        }
    }
    if (!prefix.empty()) {
        for (const std::string &g : doc.items->globs) {
            const auto f = ctx.tables.by_module.find(g);
            if (f != ctx.tables.by_module.end())
                for (const Ref &r : f->second)
                    if (r.item->is_pub && !ctx.Shadowed(r))
                        add(r.item->name, CompletionKind(r.item->kind), r.item->signature, r.item->doc);
            const std::string vp = RustVocabCanonicalPath(g);
            if (!vp.empty())
                for (const RustVocabModuleMember &mm : RustVocabModuleMembers(vp))
                    add(std::string(mm.name), CompletionKind(mm.entry->kind), mm.entry->signature, mm.entry->doc);
        }
        for (const RustVocabPreludeName *p : RustVocabPrelude(2021)) {
            if (p->kind == RustVocabKind::Derive) continue;
            const RustVocabEntry *e = RustVocabFind(p->path);
            add(p->name, CompletionKind(p->kind), e ? e->signature : "", e ? e->doc : "");
        }
        for (const RustVocabEntry *e : RustVocabKeywords()) {
            const std::string kw = e->name;  // a keyword's word is its name (its path is "")
            const Kw k = rust::kw_lookup(kw);
            if (k != Kw::None && rust::kw_is_used_keyword(k, rust::Edition::E2021)) add(kw, RustLspKind::Keyword, "", e->doc);
        }
        for (const RustVocabEntry *e : RustVocabMacros()) {
            if (!e->in_prelude) continue;
            const std::string p = e->path;
            const size_t c = p.rfind(':');
            add(c == std::string::npos ? p : p.substr(c + 1), RustLspKind::Function, e->signature, e->doc);
        }
    }
    return out;
}

// --- Hover / signature help --------------------------------------------------------------------------------

RustLspHoverInfo RustLspHover(const RustLspDocument &doc, int line, int col) {
    RustLspHoverInfo info;
    const size_t i = IdentAt(doc, line, col);
    if (i >= doc.ntok) return info;
    Ctx ctx(doc);
    const Ctx::Resolved r = ctx.ResolveAt(i);
    std::string text;
    if (r.local >= 0) {
        const Binding &b = r.locals[static_cast<size_t>(r.local)];
        text = "```rust\nlet " + b.name + (r.local_type.empty() ? std::string() : ": " + r.local_type) + "\n```";
    } else if (!r.members.empty()) {
        const size_t n = r.guessed ? std::min<size_t>(r.members.size(), 4) : 1;
        for (size_t k = 0; k < n; k++) text += (k ? "\n\n---\n\n" : "") + Ctx::Hover(r.members[k]);
    } else if (!r.items.empty()) {
        text = Ctx::Hover(r.items[0]);
    } else if (!r.vocab.empty()) {
        text = Ctx::Hover(r.vocab[0]);
    }
    if (text.empty()) return info;
    info.found = true;
    info.text = text;
    info.range = doc.RangeOfTok(i);
    return info;
}

RustLspSignatureHelp RustLspSignatureAt(const RustLspDocument &doc, int line, int col) {
    RustLspSignatureHelp sh;
    Ctx ctx(doc);
    const size_t first = ctx.TokAtOffset(doc.Offset(line, col));  // the first token at/after the cursor
    int commas = 0;
    size_t open = doc.ntok;
    for (size_t k = first; k-- > 0;) {
        const rust::Token &t = doc.T(k);
        if (t.kind == Tok::CloseParen || t.kind == Tok::CloseBracket || t.kind == Tok::CloseBrace) {
            const size_t p = ctx.Partner(k);
            if (p < k) {
                k = p;
                continue;
            }
        }
        if (t.kind == Tok::OpenParen) {
            open = k;
            break;
        }
        if (t.kind == Tok::Comma) commas++;
        if (t.kind == Tok::OpenBrace || t.kind == Tok::Semi || t.kind == Tok::OpenBracket) return sh;
    }
    if (open >= doc.ntok || open == 0) return sh;
    size_t callee = open - 1;
    if (ctx.Is(callee, Tok::Gt) || ctx.Is(callee, Tok::Shr)) {  // a turbofish
        int d = 0;
        for (size_t k = callee;; k--) {
            if (ctx.Is(k, Tok::Gt)) d++;
            else if (ctx.Is(k, Tok::Shr)) d += 2;
            else if (ctx.Is(k, Tok::Lt)) d--;
            if (d <= 0 || k == 0) {
                callee = k >= 2 ? k - 2 : 0;
                break;
            }
        }
    }
    if (!ctx.IsIdent(callee)) return sh;
    const Ctx::Resolved r = ctx.ResolveAt(callee);
    std::string sig, docs;
    std::vector<std::string> params;
    auto from_item = [&](const Item &it) {
        sig = it.signature;
        docs = it.doc;
        for (const rustlsp::Param &p : it.params) params.push_back(p.text);
    };
    if (!r.members.empty() && r.members[0].ref.item) {
        from_item(*r.members[0].ref.item);
    } else if (!r.members.empty() && r.members[0].vocab) {
        sig = r.members[0].vocab->signature;
        docs = r.members[0].vocab->doc;
        params = SignatureParams(sig);
    } else if (!r.items.empty()) {
        from_item(*r.items[0].item);
    } else if (!r.vocab.empty()) {
        sig = r.vocab[0]->signature;
        docs = r.vocab[0]->doc;
        params = SignatureParams(sig);
    }
    if (sig.empty() || sig.find('(') == std::string::npos) return sh;
    sh.found = true;
    sh.label = sig;
    sh.params = params;
    sh.documentation = docs;
    sh.active_param = params.empty() ? 0 : std::min(commas, static_cast<int>(params.size()) - 1);
    return sh;
}

// --- Navigation -------------------------------------------------------------------------------------------

std::vector<RustLspLocation> RustLspDefinition(const RustLspDocument &doc, int line, int col) {
    std::vector<RustLspLocation> out;
    const size_t i = IdentAt(doc, line, col);
    if (i >= doc.ntok) return out;
    Ctx ctx(doc);
    const Ctx::Resolved r = ctx.ResolveAt(i);
    auto add_item = [&](const Ref &ref) {
        RustLspLocation loc;
        loc.path = ctx.FromDoc(ref) ? std::string() : ref.file->path;
        loc.range.line = loc.range.end_line = ref.item->line;
        loc.range.col = ref.item->col;
        loc.range.end_col = ref.item->col + static_cast<int>(ref.item->name.size());
        out.push_back(loc);
    };
    if (r.local >= 0) {
        RustLspLocation loc;
        loc.range = doc.RangeOfTok(r.locals[static_cast<size_t>(r.local)].tok);
        out.push_back(loc);
        return out;
    }
    for (const Member &m : r.members) {
        if (m.ref.item) add_item(m.ref);
        if (!r.guessed && !out.empty()) break;
    }
    if (out.empty() && !r.items.empty()) add_item(r.items[0]);
    return out;
}

std::vector<RustLspReference> RustLspReferences(const RustLspDocument &doc, int line, int col) {
    std::vector<RustLspReference> out;
    const size_t i = IdentAt(doc, line, col);
    if (i >= doc.ntok) return out;
    Ctx ctx(doc);
    if (!ctx.IsName(i) && doc.T(i).kw != Kw::SelfLower) return out;
    const std::string name = ctx.Sym(i);
    size_t lo = 0, hi = doc.ntok;  // a local: only within its fn
    const Item *fn = nullptr;
    const std::vector<Binding> locals = ctx.LocalsAt(i + 1, &fn);
    const Binding *b = ctx.FindLocal(locals, name, i + 1);
    if (b && fn) {
        lo = ctx.TokAtOffset(doc.Offset(fn->start_line, 0));
        hi = ctx.TokAtOffset(doc.Offset(fn->end_line + 1, 0));
        if (static_cast<size_t>(fn->end_line + 1) >= doc.lines.size()) hi = doc.ntok;
    }
    std::set<std::pair<int, int>> defs;
    for (const Item &it : doc.items->items) defs.insert({it.line, it.col});
    for (size_t k = lo; k < hi && k < doc.ntok; k++) {
        if (doc.T(k).kind != Tok::Ident || doc.T(k).sym != name) continue;
        RustLspReference ref;
        ref.range = doc.RangeOfTok(k);
        ref.is_definition = defs.count({ref.range.line, ref.range.col}) > 0 || (b && b->tok == k);
        out.push_back(ref);
    }
    return out;
}

RustLspRenameTarget RustLspPrepareRename(const RustLspDocument &doc, int line, int col) {
    RustLspRenameTarget t;
    const size_t i = IdentAt(doc, line, col);
    if (i >= doc.ntok) return t;
    Ctx ctx(doc);
    if (!ctx.IsName(i)) return t;
    t.found = true;
    t.range = doc.RangeOfTok(i);
    t.placeholder = ctx.Sym(i);
    return t;
}

std::vector<RustLspTextEdit> RustLspRename(const RustLspDocument &doc, int line, int col, const std::string &new_name,
                                           std::string *error) {
    std::vector<RustLspTextEdit> edits;
    if (!RustLspPrepareRename(doc, line, col).found) {
        *error = "no name to rename here";
        return edits;
    }
    bool ok = !new_name.empty() && (std::isalpha(static_cast<unsigned char>(new_name[0])) || new_name[0] == '_');
    for (char c : new_name) ok = ok && IsWordChar(c);
    const Kw kw = rust::kw_lookup(new_name);
    if (!ok || new_name == "_" || (kw != Kw::None && rust::kw_is_reserved(kw, rust::Edition::E2021))) {
        *error = "'" + new_name + "' is not a valid Rust name";
        return edits;
    }
    for (const RustLspReference &r : RustLspReferences(doc, line, col)) {
        RustLspTextEdit e;
        e.range = r.range;
        e.new_text = new_name;
        edits.push_back(e);
    }
    return edits;
}

// --- Outline / folding -------------------------------------------------------------------------------------

std::vector<RustLspSymbol> RustLspSymbols(const RustLspDocument &doc) {
    std::vector<RustLspSymbol> out;
    std::vector<std::pair<int, int>> stack;  // (depth, index in out)
    for (const Item &it : doc.items->items) {
        RustLspSymbol s;
        s.name = it.kind == ItemKind::Impl ? ImplLabel(it) : it.name;
        if (it.name.empty()) continue;
        s.detail = it.kind == ItemKind::Impl ? std::string() : it.signature;
        if (s.detail.size() > 120) s.detail = s.detail.substr(0, 117) + "...";
        s.kind = SymbolKind(it.kind);
        s.range.line = it.start_line;
        s.range.end_line = it.end_line;
        s.range.end_col = static_cast<size_t>(it.end_line) < doc.lines.size()
                              ? static_cast<int>(doc.lines[static_cast<size_t>(it.end_line)].size())
                              : 0;
        s.sel_range.line = s.sel_range.end_line = it.line;
        s.sel_range.col = it.col;
        s.sel_range.end_col = it.col + (it.kind == ItemKind::Impl ? 4 : static_cast<int>(it.name.size()));
        while (!stack.empty() && stack.back().first >= it.depth) stack.pop_back();
        s.parent = stack.empty() ? -1 : stack.back().second;
        stack.emplace_back(it.depth, static_cast<int>(out.size()));
        out.push_back(std::move(s));
    }
    return out;
}

std::vector<RustLspFold> RustLspFolds(const RustLspDocument &doc) {
    std::vector<RustLspFold> out;
    for (size_t i = 0; i < doc.ntok; i++) {
        const Tok k = doc.T(i).kind;
        if (k != Tok::OpenBrace && k != Tok::OpenParen && k != Tok::OpenBracket) continue;
        const uint32_t p = doc.lex.partner[i];
        if (p == UINT32_MAX || p <= i) continue;
        const int a = doc.LineOf(doc.T(i).span.lo);
        const int b = doc.LineOf(doc.T(p).span.lo);
        if (b - 1 > a) out.push_back({a, b - 1, ""});
    }
    auto run = [&](bool (*pred)(const std::string &), const char *kind) {  // runs of comment / use lines
        int start = -1;
        for (size_t li = 0; li <= doc.lines.size(); li++) {
            const bool hit = li < doc.lines.size() && pred(Trim(doc.lines[li]));
            if (hit && start < 0) start = static_cast<int>(li);
            if (!hit && start >= 0) {
                if (static_cast<int>(li) - 1 > start) out.push_back({start, static_cast<int>(li) - 1, kind});
                start = -1;
            }
        }
    };
    run([](const std::string &t) { return t.rfind("//", 0) == 0; }, "comment");
    run([](const std::string &t) { return t.rfind("use ", 0) == 0 || t.rfind("pub use ", 0) == 0; }, "imports");
    std::sort(out.begin(), out.end(), [](const RustLspFold &x, const RustLspFold &y) {
        return x.start_line != y.start_line ? x.start_line < y.start_line : x.end_line > y.end_line;
    });
    return out;
}

std::vector<RustLspOutlineRow> RustLspOutline(const RustLspDocument &doc) {
    std::vector<RustLspOutlineRow> out;
    for (const Item &it : doc.items->items) {
        if (it.name.empty()) continue;
        RustLspOutlineRow r;
        r.kind = rustlsp::ItemKindName(it.kind);
        r.name = it.name;
        r.signature = it.signature;
        r.summary = Summary(it.doc);
        r.line = it.line;
        r.depth = it.depth;
        out.push_back(std::move(r));
    }
    return out;
}

// --- Documentation by name -------------------------------------------------------------------------------------

namespace {

std::string RenderItemDoc(const Ctx &ctx, const Ref &ref, bool with_members) {
    const Item &it = *ref.item;
    const std::string ctxname = Ctx::Context(it);
    std::string title = it.module;
    if (!it.owner.empty()) title += (title.empty() ? "" : "::") + it.owner;
    title += (title.empty() ? "" : "::") + it.name;
    std::string out = "### " + title + "\n\n```rust\n" + it.signature + "\n```\n";
    if (!it.trait.empty() && it.trait != it.owner && !it.owner.empty()) out += "\n(in `impl " + it.trait + "`)\n";
    if (!it.doc.empty()) out += "\n" + it.doc + "\n";
    (void)ctxname;
    if (with_members && IsTypeKind(it.kind) && it.kind != ItemKind::TypeAlias) {
        std::string list;
        std::set<std::string> traits;
        size_t n = 0;
        for (const Ref &m : ctx.MembersOfOwner(it.name)) {
            if (m.item->kind == ItemKind::AssocType) continue;
            if (!m.item->trait.empty() && m.item->trait != it.name) {
                traits.insert(m.item->trait);
                continue;
            }
            if (n++ >= 500) break;
            const std::string s = Summary(m.item->doc);
            list += "- `" + m.item->signature + "`" + (s.empty() ? std::string() : " -- " + s) + "\n";
        }
        for (const Ref &impl : ctx.ImplsOf(it.name))
            if (!impl.item->trait.empty()) traits.insert(impl.item->trait);
        if (!list.empty()) out += "\n**Members**\n\n" + list;
        if (!traits.empty()) {
            out += "\n**Implements:** ";
            bool first = true;
            for (const std::string &t : traits) {
                out += (first ? "`" : ", `") + t + "`";
                first = false;
            }
            out += "\n";
        }
    }
    return out;
}

std::string RenderVocabDoc(const RustVocabEntry *e) {
    const std::string title = std::string(e->path) + (e->name[0] ? std::string("::") + e->name : "");
    std::string out = "### " + title + "\n\n```rust\n" + e->signature + "\n```\n";
    if (e->doc[0]) out += "\n" + std::string(e->doc) + "\n";
    return out;
}

std::string RenderResolved(const Ctx &ctx, const Ctx::Resolved &r) {
    std::string out;
    if (r.local >= 0) {
        const Binding &b = r.locals[static_cast<size_t>(r.local)];
        out = "```rust\nlet " + b.name + (r.local_type.empty() ? std::string() : ": " + r.local_type) + "\n```\n";
        const std::string head = TypeHead(ctx.ResolveAlias(r.local_type));  // the type's own docs follow
        for (const Ref &f : ctx.FreeByName(head))
            if (IsTypeKind(f.item->kind)) {
                out += "\n" + RenderItemDoc(ctx, f, true);
                break;
            }
        return out;
    }
    const size_t n = r.guessed ? std::min<size_t>(r.members.size(), 8) : std::min<size_t>(r.members.size(), 1);
    for (size_t k = 0; k < n; k++) {
        const Member &m = r.members[k];
        std::string part;
        if (m.ref.item) {
            part = RenderItemDoc(ctx, m.ref, false);
        } else if (m.vocab) {
            part = RenderVocabDoc(m.vocab);
        }
        out += (out.empty() ? "" : "\n") + part;
    }
    for (size_t k = 0; k < r.items.size() && k < 6; k++)
        out += (out.empty() ? "" : "\n") + RenderItemDoc(ctx, r.items[k], true);
    for (size_t k = 0; k < r.vocab.size() && k < 3; k++) out += (out.empty() ? "" : "\n") + RenderVocabDoc(r.vocab[k]);
    return out;
}

}  // namespace

std::string RustLspDocFor(const std::string &name_in, const RustLspDocument *doc_in, int line) {
    std::string name = Trim(name_in);
    while (!name.empty() && (name.back() == '(' || name.back() == ')' || name.back() == '!' || name.back() == ':' ||
                             name.back() == '.'))
        name.pop_back();
    while (!name.empty() && (name.front() == ':' || name.front() == '.' || name.front() == '&')) name.erase(0, 1);
    // `recv.method` -> the method (a receiver variable is not a path); `Type.member` -> `Type::member`.
    const size_t dot = name.rfind('.');
    if (dot != std::string::npos) {
        const std::string head = name.substr(0, dot);
        const size_t hs = head.rfind(':');
        const std::string last_head = hs == std::string::npos ? head : head.substr(hs + 1);
        if (!last_head.empty() && std::islower(static_cast<unsigned char>(last_head[0]))) {
            name = name.substr(dot + 1);
        } else {
            for (size_t p; (p = name.find('.')) != std::string::npos;) name.replace(p, 1, "::");
        }
    }
    if (name.empty()) return std::string();
    std::shared_ptr<const RustLspDocument> empty;
    if (!doc_in) empty = RustLspAnalyze({""});
    const RustLspDocument &doc = doc_in ? *doc_in : *empty;
    Ctx ctx(doc);
    const std::vector<std::string> segs = SplitPath(name);
    // The occurrence on `line` first: it knows its receiver's type.
    if (doc_in && line >= 0 && static_cast<size_t>(line) < doc.lines.size()) {
        const std::string &last = segs.back();
        for (size_t i = ctx.TokAtOffset(doc.Offset(line, 0)); i < doc.ntok; i++) {
            if (doc.LineOf(doc.T(i).span.lo) != line) break;
            if (doc.T(i).kind != Tok::Ident || doc.T(i).sym != last) continue;
            const Ctx::Resolved r = ctx.ResolveAt(i);
            if (r.empty() || r.guessed) continue;
            const std::string out = RenderResolved(ctx, r);
            if (!out.empty()) return out;
        }
    }
    Ctx::Resolved r;
    if (segs.size() >= 2) {
        ctx.ResolvePath(segs, 0, &r);
    } else {
        for (const Ref &f : ctx.FreeByName(name)) r.items.push_back(f);  // free items, then members
        std::stable_sort(r.items.begin(), r.items.end(),
                         [&](const Ref &a, const Ref &b) { return ctx.Rank(a) < ctx.Rank(b); });
        if (r.items.empty()) ctx.MembersByName(name, &r, 64);
        if (r.items.empty() && r.members.empty()) {
            r.guessed = false;
            if (const RustVocabEntry *m = RustVocabMacro(name)) r.vocab.push_back(m);
            if (const RustVocabEntry *k = RustVocabKeyword(name)) r.vocab.push_back(k);
            if (r.vocab.empty()) ctx.ResolveName(name, &r);
        }
    }
    return RenderResolved(ctx, r);
}

// --- Formatting ------------------------------------------------------------------------------------------------


std::vector<RustLspTextEdit> RustLspFormat(const std::vector<std::string> &lines_in, int width, std::string *error,
                                           const std::string &path) {
    std::vector<RustLspTextEdit> edits;
    const std::vector<std::string> lines = lines_in.empty() ? std::vector<std::string>{""} : lines_in;
    std::string text;
    for (size_t i = 0; i < lines.size(); i++) {
        if (i) text += '\n';
        text += lines[i];
    }
    rustfmt::Options o;
    if (width > 0) o.width = width;
    if (!path.empty()) o = rustfmt::OptionsFor(path, std::string_view(text).substr(0, 4096), o);
    const rustfmt::Result r = rustfmt::Format(text, o);
    if (!r.ok) {
        *error = r.error_line > 0 ? "line " + std::to_string(r.error_line) + ": " + r.error : r.error;
        return edits;
    }
    if (r.text == text) return edits;
    // One edit over the changed lines: the common leading and trailing lines are kept.
    const std::vector<std::string> out = SplitLinesText(r.text);
    const size_t n = lines.size(), m = out.size();
    size_t a = 0;
    while (a < n && a < m && lines[a] == out[a]) a++;
    size_t b = 0;
    while (b < n - a && b < m - a && lines[n - 1 - b] == out[m - 1 - b]) b++;
    RustLspTextEdit e;
    std::string repl;
    if (a + b == n) {  // lines inserted before line a (or after the last line)
        for (size_t k = a; k < m - b; k++) repl += out[k] + "\n";
        if (a < n) {
            e.range.line = e.range.end_line = static_cast<int>(a);
            e.range.col = e.range.end_col = 0;
        } else {
            e.range.line = e.range.end_line = static_cast<int>(n - 1);
            e.range.col = e.range.end_col = static_cast<int>(lines[n - 1].size());
            repl = "\n" + repl.substr(0, repl.size() - 1);
        }
    } else if (a + b == m) {  // lines deleted
        if (b > 0) {
            e.range.line = static_cast<int>(a);
            e.range.end_line = static_cast<int>(n - b);
            e.range.col = e.range.end_col = 0;
        } else {
            e.range.line = static_cast<int>(a - 1);
            e.range.col = static_cast<int>(lines[a - 1].size());
            e.range.end_line = static_cast<int>(n - 1);
            e.range.end_col = static_cast<int>(lines[n - 1].size());
        }
    } else {
        e.range.line = static_cast<int>(a);
        e.range.col = 0;
        e.range.end_line = static_cast<int>(n - 1 - b);
        e.range.end_col = static_cast<int>(lines[n - 1 - b].size());
        for (size_t k = a; k < m - b; k++) repl += (k > a ? "\n" : "") + out[k];
    }
    e.new_text = repl;
    edits.push_back(e);
    return edits;
}
