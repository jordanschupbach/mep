// e-TeX's larger pieces for the engine (mep-etex.ch calls these):
// expressions (\numexpr, \dimexpr, \glueexpr, \muexpr), the status
// enquiries that return values (\currentgrouplevel, \fontcharwd ...),
// \showgroups and \showifs and the group and conditional tracing,
// \scantokens. Written from the e-TeX manual's description of each.

#include <stdarg.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "base/map.h"
#include "base/str.h"
#include "tex/tex_accessors.h"

#define kInfinity INT32_C(2147483647)   // \S108's infinity: the largest integer
#define kMaxDimen INT32_C(07777777777)  // \S421's max_dimen: 2^30-1 sp

// --- Printing C strings ---------------------------------------------------------------
//
// The generated print routines take pool string numbers; text written here
// goes through print_char, which is what print does for a multi-character
// string anyway.

void tex_print_str(TexEngine *E, const char *s) {
    for (; *s; ++s) tex_print_char(E, ((uint8_t)(*s)));
}

void tex_print_esc_str(TexEngine *E, const char *s) {
    const int32_t esc = int_par(tc_escape_char_code);
    if (esc >= 0 && esc < 256) tex_print(E, esc);
    tex_print_str(E, s);
}

void tex_print_nl_str(TexEngine *E, const char *s) {
    if ((E->term_offset > 0 && tex_podd(E->selector)) || (E->file_offset > 0 && E->selector >= tc_log_only)) tex_print_ln(E);
    tex_print_str(E, s);
}

void tex_print_err_str(TexEngine *E, const char *s) {
    tex_print_nl_str(E, "! ");
    tex_print_str(E, s);
}

int32_t tex_pool_string(TexEngine *E, const char *s) {
    // Reused only while that number still holds this text: TeX gives the
    // numbers of flushed strings out again.
    const size_t len = strlen(s);
    const int32_t *it = (const int32_t *)strmap_get(&E->pool_string_cache_, sv_make(s, len));
    if (it != NULL && *it < E->str_ptr) {
        const int32_t n = *it;
        if (((size_t)(TEX_AT(E, str_start, n + 1) - TEX_AT(E, str_start, n))) == len &&
            memcmp(&TEX_AT(E, str_pool, TEX_AT(E, str_start, n)), s, len) == 0)
            return n;
    }
    for (const char *p = s; *p; ++p) {
        if (E->pool_ptr >= E->pool_size) break;
        TEX_AT(E, str_pool, E->pool_ptr++) = ((uint8_t)(*p));
    }
    const int32_t n = tex_make_string(E);
    *(int32_t *)strmap_put(&E->pool_string_cache_, sv_make(s, len), NULL) = n;
    return n;
}

void tex_set_help(TexEngine *E, int n, ...) {
    // tex.web keeps help lines last-first: help_line[0] is the bottom line.
    E->help_ptr = (int32_t)n;
    int32_t k = E->help_ptr - 1;
    va_list ap;
    va_start(ap, n);
    for (int i = 0; i < n; i++) TEX_AT(E, help_line, k--) = tex_pool_string(E, va_arg(ap, const char *));
    va_end(ap);
}

// --- Groups and conditionals ----------------------------------------------------------

void tex_print_group(TexEngine *E, bool leaving) {
    switch (E->cur_group) {
    case tc_bottom_level:
        tex_print_str(E, "bottom level");
        return;
    case tc_simple_group:
    case tc_semi_simple_group:
        if (E->cur_group == tc_semi_simple_group) tex_print_str(E, "semi ");
        tex_print_str(E, "simple");
        break;
    case tc_hbox_group:
    case tc_adjusted_hbox_group:
        if (E->cur_group == tc_adjusted_hbox_group) tex_print_str(E, "adjusted ");
        tex_print_str(E, "hbox");
        break;
    case tc_vbox_group: tex_print_str(E, "vbox"); break;
    case tc_vtop_group: tex_print_str(E, "vtop"); break;
    case tc_align_group:
    case tc_no_align_group:
        if (E->cur_group == tc_no_align_group) tex_print_str(E, "no ");
        tex_print_str(E, "align");
        break;
    case tc_output_group: tex_print_str(E, "output"); break;
    case tc_disc_group: tex_print_str(E, "disc"); break;
    case tc_insert_group: tex_print_str(E, "insert"); break;
    case tc_vcenter_group: tex_print_str(E, "vcenter"); break;
    case tc_math_group:
    case tc_math_choice_group:
    case tc_math_shift_group:
    case tc_math_left_group:
        tex_print_str(E, "math");
        if (E->cur_group == tc_math_choice_group) tex_print_str(E, " choice");
        else if (E->cur_group == tc_math_shift_group) tex_print_str(E, " shift");
        else if (E->cur_group == tc_math_left_group) tex_print_str(E, " left");
        break;
    default: break;
    }
    tex_print_str(E, " group (level ");
    tex_print_int(E, (leaving ? E->cur_level + 1 : E->cur_level) - tc_level_one);
    tex_print_char(E, ')');
    // new_save_level put the starting line just below the boundary: two
    // below save_ptr when entering, one below when leaving (unsave has
    // stopped at the boundary).
    const int32_t line_at = TEX_AT(E, save_stack, E->save_ptr - (leaving ? 1 : 2)).int_;
    if (line_at != 0) {
        tex_print_str(E, leaving ? " entered at line " : " at line ");
        tex_print_int(E, line_at);
    }
}

void tex_group_trace(TexEngine *E, bool leaving) {
    tex_begin_diagnostic(E);
    tex_print_char(E, '{');
    tex_print_str(E, leaving ? "leaving " : "entering ");
    tex_print_group(E, leaving);
    tex_print_char(E, '}');
    tex_end_diagnostic(E, false);
}

void tex_show_save_groups(TexEngine *E) {
    // Walk the boundaries from the innermost group out, showing each the
    // way \tracinggroups names it, and the command that began it.
    const int32_t saved_group = E->cur_group, saved_level = E->cur_level, saved_boundary = E->cur_boundary;
    const int32_t saved_ptr = E->save_ptr;
    tex_print_nl_str(E, "");
    tex_print_ln(E);
    while (E->cur_group != tc_bottom_level) {
        E->save_ptr = E->cur_boundary;  // so print_group finds the line one below
        tex_print_nl_str(E, "### ");
        E->cur_level--;  // print_group(true) prints cur_level+1
        tex_print_group(E, true);
        E->cur_level++;
        const char *begun = NULL;
        switch (E->cur_group) {
        case tc_simple_group: begun = "{"; break;
        case tc_semi_simple_group: begun = "\\begingroup"; break;
        case tc_hbox_group:
        case tc_adjusted_hbox_group: begun = "\\hbox{"; break;
        case tc_vbox_group: begun = "\\vbox{"; break;
        case tc_vtop_group: begun = "\\vtop{"; break;
        case tc_align_group: begun = "\\halign{"; break;
        case tc_no_align_group: begun = "\\noalign{"; break;
        case tc_output_group: begun = "\\output{"; break;
        case tc_disc_group: begun = "\\discretionary{"; break;
        case tc_insert_group: begun = "\\insert{"; break;
        case tc_vcenter_group: begun = "\\vcenter{"; break;
        case tc_math_group: begun = "{"; break;
        case tc_math_choice_group: begun = "\\mathchoice{"; break;
        case tc_math_shift_group: begun = "$"; break;
        case tc_math_left_group: begun = "\\left"; break;
        default: break;
        }
        if (begun) {
            tex_print_str(E, " (");
            tex_print_str(E, begun);
            tex_print_char(E, ')');
        }
        // up one level: the boundary records the enclosing group and boundary
        const int32_t b = E->cur_boundary;
        E->cur_group = TEX_AT(E, save_stack, b).hh.b1;
        E->cur_boundary = TEX_AT(E, save_stack, b).hh.rh;
        E->cur_level--;
    }
    tex_print_nl_str(E, "### bottom level");
    E->cur_group = saved_group;
    E->cur_level = saved_level;
    E->cur_boundary = saved_boundary;
    E->save_ptr = saved_ptr;
}

void tex_print_if_line(TexEngine *E, int32_t l) {
    if (l != 0) {
        tex_print_str(E, " entered on line ");
        tex_print_int(E, l);
    }
}

void tex_show_if_status(TexEngine *E) {
    int32_t n, l;
    tex_print_str(E, ": ");
    if (E->cur_cmd == tc_fi_or_else) {
        tex_print_cmd_chr(E, tc_if_test, E->cur_if);
        tex_print_char(E, ' ');
        n = 0;
        l = E->if_line;
    } else {
        n = 1;
        l = E->line_;
    }
    for (int32_t q = E->cond_ptr; q != tc_null; q = link(q)) n++;
    tex_print_str(E, "(level ");
    tex_print_int(E, n);
    tex_print_char(E, ')');
    tex_print_if_line(E, l);
}

void tex_show_if_list(TexEngine *E) {
    int32_t n = 0;
    for (int32_t p = E->cond_ptr; p != tc_null; p = link(p)) n++;
    if (n == 0) {
        tex_print_nl_str(E, "### no active conditionals");
        return;
    }
    int32_t p = E->cond_ptr, t = E->cur_if, l = E->if_line, m = E->if_limit;
    do {
        tex_print_nl_str(E, "### level ");
        tex_print_int(E, n);
        tex_print_str(E, ": ");
        tex_print_cmd_chr(E, tc_if_test, t);
        if (m == tc_fi_code) tex_print_esc_str(E, "else");
        tex_print_if_line(E, l);
        n--;
        t = subtype(p);
        l = TEX_AT(E, mem, p + 1).int_;
        m = type(p);
        p = link(p);
    } while (p != tc_null);
}

// --- Status enquiries ---------------------------------------------------------------------

void tex_print_etex_last_item(TexEngine *E, int32_t chr) {
    if (chr > tc_mu_expr_code) {
        tex_print_pdf_last_item(E, chr);
        return;
    }
    const char *n = "badness";
    switch (chr) {
    case tc_eTeX_version_code: n = "eTeXversion"; break;
    case tc_current_group_level_code: n = "currentgrouplevel"; break;
    case tc_current_group_type_code: n = "currentgrouptype"; break;
    case tc_current_if_level_code: n = "currentiflevel"; break;
    case tc_current_if_type_code: n = "currentiftype"; break;
    case tc_current_if_branch_code: n = "currentifbranch"; break;
    case tc_glue_stretch_order_code: n = "gluestretchorder"; break;
    case tc_glue_shrink_order_code: n = "glueshrinkorder"; break;
    case tc_last_node_type_code: n = "lastnodetype"; break;
    case tc_font_char_wd_code: n = "fontcharwd"; break;
    case tc_font_char_ht_code: n = "fontcharht"; break;
    case tc_font_char_dp_code: n = "fontchardp"; break;
    case tc_font_char_ic_code: n = "fontcharic"; break;
    case tc_par_shape_length_code: n = "parshapelength"; break;
    case tc_par_shape_indent_code: n = "parshapeindent"; break;
    case tc_par_shape_dimen_code: n = "parshapedimen"; break;
    case tc_glue_stretch_code: n = "gluestretch"; break;
    case tc_glue_shrink_code: n = "glueshrink"; break;
    case tc_mu_to_glue_code: n = "mutoglue"; break;
    case tc_glue_to_mu_code: n = "gluetomu"; break;
    case tc_num_expr_code: n = "numexpr"; break;
    case tc_dimen_expr_code: n = "dimexpr"; break;
    case tc_glue_expr_code: n = "glueexpr"; break;
    case tc_mu_expr_code: n = "muexpr"; break;
    default: break;
    }
    tex_print_esc_str(E, n);
}

// A glue result handed to scan_something_internal, which adds a reference
// to whatever it returns (tex.web's results there are borrowed from eqtb).
// These results are already the caller's, so give one back first.
void tex_return_owned_glue(TexEngine *E, int32_t q, int32_t level) {
    glue_ref_count(q) -= 1;
    E->cur_val = q;
    E->cur_val_level = level;
}

void tex_fetch_etex_item(TexEngine *E, int32_t m) {
    if (m > tc_mu_expr_code) {
        tex_fetch_pdf_item(E, m);
        return;
    }
    switch (m) {
    case tc_eTeX_version_code:
        E->cur_val = tc_eTeX_version;
        E->cur_val_level = tc_int_val;
        return;
    case tc_current_group_level_code:
        E->cur_val = E->cur_level - tc_level_one;
        E->cur_val_level = tc_int_val;
        return;
    case tc_current_group_type_code:
        E->cur_val = E->cur_group;
        E->cur_val_level = tc_int_val;
        return;
    case tc_current_if_level_code: {
        int32_t n = 0;
        for (int32_t p = E->cond_ptr; p != tc_null; p = link(p)) n++;
        E->cur_val = n;
        E->cur_val_level = tc_int_val;
        return;
    }
    case tc_current_if_type_code:
        if (E->cond_ptr == tc_null) E->cur_val = 0;
        else if (E->cur_if < tc_unless_code) E->cur_val = E->cur_if + 1;
        else E->cur_val = -(E->cur_if - tc_unless_code + 1);
        E->cur_val_level = tc_int_val;
        return;
    case tc_current_if_branch_code:
        if (E->if_limit == tc_or_code || E->if_limit == tc_else_code) E->cur_val = 1;
        else if (E->if_limit == tc_fi_code) E->cur_val = -1;
        else E->cur_val = 0;
        E->cur_val_level = tc_int_val;
        return;
    case tc_glue_stretch_order_code:
    case tc_glue_shrink_order_code: {
        tex_scan_glue(E, tc_glue_val);
        const int32_t q = E->cur_val;
        E->cur_val = m == tc_glue_stretch_order_code ? stretch_order(q) : shrink_order(q);
        tex_delete_glue_ref(E, q);
        E->cur_val_level = tc_int_val;
        return;
    }
    case tc_last_node_type_code:
        E->cur_val_level = tc_int_val;
        if (tail() == head() || mode() == 0) {
            E->cur_val = (mode() == tc_vmode && tail() == head()) ? E->last_node_type : -1;
        } else if (is_char_node(tail())) {
            E->cur_val = 0;
        } else if (type(tail()) <= tc_unset_node) {
            E->cur_val = type(tail()) + 1;
        } else {
            E->cur_val = tc_unset_node + 2;
        }
        return;
    case tc_font_char_wd_code:
    case tc_font_char_ht_code:
    case tc_font_char_dp_code:
    case tc_font_char_ic_code: {
        tex_scan_font_ident(E);
        const int32_t fnt = E->cur_val;
        tex_scan_char_num(E);
        E->cur_val_level = tc_dimen_val;
        if (TEX_AT(E, font_bc, fnt) <= E->cur_val && TEX_AT(E, font_ec, fnt) >= E->cur_val) {
            const TexFourQuarters ci = char_info(fnt, E->cur_val);
            if (!char_exists(ci)) {
                E->cur_val = 0;
            } else if (m == tc_font_char_wd_code) {
                E->cur_val = char_width(fnt, ci);
            } else if (m == tc_font_char_ht_code) {
                E->cur_val = char_height(fnt, ci);
            } else if (m == tc_font_char_dp_code) {
                E->cur_val = char_depth(fnt, ci);
            } else {
                E->cur_val = char_italic(fnt, ci);
            }
        } else {
            E->cur_val = 0;
        }
        return;
    }
    case tc_par_shape_length_code:
    case tc_par_shape_indent_code:
    case tc_par_shape_dimen_code: {
        int32_t q = m - tc_par_shape_length_code;  // 0 length, 1 indent, 2 dimen
        tex_scan_int(E);
        const int32_t ps = equiv(tc_par_shape_loc);
        E->cur_val_level = tc_dimen_val;
        if (ps == tc_null || E->cur_val <= 0) {
            E->cur_val = 0;
            return;
        }
        int32_t n = E->cur_val;
        if (q == 2) {  // \parshapedimen: odd n the indent, even n the length
            q = n % 2;  // 1 indent, 0 length
            n = (n + q) / 2;
        }
        if (n > info(ps)) n = info(ps);
        E->cur_val = TEX_AT(E, mem, ps + 2 * n - q).int_;
        return;
    }
    case tc_glue_stretch_code:
    case tc_glue_shrink_code: {
        tex_scan_glue(E, tc_glue_val);
        const int32_t q = E->cur_val;
        E->cur_val = m == tc_glue_stretch_code ? stretch(q) : shrink(q);
        tex_delete_glue_ref(E, q);
        E->cur_val_level = tc_dimen_val;
        return;
    }
    case tc_mu_to_glue_code:
        tex_scan_glue(E, tc_mu_val);
        tex_return_owned_glue(E, E->cur_val, tc_glue_val);
        return;
    case tc_glue_to_mu_code:
        tex_scan_glue(E, tc_glue_val);
        tex_return_owned_glue(E, E->cur_val, tc_mu_val);
        return;
    case tc_num_expr_code:
    case tc_dimen_expr_code:
    case tc_glue_expr_code:
    case tc_mu_expr_code: {
        const int32_t l = m - tc_num_expr_code;  // int_val .. mu_val
        const int32_t v = tex_scan_expr(E, l);
        if (l >= tc_glue_val) {
            tex_return_owned_glue(E, v, l);
        } else {
            E->cur_val = v;
            E->cur_val_level = l;
        }
        return;
    }
    default:
        E->cur_val = 0;
        E->cur_val_level = tc_int_val;
        return;
    }
}

int32_t tex_fetch_penalties(TexEngine *E, int32_t m) {
    tex_scan_int(E);
    const int32_t q = equiv(m);
    if (q == tc_null || E->cur_val < 0) return 0;
    const int32_t n = TEX_AT(E, mem, q + 1).int_;
    if (E->cur_val == 0) return n;
    const int32_t k = E->cur_val > n ? n : E->cur_val;
    return TEX_AT(E, mem, q + 1 + k).int_;
}

// --- Expressions --------------------------------------------------------------------------
//
// <expr> = <term> {+|- <term>}; <term> = <factor> {*|/ <integer factor>};
// <factor> = ( <expr> ) | a quantity of the expression's type. Every
// result is checked against the type's range; division rounds (halves
// away from zero); a multiplication followed directly by a division is
// done as one scaling with a 64-bit intermediate. Overflow sets
// arith_error, reported once by scan_expr.

static int64_t Bound(int32_t l) { return l == tc_int_val ? kInfinity : kMaxDimen; }

// n/d rounded, halves away from zero
static int64_t RoundedQuotient(int64_t n, int64_t d) {
    const bool neg = (n < 0) != (d < 0);
    const int64_t an = n < 0 ? -n : n, ad = d < 0 ? -d : d;
    int64_t q = an / ad;
    if (2 * (an - q * ad) >= ad) q++;
    return neg ? -q : q;
}

static int32_t expr_sum(TexEngine *E, int32_t l);

static void expr_next(TexEngine *E) {
    do {
        tex_get_x_token(E);
    } while (E->cur_cmd == tc_spacer);
}

static bool expr_is(TexEngine *E, int chr) { return E->cur_tok == tc_other_token + chr; }

static int32_t expr_check(TexEngine *E, int64_t v, int32_t l) {
    if (v > Bound(l) || v < -Bound(l)) {
        E->arith_error = true;
        return 0;
    }
    return ((int32_t)(v));
}

static int32_t expr_quantity(TexEngine *E, int32_t l) {
    switch (l) {
    case tc_int_val: tex_scan_int(E); break;
    case tc_dimen_val: tex_scan_dimen(E, false, false, false); break;
    case tc_glue_val: tex_scan_glue(E, tc_glue_val); break;
    default: tex_scan_glue(E, tc_mu_val); break;
    }
    return E->cur_val;
}

static int32_t expr_factor(TexEngine *E, int32_t l) {
    expr_next(E);
    if (expr_is(E, '(')) {
        const int32_t v = expr_sum(E, l);
        if (!expr_is(E, ')')) {
            tex_print_err_str(E, "Missing ) inserted for expression");
            tex_set_help(E, 1, "I was expecting to see `+', `-', `*', `/', or `)'. Didn't.");
            tex_back_error(E);
        }
        expr_next(E);
        return v;
    }
    tex_back_input(E);
    const int32_t v = expr_quantity(E, l);
    expr_next(E);
    return v;
}

// x*n/d (d==0: plain x*n) for one value of type lv
static int32_t expr_scale_one(TexEngine *E, int32_t x, int32_t lv, int64_t n, int64_t d) {
    if (d == 0) return expr_check(E, ((int64_t)(x)) * n, lv);
    return expr_check(E, RoundedQuotient(((int64_t)(x)) * n, d), lv);
}

static int32_t expr_scale(TexEngine *E, int32_t l, int32_t v, int64_t n, int64_t d) {
    // f*n/d (d==0: plain f*n) on one value of type l, glue componentwise
    if (l < tc_glue_val) return expr_scale_one(E, v, l, n, d);
    const int32_t r = tex_new_spec(E, v);
    width(r) = expr_scale_one(E, width(v), tc_dimen_val, n, d);
    stretch(r) = expr_scale_one(E, stretch(v), tc_dimen_val, n, d);
    shrink(r) = expr_scale_one(E, shrink(v), tc_dimen_val, n, d);
    if (stretch(r) == 0) stretch_order(r) = tc_normal;
    if (shrink(r) == 0) shrink_order(r) = tc_normal;
    tex_delete_glue_ref(E, v);
    return r;
}

static int32_t expr_term(TexEngine *E, int32_t l) {
    int32_t v = expr_factor(E, l);
    for (;;) {
        if (expr_is(E, '*')) {
            const int32_t n = expr_factor(E, tc_int_val);
            if (expr_is(E, '/')) {
                const int32_t d = expr_factor(E, tc_int_val);
                if (d == 0) {
                    E->arith_error = true;
                    v = expr_scale(E, l, v, 0, 1);
                } else {
                    v = expr_scale(E, l, v, n, d);
                }
            } else {
                v = expr_scale(E, l, v, n, 0);
            }
        } else if (expr_is(E, '/')) {
            const int32_t d = expr_factor(E, tc_int_val);
            if (d == 0) {
                E->arith_error = true;
                v = expr_scale(E, l, v, 0, 1);
            } else {
                v = expr_scale(E, l, v, 1, d);
            }
        } else {
            return v;
        }
    }
}

static int32_t expr_add(TexEngine *E, int32_t l, int32_t a, int32_t b, bool subtract) {
    if (l < tc_glue_val) {
        const int64_t bb = subtract ? -((int64_t)(b)) : b;
        return expr_check(E, ((int64_t)(a)) + bb, l);
    }
    const int32_t sg = subtract ? -1 : 1;
    const int32_t r = tex_new_spec(E, a);
    width(r) = expr_check(E, ((int64_t)(width(a))) + sg * ((int64_t)(width(b))), tc_dimen_val);
    if (stretch_order(a) == stretch_order(b)) {
        stretch(r) = expr_check(E, ((int64_t)(stretch(a))) + sg * ((int64_t)(stretch(b))), tc_dimen_val);
    } else if (stretch_order(a) < stretch_order(b) && stretch(b) != 0) {
        stretch(r) = sg * stretch(b);
        stretch_order(r) = stretch_order(b);
    }
    if (shrink_order(a) == shrink_order(b)) {
        shrink(r) = expr_check(E, ((int64_t)(shrink(a))) + sg * ((int64_t)(shrink(b))), tc_dimen_val);
    } else if (shrink_order(a) < shrink_order(b) && shrink(b) != 0) {
        shrink(r) = sg * shrink(b);
        shrink_order(r) = shrink_order(b);
    }
    if (stretch(r) == 0) stretch_order(r) = tc_normal;
    if (shrink(r) == 0) shrink_order(r) = tc_normal;
    tex_delete_glue_ref(E, a);
    tex_delete_glue_ref(E, b);
    return r;
}

static int32_t expr_sum(TexEngine *E, int32_t l) {
    int32_t e = expr_term(E, l);
    for (;;) {
        if (expr_is(E, '+')) {
            e = expr_add(E, l, e, expr_term(E, l), false);
        } else if (expr_is(E, '-')) {
            e = expr_add(E, l, e, expr_term(E, l), true);
        } else {
            return e;
        }
    }
}

int32_t tex_scan_expr(TexEngine *E, int32_t l) {
    const bool outer_error = E->arith_error;
    E->arith_error = false;
    int32_t e = expr_sum(E, l);
    // One \relax ends the expression and is absorbed; anything else that
    // ended it is read again.
    if (E->cur_cmd != tc_relax) tex_back_input(E);
    if (E->arith_error) {
        tex_print_err_str(E, "Arithmetic overflow");
        tex_set_help(E, 2, "I can't evaluate this expression,", "since the result is out of range.");
        tex_error(E);
        if (l >= tc_glue_val) {
            tex_delete_glue_ref(E, e);
            e = tc_zero_glue;
            glue_ref_count(e) += 1;
        } else {
            e = 0;
        }
    }
    E->arith_error = outer_error;
    return e;
}

// --- \scantokens ------------------------------------------------------------------------

void tex_pseudo_start(TexEngine *E) {
    tex_scan_general_text(E);
    // The tokens as characters, the way \write would write them, cut into
    // lines at each \newlinechar.
    const int32_t saved_selector = E->selector;
    E->selector = tc_new_string;
    const int32_t b = E->pool_ptr;
    tex_token_show(E, temp_head());
    E->selector = saved_selector;
    tex_flush_list(E, link(temp_head()));
    StrList lines = STRLIST_INIT;
    strlist_push(&lines, sv_make("", 0));
    const int32_t nl = int_par(tc_new_line_char_code);
    for (int32_t k = b; k < E->pool_ptr; k++) {
        const int32_t ch = TEX_AT(E, str_pool, k);
        if (ch == nl) {
            strlist_push(&lines, sv_make("", 0));
        } else {
            str_push(&lines.items[lines.len - 1], ((char)(ch)));
        }
    }
    E->pool_ptr = b;
    tex_begin_file_reading(E);
    E->line_ = 0;
    limit() = start();
    loc() = limit() + 1;  // the first line is read as the next one
    tex_alpha_open_lines(&TEX_AT(E, input_file, index_()), &lines);
    if (int_par(tc_tracing_scan_tokens_code) > 0) {
        if (E->term_offset > E->max_print_line - 3) {
            tex_print_ln(E);
        } else if (E->term_offset > 0 || E->file_offset > 0) {
            tex_print_char(E, ' ');
        }
        name() = tc_traced_pseudo_name;
        tex_print_str(E, "( ");
        E->open_parens++;
        tex_alpha_flush(&E->term_out);
    } else {
        name() = tc_pseudo_name;
    }
}

// --- Mark classes -------------------------------------------------------------------------
//
// Class 0 is TeX's own cur_mark array; the others live here, kept by the
// same rules (\S977-979 for \vsplit, \S1012-1016 for the page).

int32_t *tex_class_mark_slot(TexEngine *E, int32_t cls, int32_t kind) {
    if (E->class_marks_.len == 0) {
        array_resize(&E->class_marks_, (size_t)(5 * tc_number_regs));
        for (size_t i = 0; i < E->class_marks_.len; i++) E->class_marks_.items[i] = tc_null;
    }
    if (cls > E->max_mark_class_) E->max_mark_class_ = cls;
    return &E->class_marks_.items[((size_t)(cls * 5 + kind))];
}

int32_t tex_class_mark(TexEngine *E, int32_t cls, int32_t kind) {
    if (E->class_marks_.len == 0 || cls > E->max_mark_class_) return tc_null;
    return E->class_marks_.items[((size_t)(cls * 5 + kind))];
}

void tex_vsplit_marks_init(TexEngine *E) {
    static const int32_t kinds[2] = {tc_split_first_mark_code, tc_split_bot_mark_code};
    for (int32_t k = 1; k <= E->max_mark_class_; k++) {
        for (int j = 0; j < 2; j++) {
            int32_t *slot = tex_class_mark_slot(E, k, kinds[j]);
            if (*slot != tc_null) {
                tex_delete_token_ref(E, *slot);
                *slot = tc_null;
            }
        }
    }
}

void tex_vsplit_class_mark(TexEngine *E, int32_t p) {
    const int32_t cls = mark_class(p);
    int32_t *fst = tex_class_mark_slot(E, cls, tc_split_first_mark_code);
    int32_t *btm = tex_class_mark_slot(E, cls, tc_split_bot_mark_code);
    if (*fst == tc_null) {
        *fst = mark_ptr(p);
        *btm = *fst;
        token_ref_count(*fst) += 2;
    } else {
        tex_delete_token_ref(E, *btm);
        *btm = mark_ptr(p);
        token_ref_count(*btm) += 1;
    }
}

void tex_fire_up_marks_init(TexEngine *E) {
    for (int32_t k = 1; k <= E->max_mark_class_; k++) {
        int32_t *btm = tex_class_mark_slot(E, k, tc_bot_mark_code);
        if (*btm == tc_null) continue;
        int32_t *tp = tex_class_mark_slot(E, k, tc_top_mark_code);
        int32_t *fst = tex_class_mark_slot(E, k, tc_first_mark_code);
        if (*tp != tc_null) tex_delete_token_ref(E, *tp);
        *tp = *btm;
        token_ref_count(*tp) += 1;
        if (*fst != tc_null) tex_delete_token_ref(E, *fst);
        *fst = tc_null;
    }
}

void tex_page_class_mark(TexEngine *E, int32_t p) {
    const int32_t cls = mark_class(p);
    int32_t *fst = tex_class_mark_slot(E, cls, tc_first_mark_code);
    int32_t *btm = tex_class_mark_slot(E, cls, tc_bot_mark_code);
    if (*fst == tc_null) {
        *fst = mark_ptr(p);
        token_ref_count(*fst) += 1;
    }
    if (*btm != tc_null) tex_delete_token_ref(E, *btm);
    *btm = mark_ptr(p);
    token_ref_count(*btm) += 1;
}

void tex_fire_up_marks_done(TexEngine *E) {
    for (int32_t k = 1; k <= E->max_mark_class_; k++) {
        int32_t *tp = tex_class_mark_slot(E, k, tc_top_mark_code);
        int32_t *fst = tex_class_mark_slot(E, k, tc_first_mark_code);
        if (*tp != tc_null && *fst == tc_null) {
            *fst = *tp;
            token_ref_count(*tp) += 1;
        }
    }
}

void tex_class_marks_cleanup(TexEngine *E) {
    for (int32_t k = 1; k <= E->max_mark_class_; k++) {
        for (int32_t kind = tc_top_mark_code; kind <= tc_split_bot_mark_code; kind++) {
            int32_t *slot = tex_class_mark_slot(E, k, kind);
            if (*slot != tc_null) {
                tex_delete_token_ref(E, *slot);
                *slot = tc_null;
            }
        }
    }
}
