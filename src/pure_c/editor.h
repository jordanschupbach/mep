#ifndef MEP_PURE_C_EDITOR_H
#define MEP_PURE_C_EDITOR_H

// Pure-C replacement of src/editor.h for the .c files in src/pure_c/
// (plans/PURE_C_SPRINT_PLAN.md S3). There is no `Editor` type: the C++
// class's data members are fields of EditorState (editor_core_fields.h,
// included inside the struct), their types are in
// editor_core_types.h, and each method is an `ed_*` function taking
// `EditorState *e` (editor_api.h). Member `foo_` -> `e->foo_`; a call
// `Bar(x)` -> `ed_bar(e, x)`.
//
// Lifetime: ed_init = editor_state_init(e); ed_core_fields_init(e); then
// Editor::Editor's body. ed_free = ~Editor's body; ed_core_fields_free(e);
// then ~EditorState's body (see editor_core_types.c).

#ifdef __cplusplus
#error "pure_c/editor.h is C only"
#endif

#include "editor_callbacks.h"
#include "editor_insert.h"
#include "editor_normal.h"
#include "editor_view.h"
#include "editor_rows.h"
#include "editor_complete.h"
#include "editor_picker.h"
#include "editor_state.h"
#include "editor_types.h"
#include "editor_sessions.h"
#include "editor_workspace.h"
#include "editor_mepml_runs.h"
#include "editor_mepml_present.h"

#include "cad_exchange.h"
#include "cad_step.h"
#include "mail_ui.h"
#include "spell.h"

#include <stddef.h>

#include "editor_api.h"

#endif
