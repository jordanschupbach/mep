#ifndef MEP_EDITOR_ORG_CARDS_H
#define MEP_EDITOR_ORG_CARDS_H

// Org / Markdown block cards (org-modern style block rendering): the scan
// behind DrawPane's card pass. One `#+begin_X ... #+end_X` block (or a
// Markdown ``` fence) becomes an OrgBlockCard -- a rounded card whose
// header lines are concealed behind a title bar built from the parsed
// pieces, revealed again as raw text the moment the cursor enters it.
// A mepml document's cards are built by its own scan (Editor::MepmlScan)
// into the same record.
//
// Shared with C++ as one struct (C_MIGRATION_PLAN.md, pattern 2): C++
// sees the strings as std::string-shaped fields and `options` as a
// vector-shaped list, with value semantics.

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"
#include "editor_mepml.h"

#ifdef __cplusplus
#include "base/cxx_fields.h"
#define MEP_ORG_CARDS_FIELD(cxx, c) cxx
#else
#define MEP_ORG_CARDS_FIELD(cxx, c) c
#endif

struct EditorState;

// One `:key value` header argument of an org block, with the row it was
// actually written on -- the same key can come from the `#+begin_src`
// line itself or from an affiliated `#+HEADER:` line above it, and the
// title bar draws them all together regardless of which.
typedef struct OrgBlockOption {
#ifdef __cplusplus
    OrgBlockOption();
    OrgBlockOption(std::string_view k, std::string_view v, int r);
    ~OrgBlockOption();
    OrgBlockOption(const OrgBlockOption &other);
    OrgBlockOption &operator=(const OrgBlockOption &other);
    OrgBlockOption(OrgBlockOption &&other) noexcept;
    OrgBlockOption &operator=(OrgBlockOption &&other) noexcept;
#endif
    MEP_ORG_CARDS_FIELD(mep_cxx::StrField, Str) key;    // without the leading colon ("tangle", "exports", "var")
    MEP_ORG_CARDS_FIELD(mep_cxx::StrField, Str) value;  // "" for a bare flag key; quotes stripped
    int row;
} OrgBlockOption;

typedef struct OrgBlockOptions {
    OrgBlockOption *items;
    size_t len, cap;
} OrgBlockOptions;

// One block as the renderer draws it. See DrawPane (ui_pane.cpp) for the
// drawing half, editor_org_scan_block_cards for the scan.
typedef struct OrgBlockCard {
#ifdef __cplusplus
    OrgBlockCard();
    ~OrgBlockCard();
    OrgBlockCard(const OrgBlockCard &other);
    OrgBlockCard &operator=(const OrgBlockCard &other);
    OrgBlockCard(OrgBlockCard &&other) noexcept;
    OrgBlockCard &operator=(OrgBlockCard &&other) noexcept;
#endif
    OrgCardLook look;
    // First affiliated-keyword row (`#+NAME:`/`#+CAPTION:`/`#+HEADER:`/
    // `#+ATTR_*`) attached to this block, or begin_row when it has none.
    int meta_row;
    int begin_row;
    // The `#+end_X` row, or -1 for a block still being typed (no closer
    // yet) -- the card then runs to the end of the buffer's last line and
    // is drawn without a bottom edge, rather than not at all.
    int end_row;
    // Lowercased block word: "src", "example", "quote", "export", ...
    // Only "src" is a code chunk (drawn in the theme's accent); the rest
    // get the same card in a muted outline.
    MEP_ORG_CARDS_FIELD(mep_cxx::StrField, Str) kind;
    bool is_src;
    MEP_ORG_CARDS_FIELD(mep_cxx::StrField, Str) lang;   // src blocks only, as written ("python", "C++")
    MEP_ORG_CARDS_FIELD(mep_cxx::StrField, Str) title;  // #+NAME:/#+CAPTION:/:title value, "" when absent
    // The kind chip's text when it isn't `lang`/`kind` ("Slide 3").
    MEP_ORG_CARDS_FIELD(mep_cxx::StrField, Str) chip;
    MEP_ORG_CARDS_FIELD(mep_cxx::ListField<OrgBlockOption>, OrgBlockOptions) options;
    // Display columns of the block's widest line, counted over every row
    // the card encloses (`#+NAME:`/`#+HEADER:` stack, `#+begin_`, body,
    // `#+end_`) -- not just the body, so a long header arg list can't
    // spill past the card's own right edge on the frame the cursor moves
    // onto it and reveals the raw line. DrawPane sizes the card to
    // max(this, Editor::TextWidth()), clamped to the pane. Codepoints, not
    // bytes, since that's the unit DrawLineFast advances its column grid by.
    int content_cols;
    // No title bar and no floor: every row from begin_row to end_row is
    // content, drawn over a plain wash (a mepml document header -- its
    // `//?` lines are rendered in place, see Editor::MepmlScan).
    bool bare;
    // No card at all -- no title bar, wash or outline: its content is
    // drawn as it is, its header and floor rows left empty (a block's
    // output on a presented mepml slide, mepml::PresentationPage::outputs).
    bool plain;
    // A mepml box that ends with a mark (a proof's tombstone, or whatever
    // a style sheet gives its `::end`): the row of its `)` stays, for it.
    bool end_mark;
    // A mepml block whose program is running in a terminal inside its
    // results (Editor::MepmlTerminalStart): the bar shows a stop button.
    int term_run;
    // A mepml card's own fold (Editor::RecomputeMepmlFolds): the row it
    // starts on, or -1 when the card has none. Closed, the card collapses
    // to its title bar on that row instead of dropping to plain text, and
    // the bar carries a minimize/restore button toggling it.
    int fold_row;
} OrgBlockCard;

typedef struct OrgBlockCardList {
    OrgBlockCard *items;
    size_t len, cap;
} OrgBlockCardList;

#undef MEP_ORG_CARDS_FIELD

#ifdef __cplusplus
extern "C" {
#endif

void org_block_option_init(OrgBlockOption *o);
void org_block_option_free(OrgBlockOption *o);
void org_block_option_copy(OrgBlockOption *dst, const OrgBlockOption *src);
void org_block_option_move(OrgBlockOption *dst, OrgBlockOption *src);
void org_block_options_free(OrgBlockOptions *list);
// Replaces *dst with copies of src's options.
void org_block_options_copy(OrgBlockOptions *dst, const OrgBlockOptions *src);

void org_block_card_init(OrgBlockCard *card);
void org_block_card_free(OrgBlockCard *card);
void org_block_card_copy(OrgBlockCard *dst, const OrgBlockCard *src);
void org_block_card_move(OrgBlockCard *dst, OrgBlockCard *src);
void org_block_cards_free(OrgBlockCardList *list);

// An affiliated keyword line (`#+NAME: fib`, `#+header: :var x=1`): `key`
// uppercased, `value` the text after the colon, trimmed. Both replaced.
bool editor_org_parse_affiliated(StrView line, Str *key, Str *value);
// `:key value` header args into display options: any spacing and case,
// values with spaces (a value runs to the next `:key` token), quotes
// stripped, bare `:flag`s. A repeated key replaces its earlier value
// (and row), except `:var`, which accumulates.
void editor_org_parse_header_args(StrView args, int row, OrgBlockOptions *out);
// `#+begin_<word>` / `#+end_<word>`, case- and indent-insensitively:
// `word` lowercased, `rest` whatever follows it (from its first non-blank).
bool editor_org_parse_block_marker(StrView line, bool *is_begin, Str *word, Str *rest);

// A Markdown code fence's opener: up to three spaces, then three or more
// ` or ~ (a backtick fence's info string has no backtick). `fence` the
// marks, `info` what follows them.
bool editor_md_fence_open(StrView line, Str *fence, Str *info);
// ... and its closer: the same character, at least as many, nothing else.
bool editor_md_fence_close(StrView line, StrView fence);
// The language of a fence's info string: its first word, with a
// mepml-style `{lang, opts}` or `{opts}` brace group read past.
StrView editor_md_fence_lang(StrView info);

// What kind of document a card scan reads.
typedef enum EditorCardScanKind { EDITOR_CARDS_ORG, EDITOR_CARDS_MARKDOWN } EditorCardScanKind;

// Scans `n` lines for block cards (appended to *out), their looks from the
// document sheets (editor_mepml_doc_card_look). `rmd_notebook`: an .Rmd
// notebook's knitr chunks are drawn as notebook cells, so get no card.
void editor_org_scan_block_cards(struct EditorState *editor, const StrView *lines, size_t n, EditorCardScanKind kind,
                                 bool rmd_notebook, OrgBlockCardList *out);

#ifdef __cplusplus
}

inline OrgBlockOption::OrgBlockOption() { org_block_option_init(this); }
inline OrgBlockOption::OrgBlockOption(std::string_view k, std::string_view v, int r) : OrgBlockOption() {
    key = k;
    value = v;
    row = r;
}
inline OrgBlockOption::~OrgBlockOption() { org_block_option_free(this); }
inline OrgBlockOption::OrgBlockOption(const OrgBlockOption &other) : OrgBlockOption() { org_block_option_copy(this, &other); }
inline OrgBlockOption &OrgBlockOption::operator=(const OrgBlockOption &other) {
    org_block_option_copy(this, &other);
    return *this;
}
inline OrgBlockOption::OrgBlockOption(OrgBlockOption &&other) noexcept : OrgBlockOption() { org_block_option_move(this, &other); }
inline OrgBlockOption &OrgBlockOption::operator=(OrgBlockOption &&other) noexcept {
    org_block_option_move(this, &other);
    return *this;
}

inline OrgBlockCard::OrgBlockCard() { org_block_card_init(this); }
inline OrgBlockCard::~OrgBlockCard() { org_block_card_free(this); }
inline OrgBlockCard::OrgBlockCard(const OrgBlockCard &other) : OrgBlockCard() { org_block_card_copy(this, &other); }
inline OrgBlockCard &OrgBlockCard::operator=(const OrgBlockCard &other) {
    org_block_card_copy(this, &other);
    return *this;
}
inline OrgBlockCard::OrgBlockCard(OrgBlockCard &&other) noexcept : OrgBlockCard() { org_block_card_move(this, &other); }
inline OrgBlockCard &OrgBlockCard::operator=(OrgBlockCard &&other) noexcept {
    org_block_card_move(this, &other);
    return *this;
}

static_assert(sizeof(mep_cxx::ListField<OrgBlockOption>) == sizeof(OrgBlockOptions), "options layout");
#endif

#endif
