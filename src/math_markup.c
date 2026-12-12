#include "math_markup.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"
#include "math_tex.h"

typedef TexMathNode Node;

#define APP(o, lit) str_append((o), SV_LIT(lit))

static void XmlEsc(Str *o, StrView s) {
    for (size_t k = 0; k < s.len; k++) {
        const char c = s.ptr[k];
        switch (c) {
            case '&': APP(o, "&amp;"); break;
            case '<': APP(o, "&lt;"); break;
            case '>': APP(o, "&gt;"); break;
            case '"': APP(o, "&quot;"); break;
            default:
                if ((unsigned char)c < 0x20 && c != '\t' && c != '\n') break;
                str_push(o, c);
        }
    }
}

static void XmlEscStr(Str *o, const Str *s) { XmlEsc(o, str_view(s)); }

// The first codepoint of a UTF-8 string, 0 for an empty one.
static int FirstCpN(const char *p, size_t len) {
    if (len == 0) return 0;
#define B(k) ((k) < len ? (int)(unsigned char)p[k] : 0)
    const int c = B(0);
    if (c < 0x80) return c;
    if (c < 0xE0) return (c & 0x1F) << 6 | (B(1) & 0x3F);
    if (c < 0xF0) return (c & 0x0F) << 12 | (B(1) & 0x3F) << 6 | (B(2) & 0x3F);
    return (c & 0x07) << 18 | (B(1) & 0x3F) << 12 | (B(2) & 0x3F) << 6 | (B(3) & 0x3F);
#undef B
}

static int FirstCp(const Str *s) { return FirstCpN(s->ptr, s->len); }

static void Utf8(Str *out, int cp) {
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

// A letter a variable could be named with: Latin, Greek, the letterlike
// block (ℝ, ℓ) and the mathematical alphanumerics (𝔸).
static bool IsLetterCp(int cp) {
    return (cp >= 'a' && cp <= 'z') || (cp >= 'A' && cp <= 'Z') || (cp >= 0x370 && cp <= 0x3FF) ||
           (cp >= 0x2100 && cp <= 0x214F) || (cp >= 0x1D400 && cp <= 0x1D7FF);
}

static bool IsDigits(const Str *s) {
    if (s->len == 0) return false;
    for (size_t k = 0; k < s->len; k++) {
        const char c = s->ptr[k];
        if (!(c >= '0' && c <= '9') && c != '.') return false;
    }
    return true;
}

static bool HasScripts(const Node *n) { return n->sup.len > 0 || n->sub.len > 0; }

// An empty row with no scripts: what a consumed-but-invisible piece of a
// matrix leaves behind, skipped by every writer.
static bool IsBlankRow(const Node *c) { return c->kind == TEX_MATH_ROW && c->children.len == 0 && !HasScripts(c); }

// A run of upright single-character atoms with no scripts of their own --
// what \sin, \mathrm{d} and \text{if } parse to: set as one word.
static bool IsWord(const Node *n) {
    if (n->kind != TEX_MATH_ROW || n->children.len < 2) return false;
    bool letter = false;
    for (size_t k = 0; k < n->children.len; k++) {
        const Node *c = &n->children.items[k];
        if (c->kind != TEX_MATH_TEXT || HasScripts(c) || c->face == TEX_MATH_ITALIC) return false;
        letter = letter || IsLetterCp(FirstCp(&c->text));
    }
    return letter;
}

static void WordText(Str *t, const Node *n) {
    for (size_t k = 0; k < n->children.len; k++) str_append(t, str_view(&n->children.items[k].text));
}

// An accent's mark as a combining character (OMML, text runs) and as the
// spacing one MathML wants over its base.
static int CombiningAccent(const Str *mark, bool below) {
    switch (FirstCp(mark)) {
        case 0x5E: return 0x302;
        case 0x7E: return 0x303;
        case 0x2192: return 0x20D7;
        case 0xB7: return 0x307;
        case 0xA8: return 0x308;
        case 0x2C7: return 0x30C;
        case 0x2D8: return 0x306;
        case 0xB4: return 0x301;
        case 0x60: return 0x300;
        case 0xB0: return 0x30A;
        case 0: return below ? 0x332 : 0x305;  // \underline / \overline
        default: return 0;
    }
}

static void SpacingAccent(Str *o, const Str *mark, bool below) {
    switch (FirstCp(mark)) {
        case 0x5E: Utf8(o, 0x2C6); return;
        case 0x7E: Utf8(o, 0x2DC); return;
        case 0xB7: Utf8(o, 0x2D9); return;
        case 0:
            if (below) APP(o, "_");
            else Utf8(o, 0xAF);
            return;
        default: str_append(o, str_view(mark)); return;
    }
}

// The node a Frac with no denominator stands in for its missing one (what
// tex_math_node_init makes).
static const Node kDefaultNode = {.frac_bar = true};

static const Node *FracPart(const Node *n, size_t k) { return k < n->children.len ? &n->children.items[k] : &kDefaultNode; }

static size_t MatrixCols(const Node *n) { return (size_t)(n->cols < 1 ? 1 : n->cols); }

// --- MathML ---------------------------------------------------------------------

typedef struct MathMlWriter {
    bool display;
} MathMlWriter;

static void MlNode(MathMlWriter *w, const Node *n, Str *o);

static const char *Variant(TexMathFace f) {
    switch (f) {
        case TEX_MATH_ITALIC: return "";
        case TEX_MATH_UPRIGHT: return " mathvariant=\"normal\"";
        case TEX_MATH_BOLD: return " mathvariant=\"bold\"";
        case TEX_MATH_BOLD_ITALIC: return " mathvariant=\"bold-italic\"";
        case TEX_MATH_MONO: return " mathvariant=\"monospace\"";
        case TEX_MATH_SANS: return " mathvariant=\"sans-serif\"";
    }
    return "";
}

static void MlToken(const Node *n, Str *o) {
    const int cp = FirstCp(&n->text);
    if (n->text.len == 0) {
        APP(o, "<mrow/>");
        return;
    }
    if (n->big_op) {
        APP(o, "<mo largeop=\"true\"");
        if (!n->limits_above) APP(o, " movablelimits=\"false\"");
        APP(o, ">");
        XmlEscStr(o, &n->text);
        APP(o, "</mo>");
        return;
    }
    if (IsDigits(&n->text)) {
        APP(o, "<mn>");
        XmlEscStr(o, &n->text);
        APP(o, "</mn>");
        return;
    }
    if (n->cls == TEX_MATH_ORD && IsLetterCp(cp)) {
        APP(o, "<mi");
        str_append_cstr(o, Variant(n->face));
        APP(o, ">");
        XmlEscStr(o, &n->text);
        APP(o, "</mi>");
        return;
    }
    if (n->cls == TEX_MATH_ORD && cp != '|' && cp != 0x2016 && cp != '/' && cp != 0x2032 && cp != '!') {
        APP(o, "<mi");
        str_append_cstr(o, Variant(n->face == TEX_MATH_ITALIC ? TEX_MATH_UPRIGHT : n->face));
        APP(o, ">");
        XmlEscStr(o, &n->text);
        APP(o, "</mi>");
        return;
    }
    // An operator, relation, fence or punctuation. A fence written
    // bare (not \left..\right) keeps its size.
    APP(o, "<mo");
    if (n->cls == TEX_MATH_OPEN || n->cls == TEX_MATH_CLOSE || cp == '|' || cp == 0x2016) APP(o, " stretchy=\"false\"");
    APP(o, ">");
    XmlEscStr(o, &n->text);
    APP(o, "</mo>");
}

// Appends `*base` (which it frees) with `n`'s scripts set on it.
static void MlScripts(MathMlWriter *w, Str *base, const Node *n, Str *o) {
    if (!HasScripts(n)) {
        str_append(o, str_view(base));
        str_free(base);
        return;
    }
    const bool limits = (w->display && n->limits_above) || n->limits_always;
    Str sub = STR_INIT, sup = STR_INIT;
    if (n->sub.len > 0) MlNode(w, &n->sub.items[0], &sub);
    if (n->sup.len > 0) MlNode(w, &n->sup.items[0], &sup);
    const char *tag;
    if (sub.len > 0 && sup.len > 0) tag = limits ? "munderover" : "msubsup";
    else if (sub.len > 0) tag = limits ? "munder" : "msub";
    else tag = limits ? "mover" : "msup";
    str_appendf(o, "<%s>", tag);
    str_append(o, str_view(base));
    str_append(o, str_view(&sub));
    str_append(o, str_view(&sup));
    str_appendf(o, "</%s>", tag);
    str_free(base);
    str_free(&sub);
    str_free(&sup);
}

// A row's children as a sequence of elements, a run of digits as one
// number. Sets `*count` to how many elements it wrote.
static void MlItems(MathMlWriter *w, const Node *kids, size_t nkids, int *count, Str *o) {
    *count = 0;
    for (size_t k = 0; k < nkids; ++k) {
        const Node *c = &kids[k];
        if (c->kind == TEX_MATH_TEXT && IsDigits(&c->text) && !HasScripts(c)) {
            Str num = str_from(str_view(&c->text));
            while (k + 1 < nkids && kids[k + 1].kind == TEX_MATH_TEXT && IsDigits(&kids[k + 1].text)) {
                str_append(&num, str_view(&kids[++k].text));
                if (HasScripts(&kids[k])) break;
            }
            Node merged = kids[k];  // (a shallow copy, read only)
            merged.text = num;
            MlNode(w, &merged, o);
            str_free(&num);
        } else if (IsBlankRow(c)) {
            continue;
        } else {
            MlNode(w, c, o);
        }
        ++*count;
    }
}

static void MlGroup(MathMlWriter *w, const Node *kids, size_t nkids, Str *o) {
    int count = 0;
    Str inner = STR_INIT;
    MlItems(w, kids, nkids, &count, &inner);
    if (count == 1) {
        str_append(o, str_view(&inner));
    } else {
        APP(o, "<mrow>");
        str_append(o, str_view(&inner));
        APP(o, "</mrow>");
    }
    str_free(&inner);
}

static void MlGroupList(MathMlWriter *w, const TexMathNodeList *l, Str *o) { MlGroup(w, l->items, l->len, o); }

static void MlNode(MathMlWriter *w, const Node *n, Str *o) {
    Str base = STR_INIT;
    switch (n->kind) {
        case TEX_MATH_TEXT: MlToken(n, &base); break;
        case TEX_MATH_ROW: {
            if (IsWord(n)) {
                Str word = STR_INIT;
                WordText(&word, n);
                // \text{...} with a space in it is prose.
                if (sv_find_char(str_view(&word), ' ', 0) != SV_NPOS) {
                    APP(&base, "<mtext>");
                    XmlEscStr(&base, &word);
                    APP(&base, "</mtext>");
                    str_free(&word);
                    break;
                }
                const TexMathFace f = n->children.items[0].face;
                // An operator name is followed by an invisible apply.
                if (n->cls == TEX_MATH_OP) APP(&base, "<mrow>");
                APP(&base, "<mi");
                str_append_cstr(&base, f == TEX_MATH_UPRIGHT ? "" : Variant(f));
                APP(&base, ">");
                XmlEscStr(&base, &word);
                APP(&base, "</mi>");
                if (n->cls == TEX_MATH_OP) APP(&base, "<mo>&#x2061;</mo></mrow>");
                str_free(&word);
                break;
            }
            MlGroupList(w, &n->children, &base);
            break;
        }
        case TEX_MATH_FRAC:
            APP(&base, "<mfrac");
            if (!n->frac_bar) APP(&base, " linethickness=\"0\"");
            APP(&base, ">");
            MlGroup(w, FracPart(n, 0), 1, &base);
            MlGroup(w, FracPart(n, 1), 1, &base);
            APP(&base, "</mfrac>");
            break;
        case TEX_MATH_SQRT:
            APP(&base, "<msqrt>");
            MlGroupList(w, &n->children, &base);
            APP(&base, "</msqrt>");
            break;
        case TEX_MATH_SPACE: {
            char b[32];
            snprintf(b, sizeof b, "%.3fem", (double)n->space_em);
            APP(o, "<mspace width=\"");
            str_append_cstr(o, b);
            APP(o, "\"/>");
            return;
        }
        case TEX_MATH_FENCED:
            APP(&base, "<mrow>");
            if (n->open_delim.len > 0) {
                APP(&base, "<mo fence=\"true\" stretchy=\"true\">");
                XmlEscStr(&base, &n->open_delim);
                APP(&base, "</mo>");
            }
            MlGroupList(w, &n->children, &base);
            if (n->close_delim.len > 0) {
                APP(&base, "<mo fence=\"true\" stretchy=\"true\">");
                XmlEscStr(&base, &n->close_delim);
                APP(&base, "</mo>");
            }
            APP(&base, "</mrow>");
            break;
        case TEX_MATH_ACCENT: {
            Str inner = STR_INIT;
            MlGroupList(w, &n->children, &inner);
            if (n->accent_brace) {
                // The brace, then its label (limits_always) beyond it.
                str_append_cstr(&base, n->accent_below ? "<munder><mrow>" : "<mover><mrow>");
                str_append(&base, str_view(&inner));
                APP(&base, "</mrow><mo stretchy=\"true\">");
                Utf8(&base, n->accent_below ? 0x23DF : 0x23DE);
                str_append_cstr(&base, n->accent_below ? "</mo></munder>" : "</mo></mover>");
                str_free(&inner);
                break;
            }
            str_append_cstr(&base, n->accent_below ? "<munder accentunder=\"true\">" : "<mover accent=\"true\">");
            str_append(&base, str_view(&inner));
            APP(&base, "<mo stretchy=\"");
            str_append_cstr(&base, n->accent_stretch ? "true" : "false");
            APP(&base, "\">");
            Str mark = STR_INIT;
            SpacingAccent(&mark, &n->accent, n->accent_below);
            XmlEscStr(&base, &mark);
            str_free(&mark);
            APP(&base, "</mo>");
            str_append_cstr(&base, n->accent_below ? "</munder>" : "</mover>");
            str_free(&inner);
            break;
        }
        case TEX_MATH_MATRIX: {
            const size_t cols = MatrixCols(n);
            APP(&base, "<mtable");
            if (n->cells_pair_align) {
                APP(&base, " columnalign=\"");
                for (size_t c = 0; c < cols; ++c) {
                    if (c > 0) APP(&base, " ");
                    str_append_cstr(&base, c % 2 == 0 ? "right" : "left");
                }
                APP(&base, "\"");
            } else if (n->cells_left_align) {
                APP(&base, " columnalign=\"left\"");
            }
            APP(&base, ">");
            for (size_t r = 0; r * cols < n->cells.len; ++r) {
                APP(&base, "<mtr>");
                for (size_t c = 0; c < cols && r * cols + c < n->cells.len; ++c) {
                    APP(&base, "<mtd>");
                    MlGroup(w, &n->cells.items[r * cols + c], 1, &base);
                    APP(&base, "</mtd>");
                }
                APP(&base, "</mtr>");
            }
            APP(&base, "</mtable>");
            break;
        }
        case TEX_MATH_PHANTOM:
            APP(&base, "<mphantom>");
            MlGroupList(w, &n->children, &base);
            APP(&base, "</mphantom>");
            break;
        default: return;
    }
    MlScripts(w, &base, n, o);
}

// --- StarMath -------------------------------------------------------------------
//
// Only what a paragraph's inline maths needs: text style throughout, so a
// big operator carries its limits beside it as scripts. Every word of
// prose is quoted (`and`, `or`, `in` are StarMath keywords), every bare
// delimiter escaped (StarMath insists brackets pair), and a symbol's face
// set explicitly -- StarMath slants every letter it does not know.

static void StarQuote(Str *o, StrView text) {
    APP(o, "\"");
    for (size_t k = 0; k < text.len; k++) {
        const char c = text.ptr[k];
        if (c == '"' || c == '\\') str_push(o, '\\');
        str_push(o, c);
    }
    APP(o, "\"");
}

// A fence's StarMath name for `left`/`right` ("none" for an empty one).
static const char *StarFence(const Str *d) {
    const StrView v = str_view(d);
    if (d->len == 0) return "none";
    if (sv_eq_cstr(v, "(")) return "(";
    if (sv_eq_cstr(v, ")")) return ")";
    if (sv_eq_cstr(v, "[")) return "[";
    if (sv_eq_cstr(v, "]")) return "]";
    if (sv_eq_cstr(v, "{")) return "lbrace";
    if (sv_eq_cstr(v, "}")) return "rbrace";
    const int cp = FirstCp(d);
    switch (cp) {
        case '|': return "lline";
        case 0x2016: return "ldline";
        case 0x27E8: case 0x2329: return "langle";
        case 0x27E9: case 0x232A: return "rangle";
        case 0x2308: return "lceil";
        case 0x2309: return "rceil";
        case 0x230A: return "lfloor";
        case 0x230B: return "rfloor";
        default: return "none";
    }
}

typedef struct StarMathWriter {
    bool display;
} StarMathWriter;

static void StarNode(StarMathWriter *w, const Node *n, Str *o);

static void StarText(const Node *n, Str *o) {
    const Str *t = &n->text;
    const StrView tv = str_view(t);
    if (t->len == 0) {
        APP(o, "{}");
        return;
    }
    const int cp = FirstCp(t);
    // Bare delimiters, escaped so they need no partner.
    if (sv_eq_cstr(tv, "(") || sv_eq_cstr(tv, ")") || sv_eq_cstr(tv, "[") || sv_eq_cstr(tv, "]") || sv_eq_cstr(tv, "{") ||
        sv_eq_cstr(tv, "}")) {
        APP(o, "\\");
        str_append(o, tv);
        return;
    }
    if (cp == '|') {
        str_append_cstr(o, n->cls == TEX_MATH_CLOSE ? "\\rline" : "\\lline");
        return;
    }
    if (cp == 0x2016) {
        str_append_cstr(o, n->cls == TEX_MATH_CLOSE ? "\\rdline" : "\\ldline");
        return;
    }
    if (cp == 0x27E8) {
        APP(o, "\\langle");
        return;
    }
    if (cp == 0x27E9) {
        APP(o, "\\rangle");
        return;
    }
    Str atom = STR_INIT;
    static const char kPlain[] = "+-=<>/*,.;:";
    if (IsDigits(t)) {
        str_append(&atom, tv);
    } else if (cp < 0x80 && !isalnum(cp) && memchr(kPlain, cp, sizeof kPlain - 1) == NULL) {
        StarQuote(&atom, tv);  // `#`, `&`, `%`, `!`, ... all mean something
    } else {
        str_append(&atom, tv);
    }
    if (cp < 0x80 && isalpha(cp) == 0 && !IsLetterCp(cp)) {
        str_append(o, str_view(&atom));
        str_free(&atom);
        return;
    }
    switch (n->face) {
        case TEX_MATH_ITALIC:
            if (IsLetterCp(cp)) APP(o, "ital ");
            break;
        case TEX_MATH_UPRIGHT:
            if (IsLetterCp(cp)) APP(o, "nitalic ");
            break;
        case TEX_MATH_BOLD: APP(o, "bold nitalic "); break;
        case TEX_MATH_BOLD_ITALIC: APP(o, "bold ital "); break;
        case TEX_MATH_MONO: APP(o, "font fixed nitalic "); break;
        case TEX_MATH_SANS: APP(o, "font sans nitalic "); break;
    }
    str_append(o, str_view(&atom));
    str_free(&atom);
}

// Display style's big operators, with their limits over and under:
// StarMath's own `sum from{..} to{..} body`, which (unlike a plain ∑
// with csub/csup) also sets the sign at display size. NULL for an
// operator StarMath has no keyword for.
static const char *StarOperator(const Node *n) {
    if (n->kind == TEX_MATH_TEXT && n->big_op) {
        switch (FirstCp(&n->text)) {
            case 0x2211: return "sum";
            case 0x220F: return "prod";
            case 0x2210: return "coprod";
            case 0x222B: return "int";
            case 0x222C: return "iint";
            case 0x222D: return "iiint";
            case 0x222E: return "lint";
            default: return NULL;
        }
    }
    if (n->kind == TEX_MATH_ROW && n->cls == TEX_MATH_OP && n->limits_above && IsWord(n)) {
        static const char *const k[] = {"lim", "max", "min", "sup", "inf", "liminf", "limsup"};
        Str word = STR_INIT;
        WordText(&word, n);
        const char *hit = NULL;
        for (size_t i = 0; i < sizeof k / sizeof k[0]; i++)
            if (sv_eq_cstr(str_view(&word), k[i])) hit = k[i];
        str_free(&word);
        return hit;
    }
    return NULL;
}

static void StarGroup(StarMathWriter *w, const Node *kids, size_t nkids, Str *out) {
    Str o = STR_INIT;
    for (size_t k = 0; k < nkids; ++k) {
        const Node *c = &kids[k];
        if (IsBlankRow(c)) continue;
        if (o.len > 0) APP(&o, " ");
        const char *op = w->display ? StarOperator(c) : NULL;
        if (!op) {
            StarNode(w, c, &o);
            continue;
        }
        // The operator takes the atom after it as its body (as OMML's
        // n-ary does); one that ends its row gets an empty body.
        APP(&o, "{");
        str_append_cstr(&o, op);
        if (c->sub.len > 0) {
            APP(&o, " from");
            StarGroup(w, c->sub.items, c->sub.len, &o);
        }
        if (c->sup.len > 0) {
            APP(&o, " to");
            StarGroup(w, c->sup.items, c->sup.len, &o);
        }
        size_t next = k + 1;
        while (next < nkids && IsBlankRow(&kids[next])) ++next;
        const bool operand = next < nkids && kids[next].cls != TEX_MATH_REL && kids[next].cls != TEX_MATH_BIN &&
                             kids[next].cls != TEX_MATH_PUNCT && kids[next].cls != TEX_MATH_CLOSE;
        if (operand) {
            APP(&o, " ");
            StarNode(w, &kids[next], &o);
            k = next;
        } else {
            APP(&o, " {}");
        }
        APP(&o, "}");
    }
    // A relation needs something either side of it in StarMath (`> 0`
    // alone, a brace's label, is a syntax error): an empty group.
    const Node *first = NULL, *last = NULL;
    for (size_t k = 0; k < nkids; ++k) {
        const Node *c = &kids[k];
        if (IsBlankRow(c)) continue;
        if (!first) first = c;
        last = c;
    }
    APP(out, "{");
    if (first && first->kind == TEX_MATH_TEXT && first->cls == TEX_MATH_REL) APP(out, "{} ");
    str_append(out, str_view(&o));
    if (last && last->kind == TEX_MATH_TEXT && (last->cls == TEX_MATH_REL || last->cls == TEX_MATH_BIN) &&
        (first != last || last->cls == TEX_MATH_REL))
        APP(out, " {}");
    APP(out, "}");
    str_free(&o);
}

static void StarGroupList(StarMathWriter *w, const TexMathNodeList *l, Str *o) { StarGroup(w, l->items, l->len, o); }

// Appends `*base` (which it frees) with `n`'s scripts set on it.
static void StarScripts(StarMathWriter *w, Str *base, const Node *n, Str *out) {
    const bool scripts = HasScripts(n);
    if (scripts) APP(out, "{");
    str_append(out, str_view(base));
    str_free(base);
    // Stacked over/under (\overset, a brace's label) is csup/csub.
    const bool limits = (w->display && n->limits_above) || n->limits_always;
    if (n->sub.len > 0) {
        str_append_cstr(out, limits ? " csub " : "_");
        StarGroupList(w, &n->sub, out);
    }
    if (n->sup.len > 0) {
        str_append_cstr(out, limits ? " csup " : "^");
        StarGroupList(w, &n->sup, out);
    }
    if (scripts) APP(out, "}");
}

static void StarNode(StarMathWriter *w, const Node *n, Str *o) {
    Str base = STR_INIT;
    const Node *scripted = n;
    Node rest;
    switch (n->kind) {
        // Bare, not braced: a braced `{+}` is an operator with no operands.
        case TEX_MATH_TEXT:
            if (HasScripts(n)) {
                APP(&base, "{");
                StarText(n, &base);
                APP(&base, "}");
            } else {
                StarText(n, &base);
            }
            break;
        case TEX_MATH_ROW:
            if (IsWord(n)) {
                Str word = STR_INIT;
                WordText(&word, n);
                if (sv_find_char(str_view(&word), ' ', 0) != SV_NPOS) {
                    StarQuote(&base, str_view(&word));
                } else {
                    APP(&base, "{func ");
                    StarQuote(&base, str_view(&word));
                    APP(&base, "}");
                }
                str_free(&word);
                break;
            }
            StarGroupList(w, &n->children, &base);
            break;
        case TEX_MATH_FRAC: {
            // A fraction's parts are text style, even in a display: a
            // sum there keeps its limits beside it, as TeX sets it.
            const bool was_display = w->display;
            w->display = false;
            Str num = STR_INIT, den = STR_INIT;
            StarGroup(w, FracPart(n, 0), 1, &num);
            StarGroup(w, FracPart(n, 1), 1, &den);
            w->display = was_display;
            if (!n->frac_bar) {
                APP(&base, "{stack{");
                str_append(&base, str_view(&num));
                APP(&base, " # ");
                str_append(&base, str_view(&den));
                APP(&base, "}}");
            } else {
                APP(&base, "{");
                str_append(&base, str_view(&num));
                APP(&base, " over ");
                str_append(&base, str_view(&den));
                APP(&base, "}");
            }
            str_free(&num);
            str_free(&den);
            break;
        }
        case TEX_MATH_SQRT:
            APP(&base, "{sqrt");
            StarGroupList(w, &n->children, &base);
            APP(&base, "}");
            break;
        case TEX_MATH_SPACE: {
            const double em = (double)n->space_em;
            if (em <= 0.0) return;
            if (em >= 1.5) APP(o, "~~");
            else if (em >= 0.3) APP(o, "~");
            else APP(o, "`");
            return;
        }
        case TEX_MATH_FENCED:
            APP(&base, "{left ");
            str_append_cstr(&base, StarFence(&n->open_delim));
            APP(&base, " ");
            StarGroupList(w, &n->children, &base);
            APP(&base, " right ");
            str_append_cstr(&base, StarFence(&n->close_delim));
            APP(&base, "}");
            break;
        case TEX_MATH_ACCENT: {
            if (n->accent_brace) {
                // `{base} underbrace {label}`: StarMath's brace takes its
                // label as an operand, so that label is not a script.
                rest = *n;  // (a shallow copy, read only)
                TexMathNodeList *label = n->accent_below ? &rest.sub : &rest.sup;
                APP(&base, "{");
                StarGroupList(w, &n->children, &base);
                str_append_cstr(&base, n->accent_below ? " underbrace " : " overbrace ");
                if (label->len == 0) APP(&base, "{}");
                else StarGroupList(w, label, &base);
                APP(&base, "}");
                label->len = 0;
                rest.limits_always = false;
                scripted = &rest;
                break;
            }
            const char *cmd;
            switch (FirstCp(&n->accent)) {
                case 0x5E: cmd = n->accent_stretch ? "widehat" : "hat"; break;
                case 0x7E: cmd = n->accent_stretch ? "widetilde" : "tilde"; break;
                case 0x2192: cmd = "vec"; break;
                case 0xB7: cmd = "dot"; break;
                case 0xA8: cmd = "ddot"; break;
                case 0x2C7: cmd = "check"; break;
                case 0x2D8: cmd = "breve"; break;
                case 0xB4: cmd = "acute"; break;
                case 0x60: cmd = "grave"; break;
                case 0xB0: cmd = "circle"; break;
                default: cmd = n->accent_below ? "underline" : "overline";
            }
            APP(&base, "{");
            str_append_cstr(&base, cmd);
            StarGroupList(w, &n->children, &base);
            APP(&base, "}");
            break;
        }
        case TEX_MATH_MATRIX: {
            const size_t cols = MatrixCols(n);
            APP(&base, "{matrix{");
            for (size_t k = 0; k < n->cells.len; ++k) {
                if (k > 0) str_append_cstr(&base, k % cols == 0 ? " ## " : " # ");
                const bool right = n->cells_pair_align && (k % cols) % 2 == 0;
                str_append_cstr(&base, right ? "alignr " : n->cells_left_align ? "alignl " : "");
                StarGroup(w, &n->cells.items[k], 1, &base);
            }
            APP(&base, "}}");
            break;
        }
        case TEX_MATH_PHANTOM:
            APP(&base, "{phantom");
            StarGroupList(w, &n->children, &base);
            APP(&base, "}");
            break;
        default: return;
    }
    StarScripts(w, &base, scripted, o);
}

static bool NeedsLayout(const Node *n) {
    switch (n->kind) {
        case TEX_MATH_FRAC:
        case TEX_MATH_MATRIX:
        case TEX_MATH_ACCENT: return true;
        case TEX_MATH_SQRT: {
            // √x reads fine as text; √(x² + y²) does not.
            const Node *r = n->children.len == 0 ? NULL : &n->children.items[0];
            while (r && r->kind == TEX_MATH_ROW && r->children.len == 1 && !HasScripts(r)) r = &r->children.items[0];
            if (!r || r->kind != TEX_MATH_TEXT || HasScripts(r)) return true;
            break;
        }
        default: break;
    }
    if (n->sub.len > 0 && n->sup.len > 0) return true;
    if (n->big_op && HasScripts(n)) return true;
    // A script that is itself two-dimensional, or longer than a few symbols.
    for (size_t k = 0; k < n->sub.len; k++)
        if (NeedsLayout(&n->sub.items[k])) return true;
    for (size_t k = 0; k < n->sup.len; k++)
        if (NeedsLayout(&n->sup.items[k])) return true;
    for (size_t k = 0; k < n->children.len; k++)
        if (NeedsLayout(&n->children.items[k])) return true;
    for (size_t k = 0; k < n->cells.len; k++)
        if (NeedsLayout(&n->cells.items[k])) return true;
    return false;
}

// --- OMML -----------------------------------------------------------------------

typedef struct OmmlWriter {
    StrView run_props;
    bool display;
} OmmlWriter;

static void OmNode(OmmlWriter *w, const Node *n, Str *o);
static void OmItems(OmmlWriter *w, const Node *kids, size_t nkids, Str *o);

static void OmRun(OmmlWriter *w, StrView text, TexMathFace face, Str *o) {
    const char *sty = "";
    switch (face) {
        case TEX_MATH_ITALIC: break;
        case TEX_MATH_UPRIGHT:
        case TEX_MATH_MONO:
        case TEX_MATH_SANS: sty = "p"; break;
        case TEX_MATH_BOLD: sty = "b"; break;
        case TEX_MATH_BOLD_ITALIC: sty = "bi"; break;
    }
    APP(o, "<m:r>");
    if (*sty) str_appendf(o, "<m:rPr><m:sty m:val=\"%s\"/></m:rPr>", sty);
    str_append(o, w->run_props);
    APP(o, "<m:t xml:space=\"preserve\">");
    XmlEsc(o, text);
    APP(o, "</m:t></m:r>");
}

static void OmArg(OmmlWriter *w, const char *tag, const Node *kids, size_t nkids, Str *o) {
    str_appendf(o, "<m:%s>", tag);
    OmItems(w, kids, nkids, o);
    str_appendf(o, "</m:%s>", tag);
}

static void OmArgList(OmmlWriter *w, const char *tag, const TexMathNodeList *l, Str *o) { OmArg(w, tag, l->items, l->len, o); }

// Appends `*base` (which it frees) with `n`'s scripts set on it.
static void OmScripts(OmmlWriter *w, Str *base, const Node *n, Str *o) {
    if (!HasScripts(n)) {
        str_append(o, str_view(base));
        str_free(base);
        return;
    }
    if ((w->display && n->limits_above) || n->limits_always) {
        Str cur = *base;
        if (n->sup.len > 0) {
            Str next = STR_INIT;
            APP(&next, "<m:limUpp><m:e>");
            str_append(&next, str_view(&cur));
            APP(&next, "</m:e>");
            OmArgList(w, "lim", &n->sup, &next);
            APP(&next, "</m:limUpp>");
            str_free(&cur);
            cur = next;
        }
        if (n->sub.len > 0) {
            Str next = STR_INIT;
            APP(&next, "<m:limLow><m:e>");
            str_append(&next, str_view(&cur));
            APP(&next, "</m:e>");
            OmArgList(w, "lim", &n->sub, &next);
            APP(&next, "</m:limLow>");
            str_free(&cur);
            cur = next;
        }
        str_append(o, str_view(&cur));
        str_free(&cur);
        str_init(base);
        return;
    }
    if (n->sub.len > 0 && n->sup.len > 0) {
        APP(o, "<m:sSubSup><m:e>");
        str_append(o, str_view(base));
        APP(o, "</m:e>");
        OmArgList(w, "sub", &n->sub, o);
        OmArgList(w, "sup", &n->sup, o);
        APP(o, "</m:sSubSup>");
    } else if (n->sub.len > 0) {
        APP(o, "<m:sSub><m:e>");
        str_append(o, str_view(base));
        APP(o, "</m:e>");
        OmArgList(w, "sub", &n->sub, o);
        APP(o, "</m:sSub>");
    } else {
        APP(o, "<m:sSup><m:e>");
        str_append(o, str_view(base));
        APP(o, "</m:e>");
        OmArgList(w, "sup", &n->sup, o);
        APP(o, "</m:sSup>");
    }
    str_free(base);
}

// A big operator (\sum, \int) as an n-ary: its limits, and as its
// operand the atom after it.
static void OmNary(OmmlWriter *w, const Node *op, const Node *operand, Str *o) {
    APP(o, "<m:nary><m:naryPr><m:chr m:val=\"");
    XmlEscStr(o, &op->text);
    APP(o, "\"/><m:limLoc m:val=\"");
    str_append_cstr(o, w->display && op->limits_above ? "undOvr" : "subSup");
    APP(o, "\"/>");
    if (op->sub.len == 0) APP(o, "<m:subHide m:val=\"1\"/>");
    if (op->sup.len == 0) APP(o, "<m:supHide m:val=\"1\"/>");
    APP(o, "</m:naryPr>");
    OmArgList(w, "sub", &op->sub, o);
    OmArgList(w, "sup", &op->sup, o);
    APP(o, "<m:e>");
    if (operand) OmNode(w, operand, o);
    APP(o, "</m:e></m:nary>");
}

static void OmItems(OmmlWriter *w, const Node *kids, size_t nkids, Str *o) {
    Str pending = STR_INIT;
    TexMathFace pending_face = TEX_MATH_ITALIC;
#define FLUSH()                                                                 \
    do {                                                                        \
        if (pending.len > 0) OmRun(w, str_view(&pending), pending_face, o);     \
        str_clear(&pending);                                                    \
    } while (0)
    for (size_t k = 0; k < nkids; ++k) {
        const Node *c = &kids[k];
        if (c->kind == TEX_MATH_TEXT && !HasScripts(c) && !c->big_op) {
            if (pending.len > 0 && c->face != pending_face) FLUSH();
            pending_face = c->face;
            str_append(&pending, str_view(&c->text));
            continue;
        }
        FLUSH();
        if (c->kind == TEX_MATH_TEXT && c->big_op) {
            const Node *operand = NULL;
            if (k + 1 < nkids && kids[k + 1].cls != TEX_MATH_REL && kids[k + 1].cls != TEX_MATH_BIN &&
                kids[k + 1].cls != TEX_MATH_PUNCT && kids[k + 1].cls != TEX_MATH_CLOSE)
                operand = &kids[++k];
            OmNary(w, c, operand, o);
            continue;
        }
        OmNode(w, c, o);
    }
    FLUSH();
#undef FLUSH
    str_free(&pending);
}

static void OmNode(OmmlWriter *w, const Node *n, Str *o) {
    Str base = STR_INIT;
    switch (n->kind) {
        case TEX_MATH_TEXT:
            if (n->big_op) {
                OmNary(w, n, NULL, o);
                return;
            }
            OmRun(w, str_view(&n->text), n->face, &base);
            break;
        case TEX_MATH_ROW:
            if (IsWord(n)) {
                Str word = STR_INIT;
                WordText(&word, n);
                OmRun(w, str_view(&word), n->children.items[0].face, &base);
                str_free(&word);
                break;
            }
            OmItems(w, n->children.items, n->children.len, &base);
            break;
        case TEX_MATH_FRAC:
            APP(&base, "<m:f>");
            if (!n->frac_bar) APP(&base, "<m:fPr><m:type m:val=\"noBar\"/></m:fPr>");
            OmArg(w, "num", FracPart(n, 0), 1, &base);
            OmArg(w, "den", FracPart(n, 1), 1, &base);
            APP(&base, "</m:f>");
            break;
        case TEX_MATH_SQRT:
            APP(&base, "<m:rad><m:radPr><m:degHide m:val=\"1\"/></m:radPr><m:deg/>");
            OmArgList(w, "e", &n->children, &base);
            APP(&base, "</m:rad>");
            break;
        case TEX_MATH_SPACE: {
            const double em = (double)n->space_em;
            if (em <= 0.0) return;
            Str sp = STR_INIT;
            double left = em;
            while (left >= 0.95) {
                Utf8(&sp, 0x2003);
                left -= 1.0;
            }
            if (left >= 0.4) Utf8(&sp, 0x2002);
            else if (left >= 0.27) Utf8(&sp, 0x2004);
            else if (left >= 0.1) Utf8(&sp, 0x2009);
            if (sp.len > 0) OmRun(w, str_view(&sp), TEX_MATH_UPRIGHT, o);
            str_free(&sp);
            return;
        }
        case TEX_MATH_FENCED:
            APP(&base, "<m:d><m:dPr><m:begChr m:val=\"");
            XmlEscStr(&base, &n->open_delim);
            APP(&base, "\"/><m:endChr m:val=\"");
            XmlEscStr(&base, &n->close_delim);
            APP(&base, "\"/></m:dPr>");
            OmArgList(w, "e", &n->children, &base);
            APP(&base, "</m:d>");
            break;
        case TEX_MATH_ACCENT:
            if (n->accent_brace) {
                APP(&base, "<m:groupChr><m:groupChrPr><m:chr m:val=\"");
                Utf8(&base, n->accent_below ? 0x23DF : 0x23DE);
                APP(&base, "\"/><m:pos m:val=\"");
                str_append_cstr(&base, n->accent_below ? "bot" : "top");
                APP(&base, "\"/><m:vertJc m:val=\"");
                str_append_cstr(&base, n->accent_below ? "top" : "bot");
                APP(&base, "\"/></m:groupChrPr>");
                OmArgList(w, "e", &n->children, &base);
                APP(&base, "</m:groupChr>");
                break;
            }
            if (n->accent.len == 0 && n->accent_stretch) {
                APP(&base, "<m:bar><m:barPr><m:pos m:val=\"");
                str_append_cstr(&base, n->accent_below ? "bot" : "top");
                APP(&base, "\"/></m:barPr>");
                OmArgList(w, "e", &n->children, &base);
                APP(&base, "</m:bar>");
                break;
            }
            {
                const int comb = CombiningAccent(&n->accent, n->accent_below);
                Str mark = STR_INIT;
                Utf8(&mark, comb ? comb : 0x302);
                APP(&base, "<m:acc><m:accPr><m:chr m:val=\"");
                XmlEscStr(&base, &mark);
                APP(&base, "\"/></m:accPr>");
                str_free(&mark);
                OmArgList(w, "e", &n->children, &base);
                APP(&base, "</m:acc>");
            }
            break;
        case TEX_MATH_MATRIX: {
            const size_t cols = MatrixCols(n);
            APP(&base, "<m:m>");
            if (n->cells_pair_align) {
                APP(&base, "<m:mPr><m:mcs>");
                for (size_t c = 0; c < cols; ++c) {
                    APP(&base, "<m:mc><m:mcPr><m:count m:val=\"1\"/><m:mcJc m:val=\"");
                    str_append_cstr(&base, c % 2 == 0 ? "right" : "left");
                    APP(&base, "\"/></m:mcPr></m:mc>");
                }
                APP(&base, "</m:mcs></m:mPr>");
            } else if (n->cells_left_align) {
                str_appendf(&base, "<m:mPr><m:mcs><m:mc><m:mcPr><m:count m:val=\"%zu\"/><m:mcJc m:val=\"left\"/></m:mcPr></m:mc></m:mcs></m:mPr>",
                            cols);
            }
            for (size_t r = 0; r * cols < n->cells.len; ++r) {
                APP(&base, "<m:mr>");
                for (size_t c = 0; c < cols && r * cols + c < n->cells.len; ++c) OmArg(w, "e", &n->cells.items[r * cols + c], 1, &base);
                APP(&base, "</m:mr>");
            }
            APP(&base, "</m:m>");
            break;
        }
        case TEX_MATH_PHANTOM:
            APP(&base, "<m:phant>");
            OmArgList(w, "e", &n->children, &base);
            APP(&base, "</m:phant>");
            break;
        default: return;
    }
    OmScripts(w, &base, n, o);
}

// --- Text runs --------------------------------------------------------------------

typedef struct TextRunWriter {
    TexTextRunList out;
} TextRunWriter;

static void TrNode(TextRunWriter *w, const Node *n, int script);

static void Put(TextRunWriter *w, StrView text, bool italic, bool bold, int script) {
    if (text.len == 0) return;
    if (w->out.len > 0) {
        TexTextRun *back = &array_last(&w->out);
        if (back->italic == italic && back->bold == bold && back->script == script) {
            str_append(&back->text, text);
            return;
        }
    }
    TexTextRun r;
    r.text = str_from(text);
    r.italic = italic;
    r.bold = bold;
    r.script = script;
    array_push(&w->out, r);
}

static void PutCp(TextRunWriter *w, int cp, int script) {
    Str s = STR_INIT;
    Utf8(&s, cp);
    Put(w, str_view(&s), false, false, script);
    str_free(&s);
}

// Whether `n` reads as one piece written inline (no parentheses needed
// round it as a fraction's numerator, a root's radicand).
static bool Simple(const Node *n) {
    if (n->kind == TEX_MATH_TEXT || n->kind == TEX_MATH_FENCED) return true;
    if (n->kind != TEX_MATH_ROW) return false;
    if (IsWord(n)) return true;
    int atoms = 0;
    for (size_t k = 0; k < n->children.len; k++) {
        const Node *c = &n->children.items[k];
        if (c->kind == TEX_MATH_ROW && c->children.len == 0) continue;
        if (c->kind != TEX_MATH_TEXT || !IsDigits(&c->text)) ++atoms;
    }
    if (atoms > 1) return false;
    for (size_t k = 0; k < n->children.len; k++)
        if (!Simple(&n->children.items[k])) return false;
    return true;
}

static void Wrapped(TextRunWriter *w, const Node *n, int script) {
    const bool paren = !Simple(n);
    if (paren) Put(w, SV_LIT("("), false, false, script);
    TrNode(w, n, script);
    if (paren) Put(w, SV_LIT(")"), false, false, script);
}

static void TrScripts(TextRunWriter *w, const Node *n, int script) {
    // Nested scripts stay at the one level text can show.
    for (size_t k = 0; k < n->sub.len; k++) TrNode(w, &n->sub.items[k], script != 0 ? script : -1);
    for (size_t k = 0; k < n->sup.len; k++) TrNode(w, &n->sup.items[k], script != 0 ? script : 1);
}

static void TrRow(TextRunWriter *w, const TexMathNodeList *kids, int script) {
    const Node **terms = (const Node **)xmalloc(xmul(kids->len + 1, sizeof *terms));
    TexMathKind *kinds = (TexMathKind *)xmalloc(xmul(kids->len + 1, sizeof *kinds));
    TexMathClass *classes = (TexMathClass *)xmalloc(xmul(kids->len + 1, sizeof *classes));
    size_t n = 0;
    for (size_t k = 0; k < kids->len; k++) {
        const Node *c = &kids->items[k];
        if (IsBlankRow(c)) continue;
        terms[n] = c;
        kinds[n] = c->kind;
        classes[n] = c->cls;
        n++;
    }
    tex_math_reclassify_row(kinds, classes, n);
    for (size_t k = 0; k < n; ++k) {
        // Air round relations and binary operators, as TeX sets it.
        const bool spaced = script == 0 && (classes[k] == TEX_MATH_REL || classes[k] == TEX_MATH_BIN);
        if (spaced && k > 0) Put(w, SV_LIT(" "), false, false, script);
        TrNode(w, terms[k], script);
        if (spaced && k + 1 < n) Put(w, SV_LIT(" "), false, false, script);
        if (script == 0 && classes[k] == TEX_MATH_PUNCT && k + 1 < n) Put(w, SV_LIT(" "), false, false, script);
    }
    free(terms);
    free(kinds);
    free(classes);
}

static void TrNode(TextRunWriter *w, const Node *n, int script) {
    switch (n->kind) {
        case TEX_MATH_TEXT:
            Put(w, str_view(&n->text), n->face == TEX_MATH_ITALIC || n->face == TEX_MATH_BOLD_ITALIC,
                n->face == TEX_MATH_BOLD || n->face == TEX_MATH_BOLD_ITALIC, script);
            break;
        case TEX_MATH_ROW:
            if (IsWord(n)) {
                const TexMathFace f = n->children.items[0].face;
                Str word = STR_INIT;
                WordText(&word, n);
                Put(w, str_view(&word), false, f == TEX_MATH_BOLD, script);
                str_free(&word);
                if (n->cls == TEX_MATH_OP && !HasScripts(n) && script == 0) Put(w, SV_LIT(" "), false, false, script);
            } else {
                TrRow(w, &n->children, script);
            }
            break;
        case TEX_MATH_FRAC:
            Wrapped(w, &n->children.items[0], script);
            Put(w, SV_LIT("/"), false, false, script);
            if (n->children.len > 1) Wrapped(w, &n->children.items[1], script);
            break;
        case TEX_MATH_SQRT:
            PutCp(w, 0x221A, script);
            if (n->children.len > 0) Wrapped(w, &n->children.items[0], script);
            break;
        case TEX_MATH_SPACE:
            if ((double)n->space_em >= 0.25) Put(w, SV_LIT(" "), false, false, script);
            else if ((double)n->space_em >= 0.1) PutCp(w, 0x2009, script);
            break;
        case TEX_MATH_FENCED:
            Put(w, str_view(&n->open_delim), false, false, script);
            for (size_t k = 0; k < n->children.len; k++) TrNode(w, &n->children.items[k], script);
            Put(w, str_view(&n->close_delim), false, false, script);
            break;
        case TEX_MATH_ACCENT: {
            const size_t before = w->out.len;
            for (size_t k = 0; k < n->children.len; k++) TrNode(w, &n->children.items[k], script);
            // The mark combines with the last character set.
            const int comb = n->accent_brace ? 0 : CombiningAccent(&n->accent, n->accent_below);
            if (comb != 0 && w->out.len > before) Utf8(&array_last(&w->out).text, comb);
            break;
        }
        case TEX_MATH_MATRIX: {
            const size_t cols = MatrixCols(n);
            for (size_t k = 0; k < n->cells.len; ++k) {
                if (k > 0) Put(w, k % cols == 0 ? SV_LIT("; ") : SV_LIT(", "), false, false, script);
                TrNode(w, &n->cells.items[k], script);
            }
            break;
        }
        case TEX_MATH_PHANTOM: break;
    }
    TrScripts(w, n, script);
}

// --- Extent ------------------------------------------------------------------------
//
// Calibrated against LibreOffice Math's own layout of the same MathML (the
// visual area it gives a formula object): a formula object is stretched to
// whatever frame it is given, so the frame has to be the formula's size.

#define kAsc 0.8
#define kDesc 0.3

typedef struct Extent {
    // Above and below the maths axis's baseline, and across.
    double w, asc, desc;
} Extent;

static Extent NewExtent(void) {
    Extent e = {0, kAsc, kDesc};
    return e;
}

static double ExtentH(Extent e) { return e.asc + e.desc; }

// std::max's choice: `a` unless it is less than `b`.
static double DMax(double a, double b) { return a < b ? b : a; }

// One glyph's advance, in ems.
static double GlyphEm(int cp) {
    if (cp >= 'a' && cp <= 'z') return 0.6;
    if (cp >= 'A' && cp <= 'Z') return 0.72;
    if (cp >= '0' && cp <= '9') return 0.5;
    if (cp >= 0x3B1 && cp <= 0x3C9) return 0.6;
    if (cp >= 0x391 && cp <= 0x3A9) return 0.7;
    if (cp == '|' || cp == 0x2223) return 0.45;
    if (cp == '/') return 0.9;  // (set with an operator's air round it)
    if (cp == '(' || cp == ')' || cp == '[' || cp == ']' || cp == ',' || cp == '.' || cp == ';' || cp == ':') return 0.33;
    return 0.6;
}

static Extent Measure(const Node *n, bool display, bool script);

static Extent MeasureRow(const TexMathNodeList *kids, bool display, bool script) {
    Extent r = NewExtent();
    for (size_t k = 0; k < kids->len; k++) {
        const Extent x = Measure(&kids->items[k], display, script);
        r.w += x.w;
        r.asc = DMax(r.asc, x.asc);
        r.desc = DMax(r.desc, x.desc);
    }
    return r;
}

static Extent Measure(const Node *n, bool display, bool script) {
    Extent e = NewExtent();
    switch (n->kind) {
        case TEX_MATH_TEXT: {
            e.w = 0;
            for (size_t k = 0; k < n->text.len; ++k)
                if (((unsigned char)n->text.ptr[k] & 0xC0) != 0x80) e.w += GlyphEm(FirstCpN(n->text.ptr + k, n->text.len - k));
            // The air TeX (and LibreOffice) puts round a relation or an operator.
            if (!script && (n->cls == TEX_MATH_REL || n->cls == TEX_MATH_BIN)) e.w += 0.1;
            if (!script && n->cls == TEX_MATH_PUNCT) e.w += 0.2;
            if (n->big_op && display) {
                e.w = 1.0;
                e.asc = 1.2;
                e.desc = 0.4;
            }
            break;
        }
        case TEX_MATH_ROW: e = MeasureRow(&n->children, display, script); break;
        case TEX_MATH_FRAC: {
            const Extent a = Measure(&n->children.items[0], display, script),
                         b = n->children.len > 1 ? Measure(&n->children.items[1], display, script) : NewExtent();
            e.w = DMax(a.w, b.w) + 0.2;
            e.asc = ExtentH(a) + 0.3;
            e.desc = ExtentH(b) - 0.15;
            break;
        }
        case TEX_MATH_SQRT:
            e = MeasureRow(&n->children, display, script);
            e.w += 0.6;
            e.asc += 0.1;
            break;
        case TEX_MATH_SPACE: e.w = (double)n->space_em; break;
        case TEX_MATH_FENCED:
            e = MeasureRow(&n->children, display, script);
            e.w += 0.6;
            // Fences stretched round something taller than a line overshoot
            // it -- save a matrix's, which LibreOffice fits to the rows.
            if (ExtentH(e) > 1.3 && (n->open_delim.len > 0 || n->close_delim.len > 0) &&
                !(n->children.len == 1 && n->children.items[0].kind == TEX_MATH_MATRIX)) {
                e.asc += 0.12;
                e.desc += 0.12;
            }
            break;
        case TEX_MATH_ACCENT:
            e = MeasureRow(&n->children, display, script);
            if (n->accent_brace) {
                if (n->accent_below) e.desc += 0.35;
                else e.asc += 0.35;
            } else {
                e.asc += 0.1;
            }
            break;
        case TEX_MATH_MATRIX: {
            const size_t cols = MatrixCols(n);
            double *widths = (double *)xcalloc(cols, sizeof *widths);
            double h = 0;
            for (size_t r = 0; r * cols < n->cells.len; ++r) {
                double rh = ExtentH(NewExtent());
                for (size_t c = 0; c < cols && r * cols + c < n->cells.len; ++c) {
                    const Extent x = Measure(&n->cells.items[r * cols + c], display, script);
                    widths[c] = DMax(widths[c], x.w);
                    rh = DMax(rh, ExtentH(x));
                }
                h += rh + 0.15;
            }
            for (size_t c = 0; c < cols; c++) e.w += widths[c] + 0.45;
            free(widths);
            // Centred on the axis.
            e.asc = DMax(kAsc, h / 2 + 0.25);
            e.desc = DMax(kDesc, h / 2 - 0.25);
            break;
        }
        case TEX_MATH_PHANTOM: e = MeasureRow(&n->children, display, script); break;
    }
    if (HasScripts(n)) {
        const bool limits = (display && n->limits_above) || n->limits_always;
        double sw = 0;
        for (size_t k = 0; k < n->sub.len; k++) {
            const Extent x = Measure(&n->sub.items[k], display, true);
            sw = DMax(sw, x.w * 0.7);
            e.desc += limits ? ExtentH(x) * 0.55 : 0.15 + (ExtentH(x) - ExtentH(NewExtent())) * 0.7;
        }
        for (size_t k = 0; k < n->sup.len; k++) {
            const Extent x = Measure(&n->sup.items[k], display, true);
            sw = DMax(sw, x.w * 0.7);
            e.asc += limits ? ExtentH(x) * 0.55 : 0.15 + (ExtentH(x) - ExtentH(NewExtent())) * 0.7;
        }
        if (limits) e.w = DMax(e.w, sw);
        else e.w += sw;
    }
    return e;
}

// --- entry points ---------------------------------------------------------------

static bool StartsWithMrow(const Str *s) { return sv_starts_with(str_view(s), SV_LIT("<mrow")); }

static void MathOpen(Str *o, bool display) {
    APP(o, "<math xmlns=\"http://www.w3.org/1998/Math/MathML\" display=\"");
    str_append_cstr(o, display ? "block" : "inline");
    APP(o, "\"><semantics>");
}

static void AppendWrappedBody(Str *o, Str *body) {
    if (!StartsWithMrow(body)) APP(o, "<mrow>");
    str_append(o, str_view(body));
    if (!StartsWithMrow(body)) APP(o, "</mrow>");
}

Str tex_to_mathml(StrView latex, bool display) {
    MathMlWriter w = {display};
    TexMathNode root = tex_math_parse(latex);
    Str body = STR_INIT;
    MlGroup(&w, &root, 1, &body);
    tex_math_node_free(&root);
    Str o = STR_INIT;
    MathOpen(&o, display);
    AppendWrappedBody(&o, &body);
    APP(&o, "<annotation encoding=\"application/x-tex\">");
    XmlEsc(&o, latex);
    APP(&o, "</annotation></semantics></math>");
    str_free(&body);
    return o;
}

Str tex_to_mathml_body(StrView latex, bool display) {
    MathMlWriter w = {display};
    TexMathNode root = tex_math_parse(latex);
    Str body = STR_INIT;
    MlGroup(&w, &root, 1, &body);
    tex_math_node_free(&root);
    return body;
}

Str tex_to_starmath(StrView latex, bool display) {
    StarMathWriter w = {display};
    TexMathNode root = tex_math_parse(latex);
    Str o = STR_INIT;
    StarNode(&w, &root, &o);
    tex_math_node_free(&root);
    return o;
}

Str tex_to_libreoffice_mathml(StrView latex, bool display) {
    Str body = tex_to_mathml_body(latex, display);
    Str star = tex_to_starmath(latex, display);
    Str o = STR_INIT;
    MathOpen(&o, display);
    AppendWrappedBody(&o, &body);
    APP(&o, "<annotation encoding=\"StarMath 5.0\">");
    XmlEscStr(&o, &star);
    APP(&o, "</annotation><annotation encoding=\"application/x-tex\">");
    XmlEsc(&o, latex);
    APP(&o, "</annotation></semantics></math>");
    str_free(&body);
    str_free(&star);
    return o;
}

bool tex_needs_layout(StrView latex) {
    TexMathNode root = tex_math_parse(latex);
    const bool needs = NeedsLayout(&root);
    tex_math_node_free(&root);
    return needs;
}

Str tex_to_omml(StrView latex, StrView run_props) {
    // (The caller's <m:oMathPara> is what makes it display maths.)
    OmmlWriter w = {run_props, true};
    TexMathNode root = tex_math_parse(latex);
    Str o = STR_INIT;
    APP(&o, "<m:oMath>");
    OmItems(&w, &root, 1, &o);
    APP(&o, "</m:oMath>");
    tex_math_node_free(&root);
    return o;
}

TexTextRunList tex_to_text_runs(StrView latex) {
    TextRunWriter w;
    memset(&w, 0, sizeof w);
    TexMathNode root = tex_math_parse(latex);
    TrNode(&w, &root, 0);
    tex_math_node_free(&root);
    return w.out;
}

void tex_text_runs_free(TexTextRunList *runs) {
    for (size_t k = 0; k < runs->len; k++) str_free(&runs->items[k].text);
    array_free(runs);
}

Str tex_to_plain_text(StrView latex) {
    TexTextRunList runs = tex_to_text_runs(latex);
    Str t = STR_INIT;
    for (size_t k = 0; k < runs.len; k++) str_append(&t, str_view(&runs.items[k].text));
    tex_text_runs_free(&runs);
    return t;
}

void tex_math_extent(StrView latex, bool display, double *width_em, double *height_em, double *ascent_em) {
    TexMathNode root = tex_math_parse(latex);
    const Extent e = Measure(&root, display, false);
    tex_math_node_free(&root);
    if (width_em) *width_em = e.w;
    if (height_em) *height_em = ExtentH(e);
    if (ascent_em) *ascent_em = e.asc;
}
