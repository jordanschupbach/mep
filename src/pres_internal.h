#ifndef MEP_PRES_INTERNAL_H
#define MEP_PRES_INTERNAL_H

// What src/pres_pptx.c and src/pres_odp.c share: XML lookups that
// ignore namespace prefixes (producers pick their own), colour arithmetic,
// and XML escaping. Not part of pres_doc.h's interface.

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"
#include "pres_doc.h"
#include "xml_doc.h"

#ifdef __cplusplus
extern "C" {
#endif

// A list of (borrowed) nodes; free with pres_nodes_free.
typedef struct PresNodes {
    XmlNode **items;
    size_t len, cap;
} PresNodes;
void pres_nodes_free(PresNodes *l);

// "p:sp" -> "sp".
const char *pres_local(const char *name);
bool pres_is(const XmlNode *n, const char *local);
// The first child element whose local name is `local` (NULL for none).
XmlNode *pres_child(const XmlNode *n, const char *local);
PresNodes pres_children(const XmlNode *n, const char *local);
PresNodes pres_elements(const XmlNode *n);
// Follows a path of local names ("spPr/xfrm/off").
XmlNode *pres_path(const XmlNode *n, const char *path);
// An attribute by local name ("r:embed" found as "embed"); "" for none.
// The string lives as long as the node.
const char *pres_attr(const XmlNode *n, const char *local);
bool pres_has_attr(const XmlNode *n, const char *local);
// Every text node below `n`, run together (appended to `out`).
void pres_all_text(const XmlNode *n, Str *out);
// The document element of an XML text (false when it does not parse).
bool pres_parse_xml(StrView text, XmlDocument *doc, XmlNode **root);

// For element content and attribute values (appended to `out`).
void pres_esc(Str *out, StrView s);

// RRGGBB <-> components, and PowerPoint's luminance modulation
// (<a:lumMod>/<a:lumOff>, in 1/1000 %), applied in HSL.
Str pres_apply_lum(StrView rgb, int lum_mod, int lum_off);
Str pres_apply_shade(StrView rgb, int shade, int tint);

// "a/b/../c.xml" -> "a/c.xml"; a relationship target resolved against the
// directory of the part that owns it.
Str pres_resolve_part(StrView owner_part, StrView target);

Str pres_ext_of(StrView path);  // "png", lower case
const char *pres_mime_for_ext(StrView ext);

#ifdef __cplusplus
}
#endif

#endif  // MEP_PRES_INTERNAL_H
