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

#endif  // MEP_MEPML_ELEMENT_H
