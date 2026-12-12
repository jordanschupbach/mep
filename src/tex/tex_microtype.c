// pdfTeX's micro-typography for mep's TeX engine: character protrusion
// (\pdfprotrudechars, \lpcode, \rpcode) and font expansion
// (\pdfadjustspacing, \pdffontexpand, \efcode). Written from the pdfTeX
// manual and checked against pdfTeX's own line breaks and \showbox
// output, not ported.
//
// With \pdfprotrudechars > 0, each line of a paragraph gets a margin kern
// at either end that pulls its first and last visible characters out into
// the margin, by \lpcode / \rpcode thousandths of the font's quad. With
// \pdfprotrudechars > 1 the line breaker counts that width too. The kerns
// are nodes of their own (margin_kern_node, mep-pdftex.ch) that otherwise
// act as kerns, and \leftmarginkern / \rightmarginkern read them back.

#include <inttypes.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>

#include "base/map.h"
#include "base/str.h"
#include "tex/tex_accessors.h"

enum { kLeftSide = 0, kRightSide = 1 };  // margin kern subtypes (left_side, right_side)

// pdf_.expanded_fonts' keys and pdf_.expanded_of's values: a (font,
// expansion) pair in one 64-bit word
static uint64_t font_pair(int32_t fnt, int32_t e) { return ((uint64_t)(uint32_t)fnt << 32) | (uint32_t)e; }
static int32_t pair_font(uint64_t v) { return (int32_t)(uint32_t)(v >> 32); }
static int32_t pair_expansion(uint64_t v) { return (int32_t)(uint32_t)(v & 0xffffffffu); }

bool tex_margin_skippable(TexEngine *E, int32_t p) {
    // what may stand between a margin and the character that protrudes
    if (is_char_node(p)) return false;
    switch (type(p)) {
    case tc_ins_node:
    case tc_mark_node:
    case tc_adjust_node:
    case tc_penalty_node: return true;
    case tc_disc_node: return info(p + 1) == tc_null && link(p + 1) == tc_null && subtype(p) == 0;  // empty
    case tc_math_node: return width(p) == 0;
    case tc_kern_node: return width(p) == 0 || subtype(p) == tc_normal;
    case tc_glue_node: return glue_ptr(p) == tc_zero_glue;
    case tc_hlist_node: return width(p) == 0 && height(p) == 0 && depth(p) == 0 && list_ptr(p) == tc_null;
    default: return false;
    }
}

int32_t tex_margin_protrusion(TexEngine *E, int32_t p, int32_t side) {
    // how far node p sticks out at `side`: a character's (or ligature's)
    // \lpcode or \rpcode in thousandths of its font's quad, rounded
    if (p == tc_null) return 0;
    if (!is_char_node(p)) {
        if (type(p) != tc_ligature_node) return 0;
        p = p + 1;  // lig_char
    }
    const int32_t fnt = type(p), chr = subtype(p);
    const int32_t code = tex_font_char_code_of_base(E, side == kLeftSide ? tc_lp_code_base : tc_rp_code_base, fnt, chr);
    if (code == 0) return 0;
    const int64_t prod = ((int64_t)(TEX_AT(E, font_info, tc_quad_code + TEX_AT(E, param_base, fnt)).int_)) * code;
    return ((int32_t)(prod >= 0 ? (prod + 500) / 1000 : -((-prod + 500) / 1000)));
}

int32_t tex_margin_first_item(TexEngine *E, int32_t p, bool top) {
    // the first node of list p that is not skippable, looking into boxes;
    // a box holding nothing but skippable nodes is what stops the search.
    // At the top level, the last node if all are skippable; below it, null.
    while (p != tc_null) {
        if (!is_char_node(p) && type(p) == tc_hlist_node && list_ptr(p) != tc_null) {
            const int32_t q = tex_margin_first_item(E, list_ptr(p), false);
            return q != tc_null ? q : p;
        }
        if (!tex_margin_skippable(E, p)) return p;
        if (link(p) == tc_null) return top ? p : tc_null;
        p = link(p);
    }
    return tc_null;
}

int32_t tex_margin_last_item(TexEngine *E, int32_t l, int32_t r, bool top) {
    // the same from the other end: the last node from l to r
    if (l == tc_null || r == tc_null) return tc_null;
    TexInt32Array nodes = ARRAY_INIT;
    for (int32_t p = l;; p = link(p)) {
        if (p == tc_null) {  // r is not in the list
            array_free(&nodes);
            return tc_null;
        }
        array_push(&nodes, p);
        if (p == r) break;
    }
    int32_t result = tc_null;
    for (size_t i = nodes.len; i-- > 0;) {
        const int32_t p = nodes.items[i];
        if (!is_char_node(p) && type(p) == tc_hlist_node && list_ptr(p) != tc_null) {
            int32_t end = list_ptr(p);
            while (link(end) != tc_null) end = link(end);
            const int32_t q = tex_margin_last_item(E, list_ptr(p), end, false);
            result = q != tc_null ? q : p;
            break;
        }
        if (!tex_margin_skippable(E, p)) {
            result = p;
            break;
        }
        if (i == 0) {
            result = top ? p : tc_null;
            break;
        }
    }
    array_free(&nodes);
    return result;
}

int32_t tex_margin_line_start(TexEngine *E, int32_t l, bool discard) {
    // the node whose left protrusion counts for a line beginning at l: an
    // empty box first (\parindent=0pt) is passed over; at a break not yet
    // taken, so are the glue, kerns and penalties the break will discard
    if (l == tc_null) return tc_null;
    if (link(l) != tc_null && !is_char_node(l) && type(l) == tc_hlist_node && width(l) == 0 && height(l) == 0 &&
        depth(l) == 0 && list_ptr(l) == tc_null) {
        l = link(l);
    } else if (discard) {
        while (link(l) != tc_null && !is_char_node(l) && type(l) >= tc_math_node) l = link(l);
    }
    return tex_margin_first_item(E, l, true);
}

int32_t tex_line_protrusion(TexEngine *E, int32_t pass, int32_t brk) {
    // the protrusion of both ends of a line from the break `pass` (a
    // passive node, or null: the paragraph's start) to brk (null: its end)
    const int32_t start = pass == tc_null ? link(temp_head()) : link(pass + 1);  // cur_break(pass)
    int32_t right;
    if (brk != tc_null && type(brk) == tc_disc_node && info(brk + 1) != tc_null) {
        right = info(brk + 1);  // a hyphen: the end of the pre-break text
        while (link(right) != tc_null) right = link(right);
    } else {
        int32_t prev = start;
        while (prev != tc_null && link(prev) != brk) prev = link(prev);
        right = tex_margin_last_item(E, start, prev, true);
    }
    int32_t left = start;
    if (left != tc_null && !is_char_node(left) && type(left) == tc_disc_node) {
        if (link(left + 1) != tc_null) {
            left = link(left + 1);  // the post-break text begins the line
            return tex_margin_protrusion(E, left, kLeftSide) + tex_margin_protrusion(E, right, kRightSide);
        }
        int32_t n = subtype(left);  // replace_count: the text a break removes
        left = link(left);
        for (; n > 0; n--)
            if (link(left) != tc_null) left = link(left);
    }
    left = tex_margin_line_start(E, left, true);
    return tex_margin_protrusion(E, left, kLeftSide) + tex_margin_protrusion(E, right, kRightSide);
}

int32_t tex_new_margin_kern(TexEngine *E, int32_t w, int32_t side) {
    const int32_t k = tex_get_node(E, tc_small_node_size);
    type(k) = ((uint16_t)(tc_margin_kern_node));
    subtype(k) = ((uint16_t)(side));
    width(k) = w;
    link(k) = tc_null;
    return k;
}

int32_t tex_protrude_right(TexEngine *E, int32_t q, bool after) {
    // the margin kern at the end of the line link(temp_head)..q: after q
    // (the end of a hyphen's pre-break text), else just before it (the
    // break, or the paragraph's last node); returns the line's new last
    // node before the \rightskip
    int32_t prev = temp_head();
    while (link(prev) != q && link(prev) != tc_null) prev = link(prev);
    if (link(prev) != q) return q;
    const int32_t from = after ? q : prev;
    if (from == temp_head()) return q;
    const int32_t w = tex_margin_protrusion(E, tex_margin_last_item(E, link(temp_head()), from, true), kRightSide);
    if (w == 0) return q;
    const int32_t k = tex_new_margin_kern(E, -w, kRightSide);
    if (after) {
        link(k) = link(q);
        link(q) = k;
        return k;
    }
    link(k) = q;
    link(prev) = k;
    return q;
}

int32_t tex_protrude_left(TexEngine *E, int32_t q) {
    // the margin kern at the start of the line q (its discardable nodes
    // already gone); returns the line's new first node
    const int32_t w = tex_margin_protrusion(E, tex_margin_line_start(E, q, false), kLeftSide);
    if (w == 0) return q;
    const int32_t k = tex_new_margin_kern(E, -w, kLeftSide);
    link(k) = q;
    return k;
}

int32_t tex_margin_kern_of_box(TexEngine *E, int32_t b, bool right) {
    // \leftmarginkern / \rightmarginkern: the width of the margin kern at
    // that end of an hbox's list, past glue (\leftskip, \rightskip) and
    // skippable nodes; 0 if there is none
    if (b == tc_null || type(b) != tc_hlist_node) return 0;
    TexInt32Array nodes = ARRAY_INIT;
    for (int32_t p = list_ptr(b); p != tc_null; p = link(p)) array_push(&nodes, p);
    int32_t result = 0;
    for (size_t i = 0; i < nodes.len; i++) {
        const int32_t p = nodes.items[right ? nodes.len - 1 - i : i];
        if (is_char_node(p)) break;
        if (type(p) == tc_margin_kern_node) {
            result = subtype(p) == (right ? kRightSide : kLeftSide) ? width(p) : 0;
            break;
        }
        if (type(p) != tc_glue_node && !tex_margin_skippable(E, p)) break;
    }
    array_free(&nodes);
    return result;
}

// --- Font expansion -------------------------------------------------------------------------------
//
// \pdffontexpand gives a font its limits (stretch and shrink, in thousandths
// of its widths, and the step between them). When a paragraph's line is
// packed with \pdfadjustspacing > 0, its characters are set in a copy of
// their font whose widths are expanded by the multiple of the step nearest
// what the line needs (each character by its \efcode thousandths of that),
// before the glue takes up the rest; a copy prints as `\tenrm (+20)' and
// is drawn with the PDF font scaled across. With \pdfadjustspacing > 1
// the line breaker counts the stretch and shrink fonts allow, so the
// breaks may move (mep-pdftex.ch).

int32_t tex_font_base_of(TexEngine *E, int32_t fnt) {
    const uint64_t *it = (const uint64_t *)intmap_get(&E->pdf_.expanded_of, (uint64_t)(int64_t)fnt);
    return it == NULL ? fnt : pair_font(*it);
}

int32_t tex_font_expansion_of(TexEngine *E, int32_t fnt) {
    const uint64_t *it = (const uint64_t *)intmap_get(&E->pdf_.expanded_of, (uint64_t)(int64_t)fnt);
    return it == NULL ? 0 : pair_expansion(*it);
}

int32_t tex_font_char_code_of_base(TexEngine *E, int32_t code, int32_t fnt, int32_t chr) {
    return tex_font_char_code(E, code, tex_font_base_of(E, fnt), chr);
}

int32_t tex_char_expand_amount(TexEngine *E, int32_t fnt, int32_t chr, bool stretching) {
    // how much character chr of fnt widens (or narrows) at its font's limit
    const int32_t base = tex_font_base_of(E, fnt);
    const TexPdfFontExpand *it = (const TexPdfFontExpand *)intmap_get(&E->pdf_.font_expand, (uint64_t)(int64_t)base);
    if (it == NULL) return 0;
    E->pdf_.expand_last = *it;  // the limits the line breaker reckons steps by
    const int32_t lim = stretching ? it->stretch : it->shrink;
    if (lim == 0 || chr < TEX_AT(E, font_bc, base) || chr > TEX_AT(E, font_ec, base)) return 0;
    const TexFourQuarters ci = char_info(base, chr);
    if (!char_exists(ci)) return 0;
    const int64_t ef = tex_font_char_code(E, tc_ef_code_base, base, chr);
    const int64_t v = ((int64_t)(char_width(base, ci))) * lim * ef;
    return ((int32_t)((v + 500000) / 1000000));
}

int32_t tex_char_stretch(TexEngine *E, int32_t fnt, int32_t chr) { return tex_char_expand_amount(E, fnt, chr, true); }
int32_t tex_char_shrink(TexEngine *E, int32_t fnt, int32_t chr) { return tex_char_expand_amount(E, fnt, chr, false); }

int32_t tex_expansion_shortfall(TexEngine *E, int32_t shortfall, int32_t fstretch, int32_t fshrink) {
    // what of a line's shortfall is left to its glue when its fonts expand:
    // all they cannot take, else what the step leaves (each font goes to its
    // nearest step, so at most half of one step's width)
    const TexPdfFontExpand *lim = &E->pdf_.expand_last;
    if (shortfall > 0 && fstretch > 0) {
        if (fstretch <= shortfall) return shortfall - fstretch;
        return lim->stretch > 0 ? fstretch / (lim->stretch / lim->step) / 2 : 0;
    }
    if (shortfall < 0 && fshrink > 0) {
        if (fshrink <= -shortfall) return shortfall + fshrink;
        return lim->shrink > 0 ? -(fshrink / (lim->shrink / lim->step) / 2) : 0;
    }
    return shortfall;
}

int32_t tex_make_font_copy(TexEngine *E, int32_t base, int32_t e, int32_t ls, bool own_params) {
    // a new TeX font sharing base's metrics but for its widths: each
    // character's widened by e thousandths (by its \efcode share of them)
    // and by ls; with own_params, \fontdimen parameters of its own too.
    // tex.web's own font arrays, so the rest of TeX takes it as any font.
    // null_font if there is no room.
    const int32_t bc = TEX_AT(E, font_bc, base), ec = TEX_AT(E, font_ec, base);
    const int32_t n = ec >= bc ? ec - bc + 1 : 0;
    const int32_t np = own_params ? TEX_AT(E, font_params, base) : 0;
    if (E->font_ptr >= tc_font_max || E->fmem_ptr + 2 * n + 1 + np > E->font_mem_size) return tc_null_font;
    const int32_t cp = ++E->font_ptr;
    TEX_AT(E, font_check, cp) = TEX_AT(E, font_check, base);
    TEX_AT(E, font_size, cp) = TEX_AT(E, font_size, base);
    TEX_AT(E, font_dsize, cp) = TEX_AT(E, font_dsize, base);
    TEX_AT(E, font_params, cp) = TEX_AT(E, font_params, base);
    TEX_AT(E, font_name, cp) = TEX_AT(E, font_name, base);
    TEX_AT(E, font_area, cp) = TEX_AT(E, font_area, base);
    TEX_AT(E, font_bc, cp) = TEX_AT(E, font_bc, base);
    TEX_AT(E, font_ec, cp) = TEX_AT(E, font_ec, base);
    TEX_AT(E, font_glue, cp) = tc_null;
    TEX_AT(E, font_used, cp) = false;
    TEX_AT(E, hyphen_char, cp) = TEX_AT(E, hyphen_char, base);
    TEX_AT(E, skew_char, cp) = TEX_AT(E, skew_char, base);
    TEX_AT(E, bchar_label, cp) = TEX_AT(E, bchar_label, base);
    TEX_AT(E, font_bchar, cp) = TEX_AT(E, font_bchar, base);
    TEX_AT(E, font_false_bchar, cp) = TEX_AT(E, font_false_bchar, base);
    TEX_AT(E, height_base, cp) = TEX_AT(E, height_base, base);
    TEX_AT(E, depth_base, cp) = TEX_AT(E, depth_base, base);
    TEX_AT(E, italic_base, cp) = TEX_AT(E, italic_base, base);
    TEX_AT(E, lig_kern_base, cp) = TEX_AT(E, lig_kern_base, base);
    TEX_AT(E, kern_base, cp) = TEX_AT(E, kern_base, base);
    TEX_AT(E, exten_base, cp) = TEX_AT(E, exten_base, base);
    TEX_AT(E, param_base, cp) = TEX_AT(E, param_base, base);
    text(tc_font_id_base + cp) = text(tc_font_id_base + base);
    // its own char_info words, each with a width of its own
    TEX_AT(E, char_base, cp) = E->fmem_ptr - bc;
    TEX_AT(E, width_base, cp) = E->fmem_ptr + n;
    TEX_AT(E, font_info, TEX_AT(E, width_base, cp)).int_ = 0;
    for (int32_t ch = bc; ch <= ec; ch++) {
        TexFourQuarters ci = char_info(base, ch);
        if (char_exists(ci)) {
            const int64_t ef = e != 0 ? tex_font_char_code(E, tc_ef_code_base, base, ch) : 0;
            const int64_t w = char_width(base, ci);
            const int64_t num = w * (1000000 + e * ef);
            TEX_AT(E, font_info, TEX_AT(E, width_base, cp) + ch - bc + 1).int_ =
                ((int32_t)(num >= 0 ? (num + 500000) / 1000000 : -((-num + 500000) / 1000000))) + ls;
            ci.b0 = ((uint16_t)(ch - bc + 1));
        }
        TEX_AT(E, font_info, TEX_AT(E, char_base, cp) + ch).qqqq = ci;
    }
    E->fmem_ptr += 2 * n + 1;
    if (own_params) {
        TEX_AT(E, param_base, cp) = E->fmem_ptr - 1;  // parameter k is at param_base + k
        for (int32_t k = 1; k <= np; k++) TEX_AT(E, font_info, TEX_AT(E, param_base, cp) + k) = TEX_AT(E, font_info, TEX_AT(E, param_base, base) + k);
        E->fmem_ptr += np;
    }
    return cp;
}

int32_t tex_expanded_font(TexEngine *E, int32_t base, int32_t e) {
    // base's copy with widths expanded by e thousandths (made the first time)
    if (e == 0) return base;
    const int32_t *it = (const int32_t *)intmap_get(&E->pdf_.expanded_fonts, font_pair(base, e));
    if (it != NULL) return *it;
    const int32_t cp = tex_make_font_copy(E, base, e, 0, false);
    if (cp == tc_null_font) return base;  // no room: unexpanded
    *(int32_t *)intmap_put(&E->pdf_.expanded_fonts, font_pair(base, e), NULL) = cp;
    *(uint64_t *)intmap_put(&E->pdf_.expanded_of, (uint64_t)(int64_t)cp, NULL) = font_pair(base, e);
    return cp;
}

int32_t tex_font_cs_text(TexEngine *E, int32_t u) {
    // the name a font identifier u shows (tex.web §1257)
    if (u >= tc_hash_base) return text(u);
    if (u >= tc_single_base) return u == tc_null_cs ? tex_pool_string(E, "FONT") : u - tc_single_base;
    const int32_t saved = E->selector;
    E->selector = tc_new_string;
    tex_print_str(E, "FONT");
    tex_print(E, u - tc_active_base);
    E->selector = saved;
    return tex_make_string(E);
}

void tex_new_font_copy(TexEngine *E, bool letterspace, bool global) {
    // \letterspacefont cs font n: font with n thousandths of its quad added
    // to every width, the glyphs centred in the extra space; \pdfcopyfont
    // cs font: a copy of font (with \lpcode and the like of its own)
    tex_get_r_token(E);
    const int32_t u = E->cur_cs;
    const int32_t t = tex_font_cs_text(E, u);
    if (global) tex_geq_define(E, u, tc_set_font, tc_null_font);
    else tex_eq_define(E, u, tc_set_font, tc_null_font);
    tex_scan_font_ident(E);
    const int32_t base = E->cur_val;
    int32_t amount = 0, ls = 0;
    if (letterspace) {
        tex_scan_int(E);
        amount = E->cur_val;
        const int64_t v = ((int64_t)(TEX_AT(E, font_info, tc_quad_code + TEX_AT(E, param_base, base)).int_)) * amount;
        ls = ((int32_t)(v >= 0 ? (v + 500) / 1000 : -((-v + 500) / 1000)));
    }
    const int32_t cp = tex_make_font_copy(E, base, 0, ls, true);
    if (cp == tc_null_font) {
        tex_print_err_str(E, "Font memory is full");
        tex_set_help(E, 1, "No room for another font.");
        tex_error(E);
        return;
    }
    if (letterspace) {
        Str nm = tex_pool_to_string(E, TEX_AT(E, font_name, base));
        str_appendf(&nm, "+%" PRId32 "ls", amount);
        TEX_AT(E, font_name, cp) = tex_pool_string(E, str_cstr(&nm));
        str_free(&nm);
    }
    *(int32_t *)intmap_put(&E->pdf_.font_copy_of, (uint64_t)(int64_t)cp, NULL) = base;
    if (ls != 0) *(int32_t *)intmap_put(&E->pdf_.letterspace, (uint64_t)(int64_t)cp, NULL) = ls;
    if (global) tex_geq_define(E, u, tc_set_font, cp);
    else tex_eq_define(E, u, tc_set_font, cp);
    TEX_AT(E, eqtb, tc_font_id_base + cp) = TEX_AT(E, eqtb, u);
    text(tc_font_id_base + cp) = t;
}

int32_t tex_pdf_font_root(TexEngine *E, int32_t fnt) {
    // the font a copy (expanded, letterspaced, \pdfcopyfont) is drawn with
    for (int guard = 0; guard < 8; guard++) {
        const uint64_t *it = (const uint64_t *)intmap_get(&E->pdf_.expanded_of, (uint64_t)(int64_t)fnt);
        const int32_t *jt = it ? NULL : (const int32_t *)intmap_get(&E->pdf_.font_copy_of, (uint64_t)(int64_t)fnt);
        if (it != NULL) fnt = pair_font(*it);
        else if (jt != NULL) fnt = *jt;
        else break;
    }
    return fnt;
}

int32_t tex_font_letterspace(TexEngine *E, int32_t fnt) {
    fnt = tex_font_base_of(E, fnt);
    const int32_t *it = (const int32_t *)intmap_get(&E->pdf_.letterspace, (uint64_t)(int64_t)fnt);
    return it == NULL ? 0 : *it;
}

void tex_print_font_expansion(TexEngine *E, int32_t fnt) {
    const int32_t e = tex_font_expansion_of(E, fnt);
    if (e == 0) return;
    tex_print_str(E, e > 0 ? " (+" : " (");
    tex_print_int(E, e);
    tex_print_char(E, ')');
}

// a character node's own character, or a ligature's lig_char
static int32_t chr_of(TexEngine *E, int32_t p) { return is_char_node(p) ? p : p + 1; }

// sets the character p (or ligature) in its font's copy expanded by ratio
// of its limit, to the nearest step
static void expand_subst(TexEngine *E, int32_t p, double ratio) {
    const int32_t cn = chr_of(E, p);
    const int32_t base = tex_font_base_of(E, type(cn));
    const TexPdfFontExpand *it = (const TexPdfFontExpand *)intmap_get(&E->pdf_.font_expand, (uint64_t)(int64_t)base);
    if (it == NULL) return;
    const int32_t lim = ratio > 0 ? it->stretch : it->shrink, step = it->step;
    const int32_t steps = ((int32_t)(lround(fabs(ratio) * lim / step)));
    const uint16_t ef = ((uint16_t)(tex_expanded_font(E, base, (ratio > 0 ? 1 : -1) * steps * step)));
    type(cn) = ef;
    if (!is_char_node(p))  // a ligature's characters, which its display shows
        for (int32_t r = link(p + 1); r != tc_null; r = link(r)) type(r) = ef;
}

void tex_expand_line(TexEngine *E, int32_t q, int32_t w) {
    // choose the expansion of the line q, to be packed to width w, and set
    // its characters in those fonts
    int64_t x = 0, fstretch = 0, fshrink = 0;
    bool inf_stretch = false, inf_shrink = false;
    for (int32_t p = q; p != tc_null; p = link(p)) {
        if (is_char_node(p) || type(p) == tc_ligature_node) {
            const int32_t cn = chr_of(E, p);
            x += char_width(type(cn), char_info(type(cn), subtype(cn)));
            fstretch += tex_char_expand_amount(E, type(cn), subtype(cn), true);
            fshrink += tex_char_expand_amount(E, type(cn), subtype(cn), false);
            continue;
        }
        switch (type(p)) {
        case tc_hlist_node:
        case tc_vlist_node:
        case tc_rule_node:
        case tc_unset_node:
        case tc_kern_node:
        case tc_math_node:
        case tc_margin_kern_node: x += width(p); break;
        case tc_glue_node: {
            const int32_t gs = glue_ptr(p);
            x += width(gs);
            if (stretch_order(gs) != tc_normal && stretch(gs) != 0) inf_stretch = true;
            if (shrink_order(gs) != tc_normal && shrink(gs) != 0) inf_shrink = true;
            break;
        }
        default: break;
        }
    }
    const int64_t d = w - x;
    double ratio;
    if (d > 0 && !inf_stretch && fstretch > 0) {
        const double r = ((double)(d)) / ((double)(fstretch));
        ratio = r < 1.0 ? r : 1.0;  // std::min(1.0, r)
    } else if (d < 0 && !inf_shrink && fshrink > 0) {
        const double r = ((double)(-d)) / ((double)(fshrink));
        ratio = -(r < 1.0 ? r : 1.0);
    } else {
        return;
    }
    for (int32_t p = q; p != tc_null; p = link(p)) {
        if (is_char_node(p) || type(p) == tc_ligature_node) {
            expand_subst(E, p, ratio);
        } else if (type(p) == tc_disc_node) {  // the texts of a break not taken
            for (int32_t r = info(p + 1); r != tc_null; r = link(r))
                if (is_char_node(r) || type(r) == tc_ligature_node) expand_subst(E, r, ratio);
            for (int32_t r = link(p + 1); r != tc_null; r = link(r))
                if (is_char_node(r) || type(r) == tc_ligature_node) expand_subst(E, r, ratio);
        }
    }
}
