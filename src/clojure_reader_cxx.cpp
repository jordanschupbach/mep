// Keep the optional C++ language server on the shared C reader and formatter.
#include "clojure_reader_cxx.h"
#include "clojure_format_cxx.h"
#include "clojure_format.h"
#include "base/array.h"

namespace reader {
#include "clojure_reader.h"
}

static std::string Copy(const Str &s) {
    return std::string(s.ptr ? s.ptr : "", s.len);
}

static CljRange Range(reader::CljRange r) {
    return {r.line, r.col, r.end_line, r.end_col};
}

bool CljRangeContains(const CljRange &r, int line, int col) {
    return reader::clj_range_contains({r.line, r.col, r.end_line, r.end_col}, line, col);
}

bool CljRangeTouches(const CljRange &r, int line, int col) {
    return reader::clj_range_touches({r.line, r.col, r.end_line, r.end_col}, line, col);
}

bool CljIsSymbol(const CljNode &n, const char *name) {
    return n.kind == CljNodeKind::Symbol && n.name == name && (n.ns.empty() || n.ns == "clojure.core");
}

const CljNode &CljReadResult::at(int index) const {
    static const CljNode empty;
    const auto i = static_cast<size_t>(index);
    return i < nodes.size() ? nodes[i] : empty;
}

static std::vector<int> Indices(reader::CljNodeIndices a) {
    if (!a.len) return {};
    return {a.items, a.items + a.len};
}

CljReadResult CljRead(const std::vector<std::string> &lines, bool recover) {
    std::vector<StrView> views;
    for (const auto &line : lines) views.push_back({line.data(), line.size()});
    auto r = reader::clj_read(views.data(), views.size(), recover);
    CljReadResult out;
    out.top = Indices(r.top);
    out.discarded = Indices(r.discarded);
    out.nodes.reserve(r.nodes.len);
    for (size_t i = 0; i < r.nodes.len; ++i) {
        const auto &n = r.nodes.items[i];
        out.nodes.push_back({static_cast<CljNodeKind>(n.kind), Range(n.range), Copy(n.text), Copy(n.ns),
                             Copy(n.name), n.auto_resolve, n.parent, Indices(n.kids), Indices(n.meta)});
    }
    for (size_t i = 0; i < r.comments.len; ++i) {
        const auto &c = r.comments.items[i];
        out.comments.push_back({Range(c.range), Copy(c.text)});
    }
    for (size_t i = 0; i < r.errors.len; ++i) {
        const auto &e = r.errors.items[i];
        out.errors.push_back({Range(e.range), e.code, Copy(e.message)});
    }
    reader::clj_read_result_free(&r);
    return out;
}

cljfmt::Result cljfmt::Format(std::string_view src) {
    auto r = clj_format({src.data(), src.size()});
    Result out{r.ok, Copy(r.text), Copy(r.error), r.error_line};
    clj_format_result_free(&r);
    return out;
}
