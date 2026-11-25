#ifndef MEP_OBJC_LSP_H
#define MEP_OBJC_LSP_H

// The analysis half of mep's own Objective-C language server (the wire half
// is objc_lsp_server.cpp, the `mep-objc-lsp` binary; the `objc_ls` entry in
// main.cpp's kBuiltinLsp spawns it for .m and .mm files and Objective-C .h
// headers -- m_dialect.h decides which .m/.h are Objective-C). Everything
// here is a function of the document text plus the workspace index, so the
// whole server is testable without a client (objc_lsp_test.cpp). Positions
// are 0-based lines and 0-based byte columns (`positionEncoding: "utf-8"`).
//
//   diagnostics   syntax errors (tree-sitter-objc ERROR/MISSING nodes), and
//                 `clang -fsyntax-only` on a document when MEP_OBJC_LINT=1 and
//                 clang is on PATH (off by default: it needs the project's
//                 include paths and GNUstep's flags to say anything true);
//   declarations  classes (@interface, superclass, protocols), categories and
//                 class extensions, protocols, methods (instance and class,
//                 keyword selectors with their parameter types and names),
//                 properties (class properties too), instance variables, C
//                 functions, structs, enums (NS_ENUM / NS_OPTIONS too) and
//                 their constants, typedefs, macros and globals, with their
//                 doc comments (`///` lines or a `/** */` block right above;
//                 @param/@return/@throws/@see tags, @code blocks), read by a
//                 token walk from the document, the headers it #imports, the
//                 workspace's .h/.m/.mm files and MEP_OBJC_PATH
//                 (colon-separated directories or files) -- fast enough for a
//                 generated 37k-line binding (DM.h) and its 36k-line .m;
//   types         receivers are typed from declarations: locals, parameters,
//                 instance variables, properties, `self`/`super`, casts,
//                 literals (@"", @[], @{}, @()), message results (instancetype
//                 and alloc/init/new keep the receiver's class); a class name
//                 as receiver means its class methods; members include the
//                 superclass chain, categories and adopted protocols, and a
//                 small built-in Foundation vocabulary (NSObject, NSString,
//                 NSArray, NSDictionary, NSNumber, ...);
//   features      completion (after `[receiver ` its methods -- class or
//                 instance by the receiver -- and after a keyword argument the
//                 selector's next keyword; properties after `.`; else locals,
//                 declarations, keywords and Foundation names), hover,
//                 signature help (the keyword selector, its current part
//                 highlighted; C function calls), definition (across files;
//                 a method's declaration and its implementation, either way),
//                 references/rename (document-wide; locals within their
//                 scope), outline, folding, and formatting through
//                 clang-format when it is on PATH.

#include <memory>
#include <string>
#include <vector>

struct ObjcLspRange {
    int line = 0, col = 0, end_line = 0, end_col = 0;
};

class ObjcLspDocument;

/** @brief Parses and analyses a document (`path` its file, "" if none); every query below runs on the result. */
std::shared_ptr<const ObjcLspDocument> ObjcLspAnalyze(const std::vector<std::string> &lines,
                                                      const std::string &path = "");

// --- The workspace index --------------------------------------------------------------

/**
 * @brief Indexes the Objective-C files (.h .m .mm; a .m that reads as Octave is skipped, m_dialect.h)
 * under `roots` (recursively; build/, node_modules/, hidden and symlinked directories skipped) and
 * every entry of MEP_OBJC_PATH (a directory, scanned the same way, or a file). Replaces the previous
 * index. An analysed document shadows its own file's entry.
 */
void ObjcLspSetWorkspace(const std::vector<std::string> &roots);
/** @brief Adds (or re-reads) one file in the index, e.g. after it was saved. */
void ObjcLspIndexFile(const std::string &path);
/** @brief The number of declarations in the index (tests, diagnostics). */
size_t ObjcLspIndexSize();

/**
 * @brief Markdown documentation of NAME: a class, protocol, function, enum constant, typedef or macro
 * (`DMDataFrame`, `NSLog`), a member as `Class.member` or `-[Class selector]` / `+[Class selector]`
 * (`DMDataFrame.nrows`, `DMDataFrame initWithValues:names:`), or a bare selector (`addNumericColumn:values:`).
 * Each hit with its signature and doc comment; a class or protocol also lists its members. "" when
 * none. `doc` (may be null) is searched before the index.
 */
std::string ObjcLspDocFor(const std::string &name, const ObjcLspDocument *doc);

struct ObjcLspOutlineRow {
    std::string kind;       // class category protocol method property ivar function struct enum
                            // constant typedef macro variable
    std::string name;       // a method's selector
    std::string qualified;  // -[Class sel] / +[Class sel], Class.property, the name otherwise
    std::string signature;  // the declaration, whitespace collapsed
    std::string summary;    // the doc comment's first sentence
    int line = 0;           // 0-based
    int depth = 0;
};

/** @brief The document's declarations in order, for the UI mode's Members panel (`--outline FILE`). */
std::vector<ObjcLspOutlineRow> ObjcLspOutline(const ObjcLspDocument &doc);

// --- Diagnostics ------------------------------------------------------------------

enum class ObjcLspSeverity { Error = 1, Warning = 2, Information = 3, Hint = 4 };

struct ObjcLspDiagnostic {
    ObjcLspRange range;
    ObjcLspSeverity severity = ObjcLspSeverity::Error;
    std::string code;  // stable id: syntax-error, missing, clang
    std::string message;
    bool unnecessary = false;  // LSP DiagnosticTag.Unnecessary
    bool deprecated = false;   // LSP DiagnosticTag.Deprecated
};

std::vector<ObjcLspDiagnostic> ObjcLspDiagnostics(const ObjcLspDocument &doc);
/**
 * @brief clang's syntax check (`clang -fsyntax-only`) of the text, when MEP_OBJC_LINT=1 and clang is found
 * (MEP_OBJC_CLANG, else `clang` on PATH). The flags: gnustep-config's --objc-flags when it is on PATH
 * (else the GNUstep 2.0 runtime's), -I for the file's directory and each MEP_OBJC_PATH entry, then
 * MEP_OBJC_LINT_FLAGS (space-separated). `path` gives the file's name and directory. `*ran` (may be
 * null) tells whether clang checked the text: its errors then replace tree-sitter's syntax errors.
 */
std::vector<ObjcLspDiagnostic> ObjcLspClangLint(const std::vector<std::string> &lines, const std::string &path,
                                                bool *ran = nullptr);
/** @brief `path:line:col: severity: message [code]`, 1-based, as `--lint` prints it. */
std::string ObjcLspFormatDiagnostic(const std::string &path, const ObjcLspDiagnostic &d);
/** @brief Whether a diagnostic makes `--lint` exit non-zero (an error or a warning). */
bool ObjcLspDiagnosticFails(const ObjcLspDiagnostic &d);

// --- Completion / hover / signature help -------------------------------------------

enum class ObjcLspKind {
    Text = 1, Method = 2, Function = 3, Constructor = 4, Field = 5, Variable = 6, Class = 7, Interface = 8,
    Module = 9, Property = 10, Value = 12, Enum = 13, Keyword = 14, Snippet = 15, EnumMember = 20, Constant = 21,
    Struct = 22, Event = 23, TypeParameter = 25,
};

struct ObjcLspCompletionItem {
    std::string label;
    std::string insert_text;
    ObjcLspKind kind = ObjcLspKind::Text;
    std::string detail;
    std::string documentation;
    int replace_start = 0, replace_end = 0;  // byte columns on the request's line
};

std::vector<ObjcLspCompletionItem> ObjcLspCompletions(const ObjcLspDocument &doc, int line, int col);

struct ObjcLspHoverInfo {
    bool found = false;
    std::string text;  // markdown
    ObjcLspRange range;
};

ObjcLspHoverInfo ObjcLspHover(const ObjcLspDocument &doc, int line, int col);

struct ObjcLspSignatureHelp {
    bool found = false;
    std::string label;
    std::vector<std::string> params;  // substrings of label: a keyword part each (`names:(NSArray *)names`)
    std::string documentation;
    int active_param = 0;
};

ObjcLspSignatureHelp ObjcLspSignatureAt(const ObjcLspDocument &doc, int line, int col);

// --- Navigation -------------------------------------------------------------------------

struct ObjcLspLocation {
    std::string path;  // "" for the document itself
    ObjcLspRange range;
};

std::vector<ObjcLspLocation> ObjcLspDefinition(const ObjcLspDocument &doc, int line, int col);

struct ObjcLspReference {
    ObjcLspRange range;
    bool is_definition = false;
};

std::vector<ObjcLspReference> ObjcLspReferences(const ObjcLspDocument &doc, int line, int col);

struct ObjcLspTextEdit {
    ObjcLspRange range;
    std::string new_text;
};

struct ObjcLspRenameTarget {
    bool found = false;
    ObjcLspRange range;
    std::string placeholder;
};

ObjcLspRenameTarget ObjcLspPrepareRename(const ObjcLspDocument &doc, int line, int col);
std::vector<ObjcLspTextEdit> ObjcLspRename(const ObjcLspDocument &doc, int line, int col, const std::string &new_name,
                                           std::string *error);

// --- Outline / folding ---------------------------------------------------------

enum class ObjcLspSymbolKind {
    File = 1, Module = 2, Namespace = 3, Package = 4, Class = 5, Method = 6, Property = 7, Field = 8,
    Constructor = 9, Enum = 10, Interface = 11, Function = 12, Variable = 13, Constant = 14, EnumMember = 22,
    Struct = 23, Event = 24, Operator = 25, TypeParameter = 26,
};

struct ObjcLspSymbol {
    std::string name;
    std::string detail;
    ObjcLspSymbolKind kind = ObjcLspSymbolKind::Variable;
    ObjcLspRange range;
    ObjcLspRange sel_range;
    int parent = -1;
};

std::vector<ObjcLspSymbol> ObjcLspSymbols(const ObjcLspDocument &doc);

struct ObjcLspFold {
    int start_line = 0, end_line = 0;
    std::string kind;  // "" or "comment" or "imports"
};

std::vector<ObjcLspFold> ObjcLspFolds(const ObjcLspDocument &doc);

// --- Formatting ------------------------------------------------------------------------------

/** @brief Whether clang-format is available (MEP_CLANG_FORMAT, else `clang-format` on PATH). */
bool ObjcLspCanFormat();

/**
 * @brief clang-format's output as edits, one per changed line; none when already formatted. `path`
 * (may be "") is the document's file, passed as `--assume-filename`, so a project's .clang-format
 * applies and an .h is read as Objective-C by its content. `*error` is set when clang-format is
 * missing or fails.
 */
std::vector<ObjcLspTextEdit> ObjcLspFormat(const std::vector<std::string> &lines, std::string *error,
                                           const std::string &path = "");

/** @brief clang-format's output for `text` (whole file), or "" with `*error` set; `path` as above. */
std::string ObjcLspFormatText(const std::string &text, std::string *error, const std::string &path = "");

/**
 * @brief The shell command `--run` uses: clang (MEP_OBJC_CLANG, else clang) compiles FILE with
 * Foundation's flags (gnustep-config's, else the GNUstep 2.0 runtime's; the framework on macOS),
 * -I for its directory and MEP_OBJC_PATH, and MEP_OBJC_FLAGS (link flags for a binding: -L DIR
 * -lfoo), into a per-file directory under $XDG_CACHE_HOME/mep/objc, then runs it.
 */
std::string ObjcLspRunCommand(const std::string &file);

#endif  // MEP_OBJC_LSP_H
