#ifndef MEP_MEPML_DOC_H
#define MEP_MEPML_DOC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/str.h"
#include "mepml_element.h"
#include "mepml_style.h"

// mepml: mep's own lightweight markup language for literate-programming
// style documents (prose + math + executable code blocks + their results).
// The reference for everything the language can express is the repo's own
// test.mepml; help/mepml.org documents it for users.
//
// Deliberately raylib-free, same reasoning as org_doc.h: the parser, the
// per-line highlight spans the editor draws from, and the HTML exporter are
// pure functions over plain lines of text, so all of it is testable
// without a GL context (mepml_doc_test.cpp). editor.cpp owns turning the
// spans into Decorations; main.cpp's kBuiltinMepml owns keymaps, running
// code blocks and export.
//
// Positions follow the Decoration convention used everywhere else: 0-based
// line indices into the buffer's `lines`, byte columns, half-open ranges.
//
// C conventions here: a document's lines are given as `const StrView
// *lines, size_t n`. Out parameters point at initialized objects (each
// type's _init, or zero for the lists): a Str or a list is appended to, a
// struct filled in. Every struct with an _init is freed with its _free.

#ifdef __cplusplus
extern "C" {
#endif

// Small lists shared by the API.
typedef struct MepmlInts {
    int *items;
    size_t len;
    size_t cap;
} MepmlInts;
typedef struct MepmlSizes {
    size_t *items;
    size_t len;
    size_t cap;
} MepmlSizes;
typedef struct MepmlBools {
    bool *items;
    size_t len;
    size_t cap;
} MepmlBools;
// A pair of ints: a [begin, end) range, (line, line) ...
typedef struct MepmlIntPair {
    int first, second;
} MepmlIntPair;
typedef struct MepmlIntPairs {
    MepmlIntPair *items;
    size_t len;
    size_t cap;
} MepmlIntPairs;
// An int with a string: a result figure's (line, path), an alt text's
// (line, text).
typedef struct MepmlLineText {
    int line;
    Str text;
} MepmlLineText;
typedef struct MepmlLineTexts {
    MepmlLineText *items;
    size_t len;
    size_t cap;
} MepmlLineTexts;
void mepml_line_texts_free(MepmlLineTexts *l);
void mepml_line_texts_copy(MepmlLineTexts *dst, const MepmlLineTexts *src);

// Reads the file at `path` into *lines (empty, initialized), one string per
// line; false when the file cannot be read.
typedef bool (*MepmlReadFileFn)(void *ctx, StrView path, StrList *lines);
typedef struct MepmlReader {
    MepmlReadFileFn fn;
    void *ctx;
} MepmlReader;

// ---------------------------------------------------------------------------
// Values: `//? Option: Name=value` and ```{lang, Name=value} code headers.
// A value is an int if it parses entirely as one, else a double if it
// parses entirely as one, else a string ("quoted" strings lose their quotes
// and understand \" and \\ escapes).
typedef enum MepmlValueKind { MEPML_VALUE_INT, MEPML_VALUE_DOUBLE, MEPML_VALUE_STRING } MepmlValueKind;

// mepml_value_init: a String, 0, 0.0, "".
typedef struct MepmlValue {
    MepmlValueKind kind;
    long long i;
    double d;
    Str s;  // always holds the (unquoted) text, whatever the kind
} MepmlValue;

void mepml_value_init(MepmlValue *v);
void mepml_value_free(MepmlValue *v);
void mepml_value_copy(MepmlValue *dst, const MepmlValue *src);
// *out (initialized) is filled from `raw`.
void mepml_value_parse(StrView raw, MepmlValue *out);

// mepml_option_init: line -1.
typedef struct MepmlOption {
    Str name;
    MepmlValue value;
    int line;
} MepmlOption;
typedef struct MepmlOptions {
    MepmlOption *items;
    size_t len;
    size_t cap;
} MepmlOptions;

void mepml_option_init(MepmlOption *o);
void mepml_option_free(MepmlOption *o);
void mepml_option_copy(MepmlOption *dst, const MepmlOption *src);
void mepml_options_free(MepmlOptions *l);
void mepml_options_copy(MepmlOptions *dst, const MepmlOptions *src);

// ---------------------------------------------------------------------------
// Inline content.

typedef enum MepmlInlineKind {
    MEPML_INLINE_TEXT,
    MEPML_INLINE_BOLD,         // *x*
    MEPML_INLINE_ITALIC,       // ~x~
    MEPML_INLINE_UNDERLINE,    // _x_
    MEPML_INLINE_SUPERSCRIPT,  // ^x^
    MEPML_INLINE_SUBSCRIPT,    // ,,x,,
    MEPML_INLINE_SMALL,        // <x>
    MEPML_INLINE_BIG,          // >x<
    MEPML_INLINE_MONO,         // |x|        monospaced, still formatted inside
    MEPML_INLINE_HIGHLIGHT,    // =x=
    MEPML_INLINE_STRIKE,       // -x-
    MEPML_INLINE_INSERT,       // +x+
    MEPML_INLINE_DELETE,       // !x!
    MEPML_INLINE_VERBATIM,     // `x`        literal, no formatting inside
    MEPML_INLINE_LINK,         // [text|url] or [url]; `arg` is the url
    MEPML_INLINE_FONT,         // \f{family}{x};  `arg` is the family
    MEPML_INLINE_FONT_SIZE,    // \fs{pt}{x};     `arg` is the size in points
    MEPML_INLINE_COLOR,        // \color{c}{x};   `arg` is a name or #rrggbb
    MEPML_INLINE_CLASS,        // \class(name, x): `arg` is the name a style sheet selects
                               // it by (`.name`); no look of its own
    MEPML_INLINE_FOOTNOTE,     // \fn{x}; `number` is its 1-based document order
    MEPML_INLINE_CITE,         // \cite{key}   textual: Author (Year)
    MEPML_INLINE_CITEP,        // \citep{key}  parenthetical: (Author, Year)
    MEPML_INLINE_MATH,         // $x$ or \(x\); `text` is the TeX, `alt` any \alttext();
                               // `arg` is "display" for an inline $$x$$
    MEPML_INLINE_COMMENT,      // `text // comment` to the end of the line (not rendered)
    MEPML_INLINE_RAW,          // \raw(formats, text): `arg` the formats it is for, `text`
                               // written into those exports verbatim (see mepml_expand_commands)
    MEPML_INLINE_COMMAND,      // \name(args) calling a user command (\define): `arg` the
                               // name, `text` the arguments as written, `children` them
                               // parsed as prose -- how the editor shows the call
} MepmlInlineKind;

struct MepmlInline;
typedef struct MepmlInlines {
    struct MepmlInline *items;
    size_t len;
    size_t cap;
} MepmlInlines;

// All zero is a fresh Text inline (mepml_inline_init).
typedef struct MepmlInline {
    MepmlInlineKind kind;
    Str text;  // Text/Verbatim/Math contents, Cite key
    Str arg;   // Link url, Font family, FontSize size, Color colour
    Str alt;   // Math \alttext()
    int number;  // Footnote number
    MepmlInlines children;
    // Source range of the whole construct including its markup, as byte
    // offsets into the owning block's joined text (see MepmlBlock::text).
    int start, end;
    // Range of the construct's *content* (children / text) within it.
    int inner_start, inner_end;
} MepmlInline;

void mepml_inline_init(MepmlInline *x);
void mepml_inline_free(MepmlInline *x);
void mepml_inline_copy(MepmlInline *dst, const MepmlInline *src);
void mepml_inlines_free(MepmlInlines *l);
void mepml_inlines_copy(MepmlInlines *dst, const MepmlInlines *src);
// A run of inlines per paragraph (mepml_abstract_paragraphs).
typedef struct MepmlInlinesList {
    MepmlInlines *items;
    size_t len;
    size_t cap;
} MepmlInlinesList;
void mepml_inlines_list_free(MepmlInlinesList *l);

// ---------------------------------------------------------------------------
// Blocks.

typedef enum MepmlBlockKind {
    MEPML_BLOCK_PARAGRAPH,
    MEPML_BLOCK_HEADING,       // > / >> / >>> ... (up to 6)
    MEPML_BLOCK_COMMENT,       // // text  (not rendered in output)
    MEPML_BLOCK_CALLOUT,       // // NOTE: text (and following // lines)
    MEPML_BLOCK_META,          // //? Key: value (document metadata)
    MEPML_BLOCK_IMPORT,        // \import(path) (or @import{path})
    MEPML_BLOCK_CITATION,      // \citation(key, field = value, ...), @citation{key}{...} or BibTeX
    MEPML_BLOCK_MATH_BLOCK,    // $$ ... $$  or  \[ ... \]
    MEPML_BLOCK_CODE,          // ```{lang, opts} ... ```
    MEPML_BLOCK_IMAGE,         // \image(path) (or @image{path})
    // \video(path): a figure that plays -- an MP4 (H.264, with or without
    // AAC audio) or a Motion-JPEG .mov. `value` is the path, and a
    // \caption / \alttext attach as to an image. The editor plays it in
    // place; the HTML export writes a <video> element.
    MEPML_BLOCK_VIDEO,
    MEPML_BLOCK_TABLE,         // | a | b |
    MEPML_BLOCK_LIST,          // - item / 1. item / - [ ] task
    MEPML_BLOCK_RULE,          // --- (3+ of - = _ *)
    MEPML_BLOCK_BIBLIOGRAPHY,  // \bibliography (@bibliography and @printbibliography still parse)
    MEPML_BLOCK_TABLE_OF_CONTENTS,  // \toc (or @toc)
    MEPML_BLOCK_ABSTRACT,      // \abstract( prose, blank lines between paragraphs )
    // A slide: `\slide(` on a line of its own opens it (`\slide{` and
    // `@slide{` too), a line holding just its closing `)` (`}`) ends it.
    // What lies between is the slide's content, ordinary blocks of the
    // document, so the two markers are blocks of their own. `level` is the
    // slide's 1-based number on both. A slide left open ends where the
    // next one starts, or at the end of the document.
    MEPML_BLOCK_SLIDE_BEGIN,
    MEPML_BLOCK_SLIDE_END,
    // \define(name(params), template): a user command. `keyword` is its
    // name, `field_order` its parameters, `code` the template and
    // code_line_start..code_line_end the lines it spans. Exports expand
    // the calls and drop the definition (mepml_expand_commands).
    MEPML_BLOCK_DEFINE,
    // \raw(formats, text) on lines of its own: `lang` the formats, `code`
    // the text, written verbatim by those exports and left out of others.
    MEPML_BLOCK_RAW,
    // \name(args) on lines of its own, calling a user command (a paragraph
    // may hold calls too, as MEPML_INLINE_COMMAND): `keyword` the name,
    // `value` the arguments as written, `inlines` them parsed as prose.
    MEPML_BLOCK_COMMAND,
    // A titled box -- `\definition(Title,` on a line of its own opens one
    // (or \theorem, \lemma ...: see mepml_box_kinds), a line holding just
    // `)` closes it, and what lies between is its content, ordinary blocks
    // of the document, as on a slide. Boxes nest, and close before the
    // slide they are on. BoxBegin: `keyword` the kind, `caption` /
    // `caption_inlines` the title (before the first top-level comma; empty
    // for `\proof(`), `inlines` any text after the comma -- the box's
    // first paragraph, over as many lines as it runs -- and `box_closed`
    // when its `)` ends that text (`\remark(Title, text)` on one line):
    // then no BoxEnd follows. Without a comma, a box closed on its opening
    // line is all text (`\remark(text)`) and any other's opening line is
    // its title. BoxEnd: `keyword` the kind of the box it closes. `level`
    // is the box's depth on both, 1 for one not inside another.
    MEPML_BLOCK_BOX_BEGIN,
    MEPML_BLOCK_BOX_END,
    // Columns: `\columns(` on a line of its own opens a row of columns and
    // each `\column(` inside it one column -- both closed by a line holding
    // just `)`, their content ordinary blocks, as in a box. The columns
    // share the width equally unless one names its own (`\column(40%,`).
    // LayoutBegin / LayoutEnd: `keyword` is "columns" or "column", `value`
    // a column's width as written ("40%", "" for an equal share) and
    // `level` the depth among the open boxes and columns.
    // Tabs: `\tabs(` opens a set of tabs the same way, each `\tab(Title,`
    // inside it one tab -- the same content shown one tab at a time (the
    // same example in several languages, say). `keyword` is "tabs" or
    // "tab", and a tab's `value` / `caption` its title as written,
    // `caption_inlines` the title parsed.
    MEPML_BLOCK_LAYOUT_BEGIN,
    MEPML_BLOCK_LAYOUT_END,
    // Markup written into the document as it is: a line that starts with
    // `<svg` opens an Svg block, one that starts with an HTML block tag
    // (`<div`, `<table`, `<details`, `<figure`, a doctype ...) an Html
    // block, and either runs to the line on which that element closes --
    // its `</tag>` balancing the `<tag`s inside it, blank lines and all.
    // One never closed ends before the first blank line after it. `keyword`
    // is the opening tag ("svg", "div"), `code` the markup (its lines,
    // code_line_start..code_line_end), and a \caption / \alttext under it
    // attaches as to an image: an Svg is a figure, an Html one when it has
    // a caption. The editor draws the markup in place; HTML exports write
    // it as it is.
    MEPML_BLOCK_SVG,
    MEPML_BLOCK_HTML,
} MepmlBlockKind;

typedef enum MepmlAlign { MEPML_ALIGN_DEFAULT, MEPML_ALIGN_LEFT, MEPML_ALIGN_CENTER, MEPML_ALIGN_RIGHT } MepmlAlign;

// mepml_list_item_init: line -1, checkbox -1.
typedef struct MepmlListItem {
    int line;          // first line of the item
    int indent;        // columns of leading whitespace
    bool ordered;
    int number;        // for ordered items
    int checkbox;      // -1 none, 0 "[ ]", 1 "[x]"
    int content_start;  // offset into MepmlBlock::text of the item body
    int content_end;
    MepmlInlines content;
} MepmlListItem;
void mepml_list_item_init(MepmlListItem *it);
void mepml_list_item_free(MepmlListItem *it);

// All zero is fresh.
typedef struct MepmlTableCell {
    MepmlInlines content;
    int start, end;  // offsets into MepmlBlock::text
    // A cell holding nothing but `\image(path)` is a picture: the path,
    // "" for an ordinary cell. `content` still has the raw text.
    Str image;
} MepmlTableCell;
typedef struct MepmlTableRow {
    MepmlTableCell *items;
    size_t len;
    size_t cap;
} MepmlTableRow;
void mepml_table_cell_free(MepmlTableCell *c);
void mepml_table_row_free(MepmlTableRow *r);

// mepml_block_init: a Paragraph, every line and column -1.
typedef struct MepmlBlock {
    MepmlBlockKind kind;
    int line_start, line_end;  // inclusive
    // Non-empty for a block that came from an \import: the imported file's
    // path. Line numbers are then that file's, not the buffer's.
    Str origin;

    // The block's source text, lines joined with '\n' (exactly the buffer
    // bytes from line_start's column 0 to line_end's end). Inline offsets
    // index this; mepml_block_offset_to_pos maps them back to (line, col).
    Str text;
    MepmlInlines inlines;  // Paragraph, Heading title, Callout body, captions

    int level;          // Heading; SlideBegin/SlideEnd: the slide's number
    Str keyword;        // Callout: NOTE/WARNING/...; Meta: key
    Str value;          // Meta raw value; Import/Image path; Citation key
    MepmlOptions options;  // Code (preceding //? lines + header); Meta Option
    Str lang;           // Code
    Str code;           // Code body (between fences); MathBlock TeX
    int code_line_start, code_line_end;  // body lines, inclusive; empty => start > end
    // Code from a file (an `include=path` option, see MepmlIncludeSpec): the
    // file's resolved path and the 1-based lines of it `code` holds, set
    // by mepml_parse_with_imports once the file is read. Empty / -1 otherwise.
    Str include;
    int include_first, include_last;
    // Those lines as the block shows them (dedented when it says so),
    // and the indentation `dedent` took off them, to put back when the
    // block's lines go back into the file (mepml_include_write_back). `code`
    // is this when the block holds nothing between its fences; a block
    // that does holds its own lines, which are its code (and the file's,
    // once the document is saved in mep).
    Str include_code, include_indent;
    // Code results: the `// result_begin:` ... `// result_end` region right
    // after the closing fence, if present (line indices, inclusive, markers
    // included), plus the result text with the `// ` prefixes stripped.
    int result_line_start, result_line_end;
    StrList result_lines;
    // Result lines that are a figure the block produced (`// \image(path)`,
    // or `// \video(path)` for a file= with a video's extension, written
    // by a run with a `file=` option): line index and path. A video among
    // them is told by its path (mepml_is_video_path).
    MepmlLineTexts result_images;
    // What the results are: "" for plain text output, "html" for HTML the
    // block produced (a `results=html` option, recorded on the results'
    // own opening line as `// result_begin: html`). The editor renders an
    // html result in place and the exports embed it. "markdown"
    // (`results=markdown`) is Markdown the block printed, written between
    // the markers without `// ` and parsed as blocks of the document: the
    // block owns only the markers (line_end is the opening one), and
    // result_lines holds the raw lines, which every export skips.
    Str result_format;

    MepmlAttrs fields;  // Citation fields, lowercase names; sorted (mepml_fields_*)
    StrList field_order;

    // Caption / alt text attached by following \caption() / \alttext()
    // lines (Image, Table, MathBlock, Code). Either may run over several
    // lines (`\caption(` ... `)`): *_line is where it opens, *_line_end
    // where its closing brace is, at column *_close_col. Line breaks in
    // `caption`/`alt` and in caption_inlines' text are single spaces.
    Str caption, alt;
    MepmlInlines caption_inlines;
    int caption_line, alt_line;
    int caption_line_end, alt_line_end;
    int caption_close_col, alt_close_col;

    // Table
    struct {
        MepmlTableRow *items;
        size_t len;
        size_t cap;
    } rows;
    struct {
        MepmlAlign *items;
        size_t len;
        size_t cap;
    } aligns;
    int header_rows;  // rows above the |---| separator (0 = no header)
    int separator_line;
    int rows_end;  // the table's last row (before any caption or marker)

    struct {
        MepmlListItem *items;
        size_t len;
        size_t cap;
    } items;  // List

    // Abstract: `inlines` holds all of its prose; paragraph k is
    // inlines[paragraph_starts[k] .. paragraph_starts[k+1]) (see
    // mepml_abstract_paragraphs). Always starts with 0 when there is any text.
    MepmlSizes paragraph_starts;

    bool box_closed;  // BoxBegin: closed on its own lines (see MEPML_BLOCK_BOX_BEGIN)

    // Offset (into text) of the first byte that belongs to each line.
    MepmlInts line_offsets;
} MepmlBlock;

void mepml_block_init(MepmlBlock *b);
void mepml_block_free(MepmlBlock *b);
void mepml_block_copy(MepmlBlock *dst, const MepmlBlock *src);

typedef struct MepmlPos {
    int line, col;
} MepmlPos;
MepmlPos mepml_block_offset_to_pos(const MepmlBlock *b, int offset);

typedef enum MepmlSeverity { MEPML_SEVERITY_ERROR, MEPML_SEVERITY_WARNING, MEPML_SEVERITY_INFO } MepmlSeverity;

// mepml_diagnostic_init: a Warning at 0.
typedef struct MepmlDiagnostic {
    MepmlSeverity severity;
    int line, col_start, col_end;
    Str message;
} MepmlDiagnostic;
typedef struct MepmlDiagnostics {
    MepmlDiagnostic *items;
    size_t len;
    size_t cap;
} MepmlDiagnostics;
void mepml_diagnostics_free(MepmlDiagnostics *l);

// mepml_citation_init: line -1.
typedef struct MepmlCitation {
    Str key;
    MepmlAttrs fields;  // sorted (mepml_fields_*)
    StrList field_order;
    int line;
} MepmlCitation;
void mepml_citation_init(MepmlCitation *c);
void mepml_citation_free(MepmlCitation *c);
void mepml_citation_copy(MepmlCitation *dst, const MepmlCitation *src);

// A user command, from `\define(name(p1, p2), template)`. A call
// `\name(a1, a2)` becomes the template with `#p1`/`#1` replaced by the
// arguments; the last parameter takes the rest of the call, commas and
// all, as the built-in commands' text does. mepml_user_command_init: line -1.
typedef struct MepmlUserCommand {
    Str name;
    StrList params;
    Str body;
    int line;    // the \define's line
    Str origin;  // "" for this document, else the imported file
} MepmlUserCommand;
void mepml_user_command_init(MepmlUserCommand *c);
void mepml_user_command_free(MepmlUserCommand *c);
void mepml_user_command_copy(MepmlUserCommand *dst, const MepmlUserCommand *src);

// The user commands by name: sorted by name (bytewise, as std::map), each
// name once.
typedef struct MepmlCommands {
    MepmlUserCommand *items;
    size_t len;
    size_t cap;
} MepmlCommands;
void mepml_commands_free(MepmlCommands *l);
void mepml_commands_copy(MepmlCommands *dst, const MepmlCommands *src);
const MepmlUserCommand *mepml_commands_get(const MepmlCommands *l, StrView name);
// The command named `name`, inserted (initialized, named) in its place when
// there is none.
MepmlUserCommand *mepml_commands_put(MepmlCommands *l, StrView name);

// A style sheet the document names: `//? Style: file.mepss`
// (docs/mepml-spec/style.md §3). mepml_style_ref_init: line -1.
typedef struct MepmlStyleRef {
    Str path;  // as written
    Str base;  // the imported file that named it; "" for the document itself
    int line;  // the header line (the import's line, for an imported file's)
} MepmlStyleRef;

// mepml_document_init: empty.
typedef struct MepmlDocument {
    Str title;
    MepmlAttrs meta;  // every //? Key: value, in order
    MepmlOptions options;  // document-level //? Option:
    struct {
        MepmlBlock *items;
        size_t len;
        size_t cap;
    } blocks;
    // Sorted by key (bytewise, as std::map), each key once.
    struct {
        MepmlCitation *items;
        size_t len;
        size_t cap;
    } citations;
    StrList cite_order;  // keys in first-cited order
    MepmlCommands commands;  // every \define, imports' too
    // The sheets that style it, in cascade order: those its imports name
    // first, then its own.
    struct {
        MepmlStyleRef *items;
        size_t len;
        size_t cap;
    } styles;
    // Those sheets read and parsed, after the user's own
    // (mepml_load_style_sheets; mepml_parse_for_export fills it): what an
    // export styles the document with, over mep's built-in look. Empty for
    // a document parsed any other way. Each holds a reference.
    struct {
        const MepmlSheet **items;
        size_t len;
        size_t cap;
    } sheets;
    // What mepml_parse_for_export expanded the document for (empty: as
    // written). The HTML export writes a \raw for HTML as it is and wraps
    // any other (LaTeX, on its way through HTML to a .tex) for the next step.
    StrList export_tags;
    int footnote_count;
    MepmlDiagnostics diagnostics;
} MepmlDocument;

void mepml_document_init(MepmlDocument *d);
void mepml_document_free(MepmlDocument *d);
void mepml_document_copy(MepmlDocument *dst, const MepmlDocument *src);
// The citation for `key`, NULL when there is none.
const MepmlCitation *mepml_document_citation(const MepmlDocument *d, StrView key);
// The citation for `key`, inserted (initialized) in its place when there is none.
MepmlCitation *mepml_document_citation_put(MepmlDocument *d, StrView key);
// The document-level option named `name` (the first one), NULL for none.
const MepmlOption *mepml_document_find_option(const MepmlDocument *d, StrView name);
// Index into blocks of the block covering `line`, or -1.
int mepml_document_block_at_line(const MepmlDocument *d, int line);

// Last block option wins, as in the runner's options table.
const MepmlOption *mepml_find_code_option(const MepmlBlock *block, StrView name);

typedef struct MepmlCodeRunSource {
    Str code;
    Str key;  // Versioned, length-prefixed execution inputs.
    Str error;
} MepmlCodeRunSource;

bool mepml_valid_code_id(StrView id);
// `target` is one of doc->blocks.
void mepml_resolve_code_run_source(const MepmlDocument *doc, const MepmlBlock *target, MepmlCodeRunSource *out);

// A \abstract block's paragraphs, each its own run of inlines.
void mepml_abstract_paragraphs(const MepmlBlock *b, MepmlInlinesList *out);

// One slide of the document (not of an \import): its number, the lines
// from its opener to its last line -- the closing bracket's, or for a
// slide left open the line before the next opener (or the document's
// last line) -- its blocks as [first, last) indices into doc.blocks,
// markers included, and its title: the text of its first heading, "" if
// it has none.
typedef struct MepmlSlide {
    int number;
    int line_start, line_end;
    bool closed;
    size_t first_block, last_block;
    Str title;
} MepmlSlide;
typedef struct MepmlSlides {
    MepmlSlide *items;
    size_t len;
    size_t cap;
} MepmlSlides;
void mepml_slides_free(MepmlSlides *l);
void mepml_slides(const MepmlDocument *doc, int line_count, MepmlSlides *out);

// A header value by key, compared without case (`//? author:` is
// `Author`); the last one wins, "" when there is none.
void mepml_meta_value(const MepmlDocument *doc, StrView key, Str *out);
// The language the document is written in, a BCP 47 tag ("en", "en-GB",
// "fr"): its `//? Lang:` header (`Language:` too), "" when it names none.
// Every export that has a place for it says so -- a screen reader picks its
// voice by it.
void mepml_document_language(const MepmlDocument *doc, Str *out);
// `//? Type: presentation` (or `slides`): the document is a slide deck.
// Its HTML, LaTeX and PDF exports are then a slideshow and a Beamer deck,
// holding only what is on its slides, after a title slide made from the
// header (Title, Subtitle, Author, Date). `//? Type: document` is the
// default.
bool mepml_is_presentation(const MepmlDocument *doc);

// What `//? Export:` may name -- the format the Run button exports to and
// opens -- each with a line describing it, canonical names first; the
// aliases (markdown, latex, text, powerpoint, impress) follow. `beamer`
// is the Beamer deck's PDF whatever the document's Type.
typedef struct MepmlExportFormat {
    const char *name;
    const char *doc;
} MepmlExportFormat;
const MepmlExportFormat *mepml_export_formats(size_t *count);

// The callout keywords a `// KEYWORD:` comment recognises.
const char *const *mepml_callout_keywords(size_t *count);

// The kinds of titled box (MEPML_BLOCK_BOX_BEGIN): the command's name, the
// label every rendering puts before the title ("Definition"), and its
// colours in an export with no style sheet -- `color` the accent
// (#rrggbb), `tint` the paper behind the content. (The editor's look is
// the default sheet's: assets/mepml/default.mepss.) A proof is quieter
// than the rest and ends with a tombstone (∎).
typedef struct MepmlBoxKind {
    const char *name;
    const char *label;
    const char *color;
    const char *tint;
} MepmlBoxKind;
const MepmlBoxKind *mepml_box_kinds(size_t *count);
// The kind named `name` ("definition"), NULL for anything else.
const MepmlBoxKind *mepml_find_box_kind(StrView name);
// A column's width (`\column(40%,`) as a percentage of its row, 0 for a
// column that takes an equal share of what the others leave.
int mepml_column_percent(const MepmlBlock *b);
// How wide each column of a row is where text is set in a grid of
// `total_cols` columns (the editor, its presentation view), from their
// mepml_column_percent()s: `gap` columns between neighbours (2 by
// default), a named width its share of the rest, the others what is left
// in equal parts.
void mepml_column_cols(const int *percents, size_t n, int total_cols, int gap, MepmlInts *out);
// A box of any kind is written `\boxed(kind, Title,` ... `)`: the kind is a
// name of the document's own (`axiom`, `key-result`), and how it looks --
// its label, its colours -- is the style sheets' (`box[kind=axiom]`). The
// kinds above are the ones with a command of their own (`\definition(`)
// and a look in the default sheet.
// Whether `name` can be a box's kind: a letter, then letters, digits, `-`.
bool mepml_is_box_kind_name(StrView name);
// The label a kind has before any sheet names it: a built-in kind's own
// ("Definition"), any other's name with a capital ("Axiom").
void mepml_box_label(StrView kind, Str *out);
// The text that opens a box of `kind`, up to where its title starts:
// `\definition(` or `\boxed(axiom, `.
void mepml_box_opener_text(StrView kind, Str *out);
// "Definition: Title", "Definition" without one -- a box's heading as the
// exports without a box of their own (Markdown, plain text ...) write it.
void mepml_box_heading(const MepmlBlock *b, Str *out);
// The same, its label the one `doc`'s style sheets give the kind.
void mepml_box_heading_doc(const MepmlDocument *doc, const MepmlBlock *b, Str *out);

void mepml_parse(const StrView *lines, size_t n, bool preserve_citation_fields, MepmlDocument *out);
// A line's heading depth by its own text (`>`..`>>>>>>` then a space), 0
// otherwise. Context-free: the document's blocks are the authority on
// whether the line really is a heading (it is not inside a code block, say).
int mepml_line_heading_level(StrView line);
// Bytes of heading markup at the start of a heading line (the `>`s and the
// blanks after them), 0 for any other line.
int mepml_line_heading_markup_len(StrView line);
// Parse inline markup in `text` (used for single-line fragments such as
// captions). Footnotes are numbered from *footnote_counter if given (NULL
// for none).
void mepml_parse_inlines(StrView text, int *footnote_counter, MepmlInlines *out);

// ---------------------------------------------------------------------------
// \import resolution. `read` returns false when the file cannot be read.
// Imports are expanded in place (their blocks' line numbers stay those of
// the imported file; `origin` in the result names which file). Cycles and
// missing files become diagnostics on the \import line.
void mepml_resolve_path(StrView base_file, StrView path, Str *out);
void mepml_parse_with_imports(StrView file, const StrView *lines, size_t n, const MepmlReader *read, MepmlDocument *out);

// Code from a file: a code block with an `include=path` option takes its
// body from that file (the path resolved against the document that holds
// the block, as an \import's is) rather than from the lines between its
// fences, which are left empty. `lines=10-20` keeps those lines of it
// (1-based, inclusive: `10` one line, `10-` to the end, `-20` from the
// start); `region=name` the lines between a `region name` marker and the
// `endregion` after it, written as comments in the file's own language
// (`# region name` / `# endregion`, `// region name`, `-- region name`,
// `%% region name`, `<!-- region name -->` ...; a `lines=` then counts
// within the region); `dedent` strips the indentation the lines share.
// mepml_parse_with_imports fills `code` from the file -- so every export,
// the runs, the slides and the LSP see the file's text -- and mepml_parse
// alone leaves it empty; a file that cannot be read, a range the file
// does not have or a region it lacks is a diagnostic on the block's fence.
typedef struct MepmlIncludeSpec {
    Str path;    // as written; empty when the block includes nothing
    Str lines;   // the lines= option as written, "" for all
    Str region;  // the region= option, "" for none
    bool dedent;
} MepmlIncludeSpec;
void mepml_include_spec_free(MepmlIncludeSpec *s);
void mepml_include_of(const MepmlBlock *b, MepmlIncludeSpec *out);
// The include that `spec` takes from `lines`: [*first, *last] (0-based,
// inclusive) -- false, with *error the diagnostic's text, when the file
// has no such lines or region. (mepml_parse_with_imports' own step,
// exposed so a tool can show what a block would include.)
bool mepml_select_include_lines(const StrView *lines, size_t n, const MepmlIncludeSpec *spec, int *first, int *last,
                                Str *error);
// Whether this document reads other files -- an \import, or a code block
// that includes one -- so that mepml_parse_with_imports knows more than
// mepml_parse.
bool mepml_uses_files(const MepmlDocument *doc);

// A block and its file, kept together. The lines between the fences, when
// there are any, are the block's code; the file's fill empty fences. So a
// document on disk carries only the option, and in the editor the file's
// lines sit between the fences -- to read, run and edit -- and go back to
// the file when the document is saved. The parser's side of that:
// mepml_include_sync_edits says how empty or stale fences take the file's
// lines, mepml_include_write_back how a block's lines go into its file,
// and mepml_include_lines_option what a `lines=` that no longer fits
// should read.
typedef struct MepmlLineEdit {
    int row, row_end;  // rows [row, row_end) of the document become `lines`
    StrList lines;
} MepmlLineEdit;
typedef struct MepmlLineEdits {
    MepmlLineEdit *items;
    size_t len;
    size_t cap;
} MepmlLineEdits;
void mepml_line_edits_free(MepmlLineEdits *l);
// What an include's file held when it was last synced, by
// mepml_include_key: sorted by key (bytewise, as std::map), each key once.
typedef struct MepmlSyncedFile {
    Str key;
    StrList lines;
} MepmlSyncedFile;
typedef struct MepmlSynced {
    MepmlSyncedFile *items;
    size_t len;
    size_t cap;
} MepmlSynced;
void mepml_synced_free(MepmlSynced *l);
// `b`'s own lines: those between its fences (none when it holds nothing).
void mepml_block_lines(const MepmlBlock *b, const StrView *lines, size_t n, StrList *out);
// What identifies an include for `synced` below: its file and the part of
// it the block takes -- and, for a second block over the same part, which
// one it is (mepml_include_key_at; mepml_include_key is the common part).
void mepml_include_key(const MepmlBlock *b, Str *out);
void mepml_include_key_at(const MepmlDocument *doc, size_t block, Str *out);
// `b`'s own lines as its file would hold them: mepml_block_lines, with the
// indentation they share taken off when the block dedents (what the file
// gives back after mepml_include_write_back puts the file's indentation
// on them).
void mepml_include_own_lines(const MepmlBlock *b, const StrView *lines, size_t n, StrList *out);
// The edits that bring `doc`'s include blocks (mepml_parse_with_imports',
// the files read) up to date with their files. A block with nothing
// between its fences takes the file's lines. One whose lines are what the
// file had when it was last synced (`synced`, keyed by mepml_include_key,
// which this brings up to date) takes the file's new lines, with a note.
// One edited since keeps its lines -- and when its file changed too, a
// note says so. The edits come last row first, so applying them in order
// keeps every row valid. `synced` and `notes` may be NULL.
void mepml_include_sync_edits(const MepmlDocument *doc, const StrView *lines, size_t n, MepmlSynced *synced,
                              StrList *notes, MepmlLineEdits *out);
// `code` (mepml_include_own_lines) written over lines [include_first,
// include_last] of `b`'s file, the file's indentation put back when the
// block dedented.
void mepml_include_write_back(const MepmlBlock *b, const StrView *code, size_t n, StrList *file_lines);
// The `lines=` option for a block that now holds `count` lines: "" when
// the option needs no change (no `lines=`, an open `12-`, or a range that
// still fits), else the range from the same first line.
void mepml_include_lines_option(StrView spec, int count, Str *out);
// `fence` with the value of its option `name` replaced by `value` (the
// fence as it was when it has no such option).
void mepml_fence_with_option(StrView fence, StrView name, StrView value, Str *out);
// Edits a code fence or an affiliated //? option line. Values are decoded
// text; quoting/escaping is added as needed. An empty value removes the
// option. An empty result removes an option-only //? line altogether.
void mepml_set_code_option_on_line(StrView line, StrView name, StrView value, Str *out);

// ---------------------------------------------------------------------------
// User commands and export conditions.
//
// `\define(name(params), template)` makes a command; `\when(formats,
// text)` keeps its text only in the exports it names, and an
// `\otherwise(text)` right after one or more \when()s keeps its text when
// none of them matched; `\raw(formats, text)` writes text verbatim into
// the exports it names (HTML, LaTeX, Markdown ...). These are expanded as
// text, before the export parses the document -- the editor and the
// language server see the document as written.
//
// An export is a list of tags, most specific first: a PDF of an article is
// {"pdf", "tex", "latex"}, a presentation's HTML {"html", "slides"} (see
// ExportTags in mepml_convert.h). `formats` is a list of names separated by
// spaces or `|`; it matches when any name is one of the tags (`*` matches
// every export), and a `!name` excludes an export (`!html`).
bool mepml_formats_match(StrView formats, const StrView *tags, size_t ntags);
// The names \when, \otherwise and \raw understand: every tag some export
// has. Others still work -- they just never match -- so a document can
// name formats a later mep adds.
const char *const *mepml_known_format_tags(size_t *count);
// `lines` with the user commands called in them expanded for an export
// tagged `tags`, \when/\otherwise resolved, \raw kept only for a matching
// export and \define blocks removed. Code, maths, comments and header lines
// are left alone. Problems (a missing argument, runaway recursion) are
// appended to *errors (when not NULL) as "line N: message".
void mepml_expand_commands(const StrView *lines, size_t n, const MepmlCommands *commands, const StrView *tags,
                           size_t ntags, StrList *errors, StrList *out);
// The document as an export tagged `tags` sees it: its commands (and its
// imports' commands) expanded in it and in every file it imports.
void mepml_parse_for_export(StrView file, const StrView *lines, size_t n, const MepmlReader *read, const StrView *tags,
                            size_t ntags, MepmlDocument *out);

// ---------------------------------------------------------------------------
// Editor highlighting. One span per styled run on one line; a construct
// that crosses lines produces one span per line. `markup` spans are the
// syntax characters (`*`, `\color{red}{`, `}` ...) that the editor may
// conceal; `replace` is text to draw in their place when concealed (a
// footnote's number, a citation's rendered label, a callout's badge).

#define MEPML_STYLE_BOLD (1u << 0)
#define MEPML_STYLE_ITALIC (1u << 1)
#define MEPML_STYLE_UNDERLINE (1u << 2)
#define MEPML_STYLE_STRIKE (1u << 3)
#define MEPML_STYLE_SUPER (1u << 4)
#define MEPML_STYLE_SUB (1u << 5)
#define MEPML_STYLE_SMALL (1u << 6)
#define MEPML_STYLE_BIG (1u << 7)
#define MEPML_STYLE_MONO (1u << 8)
#define MEPML_STYLE_HIGHLIGHT (1u << 9)
#define MEPML_STYLE_INSERT (1u << 10)
#define MEPML_STYLE_DELETE (1u << 11)
#define MEPML_STYLE_VERBATIM (1u << 12)
#define MEPML_STYLE_LINK (1u << 13)
#define MEPML_STYLE_MATH (1u << 14)
#define MEPML_STYLE_COMMENT (1u << 15)
#define MEPML_STYLE_META (1u << 16)
#define MEPML_STYLE_DIRECTIVE (1u << 17)  // \image(...) etc.
#define MEPML_STYLE_CODE (1u << 18)       // code block body
#define MEPML_STYLE_RESULT (1u << 19)     // code result region
#define MEPML_STYLE_TABLE (1u << 20)
#define MEPML_STYLE_CITE (1u << 21)
#define MEPML_STYLE_FOOTNOTE (1u << 22)
#define MEPML_STYLE_CALLOUT (1u << 23)
#define MEPML_STYLE_RULE (1u << 24)
#define MEPML_STYLE_LIST_MARKER (1u << 25)
#define MEPML_STYLE_HEADING (1u << 26)
#define MEPML_STYLE_ERROR (1u << 27)       // unresolved reference etc.
#define MEPML_STYLE_TABLE_RULE (1u << 28)  // a table's own `|` pipes / |---| separator row
#define MEPML_STYLE_ABSTRACT (1u << 29)    // a \abstract's `\abstract(` / `)` (replace = its "Abstract" label)
#define MEPML_STYLE_SLIDE (1u << 30)       // a \slide's `\slide(` / `)` lines (replace = "Slide N" on the opener)
// A box's own markup (`\definition(`, the comma after its title, its
// `)`; replace = its label on the opener) and its title; `target` is
// the box's kind.
#define MEPML_STYLE_BOX (1u << 31)

// mepml_span_init: everything 0 / "", path and source_path -1.
typedef struct MepmlSpan {
    int line, col_start, col_end;
    uint32_t style;
    bool markup;
    Str replace;        // conceal replacement (markup spans only)
    int heading_level;  // MEPML_STYLE_HEADING
    Str color;          // \color{...} value
    Str font;           // \f{...} family
    float font_size;    // \fs{...} points, 0 = unset
    Str callout;        // MEPML_STYLE_CALLOUT keyword
    Str target;         // MEPML_STYLE_LINK url, MEPML_STYLE_CITE key, import/image path
    // What the span is, as a node of mepml_highlight's element paths (see
    // docs/mepml-spec/structure.md): `path` as it is rendered -- a box's
    // `\definition(` is the box's `::label` -- and `source_path` where a
    // renderer shows the line's source instead (there it is `::markup`).
    // How a span looks is the style computed for its node, not `style`:
    // the flags say what the span is for layout and behaviour.
    int path, source_path;
    int number;      // MEPML_STYLE_SLIDE: the slide's number (a `%n` in its label)
    bool block_end;  // MEPML_STYLE_BOX / _SLIDE: the `)` closing it, on a line of its own
} MepmlSpan;
typedef struct MepmlSpans {
    MepmlSpan *items;
    size_t len;
    size_t cap;
} MepmlSpans;
void mepml_span_init(MepmlSpan *s);
void mepml_span_free(MepmlSpan *s);
void mepml_spans_free(MepmlSpans *l);

// The spans of every block of this document (not of its imports). With
// `paths`, the element tree the spans' `path`s index is built into it;
// with `block_nodes`, each block's own node in it (parallel to doc.blocks,
// -1 for an imported block; a slide's and a box's two markers share one).
// `context` is for text that is a piece of a document rather than a whole
// one -- a page of the presentation view.
typedef struct MepmlHighlightContext {
    // The element the text is inside ("" for none): a page is its
    // `slide[number=N]`, so `slide heading` selects on it as in the
    // document.
    MepmlElement container;
    // The text is a presentation's title page (mepml_presentation_pages
    // writes one from the header): its heading is the document's
    // `meta[key=title]`, a paragraph that is one >big< run its
    // `meta[key=subtitle]`, any other paragraph `meta[key=author]`.
    bool title_page;
} MepmlHighlightContext;
// `paths`, `block_nodes` (replaced, not appended to) and `context` may be NULL.
void mepml_highlight(const MepmlDocument *doc, MepmlElementPaths *paths, MepmlInts *block_nodes,
                     const MepmlHighlightContext *context, MepmlSpans *out);
// The document as its element tree (docs/mepml-spec/structure.md), in
// JSON: every element `{"name", "attrs", "children"}` with its source
// `lines`, text as `{"text"}`. What `mep-mepml tree FILE` prints, so a tool
// can read mepml's structure without a parser of its own.
void mepml_element_tree_json(const MepmlDocument *doc, Str *out);
// Every element name a document's tree can hold (structure.md §1 and §2),
// blocks first.
const char *const *mepml_element_names(size_t *count);
// Whether an element is a block (structure.md §1) rather than inline: an
// inline's `background` is behind its text, through the inlines it holds.
bool mepml_is_block_element(StrView name);
// The element a block / an inline is (structure.md); *out is initialized here.
void mepml_element_for_block(const MepmlBlock *b, MepmlElement *out);
void mepml_element_for_inline(const MepmlInline *x, MepmlElement *out);

// A results line (its `// ` prefix already stripped) that names a figure:
// `\image(path)` (or `@image{path}`), or `\video(path)` for one that
// plays. Replaces *path (with the path, "" for an empty one: then false)
// and sets *video (when not NULL) to whether the line is a \video; leaves
// both alone for any other line.
bool mepml_result_image_path(StrView text, Str *path, bool *video);
// Whether a figure's path names a video by its extension (.mp4, .m4v,
// .mov, .webm, .mkv, .avi, .ogv): what a run's file= writes as \video()
// rather than \image(), and what an export plays rather than shows.
bool mepml_is_video_path(StrView path);

// SVG and HTML written into a document (MEPML_BLOCK_SVG / _HTML): the tag
// `line` opens a markup block with ("svg", "div", "table" ...), "" for a
// line that opens none -- an importer escapes such a line of prose.
void mepml_markup_block_tag(StrView line, Str *out);
// The line on which the markup block opened on lines[first] closes, -1
// when it never does (or lines[first] opens none).
int mepml_markup_block_close(const StrView *lines, size_t n, int first);

// A block that is a picture of its own: an \image, a \video, an <svg>, or
// HTML with a \caption. (A code block that drew a figure is one too,
// where its results are shown: see mepml_block_labels.)
bool mepml_is_figure(const MepmlBlock *b);

// "Figure N" / "Table N" for every numbered block, "" for the rest,
// parallel to doc.blocks. Images and code blocks that produced a figure
// share one sequence; tables have their own. The editor's captions and
// the HTML export both number from this, so they always agree. What the
// exports leave out (see mepml_code_exports) is not numbered.
void mepml_block_labels(const MepmlDocument *doc, StrList *out);

// --- Generated content: the table of contents and the bibliography, as
// lines of styled text (the editor draws these in place of the \toc /
// \bibliography row; the HTML export builds the same content as markup).

typedef struct MepmlRenderedSpan {
    int col_start, col_end;  // byte offsets into MepmlRenderedLine::text
    uint32_t style;          // BOLD / ITALIC / HEADING / COMMENT / CITE / LINK
    int heading_level;       // with MEPML_STYLE_HEADING
    // The span's colour once a renderer has styled it (the editor: its
    // element's computed style, as a highlight group or "#rrggbb"), with
    // BOLD / ITALIC in `style` set to match. Empty: not styled yet, and
    // `style` alone says what the span is.
    Str hl;
} MepmlRenderedSpan;
// mepml_rendered_line_init: target_line -1.
typedef struct MepmlRenderedLine {
    Str text;
    struct {
        MepmlRenderedSpan *items;
        size_t len;
        size_t cap;
    } spans;
    int target_line;  // TOC entries: the heading's line (clicking jumps there)
} MepmlRenderedLine;
typedef struct MepmlRenderedLines {
    MepmlRenderedLine *items;
    size_t len;
    size_t cap;
} MepmlRenderedLines;
void mepml_rendered_line_init(MepmlRenderedLine *l);
void mepml_rendered_line_free(MepmlRenderedLine *l);
void mepml_rendered_lines_free(MepmlRenderedLines *l);

// A heading's title with its markup stripped ("Heading *one*" -> "Heading one").
void mepml_inline_plain_text(const MepmlInlines *ins, Str *out);

// One bibliography entry in the export's wording, in three parts so a
// renderer can set the title in italics: "Knuth (1984). " + "Literate
// Programming" + ", The Computer Journal."
typedef struct MepmlBibEntryParts {
    Str lead, title, rest;
} MepmlBibEntryParts;
void mepml_bib_entry_parts_free(MepmlBibEntryParts *p);
void mepml_bib_entry(const MepmlCitation *c, MepmlBibEntryParts *out);

// "Contents" and one line per heading of this document (not imported
// ones), indented by depth; lines are cut to `width` columns.
void mepml_render_toc(const MepmlDocument *doc, int width, MepmlRenderedLines *out);
// "References" and "[n] entry" for every cited key, in first-cited order,
// wrapped to `width` columns with a hanging indent.
void mepml_render_bibliography(const MepmlDocument *doc, int width, MepmlRenderedLines *out);
// A block's caption -- `label` ("Figure 1", "" for none) in bold, then
// its text in italics with its inline styling -- and alt text (muted
// italics), word-wrapped to `width` columns, each line centred when
// `center`. The editor draws these in place of the \caption/\alttext rows.
void mepml_render_caption(const MepmlDocument *doc, const MepmlBlock *b, StrView label, int width, bool center,
                          MepmlRenderedLines *out);
void mepml_render_alt_text(StrView alt, int width, bool center, MepmlRenderedLines *out);

// Rendered citation labels (natbib-ish): "Author (1999)" / "(Author, 1999)".
void mepml_cite_label(const MepmlDocument *doc, StrView key, bool parenthetical, Str *out);

// Resolve a colour name or #rgb/#rrggbb to 0xRRGGBB; false if unknown.
bool mepml_parse_color(StrView name, uint32_t *rgb);
// The colour names mepml_parse_color knows, in its own order.
const char *const *mepml_color_names(size_t *count);
// A heading's anchor as the HTML export writes it (`id="..."`) and a
// `[text|#anchor]` link names it: lowercase, runs of anything but letters
// and digits folded to one '-'.
void mepml_heading_slug(StrView title, Str *out);

// A link's target as an export writes it. mepml follows Org in letting a
// link name another file as `file:docs/web.org`; exports whose readers do
// not know that scheme (HTML, Markdown, DOCX, ...) get the plain relative
// path, `docs/web.org`, which resolves beside the exported file. Any
// `#anchor` is kept. Other targets are returned as written.
void mepml_link_target(StrView arg, Str *out);

// ---------------------------------------------------------------------------
// Export.

typedef struct MepmlHtmlOptions {
    bool standalone;  // wrap in <html> with styles and MathJax (true by default)
    // Where the document's relative paths start from -- its own directory
    // -- and where the HTML is written. With both set, a `file:` link's
    // path is rewritten to resolve from out_dir (build/README.html links
    // ../help/mepml.org), and so is a picture's that leaves the document's
    // directory (../x.png) or is absolute; a picture inside it keeps its
    // path (assets/logo.png), since the export copies it into out_dir at
    // that path (mepml_convert.h, CopyPictures). With either empty every
    // path is kept as the document writes it (the editor's own views).
    StrView base_dir;
    StrView out_dir;
    // Tag each block's first element with the source lines it came from
    // (data-line, data-line-end; 1-based), so a viewer can line the page up
    // with the document (mep's `=` in a mepml buffer and in its HTML
    // export). On for the files mep writes (ToHtmlFor with a path); the
    // slideshow ignores it.
    bool source_lines;
} MepmlHtmlOptions;
// The defaults: standalone, no directories, no source lines.
MepmlHtmlOptions mepml_html_options_default(void);
void mepml_to_html(const MepmlDocument *doc, const MepmlHtmlOptions *opts, Str *out);
// A presentation as a self-contained HTML slideshow: a title slide and one
// 16:9 slide per \slide, scaled to the window, stepped through with the
// arrow keys (or space, a click, a swipe); `f` goes full screen, and
// printing gives one slide per page. Only the slides' content is shown.
// Not standalone: just the <section class="slide"> elements.
void mepml_to_slides_html(const MepmlDocument *doc, const MepmlHtmlOptions *opts, Str *out);
// Each slide's content as HTML: `title` is its first heading's inline
// markup ("" for an untitled slide), `body` the rest of its blocks (and
// its footnotes). The slideshow and the Beamer export both build on these.
typedef struct MepmlSlideHtml {
    int number;
    Str title, body;
} MepmlSlideHtml;
typedef struct MepmlSlideHtmls {
    MepmlSlideHtml *items;
    size_t len;
    size_t cap;
} MepmlSlideHtmls;
void mepml_slide_htmls_free(MepmlSlideHtmls *l);
void mepml_slide_fragments(const MepmlDocument *doc, const MepmlHtmlOptions *opts, MepmlSlideHtmls *out);

// ---------------------------------------------------------------------------
// Style sheets in exports (docs/mepml-spec/rendering.md §5). An export's
// own look is built in; the sheets a document is exported with change it
// where they say something the default sheet does not, as far as the
// format can show it -- so a document with no sheet exports exactly as it
// always has.

// The user's sheet for every document: $XDG_CONFIG_HOME/mep/mepml.mepss
// (~/.config/...), "" when neither variable is set.
void mepml_user_style_sheet_path(Str *out);
// Reads the user's sheet and the ones the document names (doc->styles,
// resolved against `file`) into doc->sheets; a sheet that cannot be read
// is skipped.
void mepml_load_style_sheets(MepmlDocument *doc, StrView file, const MepmlReader *read);
// The style sheets written in the document itself, in order (its imports'
// too): each `\raw(style, rules ...)` block's text. They apply after the
// sheets the header names. (`style` is a format no export has, so the
// blocks themselves are in no export.)
void mepml_inline_style_sheets(const MepmlDocument *doc, StrList *out);
// The names `\class(name, ...)` gives text in the document, in the order
// they first appear, each once.
void mepml_class_names(const MepmlDocument *doc, StrList *out);
// A class as an export without CSS draws it: what the document's sheets
// give `.name` -- a colour ("#rrggbb", "" for none), bold, italic.
typedef struct MepmlClassLook {
    Str color;
    bool bold, italic;
} MepmlClassLook;
void mepml_export_class_look(const MepmlDocument *doc, StrView name, MepmlClassLook *out);
// The media tags an export of `doc` has (style.md §4): its export tags,
// with `screen` or `print` as the format is one or the other.
void mepml_export_media(const MepmlDocument *doc, StrList *out);
// A box kind as an export draws it: the label before its title, its accent
// and the paper behind it (both "#rrggbb"), and what closes it ("" for
// nothing). mepml_box_kinds' own unless the document's sheets say otherwise.
typedef struct MepmlBoxLook {
    Str label, color, tint, end;
} MepmlBoxLook;
void mepml_box_look_free(MepmlBoxLook *l);
void mepml_export_box_look(const MepmlDocument *doc, StrView kind, MepmlBoxLook *out);
// What the document's sheets change for runs of text, for an export that
// draws from constants of its own (LaTeX through its HTML, Word, Writer,
// RTF, the slide formats): the colour, weight and slant an element gets
// from the sheets where they differ from mep's built-in look -- and only
// what the element itself brings, not what it inherits from one already
// changed. An exporter tells it where it is as it walks: _for_block at
// each block, _enter / _leave round each inline.
typedef struct MepmlStyleChange {
    Str color;  // "RRGGBB", "" for no change
    int bold, italic;  // 1 / 0 to set, -1 for no change
} MepmlStyleChange;
// "" and -1, -1.
void mepml_style_change_init(MepmlStyleChange *c);
typedef struct MepmlExportTextStyler MepmlExportTextStyler;
// Keeps what it needs of `doc` (its sheets), not `doc` itself.
MepmlExportTextStyler *mepml_export_text_styler_new(const MepmlDocument *doc);
void mepml_export_text_styler_free(MepmlExportTextStyler *s);
// False without sheets: every call then answers "no change".
bool mepml_export_text_styler_active(const MepmlExportTextStyler *s);
void mepml_export_text_styler_for_block(MepmlExportTextStyler *s, const MepmlBlock *b, MepmlStyleChange *out);
void mepml_export_text_styler_enter(MepmlExportTextStyler *s, const MepmlInline *x, MepmlStyleChange *out);
void mepml_export_text_styler_leave(MepmlExportTextStyler *s);

// The document's sheets as CSS for the HTML mepml_to_html writes: each
// rule's selector as the markup it selects there (`box[kind=proof]::label`
// is `.mbox-proof .mbox-label`), its values as CSS's. Rules the page has
// nothing for are left out. "" without sheets.
void mepml_export_sheet_css(const MepmlDocument *doc, Str *out);

// The look the sheets -- mep's default, then the document's -- give an
// element, for an export whose format has a style table of its own (Word,
// Writer): a heading's or the title's size, weight and colour, a link's
// colour, so those tables say what the editor draws.
typedef struct MepmlExportTextLook {
    Str color;  // "#rrggbb", "" for none
    bool bold, italic, underline;
    float font_size;  // × body text
} MepmlExportTextLook;
void mepml_export_look_for(const MepmlDocument *doc, const MepmlElement *chain, size_t n, MepmlExportTextLook *out);

// ---------------------------------------------------------------------------
// What the exports show of a code block, as org-babel's :exports says it:
// `code`, `results`, `both` (the default) or `none`. The document's header
// sets it for every block (`//? Exports: results`, or an `exports` option);
// a block's own `exports=` wins, and so does knitr's `echo=false` (results
// only). The editor always shows everything. `fallback` is the mode when
// neither the header nor the block names one ("both" by default; the
// presentation view uses "results").
void mepml_code_exports(const MepmlDocument *doc, const MepmlBlock *b, bool *code, bool *results, StrView fallback);
// Parallel to doc.blocks: true for a block the exports leave out -- one
// between the markers of `results=markdown` results that are not exported.
void mepml_export_hidden(const MepmlDocument *doc, MepmlBools *out);

// ---------------------------------------------------------------------------
// Tables: a table line's cells, as [begin, end) byte ranges of `line`,
// split on the pipes that are neither escaped nor inside `verbatim`. Outer
// pipes are optional, as in GitHub-flavoured Markdown: `| a | b |` and
// `a | b` are both two cells. Empty when the line has no such pipe.
void mepml_table_cells(StrView line, MepmlIntPairs *out);

// ---------------------------------------------------------------------------
// Code-block results: the lines that should replace a code block's results
// region (or be inserted right after its closing fence when it has none).
// `format` is the results' kind ("" for text, "html", "markdown"), written
// on the opening marker (`// result_begin: html`) so the results keep it.
// Markdown lines are written without the `// ` prefix, to be parsed as the
// document's own.
void mepml_format_results(StrView output, StrView format, StrList *out);
// The results kind a code block's options ask for: "html" for results=html
// or results=svg (or output=html/svg); "markdown" for results=markdown, md,
// asis (knitr's name) or raw (org's); "" otherwise.
void mepml_result_format_for(const MepmlBlock *b, Str *out);
// The same, given what the block printed: "html" too when the options name
// no kind (and not verbatim/text) and the output is a single SVG image --
// `<svg ...> ... </svg>`, after an optional `<?xml ...?>` prolog.
void mepml_result_format_for_output(const MepmlBlock *b, StrView output, Str *out);
// An html result as something that can sit inside a page: a whole
// document's <body> content, preceded by its <head>'s <style> elements; a
// fragment unchanged.
void mepml_html_result_fragment(StrView html, Str *out);
// For block b: the half-open line range [first, last) of `lines` that
// mepml_format_results' output replaces. first == last means "insert at first".
void mepml_results_replace_range(const MepmlBlock *b, int *first, int *last);

// ---------------------------------------------------------------------------
// The editor's presentation view (Editor::MepmlPresentStart): each page of
// the deck as mepml text of its own, to be drawn by the editor's ordinary
// renderer but reading like an export rather than like the source. A title
// page from the header comes first for a presentation (`//? Type:`) with a
// Title, Subtitle or Author, then one page per \slide, holding only what an
// export shows of it:
//   - user commands expanded for the tags {"present", "slides"} (so
//     `\when(present, ...)` picks out the view, and `\otherwise` applies
//     where nothing else does), \define and \raw blocks dropped;
//   - code blocks as mepml_code_exports says, with "results" the default
//     when neither the header nor the block names one (a block with no
//     results yet then shows its code, rather than nothing): the code as a
//     bare ```lang fence without its options, text output as a plain fence
//     (MepmlPresentationPage::outputs),
//     figures as \image() lines, Markdown output as the document's own
//     text; option (`//?`) lines, comments and result markers dropped;
//   - citations as their rendered labels, \bibliography as the list of
//     references and \toc as the list of slide titles, so a page needs no
//     \import to read right.
// With `wrap_cols` > 0, paragraphs and list items -- whose line breaks read
// as spaces -- are refilled to that many columns as the editor draws them
// (markup concealed, maths about as wide as it typesets), breaking only
// between words and never inside maths, code, a link or a citation; so a
// slide reads as prose at any size rather than as the source's lines.
// A row of columns keeps its markers (`\columns(`, `\column(` and their
// `)`), which the editor sets side by side; what is in a column is filled
// to that column's width (mepml_column_cols of `wrap_cols`).
// A page's lines never start or end with a blank line nor hold two in a row.

// Every code block the page shows anything of, in order: the lines of
// `lines` it takes (code, output, figures and caption), its fence in the
// document as written, whether its code shows, whether it is a live one --
// its output a program that runs on (results=web, an exec-gui window, an
// exec block's terminal) -- and, while that program runs with a window of
// its own, the line of the output fence its window is drawn under (-1
// otherwise). mepml_shown_init: -1s and false.
typedef struct MepmlShown {
    int first, last;
    int source_fence;
    bool code;
    bool live;
    int live_fence;
} MepmlShown;
void mepml_shown_init(MepmlShown *s);
// mepml_presentation_page_init: number 0, source_line/_end -1.
typedef struct MepmlPresentationPage {
    int number;       // the \slide's number; 0 for the title page
    int source_line;  // the \slide( line in `lines`, -1 for the title page
    int source_end;   // the slide's last line (its closer, if any)
    Str title;        // the slide's first heading, or the document's title
    StrList lines;
    // Each code block whose code the page shows: (the line of `lines` its
    // opening fence is on, the line in the document as written of the
    // block's own fence) -- what running it from the page runs.
    MepmlIntPairs code_blocks;
    struct {
        MepmlShown *items;
        size_t len;
        size_t cap;
    } blocks;
    // Each fence of `lines` that opens a block's text output (the line it
    // is on), or is the bare fence an html result hangs under when its
    // code is hidden. The view draws what is in it as it is -- no title
    // bar, no card -- and its two fence rows empty, so no blank line is
    // beside them. (Nor has an html result a card: its markers are empty
    // rows too.)
    MepmlInts outputs;
    // Each alt text of the slide: (the line of `lines` that ends what it
    // describes, its text -- empty for a decoration's `\alttext()`). The
    // \alttext() lines themselves are not on the page.
    MepmlLineTexts alts;
} MepmlPresentationPage;
typedef struct MepmlPresentationPages {
    MepmlPresentationPage *items;
    size_t len;
    size_t cap;
} MepmlPresentationPages;
void mepml_presentation_page_init(MepmlPresentationPage *p);
void mepml_presentation_page_free(MepmlPresentationPage *p);
void mepml_presentation_pages_free(MepmlPresentationPages *l);
void mepml_presentation_pages(StrView file, const StrView *lines, size_t n, const MepmlReader *read, int wrap_cols,
                              MepmlPresentationPages *out);
// One line of prose (no line breaks) filled to `cols` columns as above:
// the first line after `first`, the rest after `rest` (a list item's
// marker and the indent under it).
void mepml_fill_prose(StrView text, int cols, StrView first, StrView rest, StrList *out);
// How many columns a line of prose takes as the editor draws it: markup
// concealed, maths about as wide as it typesets (mepml_fill_prose's measure).
int mepml_prose_columns(StrView line);

#ifdef __cplusplus
}
#endif

#ifdef __cplusplus
// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// The C++ value types stay (mepml_doc_cxx.h): the editor, the exporters and
// the language server read a parsed Document field by field and pass its
// std::vectors around. Each call converts what it reads of a Document to
// the C one (only the parts the C function looks at) and the result back.
#include "mepml_doc_cxx.h"
#endif

#endif  // MEP_MEPML_DOC_H
