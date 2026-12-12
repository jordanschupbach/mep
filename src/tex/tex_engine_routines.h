#ifndef MEP_TEX_ENGINE_ROUTINES_H
#define MEP_TEX_ENGINE_ROUTINES_H

// The hand-written routines of the engine, beside the generated ones
// (src/tex/gen/tex_gen.h): what the change files call that is not in
// tex.web -- opening files through the resolver, the command line, the
// string pool, the clock -- and the larger pieces of e-TeX and pdfTeX.
// tools/web2c reads this header: every `tex_<name>(TexEngine *E, ...)`
// declared here may be called from the change files as the Pascal
// routine <name>, a pointer parameter (other than to const data or
// chars) being a `var` parameter.
//
// Each takes the engine as `E`. Strings that come from TeX's own text
// (token lists, pool strings, \special contents) may hold any byte, NUL
// included, so they go in as StrView and come back as an owned Str (the
// caller frees it); C string literals written here go in as const char *.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/str.h"
#include "tex/tex_pdf_state.h"
#include "tex/tex_runtime.h"

#ifdef __cplusplus
extern "C" {
#endif

// --- The system (tex_system.c) --------------------------------------------------------
/** @brief Sets the capacities (mem_top, pool_size, ...) from `opt`, before alloc_arrays. */
void tex_set_capacities(TexEngine *E);

/** @brief Opens name_of_file for reading as a file of `kind` (tex_kind, tfm_kind), through the resolver. */
bool tex_open_alpha_in(TexEngine *E, TexAlphaFile *f, int32_t kind);
bool tex_open_byte_in(TexEngine *E, TexByteFile *f, int32_t kind);
/** @brief Opens name_of_file as a format: from opt.format_dirs, else through the resolver. */
bool tex_open_word_in(TexEngine *E, TexWordFile *f, int32_t kind);
/** @brief Opens name_of_file for writing, in the output directory. */
bool tex_open_alpha_out(TexEngine *E, TexAlphaFile *f);
bool tex_open_byte_out(TexEngine *E, TexByteFile *f);
/** @brief As tex_open_alpha_out, but a format goes into the first format directory. */
bool tex_open_word_out(TexEngine *E, TexWordFile *f);

/** @brief Opens the terminal: stdout, or nowhere when opt.quiet. */
void tex_open_terminal(TexEngine *E);
/** @brief interaction := opt.interaction, when the caller gave one. */
void tex_apply_option_interaction(TexEngine *E);
/** @brief Opens opt.format's .fmt file, when the caller named one. */
bool tex_open_option_fmt(TexEngine *E);
/** @brief Puts the command line (opt.first_line) into buffer[first..last). */
void tex_load_command_line(TexEngine *E);
/** @brief Makes TeX's own strings (tex_pool_strings), as reading TEX.POOL did. */
bool tex_load_pool_strings(TexEngine *E);
/** @brief Sets sys_time, sys_day, sys_month, sys_year from the clock (or opt.source_date_epoch). */
void tex_system_date_and_time(TexEngine *E);

/** @brief name_of_file[1..name_length] as a string. */
Str tex_current_file_name(const TexEngine *E);
/** @brief Sets name_of_file and name_length (truncated to file_name_size). */
void tex_set_current_file_name(TexEngine *E, StrView name);

// --- e-TeX (tex_etex.c) ---------------------------------------------------------------
void tex_print_str(TexEngine *E, const char *s);
void tex_print_esc_str(TexEngine *E, const char *s);
void tex_print_nl_str(TexEngine *E, const char *s);
void tex_print_err_str(TexEngine *E, const char *s);
/** @brief A pool string holding `s` (made once, then reused), for help lines written in C. */
int32_t tex_pool_string(TexEngine *E, const char *s);
/** @brief Sets TeX's help lines: `n` of them, top line first. */
void tex_set_help(TexEngine *E, int n, ...);
void tex_print_group(TexEngine *E, bool leaving);
void tex_group_trace(TexEngine *E, bool leaving);
void tex_show_save_groups(TexEngine *E);
void tex_print_if_line(TexEngine *E, int32_t l);
void tex_show_if_status(TexEngine *E);
void tex_show_if_list(TexEngine *E);
void tex_print_etex_last_item(TexEngine *E, int32_t chr);
void tex_return_owned_glue(TexEngine *E, int32_t q, int32_t level);
void tex_fetch_etex_item(TexEngine *E, int32_t m);
int32_t tex_fetch_penalties(TexEngine *E, int32_t m);
/** @brief Scans an e-TeX expression of type `l` (int_val..mu_val); glue results are the caller's. */
int32_t tex_scan_expr(TexEngine *E, int32_t l);
/** @brief \scantokens: reads a balanced text and starts reading it as a pseudo-file. */
void tex_pseudo_start(TexEngine *E);
/** @brief The slot of mark class `cls`'s mark of `kind` (made on first use). */
int32_t *tex_class_mark_slot(TexEngine *E, int32_t cls, int32_t kind);
int32_t tex_class_mark(TexEngine *E, int32_t cls, int32_t kind);
void tex_vsplit_marks_init(TexEngine *E);
void tex_vsplit_class_mark(TexEngine *E, int32_t p);
void tex_fire_up_marks_init(TexEngine *E);
void tex_page_class_mark(TexEngine *E, int32_t p);
void tex_fire_up_marks_done(TexEngine *E);
void tex_class_marks_cleanup(TexEngine *E);

// --- pdfTeX (tex_pdf.c) ---------------------------------------------------------------
/** @brief A token list shown as text (as \showtokens would print it). */
Str tex_tokens_to_string(TexEngine *E, int32_t list);
/** @brief scan_toks(false, expand), returning the list and leaving def_ref as it was. */
int32_t tex_scan_toks_list(TexEngine *E, bool expand);
/** @brief Scans a <general text> (expanded or not) and returns it as text. */
Str tex_scan_pdf_text(TexEngine *E, bool expand);
/** @brief Puts `s` back into the input as character tokens (as \jobname's result is). */
void tex_insert_string(TexEngine *E, StrView s);
bool tex_scan_kw(TexEngine *E, const char *kw);
/** @brief A file a pdfTeX primitive names, found as TeX finds \\input files (then in the font trees); "" if none. */
Str tex_find_input_file(TexEngine *E, StrView name);
void tex_scan_pdf_rule_spec(TexEngine *E, int32_t *w, int32_t *h, int32_t *d);
int32_t tex_pdf_new_obj(TexEngine *E, TexPdfObjectKind kind);
TexPdfObject *tex_pdf_obj(TexEngine *E, int32_t n);
/** @brief Appends a pdfTeX whatsit of subtype `sub` to the current list, with fresh data. */
int32_t tex_new_pdf_node(TexEngine *E, int32_t sub);
TexPdfNode *tex_pdf_node(TexEngine *E, int32_t p);
int32_t tex_primitive_twin(TexEngine *E, int32_t cs, bool make);
void tex_store_primitive(TexEngine *E, int32_t cs);
void tex_pdf_primitive_expand(TexEngine *E);
bool tex_pdf_if_primitive(TexEngine *E);
int32_t tex_font_char_code(TexEngine *E, int32_t code, int32_t fnt, int32_t chr);
void tex_set_font_char_code(TexEngine *E, int32_t code, int32_t fnt, int32_t chr, int32_t v);
void tex_print_pdf_convert(TexEngine *E, int32_t chr);
void tex_print_pdf_last_item(TexEngine *E, int32_t chr);
void tex_print_pdf_extension(TexEngine *E, int32_t chr);
void tex_pdf_random_init(TexEngine *E);
int32_t tex_pdf_uniform(TexEngine *E, int32_t n);
int32_t tex_pdf_normal(TexEngine *E);
double tex_pdf_clock(TexEngine *E);
void tex_fetch_pdf_item(TexEngine *E, int32_t m);
void tex_pdf_convert(TexEngine *E, int32_t c);
void tex_scan_pdf_action(TexEngine *E, TexPdfNode *d);
void tex_do_pdf_extension(TexEngine *E, int32_t chr);
void tex_pdf_scan_obj(TexEngine *E, bool immediate);
void tex_pdf_scan_xform(TexEngine *E, bool immediate);
void tex_pdf_scan_ximage(TexEngine *E, bool immediate);
bool tex_pdf_immediate_ok(TexEngine *E, int32_t chr);
void tex_pdf_immediate(TexEngine *E, int32_t chr);
void tex_display_pdf_whatsit(TexEngine *E, int32_t p);
int32_t tex_copy_pdf_whatsit(TexEngine *E, int32_t p, int32_t *words);
void tex_free_pdf_whatsit(TexEngine *E, int32_t p);
void tex_pdf_out_what_dvi(TexEngine *E, int32_t p);
int32_t tex_cur_page_height_dvi(TexEngine *E);
/** @brief \input{name}: the braced file name, spaces and all. */
void tex_scan_braced_file_name(TexEngine *E);
/** @brief Writes what pdfTeX's primitives set up in INITEX (\\pdfglyphtounicode, \\pdfmapline ...) into the format. */
void tex_pdf_dump_state(TexEngine *E);
/** @brief Reads it back; false if the format's data is not what mep-tex wrote. */
bool tex_pdf_undump_state(TexEngine *E);
/** @brief \jobname's text: the job name, in quotes if it has a space (as TeX Live gives it). */
void tex_print_quoted_job_name(TexEngine *E);
/** @brief Logs an \openout's file, as TeX Live's engines do (`\openout3 = `x.aux'.`). */
void tex_log_openout(TexEngine *E, int32_t j);

// --- The PDF writer (tex_pdf_out.c) -----------------------------------------------------
void tex_pdf_ship_out(TexEngine *E, int32_t p);
void tex_pdf_write_obj(TexEngine *E, int32_t n);
void tex_pdf_read_image_size(TexEngine *E, TexPdfObject *o);
void tex_pdf_write_image(TexEngine *E, int32_t n);
int32_t tex_pdf_font_resource_number(TexEngine *E, int32_t f);
int32_t tex_pdf_font_object(TexEngine *E, int32_t f);
int32_t tex_pdf_page_object(TexEngine *E, int32_t page);
Str tex_pool_to_string(TexEngine *E, int32_t s);
/** @brief The TexPdfFont (index into pdf_.fonts) that draws TeX font `f`, made on first use. */
int32_t tex_pdf_font_index(TexEngine *E, int32_t f);
double tex_pdf_char_width(TexEngine *E, int32_t pf, int32_t c);
void tex_pdf_out_char(TexEngine *E, TexPdfContent *c, int32_t f, int32_t ch, int32_t h, int32_t v);
void tex_pdf_out_rule(TexEngine *E, TexPdfContent *c, int32_t h, int32_t v, int32_t w, int32_t ht);
void tex_pdf_out_literal(TexEngine *E, TexPdfContent *c, StrView text, int32_t mode, int32_t h, int32_t v);
void tex_pdf_colorstack_emit(TexEngine *E, TexPdfContent *c, int32_t stack, int32_t h, int32_t v);
void tex_pdf_out_whatsit(TexEngine *E, TexPdfContent *c, int32_t p, int32_t h, int32_t v, int32_t this_box);
/** @brief A \special: dvipdfmx's pdf: commands (obj, put, code, literal, content, docinfo, docview). */
void tex_pdf_special(TexEngine *E, TexPdfContent *c, StrView special, int32_t h, int32_t v);
int32_t tex_pdf_special_name(TexEngine *E, StrView name);
/** @brief A special's text with each @name (outside strings) as a reference. */
Str tex_pdf_special_refs(TexEngine *E, StrView text);
/** @brief An action spec (as scan_pdf_action recorded it) as a PDF `/A` entry. */
Str tex_pdf_action(TexEngine *E, StrView a);
/** @brief hlist_out and vlist_out for PDF: the box's contents into `c`, at TeX's (h, v). */
void tex_pdf_hlist_out(TexEngine *E, TexPdfContent *c, int32_t this_box, int32_t *cur_h_, int32_t *cur_v_);
void tex_pdf_vlist_out(TexEngine *E, TexPdfContent *c, int32_t this_box, int32_t *cur_h_, int32_t *cur_v_);
void tex_pdf_write_link_part(TexEngine *E, TexPdfContent *c, size_t k, int32_t right);
Str tex_pdf_expand_at_shipout(TexEngine *E, int32_t toks);
int32_t tex_pdf_vf(TexEngine *E, int32_t fnt);
int32_t tex_pdf_vf_local_font(TexEngine *E, StrView name, int32_t size);
void tex_pdf_out_vf_char(TexEngine *E, TexPdfContent *c, int32_t vf, int32_t fnt, int32_t ch, int32_t h, int32_t v);
void tex_pdf_begin_file(TexEngine *E);
void tex_pdf_begin_obj(TexEngine *E, int32_t n);
void tex_pdf_write_object_text(TexEngine *E, int32_t n, StrView body);
void tex_pdf_write_stream(TexEngine *E, int32_t n, StrView dict, StrView data, bool compress);
bool tex_pdf_writing(TexEngine *E);
Str tex_pdf_resources(TexEngine *E, const TexPdfContent *c, StrView extra);
void tex_pdf_load_map_file(TexEngine *E, StrView spec);
void tex_pdf_map_line(TexEngine *E, StrView line_in);
const TexPdfMapEntry *tex_pdf_map_entry(TexEngine *E, StrView tfm);
void tex_pdf_write_font(TexEngine *E, TexPdfFont *pf);
Str tex_pdf_write_to_unicode(TexEngine *E, const TexPdfFont *pf, const StrList *names);
/** @brief A token parameter's (\pdfpageattr ...) text. */
Str tex_pdf_toks(TexEngine *E, int32_t loc);
/** @brief Whether this job made PDF pages (the end of the job writes the PDF, not the DVI file). */
bool tex_pdf_output_used(TexEngine *E);
int32_t tex_pdf_write_outlines(TexEngine *E);
void tex_pdf_finish_file(TexEngine *E);

// --- Microtypography (tex_microtype.c) ----------------------------------------------------
// character protrusion
bool tex_margin_skippable(TexEngine *E, int32_t p);
int32_t tex_margin_protrusion(TexEngine *E, int32_t p, int32_t side);
int32_t tex_margin_first_item(TexEngine *E, int32_t p, bool top);
int32_t tex_margin_last_item(TexEngine *E, int32_t l, int32_t r, bool top);
int32_t tex_margin_line_start(TexEngine *E, int32_t l, bool discard);
int32_t tex_line_protrusion(TexEngine *E, int32_t pass, int32_t brk);
int32_t tex_new_margin_kern(TexEngine *E, int32_t w, int32_t side);
int32_t tex_protrude_right(TexEngine *E, int32_t q, bool after);
int32_t tex_protrude_left(TexEngine *E, int32_t q);
int32_t tex_margin_kern_of_box(TexEngine *E, int32_t b, bool right);
// font expansion
int32_t tex_font_base_of(TexEngine *E, int32_t fnt);
int32_t tex_font_expansion_of(TexEngine *E, int32_t fnt);
int32_t tex_font_char_code_of_base(TexEngine *E, int32_t code, int32_t fnt, int32_t chr);
int32_t tex_char_expand_amount(TexEngine *E, int32_t fnt, int32_t chr, bool stretching);
int32_t tex_make_font_copy(TexEngine *E, int32_t base, int32_t e, int32_t ls, bool own_params);
int32_t tex_expanded_font(TexEngine *E, int32_t base, int32_t e);
int32_t tex_font_cs_text(TexEngine *E, int32_t u);
void tex_new_font_copy(TexEngine *E, bool letterspace, bool global);
int32_t tex_pdf_font_root(TexEngine *E, int32_t fnt);
int32_t tex_font_letterspace(TexEngine *E, int32_t fnt);
int32_t tex_char_stretch(TexEngine *E, int32_t fnt, int32_t chr);
int32_t tex_char_shrink(TexEngine *E, int32_t fnt, int32_t chr);
int32_t tex_expansion_shortfall(TexEngine *E, int32_t shortfall, int32_t fstretch, int32_t fshrink);
void tex_print_font_expansion(TexEngine *E, int32_t fnt);
void tex_expand_line(TexEngine *E, int32_t q, int32_t w);

#ifdef __cplusplus
}
#endif

#endif
