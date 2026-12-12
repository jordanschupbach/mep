#ifndef MEP_TEX_ACCESSORS_H
#define MEP_TEX_ACCESSORS_H

// tex.web's field macros, for the hand-written parts of the engine
// (tex_etex.c, tex_pdf.c ...): the generated code has the macros expanded,
// the C written by hand uses these. Same names and meanings as the WEB
// macros they mirror (\S numbers given), and like them each is an lvalue
// where the WEB macro is one.
//
// They are spelled as tex.web spells them -- link(p), info(p), loc() --
// so they read as the algorithms they come from, and they refer to the
// engine as `E`, the name every engine function gives its TexEngine
// pointer. Names this short are only safe where nothing else is: include
// this header last, in the engine's own .c files, and in no header.

#include "tex/gen/tex_gen.h"

#ifdef __cplusplus
extern "C" {
#endif

#define TEX_MEM(p) TEX_AT(E, mem, p)
#define TEX_EQTB(p) TEX_AT(E, eqtb, p)

// \S118, \S133: one-word fields
#define link(p) (TEX_MEM(p).hh.rh)
#define info(p) (TEX_MEM(p).hh.lh)
#define type(p) (TEX_MEM(p).hh.b0)
#define subtype(p) (TEX_MEM(p).hh.b1)
#define is_char_node(p) ((p) >= E->hi_mem_min)
// \S135: boxes
#define width(p) (TEX_MEM((p) + 1).int_)
#define depth(p) (TEX_MEM((p) + 2).int_)
#define height(p) (TEX_MEM((p) + 3).int_)
#define shift_amount(p) (TEX_MEM((p) + 4).int_)
#define list_ptr(p) (TEX_MEM((p) + 5).hh.rh)
#define glue_order(p) (TEX_MEM((p) + 5).hh.b1)
#define glue_sign(p) (TEX_MEM((p) + 5).hh.b0)
#define glue_set(p) (TEX_MEM((p) + 6).gr)
// \S150: glue specifications
#define glue_ref_count(p) (TEX_MEM(p).hh.rh)
#define stretch(p) (TEX_MEM((p) + 2).int_)
#define shrink(p) (TEX_MEM((p) + 3).int_)
#define stretch_order(p) (TEX_MEM(p).hh.b0)
#define shrink_order(p) (TEX_MEM(p).hh.b1)
// \S149, \S157
#define glue_ptr(p) (TEX_MEM((p) + 1).hh.lh)
#define leader_ptr(p) (TEX_MEM((p) + 1).hh.rh)
#define penalty(p) (TEX_MEM((p) + 1).int_)
// \S200
#define token_ref_count(p) (TEX_MEM(p).hh.lh)
// \S221: eqtb
#define eq_level(p) (TEX_EQTB(p).hh.b1)
#define eq_type(p) (TEX_EQTB(p).hh.b0)
#define equiv(p) (TEX_EQTB(p).hh.rh)
#define int_par(code) (TEX_EQTB(tc_int_base + (code)).int_)
#define dimen_par(code) (TEX_EQTB(tc_dimen_base + (code)).int_)
#define glue_par(code) (TEX_EQTB(tc_glue_base + (code)).hh.rh)
// \S256: the hash
#define text(p) (TEX_AT(E, hash, p).rh)
// \S302: the current input state
#define state_() (E->cur_input.state_field)
#define index_() (E->cur_input.index_field)
#define start() (E->cur_input.start_field)
#define loc() (E->cur_input.loc_field)
#define limit() (E->cur_input.limit_field)
#define name() (E->cur_input.name_field)
// \S213: the semantic nest
#define mode() (E->cur_list.mode_field)
#define head() (E->cur_list.head_field)
#define tail() (E->cur_list.tail_field)
// \S554: font metrics
#define char_info(fnt, chr) (TEX_AT(E, font_info, TEX_AT(E, char_base, fnt) + (chr)).qqqq)
#define char_width(fnt, ci) (TEX_AT(E, font_info, TEX_AT(E, width_base, fnt) + (ci).b0).int_)
#define char_height(fnt, ci) (TEX_AT(E, font_info, TEX_AT(E, height_base, fnt) + (ci).b1 / 16).int_)
#define char_depth(fnt, ci) (TEX_AT(E, font_info, TEX_AT(E, depth_base, fnt) + (ci).b1 % 16).int_)
#define char_italic(fnt, ci) (TEX_AT(E, font_info, TEX_AT(E, italic_base, fnt) + (ci).b2 / 4).int_)
#define char_exists(ci) ((ci).b0 > 0)
// \S162: the list heads at the top of mem (mem_top is set at run time)
#define page_ins_head() (E->mem_top)
#define contrib_head() (E->mem_top - 1)
#define page_head() (E->mem_top - 2)
#define temp_head() (E->mem_top - 3)
#define hold_head() (E->mem_top - 4)
#define adjust_head() (E->mem_top - 5)
#define garbage() (E->mem_top - 12)
#define backup_head() (E->mem_top - 13)
// \S141, mep-etex.ch: marks
#define mark_ptr(p) (TEX_MEM((p) + 1).hh.rh)
#define mark_class(p) (TEX_MEM((p) + 1).hh.lh)

#ifdef __cplusplus
}
#endif

#endif
