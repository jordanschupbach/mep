#ifndef MEP_EDITOR_THEME_H
#define MEP_EDITOR_THEME_H

#include "base/defaults.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ThemeColor {
    unsigned char r MEP_DEFAULT(0), g MEP_DEFAULT(0), b MEP_DEFAULT(0), a MEP_DEFAULT(255);
} ThemeColor;

typedef struct EditorPalette {
    const char *name;
    ThemeColor bg, fg, red, green, yellow, blue, purple, cyan, orange, border, accent;
} EditorPalette;

struct EditorState;
size_t editor_theme_count(void);
const EditorPalette *editor_theme_at(size_t index);
const EditorPalette *editor_theme_find(StrView name);
bool editor_theme_apply(struct EditorState *editor, StrView name);
bool editor_theme_resolve(const struct EditorState *editor, StrView name, ThemeColor *out);
void editor_theme_free(struct EditorState *editor);

#ifdef __cplusplus
}
#endif

#endif
