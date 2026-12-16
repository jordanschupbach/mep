#pragma once
// An HTML page as a screen reader meets it (a11y_doc.h): its headings,
// paragraphs, lists and tables from the DOM (html_doc.h), an <img> as its
// alt (alt="" or role="presentation": decoration), a formula as the
// aria-label of what wraps it, a table's description from aria-description
// (or the older summary), the page's language from <html lang> and its
// title from <title>. What aria-hidden hides is left out.

#include "a11y_doc.h"

typedef struct DomNode DomNode;

// Both entry points initialize out. Release it with a11y_document_free.
void a11y_from_html_dom(const DomNode *root, A11yDocument *out);
void a11y_from_html(StrView html, A11yDocument *out);

