#ifndef MEP_BUILTIN_LUA_H
#define MEP_BUILTIN_LUA_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

// Built-in Lua chunks and the native editor's help text.
extern const char *kKeybindingsText;
extern const char *kDefaultMod1Bindings;
extern const char *kBuiltinViewer;
extern const char *kBuiltinEditHooks;
extern const char *kBuiltinIcons;
extern const char *kBuiltinQuickJump;
extern const char *kBuiltinTextTools;
extern const char *kBuiltinSidebarPopout;
extern const char *kBuiltinRightSidebarPanes;
extern const char *kBuiltinFileTree;
extern const char *kBuiltinFileExplorer;
extern const char *kBuiltinBuffers;
extern const char *kBuiltinGit;
extern const char *kBuiltinDirenv;
extern const char *kBuiltinTodo;
extern const char *kBuiltinLsp;
extern const char *kBuiltinLanguageUi;
extern const char *kBuiltinGoHelp;
extern const char *kBuiltinLanguageUiR;
extern const char *kBuiltinLanguageUiCommon;
extern const char *kBuiltinLanguageUiPython;
extern const char *kBuiltinLanguageUiLisp;
extern const char *kBuiltinLanguageUiBash;
extern const char *kBuiltinLanguageUiClojure;
extern const char *kBuiltinLanguageUiCrystal;
extern const char *kBuiltinLanguageUiC;
extern const char *const kBuiltinLanguageUiApl;
extern const char *const kBuiltinLanguageUiCobol;
extern const char *const kBuiltinLanguageUiCpp;
void builtin_language_ui_csharp(Str *out);
extern const char *const kBuiltinLanguageUiDocument;
extern const char *const kBuiltinLanguageUiFortran;
extern const char *const kBuiltinLanguageUiGo;
extern const char *const kBuiltinLanguageUiGuile;
extern const char *const kBuiltinLanguageUiJava;
extern const char *const kBuiltinLanguageUiJavascript;
extern const char *const kBuiltinLanguageUiJulia;
extern const char *const kBuiltinLanguageUiLua;
extern const char *const kBuiltinLanguageUiOcaml;
extern const char *const kBuiltinLanguageUiOctave;
extern const char *const kBuiltinLanguageUiPerl;
extern const char *const kBuiltinLanguageUiPhp;
extern const char *const kBuiltinLanguageUiRuby;
extern const char *const kBuiltinLanguageUiRust;
extern const char *const kBuiltinLanguageUiSql;
extern const char *const kBuiltinLanguageUiSwift;
extern const char *const kBuiltinLanguageUiTcl;
extern const char *const kBuiltinLanguageUiVb;
extern const char *kBuiltinCompletion;
extern const char *const kBuiltinSnippetsParts[2];
extern const char *kBuiltinSymbols;
extern const char *kBuiltinSheet;
extern const char *kBuiltinStructure;
extern const char *kBuiltinDocs;
extern const char *kBuiltinMenubarBindings;
extern const char *kBuiltinDap;
extern const char *kBuiltinDebugUi;
extern const char *kBuiltinSyntax;
extern const char *kBuiltinSpell;
extern const char *kBuiltinRun;
extern const char *kBuiltinFormat;
extern const char *kBuiltinTermSend;
extern const char *kBuiltinMarkdown;
extern const char *kBuiltinOrg;
extern const char *kBuiltinOrgLinks;
extern const char *kBuiltinOrgImages;
extern const char *kBuiltinOrgCapture;
extern const char *kBuiltinOrgAgenda;
extern const char *kBuiltinOrgClock;
extern const char *kBuiltinOrgBabel;
extern const char *kBuiltinOrgBabelRun;
extern const char *kBuiltinOrgInsertBlock;
extern const char *kBuiltinOrgPolyglot;
extern const char *kBuiltinOrgBabelSqlTex;
extern const char *kBuiltinOrgBabelMaxima;
extern const char *kBuiltinOrgBabelGap;
extern const char *kBuiltinTex;
extern const char *kBuiltinOrgLatex;
extern const char *kBuiltinPdfAnnot;
extern const char *kBuiltinOrgExport;
extern const char *kBuiltinOrgRoam;
extern const char *kBuiltinOrgDrill;
extern const char *const kBuiltinLearnParts[3];
extern const char *kBuiltinOrgBib;
extern const char *kBuiltinMathSnippets;
extern const char *kBuiltinOrgSnippets;
extern const char *kBuiltinMepmlSnippets;
extern const char *kBuiltinDatamungeSnippets;
extern const char *kBuiltinAnalysisSnippets;
extern const char *kBuiltinMathLint;
extern const char *kBuiltinA11y;
extern const char *kBuiltinMepml;
extern const char *kBuiltinOrgNotes;
extern const char *kBuiltinSnippetHelp;
extern const char *kBuiltinActivityBar;
extern const char *kBuiltinCopilot;
extern const char *kBuiltinAi;
extern const char *kBuiltinTabTerminal;
extern const char *kBuiltinRunButton;
extern const char *kBuiltinPaneZoom;
extern const char *kBuiltinPdfAi;
extern const char *kBuiltinAiTerminal;
extern const char *kBuiltinLeetcode;
extern const char *kBuiltinNotebook;
extern const char *kBuiltinRunners;
extern const char *kBuiltinLangTest;
extern const char *kBuiltinWhichKeyGroups;
extern const char *kBuiltinHelp;
extern const char *kBuiltinHelpKeymap;
extern const char *kBuiltinPickerSources;
extern const char *kAboutText;
extern const char *kBuiltinSettings;

#ifdef __cplusplus
}
#endif

#endif
