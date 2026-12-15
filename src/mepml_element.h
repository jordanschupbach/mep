#ifndef MEP_MEPML_ELEMENT_H
#define MEP_MEPML_ELEMENT_H

#include <stdbool.h>
#include <stddef.h>

#include "base/map.h"
#include "base/str.h"

// mepml's structure as style sheets see it (docs/mepml-spec/structure.md):
// every construct is an element with a name and attributes, some with
// parts (`box::label`), each under its ancestors. mepml_doc.c says which
// element everything in a document is; mepml_style.c computes a style for
// an element from the sheets; neither knows how anything is drawn.

#ifdef __cplusplus
extern "C" {
#endif

// A name and its value: an element's attribute, a header line, a citation
// field. As a MepmlAttrs list it keeps the order it was given in; the
// mepml_fields_* functions keep one sorted by name instead (std::map's
// order: bytewise), each name once.
typedef struct MepmlAttr {
    Str name;
    Str value;
} MepmlAttr;

typedef struct MepmlAttrs {
    MepmlAttr *items;
    size_t len;
    size_t cap;
} MepmlAttrs;

void mepml_attrs_push(MepmlAttrs *a, StrView name, StrView value);
void mepml_attrs_free(MepmlAttrs *a);
// *dst (initialized) becomes a copy of *src.
void mepml_attrs_copy(MepmlAttrs *dst, const MepmlAttrs *src);
bool mepml_attrs_equal(const MepmlAttrs *a, const MepmlAttrs *b);
// The first attribute named `name`, NULL when there is none.
const Str *mepml_attrs_find(const MepmlAttrs *a, StrView name);
// Sorted by name: the value for `name`, NULL when there is none.
const Str *mepml_fields_get(const MepmlAttrs *a, StrView name);
// Sorted by name: the value for `name`, inserted empty in its place when
// there is none (std::map's operator[]).
Str *mepml_fields_put(MepmlAttrs *a, StrView name);

typedef struct MepmlElement {
    Str name;          // "heading", "box", "bold" ...
    MepmlAttrs attrs;  // ("level", "2"), ("kind", "definition")
    Str part;          // "" for the element itself, else "label", "markup" ...
} MepmlElement;

#define MEPML_ELEMENT_INIT {STR_INIT, {NULL, 0, 0}, STR_INIT}

void mepml_element_init(MepmlElement *e);
// An element named `name` (*e is not initialized beforehand).
void mepml_element_make(MepmlElement *e, StrView name);
// `name` with one attribute (*e is not initialized beforehand).
void mepml_element_make_attr(MepmlElement *e, StrView name, StrView attr, StrView value);
void mepml_element_free(MepmlElement *e);
// *dst (initialized) becomes a copy of *src.
void mepml_element_copy(MepmlElement *dst, const MepmlElement *src);
// The attribute's value, NULL when the element has none by that name.
const Str *mepml_element_attr(const MepmlElement *e, StrView attr);
// Adds an attribute; returns `e`.
MepmlElement *mepml_element_with(MepmlElement *e, StrView attr, StrView value);
// *out (not initialized beforehand) becomes this element's `part`.
void mepml_element_part(const MepmlElement *e, StrView part, MepmlElement *out);

typedef struct MepmlElements {
    MepmlElement *items;
    size_t len;
    size_t cap;
} MepmlElements;

// Frees each element and the list.
void mepml_elements_free(MepmlElements *l);

// Pointers to elements, outermost first: a path from the document down.
typedef struct MepmlElementPtrs {
    const MepmlElement **items;
    size_t len;
    size_t cap;
} MepmlElementPtrs;

// Every distinct path from the document down to an element, as a trie: a
// node is an element under its parent node. A document's thousands of
// spans share a few dozen paths, so a style is computed once per node
// rather than once per span.
typedef struct MepmlElementNode {
    int parent;  // -1: directly under the root
    MepmlElement element;
} MepmlElementNode;

typedef struct MepmlElementPaths {
    struct {
        MepmlElementNode *items;
        size_t len;
        size_t cap;
    } nodes;
    StrMap index;  // key -> int node
} MepmlElementPaths;

void mepml_element_paths_init(MepmlElementPaths *p);
void mepml_element_paths_free(MepmlElementPaths *p);
// The node for `element` under `parent` (-1 for the root), made on first use.
int mepml_element_paths_intern(MepmlElementPaths *p, int parent, const MepmlElement *element);
// The elements from the outermost down to `node`, appended to *out.
void mepml_element_paths_path(const MepmlElementPaths *p, int node, MepmlElementPtrs *out);

#ifdef __cplusplus
}
#endif

#ifdef __cplusplus
// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// The C++ value types stay (the editor builds element chains and keeps
// ElementPaths by value); they convert to the C ones per call.
#include <cstring>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include "base/cxx_shim.h"
#include "base/mem.h"

namespace mepml {

struct Element {
    std::string name;  // "heading", "box", "bold" ...
    std::vector<std::pair<std::string, std::string>> attrs;  // ("level", "2"), ("kind", "definition")
    std::string part;  // "" for the element itself, else "label", "markup" ...

    Element() = default;
    explicit Element(std::string n) : name(std::move(n)) {}
    Element(std::string n, std::string attr, std::string value) : name(std::move(n)) {
        attrs.emplace_back(std::move(attr), std::move(value));
    }
    // The attribute's value, nullptr when the element has none by that name.
    const std::string *Attr(const std::string &attr) const {
        for (const auto &kv : attrs)
            if (kv.first == attr) return &kv.second;
        return nullptr;
    }
    Element &With(std::string attr, std::string value = "") {
        attrs.emplace_back(std::move(attr), std::move(value));
        return *this;
    }
    // This element's `part`.
    Element Part(std::string p) const {
        Element e = *this;
        e.part = std::move(p);
        return e;
    }
};

// Every distinct path from the document down to an element, as a trie: a
// node is an element under its parent node. A document's thousands of
// spans share a few dozen paths, so a style is computed once per node
// rather than once per span.
struct ElementPaths {
    struct Node {
        int parent = -1;  // -1: directly under the root
        Element element;
    };
    std::vector<Node> nodes;

    // The node for `element` under `parent` (-1 for the root), made on first use.
    int Intern(int parent, const Element &element) {
        // (Nodes appended without interning -- shim_detail::PathsFromC's,
        // distinct already -- are indexed on the first Intern after them.)
        for (; indexed_ < nodes.size(); indexed_++)
            index_.emplace(Key(nodes[indexed_].parent, nodes[indexed_].element), static_cast<int>(indexed_));
        std::string key = Key(parent, element);
        auto it = index_.find(key);
        if (it != index_.end()) return it->second;
        const int id = static_cast<int>(nodes.size());
        nodes.push_back({parent, element});
        indexed_ = nodes.size();
        index_.emplace(std::move(key), id);
        return id;
    }
    // The elements from the outermost down to `node`.
    std::vector<const Element *> Path(int node) const {
        std::vector<const Element *> out;
        for (int n = node; n >= 0 && n < static_cast<int>(nodes.size()); n = nodes[static_cast<size_t>(n)].parent)
            out.push_back(&nodes[static_cast<size_t>(n)].element);
        return {out.rbegin(), out.rend()};
    }

  private:
    static std::string Key(int parent, const Element &element) {
        std::string key = std::to_string(parent);
        key += '\x1f';
        key += element.name;
        key += '\x1f';
        key += element.part;
        for (const auto &kv : element.attrs) {
            key += '\x1f';
            key += kv.first;
            key += '=';
            key += kv.second;
        }
        return key;
    }
    std::unordered_map<std::string, int> index_;
    size_t indexed_ = 0;  // nodes[0, indexed_) are in index_
};

namespace shim_detail {

// A C list's next element, zeroed (C++ cannot use array.h's macros).
template <class L> auto *PushZeroed(L *l) {
    using T = std::remove_reference_t<decltype(*l->items)>;
    if (l->len == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 4;
        l->items = static_cast<T *>(xrealloc(static_cast<void *>(l->items), l->cap * sizeof(T)));
    }
    std::memset(static_cast<void *>(&l->items[l->len]), 0, sizeof(T));
    return &l->items[l->len++];
}

inline void AttrsToC(const std::vector<std::pair<std::string, std::string>> &in, MepmlAttrs *out) {
    for (const auto &kv : in) mepml_attrs_push(out, mepc::sv(kv.first), mepc::sv(kv.second));
}
inline std::vector<std::pair<std::string, std::string>> AttrsFromC(const MepmlAttrs &in) {
    std::vector<std::pair<std::string, std::string>> out;
    out.reserve(in.len);
    for (size_t i = 0; i < in.len; i++) out.emplace_back(mepc::to_std(in.items[i].name), mepc::to_std(in.items[i].value));
    return out;
}
// *out is initialized here.
inline void ElementToC(const Element &in, MepmlElement *out) {
    mepml_element_make(out, mepc::sv(in.name));
    AttrsToC(in.attrs, &out->attrs);
    str_set(&out->part, mepc::sv(in.part));
}
inline Element ElementFromC(const MepmlElement &in) {
    Element e;
    e.name = mepc::to_std(in.name);
    e.attrs = AttrsFromC(in.attrs);
    e.part = mepc::to_std(in.part);
    return e;
}

// A C copy of a list of elements, freed with it.
struct CElements {
    MepmlElements l = {nullptr, 0, 0};
    std::vector<const MepmlElement *> ptrs;
    CElements() = default;
    explicit CElements(const std::vector<Element> &in) {
        for (const Element &e : in) Add(e);
        Ptrs();
    }
    explicit CElements(const std::vector<const Element *> &in) {
        for (const Element *e : in) Add(*e);
        Ptrs();
    }
    void Add(const Element &e) { ElementToC(e, PushZeroed(&l)); }
    void Ptrs() {
        ptrs.clear();
        for (size_t i = 0; i < l.len; i++) ptrs.push_back(&l.items[i]);
    }
    ~CElements() { mepml_elements_free(&l); }
    CElements(const CElements &) = delete;
    CElements &operator=(const CElements &) = delete;
};

// *out (initialized) gets every node of `in`, in order: the same ids.
inline void PathsToC(const ElementPaths &in, MepmlElementPaths *out) {
    for (const ElementPaths::Node &n : in.nodes) {
        MepmlElement e;
        ElementToC(n.element, &e);
        mepml_element_paths_intern(out, n.parent, &e);
        mepml_element_free(&e);
    }
}
// (The C paths' nodes are distinct, interned by the same key: they are
// appended as they are, and indexed only if something interns more.)
inline void PathsFromC(const MepmlElementPaths &in, ElementPaths *out) {
    *out = ElementPaths();
    out->nodes.reserve(in.nodes.len);
    for (size_t i = 0; i < in.nodes.len; i++) out->nodes.push_back({in.nodes.items[i].parent, ElementFromC(in.nodes.items[i].element)});
}

}  // namespace shim_detail

}  // namespace mepml
#endif

#endif  // MEP_MEPML_ELEMENT_H
