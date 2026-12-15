// A buffer's document as a screen reader meets it (mep.a11y): the PDF
// viewer's tagged structure, an HTML page's DOM, a mepml document's parse,
// or any other document file read by a11y_file.c.

#include "editor_mepml.h"

#include "a11y_doc.h"
#include "a11y_file.h"
#include "a11y_html.h"
#include "base/mem.h"
#include "base/str.h"
#include "editor_buffer_core.h"
#include "editor_html.h"
#include "editor_pdf.h"
#include "editor_state.h"
#include "editor_term.h"
#include "mepml_a11y.h"
#include "pdf_doc.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

bool editor_mepml_accessibility(EditorState *editor, int buffer_id, A11yDocument *own, const A11yDocument **doc, Str *error) {
    *doc = own;
    const BufferCore *buf = editor_mepml_host_buffer_at(editor, buffer_id);
    if (!buf) {
        str_set(error, SV_LIT("no such buffer"));
        return false;
    }
    const PdfBufferState *pdf = editor_pdf_buffer(editor, buffer_id);
    if (pdf) {
        if (!pdf->doc) {
            str_set(error, SV_LIT("the PDF is not loaded"));
            return false;
        }
        // The document's tree, built on first use and cached; an untagged
        // PDF without one reads as an empty document.
        const A11yDocument *d = pdf_file_accessibility(pdf->doc->file);
        if (d) *doc = d;
        return true;
    }
    const HtmlSession *html = editor_html_find(editor, buffer_id);
    if (html) {
        a11y_document_free(own);
        a11y_from_html_dom(html->doc.root, own);
        return true;
    }
    const StrView file = str_view(&buf->filename);
    // The extension after the last dot anywhere in the name, lowercased.
    size_t dot = file.len;
    while (dot > 0 && file.ptr[dot - 1] != '.') dot--;
    bool mepml = false;
    if (dot > 0) {
        const StrView ext = sv_make(file.ptr + dot, file.len - dot);
        mepml = ext.len == 5;
        for (size_t i = 0; mepml && i < 5; i++) mepml = tolower((unsigned char)ext.ptr[i]) == "mepml"[i];
    }
    if (mepml) {
        StrView *lines = xmalloc(xmul(buf->lines.len ? buf->lines.len : 1, sizeof *lines));
        for (size_t i = 0; i < buf->lines.len; i++) lines[i] = str_view(&buf->lines.items[i]);
        const MepmlReader reader = {editor_mepml_read_file_lines, NULL};
        MepmlDocument parsed;
        mepml_document_init(&parsed);
        mepml_parse_with_imports(file, lines, buf->lines.len, &reader, &parsed);
        free(lines);
        a11y_document_free(own);
        mepml_accessibility(&parsed, own);
        mepml_document_free(&parsed);
        return true;
    }
    if (file.len == 0 || editor_term_find(editor, buffer_id)) {
        str_set(error, SV_LIT("nothing here to read: open a document (mepml, PDF, HTML, docx, odt, Markdown, Org)"));
        return false;
    }
    A11yDocument read;
    memset(&read, 0, sizeof read);
    Str why = STR_INIT;
    const bool ok = a11y_from_file(str_cstr(&buf->filename), &read, &why, a11y_import_with_mepml, NULL);
    if (ok) {
        a11y_document_free(own);
        *own = read;
    } else {
        a11y_document_free(&read);
        str_set(error, str_view(&why));
    }
    str_free(&why);
    return ok;
}
