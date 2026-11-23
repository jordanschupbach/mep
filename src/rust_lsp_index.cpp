// mep-rust-lsp's declarations and workspace index: see rust_lsp_index.h.
#include "rust_lsp_index.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <set>
#include <sstream>

#include "rust_lex.h"

namespace fs = std::filesystem;

namespace rustlsp {

const char *ItemKindName(ItemKind k) {
    switch (k) {
    case ItemKind::Module: return "mod";
    case ItemKind::Struct: return "struct";
    case ItemKind::Enum: return "enum";
    case ItemKind::Union: return "union";
    case ItemKind::Trait: return "trait";
    case ItemKind::Impl: return "impl";
    case ItemKind::Fn: return "fn";
    case ItemKind::Method: return "method";
    case ItemKind::AssocFn: return "fn";
    case ItemKind::Const: return "const";
    case ItemKind::Static: return "static";
    case ItemKind::TypeAlias: return "type";
    case ItemKind::AssocType: return "type";
    case ItemKind::AssocConst: return "const";
    case ItemKind::Macro: return "macro";
    case ItemKind::Field: return "field";
    case ItemKind::Variant: return "variant";
    }
    return "item";
}

// `where T: Clone,` before a body: the clause's trailing comma.
static std::string DropTrailingComma(std::string s) {
    if (!s.empty() && s.back() == ',') s.pop_back();
    return s;
}

std::string Collapse(const std::string &s) {
    std::string out;
    out.reserve(s.size());
    bool space = false;
    for (char c : s) {
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            space = true;
            continue;
        }
        if (space && !out.empty()) {
            const char prev = out.back();
            // No space after an opener, before a closer or a comma.
            if (prev != '(' && prev != '[' && c != ')' && c != ']' && c != ',') out += ' ';
        }
        space = false;
        out += c;
    }
    // `, )` from a trailing comma in a multi-line list.
    std::string tidy;
    tidy.reserve(out.size());
    for (size_t i = 0; i < out.size(); i++) {
        if (out[i] == ',' && i + 1 < out.size() && (out[i + 1] == ')' || out[i + 1] == ']')) continue;
        tidy += out[i];
    }
    return tidy;
}

namespace {

using rust::Kw;
using rust::Tok;

bool IsOpen(Tok k) { return k == Tok::OpenParen || k == Tok::OpenBrace || k == Tok::OpenBracket; }

// Byte offset -> 0-based line and byte column.
class LineMap {
public:
    explicit LineMap(const std::string &text) {
        starts_.push_back(0);
        for (size_t i = 0; i < text.size(); i++)
            if (text[i] == '\n') starts_.push_back(static_cast<uint32_t>(i + 1));
    }
    int Line(uint32_t off) const {
        return static_cast<int>(std::upper_bound(starts_.begin(), starts_.end(), off) - starts_.begin()) - 1;
    }
    int Col(uint32_t off) const { return static_cast<int>(off - starts_[static_cast<size_t>(Line(off))]); }

private:
    std::vector<uint32_t> starts_;
};

// Markdown from /// lines: one leading space dropped from each.
std::string DocText(const std::vector<std::string_view> &lines) {
    std::string out;
    for (size_t i = 0; i < lines.size(); i++) {
        std::string_view l = lines[i];
        if (!l.empty() && l[0] == ' ') l.remove_prefix(1);
        // A /** */ block: drop the leading ` * ` of each line.
        if (l.find('\n') != std::string_view::npos) {
            std::string block;
            size_t start = 0;
            while (start <= l.size()) {
                size_t nl = l.find('\n', start);
                if (nl == std::string_view::npos) nl = l.size();
                std::string_view part = l.substr(start, nl - start);
                size_t k = 0;
                while (k < part.size() && (part[k] == ' ' || part[k] == '\t')) k++;
                if (k < part.size() && part[k] == '*') {
                    part.remove_prefix(k + 1);
                    if (!part.empty() && part[0] == ' ') part.remove_prefix(1);
                }
                block += std::string(part);
                block += '\n';
                start = nl + 1;
            }
            while (!block.empty() && (block.back() == '\n' || block.back() == ' ')) block.pop_back();
            while (!block.empty() && block.front() == '\n') block.erase(0, 1);
            l = block;
            if (i) out += '\n';
            out += block;
            continue;
        }
        if (i) out += '\n';
        out += std::string(l);
    }
    // Trim blank lines at both ends.
    while (!out.empty() && (out.back() == '\n' || out.back() == ' ')) out.pop_back();
    size_t lead = 0;
    while (lead < out.size() && out[lead] == '\n') lead++;
    return out.substr(lead);
}

class Extractor {
public:
    Extractor(const std::string &text, FileIndex *out)
        : text_(text), lines_(text), out_(out) {
        rust::LexOptions lo;
        lex_ = rust::lex(text_, lo);
        n_ = lex_.tokens.empty() ? 0 : lex_.tokens.size() - 1;  // without Eof
    }

    void Run() {
        Ctx ctx;
        ctx.module = out_->module;
        Items(0, n_, ctx);
    }

private:
    struct Ctx {
        std::string module;
        std::string owner;  // impl self type / trait name
        std::string trait;  // impl's trait
        bool in_trait = false;
        int depth = 0;
    };

    const std::string &text_;
    LineMap lines_;
    FileIndex *out_;
    rust::LexResult lex_;
    size_t n_ = 0;

    const rust::Token &T(size_t i) const { return lex_.tokens[std::min(i, lex_.tokens.size() - 1)]; }
    bool Is(size_t i, Tok k) const { return i < n_ && T(i).kind == k; }
    bool IsKw(size_t i, Kw k) const { return i < n_ && T(i).kind == Tok::Ident && T(i).kw == k && !T(i).raw; }
    bool IsIdent(size_t i) const { return i < n_ && T(i).kind == Tok::Ident; }
    size_t Partner(size_t i) const {
        const uint32_t p = lex_.partner[i];
        return p == UINT32_MAX ? i : static_cast<size_t>(p);
    }
    std::string Text(size_t a, size_t b) const {  // source of tokens [a, b)
        if (a >= b || a >= n_) return std::string();
        const uint32_t lo = T(a).span.lo;
        const uint32_t hi = T(b - 1).span.hi;
        return text_.substr(lo, hi - lo);
    }
    std::string SourceBetween(uint32_t lo, uint32_t hi) const {
        if (hi <= lo) return std::string();
        return text_.substr(lo, hi - lo);
    }

    // T(i) is `<`: past the matching `>`.
    size_t SkipAngles(size_t i, size_t end) const {
        int d = 0;
        for (; i < end; i++) {
            const Tok k = T(i).kind;
            if (IsOpen(k)) {
                i = Partner(i);
                continue;
            }
            if (k == Tok::Lt) d++;
            else if (k == Tok::Shl) d += 2;
            else if (k == Tok::Gt) d--;
            else if (k == Tok::Shr) d -= 2;
            else if (k == Tok::Ge) d--;
            else if (k == Tok::ShrEq) d -= 2;
            else if (k == Tok::Semi) return i;
            if (d <= 0) return i + 1;
        }
        return i;
    }

    // Splits tokens [a, b) at top-level commas (delimiters and angle brackets nest).
    std::vector<std::pair<size_t, size_t>> SplitCommas(size_t a, size_t b) const {
        std::vector<std::pair<size_t, size_t>> parts;
        size_t start = a;
        int angle = 0;
        for (size_t i = a; i < b; i++) {
            const Tok k = T(i).kind;
            if (IsOpen(k)) {
                i = Partner(i);
                continue;
            }
            if (k == Tok::Lt) angle++;
            else if (k == Tok::Shl) angle += 2;
            else if (k == Tok::Gt && angle > 0) angle--;
            else if (k == Tok::Shr && angle > 0) angle = std::max(0, angle - 2);
            else if (k == Tok::Comma && angle == 0) {
                if (i > start) parts.emplace_back(start, i);
                start = i + 1;
            }
        }
        if (b > start) parts.emplace_back(start, b);
        return parts;
    }

    // The generic parameter names of `<...>` at tokens [a, b) (a at `<`).
    std::vector<std::string> GenericNames(size_t a, size_t b) const {
        std::vector<std::string> names;
        if (!Is(a, Tok::Lt) || b <= a + 1) return names;
        for (const auto &part : SplitCommas(a + 1, b - 1)) {
            size_t i = part.first;
            if (IsKw(i, Kw::Const)) i++;
            if (IsIdent(i)) names.emplace_back(T(i).sym);
        }
        return names;
    }

    // Skips to the end of a `;`-terminated item (delimiters nest): the index of the `;`.
    size_t ToSemi(size_t i, size_t end) const {
        for (; i < end; i++) {
            if (IsOpen(T(i).kind)) {
                i = Partner(i);
                continue;
            }
            if (T(i).kind == Tok::Semi) return i;
        }
        return end;
    }

    // From `i`, the first top-level `{` / `;` (or `(` when `paren`), skipping `<...>`-free
    // nesting: returns its index or `end`.
    size_t ToBodyOpen(size_t i, size_t end, bool paren = false) const {
        for (; i < end; i++) {
            const Tok k = T(i).kind;
            if (k == Tok::OpenBrace || k == Tok::Semi) return i;
            if (paren && k == Tok::OpenParen) return i;
            if (k == Tok::OpenParen || k == Tok::OpenBracket) i = Partner(i);
        }
        return end;
    }

    int LineOf(size_t i) const { return lines_.Line(T(i).span.lo); }

    Item &Add(ItemKind kind, size_t name_tok, size_t start_tok, size_t end_tok, const Ctx &ctx, bool is_pub,
              const std::vector<std::string_view> &docs) {
        Item it;
        it.kind = kind;
        if (name_tok < n_) {
            it.name = std::string(T(name_tok).sym);
            it.line = lines_.Line(T(name_tok).span.lo);
            it.col = lines_.Col(T(name_tok).span.lo);
        }
        it.owner = ctx.owner;
        it.trait = ctx.trait;
        it.module = ctx.module;
        // Trait items, and the items of `impl Trait for T`, are as visible as the trait.
        it.is_pub = is_pub || ctx.in_trait || !ctx.trait.empty();
        it.depth = ctx.depth;
        it.start_line = LineOf(start_tok);
        it.end_line = lines_.Line(T(std::min(end_tok, n_ ? n_ - 1 : 0)).span.hi);
        it.doc = DocText(docs);
        out_->items.push_back(std::move(it));
        return out_->items.back();
    }

    // `pub`, `pub(crate)`, `pub(in path)`.
    size_t SkipVis(size_t i, size_t end, bool *is_pub) const {
        if (IsKw(i, Kw::Pub)) {
            *is_pub = true;
            i++;
            if (i < end && Is(i, Tok::OpenParen)) i = Partner(i) + 1;
        }
        return i;
    }

    void Fields(size_t a, size_t b, const std::string &owner, const Ctx &ctx) {
        Ctx fc = ctx;
        fc.owner = owner;
        fc.trait.clear();
        fc.in_trait = false;
        fc.depth = ctx.depth + 1;
        size_t i = a;
        while (i < b) {
            std::vector<std::string_view> docs;
            while (i < b) {
                if (Is(i, Tok::DocComment)) {
                    docs.push_back(T(i).sym);
                    i++;
                } else if (Is(i, Tok::Pound) && Is(i + 1, Tok::OpenBracket)) {
                    i = Partner(i + 1) + 1;
                } else {
                    break;
                }
            }
            size_t end = b;
            for (const auto &part : SplitCommas(i, b)) {
                end = part.second;
                break;
            }
            const size_t start = i;
            bool is_pub = false;
            i = SkipVis(i, end, &is_pub);
            if (IsIdent(i) && Is(i + 1, Tok::Colon)) {
                Item &f = Add(ItemKind::Field, i, start, end - 1, fc, is_pub, docs);
                f.type = Collapse(Text(i + 2, end));
                f.signature = Collapse(Text(start, end));
            }
            i = end + 1;
        }
    }

    void Variants(size_t a, size_t b, const std::string &owner, const Ctx &ctx) {
        Ctx vc = ctx;
        vc.owner = owner;
        vc.trait.clear();
        vc.depth = ctx.depth + 1;
        size_t i = a;
        while (i < b) {
            std::vector<std::string_view> docs;
            while (i < b) {
                if (Is(i, Tok::DocComment)) {
                    docs.push_back(T(i).sym);
                    i++;
                } else if (Is(i, Tok::Pound) && Is(i + 1, Tok::OpenBracket)) {
                    i = Partner(i + 1) + 1;
                } else {
                    break;
                }
            }
            size_t end = b;
            for (const auto &part : SplitCommas(i, b)) {
                end = part.second;
                break;
            }
            if (IsIdent(i)) {
                Item &v = Add(ItemKind::Variant, i, i, end - 1, vc, true, docs);
                v.signature = Collapse(Text(i, end));
                v.type = owner;
                // Named fields of a struct-like variant are not indexed (rarely completed on).
            }
            i = end + 1;
        }
    }

    void Params(size_t a, size_t b, Item *fn) {
        for (const auto &part : SplitCommas(a, b)) {
            size_t i = part.first;
            const size_t e = part.second;
            // Attributes on parameters.
            while (i < e && Is(i, Tok::Pound) && Is(i + 1, Tok::OpenBracket)) i = Partner(i + 1) + 1;
            size_t k = i;
            while (k < e && (Is(k, Tok::And) || Is(k, Tok::AndAnd) || Is(k, Tok::Lifetime) || IsKw(k, Kw::Mut)))
                k++;
            if (IsKw(k, Kw::SelfLower)) {
                fn->has_self = true;
                continue;
            }
            // pattern `:` type at the first top-level colon.
            size_t colon = e;
            for (size_t j = i; j < e; j++) {
                if (IsOpen(T(j).kind)) {
                    j = Partner(j);
                    continue;
                }
                if (T(j).kind == Tok::Colon) {
                    colon = j;
                    break;
                }
            }
            Param p;
            p.text = Collapse(Text(i, e));
            if (colon < e) {
                p.name = Collapse(Text(i, colon));
                p.type = Collapse(Text(colon + 1, e));
            } else {
                p.type = p.text;
            }
            fn->params.push_back(std::move(p));
        }
    }

    // The type name of the self type in `impl ... for Type` / `impl Type`: tokens [a, b).
    std::string TypeHead(size_t a, size_t b) const {
        std::string last;
        for (size_t i = a; i < b; i++) {
            const rust::Token &t = T(i);
            if (t.kind == Tok::Lt) break;
            if (t.kind == Tok::OpenParen || t.kind == Tok::OpenBracket) {
                // (A, B) or [T]: the first name inside.
                if (last.empty()) {
                    const std::string inner = TypeHead(i + 1, Partner(i));
                    return t.kind == Tok::OpenBracket && inner.empty() ? std::string() : inner;
                }
                break;
            }
            if (t.kind == Tok::Ident) {
                if (t.kw == Kw::Mut || t.kw == Kw::Dyn || t.kw == Kw::Impl || t.kw == Kw::For) continue;
                last = std::string(t.sym);
            }
        }
        return last;
    }

    void Uses(size_t a, size_t b, const std::string &prefix) {
        // A use tree: path segments, then `{...}`, `*`, or `as alias`.
        std::string path = prefix;
        size_t i = a;
        if (Is(i, Tok::PathSep)) i++;
        while (i < b) {
            const rust::Token &t = T(i);
            if (t.kind == Tok::Ident && t.kw != Kw::As) {
                const std::string seg(t.sym);
                const std::string full = path.empty() ? seg : path + "::" + seg;
                if (Is(i + 1, Tok::PathSep)) {
                    path = full;
                    i += 2;
                    continue;
                }
                std::string alias = seg;
                if (IsKw(i + 1, Kw::As) && IsIdent(i + 2)) alias = std::string(T(i + 2).sym);
                if (seg == "self") {
                    alias = path.substr(path.rfind(':') == std::string::npos ? 0 : path.rfind(':') + 1);
                    if (IsKw(i + 1, Kw::As) && IsIdent(i + 2)) alias = std::string(T(i + 2).sym);
                    if (!alias.empty() && alias != "_") out_->uses[alias] = path;
                } else if (alias != "_") {
                    out_->uses[alias] = full;
                }
                return;
            }
            if (t.kind == Tok::Star) {
                out_->globs.push_back(path);
                return;
            }
            if (t.kind == Tok::OpenBrace) {
                const size_t close = Partner(i);
                for (const auto &part : SplitCommas(i + 1, close)) Uses(part.first, part.second, path);
                return;
            }
            i++;
        }
    }

    void Items(size_t i, size_t end, const Ctx &ctx) {
        while (i < end) {
            std::vector<std::string_view> docs;
            while (i < end) {
                const rust::Token &t = T(i);
                if (t.kind == Tok::DocComment) {
                    if (t.doc == rust::DocStyle::Inner) {
                        if (ctx.depth == 0 && ctx.owner.empty()) {
                            if (!out_->module_doc.empty()) out_->module_doc += '\n';
                            std::string_view l = t.sym;
                            if (!l.empty() && l[0] == ' ') l.remove_prefix(1);
                            out_->module_doc += std::string(l);
                        }
                    } else {
                        docs.push_back(t.sym);
                    }
                    i++;
                    continue;
                }
                if (t.kind == Tok::Pound) {
                    size_t j = i + 1;
                    if (Is(j, Tok::Bang)) j++;
                    if (Is(j, Tok::OpenBracket)) {
                        const size_t close = Partner(j);
                        // #[doc = "..."]
                        if (IsIdent(j + 1) && T(j + 1).sym == "doc" && Is(j + 2, Tok::Eq) && Is(j + 3, Tok::Literal))
                            docs.push_back(T(j + 3).sym);
                        i = close + 1;
                        continue;
                    }
                }
                break;
            }
            if (i >= end) break;
            const size_t start = i;
            bool is_pub = false;
            i = SkipVis(i, end, &is_pub);
            // Qualifiers.
            for (;;) {
                if (IsKw(i, Kw::Const) && (IsKw(i + 1, Kw::Fn) || IsKw(i + 1, Kw::Unsafe) || IsKw(i + 1, Kw::Async) ||
                                           IsKw(i + 1, Kw::Extern))) {
                    i++;
                } else if (IsKw(i, Kw::Async) || (IsKw(i, Kw::Unsafe) && !Is(i + 1, Tok::OpenBrace)) ||
                           IsKw(i, Kw::Safe) || (IsKw(i, Kw::Auto) && IsKw(i + 1, Kw::Trait)) ||
                           (IsKw(i, Kw::Default) && (IsKw(i + 1, Kw::Fn) || IsKw(i + 1, Kw::Type) ||
                                                     IsKw(i + 1, Kw::Const) || IsKw(i + 1, Kw::Unsafe) ||
                                                     IsKw(i + 1, Kw::Async) || IsKw(i + 1, Kw::Impl)))) {
                    i++;
                } else if (IsKw(i, Kw::Extern) && !IsKw(i + 1, Kw::Crate)) {
                    i++;
                    if (Is(i, Tok::Literal)) i++;
                    if (Is(i, Tok::OpenBrace)) {  // extern "C" { ... }
                        const size_t close = Partner(i);
                        Items(i + 1, close, ctx);
                        i = close + 1;
                        goto next;
                    }
                } else {
                    break;
                }
            }
            if (i >= end) break;
            if (IsKw(i, Kw::Fn) && IsIdent(i + 1)) {
                const size_t name = i + 1;
                size_t j = i + 2;
                std::vector<std::string> generics;
                if (Is(j, Tok::Lt)) {
                    const size_t g = SkipAngles(j, end);
                    generics = GenericNames(j, g);
                    j = g;
                }
                if (!Is(j, Tok::OpenParen)) {
                    i = j;
                    goto next;
                }
                const size_t popen = j, pclose = Partner(j);
                j = pclose + 1;
                size_t ret_lo = 0, ret_hi = 0;
                if (Is(j, Tok::RArrow)) {
                    ret_lo = j + 1;
                    size_t k = ret_lo;
                    while (k < end && !Is(k, Tok::OpenBrace) && !Is(k, Tok::Semi) && !IsKw(k, Kw::Where)) {
                        if (Is(k, Tok::OpenParen) || Is(k, Tok::OpenBracket)) k = Partner(k);
                        k++;
                    }
                    ret_hi = k;
                    j = k;
                }
                const size_t body = ToBodyOpen(j, end);
                const size_t last = body < end && Is(body, Tok::OpenBrace) ? Partner(body) : body;
                ItemKind kind = ItemKind::Fn;
                if (!ctx.owner.empty()) kind = ItemKind::AssocFn;
                Item &fn = Add(kind, name, start, last, ctx, is_pub, docs);
                fn.generics = std::move(generics);
                Params(popen + 1, pclose, &fn);
                if (fn.has_self && !ctx.owner.empty()) fn.kind = ItemKind::Method;
                if (ret_lo) fn.type = Collapse(Text(ret_lo, ret_hi));
                const uint32_t sig_hi = body < end ? T(body).span.lo : T(end - 1).span.hi;
                fn.signature = DropTrailingComma(Collapse(SourceBetween(T(start).span.lo, sig_hi)));
                i = last + 1;
                goto next;
            }
            if ((IsKw(i, Kw::Struct) || IsKw(i, Kw::Union) || IsKw(i, Kw::Enum)) && IsIdent(i + 1)) {
                const bool is_enum = IsKw(i, Kw::Enum);
                const ItemKind kind = is_enum ? ItemKind::Enum : IsKw(i, Kw::Union) ? ItemKind::Union : ItemKind::Struct;
                const size_t name = i + 1;
                size_t j = i + 2;
                std::vector<std::string> generics;
                if (Is(j, Tok::Lt)) {
                    const size_t g = SkipAngles(j, end);
                    generics = GenericNames(j, g);
                    j = g;
                }
                const size_t open = ToBodyOpen(j, end, !is_enum);
                size_t last = open;
                uint32_t sig_hi = open < end ? T(open).span.lo : T(end - 1).span.hi;
                if (open < end && Is(open, Tok::OpenParen)) {  // tuple struct
                    last = ToSemi(open, end);
                    sig_hi = T(Partner(open)).span.hi;
                } else if (open < end && Is(open, Tok::OpenBrace)) {
                    last = Partner(open);
                }
                Item &it = Add(kind, name, start, last, ctx, is_pub, docs);
                it.generics = std::move(generics);
                it.signature = DropTrailingComma(Collapse(SourceBetween(T(start).span.lo, sig_hi)));
                const std::string owner = it.name;
                if (open < end && Is(open, Tok::OpenBrace)) {
                    if (is_enum) {
                        Variants(open + 1, last, owner, ctx);
                    } else {
                        Fields(open + 1, last, owner, ctx);
                    }
                }
                i = last + 1;
                goto next;
            }
            if (IsKw(i, Kw::Trait) && IsIdent(i + 1)) {
                const size_t name = i + 1;
                size_t j = i + 2;
                std::vector<std::string> generics;
                if (Is(j, Tok::Lt)) {
                    const size_t g = SkipAngles(j, end);
                    generics = GenericNames(j, g);
                    j = g;
                }
                const size_t open = ToBodyOpen(j, end);
                const size_t last = open < end && Is(open, Tok::OpenBrace) ? Partner(open) : open;
                Item &it = Add(ItemKind::Trait, name, start, last, ctx, is_pub, docs);
                it.generics = std::move(generics);
                const uint32_t sig_hi = open < end ? T(open).span.lo : T(end - 1).span.hi;
                it.signature = DropTrailingComma(Collapse(SourceBetween(T(start).span.lo, sig_hi)));
                if (open < end && Is(open, Tok::OpenBrace)) {
                    Ctx tc = ctx;
                    tc.owner = it.name;
                    tc.trait = it.name;
                    tc.in_trait = true;
                    tc.depth = ctx.depth + 1;
                    Items(open + 1, last, tc);
                }
                i = last + 1;
                goto next;
            }
            if (IsKw(i, Kw::Impl)) {
                size_t j = i + 1;
                if (Is(j, Tok::Lt)) j = SkipAngles(j, end);
                const size_t open = ToBodyOpen(j, end);
                // `for` at the top level splits trait and self type; `where` ends the self type.
                size_t for_tok = open, where_tok = open;
                for (size_t k = j; k < open; k++) {
                    if (Is(k, Tok::Lt)) {
                        k = SkipAngles(k, open) - 1;
                        continue;
                    }
                    if (Is(k, Tok::OpenParen) || Is(k, Tok::OpenBracket)) {
                        k = Partner(k);
                        continue;
                    }
                    if (IsKw(k, Kw::For) && for_tok == open) for_tok = k;
                    if (IsKw(k, Kw::Where)) {
                        where_tok = k;
                        break;
                    }
                }
                std::string self_name, trait_name;
                if (for_tok < where_tok) {
                    trait_name = TypeHead(Is(j, Tok::Bang) ? j + 1 : j, for_tok);
                    self_name = TypeHead(for_tok + 1, where_tok);
                } else {
                    self_name = TypeHead(j, where_tok);
                }
                const size_t last = open < end && Is(open, Tok::OpenBrace) ? Partner(open) : open;
                Item &it = Add(ItemKind::Impl, n_, start, last, ctx, false, docs);
                it.name = self_name;
                it.trait = trait_name;
                it.owner.clear();
                it.line = LineOf(i);
                it.col = lines_.Col(T(i).span.lo);
                const uint32_t sig_hi = open < end ? T(open).span.lo : T(end - 1).span.hi;
                it.signature = DropTrailingComma(Collapse(SourceBetween(T(i).span.lo, sig_hi)));
                if (open < end && Is(open, Tok::OpenBrace) && !self_name.empty()) {
                    Ctx ic = ctx;
                    ic.owner = self_name;
                    ic.trait = trait_name;
                    ic.in_trait = false;
                    ic.depth = ctx.depth + 1;
                    Items(open + 1, last, ic);
                }
                i = last + 1;
                goto next;
            }
            if (IsKw(i, Kw::Mod) && IsIdent(i + 1)) {
                const size_t name = i + 1;
                if (Is(i + 2, Tok::OpenBrace)) {
                    const size_t last = Partner(i + 2);
                    Item &it = Add(ItemKind::Module, name, start, last, ctx, is_pub, docs);
                    it.signature = Collapse(Text(start, i + 2));
                    Ctx mc = ctx;
                    mc.module = ctx.module.empty() ? it.name : ctx.module + "::" + it.name;
                    mc.owner.clear();
                    mc.trait.clear();
                    mc.in_trait = false;
                    mc.depth = ctx.depth + 1;
                    Items(i + 3, last, mc);
                    i = last + 1;
                } else {
                    const size_t last = ToSemi(i, end);
                    Item &it = Add(ItemKind::Module, name, start, last, ctx, is_pub, docs);
                    it.signature = Collapse(Text(start, last));
                    i = last + 1;
                }
                goto next;
            }
            if ((IsKw(i, Kw::Const) || IsKw(i, Kw::Static)) && i + 1 < end) {
                const bool is_static = IsKw(i, Kw::Static);
                size_t name = i + 1;
                if (IsKw(name, Kw::Mut)) name++;
                const size_t last = ToSemi(i, end);
                if (IsIdent(name)) {
                    ItemKind kind = is_static ? ItemKind::Static : ItemKind::Const;
                    if (!ctx.owner.empty()) kind = ItemKind::AssocConst;
                    Item &it = Add(kind, name, start, last, ctx, is_pub, docs);
                    size_t eq = last;
                    for (size_t k = name + 1; k < last; k++) {
                        if (IsOpen(T(k).kind)) {
                            k = Partner(k);
                            continue;
                        }
                        if (Is(k, Tok::Eq)) {
                            eq = k;
                            break;
                        }
                    }
                    if (Is(name + 1, Tok::Colon)) it.type = Collapse(Text(name + 2, eq));
                    it.signature = Collapse(Text(start, eq));
                }
                i = last + 1;
                goto next;
            }
            if (IsKw(i, Kw::Type) && IsIdent(i + 1)) {
                const size_t name = i + 1;
                const size_t last = ToSemi(i, end);
                Item &it = Add(ctx.owner.empty() ? ItemKind::TypeAlias : ItemKind::AssocType, name, start, last, ctx,
                               is_pub, docs);
                size_t j = i + 2;
                if (Is(j, Tok::Lt)) {
                    const size_t g = SkipAngles(j, last);
                    it.generics = GenericNames(j, g);
                    j = g;
                }
                for (size_t k = j; k < last; k++) {
                    if (Is(k, Tok::Eq)) {
                        size_t hi = last;
                        for (size_t w = k + 1; w < last; w++)
                            if (IsKw(w, Kw::Where)) hi = w;
                        it.type = Collapse(Text(k + 1, hi));
                        break;
                    }
                }
                it.signature = Collapse(Text(start, last));
                i = last + 1;
                goto next;
            }
            if (IsKw(i, Kw::Use)) {
                const size_t last = ToSemi(i, end);
                if (ctx.owner.empty()) Uses(i + 1, last, std::string());
                i = last + 1;
                goto next;
            }
            if (IsKw(i, Kw::Extern) && IsKw(i + 1, Kw::Crate)) {
                i = ToSemi(i, end) + 1;
                goto next;
            }
            if (IsKw(i, Kw::MacroRules) && Is(i + 1, Tok::Bang) && IsIdent(i + 2)) {
                size_t j = i + 3;
                size_t last = j;
                if (j < end && IsOpen(T(j).kind)) {
                    last = Partner(j);
                    if (Is(last + 1, Tok::Semi)) last++;
                }
                Item &it = Add(ItemKind::Macro, i + 2, start, last, ctx, true, docs);
                it.signature = "macro_rules! " + it.name;
                i = last + 1;
                goto next;
            }
            if (IsIdent(i) && Is(i + 1, Tok::Bang)) {  // an item-position macro call
                size_t j = i + 2;
                if (IsIdent(j)) j++;
                if (j < end && IsOpen(T(j).kind)) j = Partner(j);
                if (Is(j + 1, Tok::Semi)) j++;
                i = j + 1;
                goto next;
            }
            // Anything else (a statement in a fn body, stray tokens): skip one token tree.
            if (IsOpen(T(i).kind)) {
                i = Partner(i) + 1;
            } else {
                i++;
            }
        next:;
        }
    }
};

}  // namespace

std::shared_ptr<FileIndex> ExtractFile(const std::string &text, const std::string &path, const std::string &crate,
                                       const std::string &module) {
    auto fi = std::make_shared<FileIndex>();
    fi->path = path;
    fi->crate = crate;
    fi->module = module.empty() ? crate : module;
    Extractor ex(text, fi.get());
    ex.Run();
    return fi;
}

// --- Cargo -----------------------------------------------------------------------------------------

namespace {

std::string ReadText(const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return std::string();
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

std::string TrimWs(std::string s) {
    size_t a = 0;
    while (a < s.size() && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r')) a++;
    size_t b = s.size();
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r')) b--;
    return s.substr(a, b - a);
}

// The quoted strings of a TOML value ("a", ["a", "b"], { path = "x" } -> per key).
std::vector<std::string> Strings(const std::string &v) {
    std::vector<std::string> out;
    for (size_t i = 0; i < v.size(); i++) {
        if (v[i] == '"' || v[i] == '\'') {
            const char q = v[i];
            const size_t j = v.find(q, i + 1);
            if (j == std::string::npos) break;
            out.push_back(v.substr(i + 1, j - i - 1));
            i = j;
        }
    }
    return out;
}

// A small TOML reader for Cargo.toml: tables (`[a.b]`, `[[a]]` as a list), `key = value`
// with multi-line arrays joined, comments dropped. Values stay raw text.
struct Toml {
    struct Table {
        std::string name;
        std::vector<std::pair<std::string, std::string>> kv;
        std::string Get(const std::string &key) const {
            for (const auto &p : kv)
                if (p.first == key) return p.second;
            return std::string();
        }
    };
    std::vector<Table> tables;  // [0] is the root

    explicit Toml(const std::string &text) {
        tables.push_back(Table{});
        std::istringstream in(text);
        std::string line, pending_key, pending;
        int depth = 0;
        while (std::getline(in, line)) {
            // Drop a comment outside quotes.
            bool quote = false;
            char q = 0;
            for (size_t i = 0; i < line.size(); i++) {
                const char c = line[i];
                if (quote) {
                    if (c == q) quote = false;
                } else if (c == '"' || c == '\'') {
                    quote = true;
                    q = c;
                } else if (c == '#') {
                    line.resize(i);
                    break;
                }
            }
            if (depth > 0) {
                pending += ' ' + line;
                for (char c : line) depth += (c == '[' || c == '{') ? 1 : (c == ']' || c == '}') ? -1 : 0;
                if (depth <= 0) {
                    tables.back().kv.emplace_back(pending_key, TrimWs(pending));
                    depth = 0;
                }
                continue;
            }
            const std::string t = TrimWs(line);
            if (t.empty()) continue;
            if (t[0] == '[') {
                const bool arr = t.size() > 1 && t[1] == '[';
                std::string name = t.substr(arr ? 2 : 1);
                const size_t close = name.find(']');
                if (close != std::string::npos) name.resize(close);
                tables.push_back(Table{TrimWs(name), {}});
                continue;
            }
            const size_t eq = t.find('=');
            if (eq == std::string::npos) continue;
            const std::string key = TrimWs(t.substr(0, eq));
            const std::string value = TrimWs(t.substr(eq + 1));
            int d = 0;
            for (char c : value) d += (c == '[' || c == '{') ? 1 : (c == ']' || c == '}') ? -1 : 0;
            if (d > 0) {
                depth = d;
                pending_key = key;
                pending = value;
                continue;
            }
            tables.back().kv.emplace_back(key, value);
        }
    }

    const Table *Find(const std::string &name) const {
        for (const Table &t : tables)
            if (t.name == name) return &t;
        return nullptr;
    }
    std::vector<const Table *> All(const std::string &name) const {
        std::vector<const Table *> out;
        for (const Table &t : tables)
            if (t.name == name) out.push_back(&t);
        return out;
    }
};

std::string FirstString(const std::string &v) {
    const std::vector<std::string> s = Strings(v);
    return s.empty() ? std::string() : s[0];
}

std::string PackageName(const Toml &toml) {
    if (const Toml::Table *lib = toml.Find("lib")) {
        const std::string n = FirstString(lib->Get("name"));
        if (!n.empty()) return n;
    }
    std::string name;
    if (const Toml::Table *pkg = toml.Find("package")) name = FirstString(pkg->Get("name"));
    std::replace(name.begin(), name.end(), '-', '_');
    return name;
}

bool Exists(const fs::path &p) {
    std::error_code ec;
    return fs::exists(p, ec);
}

std::string ShQuote(const std::string &s) {
    std::string out = "'";
    for (char c : s) {
        if (c == '\'') {
            out += "'\\''";
        } else {
            out += c;
        }
    }
    return out + "'";
}

}  // namespace

std::string Canonical(const std::string &path) {
    std::error_code ec;
    const fs::path abs = fs::absolute(path, ec);
    if (ec) return path;
    std::string s = abs.lexically_normal().string();
    while (s.size() > 1 && s.back() == '/') s.pop_back();
    return s;
}

std::string FindManifest(const std::string &dir_in) {
    fs::path dir = Canonical(dir_in);
    for (int guard = 0; guard < 64; guard++) {
        if (Exists(dir / "Cargo.toml")) return (dir / "Cargo.toml").string();
        const fs::path parent = dir.parent_path();
        if (parent == dir || parent.empty()) break;
        dir = parent;
    }
    return std::string();
}

void CrateAndModule(const std::string &path, std::string *crate, std::string *module) {
    crate->clear();
    module->clear();
    const fs::path file = Canonical(path);
    const std::string manifest = FindManifest(file.parent_path().string());
    const fs::path stem = file.stem();
    if (manifest.empty()) {
        *crate = stem.string();
        *module = *crate;
        return;
    }
    const fs::path pkg = fs::path(manifest).parent_path();
    const Toml toml(ReadText(manifest));
    std::string name = PackageName(toml);
    const fs::path rel = file.lexically_relative(pkg);
    std::vector<std::string> parts;
    for (const auto &p : rel) parts.push_back(p.string());
    if (parts.size() >= 2 && parts[0] == "src" && (parts.size() > 2 || (stem != "main" && stem != "lib"))) {
        if (parts.size() >= 3 && parts[1] == "bin") {  // src/bin/x.rs: its own crate
            *crate = parts.size() == 3 ? stem.string() : parts[2];
            *module = *crate;
            return;
        }
        std::string mod = name;
        for (size_t i = 1; i + 1 < parts.size(); i++) mod += "::" + parts[i];
        if (stem != "mod") mod += "::" + stem.string();
        *crate = name;
        *module = mod;
        return;
    }
    if (parts.size() >= 2 && (parts[0] == "examples" || parts[0] == "tests" || parts[0] == "benches")) {
        *crate = parts.size() == 2 ? stem.string() : parts[1];
        *module = *crate;
        return;
    }
    // Declared targets ([lib] path = "lib.rs", [[example]] path = "x.rs").
    const std::string relpath = rel.generic_string();
    for (const char *kind : {"example", "bin", "test", "bench"}) {
        for (const Toml::Table *t : toml.All(kind)) {
            if (FirstString(t->Get("path")) == relpath) {
                *crate = FirstString(t->Get("name"));
                std::replace(crate->begin(), crate->end(), '-', '_');
                *module = *crate;
                return;
            }
        }
    }
    *crate = name.empty() ? stem.string() : name;
    *module = *crate;
}

std::string CargoCommand(const std::string &file, const std::string &verb_in) {
    const fs::path abs = Canonical(file);
    const std::string manifest = FindManifest(abs.parent_path().string());
    if (manifest.empty()) return std::string();
    const fs::path pkg = fs::path(manifest).parent_path();
    const Toml toml(ReadText(manifest));
    const std::string verb = verb_in.empty() ? "run" : verb_in;
    const std::string rel = abs.lexically_relative(pkg).generic_string();
    std::vector<std::string> parts;
    for (const auto &p : abs.lexically_relative(pkg)) parts.push_back(p.string());
    std::string target;  // "--example x", "--bin x", "--test x", "--bench x"
    for (const char *kind : {"example", "bin", "test", "bench"}) {
        for (const Toml::Table *t : toml.All(kind)) {
            if (FirstString(t->Get("path")) == rel) target = std::string("--") + kind + " " + FirstString(t->Get("name"));
        }
        if (!target.empty()) break;
    }
    const std::string stem = abs.stem().string();
    if (target.empty() && parts.size() >= 2) {
        const std::string name = parts.size() == 2 ? stem : parts[1];
        if (parts[0] == "examples") target = "--example " + name;
        else if (parts[0] == "tests") target = "--test " + name;
        else if (parts[0] == "benches") target = "--bench " + name;
        else if (parts[0] == "src" && parts.size() >= 3 && parts[1] == "bin")
            target = "--bin " + (parts.size() == 3 ? stem : parts[2]);
    }
    // A file in some examples/ directory that is not a declared target (a workspace member's).
    if (target.empty()) {
        for (fs::path d = abs.parent_path(); d != pkg && d.has_parent_path() && d != d.parent_path(); d = d.parent_path()) {
            if (d.filename() == "examples") {
                target = "--example " + stem;
                break;
            }
        }
    }
    std::string cmd = "cd " + ShQuote(pkg.string()) + " && cargo ";
    if (verb == "test") {
        cmd += "test";
        if (target.rfind("--test ", 0) == 0 || target.rfind("--bin ", 0) == 0 || target.rfind("--example ", 0) == 0)
            cmd += " " + target;
    } else if (verb == "build") {
        cmd += "build";
        if (!target.empty()) cmd += " " + target;
    } else if (target.rfind("--test ", 0) == 0) {
        cmd += "test " + target;
    } else if (target.rfind("--bench ", 0) == 0) {
        cmd += "bench " + target;
    } else {
        cmd += "run";
        if (!target.empty()) cmd += " " + target;
    }
    return cmd;
}

// --- The workspace index ---------------------------------------------------------------------------

namespace {

std::map<std::string, std::shared_ptr<FileIndex>> &Files() {
    static std::map<std::string, std::shared_ptr<FileIndex>> files;
    return files;
}
std::set<std::string> &IndexedPackages() {
    static std::set<std::string> pkgs;
    return pkgs;
}
unsigned g_generation = 1;

struct ScanBudget {
    long entries = 200000;
    std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
};

bool SkipDirName(const std::string &name) {
    return name == "target" || name == "build" || name == "node_modules" || name == "venv" || name == "_deps" ||
           name == "__pycache__" || name == "CMakeFiles" || name == "result";
}

// The .rs files under `dir`. Symlinks (a nix `result`, a venv's lib64 -> /nix/store), dot
// directories, Cargo's target/, build trees and package caches are not entered; the walk stops
// after `budget` entries or three seconds.
void ScanDir(const fs::path &dir, std::vector<std::string> *out, ScanBudget *budget, int depth = 0) {
    if (depth > 16 || out->size() > 20000 || budget->entries <= 0 ||
        std::chrono::steady_clock::now() > budget->deadline) {
        return;
    }
    std::error_code ec;
    if (depth > 0 && Exists(dir / "CMakeCache.txt")) return;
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
            if (e.path().extension() == ".rs" && e.is_regular_file(ec)) out->push_back(e.path().string());
            continue;
        }
        if (e.is_directory(ec)) {
            if (SkipDirName(name)) continue;
            ScanDir(e.path(), out, budget, depth + 1);
        } else if (e.path().extension() == ".rs") {
            out->push_back(e.path().string());
        }
    }
}

// The package directories a manifest brings in: workspace members (a trailing `*` globbed),
// the package itself, and path dependencies, recursively.
void CollectPackages(const fs::path &manifest_dir, std::set<std::string> *pkgs, std::set<std::string> *visited,
                     int depth = 0) {
    if (depth > 8) return;
    const std::string key = Canonical(manifest_dir.string());
    if (!visited->insert(key).second) return;
    const Toml toml(ReadText((manifest_dir / "Cargo.toml").string()));
    // A virtual manifest ([workspace] only) is not a package: its directory is not scanned.
    if (toml.Find("package") || !toml.Find("workspace")) pkgs->insert(key);
    if (const Toml::Table *ws = toml.Find("workspace")) {
        for (const std::string &m : Strings(ws->Get("members"))) {
            if (!m.empty() && m.back() == '*') {
                const fs::path base = manifest_dir / m.substr(0, m.size() - 1);
                std::error_code ec;
                for (const auto &e : fs::directory_iterator(base, fs::directory_options::skip_permission_denied, ec)) {
                    if (Exists(e.path() / "Cargo.toml")) CollectPackages(e.path(), pkgs, visited, depth + 1);
                }
            } else if (Exists(manifest_dir / m / "Cargo.toml")) {
                CollectPackages(manifest_dir / m, pkgs, visited, depth + 1);
            }
        }
    }
    for (const Toml::Table &t : toml.tables) {
        const bool deps = t.name == "dependencies" || t.name == "dev-dependencies" || t.name == "build-dependencies" ||
                          t.name.find("dependencies") != std::string::npos;
        if (!deps) continue;
        // [dependencies] foo = { path = "..." }, or [dependencies.foo] path = "...".
        for (const auto &kv : t.kv) {
            std::string path;
            if (kv.first == "path") {
                path = FirstString(kv.second);
            } else {
                const size_t p = kv.second.find("path");
                if (kv.second.find('{') != std::string::npos && p != std::string::npos) {
                    const size_t eq = kv.second.find('=', p);
                    if (eq != std::string::npos) path = FirstString(kv.second.substr(eq + 1));
                }
            }
            if (!path.empty() && Exists(manifest_dir / path / "Cargo.toml"))
                CollectPackages(manifest_dir / path, pkgs, visited, depth + 1);
        }
    }
}

// The outermost manifest above `dir` that is a [workspace], else the nearest one.
std::string WorkspaceManifestDir(const std::string &dir) {
    const std::string nearest = FindManifest(dir);
    if (nearest.empty()) return std::string();
    std::string best = fs::path(nearest).parent_path().string();
    fs::path d = fs::path(best).parent_path();
    for (int guard = 0; guard < 32 && !d.empty(); guard++) {
        if (Exists(d / "Cargo.toml")) {
            const Toml toml(ReadText((d / "Cargo.toml").string()));
            if (toml.Find("workspace")) best = d.string();
        }
        if (d == d.parent_path()) break;
        d = d.parent_path();
    }
    return best;
}

void AddFile(const std::string &path) {
    const std::string c = Canonical(path);
    if (Files().count(c)) return;
    const std::string text = ReadText(c);
    std::string crate, module;
    CrateAndModule(c, &crate, &module);
    Files()[c] = ExtractFile(text, c, crate, module);
}

// Package directories -> their .rs files indexed (a package's nested packages are their own).
void IndexPackages(const std::set<std::string> &pkgs, ScanBudget *budget) {
    for (const std::string &p : pkgs) {
        if (!IndexedPackages().insert(p).second) continue;
        std::vector<std::string> files;
        ScanDir(p, &files, budget);
        for (const std::string &f : files) {
            // Skip files that belong to a nested package indexed on its own.
            const std::string m = FindManifest(fs::path(f).parent_path().string());
            if (!m.empty() && Canonical(fs::path(m).parent_path().string()) != p && pkgs.count(Canonical(fs::path(m).parent_path().string())))
                continue;
            AddFile(f);
        }
    }
}

}  // namespace

void SetWorkspace(const std::vector<std::string> &roots) {
    Files().clear();
    IndexedPackages().clear();
    std::vector<std::string> all = roots;
    if (const char *env = std::getenv("MEP_RUST_PATH")) {
        const std::string s = env;
        size_t start = 0;
        for (size_t i = 0; i <= s.size(); i++) {
            if (i == s.size() || s[i] == ':') {
                if (i > start) all.push_back(s.substr(start, i - start));
                start = i + 1;
            }
        }
    }
    ScanBudget budget;
    std::set<std::string> seen;
    for (const std::string &r : all) {
        if (r.empty()) continue;
        const std::string c = Canonical(r);
        if (!seen.insert(c).second) continue;
        std::error_code ec;
        if (fs::is_regular_file(c, ec)) {
            AddFile(c);
            continue;
        }
        if (!fs::is_directory(c, ec)) continue;
        if (Exists(fs::path(c) / "Cargo.toml")) {
            std::set<std::string> pkgs, visited;
            CollectPackages(c, &pkgs, &visited);
            IndexPackages(pkgs, &budget);
            IndexedPackages().insert(c);
        } else {
            // No manifest at the root: every .rs file below it, with the same skips.
            std::vector<std::string> files;
            ScanDir(c, &files, &budget);
            for (const std::string &f : files) AddFile(f);
            IndexedPackages().insert(c);
        }
    }
    g_generation++;
}

void EnsureIndexedFor(const std::string &file) {
    const std::string c = Canonical(file);
    const std::string ws = WorkspaceManifestDir(fs::path(c).parent_path().string());
    if (ws.empty()) return;
    const std::string key = Canonical(ws);
    if (IndexedPackages().count(key)) return;
    // Already covered by an indexed package that contains it?
    const std::string pkg = Canonical(fs::path(FindManifest(fs::path(c).parent_path().string())).parent_path().string());
    if (IndexedPackages().count(pkg)) return;
    std::set<std::string> pkgs, visited;
    CollectPackages(key, &pkgs, &visited);
    ScanBudget budget;
    IndexPackages(pkgs, &budget);
    IndexedPackages().insert(key);
    if (!pkgs.count(pkg)) {  // a file outside the workspace's packages: at least its own
        AddFile(c);
    }
    g_generation++;
}

void IndexFile(const std::string &path) {
    const std::string c = Canonical(path);
    Files().erase(c);
    AddFile(c);
    g_generation++;
}

const std::map<std::string, std::shared_ptr<FileIndex>> &IndexedFiles() { return Files(); }

unsigned IndexGeneration() { return g_generation; }

}  // namespace rustlsp
