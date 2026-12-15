#ifndef MEP_MEPML_STYLE_H
#define MEP_MEPML_STYLE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/str.h"
#include "mepml_element.h"

// mepml style sheets (`.mepss`): docs/mepml-spec/style.md is the
// specification, this its implementation. A sheet is parsed into rules; a
// cascade of sheets computes the style of an element from its path of
// ancestors. Pure -- no editor, no window -- like mepml_doc: every renderer
// (the editor's scan, the presentation view, each export) asks the same
// cascade and draws what it is told.

#ifdef __cplusplus
extern "C" {
#endif

// A colour as a sheet writes it. `theme(Group, #fallback)` stays symbolic:
// an editor resolves the group against its colour scheme, an export takes
// the fallback.
typedef enum MepmlColorKind {
    MEPML_COLOR_NONE,  // transparent / not set
    MEPML_COLOR_RGB,
    MEPML_COLOR_THEME,
} MepmlColorKind;

// mepml_color_init: kind None, alpha 1.
typedef struct MepmlColor {
    MepmlColorKind kind;
    uint32_t rgb;  // 0xRRGGBB: the colour (Rgb), the fallback (Theme, when has_fallback)
    bool has_fallback;
    Str group;    // Theme
    float alpha;  // fade()
} MepmlColor;

void mepml_color_init(MepmlColor *c);
void mepml_color_free(MepmlColor *c);
// *dst (initialized) becomes a copy of *src.
void mepml_color_copy(MepmlColor *dst, const MepmlColor *src);
bool mepml_color_equal(const MepmlColor *a, const MepmlColor *b);

typedef enum MepmlVerticalAlign { MEPML_VALIGN_BASELINE, MEPML_VALIGN_SUPER, MEPML_VALIGN_SUB } MepmlVerticalAlign;
typedef enum MepmlTextAlign { MEPML_TALIGN_LEFT, MEPML_TALIGN_CENTER, MEPML_TALIGN_RIGHT } MepmlTextAlign;

// An element's style once the cascade has run (style.md §6).
// mepml_computed_init: everything off, font_size 1.
typedef struct MepmlComputed {
    // Text.
    bool has_color;  // false: the renderer's own text colour
    MepmlColor color;
    MepmlColor background;
    bool bold, italic;
    bool underline, strike;
    bool has_decoration_color;  // false: the text's colour
    MepmlColor decoration_color;
    float font_size;     // × body text
    Str font_family;     // "" (body), "serif", "sans", "mono"
    StrList font_names;  // named families before the generic one, for exports
    MepmlVerticalAlign vertical_align;
    MepmlTextAlign text_align;
    // Generated text.
    bool has_content;
    Str content;
    // Boxes.
    MepmlColor border_color, border_left_color;
    // Custom properties (`--name`), inherited: sorted by name (mepml_fields_*).
    MepmlAttrs vars;
} MepmlComputed;

void mepml_computed_init(MepmlComputed *c);
void mepml_computed_free(MepmlComputed *c);
// *dst (initialized) becomes a copy of *src.
void mepml_computed_copy(MepmlComputed *dst, const MepmlComputed *src);

typedef struct MepmlComputedList {
    MepmlComputed *items;
    size_t len;
    size_t cap;
} MepmlComputedList;

void mepml_computed_list_free(MepmlComputedList *l);

// One property a sheet may declare: the specification's table (style.md
// §6), which the parser validates against and tooling completes from.
typedef struct MepmlPropertyInfo {
    const char *name;
    bool inherited;
    const char *values;  // what it accepts, for messages and completion
    const char *doc;
} MepmlPropertyInfo;
const MepmlPropertyInfo *mepml_style_properties(size_t *count);

typedef struct MepmlStyleDiagnostic {
    int line, col;  // 0-based, in the sheet's text
    Str message;
} MepmlStyleDiagnostic;

// --- A parsed sheet.

typedef struct MepmlAttrSelector {
    Str name;
    bool has_value;
    Str value;
} MepmlAttrSelector;
// `name[attr=value]`: one step of a selector.
typedef struct MepmlCompound {
    Str name;  // "" for `*` (or none)
    struct {
        MepmlAttrSelector *items;
        size_t len;
        size_t cap;
    } attrs;
    bool child;  // joined to the compound before it by `>` (else a descendant)
} MepmlCompound;
typedef struct MepmlSelector {
    struct {
        MepmlCompound *items;
        size_t len;
        size_t cap;
    } compounds;  // outermost first; the last is the subject
    Str part;     // `::part` on the subject
    int spec_attrs, spec_names;  // specificity
} MepmlSelector;
void mepml_selector_free(MepmlSelector *s);
typedef struct MepmlDeclaration {
    Str property;  // "color", or "--name" for a custom property
    Str value;     // as written, trimmed
    int line, col;
} MepmlDeclaration;
typedef struct MepmlMediaTerm {
    bool negate;
    Str tag;
} MepmlMediaTerm;
typedef struct MepmlRule {
    struct {
        MepmlSelector *items;
        size_t len;
        size_t cap;
    } selectors;
    struct {
        MepmlDeclaration *items;
        size_t len;
        size_t cap;
    } declarations;
    struct {
        MepmlMediaTerm *items;
        size_t len;
        size_t cap;
    } media;  // empty: every medium
    int line;  // where its selectors start (0-based), for messages
} MepmlRule;

// Reference counted (mepml_sheet_retain / _release): a document and every
// cascade that styles with a sheet share it. Never changed once parsed.
typedef struct MepmlSheet {
    int refs;    // < 0: never freed (the default sheet)
    Str origin;  // where it came from (a path, "default"), for messages
    struct {
        MepmlRule *items;
        size_t len;
        size_t cap;
    } rules;
    struct {
        MepmlStyleDiagnostic *items;
        size_t len;
        size_t cap;
    } diagnostics;
} MepmlSheet;

// An empty sheet with one reference (for building one by hand).
MepmlSheet *mepml_sheet_new(void);
const MepmlSheet *mepml_sheet_retain(const MepmlSheet *sheet);
// Frees the sheet with its last reference. NULL is ignored.
void mepml_sheet_release(const MepmlSheet *sheet);

// Never fails: what cannot be understood is dropped and reported
// (diagnostics), and the rest of the sheet stands. One reference.
MepmlSheet *mepml_style_parse(StrView text, StrView origin);

// mep's built-in look (assets/mepml/default.mepss), parsed once.
const MepmlSheet *mepml_style_default_sheet(void);
// Its text.
const char *mepml_style_default_sheet_text(void);

// A colour value: `#rrggbb`, a mepml colour name, `theme(G[, c])`,
// `fade(c, a)`, `none`. False for anything else (*out untouched then).
// *out is initialized.
bool mepml_style_parse_color_value(StrView text, MepmlColor *out);
// A named family as one of the three every renderer has: "serif", "sans"
// or "mono" (`\f(Helvetica, ...)` is sans).
const char *mepml_style_generic_family(StrView family);
// Whether `selector` selects the element at the end of `path` (outermost
// first, `n` long).
bool mepml_style_matches(const MepmlSelector *selector, const MepmlElement *const *path, size_t n);

// --- The cascade.

typedef struct MepmlCascade {
    // Sheets in cascade order: the default first, the document's last.
    // Each holds a reference (mepml_cascade_add_sheet); NULL is skipped.
    struct {
        const MepmlSheet **items;
        size_t len;
        size_t cap;
    } sheets;
    // The renderer's media tags ("editor", "screen" ...).
    StrList media;
} MepmlCascade;

void mepml_cascade_init(MepmlCascade *c);
void mepml_cascade_free(MepmlCascade *c);
// Appends `sheet` (retained; NULL allowed).
void mepml_cascade_add_sheet(MepmlCascade *c, const MepmlSheet *sheet);

// The style of the element at the end of `path` (`n` long), whose
// parent's computed style is `parent` (an initialized MepmlComputed for
// the outermost). *out is initialized here.
void mepml_cascade_compute(const MepmlCascade *c, const MepmlElement *const *path, size_t n, const MepmlComputed *parent,
                           MepmlComputed *out);
// The style of each node of `paths`, parents before children: one
// compute per distinct path. Appended to *out.
void mepml_cascade_compute_all(const MepmlCascade *c, const MepmlElementPaths *paths, MepmlComputedList *out);

// Whether a rule's @media applies to this cascade.
bool mepml_cascade_media_applies(const MepmlCascade *c, const MepmlMediaTerm *terms, size_t n);

// A `content` string with its placeholders filled in: `%n` the number, `%k`
// the kind (or key) as written, `%t` the title, `%%` a percent sign.
// Appended to *out.
void mepml_style_expand_content(StrView content, StrView number, StrView kind, StrView title, Str *out);

#ifdef __cplusplus
}
#endif

#ifdef __cplusplus
// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// The C++ value types stay (mepml_style_cxx.h); a parsed Sheet keeps its C
// sheet, so a cascade converts only the elements and styles of each call.
#include "mepml_style_cxx.h"
#endif

#endif  // MEP_MEPML_STYLE_H
