#ifndef MEP_EDITOR_THEME_H
#define MEP_EDITOR_THEME_H

#include "base/str.h"

typedef struct ThemeColor {
    unsigned char r /* default: 0 */, g /* default: 0 */, b /* default: 0 */, a /* default: 255 */;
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

#endif
