#include "math_tex.h"

#include <ctype.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"

// Appends one Unicode codepoint as UTF-8. A local copy of the same
// four-line encoder the editor exposes: pulling in editor.h for it would
// drag the whole editor -- pdf/office/sheet/gfx headers included -- into a
// module whose entire point is being a leaf that a test can link on its
// own.
static void MathUtf8(Str *out, int cp) {
    if (cp < 0x80) {
        str_push(out, (char)cp);
    } else if (cp < 0x800) {
        str_push(out, (char)(0xc0 | (cp >> 6)));
        str_push(out, (char)(0x80 | (cp & 0x3f)));
    } else if (cp < 0x10000) {
        str_push(out, (char)(0xe0 | (cp >> 12)));
        str_push(out, (char)(0x80 | ((cp >> 6) & 0x3f)));
        str_push(out, (char)(0x80 | (cp & 0x3f)));
    } else {
        str_push(out, (char)(0xf0 | (cp >> 18)));
        str_push(out, (char)(0x80 | ((cp >> 12) & 0x3f)));
        str_push(out, (char)(0x80 | ((cp >> 6) & 0x3f)));
        str_push(out, (char)(0x80 | (cp & 0x3f)));
    }
}

// One symbol command's expansion: the Unicode codepoint it draws as, and
// the TeX atom class that decides how much air goes around it. Every
// codepoint listed here must also be in ui_text.c's ui_math_codepoints or
// ui_state.h's kMathSerifCodepoints (the baked glyph sets) or it draws as a
// missing-glyph box.
typedef struct MathSymbol {
    const char *name;
    int cp;
    TexMathClass cls;
} MathSymbol;

#define ORD TEX_MATH_ORD
#define OP TEX_MATH_OP
#define BIN TEX_MATH_BIN
#define REL TEX_MATH_REL
#define OPEN TEX_MATH_OPEN
#define CLOSE TEX_MATH_CLOSE

static const MathSymbol kSymbols[] = {
    // --- Greek, lower and upper. Ordinary atoms, every one of them.
    {"alpha", 0x3b1, ORD},      {"beta", 0x3b2, ORD},
    {"gamma", 0x3b3, ORD},      {"delta", 0x3b4, ORD},
    {"epsilon", 0x3b5, ORD},    {"varepsilon", 0x3b5, ORD},
    {"zeta", 0x3b6, ORD},       {"eta", 0x3b7, ORD},
    {"theta", 0x3b8, ORD},      {"vartheta", 0x3d1, ORD},
    {"iota", 0x3b9, ORD},       {"kappa", 0x3ba, ORD},
    {"lambda", 0x3bb, ORD},     {"mu", 0x3bc, ORD},
    {"nu", 0x3bd, ORD},         {"xi", 0x3be, ORD},
    {"omicron", 0x3bf, ORD},    {"pi", 0x3c0, ORD},
    {"varpi", 0x3d6, ORD},      {"rho", 0x3c1, ORD},
    {"varrho", 0x3c1, ORD},     {"sigma", 0x3c3, ORD},
    {"varsigma", 0x3c2, ORD},   {"tau", 0x3c4, ORD},
    {"upsilon", 0x3c5, ORD},    {"phi", 0x3c6, ORD},
    {"varphi", 0x3c6, ORD},     {"chi", 0x3c7, ORD},
    {"psi", 0x3c8, ORD},        {"omega", 0x3c9, ORD},
    {"Gamma", 0x393, ORD},      {"Delta", 0x394, ORD},
    {"Theta", 0x398, ORD},      {"Lambda", 0x39b, ORD},
    {"Xi", 0x39e, ORD},         {"Pi", 0x3a0, ORD},
    {"Sigma", 0x3a3, ORD},      {"Upsilon", 0x3a5, ORD},
    {"Phi", 0x3a6, ORD},        {"Psi", 0x3a8, ORD},
    {"Omega", 0x3a9, ORD},

    // --- Binary operators.
    {"times", 0xd7, BIN},       {"div", 0xf7, BIN},
    {"pm", 0xb1, BIN},          {"mp", 0x2213, BIN},
    {"cdot", 0xb7, BIN},        {"circ", 0x2218, BIN},
    {"bullet", 0x2219, BIN},    {"ast", 0x2a, BIN},
    {"star", 0x22c6, BIN},      {"diamond", 0x22c4, BIN},
    {"otimes", 0x2297, BIN},    {"oplus", 0x2295, BIN},
    {"ominus", 0x2296, BIN},    {"oslash", 0x2298, BIN},
    {"odot", 0x2299, BIN},      {"cup", 0x222a, BIN},
    {"cap", 0x2229, BIN},       {"sqcup", 0x2294, BIN},
    {"sqcap", 0x2293, BIN},     {"uplus", 0x228e, BIN},
    {"wedge", 0x2227, BIN},     {"land", 0x2227, BIN},
    {"vee", 0x2228, BIN},       {"lor", 0x2228, BIN},
    {"setminus", 0x5c, BIN},
    {"triangleleft", 0x25c1, BIN}, {"triangleright", 0x25b7, BIN},

    // --- Relations.
    {"leq", 0x2264, REL},       {"le", 0x2264, REL},
    {"geq", 0x2265, REL},       {"ge", 0x2265, REL},
    {"neq", 0x2260, REL},       {"ne", 0x2260, REL},
    {"approx", 0x2248, REL},    {"equiv", 0x2261, REL},
    {"sim", 0x223c, REL},       {"simeq", 0x2243, REL},
    {"cong", 0x2245, REL},      {"asymp", 0x224d, REL},
    {"propto", 0x221d, REL},
    {"ll", 0x226a, REL},
    {"gg", 0x226b, REL},        {"prec", 0x227a, REL},
    {"succ", 0x227b, REL},
    {"in", 0x2208, REL},
    {"notin", 0x2209, REL},     {"ni", 0x220b, REL},
    {"subset", 0x2282, REL},    {"subseteq", 0x2286, REL},
    {"supset", 0x2283, REL},    {"supseteq", 0x2287, REL},
    {"nsubseteq", 0x2288, REL}, {"sqsubseteq", 0x2291, REL},
    {"sqsupseteq", 0x2292, REL},
    {"vdash", 0x22a2, REL},     {"dashv", 0x22a3, REL},
    {"perp", 0x22a5, REL},      {"parallel", 0x2225, REL},
    {"mid", 0x2223, REL},       {"nmid", 0x2224, REL},
    {"coloneqq", 0x2254, REL},

    // --- Arrows (relations, all of them).
    {"to", 0x2192, REL},              {"rightarrow", 0x2192, REL},
    {"gets", 0x2190, REL},            {"leftarrow", 0x2190, REL},
    {"leftrightarrow", 0x2194, REL},  {"Rightarrow", 0x21d2, REL},
    {"Leftarrow", 0x21d0, REL},       {"Leftrightarrow", 0x21d4, REL},
    {"iff", 0x21d4, REL},             {"mapsto", 0x21a6, REL},
    {"hookrightarrow", 0x21aa, REL},  {"hookleftarrow", 0x21a9, REL},
    {"longrightarrow", 0x27f6, REL},  {"longleftarrow", 0x27f5, REL},
    {"longleftrightarrow", 0x27f7, REL}, {"Longrightarrow", 0x21d2, REL},
    {"Longleftarrow", 0x21d0, REL},   {"Longleftrightarrow", 0x21d4, REL},
    {"implies", 0x21d2, REL},         {"impliedby", 0x21d0, REL},
    {"uparrow", 0x2191, REL},         {"downarrow", 0x2193, REL},
    {"updownarrow", 0x2195, REL},     {"nearrow", 0x2197, REL},
    {"searrow", 0x2198, REL},         {"swarrow", 0x2199, REL},
    {"nwarrow", 0x2196, REL},

    // --- Big operators. Sized up in display style; the ones whose
    // limits go over/under rather than beside are marked in kLimitsAbove.
    {"sum", 0x2211, OP},        {"prod", 0x220f, OP},
    {"coprod", 0x2210, OP},     {"int", 0x222b, OP},
    {"bigcup", 0x22c3, OP},     {"bigcap", 0x22c2, OP},
    {"bigoplus", 0x2295, OP},   {"bigotimes", 0x2297, OP},
    {"bigvee", 0x2228, OP},     {"bigwedge", 0x2227, OP},

    // --- Delimiters that are their own command.
    {"lfloor", 0x230a, OPEN},   {"rfloor", 0x230b, CLOSE},
    {"lceil", 0x2308, OPEN},    {"rceil", 0x2309, CLOSE},
    {"langle", 0x27e8, OPEN},   {"rangle", 0x27e9, CLOSE},
    {"lbrace", 0x7b, OPEN},     {"rbrace", 0x7d, CLOSE},
    {"lbrack", 0x5b, OPEN},     {"rbrack", 0x5d, CLOSE},
    {"vert", 0x7c, ORD},        {"Vert", 0x2016, ORD},
    {"lvert", 0x7c, OPEN},      {"rvert", 0x7c, CLOSE},
    {"lVert", 0x2016, OPEN},    {"rVert", 0x2016, CLOSE},
    {"backslash", 0x5c, ORD},

    // --- Everything else: ordinary atoms.
    {"infty", 0x221e, ORD},     {"partial", 0x2202, ORD},
    {"nabla", 0x2207, ORD},     {"forall", 0x2200, ORD},
    {"exists", 0x2203, ORD},    {"neg", 0xac, ORD},
    {"lnot", 0xac, ORD},        {"emptyset", 0x2205, ORD},
    {"varnothing", 0x2205, ORD}, {"complement", 0x2201, ORD},
    {"top", 0x22a4, ORD},       {"bot", 0x22a5, ORD},
    {"triangle", 0x25b3, ORD},
    {"square", 0x25a1, ORD},    {"Box", 0x25a1, ORD},
    {"hbar", 0x127, ORD},       {"ell", 0x2113, ORD},
    {"aleph", 0x5d0, ORD},
    {"degree", 0xb0, ORD},      {"prime", 0x2032, ORD},
    {"dagger", 0x2020, ORD},    {"ddagger", 0x2021, ORD},
    {"surd", 0x221a, ORD},      {"checkmark", 0x2713, ORD},
    {"flat", 0x266d, ORD},      {"sharp", 0x266f, ORD},
    {"spadesuit", 0x2660, ORD},
    {"clubsuit", 0x2663, ORD},  {"S", 0xa7, ORD},
    {"P", 0xb6, ORD},           {"pounds", 0xa3, ORD},
    {"copyright", 0xa9, ORD},
    {"cdots", 0x22ef, ORD},     {"ldots", 0x2026, ORD},
    {"dots", 0x2026, ORD},      {"dotsb", 0x22ef, ORD},
    {"vdots", 0x22ee, ORD},     {"ddots", 0x22f1, ORD},
    {"therefore", 0x2234, ORD}, {"because", 0x2235, ORD},
};

#undef ORD
#undef OP
#undef BIN
#undef REL
#undef OPEN
#undef CLOSE

static const MathSymbol *FindSymbol(StrView name) {
    for (size_t k = 0; k < sizeof kSymbols / sizeof kSymbols[0]; k++)
        if (sv_eq_cstr(name, kSymbols[k].name)) return &kSymbols[k];
    return NULL;
}

static bool InNames(StrView name, const char *const *names, size_t count) {
    for (size_t k = 0; k < count; k++)
        if (sv_eq_cstr(name, names[k])) return true;
    return false;
}

// The big operators whose scripts stack over and under them in display
// style. \int and friends are big too, but their limits sit beside them --
// which is why this is a set of its own rather than "everything of class
// Op".
static bool LimitsAbove(StrView name) {
    static const char *const k[] = {
        "sum", "prod", "coprod", "bigcup", "bigcap", "bigoplus", "bigotimes", "bigvee", "bigwedge",
    };
    return InNames(name, k, sizeof k / sizeof k[0]);
}

// The command names that draw as an oversized big operator.
static bool BigOp(StrView name) {
    static const char *const k[] = {
        "sum", "prod", "coprod", "int", "bigcup", "bigcap", "bigoplus", "bigotimes", "bigvee", "bigwedge",
    };
    return InNames(name, k, sizeof k / sizeof k[0]);
}

// The upright multi-letter operator names (\sin, \log, \lim, ...). TeX sets
// these in roman with an Op atom's spacing around them, which is the whole
// difference between `\sin x` and the three italic variables `s`, `i`, `n`.
// `limits` is whether the name takes over/under limits in display style.
typedef struct FunctionName {
    const char *name;
    bool limits;
} FunctionName;

static const FunctionName *FindFunctionName(StrView name) {
    static const FunctionName k[] = {
        {"sin", false},  {"cos", false},    {"tan", false},    {"cot", false},   {"sec", false},
        {"csc", false},  {"arcsin", false}, {"arccos", false}, {"arctan", false}, {"sinh", false},
        {"cosh", false}, {"tanh", false},   {"coth", false},   {"exp", false},   {"log", false},
        {"ln", false},   {"lg", false},     {"det", false},    {"dim", false},   {"ker", false},
        {"deg", false},  {"hom", false},    {"arg", false},    {"Pr", false},    {"bmod", false},
        {"lim", true},   {"limsup", true},  {"liminf", true},  {"max", true},    {"min", true},
        {"sup", true},   {"inf", true},     {"gcd", true},     {"argmax", true}, {"argmin", true},
    };
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++)
        if (sv_eq_cstr(name, k[i].name)) return &k[i];
    return NULL;
}

// The blackboard-bold letters that exist as single Unicode letterlike
// codepoints (and so as real glyphs in the baked math faces). The rest of
// \mathbb's alphabet lives in the Mathematical Alphanumeric Symbols plane,
// which neither embedded font has -- those fall back to upright bold,
// which reads as "a set" well enough and never draws a missing-glyph box.
// Returns 0 for a letter with no such codepoint.
static int Blackboard(char c) {
    switch (c) {
        case 'C': return 0x2102;
        case 'H': return 0x210d;
        case 'N': return 0x2115;
        case 'P': return 0x2119;
        case 'Q': return 0x211a;
        case 'R': return 0x211d;
        case 'Z': return 0x2124;
        default: return 0;
    }
}

// The accent commands: the mark each one draws, whether it goes under the
// base rather than over it, and whether it stretches to the base's full
// width (\overline) or is a single centered glyph (\hat).
typedef struct MathAccent {
    const char *name;
    int cp;  // 0 = a drawn rule rather than a glyph (\overline/\underline)
    bool below;
    bool stretch;
} MathAccent;

static const MathAccent *FindAccent(StrView name) {
    static const MathAccent k[] = {
        {"hat", 0x5e, false, false},       {"widehat", 0x5e, false, true},
        {"tilde", 0x7e, false, false},     {"widetilde", 0x7e, false, true},
        {"bar", 0, false, true},           {"overline", 0, false, true},
        {"underline", 0, true, true},      {"vec", 0x2192, false, false},
        {"dot", 0xb7, false, false},       {"ddot", 0xa8, false, false},
        {"check", 0x2c7, false, false},    {"breve", 0x2d8, false, false},
        {"acute", 0xb4, false, false},     {"grave", 0x60, false, false},
        {"mathring", 0xb0, false, false},  {"overbrace", 0, false, true},
        {"underbrace", 0, true, true},
    };
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++)
        if (sv_eq_cstr(name, k[i].name)) return &k[i];
    return NULL;
}

// The explicit spacing commands, name -> width in ems. TeX's own values:
// thin 3/18, medium 4/18, thick 5/18, and \! the negative thin. Without
// these each one used to render as the stray glyph its name happens to end
// in -- a `\;` in the middle of an equation came out as a semicolon, which
// Maxima's own `tex()` output is full of.
typedef struct MathSpace {
    const char *name;
    float em;
} MathSpace;

static const MathSpace *FindSpace(StrView name) {
    static const MathSpace k[] = {
        {",", 3.0f / 18.0f},  {":", 4.0f / 18.0f}, {";", 5.0f / 18.0f},
        {"!", -3.0f / 18.0f}, {" ", 1.0f / 3.0f},  {"quad", 1.0f},
        {"qquad", 2.0f},      {"thinspace", 3.0f / 18.0f},
        {"medspace", 4.0f / 18.0f}, {"thickspace", 5.0f / 18.0f}, {"enspace", 0.5f},
    };
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++)
        if (sv_eq_cstr(name, k[i].name)) return &k[i];
    return NULL;
}

// The commands that change the face of their braced argument.
// `literal_text` is whether whitespace inside the argument survives: it
// does in \text (which is prose), and does not in \mathrm (which is still
// maths).
typedef struct FaceCommand {
    const char *name;
    TexMathFace face;
    bool literal_text;
} FaceCommand;

static const FaceCommand *FindFace(StrView name) {
    static const FaceCommand k[] = {
        {"text", TEX_MATH_UPRIGHT, true},       {"textrm", TEX_MATH_UPRIGHT, true},
        {"textnormal", TEX_MATH_UPRIGHT, true}, {"mbox", TEX_MATH_UPRIGHT, true},
        {"textbf", TEX_MATH_BOLD, true},        {"textit", TEX_MATH_ITALIC, true},
        {"texttt", TEX_MATH_MONO, true},        {"textsf", TEX_MATH_SANS, true},
        {"mathrm", TEX_MATH_UPRIGHT, false},    {"operatorname", TEX_MATH_UPRIGHT, false},
        {"mathbf", TEX_MATH_BOLD, false},       {"boldsymbol", TEX_MATH_BOLD_ITALIC, false},
        {"mathit", TEX_MATH_ITALIC, false},     {"mathtt", TEX_MATH_MONO, false},
        {"mathsf", TEX_MATH_SANS, false},       {"mathcal", TEX_MATH_ITALIC, false},
        {"mathscr", TEX_MATH_ITALIC, false},    {"mathfrak", TEX_MATH_UPRIGHT, false},
        {"mathnormal", TEX_MATH_ITALIC, false},
    };
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++)
        if (sv_eq_cstr(name, k[i].name)) return &k[i];
    return NULL;
}

// The matrix-like environments, each with the delimiters it fences its grid
// in and whether its cells are left-aligned (`cases`, `aligned`) rather
// than centered (`pmatrix`). The amsmath alignment environments go further
// and alternate their columns right, left, right, left ... so each `&`
// pair meets at its relation and a trailing column sits flush right.
typedef struct MatrixEnv {
    const char *name;
    int open_cp, close_cp;  // 0 = no delimiter on that side
    bool left_align;
    bool pair_align;
} MatrixEnv;

static MatrixEnv FindEnv(StrView name) {
    static const MatrixEnv k[] = {
        {"matrix", 0, 0, false, false},          {"smallmatrix", 0, 0, false, false},
        {"pmatrix", '(', ')', false, false},     {"bmatrix", '[', ']', false, false},
        {"Bmatrix", '{', '}', false, false},     {"vmatrix", '|', '|', false, false},
        {"Vmatrix", 0x2016, 0x2016, false, false}, {"cases", '{', 0, true, false},
        {"array", 0, 0, true, false},            {"aligned", 0, 0, true, true},
        {"align", 0, 0, true, true},             {"align*", 0, 0, true, true},
        {"alignedat", 0, 0, true, true},         {"split", 0, 0, true, true},
        {"gather", 0, 0, false, false},          {"gathered", 0, 0, false, false},
        {"eqnarray", 0, 0, true, false},         {"eqnarray*", 0, 0, true, false},
    };
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++)
        if (sv_eq_cstr(name, k[i].name)) return k[i];
    const MatrixEnv none = {"", 0, 0, false, false};
    return none;
}

// Where a parse_row call stops. The top level stops only at end of input;
// everything nested stops at whatever closed its construct, and never
// consumes that terminator itself (the caller does, so it can tell a real
// close from a run-off-the-end).
enum {
    kStopEof = 0,
    kStopBrace = 1u << 0,  // `}`
    kStopRight = 1u << 1,  // `\right`
    kStopCell = 1u << 2,   // `&` and `\\`, inside a matrix environment
    kStopEnv = 1u << 3,    // `\end`
};

// --- nodes -------------------------------------------------------------------

void tex_math_node_init(TexMathNode *n) {
    memset(n, 0, sizeof *n);
    n->frac_bar = true;
}

static void list_free(TexMathNodeList *l) {
    for (size_t k = 0; k < l->len; k++) tex_math_node_free(&l->items[k]);
    array_free(l);
}

void tex_math_node_free(TexMathNode *n) {
    str_free(&n->text);
    str_free(&n->open_delim);
    str_free(&n->close_delim);
    str_free(&n->accent);
    list_free(&n->cells);
    list_free(&n->children);
    list_free(&n->sup);
    list_free(&n->sub);
    tex_math_node_init(n);
}

static TexMathNode NewNode(TexMathKind kind) {
    TexMathNode n;
    tex_math_node_init(&n);
    n.kind = kind;
    return n;
}

static void PushNode(TexMathNodeList *l, TexMathNode n) { array_push(l, n); }

// Builds an explicit-space node of the given width (in ems, may be negative).
static TexMathNode SpaceNode(float em) {
    TexMathNode n = NewNode(TEX_MATH_SPACE);
    n.space_em = em;
    return n;
}

// TeX sets lowercase Greek in math italic and uppercase Greek upright
// -- the convention every paper follows, and the reason `\sqrt{\pi}`
// in a real renderer has a slanted pi. Everything else a symbol
// command produces (operators, arrows, delimiters) is upright.
static TexMathFace SymbolFace(int cp) {
    const bool lowercase_greek = (cp >= 0x3b1 && cp <= 0x3c9) || cp == 0x3d1 || cp == 0x3d6;
    return lowercase_greek ? TEX_MATH_ITALIC : TEX_MATH_UPRIGHT;
}

// An upright Text node holding one symbol (`text`, taken over) of class `cls`.
static TexMathNode SymbolNode(Str text, TexMathClass cls) {
    TexMathNode n = NewNode(TEX_MATH_TEXT);
    n.face = TEX_MATH_UPRIGHT;
    n.text = text;
    n.cls = cls;
    return n;
}

static TexMathNode SymbolNodeCstr(const char *text, TexMathClass cls) { return SymbolNode(str_from_cstr(text), cls); }

// Applies a face (and optional blackboard-bold substitution) to a term
// list, recursively.
static void Restyle(TexMathNodeList *terms, TexMathFace face, bool blackboard) {
    for (size_t k = 0; k < terms->len; k++) {
        TexMathNode *t = &terms->items[k];
        if (t->kind == TEX_MATH_TEXT) {
            t->face = face;
            if (blackboard && t->text.len == 1) {
                const int cp = Blackboard(t->text.ptr[0]);
                if (cp != 0) {
                    str_clear(&t->text);
                    MathUtf8(&t->text, cp);
                }
            }
        }
        Restyle(&t->children, face, blackboard);
        Restyle(&t->sup, face, blackboard);
        Restyle(&t->sub, face, blackboard);
        Restyle(&t->cells, face, blackboard);
    }
}

// An Op-class Row spelling out an upright multi-letter operator name
// ("sin", "lim"); `limits` is whether its scripts stack over/under it in
// display style.
static TexMathNode FunctionNode(StrView name, bool limits) {
    TexMathNode row = NewNode(TEX_MATH_ROW);
    row.cls = TEX_MATH_OP;
    row.limits_above = limits;
    for (size_t k = 0; k < name.len; k++) {
        TexMathNode g = NewNode(TEX_MATH_TEXT);
        g.face = TEX_MATH_UPRIGHT;
        str_push(&g.text, name.ptr[k]);
        PushNode(&row.children, g);
    }
    return row;
}

// The TeX class of a literal character. `/` is deliberately Ord, not
// Bin, the same as in TeX: `a/b` sets tight, unlike `a + b`.
static TexMathClass CharClass(char c) {
    switch (c) {
        case '+':
        case '-':
        case '*':
            return TEX_MATH_BIN;
        case '=':
        case '<':
        case '>':
            return TEX_MATH_REL;
        case '(':
        case '[':
            return TEX_MATH_OPEN;
        case ')':
        case ']':
            return TEX_MATH_CLOSE;
        case ',':
        case ';':
            return TEX_MATH_PUNCT;
        default:
            return TEX_MATH_ORD;
    }
}

// --- the parser ----------------------------------------------------------------

// Recursive-descent parser over the raw LaTeX source between the \(../\[..
// delimiters ExtractMathSpans already stripped -- no separate tokenizer,
// the grammar is small enough to scan character-by-character directly.
typedef struct MathParser {
    const char *s;
    size_t len;
    size_t i;
    // Guards against a pathological nesting depth in malformed input
    // (`{{{{{...`) recursing the parser off the stack. Well beyond any
    // real expression's depth.
    int depth;
} MathParser;

enum { kMaxDepth = 64 };

static TexMathNode ParseRow(MathParser *p, unsigned stops);
static TexMathNode ParseAtom(MathParser *p);

// Advances the cursor past any run of whitespace at the current position.
static void SkipSpace(MathParser *p) {
    while (p->i < p->len && isspace((unsigned char)p->s[p->i])) p->i++;
}

// The alphabetic command name at the cursor, without consuming it; empty
// when the cursor is not on a `\name` command.
static StrView PeekCommandName(const MathParser *p) {
    if (p->i >= p->len || p->s[p->i] != '\\') return sv_make("", 0);
    size_t k = p->i + 1;
    while (k < p->len && isalpha((unsigned char)p->s[k])) k++;
    return sv_make(p->s + p->i + 1, k - p->i - 1);
}

static bool PeekIs(const MathParser *p, const char *name) { return sv_eq_cstr(PeekCommandName(p), name); }

// Consumes a `{name}` argument, tolerating a missing brace: the name
// between the braces, or empty if there was no braced group at the cursor.
// The view points into the source.
static StrView ParseBracedName(MathParser *p) {
    SkipSpace(p);
    if (p->i >= p->len || p->s[p->i] != '{') return sv_make("", 0);
    const size_t close = sv_find_char(sv_make(p->s, p->len), '}', p->i + 1);
    if (close == SV_NPOS) {
        p->i = p->len;
        return sv_make("", 0);
    }
    const StrView name = sv_make(p->s + p->i + 1, close - p->i - 1);
    p->i = close + 1;
    return name;
}

// The delimiter after a \left/\right/\big -- either a one-character
// one (`(`, `[`, `|`, `/`) or a command (`\{`, `\langle`, `\|`). A `.`
// is TeX's explicit "no delimiter on this side", and comes back empty.
static Str ParseDelimiter(MathParser *p) {
    Str out = STR_INIT;
    SkipSpace(p);
    if (p->i >= p->len) return out;
    if (p->s[p->i] == '\\') {
        const StrView name = PeekCommandName(p);
        if (name.len == 0) {
            // A one-character escape: `\{`, `\}`, `\|`.
            p->i++;  // past '\'
            if (p->i >= p->len) return out;
            const char c = p->s[p->i++];
            if (c == '|') MathUtf8(&out, 0x2016);
            else str_push(&out, c);
            return out;
        }
        p->i += 1 + name.len;
        const MathSymbol *sym = FindSymbol(name);
        if (sym) MathUtf8(&out, sym->cp);
        return out;
    }
    const char c = p->s[p->i++];
    if (c == '.') return out;  // \left. -- nothing drawn on this side
    str_push(&out, c);
    return out;
}

// A braced group "{ row }" (consuming both braces) or, absent a brace, a
// single ParseAtom() result -- the "one token or a braced group" argument
// rule shared by sup/sub arguments and \frac/\sqrt arguments.
static TexMathNode ParseGroupOrAtom(MathParser *p) {
    SkipSpace(p);
    if (p->i < p->len && p->s[p->i] == '{') {
        p->i++;
        TexMathNode row = ParseRow(p, kStopBrace);
        if (p->i < p->len && p->s[p->i] == '}') p->i++;
        return row;
    }
    return ParseAtom(p);
}

static TexMathNode CharNode(char c, TexMathFace face) {
    TexMathNode n = NewNode(TEX_MATH_TEXT);
    n.face = face;
    str_push(&n.text, c);
    return n;
}

// The body of a \text{...}: prose, so whitespace in it is real and a
// brace nests rather than ending it early. Each character becomes its
// own upright atom (including the spaces), which is what lets the
// layout measure and place them exactly as written. Returns a Row of one
// Text node per character, every one set in `face`.
static TexMathNode ParseLiteralText(MathParser *p, TexMathFace face) {
    TexMathNode row = NewNode(TEX_MATH_ROW);
    SkipSpace(p);
    if (p->i >= p->len) return row;
    if (p->s[p->i] != '{') {
        // `\text x` -- one token, same rule as every other argument.
        TexMathNode n = ParseAtom(p);
        n.face = face;
        PushNode(&row.children, n);
        return row;
    }
    p->i++;  // past '{'
    int nesting = 1;
    while (p->i < p->len) {
        const char c = p->s[p->i];
        if (c == '{') {
            nesting++;
            p->i++;
            continue;
        }
        if (c == '}') {
            if (--nesting == 0) {
                p->i++;
                break;
            }
            p->i++;
            continue;
        }
        if (c == '\\' && p->i + 1 < p->len) {
            // Inside prose the only escapes worth honouring are the
            // literal ones (`\&`, `\_`, `\$`) and `\ `, an explicit
            // space. A command name is not prose -- drop the backslash
            // and show the name, the same fallback ParseCommand has.
            const char next = p->s[p->i + 1];
            if (!isalpha((unsigned char)next)) {
                PushNode(&row.children, CharNode(next, face));
                p->i += 2;
                continue;
            }
            p->i++;
            continue;
        }
        PushNode(&row.children, CharNode(c, face));
        p->i++;
    }
    return row;
}

// \mathrm/\mathbf/\mathbb and friends: still maths (so whitespace is
// dropped and nested constructs still parse), just set in another face.
// `blackboard` is \mathbb, which substitutes letterlike codepoints where
// they exist. Returns the restyled argument, as a Row.
static TexMathNode ParseStyledMath(MathParser *p, TexMathFace face, bool blackboard) {
    TexMathNode grp = ParseGroupOrAtom(p);
    TexMathNode row = NewNode(TEX_MATH_ROW);
    if (grp.kind == TEX_MATH_ROW) {
        row.children = grp.children;
        memset(&grp.children, 0, sizeof grp.children);
        tex_math_node_free(&grp);
    } else {
        PushNode(&row.children, grp);
    }
    Restyle(&row.children, face, blackboard);
    return row;
}

// `\begin{pmatrix} a & b \\ c & d \end{pmatrix}` and friends. Cells are
// collected row-major with the widest row setting the column count, so
// a ragged `cases` still lays out. `env` is the environment name, already
// consumed. Returns the Matrix node, fenced in the environment's
// delimiters when it has any.
typedef ARRAY(TexMathNodeList) RowList;

static TexMathNode ParseEnvironment(MathParser *p, StrView env) {
    const MatrixEnv info = FindEnv(env);
    TexMathNode m = NewNode(TEX_MATH_MATRIX);
    m.cls = TEX_MATH_INNER;
    m.cells_left_align = info.left_align;
    m.cells_pair_align = info.pair_align;
    // `array`'s column-spec argument (`{ccc}`) is a layout hint this
    // engine has no use for -- consume it so it doesn't parse as maths.
    if (sv_eq_cstr(env, "array") || sv_eq_cstr(env, "alignedat")) ParseBracedName(p);
    RowList rows = ARRAY_INIT;
    (void)array_push_zeroed(&rows, 1);
    for (;;) {
        SkipSpace(p);
        if (p->i >= p->len) break;
        if (PeekIs(p, "end")) {
            p->i += 4;  // past "\end"
            ParseBracedName(p);
            break;
        }
        TexMathNode cell = ParseRow(p, kStopCell | kStopEnv);
        PushNode(&array_last(&rows), cell);
        SkipSpace(p);
        if (p->i < p->len && p->s[p->i] == '&') {
            p->i++;
            continue;
        }
        if (p->i + 1 < p->len && p->s[p->i] == '\\' && p->s[p->i + 1] == '\\') {
            p->i += 2;
            (void)array_push_zeroed(&rows, 1);
            continue;
        }
        if (PeekIs(p, "end")) continue;
        break;  // nothing consumed the cursor -- stop rather than spin
    }
    // A trailing `\\` leaves an empty final row; it is not a row.
    if (rows.len > 1 && array_last(&rows).len == 0) {
        TexMathNodeList last = array_pop(&rows);
        array_free(&last);
    }
    for (size_t r = 0; r < rows.len; r++)
        if ((int)rows.items[r].len > m.cols) m.cols = (int)rows.items[r].len;
    for (size_t r = 0; r < rows.len; r++) {
        TexMathNodeList *row = &rows.items[r];
        for (int c = 0; c < m.cols; c++) {
            if (c < (int)row->len) PushNode(&m.cells, row->items[c]);
            else PushNode(&m.cells, NewNode(TEX_MATH_ROW));
        }
        array_free(row);  // (its nodes moved into `cells`)
    }
    array_free(&rows);
    if (info.open_cp == 0 && info.close_cp == 0) return m;
    TexMathNode fence = NewNode(TEX_MATH_FENCED);
    fence.cls = TEX_MATH_INNER;
    if (info.open_cp != 0) MathUtf8(&fence.open_delim, info.open_cp);
    if (info.close_cp != 0) MathUtf8(&fence.close_delim, info.close_cp);
    PushNode(&fence.children, m);
    return fence;
}

static TexMathNode BinomFence(TexMathNode inner) {
    TexMathNode fence = NewNode(TEX_MATH_FENCED);
    fence.cls = TEX_MATH_INNER;
    str_push(&fence.open_delim, '(');
    str_push(&fence.close_delim, ')');
    PushNode(&fence.children, inner);
    return fence;
}

// Parses a backslash command at the current position and returns the
// resulting node.
static TexMathNode ParseCommand(MathParser *p) {
    p->i++;  // consume '\'
    const size_t start = p->i;
    while (p->i < p->len && isalpha((unsigned char)p->s[p->i])) p->i++;
    const StrView name = sv_make(p->s + start, p->i - start);
    if (name.len == 0) {
        // A one-character command: either a spacing command (`\,`,
        // `\;`, `\!`, `\ `) or a literal escape (`\{`, `\}`, `\%`).
        // The spacing ones become real space; the rest render the
        // escaped character itself.
        if (p->i >= p->len) return NewNode(TEX_MATH_TEXT);
        const StrView one = sv_make(p->s + p->i, 1);
        const MathSpace *sp = FindSpace(one);
        if (sp) {
            p->i++;
            return SpaceNode(sp->em);
        }
        TexMathNode n = NewNode(TEX_MATH_TEXT);
        n.face = TEX_MATH_UPRIGHT;
        if (one.ptr[0] == '|') MathUtf8(&n.text, 0x2016);
        else str_append(&n.text, one);
        p->i++;
        // A brace written `\{` is a real delimiter, and delimiters are
        // what `\left`/`\right` wrap -- so class them, or the spacing
        // around a `\left\{ .. \right\}` group comes out wrong.
        if (sv_eq_cstr(str_view(&n.text), "{")) n.cls = TEX_MATH_OPEN;
        if (sv_eq_cstr(str_view(&n.text), "}")) n.cls = TEX_MATH_CLOSE;
        return n;
    }
    const MathSpace *space = FindSpace(name);
    if (space) return SpaceNode(space->em);
    // Style declarations. This engine tracks display/text/script style
    // structurally (from where an atom sits, not from a declaration),
    // so these are consumed and dropped -- which is still much better
    // than the word "displaystyle" appearing mid-equation.
    {
        static const char *const k[] = {"displaystyle", "textstyle", "scriptstyle", "scriptscriptstyle",
                                        "limits",       "nolimits",  "nonumber",    "notag"};
        if (InNames(name, k, sizeof k / sizeof k[0])) return NewNode(TEX_MATH_TEXT);
    }
    if (sv_eq_cstr(name, "left")) {
        TexMathNode n = NewNode(TEX_MATH_FENCED);
        n.cls = TEX_MATH_INNER;
        n.open_delim = ParseDelimiter(p);
        PushNode(&n.children, ParseRow(p, kStopRight | kStopBrace));
        if (PeekIs(p, "right")) {
            p->i += 6;  // past "\right"
            n.close_delim = ParseDelimiter(p);
        }
        return n;
    }
    if (sv_eq_cstr(name, "right")) {
        // Unmatched (the matching \left is gone, or was never there):
        // swallow its delimiter and draw it plain.
        Str delim = ParseDelimiter(p);
        if (delim.len == 0) {
            str_free(&delim);
            return NewNode(TEX_MATH_TEXT);
        }
        return SymbolNode(delim, TEX_MATH_CLOSE);
    }
    {
        static const char *const k[] = {"big",  "Big",  "bigg",  "Bigg",  "bigl", "Bigl", "biggl",
                                        "Biggl", "bigr", "Bigr", "biggr", "Biggr", "bigm", "Bigm"};
        if (InNames(name, k, sizeof k / sizeof k[0])) {
            Str delim = ParseDelimiter(p);
            if (delim.len == 0) {
                str_free(&delim);
                return NewNode(TEX_MATH_TEXT);
            }
            const bool closing = name.len > 3 && name.ptr[name.len - 1] == 'r';
            return SymbolNode(delim, closing ? TEX_MATH_CLOSE : TEX_MATH_OPEN);
        }
    }
    if (sv_eq_cstr(name, "begin")) {
        const StrView env = ParseBracedName(p);
        return ParseEnvironment(p, env);
    }
    if (sv_eq_cstr(name, "end")) {
        ParseBracedName(p);
        return NewNode(TEX_MATH_TEXT);
    }
    if (sv_eq_cstr(name, "frac") || sv_eq_cstr(name, "dfrac") || sv_eq_cstr(name, "tfrac") || sv_eq_cstr(name, "cfrac")) {
        TexMathNode n = NewNode(TEX_MATH_FRAC);
        n.cls = TEX_MATH_INNER;
        PushNode(&n.children, ParseGroupOrAtom(p));
        PushNode(&n.children, ParseGroupOrAtom(p));
        return n;
    }
    if (sv_eq_cstr(name, "binom") || sv_eq_cstr(name, "dbinom") || sv_eq_cstr(name, "tbinom")) {
        TexMathNode frac = NewNode(TEX_MATH_FRAC);
        frac.frac_bar = false;
        PushNode(&frac.children, ParseGroupOrAtom(p));
        PushNode(&frac.children, ParseGroupOrAtom(p));
        return BinomFence(frac);
    }
    if (sv_eq_cstr(name, "sqrt")) {
        TexMathNode n = NewNode(TEX_MATH_SQRT);
        n.cls = TEX_MATH_ORD;
        // `\sqrt[3]{x}`: the index is not drawn (no room for it in
        // this radical), but it must not parse as maths either.
        SkipSpace(p);
        if (p->i < p->len && p->s[p->i] == '[') {
            const size_t close = sv_find_char(sv_make(p->s, p->len), ']', p->i);
            p->i = close == SV_NPOS ? p->len : close + 1;
        }
        PushNode(&n.children, ParseGroupOrAtom(p));
        return n;
    }
    if (sv_eq_cstr(name, "phantom") || sv_eq_cstr(name, "hphantom") || sv_eq_cstr(name, "vphantom")) {
        TexMathNode n = NewNode(TEX_MATH_PHANTOM);
        PushNode(&n.children, ParseGroupOrAtom(p));
        return n;
    }
    const FaceCommand *face = FindFace(name);
    if (face) {
        if (face->literal_text) return ParseLiteralText(p, face->face);
        return ParseStyledMath(p, face->face, false);
    }
    if (sv_eq_cstr(name, "mathbb")) return ParseStyledMath(p, TEX_MATH_UPRIGHT, true);
    const MathAccent *acc = FindAccent(name);
    if (acc) {
        TexMathNode n = NewNode(TEX_MATH_ACCENT);
        if (acc->cp != 0) MathUtf8(&n.accent, acc->cp);
        n.accent_below = acc->below;
        n.accent_stretch = acc->stretch;
        // A brace's label (its `_{..}`/`^{..}`) always sits under/over it.
        n.accent_brace = sv_eq_cstr(name, "overbrace") || sv_eq_cstr(name, "underbrace");
        n.limits_always = n.accent_brace;
        PushNode(&n.children, ParseGroupOrAtom(p));
        return n;
    }
    if (sv_eq_cstr(name, "overset") || sv_eq_cstr(name, "underset") || sv_eq_cstr(name, "stackrel")) {
        // `\overset{a}{b}`: b, with a stacked over it as a limit. The
        // stack keeps b's class (`\overset{iid}{\sim}` is a relation),
        // and sits inside a row of its own so that a trailing `^`/`_`
        // attaches beside the whole stack rather than replacing `a`.
        TexMathNode note = ParseGroupOrAtom(p);
        TexMathNode base = ParseGroupOrAtom(p);
        TexMathClass cls = base.cls;
        if (base.kind == TEX_MATH_ROW && base.children.len == 1) cls = base.children.items[0].cls;
        TexMathNode stack = NewNode(TEX_MATH_ROW);
        stack.cls = cls;
        stack.limits_always = true;
        PushNode(&stack.children, base);
        PushNode(sv_eq_cstr(name, "underset") ? &stack.sub : &stack.sup, note);
        TexMathNode outer = NewNode(TEX_MATH_ROW);
        outer.cls = cls;
        PushNode(&outer.children, stack);
        return outer;
    }
    const FunctionName *fn = FindFunctionName(name);
    if (fn) return FunctionNode(name, fn->limits);
    if (sv_eq_cstr(name, "pmod")) {
        // `\pmod{n}` sets "(mod n)" with a quad of air before it.
        TexMathNode row = NewNode(TEX_MATH_ROW);
        PushNode(&row.children, SpaceNode(1.0f));
        PushNode(&row.children, SymbolNodeCstr("(", TEX_MATH_OPEN));
        PushNode(&row.children, FunctionNode(SV_LIT("mod"), false));
        PushNode(&row.children, SpaceNode(3.0f / 18.0f));
        PushNode(&row.children, ParseGroupOrAtom(p));
        PushNode(&row.children, SymbolNodeCstr(")", TEX_MATH_CLOSE));
        return row;
    }
    const MathSymbol *sym = FindSymbol(name);
    if (sym) {
        Str text = STR_INIT;
        MathUtf8(&text, sym->cp);
        TexMathNode n = SymbolNode(text, sym->cls);
        n.face = SymbolFace(sym->cp);
        n.big_op = BigOp(name);
        n.limits_above = LimitsAbove(name);
        return n;
    }
    // Unknown command -- show its name literally rather than dropping
    // it silently, so an unrecognized macro is at least legible/
    // debuggable instead of just vanishing from the equation.
    TexMathNode n = NewNode(TEX_MATH_TEXT);
    n.face = TEX_MATH_UPRIGHT;
    str_append(&n.text, name);
    return n;
}

// One atom (a command, or a single literal character), *without*
// consuming a trailing ^/_ (ParseRow attaches those to whatever atom
// precedes them).
static TexMathNode ParseAtom(MathParser *p) {
    SkipSpace(p);
    if (p->i >= p->len) return NewNode(TEX_MATH_TEXT);
    if (p->s[p->i] == '\\') return ParseCommand(p);
    if (p->s[p->i] == '~') {
        p->i++;
        return SpaceNode(1.0f / 3.0f);
    }
    if (p->s[p->i] == '\'') {
        // A prime is a superscript in disguise; leaving it as a
        // baseline glyph is the one place it reads plainly wrong.
        size_t primes = 0;
        while (p->i < p->len && p->s[p->i] == '\'') {
            primes++;
            p->i++;
        }
        TexMathNode n = NewNode(TEX_MATH_TEXT);
        n.face = TEX_MATH_UPRIGHT;
        for (size_t k = 0; k < primes; k++) MathUtf8(&n.text, 0x2032);
        return n;
    }
    const char c = p->s[p->i++];
    TexMathNode n = NewNode(TEX_MATH_TEXT);
    n.face = isalpha((unsigned char)c) != 0 ? TEX_MATH_ITALIC : TEX_MATH_UPRIGHT;
    n.cls = CharClass(c);
    // TeX sets a literal `-` as the minus sign, not the hyphen the
    // ASCII byte draws as in a proportional face.
    if (c == '-') MathUtf8(&n.text, 0x2212);
    else str_push(&n.text, c);
    return n;
}

// Whether the cursor sits on one of `stops`' terminators: the row should
// end here, without consuming anything.
static bool AtRowEnd(const MathParser *p, unsigned stops) {
    if (p->i >= p->len) return true;
    const char c = p->s[p->i];
    if ((stops & kStopBrace) != 0 && c == '}') return true;
    if ((stops & kStopCell) != 0 && c == '&') return true;
    if ((stops & kStopCell) != 0 && c == '\\' && p->i + 1 < p->len && p->s[p->i + 1] == '\\') return true;
    if (c != '\\') return false;
    const StrView name = PeekCommandName(p);
    if ((stops & kStopRight) != 0 && sv_eq_cstr(name, "right")) return true;
    if ((stops & kStopEnv) != 0 && sv_eq_cstr(name, "end")) return true;
    return false;
}

// A left-to-right sequence of atoms (each optionally followed by ^/_),
// stopping -- without consuming -- at whichever of `stops`' terminators
// comes first. Recovers from a non-progressing parse by consuming one
// literal byte, so malformed/in-progress input can't stall the layout loop.
static TexMathNode ParseRow(MathParser *p, unsigned stops) {
    TexMathNode row = NewNode(TEX_MATH_ROW);
    if (++p->depth > kMaxDepth) {
        p->depth--;
        p->i = p->len;
        return row;
    }
    for (;;) {
        SkipSpace(p);
        if (AtRowEnd(p, stops)) break;
        // `\over` is plain TeX's infix fraction -- everything to its
        // left in this group is the numerator and everything to its
        // right is the denominator, which is why it cannot be handled
        // in ParseCommand with the prefix commands. Maxima's own
        // `tex()` writes every fraction this way (`{{x^3}\over{3}}`),
        // so without this an exported Maxima result rendered the word
        // "over" in the middle of the equation.
        const StrView infix = PeekCommandName(p);
        if (sv_eq_cstr(infix, "over") || sv_eq_cstr(infix, "atop") || sv_eq_cstr(infix, "choose")) {
            p->i += 1 + infix.len;
            TexMathNode frac = NewNode(TEX_MATH_FRAC);
            frac.cls = TEX_MATH_INNER;
            frac.frac_bar = sv_eq_cstr(infix, "over");
            TexMathNode num = NewNode(TEX_MATH_ROW);
            num.children = row.children;
            PushNode(&frac.children, num);
            PushNode(&frac.children, ParseRow(p, stops));
            TexMathNode wrapper = NewNode(TEX_MATH_ROW);
            if (sv_eq_cstr(infix, "choose")) PushNode(&wrapper.children, BinomFence(frac));
            else PushNode(&wrapper.children, frac);
            p->depth--;
            return wrapper;
        }
        // Every parser branch is expected to consume input, but this is
        // also exercised continuously while an Office user is typing an
        // incomplete LaTeX expression. Keep that transient, malformed
        // state fail-safe: one byte of literal text is better than an
        // accidental non-progressing render loop freezing the UI.
        const size_t before_atom = p->i;
        TexMathNode atom = ParseGroupOrAtom(p);
        if (p->i == before_atom) {
            tex_math_node_free(&atom);
            PushNode(&row.children, CharNode(p->s[p->i++], TEX_MATH_UPRIGHT));
            continue;
        }
        for (;;) {
            SkipSpace(p);
            if (p->i < p->len && p->s[p->i] == '^') {
                p->i++;
                PushNode(&atom.sup, ParseGroupOrAtom(p));
            } else if (p->i < p->len && p->s[p->i] == '_') {
                p->i++;
                PushNode(&atom.sub, ParseGroupOrAtom(p));
            } else if (p->i < p->len && p->s[p->i] == '\'') {
                // `f'(x)`: a prime binds like a superscript.
                TexMathNode prime = ParseAtom(p);
                if (atom.sup.len == 0) {
                    TexMathNode holder = NewNode(TEX_MATH_ROW);
                    PushNode(&holder.children, prime);
                    PushNode(&atom.sup, holder);
                } else {
                    PushNode(&atom.sup.items[0].children, prime);
                }
            } else if (PeekIs(p, "limits") || PeekIs(p, "nolimits")) {
                const bool limits = PeekIs(p, "limits");
                p->i += limits ? 7 : 9;
                atom.limits_above = limits;
            } else {
                break;
            }
        }
        // An empty node is what a consumed-but-invisible command
        // (\displaystyle, a stray \end) leaves behind; it must not
        // become a zero-width Ord that the spacing rules then see.
        if (!(atom.kind == TEX_MATH_TEXT && atom.text.len == 0 && atom.sup.len == 0 && atom.sub.len == 0)) {
            PushNode(&row.children, atom);
        } else {
            tex_math_node_free(&atom);
        }
    }
    p->depth--;
    return row;
}

// TeX's inter-atom spacing table (TeXbook chapter 18), in eighteenths of
// an em: 0 none, 3 thin, 4 medium, 5 thick. Rows are the left atom's
// class, columns the right one's; the combinations TeX marks impossible
// (a Bin next to a Rel, say) are 0 here. This is what the difference
// between `dx=\sqrt{\pi}` and `dx = \sqrt{\pi}` is made of, and with no
// spacing at all a formula reads as one long word -- by some distance the
// biggest thing that made rendered maths here not look like maths.
static const int kMathAtomSpace[8][8] = {
    /*              Ord Op Bin Rel Open Close Punct Inner */
    /* left Ord   */ {0, 3, 4, 5, 0, 0, 0, 3},
    /* left Op    */ {3, 3, 0, 5, 0, 0, 0, 3},
    /* left Bin   */ {4, 4, 0, 0, 4, 0, 0, 4},
    /* left Rel   */ {5, 5, 0, 0, 5, 0, 0, 5},
    /* left Open  */ {0, 0, 0, 0, 0, 0, 0, 0},
    /* left Close */ {0, 3, 4, 5, 0, 0, 0, 3},
    /* left Punct */ {3, 3, 0, 3, 3, 3, 3, 3},
    /* left Inner */ {3, 3, 4, 5, 3, 0, 3, 3},
};

// The entries the TeXbook parenthesizes: spacing that applies in display
// and text style but is dropped entirely in script and scriptscript. It is
// what keeps a `\sum_{i=1}^{n}`'s limits tight instead of setting them with
// a full relation's worth of air, at a size where that air is enormous.
static const bool kMathAtomSpaceIsThinSpaceOnly[8][8] = {
    /*              Ord Op Bin Rel Open Close Punct Inner */
    /* left Ord   */ {false, false, true, true, false, false, false, true},
    /* left Op    */ {false, false, false, true, false, false, false, true},
    /* left Bin   */ {true, true, false, false, true, false, false, true},
    /* left Rel   */ {true, true, false, false, true, false, false, true},
    /* left Open  */ {false, false, false, false, false, false, false, false},
    /* left Close */ {false, false, true, true, false, false, false, true},
    /* left Punct */ {true, true, false, true, true, true, true, true},
    /* left Inner */ {true, false, true, true, true, false, true, true},
};

TexMathNode tex_math_parse(StrView latex) {
    MathParser parser = {latex.ptr ? latex.ptr : "", latex.len, 0, 0};
    return ParseRow(&parser, kStopEof);
}

// TeX's own two rules for when a binary operator is not really binary
// (TeXbook chapter 18, rules 5 and 6): a `-` with nothing to bind on its
// left is a sign, not a subtraction, and must not get a Bin's air around
// it. This is what keeps `e^{-x^2}` and `\int_{-\infty}` tight.
void tex_math_reclassify_row(const TexMathKind *kinds, TexMathClass *cls, size_t n) {
    for (size_t k = 0; k < n; k++) {
        if (kinds[k] == TEX_MATH_SPACE) continue;
        // An explicit space is glue, not an atom, so it is transparent to both
        // rules below: `a \, + b` still has a real binary `+`.
        size_t before = 0;  // 1-based, 0 = "nothing before it"
        for (size_t j = k; j > 0;) {
            j--;
            if (kinds[j] != TEX_MATH_SPACE) {
                before = j + 1;
                break;
            }
        }
        if (cls[k] == TEX_MATH_BIN) {
            // Rule 5: first in the list, or preceded by something nothing
            // can bind to.
            if (before == 0) {
                cls[k] = TEX_MATH_ORD;
            } else {
                const TexMathClass prev = cls[before - 1];
                if (prev == TEX_MATH_BIN || prev == TEX_MATH_OP || prev == TEX_MATH_REL || prev == TEX_MATH_OPEN ||
                    prev == TEX_MATH_PUNCT) {
                    cls[k] = TEX_MATH_ORD;
                }
            }
        } else if (cls[k] == TEX_MATH_REL || cls[k] == TEX_MATH_CLOSE || cls[k] == TEX_MATH_PUNCT) {
            // Rule 6: a Bin with nothing to bind on its *right* either.
            if (before > 0 && cls[before - 1] == TEX_MATH_BIN) cls[before - 1] = TEX_MATH_ORD;
        }
    }
}

void tex_math_row_classes(const TexMathNode *terms, size_t n, TexMathClass *out) {
    if (n == 0) return;
    TexMathKind *kinds = (TexMathKind *)xmalloc(xmul(n, sizeof *kinds));
    for (size_t k = 0; k < n; k++) {
        kinds[k] = terms[k].kind;
        out[k] = terms[k].cls;
    }
    tex_math_reclassify_row(kinds, out, n);
    free(kinds);
}

int tex_math_atom_space_units(TexMathClass left, TexMathClass right, bool script_style) {
    const int l = (int)left;
    const int r = (int)right;
    if (script_style && kMathAtomSpaceIsThinSpaceOnly[l][r]) return 0;
    return kMathAtomSpace[l][r];
}
