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

#ifdef __cplusplus
extern "C" {
#endif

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

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// The C++ model stays: the format readers (a11y_html, a11y_pdf,
// mepml_a11y) build it field by field. Each question converts it to the
// C tree for the length of the call.
#include <string>
#include <vector>

#include "base/cxx_shim.h"

namespace a11y {

enum class Role {
    Document,
    Section,
    Title,
    Heading,
    Paragraph,
    Text,
    List,
    ListItem,
    Label,
    Table,
    Row,
    HeaderCell,
    Cell,
    Figure,
    Formula,
    Caption,
    Code,
    Quote,
    Note,
    Link,
    Group,
};

struct Node {
    Role role = Role::Group;
    std::string tag;
    int level = 0;
    std::string text;
    std::string alt;
    bool has_alt = false;
    bool decorative = false;
    std::string summary;
    std::string scope;
    std::string lang;
    int page = -1;
    int line = -1;
    bool has_box = false;
    double box[4] = {0, 0, 0, 0};
    std::vector<Node> children;
};

struct Document {
    std::string format;
    std::string title;
    std::string lang;
    bool tagged = true;
    bool spaced = true;
    Node root;
};

struct Line {
    std::string text;
    int depth = 0;
    int page = -1;
    int line = -1;
};

enum class Severity { Error, Warning, Info };

struct Issue {
    Severity severity = Severity::Warning;
    std::string code;
    std::string message;
    int page = -1;
    int line = -1;
};

namespace shim_detail {

inline void ToC(const Node &in, A11yNode *n) {
    n->role = static_cast<A11yRole>(in.role);
    str_set(&n->tag, mepc::sv(in.tag));
    n->level = in.level;
    str_set(&n->text, mepc::sv(in.text));
    str_set(&n->alt, mepc::sv(in.alt));
    n->has_alt = in.has_alt;
    n->decorative = in.decorative;
    str_set(&n->summary, mepc::sv(in.summary));
    str_set(&n->scope, mepc::sv(in.scope));
    str_set(&n->lang, mepc::sv(in.lang));
    n->page = in.page;
    n->line = in.line;
    n->has_box = in.has_box;
    for (int i = 0; i < 4; i++) n->box[i] = in.box[i];
    for (const Node &c : in.children) ToC(c, a11y_node_push(n));
}

inline Node FromC(const A11yNode &n) {
    Node out;
    out.role = static_cast<Role>(n.role);
    out.tag = mepc::to_std(n.tag);
    out.level = n.level;
    out.text = mepc::to_std(n.text);
    out.alt = mepc::to_std(n.alt);
    out.has_alt = n.has_alt;
    out.decorative = n.decorative;
    out.summary = mepc::to_std(n.summary);
    out.scope = mepc::to_std(n.scope);
    out.lang = mepc::to_std(n.lang);
    out.page = n.page;
    out.line = n.line;
    out.has_box = n.has_box;
    for (int i = 0; i < 4; i++) out.box[i] = n.box[i];
    out.children.reserve(n.nchildren);
    for (size_t i = 0; i < n.nchildren; i++) out.children.push_back(FromC(n.children[i]));
    return out;
}

/** @brief The C++ form of a document a C reader built (a11y_pdf). */
inline Document FromC(const A11yDocument &d) {
    Document out;
    out.format = mepc::to_std(d.format);
    out.title = mepc::to_std(d.title);
    out.lang = mepc::to_std(d.lang);
    out.tagged = d.tagged;
    out.spaced = d.spaced;
    out.root = FromC(d.root);
    return out;
}

struct CDoc {
    A11yDocument d;
    explicit CDoc(const Document &doc) {
        a11y_document_init(&d);
        str_set(&d.format, mepc::sv(doc.format));
        str_set(&d.title, mepc::sv(doc.title));
        str_set(&d.lang, mepc::sv(doc.lang));
        d.tagged = doc.tagged;
        d.spaced = doc.spaced;
        ToC(doc.root, &d.root);
    }
    ~CDoc() { a11y_document_free(&d); }
    CDoc(const CDoc &) = delete;
    CDoc &operator=(const CDoc &) = delete;
};

inline std::vector<Line> TakeLines(A11yLines &l) {
    std::vector<Line> out;
    out.reserve(l.len);
    for (size_t i = 0; i < l.len; i++) {
        Line line;
        line.text = mepc::to_std(l.items[i].text);
        line.depth = l.items[i].depth;
        line.page = l.items[i].page;
        line.line = l.items[i].line;
        out.push_back(std::move(line));
    }
    a11y_lines_free(&l);
    return out;
}

}  // namespace shim_detail

inline const char *RoleName(Role role) { return a11y_role_name(static_cast<A11yRole>(role)); }
inline const char *SeverityName(Severity s) { return a11y_severity_name(static_cast<A11ySeverity>(s)); }

inline std::string InlineText(const Document &doc, const Node &node) {
    shim_detail::CDoc c(doc);
    A11yNode n;
    a11y_node_init(&n);
    shim_detail::ToC(node, &n);
    Str out = STR_INIT;
    a11y_inline_text(&c.d, &n, &out);
    a11y_node_free(&n);
    return mepc::take_std(out);
}

inline std::vector<Line> Read(const Document &doc) {
    shim_detail::CDoc c(doc);
    A11yLines l = {nullptr, 0, 0};
    a11y_read(&c.d, &l);
    return shim_detail::TakeLines(l);
}

inline std::vector<Line> Outline(const Document &doc, int text_cols = 60) {
    shim_detail::CDoc c(doc);
    A11yLines l = {nullptr, 0, 0};
    a11y_outline(&c.d, text_cols, &l);
    return shim_detail::TakeLines(l);
}

inline std::vector<Issue> Check(const Document &doc) {
    shim_detail::CDoc c(doc);
    A11yIssues is = {nullptr, 0, 0};
    a11y_check(&c.d, &is);
    std::vector<Issue> out;
    for (size_t i = 0; i < is.len; i++) {
        Issue issue;
        issue.severity = static_cast<Severity>(is.items[i].severity);
        issue.code = is.items[i].code;
        issue.message = mepc::to_std(is.items[i].message);
        issue.page = is.items[i].page;
        issue.line = is.items[i].line;
        out.push_back(std::move(issue));
    }
    a11y_issues_free(&is);
    return out;
}

inline std::string Report(const Document &doc, const std::string &what) {
    shim_detail::CDoc c(doc);
    Str out = STR_INIT;
    a11y_report(&c.d, mepc::sv(what), &out);
    return mepc::take_std(out);
}

}  // namespace a11y
#endif

#endif  // MEP_A11Y_DOC_H
