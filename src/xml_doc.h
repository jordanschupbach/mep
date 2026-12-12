#ifndef MEP_XML_DOC_H
#define MEP_XML_DOC_H

// mep's own in-house minimal XML DOM parser + writer -- see
// PUGIXML_REMOVAL_PLAN.md for the full writeup. Replaces the vendored
// `pugixml` dependency for src/office_doc.cpp/office_odt.cpp/
// doc_export.cpp's DOCX/ODT XML-part reading and writing.
//
// The C++ shim below keeps it shaped like pugixml's own lightweight-handle API (`xml::
// xml_node`/`xml_attribute`/`xml_document`, `node`/`attribute`/`children`/
// `append_child`/`append_attribute`/`set_value`/`save` with the same call
// shapes) rather than a from-scratch redesign -- every one of this
// module's three consumers keeps its existing reading/writing logic
// almost verbatim, needing only a namespace/type-name retarget, not a
// rewrite. See that plan's Scoping decisions for what's deliberately
// NOT supported: XPath, namespace resolution (prefixed names like
// "w:pPr" are opaque strings, matching every real call site), DTD/
// external-entity resolution, non-UTF-8 encodings, streaming parse.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum XmlNodeType {
    XML_NODE_NULL,
    XML_NODE_DOCUMENT,
    XML_NODE_ELEMENT,
    XML_NODE_PCDATA,
    XML_NODE_CDATA,
    XML_NODE_DECLARATION,
} XmlNodeType;

typedef struct XmlAttr {
    Str name;
    Str value;
} XmlAttr;

typedef struct XmlNode XmlNode;
struct XmlNode {
    XmlNodeType type;
    Str name;   // element/declaration tag name; unused for pcdata/cdata
    Str value;  // text content; only meaningful for pcdata/cdata
    XmlAttr *attrs;
    size_t nattrs, attrs_cap;
    XmlNode **children;  // owned; each child's address is stable
    size_t nchildren, children_cap;
    XmlNode *parent;
};

#define XML_NO_ATTR SIZE_MAX

// -- Nodes (NULL is "no node" everywhere, as pugixml's empty handle was) --
const char *xml_node_name(const XmlNode *n);
const char *xml_node_value(const XmlNode *n);
XmlNodeType xml_node_type(const XmlNode *n);
/** @brief The first element child called `name`, or NULL. */
XmlNode *xml_node_child(const XmlNode *n, const char *name);
XmlNode *xml_node_first_child(const XmlNode *n);
XmlNode *xml_node_next_sibling(const XmlNode *n);
/** @brief The index of attribute `name` in n->attrs, or XML_NO_ATTR. */
size_t xml_node_attribute(const XmlNode *n, const char *name);
XmlNode *xml_node_append_child(XmlNode *n, XmlNodeType type);
XmlNode *xml_node_append_element(XmlNode *n, const char *name);
/** @brief A new element child placed before `anchor` (appended when `anchor` is not a child). */
XmlNode *xml_node_insert_element_before(XmlNode *n, const char *name, const XmlNode *anchor);
/** @brief Appends attribute `name` with an empty value; returns its index (XML_NO_ATTR for a NULL node). */
size_t xml_node_append_attribute(XmlNode *n, const char *name);
/** @brief Removes and frees `child` (and its subtree); false if it is not a child of `n`. */
bool xml_node_remove_child(XmlNode *n, const XmlNode *child);
void xml_node_set_value(XmlNode *n, const char *v);

// -- Attributes, addressed as (node, index) --
bool xml_attr_valid(const XmlNode *owner, size_t index);
const char *xml_attr_as_string(const XmlNode *owner, size_t index, const char *def);
/** @brief The value as std::stoi read it (leading blanks, a sign, digits); `def` if empty, invalid or out of int range. */
int xml_attr_as_int(const XmlNode *owner, size_t index, int def);
void xml_attr_set_value(XmlNode *owner, size_t index, const char *v);

// -- Text: the first pcdata/cdata child --
const char *xml_text_get(const XmlNode *n);
/** @brief Sets the first pcdata/cdata child's text, appending a pcdata child if there is none. */
void xml_text_set(XmlNode *n, const char *v);

// -- Documents --
typedef struct XmlDocument {
    XmlNode *root;  // the node_document node
} XmlDocument;

void xml_document_init(XmlDocument *doc);
void xml_document_free(XmlDocument *doc);
void xml_document_reset(XmlDocument *doc);
/**
 * @brief Parses `size` bytes, replacing the tree. Lenient: false (with a
 * description in `*description` when given) only for an empty buffer or
 * one with no element in it.
 */
bool xml_document_load(XmlDocument *doc, const void *data, size_t size, Str *description);
/** @brief The first element at the top level, or NULL. */
XmlNode *xml_document_element(const XmlDocument *doc);
/** @brief Appends the whole document as XML text (no formatting) to `out`. */
void xml_document_save(const XmlDocument *doc, Str *out);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <cstddef>
#include <memory>
#include <ostream>
#include <string>
#include <vector>

#include "base/cxx_shim.h"

namespace xml {

enum xml_node_type {
    node_null = XML_NODE_NULL,
    node_document = XML_NODE_DOCUMENT,
    node_element = XML_NODE_ELEMENT,
    node_pcdata = XML_NODE_PCDATA,
    node_cdata = XML_NODE_CDATA,
    node_declaration = XML_NODE_DECLARATION,
};
enum xml_parse_flags { parse_default };
enum xml_encoding { encoding_utf8 };
enum xml_format_flags { format_raw };
using Node = ::XmlNode;

class xml_attribute {
public:
    xml_attribute() = default;
    xml_attribute(Node *owner, std::size_t index) : owner_(owner), index_(index) {}
    explicit operator bool() const { return xml_attr_valid(owner_, index_); }
    bool operator!() const { return !static_cast<bool>(*this); }
    const char *as_string(const char *def = "") const { return xml_attr_as_string(owner_, index_, def); }
    int as_int(int def = 0) const { return xml_attr_as_int(owner_, index_, def); }
    void set_value(const char *v) { xml_attr_set_value(owner_, index_, v); }
    void set_value(const std::string &v) { set_value(v.c_str()); }
    void set_value(int v) { set_value(std::to_string(v)); }
    void set_value(unsigned int v) { set_value(std::to_string(v)); }

private:
    Node *owner_ = nullptr;
    std::size_t index_ = static_cast<std::size_t>(-1);
};

class xml_text {
public:
    explicit xml_text(Node *n) : node_(n) {}
    const char *get() const { return xml_text_get(node_); }
    void set(const char *v) { xml_text_set(node_, v); }
    void set(const std::string &v) { set(v.c_str()); }

private:
    Node *node_ = nullptr;
};

class xml_node {
public:
    xml_node() = default;
    explicit xml_node(Node *n) : node_(n) {}
    explicit operator bool() const { return node_ != nullptr; }
    bool operator!() const { return node_ == nullptr; }
    bool empty() const { return node_ == nullptr; }
    bool operator==(const xml_node &o) const { return node_ == o.node_; }
    /** @brief The C node this handle wraps (NULL for an empty handle), for the C APIs. */
    Node *c_node() const { return node_; }
    const char *name() const { return xml_node_name(node_); }
    const char *value() const { return xml_node_value(node_); }
    xml_node_type type() const { return static_cast<xml_node_type>(::xml_node_type(node_)); }
    xml_node child(const char *name) const { return xml_node(xml_node_child(node_, name)); }
    std::vector<xml_node> children() const {
        std::vector<xml_node> out;
        if (!node_) return out;
        out.reserve(node_->nchildren);
        for (size_t i = 0; i < node_->nchildren; i++) out.emplace_back(node_->children[i]);
        return out;
    }
    std::vector<xml_node> children(const char *name) const {
        std::vector<xml_node> out;
        if (!node_) return out;
        for (size_t i = 0; i < node_->nchildren; i++) {
            Node *c = node_->children[i];
            if (c->type == XML_NODE_ELEMENT && std::string(str_cstr(&c->name), c->name.len) == name) out.emplace_back(c);
        }
        return out;
    }
    xml_node first_child() const { return xml_node(xml_node_first_child(node_)); }
    xml_node next_sibling() const { return xml_node(xml_node_next_sibling(node_)); }
    xml_attribute attribute(const char *name) const {
        const size_t i = xml_node_attribute(node_, name);
        return i == XML_NO_ATTR ? xml_attribute() : xml_attribute(node_, i);
    }
    xml_text text() const { return xml_text(node_); }
    xml_node append_child(const char *name) { return xml_node(xml_node_append_element(node_, name)); }
    xml_node append_child(xml_node_type type) {
        return xml_node(xml_node_append_child(node_, static_cast<XmlNodeType>(type)));
    }
    xml_node insert_child_before(const char *name, const xml_node &anchor) {
        return xml_node(xml_node_insert_element_before(node_, name, anchor.node_));
    }
    xml_attribute append_attribute(const char *name) {
        const size_t i = xml_node_append_attribute(node_, name);
        return i == XML_NO_ATTR ? xml_attribute() : xml_attribute(node_, i);
    }
    bool remove_child(const xml_node &child) { return xml_node_remove_child(node_, child.node_); }
    void set_value(const char *v) { xml_node_set_value(node_, v); }

private:
    Node *node_ = nullptr;
};

class xml_parse_result {
public:
    explicit xml_parse_result(bool ok, const char *desc = "") : ok_(ok), description_(desc) {}
    explicit operator bool() const { return ok_; }
    bool operator!() const { return !ok_; }
    const char *description() const { return description_.c_str(); }

private:
    bool ok_;
    std::string description_;
};

class xml_document {
public:
    xml_document() { xml_document_init(&doc_); }
    ~xml_document() { xml_document_free(&doc_); }
    xml_document(const xml_document &) = delete;
    xml_document &operator=(const xml_document &) = delete;
    xml_parse_result load_buffer(const void *data, std::size_t size, xml_parse_flags = parse_default,
                                 xml_encoding = encoding_utf8) {
        Str desc = STR_INIT;
        const bool ok = xml_document_load(&doc_, data, size, &desc);
        xml_parse_result r(ok, str_cstr(&desc));
        str_free(&desc);
        return r;
    }
    xml_node child(const char *name) const { return xml_node(doc_.root).child(name); }
    xml_node document_element() const { return xml_node(xml_document_element(&doc_)); }
    xml_node append_child(const char *name) { return xml_node(doc_.root).append_child(name); }
    xml_node append_child(xml_node_type type) { return xml_node(doc_.root).append_child(type); }
    void save(std::ostream &os, const char * = "", xml_format_flags = format_raw) const {
        Str out = STR_INIT;
        xml_document_save(&doc_, &out);
        os.write(str_cstr(&out), static_cast<std::streamsize>(out.len));
        str_free(&out);
    }
    void reset() { xml_document_reset(&doc_); }

private:
    XmlDocument doc_;
};

}  // namespace xml
#endif

#endif  // MEP_XML_DOC_H
