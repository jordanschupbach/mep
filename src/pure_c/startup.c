#include "startup.h"
#include "builtin_lua.h"
#include "hover_highlight_lua.h"
#include "spell.h"
#include "symbol_picker.h"
#include "reference_manager.h"

#include "base/array.h"
#include "base/mem.h"
#include "base/thread.h"

#include "lauxlib.h"
#include "lua.h"

#include <string.h>

// --- Compiling ahead --------------------------------------------------------------------
//
// Parsing two megabytes of Lua is a noticeable part of starting up, and none of
// it needs the editor: threads compile the scripts to bytecode while the main
// one opens the window. Each script is claimed by whoever gets to it first, so
// the main thread never waits for one that is not already being compiled.

static const char *const *const scripts[] = {
    &kDefaultMod1Bindings, &kBuiltinEditHooks, &kBuiltinViewer, &kBuiltinIcons, &kBuiltinSidebarPopout,
    &kBuiltinRightSidebarPanes, &kBuiltinPickerSources, &kBuiltinTextTools, &kBuiltinQuickJump,
    &kBuiltinFileTree, &kBuiltinFileExplorer, &kBuiltinBuffers, &kBuiltinGit, &kBuiltinDirenv, &kBuiltinTodo,
    &kBuiltinLsp, &kBuiltinLanguageUi, &kBuiltinGoHelp, &kBuiltinLanguageUiR,
    &kBuiltinLanguageUiCommon, &kBuiltinLanguageUiPython, &kBuiltinLanguageUiLisp, &kBuiltinLanguageUiC,
    &kBuiltinLanguageUiCpp, &kBuiltinLanguageUiBash, &kBuiltinLanguageUiClojure, &kBuiltinLanguageUiCrystal,
    &kBuiltinLanguageUiSql, &kBuiltinLanguageUiLua, &kBuiltinLanguageUiJulia, &kBuiltinLanguageUiRuby,
    &kBuiltinLanguageUiOcaml, &kBuiltinLanguageUiJavascript, &kBuiltinLanguageUiCobol, &kBuiltinLanguageUiApl,
    &kBuiltinLanguageUiFortran, &kBuiltinLanguageUiJava, &kBuiltinLanguageUiGo, &kBuiltinLanguageUiVb,
    &kBuiltinLanguageUiPhp, &kBuiltinLanguageUiPerl, &kBuiltinLanguageUiRust, &kBuiltinLanguageUiSwift,
    &kBuiltinLanguageUiOctave, &kBuiltinLanguageUiTcl, &kBuiltinLanguageUiGuile, &kBuiltinCompletion,
    &kBuiltinMenubarBindings, &kBuiltinCopilot, &kBuiltinSymbols, &kBuiltinSheet, &kBuiltinStructure, &kBuiltinDocs,
    &kBuiltinDap, &kBuiltinDebugUi, &kBuiltinSyntax, &kBuiltinSpell, &kBuiltinRun, &kBuiltinFormat, &kBuiltinTermSend,
    &kBuiltinMarkdown, &kBuiltinTex, &kBuiltinOrg, &kBuiltinOrgLinks, &kBuiltinOrgImages, &kBuiltinOrgCapture,
    &kBuiltinOrgAgenda, &kBuiltinOrgClock, &kBuiltinOrgInsertBlock, &kBuiltinOrgPolyglot, &kBuiltinOrgLatex,
    &kBuiltinOrgBabelSqlTex, &kBuiltinOrgBabelMaxima, &kBuiltinOrgBabelGap, &kBuiltinPdfAnnot, &kBuiltinOrgExport,
    &kBuiltinOrgRoam, &kBuiltinOrgDrill, &kBuiltinOrgBib, &kBuiltinMathSnippets,
    &kBuiltinOrgSnippets, &kBuiltinMathLint, &kBuiltinOrgNotes, &kBuiltinMepml, &kBuiltinMepmlSnippets,
    &kBuiltinAnalysisSnippets, &kBuiltinDatamungeSnippets, &kBuiltinA11y, &kBuiltinSnippetHelp, &kBuiltinActivityBar,
    &kBuiltinAi, &kBuiltinTabTerminal, &kBuiltinRunButton, &kBuiltinLanguageUiDocument, &kBuiltinPaneZoom,
    &kBuiltinPdfAi, &kBuiltinAiTerminal, &kBuiltinLeetcode, &kBuiltinNotebook, &kBuiltinRunners, &kBuiltinLangTest,
    &kBuiltinHelp, &kBuiltinSettings, &kBuiltinWhichKeyGroups, &kBuiltinHelpKeymap,
};
enum { SCRIPT_COUNT = sizeof scripts / sizeof *scripts, SCRIPT_THREADS = 3 };

typedef struct Bytecode {
    char *items;
    size_t len, cap;
} Bytecode;

enum { SCRIPT_UNCLAIMED, SCRIPT_CLAIMED, SCRIPT_READY };
static AtomicInt script_state[SCRIPT_COUNT];
static Bytecode script_code[SCRIPT_COUNT];
static Thread script_threads[SCRIPT_THREADS];
static int script_thread_count;
static Mutex script_mutex;
static Cond script_ready;

static bool claim_script(size_t i) {
    int64_t expected = SCRIPT_UNCLAIMED;
    return atomic_int_cas(&script_state[i], &expected, SCRIPT_CLAIMED);
}

static int append_bytecode(lua_State *L, const void *data, size_t size, void *context) {
    (void)L;
    Bytecode *code = context;
    if (!size) return 0;
    if (code->cap - code->len < size) array_reserve(code, (code->len + size) * 2);
    memcpy(code->items + code->len, data, size);
    code->len += size;
    return 0;
}

static void compile_scripts(void *context) {
    (void)context;
    lua_State *L = luaL_newstate();
    for (size_t i = 0; i < SCRIPT_COUNT; ++i) {
        if (!claim_script(i)) continue;
        // (One that does not compile is left empty: running it from source
        // reports the error.) Line information stays, for messages.
        if (L && luaL_loadstring(L, *scripts[i]) == LUA_OK) lua_dump(L, append_bytecode, &script_code[i], 0);
        if (L) lua_settop(L, 0);
        mutex_lock(&script_mutex);
        atomic_int_store(&script_state[i], SCRIPT_READY);
        cond_broadcast(&script_ready);
        mutex_unlock(&script_mutex);
    }
    if (L) lua_close(L);
}

void ed_compile_builtin_scripts_async(void) {
#if !defined(__EMSCRIPTEN__)
    if (script_thread_count) return;
    mutex_init(&script_mutex);
    cond_init(&script_ready);
    while (script_thread_count < SCRIPT_THREADS &&
           thread_start(&script_threads[script_thread_count], compile_scripts, NULL))
        ++script_thread_count;
#endif
}

static bool run_script(LuaEnvState *lua, const char *const *script) {
    size_t i = 0;
    while (i < SCRIPT_COUNT && scripts[i] != script) ++i;
    if (!script_thread_count || i == SCRIPT_COUNT || claim_script(i)) return lua_env_do_string(lua, *script);
    mutex_lock(&script_mutex);
    while (atomic_int_load(&script_state[i]) != SCRIPT_READY) cond_wait(&script_ready, &script_mutex);
    mutex_unlock(&script_mutex);
    Bytecode *code = &script_code[i];
    const bool ok = code->len ? lua_env_do_bytecode(lua, code->items, code->len) : lua_env_do_string(lua, *script);
    array_free(code);
    return ok;
}

static void finish_compiling(void) {
    for (int i = 0; i < script_thread_count; ++i) thread_join(&script_threads[i]);
    if (script_thread_count) {
        mutex_destroy(&script_mutex);
        cond_destroy(&script_ready);
    }
    script_thread_count = 0;
}

bool ed_load_builtin_scripts(EditorState *e, LuaEnvState *lua, StrView dictionary) {
    bool ok = true;
    ok &= run_script(lua, &kDefaultMod1Bindings);
    ok &= run_script(lua, &kBuiltinEditHooks);
    ok &= run_script(lua, &kBuiltinViewer);
    ok &= run_script(lua, &kBuiltinIcons);
    ok &= run_script(lua, &kBuiltinSidebarPopout);
    ok &= run_script(lua, &kBuiltinRightSidebarPanes);
    ok &= run_script(lua, &kBuiltinPickerSources);
    ok &= lua_env_do_string(lua, kBuiltinSymbolPicker);
    ok &= lua_env_do_string(lua,
        "mep.command('MepInsertSymbol', mep.insert_symbol)\n"
        "mep.leader_map('is', 'Insert Unicode symbol', mep.insert_symbol)\n");
    ok &= run_script(lua, &kBuiltinTextTools);
    ok &= run_script(lua, &kBuiltinQuickJump);
    ok &= run_script(lua, &kBuiltinFileTree);
    ok &= run_script(lua, &kBuiltinFileExplorer);
    ok &= run_script(lua, &kBuiltinBuffers);
    ok &= run_script(lua, &kBuiltinGit);
    ok &= run_script(lua, &kBuiltinDirenv);
    ok &= run_script(lua, &kBuiltinTodo);
    ok &= lua_env_do_string(lua, kBuiltinHoverHighlight);
    ok &= run_script(lua, &kBuiltinLsp);
    ok &= run_script(lua, &kBuiltinLanguageUi);
    ok &= run_script(lua, &kBuiltinGoHelp);
    ok &= run_script(lua, &kBuiltinLanguageUiR);
    ok &= run_script(lua, &kBuiltinLanguageUiCommon);
    ok &= run_script(lua, &kBuiltinLanguageUiPython);
    ok &= run_script(lua, &kBuiltinLanguageUiLisp);
    ok &= run_script(lua, &kBuiltinLanguageUiC);
    ok &= run_script(lua, &kBuiltinLanguageUiCpp);
    ok &= run_script(lua, &kBuiltinLanguageUiBash);
    ok &= run_script(lua, &kBuiltinLanguageUiClojure);
    ok &= run_script(lua, &kBuiltinLanguageUiCrystal);
    {
        Str csharp_ui = {0};
        builtin_language_ui_csharp(&csharp_ui);
        ok &= lua_env_do_string(lua, str_cstr(&csharp_ui));
        str_free(&csharp_ui);
    }
    ok &= run_script(lua, &kBuiltinLanguageUiSql);
    ok &= run_script(lua, &kBuiltinLanguageUiLua);
    ok &= run_script(lua, &kBuiltinLanguageUiJulia);
    ok &= run_script(lua, &kBuiltinLanguageUiRuby);
    ok &= run_script(lua, &kBuiltinLanguageUiOcaml);
    ok &= run_script(lua, &kBuiltinLanguageUiJavascript);
    ok &= run_script(lua, &kBuiltinLanguageUiCobol);
    ok &= run_script(lua, &kBuiltinLanguageUiApl);
    ok &= run_script(lua, &kBuiltinLanguageUiFortran);
    ok &= run_script(lua, &kBuiltinLanguageUiJava);
    ok &= run_script(lua, &kBuiltinLanguageUiGo);
    ok &= run_script(lua, &kBuiltinLanguageUiVb);
    ok &= run_script(lua, &kBuiltinLanguageUiPhp);
    ok &= run_script(lua, &kBuiltinLanguageUiPerl);
    ok &= run_script(lua, &kBuiltinLanguageUiRust);
    ok &= run_script(lua, &kBuiltinLanguageUiSwift);
    ok &= run_script(lua, &kBuiltinLanguageUiOctave);
    ok &= run_script(lua, &kBuiltinLanguageUiTcl);
    ok &= run_script(lua, &kBuiltinLanguageUiGuile);
    ok &= run_script(lua, &kBuiltinCompletion);
    ok &= run_script(lua, &kBuiltinMenubarBindings);
    ok &= run_script(lua, &kBuiltinCopilot);
    {
        Str code = {0};
        for (size_t i = 0; i < sizeof kBuiltinSnippetsParts / sizeof *kBuiltinSnippetsParts; ++i)
            str_append_cstr(&code, kBuiltinSnippetsParts[i]);
        ok &= lua_env_do_string(lua, str_cstr(&code));
        str_free(&code);
    }
    ok &= run_script(lua, &kBuiltinSymbols);
    ok &= run_script(lua, &kBuiltinSheet);
    ok &= run_script(lua, &kBuiltinStructure);
    ok &= run_script(lua, &kBuiltinDocs);
    ok &= run_script(lua, &kBuiltinDap);
    ok &= run_script(lua, &kBuiltinDebugUi);
    ok &= run_script(lua, &kBuiltinSyntax);
    {
        Str good = {0}, wrong = {0};
        spell_default_personal_paths(&good, &wrong);
        ed_spell_load(e, dictionary, str_view(&good), str_view(&wrong));
        str_free(&good);
        str_free(&wrong);
    }
    ok &= run_script(lua, &kBuiltinSpell);
    ok &= run_script(lua, &kBuiltinRun);
    ok &= run_script(lua, &kBuiltinFormat);
    ok &= run_script(lua, &kBuiltinTermSend);
    ok &= run_script(lua, &kBuiltinMarkdown);
    ok &= run_script(lua, &kBuiltinTex);
    ok &= run_script(lua, &kBuiltinOrg);
    ok &= run_script(lua, &kBuiltinOrgLinks);
    ok &= run_script(lua, &kBuiltinOrgImages);
    ok &= run_script(lua, &kBuiltinOrgCapture);
    ok &= run_script(lua, &kBuiltinOrgAgenda);
    ok &= run_script(lua, &kBuiltinOrgClock);
    {
        Str code = str_from_cstr(kBuiltinOrgBabel);
        str_append_cstr(&code, kBuiltinOrgBabelRun);
        ok &= lua_env_do_string(lua, str_cstr(&code));
        str_free(&code);
    }
    ok &= run_script(lua, &kBuiltinOrgInsertBlock);
    ok &= run_script(lua, &kBuiltinOrgPolyglot);
    ok &= run_script(lua, &kBuiltinOrgLatex);
    ok &= run_script(lua, &kBuiltinOrgBabelSqlTex);
    ok &= run_script(lua, &kBuiltinOrgBabelMaxima);
    ok &= run_script(lua, &kBuiltinOrgBabelGap);
    ok &= run_script(lua, &kBuiltinPdfAnnot);
    ok &= run_script(lua, &kBuiltinOrgExport);
    ok &= run_script(lua, &kBuiltinOrgRoam);
    ok &= run_script(lua, &kBuiltinOrgDrill);
    {
        Str code = {0};
        for (size_t i = 0; i < sizeof kBuiltinLearnParts / sizeof *kBuiltinLearnParts; ++i)
            str_append_cstr(&code, kBuiltinLearnParts[i]);
        ok &= lua_env_do_string(lua, str_cstr(&code));
        str_free(&code);
    }
    ok &= run_script(lua, &kBuiltinOrgBib);
    ok &= lua_env_do_string(lua, kBuiltinReferenceManager);
    ok &= lua_env_do_string(lua,
        "mep.command('MepRefManager', mep.references.open)\n"
        "mep.command('MepRefInsert', mep.references.insert)\n"
        "mep.command('MepRefCollectionAdd', mep.references.collection_add)\n"
        "mep.command('MepRefCollectionRename', mep.references.collection_rename)\n"
        "mep.command('MepRefCollectionRemove', mep.references.collection_remove)\n"
        "mep.command('MepRefSubscribe', mep.references.subscribe)\n"
        "mep.command('MepRefUnsubscribe', mep.references.unsubscribe)\n"
        "mep.command('MepRefAddFile', mep.references.add_file)\n"
        "mep.command('MepRefEdit', mep.references.edit)\n"
        "mep.command('MepRefRefresh', mep.references.refresh)\n"
        "mep.command('MepRefCollections', mep.references.collections)\n"
        "mep.leader_map('rm', 'Open reference manager', mep.references.open)\n"
        "mep.leader_map('ri', 'Insert citation', mep.references.insert)\n");
    ok &= run_script(lua, &kBuiltinMathSnippets);
    ok &= run_script(lua, &kBuiltinOrgSnippets);
    ok &= run_script(lua, &kBuiltinMathLint);
    ok &= run_script(lua, &kBuiltinOrgNotes);
    ok &= run_script(lua, &kBuiltinMepml);
    ok &= run_script(lua, &kBuiltinMepmlSnippets);
    ok &= run_script(lua, &kBuiltinAnalysisSnippets);
    ok &= run_script(lua, &kBuiltinDatamungeSnippets);
    ok &= run_script(lua, &kBuiltinA11y);
    ok &= run_script(lua, &kBuiltinSnippetHelp);
    ok &= run_script(lua, &kBuiltinActivityBar);
    ok &= run_script(lua, &kBuiltinAi);
    ok &= run_script(lua, &kBuiltinTabTerminal);
    ok &= run_script(lua, &kBuiltinRunButton);
    ok &= run_script(lua, &kBuiltinLanguageUiDocument);
    ok &= run_script(lua, &kBuiltinPaneZoom);
    ok &= run_script(lua, &kBuiltinPdfAi);
    ok &= run_script(lua, &kBuiltinAiTerminal);
    ok &= run_script(lua, &kBuiltinLeetcode);
    ok &= run_script(lua, &kBuiltinNotebook);
    ok &= run_script(lua, &kBuiltinRunners);
    ok &= run_script(lua, &kBuiltinLangTest);
    ok &= run_script(lua, &kBuiltinHelp);
    ok &= run_script(lua, &kBuiltinSettings);
    ok &= run_script(lua, &kBuiltinWhichKeyGroups);
    ok &= run_script(lua, &kBuiltinHelpKeymap);
    finish_compiling();
    return ok;
}
