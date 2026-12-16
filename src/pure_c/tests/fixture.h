#ifndef MEP_EDITOR_TEST_FIXTURE_H
#define MEP_EDITOR_TEST_FIXTURE_H
#include "pure_c/editor.h"
#include "editor_bridge.h"
#include "gfx/backend_native.h"
#include "base/fs.h"
#include <stdio.h>
#include <stdlib.h>

void test_setup(void);
int test_finish(void);
void expect(bool ok, const char *label);
void type_char(EditorState *ed, int codepoint);
void keys(EditorState *ed, const char *text);
void press(EditorState *ed, GfxKey key);
void ctrl(EditorState *ed, GfxKey key);
Str test_path(const char *name);
void filename(EditorState *ed, int buf, const char *name);
void set_lines(EditorState *ed, int buf, const char *const *lines);
bool lines_equal(EditorState *ed, int buf, const char *const *lines);
#define LINES(...) ((const char *const[]){__VA_ARGS__, NULL})
#endif
