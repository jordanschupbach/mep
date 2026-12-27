// Exercise the C editor and its Lua bindings without a window.
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#include <unistd.h>
#endif
#include <stdlib.h>
#include "pure_c/startup.h"
#include "pure_c/ui_state.h"
#include "editor_bridge.h"
#include "gfx/backend_native.h"
#include "lua_env.h"
#include "test_workspace.h"
#include <stdio.h>

#define CHECK(expr)                                                                                                    \
    do {                                                                                                               \
        if (!(expr)) {                                                                                                 \
            fprintf(stderr, "failed at line %d: %s\n", __LINE__, #expr);                                               \
            failed = 1;                                                                                                \
            goto done;                                                                                                 \
        }                                                                                                              \
    } while (0)

int main(void) {
    int failed = 0;
    Str root = test_workspace(), html_path = path_join(str_view(&root), SV_LIT("test.html"));
    GfxBackends backends = gfx_native_backend_set_backends(gfx_native_backend_set_new());
    gfx_set_backends(&backends);
    EditorState *e = editor_new();
    LuaEnvState env;
    lua_env_init(&env, e);
    ed_set_lua_env(e, &env);
    lua_bind_register(env.L);
#ifndef _WIN32
    char path[] = "/tmp/mep-editor-XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    close(fd);
    ed_load_file(e, sv_from_cstr(path), true);
    CHECK(ed_buffer_workspace_id(e, ed_current_buffer_id(e)) == ed_active_workspace(e)->id);
#endif
    CHECK(lua_env_do_string(&env, "assert(mep.format_crystal('x=1')=='x = 1\\n')"));
    CHECK(lua_env_do_string(&env, "local s,msg,line=mep.format_crystal('x = []'); "
                                  "assert(s==nil and msg:find('empty arrays') and line==1)"));
    CHECK(lua_env_do_string(&env, "assert(mep.format_rust('fn main(){let x=1;}',100,{indent=2,path='x.txt'})"
                                  "=='fn main() {\\n  let x = 1;\\n}\\n')"));
    CHECK(lua_env_do_string(&env, "local s,msg,line=mep.format_rust('fn main() {\\nlet x = (;\\n}\\n'); "
                                  "assert(s==nil and msg:find('mismatched closing delimiter') and line==2)"));
    CHECK(lua_env_do_string(&env, "assert(mep.format_csharp('class C{\\nint x=1;\\n}\\n',80,{indent=2})"
                                  "=='class C\\n{\\n  int x = 1;\\n}\\n')"));
    CHECK(lua_env_do_string(&env, "assert(mep.format_bash('if true;then\\necho   ok\\nfi',80,{indent=2})"
                                  "=='if true; then\\n  echo ok\\nfi\\n')"));
    CHECK(lua_env_do_string(&env, "local s,msg,line=mep.format_bash('echo ok\\n)'); "
                                  "assert(not s and #msg>0 and line==2)"));
    CHECK(lua_env_do_string(&env, "assert(mep.format_scheme('(myform x\\ny)',80,{indent={myform=1}})"
                                  "=='(myform x\\n  y)\\n')"));
    CHECK(lua_env_do_string(&env, "local s,msg,line=mep.format_scheme('(f)\\n(b'); "
                                  "assert(not s and msg:find('unclosed paren') and line==2)"));
    CHECK(lua_env_do_string(&env, "assert(mep.format_sql('select a,b from t;')=='SELECT a, b\\nFROM t;')"));
    CHECK(lua_env_do_string(&env, "assert(mep.format_sql('select a;',80,{keyword_case='preserve'})=='select a;')"));
    CHECK(lua_env_do_string(&env, "local s,msg,line=mep.format_sql('select 1;\\nselect from;'); "
                                  "assert(not s and msg:find('syntax error') and line==2)"));
    CHECK(lua_env_do_string(&env, "assert(mep.format_haskell('main=do\\n    print   1\\n')"
                                  "=='main = do\\n  print 1\\n')"));
    CHECK(lua_env_do_string(&env, "local s,msg,line=mep.format_haskell('main = do\\n  print (\\n'); "
                                  "assert(not s and #msg>0 and line==1)"));
    CHECK(ed_load_builtin_scripts(e, &env, SV_LIT("assets/spell/en_US.words")));
    CHECK(lua_env_do_string(&env, "assert(mep.format_languages.hs.builtin=='format_haskell')"));
    int ns = ed_create_namespace(e, SV_LIT("owned-decorations"));
    Decoration mark;
    editor_decoration_init(&mark);
    mark.hl_group = str_from_cstr("SpellBad");
    mark.underline = true;
    mark.col_end = 1;
    editor_decoration_add(e, ns, &mark);
    editor_decoration_add_to_buffer(e, ed_current_buffer_id(e), ns, &mark);
    const DecorationList *marks = editor_decorations_find(editor_current_buffer_decorations(e), ns);
    CHECK(marks && marks->len == 2);
    CHECK(marks->items[0].hl_group.ptr != mark.hl_group.ptr);
    CHECK(marks->items[1].hl_group.ptr != mark.hl_group.ptr);
    editor_decoration_free(&mark);
    CHECK(sv_eq_cstr(str_view(&marks->items[0].hl_group), "SpellBad"));
    CHECK(sv_eq_cstr(str_view(&marks->items[1].hl_group), "SpellBad"));
    ed_clear_namespace(e, ns);
    CHECK(lua_env_do_string(&env,
                            "assert(mep.line_count()==1); mep.set_line(1,'hello'); assert(mep.get_line(1)=='hello')"));
    ed_run_normal_keys(e, SV_LIT("A world\033"));
    CHECK(lua_env_do_string(&env, "assert(mep.get_line(1)=='hello world')"));
#ifndef _WIN32
    CHECK(ed_save_file(e, sv_from_cstr(path), true));
#endif
    ed_run_normal_keys(e, SV_LIT("u"));
    CHECK(lua_env_do_string(&env, "assert(mep.get_line(1)=='hello')"));
#ifndef _WIN32
    ed_reload_current_buffer(e, true);
    CHECK(lua_env_do_string(&env, "assert(mep.get_line(1)=='hello world')"));
#endif
    int pane = ed_active_pane_id(e);
    ed_split_pane_right(e, SV_LIT(""));
    CHECK(ed_active_pane_id(e) != pane);
    CHECK(ed_html_toggle_view(e) == -1);
    const char html[] = "<title>Local page</title><p>hello</p>\n";
    test_write_file(root, "test.html", html);
    ed_load_file(e, str_view(&html_path), false);
    int page = ed_current_buffer_id(e);
    CHECK(ed_is_html_buffer(e, page) && e->mode_ == EDITOR_MODE_HTML);
    CHECK(lua_env_do_string(
        &env, "assert(mep.html_title() == 'Local page' and mep.html_current_origin():match('test%.html$'))"));
    CHECK(ed_html_toggle_view(e) == 0 && !ed_is_html_buffer(e, page));
    CHECK(lua_env_do_string(&env, "assert(mep.get_line(1):find('hello') and mep.html_view_toggle())"));
    CHECK(ed_current_buffer_id(e) == page && ed_is_html_buffer(e, page));
    CHECK(!ed_save_file(e, str_view(&html_path), true));
    ed_load_file(e, str_view(&html_path), true);
    CHECK(ed_current_buffer_id(e) == page && !ed_is_html_buffer(e, page));
    CHECK(lua_env_do_string(&env, "assert(mep.get_line(1):find('hello')); mep.set_line(1,'<title>Draft</title>')"));
    CHECK(ed_html_toggle_view(e) == 1);
    CHECK(lua_env_do_string(&env, "assert(mep.html_title() == 'Draft')"));
    CHECK(ed_html_toggle_view(e) == 0);
    CHECK(lua_env_do_string(&env, "assert(mep.get_line(1) == '<title>Draft</title>')"));
    CHECK(ed_html_toggle_view(e) == 1);
    ed_buffer_delete_by_id(e, page, true);
    CHECK(!ed_is_html_buffer(e, page));
done:
    str_free(&html_path);
    test_workspace_free(&root);
    ed_set_lua_env(e, NULL);
    lua_env_free(&env);
    editor_free(e);
#ifndef _WIN32
    if (fd >= 0) remove(path);
#endif
    return failed;
}
