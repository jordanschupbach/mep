#ifndef MEP_MATH_TEX_H
#define MEP_MATH_TEX_H

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

// --- Mini LaTeX math parsing -----------------------------------------------
//
// The front half of mep's from-scratch, intentionally small LaTeX-math
// typesetter: the part that turns the source of a \(..\)/\[..\]/$..$/$$..$$
// span (which html_doc.cpp's ExtractMathSpans has already pulled out of
// org-mode's -- or any other MathJax-targeting page's -- exported HTML into
// a synthetic <math> DOM node) into a tree, plus the atom-class rules that
// decide how much air goes between its pieces.
//
// The *back* half -- turning this tree into glyph runs, bars and stretched
// delimiters -- stays in main.cpp, because it needs real font metrics
// (MeasureTextEx against the baked math faces) that this file deliberately
// has no access to. That split is also what makes everything here testable:
// the tree and the spacing are pure functions of the source text, and
// mep-math-tex-test pins them.
//
// Not real TeX math typesetting, and the exclusions are worth naming: no
// italic-correction or kerning tables, no line breaking inside an
// expression, no \newcommand, and no alignment across the rows of an
// `align` environment (each row is set independently). What it does cover
// -- symbols, scripts with real style tracking, fractions, radicals,
// stretchy \left..\right fences, big operators with limits, accents,
// matrix/cases environments and the TeXbook's inter-atom spacing -- is
// enough that a MathJax-targeting page reads as typeset mathematics rather
// than as raw `\alpha^2 + \beta^2` source text.

#ifdef __cplusplus
extern "C" {
#endif

typedef enum TexMathKind {
    TEX_MATH_TEXT,     // one literal glyph (or, for a function name, one letter of it)
    TEX_MATH_ROW,      // a left-to-right sequence, in `children`
    TEX_MATH_FRAC,     // children = [numerator, denominator]
    TEX_MATH_SQRT,     // children = [radicand]
    TEX_MATH_SPACE,    // explicit glue, `space_em` wide
    TEX_MATH_FENCED,   // children[0] wrapped in `open_delim`/`close_delim`, stretched to fit
    TEX_MATH_ACCENT,   // `accent` drawn over (or under) children[0]
    TEX_MATH_MATRIX,   // `cells`, row-major, `cols` per row
    TEX_MATH_PHANTOM,  // children[0]'s box, reserved but not drawn
} TexMathKind;

// TeX's atom classes -- what an atom *is*, which is what decides how much
// air goes around it (see tex_math_atom_space_units). Set at parse time
// rather than guessed from the glyph afterwards: by then a symbol is UTF-8
// bytes, and its LaTeX name -- the thing that actually said "this is a
// relation" -- is gone.
typedef enum TexMathClass {
    TEX_MATH_ORD,
    TEX_MATH_OP,
    TEX_MATH_BIN,
    TEX_MATH_REL,
    TEX_MATH_OPEN,
    TEX_MATH_CLOSE,
    TEX_MATH_PUNCT,
    TEX_MATH_INNER,
} TexMathClass;

// Which face a Text atom is set in. Italic is the default because a bare
// variable slants in math mode; everything that is not a variable (digits,
// operators, symbols, \text and \mathrm runs, function names) says so.
typedef enum TexMathFace {
    TEX_MATH_ITALIC,
    TEX_MATH_UPRIGHT,
    TEX_MATH_BOLD,
    TEX_MATH_BOLD_ITALIC,
    TEX_MATH_MONO,
    TEX_MATH_SANS,
} TexMathFace;

typedef struct TexMathNode TexMathNode;
typedef struct TexMathNodeList {
    TexMathNode *items;
    size_t len, cap;
} TexMathNodeList;

// One node in a parsed (but not yet laid-out) math expression tree. A
// zeroed node is an empty italic Ord Text atom -- except `frac_bar`, which
// tex_math_node_init sets (a Frac draws its rule unless \binom/\atop says
// otherwise).
struct TexMathNode {
    TexMathKind kind;
    TexMathClass cls;  // this atom's TeX class, for inter-atom spacing
    float space_em;    // Space kind only: width in ems (negative for \!)
    Str text;          // Text kind only: literal glyph(s) to draw
    TexMathFace face;  // Text kind only

    // A big operator (\sum, \int, \bigcup, ...): drawn oversized in display
    // style. `limits_above` is the half of that which is not about size --
    // whether this atom's scripts stack over/under it in display style
    // (\sum, \lim) or sit beside it (\int) -- so a multi-letter operator
    // name like \lim can set it without also being scaled up.
    bool big_op;
    bool limits_above;
    // Scripts that stack over/under this atom in every style, not just
    // display: \underbrace's label, \overset's annotation.
    bool limits_always;

    Str open_delim, close_delim;  // Fenced: either may be empty (`\left.`)

    Str accent;           // Accent: the mark to draw
    bool accent_below;    // \underline et al rather than \hat et al
    bool accent_stretch;  // \overline/\widehat: as wide as the base, not one glyph
    bool accent_brace;    // \overbrace/\underbrace: a horizontal curly brace, not a rule

    bool frac_bar;  // Frac: \binom and \atop stack with no rule

    TexMathNodeList cells;  // Matrix: the entries, row-major
    int cols;               // Matrix: entries per row
    bool cells_left_align;  // Matrix: `cases`/`aligned` rather than `pmatrix`
    bool cells_pair_align;  // Matrix: amsmath's `aligned` columns, alternately right and left

    TexMathNodeList children;  // see TexMathKind for each kind's meaning
    TexMathNodeList sup;       // trailing ^{...} attached to *this* node, 0 or 1 element (itself Row-kind)
    TexMathNodeList sub;       // trailing _{...} attached to *this* node, 0 or 1 element (itself Row-kind)
};

/** @brief A default node: an empty italic Ord Text atom with `frac_bar` set. */
void tex_math_node_init(TexMathNode *n);
/** @brief Frees everything `n` owns (its strings and its whole subtree). */
void tex_math_node_free(TexMathNode *n);

/**
 * @brief Parses one math span's raw LaTeX source into a tree.
 * @param latex The source, with its \\(..\\)/$..$ delimiters already stripped.
 * @return The parsed row (free with tex_math_node_free). Always succeeds: an unknown command
 * degrades to its own name as literal text rather than failing, the same tolerance the rest of
 * the HTML renderer has.
 */
TexMathNode tex_math_parse(StrView latex);

/**
 * @brief The space TeX puts between two adjacent atoms, in eighteenths of an em.
 * @param left The left atom's class.
 * @param right The right atom's class.
 * @param script_style True in script/scriptscript style, where TeX drops the table's
 * parenthesized entries (all the Bin/Rel/Punct/Inner spacing) entirely.
 * @return 0 (none), 3 (thin), 4 (medium) or 5 (thick).
 */
int tex_math_atom_space_units(TexMathClass left, TexMathClass right, bool script_style);

/**
 * @brief Reclassifies the Bin atoms in a row that are really unary signs, per TeX's own rules.
 * @param kinds The row's terms' kinds (`n` of them).
 * @param cls In: the terms' own classes; out: one class per term, with unary Bins demoted to Ord.
 */
void tex_math_reclassify_row(const TexMathKind *kinds, TexMathClass *cls, size_t n);

/** @brief tex_math_reclassify_row over a row's terms: writes `n` classes to `out`. */
void tex_math_row_classes(const TexMathNode *terms, size_t n, TexMathClass *out);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// The C++ tree type stays (main.cpp's typesetter and math_tex_test.cpp walk
// it); ParseTexMath converts the C tree into it.
#include <string>
#include <vector>

#include "base/cxx_shim.h"

// The C enums above, as the C++ callers spell them (same values, in the
// same order, so a static_cast converts).
enum class MathKind {
    Text,     // one literal glyph (or, for a function name, one letter of it)
    Row,      // a left-to-right sequence, in `children`
    Frac,     // children = [numerator, denominator]
    Sqrt,     // children = [radicand]
    Space,    // explicit glue, `space_em` wide
    Fenced,   // children[0] wrapped in `open_delim`/`close_delim`, stretched to fit
    Accent,   // `accent` drawn over (or under) children[0]
    Matrix,   // `cells`, row-major, `cols` per row
    Phantom,  // children[0]'s box, reserved but not drawn
};

enum class MathClass { Ord, Op, Bin, Rel, Open, Close, Punct, Inner };

enum class MathFace { Italic, Upright, Bold, BoldItalic, Mono, Sans };

// One node in a parsed (but not yet laid-out) math expression tree. A
// std::vector<MathNode> member on a type that also contains MathNode
// members is fine in C++17 (vector supports incomplete element types) --
// no indirection/unique_ptr needed for this self-referential shape.
struct MathNode {
    MathKind kind = MathKind::Text;
    MathClass cls = MathClass::Ord;  // this atom's TeX class, for inter-atom spacing
    float space_em = 0;              // Space kind only: width in ems (negative for \!)
    std::string text;                // Text kind only: literal glyph(s) to draw
    MathFace face = MathFace::Italic;  // Text kind only

    // A big operator (\sum, \int, \bigcup, ...): drawn oversized in display
    // style. `limits_above` is the half of that which is not about size --
    // whether this atom's scripts stack over/under it in display style
    // (\sum, \lim) or sit beside it (\int) -- so a multi-letter operator
    // name like \lim can set it without also being scaled up.
    bool big_op = false;
    bool limits_above = false;
    // Scripts that stack over/under this atom in every style, not just
    // display: \underbrace's label, \overset's annotation.
    bool limits_always = false;

    std::string open_delim, close_delim;  // Fenced: either may be empty (`\left.`)

    std::string accent;           // Accent: the mark to draw
    bool accent_below = false;    // \underline et al rather than \hat et al
    bool accent_stretch = false;  // \overline/\widehat: as wide as the base, not one glyph
    bool accent_brace = false;    // \overbrace/\underbrace: a horizontal curly brace, not a rule

    bool frac_bar = true;  // Frac: \binom and \atop stack with no rule

    std::vector<MathNode> cells;    // Matrix: the entries, row-major
    int cols = 0;                   // Matrix: entries per row
    bool cells_left_align = false;  // Matrix: `cases`/`aligned` rather than `pmatrix`
    bool cells_pair_align = false;  // Matrix: amsmath's `aligned` columns, alternately right and left

    std::vector<MathNode> children;  // see MathKind for each kind's meaning
    std::vector<MathNode> sup;       // trailing ^{...} attached to *this* node, 0 or 1 element (itself Row-kind)
    std::vector<MathNode> sub;       // trailing _{...} attached to *this* node, 0 or 1 element (itself Row-kind)
};


namespace math_tex_shim {
inline MathNode FromC(const TexMathNode &c);
inline void FromCList(const TexMathNodeList &l, std::vector<MathNode> &out) {
    out.reserve(l.len);
    for (size_t k = 0; k < l.len; k++) out.push_back(FromC(l.items[k]));
}
inline MathNode FromC(const TexMathNode &c) {
    MathNode n;
    n.kind = static_cast<MathKind>(c.kind);
    n.cls = static_cast<MathClass>(c.cls);
    n.space_em = c.space_em;
    n.text = mepc::to_std(c.text);
    n.face = static_cast<MathFace>(c.face);
    n.big_op = c.big_op;
    n.limits_above = c.limits_above;
    n.limits_always = c.limits_always;
    n.open_delim = mepc::to_std(c.open_delim);
    n.close_delim = mepc::to_std(c.close_delim);
    n.accent = mepc::to_std(c.accent);
    n.accent_below = c.accent_below;
    n.accent_stretch = c.accent_stretch;
    n.accent_brace = c.accent_brace;
    n.frac_bar = c.frac_bar;
    FromCList(c.cells, n.cells);
    n.cols = c.cols;
    n.cells_left_align = c.cells_left_align;
    n.cells_pair_align = c.cells_pair_align;
    FromCList(c.children, n.children);
    FromCList(c.sup, n.sup);
    FromCList(c.sub, n.sub);
    return n;
}
}  // namespace math_tex_shim

inline MathNode ParseTexMath(const std::string &latex) {
    TexMathNode c = tex_math_parse(mepc::sv(latex));
    MathNode n = math_tex_shim::FromC(c);
    tex_math_node_free(&c);
    return n;
}

inline int MathAtomSpaceUnits(MathClass left, MathClass right, bool script_style) {
    return tex_math_atom_space_units(static_cast<TexMathClass>(left), static_cast<TexMathClass>(right), script_style);
}

inline int MathAtomSpaceUnits(MathClass left, MathClass right) { return MathAtomSpaceUnits(left, right, false); }

inline std::vector<MathClass> MathRowClasses(const std::vector<MathNode> &terms) {
    std::vector<TexMathKind> kinds;
    std::vector<TexMathClass> cls;
    kinds.reserve(terms.size());
    cls.reserve(terms.size());
    for (const MathNode &t : terms) {
        kinds.push_back(static_cast<TexMathKind>(t.kind));
        cls.push_back(static_cast<TexMathClass>(t.cls));
    }
    tex_math_reclassify_row(kinds.data(), cls.data(), terms.size());
    std::vector<MathClass> out;
    out.reserve(cls.size());
    for (TexMathClass c : cls) out.push_back(static_cast<MathClass>(c));
    return out;
}
#endif

#endif
