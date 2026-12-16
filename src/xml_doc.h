#ifndef MEP_XML_DOC_H
#define MEP_XML_DOC_H

// mep's own in-house minimal XML DOM parser + writer -- see
// PUGIXML_REMOVAL_PLAN.md for the full writeup. Replaces the vendored
// `pugixml` dependency for src/office_doc.c/office_odt.c/
// doc_export.c's DOCX/ODT XML-part reading and writing.
//
// Its original C++ interface was shaped like pugixml's own lightweight-handle
// API (`xml::xml_node`/`xml_attribute`/`xml_document`, `node`/`attribute`/
// `children`/`append_child`/`append_attribute`/`set_value`/`save` with the
// same call shapes) rather than a from-scratch redesign, so the module's
// three consumers kept their reading/writing logic almost verbatim when
// pugixml was removed. See that plan's Scoping decisions for what's deliberately
// NOT supported: XPath, namespace resolution (prefixed names like
// "w:pPr" are opaque strings, matching every real call site), DTD/
// external-entity resolution, non-UTF-8 encodings, streaming parse.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/str.h"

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

#endif  // MEP_XML_DOC_H
