#ifndef MEP_MEPML_STYLE_CXX_H
#define MEP_MEPML_STYLE_CXX_H

// C++ only, and temporary (C_MIGRATION_PLAN.md section 3): mepml_style.h's
// shim. The old value types with their std:: fields, and the functions
// with their old signatures over the C ones in mepml_style.c. A Sheet that
// came from Parse keeps the C sheet it was converted from (`c_sheet`), so
// a Cascade hands the C cascade that sheet rather than converting it again
// for every call; one built by hand is converted when it is used.

#ifndef __cplusplus
#error "mepml_style_cxx.h is C++ only"
#endif

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <type_traits>
#include <vector>

#include "base/cxx_shim.h"
#include "mepml_style.h"

namespace mepml::style {

// A colour as a sheet writes it. `theme(Group, #fallback)` stays symbolic:
// an editor resolves the group against its colour scheme, an export takes
// the fallback.
struct Color {
    enum Kind { None, Rgb, Theme };
    Kind kind = None;         // None: transparent / not set
    std::uint32_t rgb = 0;    // 0xRRGGBB: the colour (Rgb), the fallback (Theme, when has_fallback)
    bool has_fallback = false;
    std::string group;        // Theme
    float alpha = 1.0f;       // fade()

    bool operator==(const Color &o) const {
        return kind == o.kind && rgb == o.rgb && has_fallback == o.has_fallback && group == o.group && alpha == o.alpha;
    }
    bool operator!=(const Color &o) const { return !(*this == o); }
};

enum class VerticalAlign { Baseline, Super, Sub };
enum class TextAlign { Left, Center, Right };

// An element's style once the cascade has run (style.md §6).
struct Computed {
    // Text.
    bool has_color = false;  // false: the renderer's own text colour
    Color color;
    Color background;
    bool bold = false, italic = false;
    bool underline = false, strike = false;
    bool has_decoration_color = false;  // false: the text's colour
    Color decoration_color;
    float font_size = 1.0f;            // × body text
    std::string font_family;           // "" (body), "serif", "sans", "mono"
    std::vector<std::string> font_names;  // named families before the generic one, for exports
    VerticalAlign vertical_align = VerticalAlign::Baseline;
    TextAlign text_align = TextAlign::Left;
    // Generated text.
    bool has_content = false;
    std::string content;
    // Boxes.
    Color border_color, border_left_color;
    // Custom properties (`--name`), inherited.
    std::map<std::string, std::string> vars;
};

// One property a sheet may declare: the specification's table (style.md
// §6), which the parser validates against and tooling completes from.
struct PropertyInfo {
    const char *name;
    bool inherited;
    const char *values;  // what it accepts, for messages and completion
    const char *doc;
};

struct Diagnostic {
    int line = 0, col = 0;  // 0-based, in the sheet's text
    std::string message;
};

// --- A parsed sheet.

struct AttrSelector {
    std::string name;
    bool has_value = false;
    std::string value;
};
// `name[attr=value]`: one step of a selector.
struct Compound {
    std::string name;  // "" for `*` (or none)
    std::vector<AttrSelector> attrs;
    bool child = false;  // joined to the compound before it by `>` (else a descendant)
};
struct Selector {
    std::vector<Compound> compounds;  // outermost first; the last is the subject
    std::string part;                 // `::part` on the subject
    int spec_attrs = 0, spec_names = 0;  // specificity
};
struct Declaration {
    std::string property;  // "color", or "--name" for a custom property
    std::string value;     // as written, trimmed
    int line = 0, col = 0;
};
struct MediaTerm {
    bool negate = false;
    std::string tag;
};
struct Rule {
    std::vector<Selector> selectors;
    std::vector<Declaration> declarations;
    std::vector<MediaTerm> media;  // empty: every medium
    int line = 0;  // where its selectors start (0-based), for messages
};

struct Sheet {
    std::string origin;  // where it came from (a path, "default"), for messages
    std::vector<Rule> rules;
    std::vector<Diagnostic> diagnostics;
    // The C sheet this one was read from (Parse, DefaultSheet); empty for a
    // sheet built by hand. Sheets are not changed once parsed.
    std::shared_ptr<const MepmlSheet> c_sheet;
};

namespace shim_detail {

inline void ColorToC(const Color &in, MepmlColor *out) {
    out->kind = static_cast<MepmlColorKind>(in.kind);
    out->rgb = in.rgb;
    out->has_fallback = in.has_fallback;
    str_set(&out->group, mepc::sv(in.group));
    out->alpha = in.alpha;
}
inline Color ColorFromC(const MepmlColor &in) {
    Color c;
    c.kind = static_cast<Color::Kind>(in.kind);
    c.rgb = in.rgb;
    c.has_fallback = in.has_fallback;
    c.group = mepc::to_std(in.group);
    c.alpha = in.alpha;
    return c;
}
// *out is initialized.
inline void ComputedToC(const Computed &in, MepmlComputed *out) {
    out->has_color = in.has_color;
    ColorToC(in.color, &out->color);
    ColorToC(in.background, &out->background);
    out->bold = in.bold;
    out->italic = in.italic;
    out->underline = in.underline;
    out->strike = in.strike;
    out->has_decoration_color = in.has_decoration_color;
    ColorToC(in.decoration_color, &out->decoration_color);
    out->font_size = in.font_size;
    str_set(&out->font_family, mepc::sv(in.font_family));
    for (const std::string &s : in.font_names) strlist_push(&out->font_names, mepc::sv(s));
    out->vertical_align = static_cast<MepmlVerticalAlign>(in.vertical_align);
    out->text_align = static_cast<MepmlTextAlign>(in.text_align);
    out->has_content = in.has_content;
    str_set(&out->content, mepc::sv(in.content));
    ColorToC(in.border_color, &out->border_color);
    ColorToC(in.border_left_color, &out->border_left_color);
    for (const auto &kv : in.vars) mepml_attrs_push(&out->vars, mepc::sv(kv.first), mepc::sv(kv.second));  // (sorted)
}
inline Computed ComputedFromC(const MepmlComputed &in) {
    Computed c;
    c.has_color = in.has_color;
    c.color = ColorFromC(in.color);
    c.background = ColorFromC(in.background);
    c.bold = in.bold;
    c.italic = in.italic;
    c.underline = in.underline;
    c.strike = in.strike;
    c.has_decoration_color = in.has_decoration_color;
    c.decoration_color = ColorFromC(in.decoration_color);
    c.font_size = in.font_size;
    c.font_family = mepc::to_std(in.font_family);
    c.font_names = mepc::to_std(in.font_names);
    c.vertical_align = static_cast<VerticalAlign>(in.vertical_align);
    c.text_align = static_cast<TextAlign>(in.text_align);
    c.has_content = in.has_content;
    c.content = mepc::to_std(in.content);
    c.border_color = ColorFromC(in.border_color);
    c.border_left_color = ColorFromC(in.border_left_color);
    for (size_t i = 0; i < in.vars.len; i++)
        c.vars.emplace_hint(c.vars.end(), mepc::to_std(in.vars.items[i].name), mepc::to_std(in.vars.items[i].value));
    return c;
}

using mepml::shim_detail::PushZeroed;

inline void SelectorToC(const Selector &in, MepmlSelector *out) {
    for (const Compound &c : in.compounds) {
        MepmlCompound *oc = PushZeroed(&out->compounds);
        str_set(&oc->name, mepc::sv(c.name));
        for (const AttrSelector &a : c.attrs) {
            MepmlAttrSelector *oa = PushZeroed(&oc->attrs);
            str_set(&oa->name, mepc::sv(a.name));
            oa->has_value = a.has_value;
            str_set(&oa->value, mepc::sv(a.value));
        }
        oc->child = c.child;
    }
    str_set(&out->part, mepc::sv(in.part));
    out->spec_attrs = in.spec_attrs;
    out->spec_names = in.spec_names;
}
inline Selector SelectorFromC(const MepmlSelector &in) {
    Selector s;
    for (size_t i = 0; i < in.compounds.len; i++) {
        const MepmlCompound &c = in.compounds.items[i];
        Compound oc;
        oc.name = mepc::to_std(c.name);
        for (size_t k = 0; k < c.attrs.len; k++)
            oc.attrs.push_back({mepc::to_std(c.attrs.items[k].name), c.attrs.items[k].has_value, mepc::to_std(c.attrs.items[k].value)});
        oc.child = c.child;
        s.compounds.push_back(std::move(oc));
    }
    s.part = mepc::to_std(in.part);
    s.spec_attrs = in.spec_attrs;
    s.spec_names = in.spec_names;
    return s;
}

// A C sheet for `in`: its own when it has one, else converted. One reference.
inline std::shared_ptr<const MepmlSheet> SheetToC(const Sheet &in) {
    if (in.c_sheet) return in.c_sheet;
    MepmlSheet *s = mepml_sheet_new();
    str_set(&s->origin, mepc::sv(in.origin));
    for (const Rule &r : in.rules) {
        MepmlRule *o = PushZeroed(&s->rules);
        for (const Selector &sel : r.selectors) SelectorToC(sel, PushZeroed(&o->selectors));
        for (const Declaration &d : r.declarations) {
            MepmlDeclaration *od = PushZeroed(&o->declarations);
            str_set(&od->property, mepc::sv(d.property));
            str_set(&od->value, mepc::sv(d.value));
            od->line = d.line;
            od->col = d.col;
        }
        for (const MediaTerm &m : r.media) {
            MepmlMediaTerm *om = PushZeroed(&o->media);
            om->negate = m.negate;
            str_set(&om->tag, mepc::sv(m.tag));
        }
        o->line = r.line;
    }
    for (const Diagnostic &d : in.diagnostics) {
        MepmlStyleDiagnostic *od = PushZeroed(&s->diagnostics);
        od->line = d.line;
        od->col = d.col;
        str_set(&od->message, mepc::sv(d.message));
    }
    return std::shared_ptr<const MepmlSheet>(s, [](const MepmlSheet *p) { mepml_sheet_release(p); });
}
// The C++ sheet for `in`, which keeps a reference to it.
inline Sheet SheetFromC(const MepmlSheet *in) {
    Sheet s;
    s.origin = mepc::to_std(in->origin);
    for (size_t i = 0; i < in->rules.len; i++) {
        const MepmlRule &r = in->rules.items[i];
        Rule o;
        for (size_t k = 0; k < r.selectors.len; k++) o.selectors.push_back(SelectorFromC(r.selectors.items[k]));
        for (size_t k = 0; k < r.declarations.len; k++) {
            const MepmlDeclaration &d = r.declarations.items[k];
            o.declarations.push_back({mepc::to_std(d.property), mepc::to_std(d.value), d.line, d.col});
        }
        for (size_t k = 0; k < r.media.len; k++) o.media.push_back({r.media.items[k].negate, mepc::to_std(r.media.items[k].tag)});
        o.line = r.line;
        s.rules.push_back(std::move(o));
    }
    for (size_t i = 0; i < in->diagnostics.len; i++) {
        const MepmlStyleDiagnostic &d = in->diagnostics.items[i];
        s.diagnostics.push_back({d.line, d.col, mepc::to_std(d.message)});
    }
    s.c_sheet = std::shared_ptr<const MepmlSheet>(mepml_sheet_retain(in), [](const MepmlSheet *p) { mepml_sheet_release(p); });
    return s;
}

}  // namespace shim_detail

inline const std::vector<PropertyInfo> &Properties() {
    static const std::vector<PropertyInfo> k = [] {
        std::vector<PropertyInfo> v;
        size_t n = 0;
        const MepmlPropertyInfo *p = mepml_style_properties(&n);
        for (size_t i = 0; i < n; i++) v.push_back({p[i].name, p[i].inherited, p[i].values, p[i].doc});
        return v;
    }();
    return k;
}

// Never fails: what cannot be understood is dropped and reported
// (Sheet::diagnostics), and the rest of the sheet stands.
inline Sheet Parse(const std::string &text, const std::string &origin = "") {
    MepmlSheet *c = mepml_style_parse(mepc::sv(text), mepc::sv(origin));
    Sheet s = shim_detail::SheetFromC(c);
    mepml_sheet_release(c);
    return s;
}

// mep's built-in look (assets/mepml/default.mepss), parsed once.
inline const Sheet &DefaultSheet() {
    static const Sheet sheet = shim_detail::SheetFromC(mepml_style_default_sheet());
    return sheet;
}
// Its text.
inline const char *DefaultSheetText() { return mepml_style_default_sheet_text(); }

// A colour value: `#rrggbb`, a mepml colour name, `theme(G[, c])`,
// `fade(c, a)`, `none`. False for anything else.
inline bool ParseColorValue(const std::string &text, Color *out) {
    MepmlColor c;
    mepml_color_init(&c);
    const bool ok = mepml_style_parse_color_value(mepc::sv(text), &c);
    if (ok) *out = shim_detail::ColorFromC(c);
    mepml_color_free(&c);
    return ok;
}
// A named family as one of the three every renderer has: "serif", "sans"
// or "mono" (`\f(Helvetica, ...)` is sans).
inline std::string GenericFamily(const std::string &family) { return mepml_style_generic_family(mepc::sv(family)); }
// Whether `selector` selects the element at the end of `path` (outermost
// first).
inline bool Matches(const Selector &selector, const std::vector<const Element *> &path) {
    MepmlSelector s;
    std::memset(static_cast<void *>(&s), 0, sizeof s);
    shim_detail::SelectorToC(selector, &s);
    mepml::shim_detail::CElements els(path);
    const bool ok = mepml_style_matches(&s, els.ptrs.data(), els.ptrs.size());
    mepml_selector_free(&s);
    return ok;
}

// --- The cascade.

class Cascade {
  public:
    // Sheets in cascade order: the default first, the document's last.
    std::vector<std::shared_ptr<const Sheet>> sheets;
    // The renderer's media tags ("editor", "screen" ...).
    std::vector<std::string> media;

    // The style of the element at the end of `path`, whose parent's
    // computed style is `parent` (Computed() for the outermost).
    Computed Compute(const std::vector<const Element *> &path, const Computed &parent) const {
        CCascade c(*this);
        mepml::shim_detail::CElements els(path);
        MepmlComputed p, out;
        mepml_computed_init(&p);
        shim_detail::ComputedToC(parent, &p);
        mepml_cascade_compute(&c.c, els.ptrs.data(), els.ptrs.size(), &p, &out);
        Computed r = shim_detail::ComputedFromC(out);
        mepml_computed_free(&p);
        mepml_computed_free(&out);
        return r;
    }
    // The style of each node of `paths`, parents before children: one
    // Compute per distinct path.
    std::vector<Computed> ComputeAll(const ElementPaths &paths) const {
        CCascade c(*this);
        MepmlElementPaths p;
        mepml_element_paths_init(&p);
        mepml::shim_detail::PathsToC(paths, &p);
        MepmlComputedList l = {nullptr, 0, 0};
        mepml_cascade_compute_all(&c.c, &p, &l);
        std::vector<Computed> out;
        out.reserve(l.len);
        for (size_t i = 0; i < l.len; i++) out.push_back(shim_detail::ComputedFromC(l.items[i]));
        mepml_computed_list_free(&l);
        mepml_element_paths_free(&p);
        return out;
    }

    // Whether a rule's @media applies to this cascade.
    bool MediaApplies(const std::vector<MediaTerm> &terms) const {
        CCascade c(*this);
        std::vector<MepmlMediaTerm> t;
        for (const MediaTerm &m : terms) t.push_back({m.negate, str_from(mepc::sv(m.tag))});
        const bool ok = mepml_cascade_media_applies(&c.c, t.data(), t.size());
        for (MepmlMediaTerm &m : t) str_free(&m.tag);
        return ok;
    }

    // The C cascade over these sheets (each its C sheet) and media.
    struct CCascade {
        MepmlCascade c;
        explicit CCascade(const Cascade &in) {
            mepml_cascade_init(&c);
            for (const auto &s : in.sheets) {
                if (!s) {
                    mepml_cascade_add_sheet(&c, nullptr);
                    continue;
                }
                const std::shared_ptr<const MepmlSheet> cs = shim_detail::SheetToC(*s);
                mepml_cascade_add_sheet(&c, cs.get());
            }
            for (const std::string &m : in.media) strlist_push(&c.media, mepc::sv(m));
        }
        ~CCascade() { mepml_cascade_free(&c); }
        CCascade(const CCascade &) = delete;
        CCascade &operator=(const CCascade &) = delete;
    };
};

// A `content` string with its placeholders filled in: `%n` the number, `%k`
// the kind (or key) as written, `%t` the title, `%%` a percent sign.
inline std::string ExpandContent(const std::string &content, const std::string &number, const std::string &kind,
                                 const std::string &title) {
    Str out = STR_INIT;
    mepml_style_expand_content(mepc::sv(content), mepc::sv(number), mepc::sv(kind), mepc::sv(title), &out);
    return mepc::take_std(out);
}

}  // namespace mepml::style

#endif  // MEP_MEPML_STYLE_CXX_H
