#ifndef MEP_PURE_C_EDITOR_SESSIONS_H
#define MEP_PURE_C_EDITOR_SESSIONS_H

// Pure-C replacement of src/editor_sessions.h for the .c files in
// src/pure_c/ (plans/PURE_C_SPRINT_PLAN.md S3): the session headers, all C
// already. What the C++ header defined itself:
//   - struct TerminalSession : EditorTerminalSession -> EditorTerminalSession
//     (editor_term.h): constructed with editor_term_session_init, freed with
//     editor_term_session_free, moved with editor_term_session_move;
//     LiveTitle() is editor_term_session_title().
//   - enum class SheetEditStart { AtStart, AtEnd, Replace } ->
//     EditorSheetEditStart (editor_sheet.h).
//   - kGanttLabelColW -> EDITOR_GANTT_LABEL_COL_W (editor_orgview.h).

#ifdef __cplusplus
#error "pure_c/editor_sessions.h is C only"
#endif

#include "editor_types.h"
#include "editor_music.h"
#include "editor_video.h"
#include "editor_inline_video.h"
#include "editor_youtube_state.h"
#include "editor_sheet.h"
#include "editor_pres.h"
#include "editor_office.h"
#include "editor_html.h"
#include "editor_notebook.h"
#include "editor_pdf.h"
#include "editor_orgview.h"
#include "editor_cad.h"

#include "cad_constraint.h"
#include "cad_doc.h"
#include "cad_drawing.h"
#include "cad_sketch.h"
#include "gui_embed.h"
#include "html_doc.h"
#include "image_doc.h"
#include "mov_container.h"
#include "mp4_player.h"
#include "notebook_doc.h"
#include "office_doc.h"
#include "pdf_doc.h"
#include "pres_doc.h"
#include "sheet_doc.h"
#include "sheet_view.h"
#include "editor_term.h"
#include "editor_image.h"
#include "view_scene.h"
#include "vterm.h"
#include "youtube_player.h"

// void ImageEditorSelectionBounds(const ImageEditorSelection &sel, int width, int height, int &out_x0, int &out_y0, int &out_x1, int &out_y1)  [src/editor_imgedit.cpp:96]
void ImageEditorSelectionBounds(const ImageEditorSelection *sel, int width, int height, int *out_x0, int *out_y0,
                                int *out_x1, int *out_y1);

#endif
