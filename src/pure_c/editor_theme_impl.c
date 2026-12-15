// Pure-C core: src/editor_theme.cpp translated (plans/PURE_C_SPRINT_PLAN.md S3,
// plans/pure_c_translation_brief.md).

#include "editor.h"

#include "editor_theme.h"

bool ed_apply_theme(EditorState *e, StrView name) { return editor_theme_apply(e, name); }

StrList ed_theme_names(EditorState *e) {
    (void)e;
    StrList names = STRLIST_INIT;
    array_reserve(&names, editor_theme_count());
    for (size_t i = 0; i < editor_theme_count(); i++) strlist_push_cstr(&names, editor_theme_at(i)->name);
    return names;
}

bool ed_resolve_highlight(EditorState *e, StrView name, ThemeColor *out) { return editor_theme_resolve(e, name, out); }

bool ed_theme_palette(EditorState *e, StrView name, Palette *out) {
    (void)e;
    const EditorPalette *palette = editor_theme_find(name);
    if (!palette) return false;
    *out = *palette;
    return true;
}
