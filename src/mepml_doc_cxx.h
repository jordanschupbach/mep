#ifndef MEP_MEPML_DOC_CXX_H
#define MEP_MEPML_DOC_CXX_H

// C++ only, and temporary (C_MIGRATION_PLAN.md section 3): mepml_doc.h's
// shim. The old value types (Document, Block, Inline, Span ...) with their
// std:: fields, which the editor, the exporters and the language server
// read field by field, and the functions with their old signatures. Each
// function converts what the C one reads of its arguments to the C types
// (shim_detail::CDoc: a whole document, or all but its blocks for the
// calls that only look at its header, citations or sheets) and converts
// the result back.

#ifndef __cplusplus
#error "mepml_doc_cxx.h is C++ only"
#endif

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "base/cxx_shim.h"
#include "mepml_doc.h"

namespace mepml {

// ---------------------------------------------------------------------------
// Values: `//? Option: Name=value` and ```{lang, Name=value} code headers.
// A value is an int if it parses entirely as one, else a double if it
// parses entirely as one, else a string ("quoted" strings lose their quotes
// and understand \" and \\ escapes).
enum class ValueKind { Int, Double, String };

struct Value {
    ValueKind kind = ValueKind::String;
    long long i = 0;
    double d = 0.0;
    std::string s;  // always holds the (unquoted) text, whatever the kind

    static Value Parse(const std::string &raw);
};

struct Option {
    std::string name;
    Value value;
    int line = -1;
};

// ---------------------------------------------------------------------------
// Inline content.

enum class InlineKind {
    Text,
    Bold,         // *x*
    Italic,       // ~x~
    Underline,    // _x_
    Superscript,  // ^x^
    Subscript,    // ,,x,,
    Small,        // <x>
    Big,          // >x<
    Mono,         // |x|        monospaced, still formatted inside
    Highlight,    // =x=
    Strike,       // -x-
    Insert,       // +x+
    Delete,       // !x!
    Verbatim,     // `x`        literal, no formatting inside
    Link,         // [text|url] or [url]; `arg` is the url
    Font,         // \f{family}{x};  `arg` is the family
    FontSize,     // \fs{pt}{x};     `arg` is the size in points
    Color,        // \color{c}{x};   `arg` is a name or #rrggbb
    Class,        // \class(name, x): `arg` is the name a style sheet selects
                  // it by (`.name`); no look of its own
    Footnote,     // \fn{x}; `number` is its 1-based document order
    Cite,         // \cite{key}   textual: Author (Year)
    CiteP,        // \citep{key}  parenthetical: (Author, Year)
    Math,         // $x$ or \(x\); `text` is the TeX, `alt` any \alttext();
                  // `arg` is "display" for an inline $$x$$
    Comment,      // `text // comment` to the end of the line (not rendered)
    Raw,          // \raw(formats, text): `arg` the formats it is for, `text`
                  // written into those exports verbatim (see ExpandCommands)
    Command,      // \name(args) calling a user command (\define): `arg` the
                  // name, `text` the arguments as written, `children` them
                  // parsed as prose -- how the editor shows the call
};

struct Inline {
    InlineKind kind = InlineKind::Text;
    std::string text;  // Text/Verbatim/Math contents, Cite key
    std::string arg;   // Link url, Font family, FontSize size, Color colour
    std::string alt;   // Math \alttext()
    int number = 0;    // Footnote number
    std::vector<Inline> children;
    // Source range of the whole construct including its markup, as byte
    // offsets into the owning block's joined text (see Block::text).
    int start = 0, end = 0;
    // Range of the construct's *content* (children / text) within it.
    int inner_start = 0, inner_end = 0;
};

// ---------------------------------------------------------------------------
// Blocks.

enum class BlockKind {
    Paragraph,
    Heading,
    Comment,
    Callout,
    Meta,
    Import,
    Citation,
    MathBlock,
    Code,
    Image,
    Video,
    Table,
    List,
    Rule,
    Bibliography,
    TableOfContents,
    Abstract,
    SlideBegin,
    SlideEnd,
    Define,
    Raw,
    Command,
    BoxBegin,
    BoxEnd,
    LayoutBegin,
    LayoutEnd,
    Svg,
    Html,
};  // (each MepmlBlockKind's, in its order: see mepml_doc.h)

enum class Align { Default, Left, Center, Right };

struct ListItem {
    int line = -1;          // first line of the item
    int indent = 0;         // columns of leading whitespace
    bool ordered = false;
    int number = 0;         // for ordered items
    int checkbox = -1;      // -1 none, 0 "[ ]", 1 "[x]"
    int content_start = 0;  // offset into Block::text of the item body
    int content_end = 0;
    std::vector<Inline> content;
};

struct TableCell {
    std::vector<Inline> content;
    int start = 0, end = 0;  // offsets into Block::text
    // A cell holding nothing but `\image(path)` is a picture: the path,
    // "" for an ordinary cell. `content` still has the raw text.
    std::string image;
};

// The fields are MepmlBlock's: see mepml_doc.h.
struct Block {
    BlockKind kind = BlockKind::Paragraph;
    int line_start = -1, line_end = -1;  // inclusive
    std::string origin;
    std::string text;
    std::vector<Inline> inlines;
    int level = 0;
    std::string keyword;
    std::string value;
    std::vector<Option> options;
    std::string lang;
    std::string code;
    int code_line_start = -1, code_line_end = -1;
    std::string include;
    int include_first = -1, include_last = -1;
    std::string include_code, include_indent;
    int result_line_start = -1, result_line_end = -1;
    std::vector<std::string> result_lines;
    std::vector<std::pair<int, std::string>> result_images;
    std::string result_format;
    std::map<std::string, std::string> fields;  // Citation fields, lowercase names
    std::vector<std::string> field_order;
    std::string caption, alt;
    std::vector<Inline> caption_inlines;
    int caption_line = -1, alt_line = -1;
    int caption_line_end = -1, alt_line_end = -1;
    int caption_close_col = -1, alt_close_col = -1;
    std::vector<std::vector<TableCell>> rows;
    std::vector<Align> aligns;
    int header_rows = 0;
    int separator_line = -1;
    int rows_end = -1;
    std::vector<ListItem> items;
    std::vector<size_t> paragraph_starts;
    bool box_closed = false;
    std::vector<int> line_offsets;
    struct Pos {
        int line = 0, col = 0;
    };
    Pos OffsetToPos(int offset) const;
};

struct Diagnostic {
    enum Severity { Error, Warning, Info };
    Severity severity = Warning;
    int line = 0, col_start = 0, col_end = 0;
    std::string message;
};

struct Citation {
    std::string key;
    std::map<std::string, std::string> fields;
    std::vector<std::string> field_order;
    int line = -1;
};

struct UserCommand {
    std::string name;
    std::vector<std::string> params;
    std::string body;
    int line = -1;       // the \define's line
    std::string origin;  // "" for this document, else the imported file
};

struct StyleRef {
    std::string path;  // as written
    std::string base;  // the imported file that named it; "" for the document itself
    int line = -1;     // the header line (the import's line, for an imported file's)
};

namespace shim_detail {
struct COrigin;
}

struct Document {
    std::string title;
    std::vector<std::pair<std::string, std::string>> meta;  // every //? Key: value, in order
    std::vector<Option> options;                             // document-level //? Option:
    std::vector<Block> blocks;
    std::map<std::string, Citation> citations;
    std::vector<std::string> cite_order;  // keys in first-cited order
    std::map<std::string, UserCommand> commands;  // every \define, imports' too
    std::vector<StyleRef> styles;
    std::vector<std::shared_ptr<const style::Sheet>> sheets;
    std::vector<std::string> export_tags;
    int footnote_count = 0;
    std::vector<Diagnostic> diagnostics;
    // The shim's: the C document a parse converted this one from, which
    // the calls given this document use instead of converting it back
    // while it still has the shape it had (shim_detail::OriginOf). A
    // Document is a parse's result, read, not edited: one changed in place
    // must drop it (`c_origin.reset()`) to be converted again.
    std::shared_ptr<const shim_detail::COrigin> c_origin;

    const Option *FindOption(const std::string &name) const;
    // Index into blocks of the block covering `line`, or -1.
    int BlockAtLine(int line) const;
};

struct CodeRunSource {
    std::string code;
    std::string key;  // Versioned, length-prefixed execution inputs.
    std::string error;
};

struct Slide {
    int number = 0;
    int line_start = -1, line_end = -1;
    bool closed = false;
    size_t first_block = 0, last_block = 0;
    std::string title;
};

struct ExportFormat {
    const char *name;
    const char *doc;
};

struct BoxKind {
    const char *name;
    const char *label;
    const char *color;
    const char *tint;
};

using ReadFileFn = std::function<bool(const std::string &path, std::vector<std::string> *lines)>;

struct IncludeSpec {
    std::string path;    // as written; empty when the block includes nothing
    std::string lines;   // the lines= option as written, "" for all
    std::string region;  // the region= option, "" for none
    bool dedent = false;
};

struct LineEdit {
    int row = 0, row_end = 0;  // rows [row, row_end) of the document become `lines`
    std::vector<std::string> lines;
};

enum StyleFlag : std::uint32_t {
    kBold = MEPML_STYLE_BOLD,
    kItalic = MEPML_STYLE_ITALIC,
    kUnderline = MEPML_STYLE_UNDERLINE,
    kStrike = MEPML_STYLE_STRIKE,
    kSuper = MEPML_STYLE_SUPER,
    kSub = MEPML_STYLE_SUB,
    kSmall = MEPML_STYLE_SMALL,
    kBig = MEPML_STYLE_BIG,
    kMono = MEPML_STYLE_MONO,
    kHighlight = MEPML_STYLE_HIGHLIGHT,
    kInsert = MEPML_STYLE_INSERT,
    kDelete = MEPML_STYLE_DELETE,
    kVerbatim = MEPML_STYLE_VERBATIM,
    kLink = MEPML_STYLE_LINK,
    kMath = MEPML_STYLE_MATH,
    kComment = MEPML_STYLE_COMMENT,
    kMeta = MEPML_STYLE_META,
    kDirective = MEPML_STYLE_DIRECTIVE,
    kCode = MEPML_STYLE_CODE,
    kResult = MEPML_STYLE_RESULT,
    kTable = MEPML_STYLE_TABLE,
    kCite = MEPML_STYLE_CITE,
    kFootnote = MEPML_STYLE_FOOTNOTE,
    kCallout = MEPML_STYLE_CALLOUT,
    kRule = MEPML_STYLE_RULE,
    kListMarker = MEPML_STYLE_LIST_MARKER,
    kHeading = MEPML_STYLE_HEADING,
    kError = MEPML_STYLE_ERROR,
    kTableRule = MEPML_STYLE_TABLE_RULE,
    kAbstract = MEPML_STYLE_ABSTRACT,
    kSlide = MEPML_STYLE_SLIDE,
    kBox = MEPML_STYLE_BOX,
};

struct Span {
    int line = 0, col_start = 0, col_end = 0;
    std::uint32_t style = 0;
    bool markup = false;
    std::string replace;       // conceal replacement (markup spans only)
    int heading_level = 0;     // kHeading
    std::string color;         // \color{...} value
    std::string font;          // \f{...} family
    float font_size = 0.0f;    // \fs{...} points, 0 = unset
    std::string callout;       // kCallout keyword
    std::string target;        // kLink url, kCite key, import/image path
    int path = -1, source_path = -1;
    int number = 0;            // kSlide: the slide's number (a `%n` in its label)
    bool block_end = false;    // kBox / kSlide: the `)` closing it, on a line of its own
};

struct HighlightContext {
    Element container;
    bool title_page = false;
};

struct RenderedSpan {
    int col_start = 0, col_end = 0;  // byte offsets into RenderedLine::text
    std::uint32_t style = 0;         // kBold / kItalic / kHeading / kComment / kCite / kLink
    int heading_level = 0;           // with kHeading
    std::string hl;
};
struct RenderedLine {
    std::string text;
    std::vector<RenderedSpan> spans;
    int target_line = -1;  // TOC entries: the heading's line (clicking jumps there)
};

struct BibEntryParts {
    std::string lead, title, rest;
};

struct HtmlOptions {
    bool standalone = true;  // wrap in <html> with styles and MathJax
    std::string base_dir;
    std::string out_dir;
    bool source_lines = false;
};

struct SlideHtml {
    int number = 0;
    std::string title, body;
};

struct ClassLook {
    std::string color;
    bool bold = false, italic = false;
};

struct BoxLook {
    std::string label, color, tint, end;
};

struct ExportTextLook {
    std::string color;  // "#rrggbb", "" for none
    bool bold = false, italic = false, underline = false;
    float font_size = 1.0f;  // × body text
};

struct PresentationPage {
    int number = 0;         // the \slide's number; 0 for the title page
    int source_line = -1;   // the \slide( line in `lines`, -1 for the title page
    int source_end = -1;    // the slide's last line (its closer, if any)
    std::string title;      // the slide's first heading, or the document's title
    std::vector<std::string> lines;
    std::vector<std::pair<int, int>> code_blocks;
    struct Shown {
        int first = -1, last = -1;
        int source_fence = -1;
        bool code = false;
        bool live = false;
        int live_fence = -1;
    };
    std::vector<Shown> blocks;
    std::vector<int> outputs;
    std::vector<std::pair<int, std::string>> alts;
};

// ---------------------------------------------------------------------------
// Conversions.

namespace shim_detail {

inline void InlinesToC(const std::vector<Inline> &in, MepmlInlines *out);
inline void InlineToC(const Inline &in, MepmlInline *out) {
    out->kind = static_cast<MepmlInlineKind>(in.kind);
    str_set(&out->text, mepc::sv(in.text));
    str_set(&out->arg, mepc::sv(in.arg));
    str_set(&out->alt, mepc::sv(in.alt));
    out->number = in.number;
    InlinesToC(in.children, &out->children);
    out->start = in.start;
    out->end = in.end;
    out->inner_start = in.inner_start;
    out->inner_end = in.inner_end;
}
inline void InlinesToC(const std::vector<Inline> &in, MepmlInlines *out) {
    for (const Inline &x : in) InlineToC(x, PushZeroed(out));
}
// (The FromC conversions fill their values in place: a parse's document
// has thousands of them, and moving each into place costs.)
inline void InlinesFromC(const MepmlInlines &in, std::vector<Inline> *out);
// *out is empty here.
inline void StrFromC(const Str &in, std::string *out) {
    if (in.len) out->assign(in.ptr, in.len);
}
inline void InlineFromC(const MepmlInline &in, Inline &x) {
    x.kind = static_cast<InlineKind>(in.kind);
    StrFromC(in.text, &x.text);
    StrFromC(in.arg, &x.arg);
    StrFromC(in.alt, &x.alt);
    x.number = in.number;
    InlinesFromC(in.children, &x.children);
    x.start = in.start;
    x.end = in.end;
    x.inner_start = in.inner_start;
    x.inner_end = in.inner_end;
}
// *out is empty here.
inline void InlinesFromC(const MepmlInlines &in, std::vector<Inline> *out) {
    if (!in.len) return;
    out->resize(in.len);
    for (size_t i = 0; i < in.len; i++) InlineFromC(in.items[i], (*out)[i]);
}
inline std::vector<Inline> InlinesFromC(const MepmlInlines &in) {
    std::vector<Inline> out;
    InlinesFromC(in, &out);
    return out;
}

inline void OptionToC(const Option &in, MepmlOption *out) {
    str_set(&out->name, mepc::sv(in.name));
    out->value.kind = static_cast<MepmlValueKind>(in.value.kind);
    out->value.i = in.value.i;
    out->value.d = in.value.d;
    str_set(&out->value.s, mepc::sv(in.value.s));
    out->line = in.line;
}
inline Option OptionFromC(const MepmlOption &in) {
    Option o;
    o.name = mepc::to_std(in.name);
    o.value.kind = static_cast<ValueKind>(in.value.kind);
    o.value.i = in.value.i;
    o.value.d = in.value.d;
    o.value.s = mepc::to_std(in.value.s);
    o.line = in.line;
    return o;
}
inline void OptionsToC(const std::vector<Option> &in, MepmlOptions *out) {
    for (const Option &o : in) {
        MepmlOption *c = PushZeroed(out);
        mepml_option_init(c);
        OptionToC(o, c);
    }
}
inline std::vector<Option> OptionsFromC(const MepmlOptions &in) {
    std::vector<Option> out;
    out.reserve(in.len);
    for (size_t i = 0; i < in.len; i++) out.push_back(OptionFromC(in.items[i]));
    return out;
}

inline void FieldsToC(const std::map<std::string, std::string> &in, MepmlAttrs *out) {
    for (const auto &kv : in) mepml_attrs_push(out, mepc::sv(kv.first), mepc::sv(kv.second));  // (sorted already)
}
inline std::map<std::string, std::string> FieldsFromC(const MepmlAttrs &in) {
    std::map<std::string, std::string> out;
    for (size_t i = 0; i < in.len; i++)
        out.emplace_hint(out.end(), mepc::to_std(in.items[i].name), mepc::to_std(in.items[i].value));
    return out;
}
inline void StrsToC(const std::vector<std::string> &in, StrList *out) {
    for (const std::string &s : in) strlist_push(out, mepc::sv(s));
}

// *out is initialized here. `deep`: with the block's inlines, list items,
// table rows and results; without, only its scalars, strings and options
// (all that mepml_element_for_block and the like read).
inline void BlockToC(const Block &in, MepmlBlock *out, bool deep = true) {
    mepml_block_init(out);
    out->kind = static_cast<MepmlBlockKind>(in.kind);
    out->line_start = in.line_start;
    out->line_end = in.line_end;
    str_set(&out->origin, mepc::sv(in.origin));
    str_set(&out->text, mepc::sv(in.text));
    out->level = in.level;
    str_set(&out->keyword, mepc::sv(in.keyword));
    str_set(&out->value, mepc::sv(in.value));
    OptionsToC(in.options, &out->options);
    str_set(&out->lang, mepc::sv(in.lang));
    str_set(&out->code, mepc::sv(in.code));
    out->code_line_start = in.code_line_start;
    out->code_line_end = in.code_line_end;
    str_set(&out->include, mepc::sv(in.include));
    out->include_first = in.include_first;
    out->include_last = in.include_last;
    str_set(&out->include_code, mepc::sv(in.include_code));
    str_set(&out->include_indent, mepc::sv(in.include_indent));
    out->result_line_start = in.result_line_start;
    out->result_line_end = in.result_line_end;
    str_set(&out->result_format, mepc::sv(in.result_format));
    FieldsToC(in.fields, &out->fields);
    StrsToC(in.field_order, &out->field_order);
    str_set(&out->caption, mepc::sv(in.caption));
    str_set(&out->alt, mepc::sv(in.alt));
    out->caption_line = in.caption_line;
    out->alt_line = in.alt_line;
    out->caption_line_end = in.caption_line_end;
    out->alt_line_end = in.alt_line_end;
    out->caption_close_col = in.caption_close_col;
    out->alt_close_col = in.alt_close_col;
    out->header_rows = in.header_rows;
    out->separator_line = in.separator_line;
    out->rows_end = in.rows_end;
    out->box_closed = in.box_closed;
    for (int o : in.line_offsets) *PushZeroed(&out->line_offsets) = o;
    for (size_t p : in.paragraph_starts) *PushZeroed(&out->paragraph_starts) = p;
    for (Align a : in.aligns) *PushZeroed(&out->aligns) = static_cast<MepmlAlign>(a);
    if (!deep) return;
    InlinesToC(in.inlines, &out->inlines);
    StrsToC(in.result_lines, &out->result_lines);
    for (const auto &ri : in.result_images) {
        MepmlLineText *t = PushZeroed(&out->result_images);
        t->line = ri.first;
        str_set(&t->text, mepc::sv(ri.second));
    }
    InlinesToC(in.caption_inlines, &out->caption_inlines);
    for (const auto &row : in.rows) {
        MepmlTableRow *r = PushZeroed(&out->rows);
        for (const TableCell &c : row) {
            MepmlTableCell *oc = PushZeroed(r);
            InlinesToC(c.content, &oc->content);
            oc->start = c.start;
            oc->end = c.end;
            str_set(&oc->image, mepc::sv(c.image));
        }
    }
    for (const ListItem &it : in.items) {
        MepmlListItem *o = PushZeroed(&out->items);
        mepml_list_item_init(o);
        o->line = it.line;
        o->indent = it.indent;
        o->ordered = it.ordered;
        o->number = it.number;
        o->checkbox = it.checkbox;
        o->content_start = it.content_start;
        o->content_end = it.content_end;
        InlinesToC(it.content, &o->content);
    }
}
// b is a new Block here.
inline void BlockFromC(const MepmlBlock &in, Block &b) {
    b.kind = static_cast<BlockKind>(in.kind);
    b.line_start = in.line_start;
    b.line_end = in.line_end;
    StrFromC(in.origin, &b.origin);
    StrFromC(in.text, &b.text);
    InlinesFromC(in.inlines, &b.inlines);
    b.level = in.level;
    StrFromC(in.keyword, &b.keyword);
    StrFromC(in.value, &b.value);
    b.options = OptionsFromC(in.options);
    StrFromC(in.lang, &b.lang);
    StrFromC(in.code, &b.code);
    b.code_line_start = in.code_line_start;
    b.code_line_end = in.code_line_end;
    StrFromC(in.include, &b.include);
    b.include_first = in.include_first;
    b.include_last = in.include_last;
    StrFromC(in.include_code, &b.include_code);
    StrFromC(in.include_indent, &b.include_indent);
    b.result_line_start = in.result_line_start;
    b.result_line_end = in.result_line_end;
    b.result_lines = mepc::to_std(in.result_lines);
    for (size_t i = 0; i < in.result_images.len; i++)
        b.result_images.emplace_back(in.result_images.items[i].line, mepc::to_std(in.result_images.items[i].text));
    StrFromC(in.result_format, &b.result_format);
    b.fields = FieldsFromC(in.fields);
    b.field_order = mepc::to_std(in.field_order);
    StrFromC(in.caption, &b.caption);
    StrFromC(in.alt, &b.alt);
    InlinesFromC(in.caption_inlines, &b.caption_inlines);
    b.caption_line = in.caption_line;
    b.alt_line = in.alt_line;
    b.caption_line_end = in.caption_line_end;
    b.alt_line_end = in.alt_line_end;
    b.caption_close_col = in.caption_close_col;
    b.alt_close_col = in.alt_close_col;
    b.rows.resize(in.rows.len);
    for (size_t i = 0; i < in.rows.len; i++) {
        const MepmlTableRow &r = in.rows.items[i];
        std::vector<TableCell> &row = b.rows[i];
        row.resize(r.len);
        for (size_t k = 0; k < r.len; k++) {
            TableCell &c = row[k];
            InlinesFromC(r.items[k].content, &c.content);
            c.start = r.items[k].start;
            c.end = r.items[k].end;
            StrFromC(r.items[k].image, &c.image);
        }
    }
    for (size_t i = 0; i < in.aligns.len; i++) b.aligns.push_back(static_cast<Align>(in.aligns.items[i]));
    b.header_rows = in.header_rows;
    b.separator_line = in.separator_line;
    b.rows_end = in.rows_end;
    b.items.resize(in.items.len);
    for (size_t i = 0; i < in.items.len; i++) {
        const MepmlListItem &it = in.items.items[i];
        ListItem &o = b.items[i];
        o.line = it.line;
        o.indent = it.indent;
        o.ordered = it.ordered;
        o.number = it.number;
        o.checkbox = it.checkbox;
        o.content_start = it.content_start;
        o.content_end = it.content_end;
        InlinesFromC(it.content, &o.content);
    }
    b.paragraph_starts.assign(in.paragraph_starts.items, in.paragraph_starts.items + in.paragraph_starts.len);
    b.box_closed = in.box_closed;
    b.line_offsets.assign(in.line_offsets.items, in.line_offsets.items + in.line_offsets.len);
}

// A C block for the length of a call.
struct CBlock {
    MepmlBlock b;
    explicit CBlock(const Block &in, bool deep = true) { BlockToC(in, &b, deep); }
    ~CBlock() { mepml_block_free(&b); }
    CBlock(const CBlock &) = delete;
    CBlock &operator=(const CBlock &) = delete;
};

inline void CitationToC(const Citation &in, MepmlCitation *out) {
    str_set(&out->key, mepc::sv(in.key));
    FieldsToC(in.fields, &out->fields);
    StrsToC(in.field_order, &out->field_order);
    out->line = in.line;
}
inline Citation CitationFromC(const MepmlCitation &in) {
    Citation c;
    c.key = mepc::to_std(in.key);
    c.fields = FieldsFromC(in.fields);
    c.field_order = mepc::to_std(in.field_order);
    c.line = in.line;
    return c;
}
inline void CommandToC(const UserCommand &in, MepmlUserCommand *out) {
    str_set(&out->name, mepc::sv(in.name));
    StrsToC(in.params, &out->params);
    str_set(&out->body, mepc::sv(in.body));
    out->line = in.line;
    str_set(&out->origin, mepc::sv(in.origin));
}
inline UserCommand CommandFromC(const MepmlUserCommand &in) {
    UserCommand c;
    c.name = mepc::to_std(in.name);
    c.params = mepc::to_std(in.params);
    c.body = mepc::to_std(in.body);
    c.line = in.line;
    c.origin = mepc::to_std(in.origin);
    return c;
}
// The map's keys become the C list's names (a command whose name differs
// from its key keeps the key's place, as the map had it).
inline void CommandsToC(const std::map<std::string, UserCommand> &in, MepmlCommands *out) {
    for (const auto &kv : in) {
        MepmlUserCommand *c = PushZeroed(out);
        mepml_user_command_init(c);
        CommandToC(kv.second, c);
        str_set(&c->name, mepc::sv(kv.first));
    }
}
inline std::map<std::string, UserCommand> CommandsFromC(const MepmlCommands &in) {
    std::map<std::string, UserCommand> out;
    for (size_t i = 0; i < in.len; i++) out.emplace_hint(out.end(), mepc::to_std(in.items[i].name), CommandFromC(in.items[i]));
    return out;
}

// What of a document a call converts: each C function reads only some of
// it, and the exporters call the small ones (CodeExports, CiteLabel ...)
// once per block, so converting the whole document each time would make
// them quadratic.
enum DocParts : unsigned {
    kHeader = 1,    // title, meta, options, styles, export tags, footnote count
    kCites = 2,     // citations and cite order
    kCommands = 4,  // user commands
    kSheets = 8,    // style sheets (their C sheets are shared, not copied)
    kBlocks = 16,   // blocks and diagnostics
    kAll = 31,
    kOwn = 32,      // a copy of its own even inside a ConvertedDocScope (the call changes it)
};

// *out is initialized here, with the `parts` of `in`.
inline void DocToC(const Document &in, MepmlDocument *out, unsigned parts = kAll) {
    mepml_document_init(out);
    if (parts & kHeader) {
        str_set(&out->title, mepc::sv(in.title));
        AttrsToC(in.meta, &out->meta);
        OptionsToC(in.options, &out->options);
        for (const StyleRef &s : in.styles) {
            MepmlStyleRef *r = PushZeroed(&out->styles);
            str_set(&r->path, mepc::sv(s.path));
            str_set(&r->base, mepc::sv(s.base));
            r->line = s.line;
        }
        StrsToC(in.export_tags, &out->export_tags);
        out->footnote_count = in.footnote_count;
    }
    if (parts & kBlocks)
        for (const Block &b : in.blocks) BlockToC(b, PushZeroed(&out->blocks));
    if (parts & kCites) {
        for (const auto &kv : in.citations) {
            MepmlCitation *c = PushZeroed(&out->citations);
            mepml_citation_init(c);
            CitationToC(kv.second, c);
            str_set(&c->key, mepc::sv(kv.first));
        }
        StrsToC(in.cite_order, &out->cite_order);
    }
    if (parts & kCommands) CommandsToC(in.commands, &out->commands);
    if (parts & kSheets)
        for (const auto &s : in.sheets) {
            const std::shared_ptr<const MepmlSheet> cs = s ? style::shim_detail::SheetToC(*s) : nullptr;
            *PushZeroed(&out->sheets) = cs ? mepml_sheet_retain(cs.get()) : nullptr;
        }
    if (!(parts & kBlocks)) return;
    for (const Diagnostic &d : in.diagnostics) {
        MepmlDiagnostic *o = PushZeroed(&out->diagnostics);
        o->severity = static_cast<MepmlSeverity>(d.severity);
        o->line = d.line;
        o->col_start = d.col_start;
        o->col_end = d.col_end;
        str_set(&o->message, mepc::sv(d.message));
    }
}
inline Document DocFromC(const MepmlDocument &in) {
    Document d;
    d.title = mepc::to_std(in.title);
    d.meta = AttrsFromC(in.meta);
    d.options = OptionsFromC(in.options);
    d.blocks.resize(in.blocks.len);
    for (size_t i = 0; i < in.blocks.len; i++) BlockFromC(in.blocks.items[i], d.blocks[i]);
    for (size_t i = 0; i < in.citations.len; i++)
        d.citations.emplace_hint(d.citations.end(), mepc::to_std(in.citations.items[i].key), CitationFromC(in.citations.items[i]));
    d.cite_order = mepc::to_std(in.cite_order);
    d.commands = CommandsFromC(in.commands);
    for (size_t i = 0; i < in.styles.len; i++)
        d.styles.push_back({mepc::to_std(in.styles.items[i].path), mepc::to_std(in.styles.items[i].base), in.styles.items[i].line});
    for (size_t i = 0; i < in.sheets.len; i++)
        d.sheets.push_back(in.sheets.items[i] ? std::make_shared<style::Sheet>(style::shim_detail::SheetFromC(in.sheets.items[i]))
                                              : nullptr);
    d.export_tags = mepc::to_std(in.export_tags);
    d.footnote_count = in.footnote_count;
    for (size_t i = 0; i < in.diagnostics.len; i++) {
        const MepmlDiagnostic &o = in.diagnostics.items[i];
        Diagnostic x;
        x.severity = static_cast<Diagnostic::Severity>(o.severity);
        x.line = o.line;
        x.col_start = o.col_start;
        x.col_end = o.col_end;
        x.message = mepc::to_std(o.message);
        d.diagnostics.push_back(std::move(x));
    }
    return d;
}
// A C document kept with the C++ one converted from it (Document::c_origin),
// with the shape the C++ one had then.
constexpr size_t kOriginShape = 11;
struct COrigin {
    MepmlDocument c;
    const Block *blocks = nullptr;
    size_t sizes[kOriginShape] = {};
    bool owned = true;  // false: `c` is borrowed (BorrowDoc), its owner frees it
    COrigin() { mepml_document_init(&c); }
    ~COrigin() {
        if (owned) mepml_document_free(&c);
    }
    COrigin(const COrigin &) = delete;
    COrigin &operator=(const COrigin &) = delete;
};
inline void OriginShape(const Document &d, size_t out[kOriginShape]) {
    const size_t s[kOriginShape] = {d.title.size(), d.meta.size(), d.options.size(), d.citations.size(), d.cite_order.size(),
                          d.commands.size(), d.styles.size(), d.sheets.size(), d.export_tags.size(),
                          static_cast<size_t>(d.footnote_count), d.diagnostics.size()};
    std::memcpy(out, s, sizeof s);
}
// `d`'s C document, when it has one and still has the shape it was
// converted with (the same blocks array, the same counts): else null.
inline const MepmlDocument *OriginOf(const Document &d) {
    const COrigin *o = d.c_origin.get();
    if (!o || o->blocks != d.blocks.data() || o->c.blocks.len != d.blocks.size()) return nullptr;
    size_t s[kOriginShape];
    OriginShape(d, s);
    return std::memcmp(s, o->sizes, sizeof s) == 0 ? &o->c : nullptr;
}
// Takes a C document's contents: converts it, and keeps it as the C++
// one's c_origin.
inline Document TakeDoc(MepmlDocument &in) {
    Document d = DocFromC(in);
    auto o = std::make_shared<COrigin>();
    mepml_document_free(&o->c);
    o->c = in;
    mepml_document_init(&in);
    o->blocks = d.blocks.data();
    OriginShape(d, o->sizes);
    d.c_origin = std::move(o);
    return d;
}

// A C document's contents converted, the C++ one borrowing it as its
// c_origin (not copied, not freed): `in` must stay unchanged and alive
// while the result is passed to the calls here.
inline Document BorrowDoc(const MepmlDocument &in) {
    Document d = DocFromC(in);
    auto o = std::make_shared<COrigin>();
    mepml_document_free(&o->c);
    o->c = in;
    o->owned = false;
    o->blocks = d.blocks.data();
    OriginShape(d, o->sizes);
    d.c_origin = std::move(o);
    return d;
}

// A C document for the length of a call.
// The document a ConvertedDocScope has converted, on this thread.
struct ScopedDoc {
    const Document *doc = nullptr;
    MepmlDocument c;
};
inline ScopedDoc &CurrentScopedDoc() {
    thread_local ScopedDoc s;
    return s;
}

// A C document for the length of a call: `in` converted, or -- the C
// document it was converted from (OriginOf), or inside a ConvertedDocScope
// for `in` the scope's conversion -- borrowed.
struct CDoc {
    MepmlDocument d;
    bool borrowed = false;
    explicit CDoc(const Document &in, unsigned parts = kAll) {
        if (parts & kOwn) {
            DocToC(in, &d, parts);
            return;
        }
        if (const MepmlDocument *o = OriginOf(in)) {
            d = *o;
            borrowed = true;
            return;
        }
        const ScopedDoc &s = CurrentScopedDoc();
        if (s.doc == &in) {
            d = s.c;
            borrowed = true;
            return;
        }
        DocToC(in, &d, parts);
    }
    ~CDoc() {
        if (!borrowed) mepml_document_free(&d);
    }
    CDoc(const CDoc &) = delete;
    CDoc &operator=(const CDoc &) = delete;
};

}  // namespace shim_detail

// While one is alive, every call given `doc` (which must not change
// meanwhile) uses one conversion of it instead of converting it again:
// for an exporter, which asks many questions of one document. Scopes for
// the document already converted, or while another is open, do nothing.
class ConvertedDocScope {
  public:
    explicit ConvertedDocScope(const Document &doc) {
        shim_detail::ScopedDoc &s = shim_detail::CurrentScopedDoc();
        if (s.doc || shim_detail::OriginOf(doc)) return;  // (a parse's document needs no conversion)
        shim_detail::DocToC(doc, &s.c);
        s.doc = &doc;
        active_ = true;
    }
    ~ConvertedDocScope() {
        if (!active_) return;
        shim_detail::ScopedDoc &s = shim_detail::CurrentScopedDoc();
        mepml_document_free(&s.c);
        s.doc = nullptr;
    }
    ConvertedDocScope(const ConvertedDocScope &) = delete;
    ConvertedDocScope &operator=(const ConvertedDocScope &) = delete;

  private:
    bool active_ = false;
};

namespace shim_detail {

// The citations `doc` has for the keys cited in `ins` (and their children),
// in the C document's sorted order: all that a call reading only the
// citations it is asked about needs, without converting a long
// bibliography on every call.
inline void CitedKeys(const std::vector<Inline> &ins, std::vector<const std::string *> *keys) {
    for (const Inline &x : ins) {
        if (x.kind == InlineKind::Cite || x.kind == InlineKind::CiteP) keys->push_back(&x.text);
        CitedKeys(x.children, keys);
    }
}
inline void CitationsToC(const Document &in, const std::vector<const std::string *> &keys, MepmlDocument *out) {
    std::vector<std::map<std::string, Citation>::const_iterator> found;
    for (const std::string *k : keys) {
        auto it = in.citations.find(*k);
        if (it != in.citations.end()) found.push_back(it);
    }
    std::sort(found.begin(), found.end(), [](const auto &a, const auto &b) { return a->first < b->first; });
    found.erase(std::unique(found.begin(), found.end()), found.end());
    for (const auto &it : found) {
        MepmlCitation *c = PushZeroed(&out->citations);
        mepml_citation_init(c);
        CitationToC(it->second, c);
        str_set(&c->key, mepc::sv(it->first));
    }
}
// The fields of a block its element reads (mepml_element_for_block): *out
// is initialized here.
inline void BlockElementToC(const Block &in, MepmlBlock *out) {
    mepml_block_init(out);
    out->kind = static_cast<MepmlBlockKind>(in.kind);
    out->level = in.level;
    str_set(&out->keyword, mepc::sv(in.keyword));
    str_set(&out->lang, mepc::sv(in.lang));
    str_set(&out->value, mepc::sv(in.value));
}

// Lines as StrViews (valid while `lines` is).
struct Views {
    std::vector<StrView> v;
    explicit Views(const std::vector<std::string> &lines) : v(mepc::views(lines)) {}
    explicit Views(const StrList &lines) : v(mepc::views(lines)) {}
    const StrView *data() const { return v.data(); }
    size_t size() const { return v.size(); }
};

// A ReadFileFn as a C reader.
inline bool ReadTrampoline(void *ctx, StrView path, StrList *lines) {
    const ReadFileFn &read = *static_cast<const ReadFileFn *>(ctx);
    if (!read) return false;
    std::vector<std::string> l;
    if (!read(mepc::to_std(path), &l)) return false;
    for (const std::string &s : l) strlist_push(lines, mepc::sv(s));
    return true;
}
inline MepmlReader Reader(const ReadFileFn &read) {
    MepmlReader r;
    r.fn = ReadTrampoline;
    r.ctx = const_cast<void *>(static_cast<const void *>(&read));
    return r;
}

inline std::vector<std::string> TakeStrs(StrList &l) {
    std::vector<std::string> out = mepc::to_std(l);
    strlist_free(&l);
    return out;
}
inline std::vector<RenderedLine> TakeRendered(MepmlRenderedLines &l) {
    std::vector<RenderedLine> out;
    out.reserve(l.len);
    for (size_t i = 0; i < l.len; i++) {
        const MepmlRenderedLine &c = l.items[i];
        RenderedLine r;
        r.text = mepc::to_std(c.text);
        for (size_t k = 0; k < c.spans.len; k++) {
            RenderedSpan s;
            s.col_start = c.spans.items[k].col_start;
            s.col_end = c.spans.items[k].col_end;
            s.style = c.spans.items[k].style;
            s.heading_level = c.spans.items[k].heading_level;
            s.hl = mepc::to_std(c.spans.items[k].hl);
            r.spans.push_back(std::move(s));
        }
        r.target_line = c.target_line;
        out.push_back(std::move(r));
    }
    mepml_rendered_lines_free(&l);
    return out;
}
inline std::string Take(Str &s) { return mepc::take_std(s); }

inline MepmlHtmlOptions HtmlOptionsToC(const HtmlOptions &in) {
    MepmlHtmlOptions o = mepml_html_options_default();
    o.standalone = in.standalone;
    o.base_dir = mepc::sv(in.base_dir);
    o.out_dir = mepc::sv(in.out_dir);
    o.source_lines = in.source_lines;
    return o;
}

}  // namespace shim_detail

// ---------------------------------------------------------------------------
// The functions (see mepml_doc.h for what each does).

inline Value Value::Parse(const std::string &raw) {
    MepmlValue v;
    mepml_value_init(&v);
    mepml_value_parse(mepc::sv(raw), &v);
    Value out;
    out.kind = static_cast<ValueKind>(v.kind);
    out.i = v.i;
    out.d = v.d;
    out.s = mepc::to_std(v.s);
    mepml_value_free(&v);
    return out;
}

inline Block::Pos Block::OffsetToPos(int offset) const {
    MepmlBlock b;
    mepml_block_init(&b);
    // (Only the line offsets and the first line are read.)
    b.line_start = line_start;
    b.line_offsets.items = const_cast<int *>(line_offsets.data());
    b.line_offsets.len = line_offsets.size();
    const MepmlPos p = mepml_block_offset_to_pos(&b, offset);
    b.line_offsets.items = nullptr;
    b.line_offsets.len = 0;
    mepml_block_free(&b);
    Pos out;
    out.line = p.line;
    out.col = p.col;
    return out;
}

inline const Option *Document::FindOption(const std::string &name) const {
    MepmlOptions o = {nullptr, 0, 0};
    shim_detail::OptionsToC(options, &o);
    MepmlDocument d;
    mepml_document_init(&d);
    d.options = o;
    const MepmlOption *found = mepml_document_find_option(&d, mepc::sv(name));
    const Option *r = found ? &options[static_cast<size_t>(found - o.items)] : nullptr;
    mepml_document_free(&d);
    return r;
}

inline int Document::BlockAtLine(int line) const {
    // (Reads each block's origin and lines only.)
    MepmlDocument d;
    mepml_document_init(&d);
    for (const Block &b : blocks) {
        MepmlBlock *c = shim_detail::PushZeroed(&d.blocks);
        mepml_block_init(c);
        c->line_start = b.line_start;
        c->line_end = b.line_end;
        str_set(&c->origin, mepc::sv(b.origin));
    }
    const int r = mepml_document_block_at_line(&d, line);
    mepml_document_free(&d);
    return r;
}

inline const Option *FindCodeOption(const Block &block, const std::string &name) {
    MepmlBlock b;
    mepml_block_init(&b);
    shim_detail::OptionsToC(block.options, &b.options);
    const MepmlOption *found = mepml_find_code_option(&b, mepc::sv(name));
    const Option *r = found ? &block.options[static_cast<size_t>(found - b.options.items)] : nullptr;
    mepml_block_free(&b);
    return r;
}

inline bool ValidCodeId(const std::string &id) { return mepml_valid_code_id(mepc::sv(id)); }

inline CodeRunSource ResolveCodeRunSource(const Document &doc, const Block &target) {
    shim_detail::CDoc d(doc);
    MepmlCodeRunSource r = {STR_INIT, STR_INIT, STR_INIT};
    const Block *base = doc.blocks.data();
    if (&target >= base && &target < base + doc.blocks.size()) {
        mepml_resolve_code_run_source(&d.d, &d.d.blocks.items[&target - base], &r);
    } else {
        shim_detail::CBlock t(target);
        mepml_resolve_code_run_source(&d.d, &t.b, &r);
    }
    CodeRunSource out;
    out.code = shim_detail::Take(r.code);
    out.key = shim_detail::Take(r.key);
    out.error = shim_detail::Take(r.error);
    return out;
}

inline std::vector<std::vector<Inline>> AbstractParagraphs(const Block &b) {
    shim_detail::CBlock c(b);
    MepmlInlinesList l = {nullptr, 0, 0};
    mepml_abstract_paragraphs(&c.b, &l);
    std::vector<std::vector<Inline>> out;
    for (size_t i = 0; i < l.len; i++) out.push_back(shim_detail::InlinesFromC(l.items[i]));
    mepml_inlines_list_free(&l);
    return out;
}

inline std::vector<Slide> Slides(const Document &doc, int line_count) {
    shim_detail::CDoc d(doc);
    MepmlSlides l = {nullptr, 0, 0};
    mepml_slides(&d.d, line_count, &l);
    std::vector<Slide> out;
    for (size_t i = 0; i < l.len; i++) {
        Slide s;
        s.number = l.items[i].number;
        s.line_start = l.items[i].line_start;
        s.line_end = l.items[i].line_end;
        s.closed = l.items[i].closed;
        s.first_block = l.items[i].first_block;
        s.last_block = l.items[i].last_block;
        s.title = mepc::to_std(l.items[i].title);
        out.push_back(std::move(s));
    }
    mepml_slides_free(&l);
    return out;
}

inline std::string MetaValue(const Document &doc, const std::string &key) {
    shim_detail::CDoc d(doc, shim_detail::kHeader);
    Str out = STR_INIT;
    mepml_meta_value(&d.d, mepc::sv(key), &out);
    return shim_detail::Take(out);
}
inline std::string DocumentLanguage(const Document &doc) {
    shim_detail::CDoc d(doc, shim_detail::kHeader);
    Str out = STR_INIT;
    mepml_document_language(&d.d, &out);
    return shim_detail::Take(out);
}
inline bool IsPresentation(const Document &doc) {
    shim_detail::CDoc d(doc, shim_detail::kHeader);
    return mepml_is_presentation(&d.d);
}

inline const std::vector<ExportFormat> &ExportFormats() {
    static const std::vector<ExportFormat> k = [] {
        size_t n = 0;
        const MepmlExportFormat *f = mepml_export_formats(&n);
        std::vector<ExportFormat> v;
        for (size_t i = 0; i < n; i++) v.push_back({f[i].name, f[i].doc});
        return v;
    }();
    return k;
}

inline std::vector<std::string> NamesOf(const char *const *names, size_t n) {
    return std::vector<std::string>(names, names + n);
}
inline const std::vector<std::string> &CalloutKeywords() {
    static const std::vector<std::string> k = [] {
        size_t n = 0;
        const char *const *v = mepml_callout_keywords(&n);
        return NamesOf(v, n);
    }();
    return k;
}

inline const std::vector<BoxKind> &BoxKinds() {
    static const std::vector<BoxKind> k = [] {
        size_t n = 0;
        const MepmlBoxKind *b = mepml_box_kinds(&n);
        std::vector<BoxKind> v;
        for (size_t i = 0; i < n; i++) v.push_back({b[i].name, b[i].label, b[i].color, b[i].tint});
        return v;
    }();
    return k;
}
inline const BoxKind *FindBoxKind(const std::string &name) {
    size_t n = 0;
    const MepmlBoxKind *all = mepml_box_kinds(&n);
    const MepmlBoxKind *k = mepml_find_box_kind(mepc::sv(name));
    return k ? &BoxKinds()[static_cast<size_t>(k - all)] : nullptr;
}
inline int ColumnPercent(const Block &b) {
    shim_detail::CBlock c(b, false);
    return mepml_column_percent(&c.b);
}
inline std::vector<int> ColumnCols(const std::vector<int> &percents, int total_cols, int gap = 2) {
    MepmlInts l = {nullptr, 0, 0};
    mepml_column_cols(percents.data(), percents.size(), total_cols, gap, &l);
    std::vector<int> out(l.items, l.items + l.len);
    std::free(l.items);
    return out;
}
inline bool IsBoxKindName(const std::string &name) { return mepml_is_box_kind_name(mepc::sv(name)); }
inline std::string BoxLabel(const std::string &kind) {
    Str out = STR_INIT;
    mepml_box_label(mepc::sv(kind), &out);
    return shim_detail::Take(out);
}
inline std::string BoxOpenerText(const std::string &kind) {
    Str out = STR_INIT;
    mepml_box_opener_text(mepc::sv(kind), &out);
    return shim_detail::Take(out);
}
inline std::string BoxHeading(const Block &b) {
    shim_detail::CBlock c(b);
    Str out = STR_INIT;
    mepml_box_heading(&c.b, &out);
    return shim_detail::Take(out);
}
inline std::string BoxHeading(const Document &doc, const Block &b) {
    shim_detail::CDoc d(doc, shim_detail::kHeader | shim_detail::kSheets);  // (its sheets and export tags)
    // (The block's kind and title only.)
    MepmlBlock c;
    shim_detail::BlockElementToC(b, &c);
    shim_detail::InlinesToC(b.caption_inlines, &c.caption_inlines);
    Str out = STR_INIT;
    mepml_box_heading_doc(&d.d, &c, &out);
    mepml_block_free(&c);
    return shim_detail::Take(out);
}

template <class Lines = std::vector<std::string>>
inline Document Parse(const Lines &lines, bool preserve_citation_fields = false) {
    const shim_detail::Views v(lines);
    MepmlDocument d;
    mepml_document_init(&d);
    mepml_parse(v.data(), v.size(), preserve_citation_fields, &d);
    return shim_detail::TakeDoc(d);
}
inline int LineHeadingLevel(const std::string &line) { return mepml_line_heading_level(mepc::sv(line)); }
inline int LineHeadingMarkupLen(const std::string &line) { return mepml_line_heading_markup_len(mepc::sv(line)); }
inline std::vector<Inline> ParseInlines(const std::string &text, int *footnote_counter = nullptr) {
    MepmlInlines l = {nullptr, 0, 0};
    mepml_parse_inlines(mepc::sv(text), footnote_counter, &l);
    std::vector<Inline> out = shim_detail::InlinesFromC(l);
    mepml_inlines_free(&l);
    return out;
}

inline std::string ResolvePath(const std::string &base_file, const std::string &path) {
    Str out = STR_INIT;
    mepml_resolve_path(mepc::sv(base_file), mepc::sv(path), &out);
    return shim_detail::Take(out);
}
template <class Lines = std::vector<std::string>>
inline Document ParseWithImports(const std::string &file, const Lines &lines, const ReadFileFn &read) {
    const shim_detail::Views v(lines);
    const MepmlReader r = shim_detail::Reader(read);
    MepmlDocument d;
    mepml_document_init(&d);
    mepml_parse_with_imports(mepc::sv(file), v.data(), v.size(), &r, &d);
    return shim_detail::TakeDoc(d);
}

inline IncludeSpec IncludeOf(const Block &b) {
    shim_detail::CBlock c(b, false);
    MepmlIncludeSpec s = {STR_INIT, STR_INIT, STR_INIT, false};
    mepml_include_of(&c.b, &s);
    IncludeSpec out;
    out.path = mepc::to_std(s.path);
    out.lines = mepc::to_std(s.lines);
    out.region = mepc::to_std(s.region);
    out.dedent = s.dedent;
    mepml_include_spec_free(&s);
    return out;
}
inline bool SelectIncludeLines(const std::vector<std::string> &lines, const IncludeSpec &spec, int *first, int *last,
                               std::string *error) {
    const shim_detail::Views v(lines);
    MepmlIncludeSpec s = {str_from(mepc::sv(spec.path)), str_from(mepc::sv(spec.lines)), str_from(mepc::sv(spec.region)),
                          spec.dedent};
    Str err = STR_INIT;
    const bool ok = mepml_select_include_lines(v.data(), v.size(), &s, first, last, &err);
    if (!ok && error) *error = mepc::to_std(err);
    str_free(&err);
    mepml_include_spec_free(&s);
    return ok;
}
inline bool UsesFiles(const Document &doc) {
    shim_detail::CDoc d(doc);
    return mepml_uses_files(&d.d);
}

inline std::vector<std::string> BlockLines(const Block &b, const std::vector<std::string> &lines) {
    shim_detail::CBlock c(b, false);
    const shim_detail::Views v(lines);
    StrList out = STRLIST_INIT;
    mepml_block_lines(&c.b, v.data(), v.size(), &out);
    return shim_detail::TakeStrs(out);
}
inline std::string IncludeKey(const Block &b) {
    shim_detail::CBlock c(b, false);
    Str out = STR_INIT;
    mepml_include_key(&c.b, &out);
    return shim_detail::Take(out);
}
inline std::string IncludeKeyAt(const Document &doc, size_t block) {
    shim_detail::CDoc d(doc);
    Str out = STR_INIT;
    mepml_include_key_at(&d.d, block, &out);
    return shim_detail::Take(out);
}
template <class Lines = std::vector<std::string>>
inline std::vector<std::string> IncludeOwnLines(const Block &b, const Lines &lines) {
    shim_detail::CBlock c(b, false);
    const shim_detail::Views v(lines);
    StrList out = STRLIST_INIT;
    mepml_include_own_lines(&c.b, v.data(), v.size(), &out);
    return shim_detail::TakeStrs(out);
}
template <class Lines = std::vector<std::string>>
inline std::vector<LineEdit> IncludeSyncEdits(const Document &doc, const Lines &lines,
                                              std::map<std::string, std::vector<std::string>> *synced,
                                              std::vector<std::string> *notes) {
    shim_detail::CDoc d(doc);
    const shim_detail::Views v(lines);
    MepmlSynced s = {nullptr, 0, 0};
    if (synced)
        for (const auto &kv : *synced) {
            MepmlSyncedFile *f = shim_detail::PushZeroed(&s);
            str_set(&f->key, mepc::sv(kv.first));
            shim_detail::StrsToC(kv.second, &f->lines);
        }
    StrList n = STRLIST_INIT;
    MepmlLineEdits e = {nullptr, 0, 0};
    mepml_include_sync_edits(&d.d, v.data(), v.size(), synced ? &s : nullptr, notes ? &n : nullptr, &e);
    if (synced) {
        synced->clear();
        for (size_t i = 0; i < s.len; i++) synced->emplace_hint(synced->end(), mepc::to_std(s.items[i].key), mepc::to_std(s.items[i].lines));
    }
    if (notes)
        for (size_t i = 0; i < n.len; i++) notes->push_back(mepc::to_std(n.items[i]));
    std::vector<LineEdit> out;
    for (size_t i = 0; i < e.len; i++) {
        LineEdit x;
        x.row = e.items[i].row;
        x.row_end = e.items[i].row_end;
        x.lines = mepc::to_std(e.items[i].lines);
        out.push_back(std::move(x));
    }
    mepml_line_edits_free(&e);
    strlist_free(&n);
    mepml_synced_free(&s);
    return out;
}
inline void IncludeWriteBack(const Block &b, const std::vector<std::string> &code, std::vector<std::string> *file_lines) {
    shim_detail::CBlock c(b, false);
    const shim_detail::Views v(code);
    StrList f = mepc::to_strlist(*file_lines);
    mepml_include_write_back(&c.b, v.data(), v.size(), &f);
    *file_lines = shim_detail::TakeStrs(f);
}
inline std::string IncludeLinesOption(const std::string &spec, int count) {
    Str out = STR_INIT;
    mepml_include_lines_option(mepc::sv(spec), count, &out);
    return shim_detail::Take(out);
}
inline std::string FenceWithOption(const std::string &fence, const std::string &name, const std::string &value) {
    Str out = STR_INIT;
    mepml_fence_with_option(mepc::sv(fence), mepc::sv(name), mepc::sv(value), &out);
    return shim_detail::Take(out);
}
inline std::string SetCodeOptionOnLine(const std::string &line, const std::string &name, const std::string &value) {
    Str out = STR_INIT;
    mepml_set_code_option_on_line(mepc::sv(line), mepc::sv(name), mepc::sv(value), &out);
    return shim_detail::Take(out);
}

inline bool FormatsMatch(const std::string &formats, const std::vector<std::string> &tags) {
    const shim_detail::Views t(tags);
    return mepml_formats_match(mepc::sv(formats), t.data(), t.size());
}
inline const std::vector<std::string> &KnownFormatTags() {
    static const std::vector<std::string> k = [] {
        size_t n = 0;
        const char *const *v = mepml_known_format_tags(&n);
        return NamesOf(v, n);
    }();
    return k;
}
inline std::vector<std::string> ExpandCommands(const std::vector<std::string> &lines,
                                               const std::map<std::string, UserCommand> &commands,
                                               const std::vector<std::string> &tags,
                                               std::vector<std::string> *errors = nullptr) {
    const shim_detail::Views v(lines), t(tags);
    MepmlCommands c = {nullptr, 0, 0};
    shim_detail::CommandsToC(commands, &c);
    StrList e = STRLIST_INIT, out = STRLIST_INIT;
    mepml_expand_commands(v.data(), v.size(), &c, t.data(), t.size(), errors ? &e : nullptr, &out);
    if (errors)
        for (size_t i = 0; i < e.len; i++) errors->push_back(mepc::to_std(e.items[i]));
    strlist_free(&e);
    mepml_commands_free(&c);
    return shim_detail::TakeStrs(out);
}
template <class Lines = std::vector<std::string>>
inline Document ParseForExport(const std::string &file, const Lines &lines, const ReadFileFn &read,
                               const std::vector<std::string> &tags) {
    const shim_detail::Views v(lines), t(tags);
    const MepmlReader r = shim_detail::Reader(read);
    MepmlDocument d;
    mepml_document_init(&d);
    mepml_parse_for_export(mepc::sv(file), v.data(), v.size(), &r, t.data(), t.size(), &d);
    return shim_detail::TakeDoc(d);
}

namespace shim_detail {
inline std::vector<Span> SpansFromC(const MepmlSpans &spans) {
    std::vector<Span> out(spans.len);
    for (size_t i = 0; i < spans.len; i++) {
        const MepmlSpan &c = spans.items[i];
        Span &s = out[i];
        s.line = c.line;
        s.col_start = c.col_start;
        s.col_end = c.col_end;
        s.style = c.style;
        s.markup = c.markup;
        shim_detail::StrFromC(c.replace, &s.replace);
        s.heading_level = c.heading_level;
        shim_detail::StrFromC(c.color, &s.color);
        shim_detail::StrFromC(c.font, &s.font);
        s.font_size = c.font_size;
        shim_detail::StrFromC(c.callout, &s.callout);
        shim_detail::StrFromC(c.target, &s.target);
        s.path = c.path;
        s.source_path = c.source_path;
        s.number = c.number;
        s.block_end = c.block_end;
    }
    return out;
}
}  // namespace shim_detail

inline std::vector<Span> Highlight(const Document &doc, ElementPaths *paths = nullptr, std::vector<int> *block_nodes = nullptr,
                                   const HighlightContext *context = nullptr) {
    shim_detail::CDoc d(doc);
    MepmlElementPaths p;
    mepml_element_paths_init(&p);
    if (paths) shim_detail::PathsToC(*paths, &p);
    MepmlInts nodes = {nullptr, 0, 0};
    MepmlHighlightContext ctx;
    ctx.title_page = false;
    mepml_element_init(&ctx.container);
    if (context) {
        mepml_element_free(&ctx.container);
        shim_detail::ElementToC(context->container, &ctx.container);
        ctx.title_page = context->title_page;
    }
    MepmlSpans spans = {nullptr, 0, 0};
    mepml_highlight(&d.d, paths ? &p : nullptr, block_nodes ? &nodes : nullptr, context ? &ctx : nullptr, &spans);
    if (paths) shim_detail::PathsFromC(p, paths);
    if (block_nodes) block_nodes->assign(nodes.items, nodes.items + nodes.len);
    std::vector<Span> out = shim_detail::SpansFromC(spans);
    mepml_spans_free(&spans);
    std::free(nodes.items);
    mepml_element_free(&ctx.container);
    mepml_element_paths_free(&p);
    return out;
}
inline std::string ElementTreeJson(const Document &doc) {
    shim_detail::CDoc d(doc);
    Str out = STR_INIT;
    mepml_element_tree_json(&d.d, &out);
    return shim_detail::Take(out);
}
inline const std::vector<std::string> &ElementNames() {
    static const std::vector<std::string> k = [] {
        size_t n = 0;
        const char *const *v = mepml_element_names(&n);
        return NamesOf(v, n);
    }();
    return k;
}
inline bool IsBlockElement(const std::string &name) { return mepml_is_block_element(mepc::sv(name)); }

inline bool ResultImagePath(const std::string &text, std::string *path, bool *video = nullptr) {
    // (*path is replaced whenever the line is an \image / \video, even an
    // empty one that answers false; otherwise it is left as it was.)
    Str p = str_from(mepc::sv(*path));
    const bool ok = mepml_result_image_path(mepc::sv(text), &p, video);
    *path = mepc::to_std(p);
    str_free(&p);
    return ok;
}
inline bool IsVideoPath(const std::string &path) { return mepml_is_video_path(mepc::sv(path)); }
inline std::string MarkupBlockTag(const std::string &line) {
    Str out = STR_INIT;
    mepml_markup_block_tag(mepc::sv(line), &out);
    return shim_detail::Take(out);
}
inline int MarkupBlockClose(const std::vector<std::string> &lines, int first) {
    const shim_detail::Views v(lines);
    return mepml_markup_block_close(v.data(), v.size(), first);
}
inline bool IsFigure(const Block &b) {
    shim_detail::CBlock c(b, false);
    return mepml_is_figure(&c.b);
}
inline std::vector<std::string> BlockLabels(const Document &doc) {
    shim_detail::CDoc d(doc);
    StrList out = STRLIST_INIT;
    mepml_block_labels(&d.d, &out);
    return shim_detail::TakeStrs(out);
}

inline std::string InlinePlainText(const std::vector<Inline> &ins) {
    MepmlInlines l = {nullptr, 0, 0};
    shim_detail::InlinesToC(ins, &l);
    Str out = STR_INIT;
    mepml_inline_plain_text(&l, &out);
    mepml_inlines_free(&l);
    return shim_detail::Take(out);
}
inline BibEntryParts BibEntry(const Citation &c) {
    MepmlCitation cc;
    mepml_citation_init(&cc);
    shim_detail::CitationToC(c, &cc);
    MepmlBibEntryParts p = {STR_INIT, STR_INIT, STR_INIT};
    mepml_bib_entry(&cc, &p);
    BibEntryParts out;
    out.lead = mepc::to_std(p.lead);
    out.title = mepc::to_std(p.title);
    out.rest = mepc::to_std(p.rest);
    mepml_bib_entry_parts_free(&p);
    mepml_citation_free(&cc);
    return out;
}
inline std::vector<RenderedLine> RenderToc(const Document &doc, int width) {
    shim_detail::CDoc d(doc);
    MepmlRenderedLines l = {nullptr, 0, 0};
    mepml_render_toc(&d.d, width, &l);
    return shim_detail::TakeRendered(l);
}
inline std::vector<RenderedLine> RenderBibliography(const Document &doc, int width) {
    shim_detail::CDoc d(doc, shim_detail::kCites);  // (its citations and cite order)
    MepmlRenderedLines l = {nullptr, 0, 0};
    mepml_render_bibliography(&d.d, width, &l);
    return shim_detail::TakeRendered(l);
}
inline std::vector<RenderedLine> RenderCaption(const Document &doc, const Block &b, const std::string &label, int width,
                                               bool center) {
    // (The citations its caption cites: the rest of the document is not read.)
    MepmlDocument d;
    mepml_document_init(&d);
    std::vector<const std::string *> keys;
    shim_detail::CitedKeys(b.caption_inlines, &keys);
    shim_detail::CitationsToC(doc, keys, &d);
    shim_detail::CBlock c(b);
    MepmlRenderedLines l = {nullptr, 0, 0};
    mepml_render_caption(&d, &c.b, mepc::sv(label), width, center, &l);
    mepml_document_free(&d);
    return shim_detail::TakeRendered(l);
}
inline std::vector<RenderedLine> RenderAltText(const std::string &alt, int width, bool center) {
    MepmlRenderedLines l = {nullptr, 0, 0};
    mepml_render_alt_text(mepc::sv(alt), width, center, &l);
    return shim_detail::TakeRendered(l);
}

inline std::string CiteLabel(const Document &doc, const std::string &key, bool parenthetical) {
    // (Only the one citation it reads: exporters ask this for every \cite.)
    MepmlDocument d;
    mepml_document_init(&d);
    shim_detail::CitationsToC(doc, {&key}, &d);
    Str out = STR_INIT;
    mepml_cite_label(&d, mepc::sv(key), parenthetical, &out);
    mepml_document_free(&d);
    return shim_detail::Take(out);
}
inline bool ParseColor(const std::string &name, std::uint32_t *rgb) { return mepml_parse_color(mepc::sv(name), rgb); }
inline const std::vector<std::string> &ColorNames() {
    static const std::vector<std::string> k = [] {
        size_t n = 0;
        const char *const *v = mepml_color_names(&n);
        return NamesOf(v, n);
    }();
    return k;
}
inline std::string HeadingSlug(const std::string &title) {
    Str out = STR_INIT;
    mepml_heading_slug(mepc::sv(title), &out);
    return shim_detail::Take(out);
}
inline std::string LinkTarget(const std::string &arg) {
    Str out = STR_INIT;
    mepml_link_target(mepc::sv(arg), &out);
    return shim_detail::Take(out);
}

inline std::string ToHtml(const Document &doc, const HtmlOptions &opts = HtmlOptions()) {
    shim_detail::CDoc d(doc);
    const MepmlHtmlOptions o = shim_detail::HtmlOptionsToC(opts);
    Str out = STR_INIT;
    mepml_to_html(&d.d, &o, &out);
    return shim_detail::Take(out);
}
inline std::string ToSlidesHtml(const Document &doc, const HtmlOptions &opts = HtmlOptions()) {
    shim_detail::CDoc d(doc);
    const MepmlHtmlOptions o = shim_detail::HtmlOptionsToC(opts);
    Str out = STR_INIT;
    mepml_to_slides_html(&d.d, &o, &out);
    return shim_detail::Take(out);
}
inline std::vector<SlideHtml> SlideFragments(const Document &doc, const HtmlOptions &opts = HtmlOptions()) {
    shim_detail::CDoc d(doc);
    const MepmlHtmlOptions o = shim_detail::HtmlOptionsToC(opts);
    MepmlSlideHtmls l = {nullptr, 0, 0};
    mepml_slide_fragments(&d.d, &o, &l);
    std::vector<SlideHtml> out;
    for (size_t i = 0; i < l.len; i++) {
        SlideHtml s;
        s.number = l.items[i].number;
        s.title = mepc::to_std(l.items[i].title);
        s.body = mepc::to_std(l.items[i].body);
        out.push_back(std::move(s));
    }
    mepml_slide_htmls_free(&l);
    return out;
}

inline std::string UserStyleSheetPath() {
    Str out = STR_INIT;
    mepml_user_style_sheet_path(&out);
    return shim_detail::Take(out);
}
inline void LoadStyleSheets(Document *doc, const std::string &file, const ReadFileFn &read) {
    shim_detail::CDoc d(*doc, shim_detail::kHeader | shim_detail::kOwn);  // (its styles)
    const MepmlReader r = shim_detail::Reader(read);
    mepml_load_style_sheets(&d.d, mepc::sv(file), &r);
    doc->c_origin.reset();  // (its sheets change)
    doc->sheets.clear();
    for (size_t i = 0; i < d.d.sheets.len; i++)
        doc->sheets.push_back(d.d.sheets.items[i] ? std::make_shared<style::Sheet>(style::shim_detail::SheetFromC(d.d.sheets.items[i]))
                                                  : nullptr);
}
inline std::vector<std::string> InlineStyleSheets(const Document &doc) {
    shim_detail::CDoc d(doc);
    StrList out = STRLIST_INIT;
    mepml_inline_style_sheets(&d.d, &out);
    return shim_detail::TakeStrs(out);
}
inline std::vector<std::string> ClassNames(const Document &doc) {
    shim_detail::CDoc d(doc);
    StrList out = STRLIST_INIT;
    mepml_class_names(&d.d, &out);
    return shim_detail::TakeStrs(out);
}
inline ClassLook ExportClassLook(const Document &doc, const std::string &name) {
    shim_detail::CDoc d(doc, shim_detail::kHeader | shim_detail::kSheets);  // (its sheets and export tags)
    MepmlClassLook l = {STR_INIT, false, false};
    mepml_export_class_look(&d.d, mepc::sv(name), &l);
    ClassLook out;
    out.color = shim_detail::Take(l.color);
    out.bold = l.bold;
    out.italic = l.italic;
    return out;
}
inline std::vector<std::string> ExportMedia(const Document &doc) {
    shim_detail::CDoc d(doc, shim_detail::kHeader);  // (its export tags)
    StrList out = STRLIST_INIT;
    mepml_export_media(&d.d, &out);
    return shim_detail::TakeStrs(out);
}
inline BoxLook ExportBoxLook(const Document &doc, const std::string &kind) {
    shim_detail::CDoc d(doc, shim_detail::kHeader | shim_detail::kSheets);  // (its sheets and export tags)
    MepmlBoxLook l = {STR_INIT, STR_INIT, STR_INIT, STR_INIT};
    mepml_export_box_look(&d.d, mepc::sv(kind), &l);
    BoxLook out;
    out.label = mepc::to_std(l.label);
    out.color = mepc::to_std(l.color);
    out.tint = mepc::to_std(l.tint);
    out.end = mepc::to_std(l.end);
    mepml_box_look_free(&l);
    return out;
}

class ExportTextStyler {
  public:
    struct Change {
        std::string color;  // "RRGGBB", "" for no change
        int bold = -1, italic = -1;  // 1 / 0 to set, -1 for no change
        bool any() const { return !color.empty() || bold >= 0 || italic >= 0; }
    };
    explicit ExportTextStyler(const Document &doc) {
        shim_detail::CDoc d(doc, shim_detail::kHeader | shim_detail::kSheets);  // (it keeps the sheets and export tags)
        s_ = mepml_export_text_styler_new(&d.d);
    }
    ~ExportTextStyler() { mepml_export_text_styler_free(s_); }
    ExportTextStyler(const ExportTextStyler &) = delete;
    ExportTextStyler &operator=(const ExportTextStyler &) = delete;
    // False without sheets: every call then answers "no change".
    bool active() const { return mepml_export_text_styler_active(s_); }
    Change ForBlock(const Block &b) {
        MepmlBlock c;
        shim_detail::BlockElementToC(b, &c);  // (the block's element is all it reads)
        MepmlStyleChange ch;
        mepml_style_change_init(&ch);
        mepml_export_text_styler_for_block(s_, &c, &ch);
        mepml_block_free(&c);
        return Take(ch);
    }
    Change Enter(const Inline &x) {
        // (The inline's element: its kind and strings, not its children.)
        MepmlInline c;
        mepml_inline_init(&c);
        c.kind = static_cast<MepmlInlineKind>(x.kind);
        str_set(&c.text, mepc::sv(x.text));
        str_set(&c.arg, mepc::sv(x.arg));
        str_set(&c.alt, mepc::sv(x.alt));
        c.number = x.number;
        MepmlStyleChange ch;
        mepml_style_change_init(&ch);
        mepml_export_text_styler_enter(s_, &c, &ch);
        mepml_inline_free(&c);
        return Take(ch);
    }
    void Leave() { mepml_export_text_styler_leave(s_); }

  private:
    static Change Take(MepmlStyleChange &ch) {
        Change out;
        out.color = mepc::take_std(ch.color);
        out.bold = ch.bold;
        out.italic = ch.italic;
        return out;
    }
    MepmlExportTextStyler *s_ = nullptr;
};

inline std::string ExportSheetCss(const Document &doc) {
    shim_detail::CDoc d(doc, shim_detail::kHeader | shim_detail::kSheets);  // (its sheets and export tags)
    Str out = STR_INIT;
    mepml_export_sheet_css(&d.d, &out);
    return shim_detail::Take(out);
}
inline ExportTextLook ExportLookFor(const Document &doc, const std::vector<Element> &chain) {
    shim_detail::CDoc d(doc, shim_detail::kHeader | shim_detail::kSheets);  // (its sheets and export tags)
    shim_detail::CElements els(chain);
    MepmlExportTextLook l = {STR_INIT, false, false, false, 1.0f};
    mepml_export_look_for(&d.d, els.l.items, els.l.len, &l);
    ExportTextLook out;
    out.color = shim_detail::Take(l.color);
    out.bold = l.bold;
    out.italic = l.italic;
    out.underline = l.underline;
    out.font_size = l.font_size;
    return out;
}

inline void CodeExports(const Document &doc, const Block &b, bool *code, bool *results, const std::string &fallback = "both") {
    // (The header lines and options, and the block's options: exporters ask
    // this for every block.)
    MepmlDocument d;
    mepml_document_init(&d);
    shim_detail::AttrsToC(doc.meta, &d.meta);
    shim_detail::OptionsToC(doc.options, &d.options);
    MepmlBlock c;
    mepml_block_init(&c);
    shim_detail::OptionsToC(b.options, &c.options);
    mepml_code_exports(&d, &c, code, results, mepc::sv(fallback));
    mepml_block_free(&c);
    mepml_document_free(&d);
}
inline std::vector<bool> ExportHidden(const Document &doc) {
    shim_detail::CDoc d(doc);
    MepmlBools l = {nullptr, 0, 0};
    mepml_export_hidden(&d.d, &l);
    std::vector<bool> out(l.items, l.items + l.len);
    std::free(l.items);
    return out;
}

inline std::vector<std::pair<int, int>> TableCells(const std::string &line) {
    MepmlIntPairs l = {nullptr, 0, 0};
    mepml_table_cells(mepc::sv(line), &l);
    std::vector<std::pair<int, int>> out;
    for (size_t i = 0; i < l.len; i++) out.emplace_back(l.items[i].first, l.items[i].second);
    std::free(l.items);
    return out;
}

inline std::vector<std::string> FormatResults(const std::string &output, const std::string &format = "") {
    StrList out = STRLIST_INIT;
    mepml_format_results(mepc::sv(output), mepc::sv(format), &out);
    return shim_detail::TakeStrs(out);
}
inline std::string ResultFormatFor(const Block &b) {
    shim_detail::CBlock c(b, false);
    Str out = STR_INIT;
    mepml_result_format_for(&c.b, &out);
    return shim_detail::Take(out);
}
inline std::string ResultFormatFor(const Block &b, const std::string &output) {
    shim_detail::CBlock c(b, false);
    Str out = STR_INIT;
    mepml_result_format_for_output(&c.b, mepc::sv(output), &out);
    return shim_detail::Take(out);
}
inline std::string HtmlResultFragment(const std::string &html) {
    Str out = STR_INIT;
    mepml_html_result_fragment(mepc::sv(html), &out);
    return shim_detail::Take(out);
}
inline void ResultsReplaceRange(const Block &b, int *first, int *last) {
    shim_detail::CBlock c(b, false);
    mepml_results_replace_range(&c.b, first, last);
}

template <class Lines = std::vector<std::string>>
inline std::vector<PresentationPage> PresentationPages(const std::string &file, const Lines &lines,
                                                       const ReadFileFn &read, int wrap_cols = 0) {
    const shim_detail::Views v(lines);
    const MepmlReader r = shim_detail::Reader(read);
    MepmlPresentationPages l = {nullptr, 0, 0};
    mepml_presentation_pages(mepc::sv(file), v.data(), v.size(), &r, wrap_cols, &l);
    std::vector<PresentationPage> out;
    for (size_t i = 0; i < l.len; i++) {
        const MepmlPresentationPage &c = l.items[i];
        PresentationPage p;
        p.number = c.number;
        p.source_line = c.source_line;
        p.source_end = c.source_end;
        p.title = mepc::to_std(c.title);
        p.lines = mepc::to_std(c.lines);
        for (size_t k = 0; k < c.code_blocks.len; k++) p.code_blocks.emplace_back(c.code_blocks.items[k].first, c.code_blocks.items[k].second);
        for (size_t k = 0; k < c.blocks.len; k++) {
            PresentationPage::Shown s;
            s.first = c.blocks.items[k].first;
            s.last = c.blocks.items[k].last;
            s.source_fence = c.blocks.items[k].source_fence;
            s.code = c.blocks.items[k].code;
            s.live = c.blocks.items[k].live;
            s.live_fence = c.blocks.items[k].live_fence;
            p.blocks.push_back(s);
        }
        p.outputs.assign(c.outputs.items, c.outputs.items + c.outputs.len);
        for (size_t k = 0; k < c.alts.len; k++) p.alts.emplace_back(c.alts.items[k].line, mepc::to_std(c.alts.items[k].text));
        out.push_back(std::move(p));
    }
    mepml_presentation_pages_free(&l);
    return out;
}
inline std::vector<std::string> FillProse(const std::string &text, int cols, const std::string &first = "",
                                          const std::string &rest = "") {
    StrList out = STRLIST_INIT;
    mepml_fill_prose(mepc::sv(text), cols, mepc::sv(first), mepc::sv(rest), &out);
    return shim_detail::TakeStrs(out);
}
inline int ProseColumns(const std::string &line) { return mepml_prose_columns(mepc::sv(line)); }

}  // namespace mepml

#endif  // MEP_MEPML_DOC_CXX_H
