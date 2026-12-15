#pragma once
// An HTML page as a screen reader meets it (a11y_doc.h): its headings,
// paragraphs, lists and tables from the DOM (html_doc.h), an <img> as its
// alt (alt="" or role="presentation": decoration), a formula as the
// aria-label of what wraps it, a table's description from aria-description
// (or the older summary), the page's language from <html lang> and its
// title from <title>. What aria-hidden hides is left out.

#include "a11y_doc.h"

typedef struct DomNode DomNode;

#ifdef __cplusplus
extern "C" {
#endif

// Both entry points initialize out. Release it with a11y_document_free.
void a11y_from_html_dom(const DomNode *root, A11yDocument *out);
void a11y_from_html(StrView html, A11yDocument *out);

#ifdef __cplusplus
}

namespace a11y {

inline Document FromHtmlDom(const DomNode *root) {
    struct Owned {
        A11yDocument doc;
        ~Owned() { a11y_document_free(&doc); }
    } native;
    a11y_from_html_dom(root, &native.doc);
    return shim_detail::FromC(native.doc);
}

inline Document FromHtml(const std::string &html) {
    struct Owned {
        A11yDocument doc;
        ~Owned() { a11y_document_free(&doc); }
    } native;
    a11y_from_html(mepc::sv(html), &native.doc);
    return shim_detail::FromC(native.doc);
}

}  // namespace a11y

#endif
