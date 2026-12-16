#ifndef MEP_A11Y_DOC_H
#define MEP_A11Y_DOC_H

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

// A document as a screen reader meets it: not its pages or its markup but
// what each piece *is* -- a heading and its level, a paragraph, a table and
// which of its cells head a column, a figure and the text that stands for
// it, a formula and how it is read aloud. One model for every format mep
// reads or writes, so the same three questions can be asked of all of them:
//
//   Read     how the document reads, line by line, to someone who cannot
//            see it (figures as their alt text, tables cell by cell under
//            their headers, decoration left out)
//   Outline  its structure, as a tree
//   Check    what is missing for such a reader (a figure with no alt text,
//            a table with no header row, no title, no language ...)
//
// Each format builds the model its own way: mepml from its parse
// (mepml_a11y.h), a PDF from its structure tree and marked content
// (a11y_pdf.h), HTML from its DOM (a11y_html.h). Deliberately free of all
// of them, and of raylib: plain data and pure functions.

typedef enum A11yRole {
    A11Y_DOCUMENT,
    A11Y_SECTION,  // a part of the document: a slide, a titled box, an abstract
    A11Y_TITLE,    // the document's own title, where the document shows it
    A11Y_HEADING,  // `level` 1..6
    A11Y_PARAGRAPH,
    A11Y_TEXT,  // a run of text: `text`; no children
    A11Y_LIST,
    A11Y_LIST_ITEM,
    A11Y_LABEL,  // a list item's bullet or number
    A11Y_TABLE,
    A11Y_ROW,
    A11Y_HEADER_CELL,  // `scope`: "column" or "row"
    A11Y_CELL,
    A11Y_FIGURE,
    A11Y_FORMULA,
    A11Y_CAPTION,
    A11Y_CODE,
    A11Y_QUOTE,
    A11Y_NOTE,  // a callout, a footnote
    A11Y_LINK,
    A11Y_GROUP,  // holds its children and says nothing itself
} A11yRole;

// a11y_node_init: a Group, page/line -1. Owns its strings and children.
typedef struct A11yNode {
    A11yRole role;
    Str tag;    // what the format calls it ("H2", "img", "image")
    int level;  // Heading
    Str text;   // Text
    // The text that stands for the node (a figure's, a formula's).
    // `has_alt` tells an empty one from none; an empty one on a figure
    // says it only decorates (`decorative`), and it is then not read.
    Str alt;
    bool has_alt;
    bool decorative;
    Str summary;  // Table: what it shows, for a reader who cannot see it
    Str scope;    // HeaderCell
    Str lang;     // where it differs from the document's
    // Where it is: a 0-based page and a box on it in points (left, bottom,
    // right, top; y up) for a paged format, a 0-based source line for a
    // text one. -1 / no box when unknown.
    int page;
    int line;
    bool has_box;
    double box[4];
    struct A11yNode *children;
    size_t nchildren, children_cap;
} A11yNode;

void a11y_node_init(A11yNode *n);
void a11y_node_free(A11yNode *n);
// Appends an initialized child and returns it (valid until the next push).
A11yNode *a11y_node_push(A11yNode *parent);

// a11y_document_init: tagged and spaced, a Group root.
typedef struct A11yDocument {
    Str format;  // "mepml", "pdf", "html"
    Str title;
    Str lang;  // a BCP 47 tag, "" when the document names none
    // False for a document with no structure of its own to read (a PDF
    // that is not tagged): the tree is then only its text, in page order.
    bool tagged;
    // Text runs carry their own spacing (true for markup; a PDF's are
    // glyphs, joined with a space between runs).
    bool spaced;
    A11yNode root;
} A11yDocument;

void a11y_document_init(A11yDocument *d);
void a11y_document_free(A11yDocument *d);

const char *a11y_role_name(A11yRole role);

// A subtree as one line of text (appended to *out): figures and formulas
// as their alt text, decoration left out.
void a11y_inline_text(const A11yDocument *doc, const A11yNode *node, Str *out);

typedef struct A11yLine {
    Str text;
    int depth;  // indent, in steps
    int page;   // of the node the line is for
    int line;
} A11yLine;

typedef struct A11yLines {
    A11yLine *items;
    size_t len, cap;
} A11yLines;

void a11y_lines_free(A11yLines *lines);

// The document as it reads to someone who cannot see it (appended).
void a11y_read(const A11yDocument *doc, A11yLines *out);
// Its structure: one line per node, text cut to `text_cols` columns
// (60 by default; appended).
void a11y_outline(const A11yDocument *doc, int text_cols, A11yLines *out);

typedef enum A11ySeverity { A11Y_ERROR, A11Y_WARNING, A11Y_INFO } A11ySeverity;

typedef struct A11yIssue {
    A11ySeverity severity;
    const char *code;  // "figure-alt", "table-header", "doc-title" ... (static)
    Str message;
    int page;
    int line;
} A11yIssue;

typedef struct A11yIssues {
    A11yIssue *items;
    size_t len, cap;
} A11yIssues;

void a11y_issues_free(A11yIssues *issues);

// What a reader who cannot see the document is missing, most serious
// kind first within the document's order (appended).
void a11y_check(const A11yDocument *doc, A11yIssues *out);
const char *a11y_severity_name(A11ySeverity s);

// Read / Outline / Check as plain text (`what`: "read", "tree", "check"),
// lines indented two spaces a step, each issue as "error: message (page 3)".
// Appended to *out.
void a11y_report(const A11yDocument *doc, StrView what, Str *out);

#endif  // MEP_A11Y_DOC_H
