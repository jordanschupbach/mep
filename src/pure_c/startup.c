#include "startup.h"
#include "builtin_lua.h"
#include "hover_highlight_lua.h"
#include "spell.h"
#include "symbol_picker.h"
#include "reference_manager.h"

bool ed_load_builtin_scripts(EditorState *e, LuaEnvState *lua, StrView dictionary) {
    bool ok = true;
    ok &= lua_env_do_string(lua, kDefaultMod1Bindings);
    ok &= lua_env_do_string(lua, kBuiltinEditHooks);
    ok &= lua_env_do_string(lua, kBuiltinViewer);
    ok &= lua_env_do_string(lua, kBuiltinIcons);
    ok &= lua_env_do_string(lua, kBuiltinSidebarPopout);
    ok &= lua_env_do_string(lua, kBuiltinRightSidebarPanes);
    ok &= lua_env_do_string(lua, kBuiltinPickerSources);
    ok &= lua_env_do_string(lua, kBuiltinSymbolPicker);
    ok &= lua_env_do_string(lua,
        "mep.command('MepInsertSymbol', mep.insert_symbol)\n"
        "mep.leader_map('is', 'Insert Unicode symbol', mep.insert_symbol)\n");
    ok &= lua_env_do_string(lua, kBuiltinTextTools);
    ok &= lua_env_do_string(lua, kBuiltinQuickJump);
    ok &= lua_env_do_string(lua, kBuiltinFileTree);
    ok &= lua_env_do_string(lua, kBuiltinFileExplorer);
    ok &= lua_env_do_string(lua, kBuiltinBuffers);
    ok &= lua_env_do_string(lua, kBuiltinGit);
    ok &= lua_env_do_string(lua, kBuiltinDirenv);
    ok &= lua_env_do_string(lua, kBuiltinTodo);
    ok &= lua_env_do_string(lua, kBuiltinHoverHighlight);
    ok &= lua_env_do_string(lua, kBuiltinLsp);
    ok &= lua_env_do_string(lua, kBuiltinLanguageUi);
    ok &= lua_env_do_string(lua, kBuiltinGoHelp);
    ok &= lua_env_do_string(lua, kBuiltinLanguageUiR);
    ok &= lua_env_do_string(lua, kBuiltinLanguageUiCommon);
    ok &= lua_env_do_string(lua, kBuiltinLanguageUiPython);
    ok &= lua_env_do_string(lua, kBuiltinLanguageUiLisp);
    ok &= lua_env_do_string(lua, kBuiltinLanguageUiC);
    ok &= lua_env_do_string(lua, kBuiltinLanguageUiCpp);
    ok &= lua_env_do_string(lua, kBuiltinLanguageUiBash);
    ok &= lua_env_do_string(lua, kBuiltinLanguageUiClojure);
    ok &= lua_env_do_string(lua, kBuiltinLanguageUiCrystal);
    {
        Str csharp_ui = {0};
        builtin_language_ui_csharp(&csharp_ui);
        ok &= lua_env_do_string(lua, str_cstr(&csharp_ui));
        str_free(&csharp_ui);
    }
    ok &= lua_env_do_string(lua, kBuiltinLanguageUiSql);
    ok &= lua_env_do_string(lua, kBuiltinLanguageUiLua);
    ok &= lua_env_do_string(lua, kBuiltinLanguageUiJulia);
    ok &= lua_env_do_string(lua, kBuiltinLanguageUiRuby);
    ok &= lua_env_do_string(lua, kBuiltinLanguageUiOcaml);
    ok &= lua_env_do_string(lua, kBuiltinLanguageUiJavascript);
    ok &= lua_env_do_string(lua, kBuiltinLanguageUiCobol);
    ok &= lua_env_do_string(lua, kBuiltinLanguageUiApl);
    ok &= lua_env_do_string(lua, kBuiltinLanguageUiFortran);
    ok &= lua_env_do_string(lua, kBuiltinLanguageUiJava);
    ok &= lua_env_do_string(lua, kBuiltinLanguageUiGo);
    ok &= lua_env_do_string(lua, kBuiltinLanguageUiVb);
    ok &= lua_env_do_string(lua, kBuiltinLanguageUiPhp);
    ok &= lua_env_do_string(lua, kBuiltinLanguageUiPerl);
    ok &= lua_env_do_string(lua, kBuiltinLanguageUiRust);
    ok &= lua_env_do_string(lua, kBuiltinLanguageUiSwift);
    ok &= lua_env_do_string(lua, kBuiltinLanguageUiOctave);
    ok &= lua_env_do_string(lua, kBuiltinLanguageUiTcl);
    ok &= lua_env_do_string(lua, kBuiltinLanguageUiGuile);
    ok &= lua_env_do_string(lua, kBuiltinCompletion);
    ok &= lua_env_do_string(lua, kBuiltinMenubarBindings);
    ok &= lua_env_do_string(lua, kBuiltinCopilot);
    {
        Str code = {0};
        for (size_t i = 0; i < sizeof kBuiltinSnippetsParts / sizeof *kBuiltinSnippetsParts; ++i)
            str_append_cstr(&code, kBuiltinSnippetsParts[i]);
        ok &= lua_env_do_string(lua, str_cstr(&code));
        str_free(&code);
    }
    ok &= lua_env_do_string(lua, kBuiltinSymbols);
    ok &= lua_env_do_string(lua, kBuiltinSheet);
    ok &= lua_env_do_string(lua, kBuiltinStructure);
    ok &= lua_env_do_string(lua, kBuiltinDocs);
    ok &= lua_env_do_string(lua, kBuiltinDap);
    ok &= lua_env_do_string(lua, kBuiltinDebugUi);
    ok &= lua_env_do_string(lua, kBuiltinSyntax);
    {
        Str good = {0}, wrong = {0};
        spell_default_personal_paths(&good, &wrong);
        ed_spell_load(e, dictionary, str_view(&good), str_view(&wrong));
        str_free(&good);
        str_free(&wrong);
    }
    ok &= lua_env_do_string(lua, kBuiltinSpell);
    ok &= lua_env_do_string(lua, kBuiltinRun);
    ok &= lua_env_do_string(lua, kBuiltinFormat);
    ok &= lua_env_do_string(lua, kBuiltinTermSend);
    ok &= lua_env_do_string(lua, kBuiltinMarkdown);
    ok &= lua_env_do_string(lua, kBuiltinTex);
    ok &= lua_env_do_string(lua, kBuiltinOrg);
    ok &= lua_env_do_string(lua, kBuiltinOrgLinks);
    ok &= lua_env_do_string(lua, kBuiltinOrgImages);
    ok &= lua_env_do_string(lua, kBuiltinOrgCapture);
    ok &= lua_env_do_string(lua, kBuiltinOrgAgenda);
    ok &= lua_env_do_string(lua, kBuiltinOrgClock);
    {
        Str code = str_from_cstr(kBuiltinOrgBabel);
        str_append_cstr(&code, kBuiltinOrgBabelRun);
        ok &= lua_env_do_string(lua, str_cstr(&code));
        str_free(&code);
    }
    ok &= lua_env_do_string(lua, kBuiltinOrgInsertBlock);
    ok &= lua_env_do_string(lua, kBuiltinOrgPolyglot);
    ok &= lua_env_do_string(lua, kBuiltinOrgLatex);
    ok &= lua_env_do_string(lua, kBuiltinOrgBabelSqlTex);
    ok &= lua_env_do_string(lua, kBuiltinOrgBabelMaxima);
    ok &= lua_env_do_string(lua, kBuiltinOrgBabelGap);
    ok &= lua_env_do_string(lua, kBuiltinPdfAnnot);
    ok &= lua_env_do_string(lua, kBuiltinOrgExport);
    ok &= lua_env_do_string(lua, kBuiltinOrgRoam);
    ok &= lua_env_do_string(lua, kBuiltinOrgDrill);
    {
        Str code = {0};
        for (size_t i = 0; i < sizeof kBuiltinLearnParts / sizeof *kBuiltinLearnParts; ++i)
            str_append_cstr(&code, kBuiltinLearnParts[i]);
        ok &= lua_env_do_string(lua, str_cstr(&code));
        str_free(&code);
    }
    ok &= lua_env_do_string(lua, kBuiltinOrgBib);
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
    ok &= lua_env_do_string(lua, kBuiltinMathSnippets);
    ok &= lua_env_do_string(lua, kBuiltinOrgSnippets);
    ok &= lua_env_do_string(lua, kBuiltinMathLint);
    ok &= lua_env_do_string(lua, kBuiltinOrgNotes);
    ok &= lua_env_do_string(lua, kBuiltinMepml);
    ok &= lua_env_do_string(lua, kBuiltinMepmlSnippets);
    ok &= lua_env_do_string(lua, kBuiltinAnalysisSnippets);
    ok &= lua_env_do_string(lua, kBuiltinDatamungeSnippets);
    ok &= lua_env_do_string(lua, kBuiltinA11y);
    ok &= lua_env_do_string(lua, kBuiltinSnippetHelp);
    ok &= lua_env_do_string(lua, kBuiltinActivityBar);
    ok &= lua_env_do_string(lua, kBuiltinAi);
    ok &= lua_env_do_string(lua, kBuiltinTabTerminal);
    ok &= lua_env_do_string(lua, kBuiltinRunButton);
    ok &= lua_env_do_string(lua, kBuiltinLanguageUiDocument);
    ok &= lua_env_do_string(lua, kBuiltinPaneZoom);
    ok &= lua_env_do_string(lua, kBuiltinPdfAi);
    ok &= lua_env_do_string(lua, kBuiltinAiTerminal);
    ok &= lua_env_do_string(lua, kBuiltinLeetcode);
    ok &= lua_env_do_string(lua, kBuiltinNotebook);
    ok &= lua_env_do_string(lua, kBuiltinRunners);
    ok &= lua_env_do_string(lua, kBuiltinLangTest);
    ok &= lua_env_do_string(lua, kBuiltinHelp);
    ok &= lua_env_do_string(lua, kBuiltinSettings);
    ok &= lua_env_do_string(lua, kBuiltinWhichKeyGroups);
    ok &= lua_env_do_string(lua, kBuiltinHelpKeymap);
    return ok;
}
