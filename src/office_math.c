// Office maths as TeX (office_math.h) -- mepml's importers and the
// presentation editor's readers share it.
#include "office_math.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "base/mem.h"

static bool is_alpha(char c) { return isalpha((unsigned char)c) != 0; }

static bool sv_is(StrView s, const char *lit) { return sv_eq(s, sv_from_cstr(lit)); }

// Trims " \t\r\n" from both ends (a copy).
static Str trim_copy(StrView s) {
    size_t a = 0, b = s.len;
    while (a < b && strchr(" \t\r\n", s.ptr[a]) && s.ptr[a]) a++;
    while (b > a && strchr(" \t\r\n", s.ptr[b - 1]) && s.ptr[b - 1]) b--;
    return str_from(sv_sub(s, a, b - a));
}

typedef struct {
    const char *from, *to;
} SymPair;

// One character (or name) of maths text as TeX. (A key listed twice -- "∗"
// -- maps to its first entry, as the std::map this was built from kept.)
static const SymPair kSym[] = {
    {"α", "\\alpha"},  {"β", "\\beta"},     {"γ", "\\gamma"},  {"δ", "\\delta"},  {"ε", "\\epsilon"}, {"ζ", "\\zeta"},
    {"η", "\\eta"},    {"θ", "\\theta"},    {"ι", "\\iota"},   {"κ", "\\kappa"},  {"λ", "\\lambda"},  {"μ", "\\mu"},
    {"ν", "\\nu"},     {"ξ", "\\xi"},       {"π", "\\pi"},     {"ρ", "\\rho"},    {"σ", "\\sigma"},   {"τ", "\\tau"},
    {"υ", "\\upsilon"}, {"φ", "\\phi"},     {"χ", "\\chi"},    {"ψ", "\\psi"},    {"ω", "\\omega"},   {"Γ", "\\Gamma"},
    {"Δ", "\\Delta"},  {"Θ", "\\Theta"},    {"Λ", "\\Lambda"}, {"Ξ", "\\Xi"},     {"Π", "\\Pi"},      {"Σ", "\\Sigma"},
    {"Φ", "\\Phi"},    {"Ψ", "\\Psi"},      {"Ω", "\\Omega"},  {"∞", "\\infty"},  {"→", "\\to"},      {"←", "\\leftarrow"},
    {"⇒", "\\Rightarrow"}, {"⇔", "\\Leftrightarrow"}, {"≤", "\\le"}, {"≥", "\\ge"}, {"≠", "\\ne"}, {"≈", "\\approx"},
    {"±", "\\pm"},     {"∓", "\\mp"},       {"×", "\\times"},  {"÷", "\\div"},    {"·", "\\cdot"},    {"⋅", "\\cdot"},
    {"∂", "\\partial"}, {"∇", "\\nabla"},   {"∈", "\\in"},     {"∉", "\\notin"},  {"⊂", "\\subset"},  {"⊆", "\\subseteq"},
    {"∪", "\\cup"},    {"∩", "\\cap"},      {"∀", "\\forall"}, {"∃", "\\exists"}, {"∅", "\\emptyset"}, {"∑", "\\sum"},
    {"∏", "\\prod"},   {"∫", "\\int"},      {"∬", "\\iint"},   {"∮", "\\oint"},   {"√", "\\surd"},    {"…", "\\ldots"},
    {"⋯", "\\cdots"},  {"−", "-"},          {"∗", "*"},        {"′", "'"},        {"≡", "\\equiv"},   {"∝", "\\propto"},
    {"ℝ", "\\mathbb{R}"}, {"ℕ", "\\mathbb{N}"}, {"ℤ", "\\mathbb{Z}"}, {"ℚ", "\\mathbb{Q}"}, {"ℂ", "\\mathbb{C}"},
    {"⊤", "\\top"},  {"⊥", "\\perp"},     {"∘", "\\circ"},  {"∣", "\\mid"},    {"‖", "\\|"},      {"⟨", "\\langle"},
    {"⟩", "\\rangle"}, {"⊕", "\\oplus"},  {"⊗", "\\otimes"}, {"∧", "\\wedge"}, {"∨", "\\vee"},    {"¬", "\\neg"},
    {"∖", "\\setminus"}, {"ℓ", "\\ell"},  {"⊃", "\\supset"}, {"⊇", "\\supseteq"}, {"↦", "\\mapsto"}, {"⇐", "\\Leftarrow"},
    {"↔", "\\leftrightarrow"}, {"≪", "\\ll"}, {"≫", "\\gg"}, {"∼", "\\sim"}, {"≃", "\\simeq"},  {"≅", "\\cong"},
    {"∠", "\\angle"}, {"ħ", "\\hbar"},    {"∗", "\\ast"},
    // Spaces, as TeX's own.
    {" ", "\\,"}, {" ", "\\:"}, {" ", "\\;"}, {" ", "\\ "}, {" ", "\\quad "}, {" ", "~"},
    {"​", ""}, {"⁡", ""}, {"⁢", ""}};

static const char *const kFuncs[] = {"sin", "cos", "tan", "log", "ln", "exp", "lim", "max", "min", "sup", "inf", "det", "sinh", "cosh", "tanh"};

static Str tex_symbols(StrView s) {
    for (size_t f = 0; f < sizeof kFuncs / sizeof kFuncs[0]; f++)
        if (sv_is(s, kFuncs[f])) {
            Str o = str_from_cstr("\\");
            str_append(&o, s);
            return o;
        }
    Str o = STR_INIT;
    for (size_t i = 0; i < s.len;) {
        size_t n = 1;
        const unsigned char c = (unsigned char)s.ptr[i];
        if (c >= 0xF0) n = 4;
        else if (c >= 0xE0) n = 3;
        else if (c >= 0xC0) n = 2;
        const StrView ch = sv_sub(s, i, n);
        const SymPair *hit = NULL;
        for (size_t k = 0; k < sizeof kSym / sizeof kSym[0]; k++)
            if (sv_is(ch, kSym[k].from)) {
                hit = &kSym[k];
                break;
            }
        if (hit) {
            str_append_cstr(&o, hit->to);
            // A command followed by a letter needs a space between.
            if (i + n < s.len && is_alpha(s.ptr[i + n]) && hit->to[0] == '\\') str_push(&o, ' ');
        } else {
            str_append(&o, ch);
        }
        i += n;
    }
    return o;
}

static Str tex_symbols_cstr(const char *s) { return tex_symbols(sv_from_cstr(s)); }

static StrView local_name(const XmlNode *n) {
    const StrView nm = sv_from_cstr(xml_node_name(n));
    const size_t colon = sv_find_char(nm, ':', 0);
    return colon == SV_NPOS ? nm : sv_tail(nm, colon + 1);
}

static bool name_is(const XmlNode *c, const char *name) {
    return c->type == XML_NODE_ELEMENT && sv_eq(str_view(&c->name), sv_from_cstr(name));
}

static size_t child_count(const XmlNode *n) { return n ? n->nchildren : 0; }

// Pieces of TeX run together: a command's name must not run on into a
// letter after it (\subseteq then B is `\subseteq B`, not `\subseteqB`).
static void join(Str *o, StrView next) {
    if (o->len && next.len && is_alpha(next.ptr[0])) {
        size_t i = o->len;
        while (i > 0 && is_alpha(o->ptr[i - 1])) --i;
        if (i > 0 && i < o->len && o->ptr[i - 1] == '\\') str_push(o, ' ');
    }
    str_append(o, next);
}

// Appends `s` to `o` and frees it.
static void put(Str *o, Str s) {
    str_append(o, str_view(&s));
    str_free(&s);
}

static Str omml_tex(const XmlNode *n);

static Str omml_kids(const XmlNode *n) {
    Str o = STR_INIT;
    for (size_t i = 0; i < child_count(n); i++) {
        const XmlNode *k = n->children[i];
        const StrView l = local_name(k);
        if (l.len > 2 && sv_ends_with(l, SV_LIT("Pr"))) continue;  // properties
        Str t = omml_tex(k);
        join(&o, str_view(&t));
        str_free(&t);
    }
    return o;
}

static Str omml_arg(const XmlNode *n, const char *child) { return omml_kids(xml_node_child(n, child)); }

static Str omml_val(const XmlNode *pr, const char *child, const char *fallback) {
    const XmlNode *c = xml_node_child(pr, child);
    if (!c) return str_from_cstr(fallback);
    return str_from_cstr(xml_attr_as_string(c, xml_node_attribute(c, "m:val"), ""));
}

// Builds "<pre><a><mid><b><post>" from owned pieces.
static Str cat3(const char *pre, Str a, const char *mid, Str b, const char *post) {
    Str o = str_from_cstr(pre);
    put(&o, a);
    str_append_cstr(&o, mid);
    put(&o, b);
    str_append_cstr(&o, post);
    return o;
}

static Str cat2(const char *pre, Str a, const char *post) {
    Str o = str_from_cstr(pre);
    put(&o, a);
    str_append_cstr(&o, post);
    return o;
}

static Str omml_delim(Str c) {
    Str o;
    if (sv_is(str_view(&c), "{")) o = str_from_cstr("\\{");
    else if (sv_is(str_view(&c), "}")) o = str_from_cstr("\\}");
    else o = tex_symbols(str_view(&c));
    str_free(&c);
    return o;
}

static Str omml_tex(const XmlNode *n) {
    const StrView l = local_name(n);
    if (xml_node_type(n) == XML_NODE_PCDATA) return (Str)STR_INIT;
    if (sv_is(l, "t")) return tex_symbols_cstr(xml_text_get(n));
    if (sv_is(l, "sSup")) return cat3("", omml_arg(n, "m:e"), "^{", omml_arg(n, "m:sup"), "}");
    if (sv_is(l, "sSub")) return cat3("", omml_arg(n, "m:e"), "_{", omml_arg(n, "m:sub"), "}");
    if (sv_is(l, "sSubSup")) {
        Str o = cat3("", omml_arg(n, "m:e"), "_{", omml_arg(n, "m:sub"), "}^{");
        put(&o, omml_arg(n, "m:sup"));
        str_push(&o, '}');
        return o;
    }
    if (sv_is(l, "sPre")) {
        Str o = cat3("{}_{", omml_arg(n, "m:sub"), "}^{", omml_arg(n, "m:sup"), "}");
        put(&o, omml_arg(n, "m:e"));
        return o;
    }
    if (sv_is(l, "f")) return cat3("\\frac{", omml_arg(n, "m:num"), "}{", omml_arg(n, "m:den"), "}");
    if (sv_is(l, "rad")) {
        Str deg = omml_arg(n, "m:deg");
        if (deg.len == 0) {
            str_free(&deg);
            return cat2("\\sqrt{", omml_arg(n, "m:e"), "}");
        }
        return cat3("\\sqrt[", deg, "]{", omml_arg(n, "m:e"), "}");
    }
    if (sv_is(l, "d")) {
        const XmlNode *pr = xml_node_child(n, "m:dPr");
        Str o = omml_delim(omml_val(pr, "m:begChr", "("));
        Str sep = omml_val(pr, "m:sepChr", "|");
        bool first = true;
        for (size_t i = 0; i < child_count(n); i++) {
            const XmlNode *e = n->children[i];
            if (!name_is(e, "m:e")) continue;
            if (!first) put(&o, tex_symbols(str_view(&sep)));
            put(&o, omml_kids(e));
            first = false;
        }
        str_free(&sep);
        put(&o, omml_delim(omml_val(pr, "m:endChr", ")")));
        return o;
    }
    if (sv_is(l, "nary")) {
        const XmlNode *pr = xml_node_child(n, "m:naryPr");
        Str chr = omml_val(pr, "m:chr", "∫");
        Str o = tex_symbols(str_view(&chr));
        str_free(&chr);
        Str sub = omml_arg(n, "m:sub"), sup = omml_arg(n, "m:sup");
        if (sub.len) put(&o, cat2("_{", sub, "}"));
        else str_free(&sub);
        if (sup.len) put(&o, cat2("^{", sup, "}"));
        else str_free(&sup);
        str_push(&o, ' ');
        put(&o, omml_arg(n, "m:e"));
        return o;
    }
    if (sv_is(l, "func")) return cat3("", omml_arg(n, "m:fName"), " ", omml_arg(n, "m:e"), "");
    if (sv_is(l, "acc")) {
        Str chr = omml_val(xml_node_child(n, "m:accPr"), "m:chr", "̂");
        const StrView c = str_view(&chr);
        const char *cmd = sv_is(c, "̇")                       ? "\\dot"
                          : sv_is(c, "̈")                     ? "\\ddot"
                          : sv_is(c, "̃")                     ? "\\tilde"
                          : sv_is(c, "⃗")                     ? "\\vec"
                          : sv_is(c, "̄") || sv_is(c, "¯") ? "\\bar"
                                                              : "\\hat";
        str_free(&chr);
        Str o = str_from_cstr(cmd);
        put(&o, cat2("{", omml_arg(n, "m:e"), "}"));
        return o;
    }
    if (sv_is(l, "bar")) return cat2("\\overline{", omml_arg(n, "m:e"), "}");
    if (sv_is(l, "limLow")) return cat3("", omml_arg(n, "m:e"), "_{", omml_arg(n, "m:lim"), "}");
    if (sv_is(l, "limUpp")) return cat3("", omml_arg(n, "m:e"), "^{", omml_arg(n, "m:lim"), "}");
    if (sv_is(l, "m")) {
        Str o = str_from_cstr("\\begin{matrix}");
        bool first_row = true;
        for (size_t i = 0; i < child_count(n); i++) {
            const XmlNode *r = n->children[i];
            if (!name_is(r, "m:mr")) continue;
            str_append_cstr(&o, first_row ? " " : " \\\\ ");
            bool first = true;
            for (size_t j = 0; j < r->nchildren; j++) {
                const XmlNode *e = r->children[j];
                if (!name_is(e, "m:e")) continue;
                str_append_cstr(&o, first ? "" : " & ");
                put(&o, omml_kids(e));
                first = false;
            }
            first_row = false;
        }
        str_append_cstr(&o, " \\end{matrix}");
        return o;
    }
    if (sv_is(l, "eqArr")) {
        Str o = STR_INIT;
        for (size_t i = 0; i < child_count(n); i++) {
            const XmlNode *e = n->children[i];
            if (!name_is(e, "m:e")) continue;
            Str k = omml_kids(e);
            Str piece = str_from_cstr(o.len == 0 ? "" : " \\\\ ");
            put(&piece, k);
            put(&o, piece);
        }
        return cat2("\\begin{aligned}", o, "\\end{aligned}");
    }
    return omml_kids(n);
}

static Str mathml_tex(const XmlNode *n);

static Str mathml_kids(const XmlNode *n) {
    Str o = STR_INIT;
    for (size_t i = 0; i < child_count(n); i++) {
        const XmlNode *k = n->children[i];
        if (k->type != XML_NODE_ELEMENT) continue;
        Str t = mathml_tex(k);
        join(&o, str_view(&t));
        str_free(&t);
    }
    return o;
}

// The element children of `n`, in order (a borrowed array; free with free()).
typedef struct {
    const XmlNode **items;
    size_t len, cap;
} NodeList;

static NodeList elements(const XmlNode *n) {
    NodeList v = {NULL, 0, 0};
    for (size_t i = 0; i < child_count(n); i++) {
        const XmlNode *k = n->children[i];
        if (k->type != XML_NODE_ELEMENT) continue;
        if (v.len == v.cap) {
            v.cap = v.cap ? v.cap * 2 : 4;
            v.items = (const XmlNode **)xrealloc((void *)v.items, v.cap * sizeof *v.items);
        }
        v.items[v.len++] = k;
    }
    return v;
}

static Str mathml_arg(const NodeList *a, size_t i) { return i < a->len ? mathml_tex(a->items[i]) : (Str)STR_INIT; }

static Str mathml_trimmed_text(const XmlNode *n) { return trim_copy(sv_from_cstr(xml_text_get(n))); }

static Str mathml_tex_with(const XmlNode *n, StrView l, const NodeList *a) {
    if (sv_is(l, "semantics")) {
        for (size_t i = 0; i < a->len; i++) {
            const XmlNode *k = a->items[i];
            if (sv_is(local_name(k), "annotation") &&
                sv_find(sv_from_cstr(xml_attr_as_string(k, xml_node_attribute(k, "encoding"), "")), SV_LIT("tex"), 0) !=
                    SV_NPOS)
                return mathml_trimmed_text(k);
        }
        return mathml_arg(a, 0);
    }
    if (sv_is(l, "annotation") || sv_is(l, "annotation-xml")) return (Str)STR_INIT;
    if (sv_is(l, "mi") || sv_is(l, "mn") || sv_is(l, "mo")) {
        Str t = mathml_trimmed_text(n);
        Str o = tex_symbols(str_view(&t));
        str_free(&t);
        return o;
    }
    if (sv_is(l, "mtext")) return cat2("\\text{", str_from_cstr(xml_text_get(n)), "}");
    if (sv_is(l, "mspace")) return str_from_cstr("\\ ");
    if (sv_is(l, "msup")) return cat3("", mathml_arg(a, 0), "^{", mathml_arg(a, 1), "}");
    if (sv_is(l, "msub")) return cat3("", mathml_arg(a, 0), "_{", mathml_arg(a, 1), "}");
    if (sv_is(l, "msubsup")) {
        Str o = cat3("", mathml_arg(a, 0), "_{", mathml_arg(a, 1), "}^{");
        put(&o, mathml_arg(a, 2));
        str_push(&o, '}');
        return o;
    }
    if (sv_is(l, "mfrac")) return cat3("\\frac{", mathml_arg(a, 0), "}{", mathml_arg(a, 1), "}");
    if (sv_is(l, "msqrt")) return cat2("\\sqrt{", mathml_kids(n), "}");
    if (sv_is(l, "mroot")) return cat3("\\sqrt[", mathml_arg(a, 1), "]{", mathml_arg(a, 0), "}");
    if (sv_is(l, "mover") || sv_is(l, "munder")) {
        Str mark = a->len > 1 ? mathml_trimmed_text(a->items[1]) : (Str)STR_INIT;
        const StrView m = str_view(&mark);
        const bool over = sv_is(l, "mover");
        const char *acc = NULL;
        if (over && (sv_is(m, "^") || sv_is(m, "ˆ"))) acc = "\\hat{";
        else if (over && (sv_is(m, "¯") || sv_is(m, "‾"))) acc = "\\bar{";
        else if (over && sv_is(m, "→")) acc = "\\vec{";
        else if (over && sv_is(m, "~")) acc = "\\tilde{";
        else if (over && sv_is(m, "˙")) acc = "\\dot{";
        str_free(&mark);
        if (acc) return cat2(acc, mathml_arg(a, 0), "}");
        return cat3("", mathml_arg(a, 0), over ? "^{" : "_{", mathml_arg(a, 1), "}");
    }
    if (sv_is(l, "munderover")) {
        Str o = cat3("", mathml_arg(a, 0), "_{", mathml_arg(a, 1), "}^{");
        put(&o, mathml_arg(a, 2));
        str_push(&o, '}');
        return o;
    }
    if (sv_is(l, "mfenced")) {
        const size_t oi = xml_node_attribute(n, "open"), ci = xml_node_attribute(n, "close");
        Str o = str_from_cstr(oi != XML_NO_ATTR ? xml_attr_as_string(n, oi, "") : "(");
        for (size_t i = 0; i < a->len; ++i) {
            str_append_cstr(&o, i ? "," : "");
            put(&o, mathml_tex(a->items[i]));
        }
        str_append_cstr(&o, ci != XML_NO_ATTR ? xml_attr_as_string(n, ci, "") : ")");
        return o;
    }
    if (sv_is(l, "mtable")) {
        Str o = str_from_cstr("\\begin{matrix}");
        for (size_t r = 0; r < a->len; ++r) {
            str_append_cstr(&o, r ? " \\\\ " : " ");
            NodeList cells = elements(a->items[r]);
            for (size_t c = 0; c < cells.len; ++c) {
                str_append_cstr(&o, c ? " & " : "");
                put(&o, mathml_kids(cells.items[c]));
            }
            free((void *)cells.items);
        }
        str_append_cstr(&o, " \\end{matrix}");
        return o;
    }
    return mathml_kids(n);
}

static Str mathml_tex(const XmlNode *n) {
    const StrView l = local_name(n);
    NodeList a = elements(n);
    Str o = mathml_tex_with(n, l, &a);
    free((void *)a.items);
    return o;
}

static Str trimmed(Str s) {
    Str o = trim_copy(str_view(&s));
    str_free(&s);
    return o;
}

Str office_omml_to_tex(const XmlNode *n) { return trimmed(omml_tex(n)); }
Str office_mathml_to_tex(const XmlNode *n) { return trimmed(mathml_tex(n)); }
