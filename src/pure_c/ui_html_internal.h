#ifndef MEP_PURE_C_UI_HTML_INTERNAL_H
#define MEP_PURE_C_UI_HTML_INTERNAL_H
#include "ui_state.h"
#include <stdlib.h>
#include <ctype.h>

static inline bool html_tag(const DomNode *node, const char *name) {
    return sv_eq_cstr(str_view(&node->tag), name);
}

static inline StrView html_attr(const DomNode *node, const char *name) {
    const Str *attr = dom_attr(node, name);
    return attr ? str_view(attr) : SV_LIT("");
}

static inline float attr_px(const DomNode *node, const char *name) {
    const Str *attr = dom_attr(node, name);
    return attr ? (float)strtod(str_cstr(attr), NULL) : 0;
}

static inline float edge_width(HtmlBorderEdge edge, float scale) {
    return edge.present ? fmaxf(1, edge.width_px * scale) : 0;
}

static inline void free_words(HtmlPendingWordList *words) {
    for (size_t i = 0; i < words->len; i++)
        HtmlPendingWordFree(&words->items[i]);
    array_free(words);
}

#endif
