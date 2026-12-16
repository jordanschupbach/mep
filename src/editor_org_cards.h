#ifndef MEP_EDITOR_ORG_CARDS_H
#define MEP_EDITOR_ORG_CARDS_H

// Org / Markdown block cards (org-modern style block rendering): the scan
// behind DrawPane's card pass. One `#+begin_X ... #+end_X` block (or a
// Markdown ``` fence) becomes an OrgBlockCard -- a rounded card whose
// header lines are concealed behind a title bar built from the parsed
// pieces, revealed again as raw text the moment the cursor enters it.
// A mepml document's cards are built by its own scan (ed_mepml_scan)
// into the same record.

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"
#include "editor_mepml.h"



struct EditorState;

// One `:key value` header argument of an org block, with the row it was
// actually written on -- the same key can come from the `#+begin_src`
// line itself or from an affiliated `#+HEADER:` line above it, and the
// title bar draws them all together regardless of which.
typedef struct OrgBlockOption {
    Str key;    // without the leading colon ("tangle", "exports", "var")
    Str value;  // "" for a bare flag key; quotes stripped
    int row;
} OrgBlockOption;

typedef struct OrgBlockOptions {
    OrgBlockOption *items;
    size_t len, cap;
} OrgBlockOptions;

// One block as the renderer draws it. See DrawPane (pure_c/ui_pane_3.c) for the
// drawing half, editor_org_scan_block_cards for the scan.
typedef struct OrgBlockCard {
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
    Str kind;
    bool is_src;
    Str lang;   // src blocks only, as written ("python", "C++")
    Str title;  // #+NAME:/#+CAPTION:/:title value, "" when absent
    // The kind chip's text when it isn't `lang`/`kind` ("Slide 3").
    Str chip;
    OrgBlockOptions options;
    // Display columns of the block's widest line, counted over every row
    // the card encloses (`#+NAME:`/`#+HEADER:` stack, `#+begin_`, body,
    // `#+end_`) -- not just the body, so a long header arg list can't
    // spill past the card's own right edge on the frame the cursor moves
    // onto it and reveals the raw line. DrawPane sizes the card to
    // max(this, ed_text_width()), clamped to the pane. Codepoints, not
    // bytes, since that's the unit DrawLineFast advances its column grid by.
    int content_cols;
    // No title bar and no floor: every row from begin_row to end_row is
    // content, drawn over a plain wash (a mepml document header -- its
    // `//?` lines are rendered in place, see ed_mepml_scan).
    bool bare;
    // No card at all -- no title bar, wash or outline: its content is
    // drawn as it is, its header and floor rows left empty (a block's
    // output on a presented mepml slide, mepml::PresentationPage::outputs).
    bool plain;
    // A mepml box that ends with a mark (a proof's tombstone, or whatever
    // a style sheet gives its `::end`): the row of its `)` stays, for it.
    bool end_mark;
    // A mepml block whose program is running in a terminal inside its
    // results (editor_mepml_terminal_start): the bar shows a stop button.
    int term_run;
    // A mepml card's own fold (ed_recompute_mepml_folds): the row it
    // starts on, or -1 when the card has none. Closed, the card collapses
    // to its title bar on that row instead of dropping to plain text, and
    // the bar carries a minimize/restore button toggling it.
    int fold_row;
} OrgBlockCard;

typedef struct OrgBlockCardList {
    OrgBlockCard *items;
    size_t len, cap;
} OrgBlockCardList;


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

#endif
