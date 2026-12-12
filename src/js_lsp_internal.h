#ifndef MEP_JS_LSP_INTERNAL_H
#define MEP_JS_LSP_INTERNAL_H

// What js_lsp.c (diagnostics), js_lsp_features.c (hover, completion,
// navigation) and js_lsp_scope.c (the analysis that fills it in) share:
// the scope model and the analysed document. Not part of js_lsp.h's API.
//
// The scope model follows eslint-scope (BSD-2, the analysis ESLint itself
// uses), written afresh over js_parse's tree:
//   - scopes: global (script) or module, function, the name scope of a
//     named function/class expression, block, for (let/const heads),
//     switch, catch, class, with;
//   - variables: var and function declarations hoist to the nearest
//     function (or global/module) scope, let/const/class/using stay in
//     their block, parameters and the implicit `arguments` belong to the
//     function, a catch parameter to its catch clause, imports to the
//     module;
//   - references: every identifier read or written in an expression, with
//     the scope it was written in; resolved after the walk (so hoisting and
//     use-before-declaration need nothing special) by looking up the chain.
//     A reference nothing declares is "through": a global.
//
// TypeScript adds a second namespace, the way typescript-eslint's
// scope-manager does: a variable is a value, a type or both (JsVar.ns), and
// a reference looks for one or the other (JsRef.ns) -- a type annotation
// finds an interface where an expression would walk past it. One variable
// per name and scope, so declaration merging (`interface A` + `class A`,
// `const X` + `type X`, a function and its overload signatures, a
// namespace merged into anything) is one variable with several ids.
// Interfaces, type aliases, type parameters and enum members are new kinds;
// a mapped type, a conditional type's `infer`, a function type or a
// signature gets a scope of its own (JSS_TYPE); a namespace body is
// function-like (JSS_TS_MODULE).

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/array.h"
#include "base/map.h"
#include "base/str.h"
#include "base/umap.h"
#include "js_lsp.h"
#include "js_lsp_dts.h"
#include "js_lsp_vocab.h"
#include "js_parse.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum JsVarKind {
    JSV_VAR,
    JSV_LET,
    JSV_CONST,
    JSV_USING,
    JSV_FUNCTION,       // a function declaration
    JSV_CLASS,          // a class declaration (the outer binding)
    JSV_PARAM,
    JSV_CATCH_PARAM,
    JSV_IMPORT,
    JSV_ARGUMENTS,      // the implicit `arguments` of a non-arrow function
    JSV_FUNCTION_NAME,  // the name of a named function expression, inside it
    JSV_CLASS_NAME,     // a class's own name inside its body
    // TypeScript
    JSV_INTERFACE,      // interface I {}
    JSV_TYPE_ALIAS,     // type T = ...
    JSV_TYPE_PARAM,     // <T>, `infer T`, a mapped type's key
    JSV_ENUM,           // enum E {} / const enum E {}
    JSV_ENUM_MEMBER,    // a member, in scope inside the enum's own initializers
    JSV_NAMESPACE,      // namespace N {} / module N {}
} JsVarKind;

// JsVar.ns / JsRef.ns bits.
enum { JS_NS_VALUE = 1, JS_NS_TYPE = 2, JS_NS_ANY = 3 };

typedef enum JsScopeKind {
    JSS_GLOBAL,
    JSS_MODULE,
    JSS_FUNCTION,
    JSS_FUNCTION_NAME,
    JSS_BLOCK,
    JSS_FOR,
    JSS_SWITCH,
    JSS_CATCH,
    JSS_CLASS,
    JSS_WITH,
    JSS_TS_MODULE,  // a namespace / module body (var hoists to it, as to a function)
    JSS_TYPE,       // type parameters and `infer` names of an interface, alias, signature, mapped or conditional type
} JsScopeKind;

typedef struct JsScope JsScope;
typedef struct JsVar JsVar;
typedef struct JsRef JsRef;

typedef ARRAY(JsScope *) JsScopePtrArray;
typedef ARRAY(JsVar *) JsVarPtrArray;
typedef ARRAY(JsRef *) JsRefPtrArray;
typedef ARRAY(const JsNode *) JsConstNodeArray;

struct JsRef {
    const JsNode *id;  // Identifier or JSXIdentifier
    JsScope *from;
    JsVar *var;        // what it resolves to (NULL: a global)
    bool read, write;
    bool for_itself;   // a read only to update the same variable: `x++;`, `x += 1;`, `x = x + 1;`
    bool type_of;      // `typeof x`
    bool jsx;          // a JSX tag name
    bool export_ref;   // `export { x }`
    bool shorthand;    // `{x}` in an object literal (rename must write `x: y`)
    bool in_type;      // written in a type (`x: T`, `typeof x` in a type)
    uint8_t ns;        // what it can name: a value, a type, or either (an export); JS_NS_VALUE by default
};

struct JsVar {
    StrView name;
    JsVarKind kind;
    JsScope *scope;
    JsConstNodeArray ids;     // declaring identifiers; ids.items[0] is the first
    const JsNode *decl;       // VariableDeclarator, Function*, Class*, Import*Specifier, CatchClause, function (Param)
    const JsNode *init;       // the value bound by the declaration, when it is the identifier's own
    bool has_value;           // the declaration gives it a value (an initializer, a loop, a pattern's source)
    int param_index;          // JSV_PARAM: which top-level parameter it is (or is inside); -1 by default
    bool in_pattern;          // declared inside a destructuring pattern
    bool rest_sibling;        // `const {a, ...rest} = o`: a is a rest sibling
    bool shorthand_pattern;   // `const {a} = o` / `function f({a})` (rename writes `a: b`)
    bool exported;
    bool redeclared;          // `var x; var x;`
    uint8_t ns;               // a value, a type, or both (class, enum, namespace, import); JS_NS_VALUE by default
    bool ambient;             // `declare`, inside `declare namespace/module/global`, or a .d.ts
    bool param_property;      // `constructor(private x)`: also a member
    bool overloaded;          // a function with overload signatures
    bool signature_only;      // so far only overload signatures declare it
    bool no_unused;           // never reported unused (a mapped type's key)
    bool type_only_import;    // `import type`
    JsRefPtrArray refs;
};

struct JsScope {
    JsScopeKind kind;
    JsScope *parent;
    const JsNode *node;
    uint32_t start, end;  // byte range
    bool strict;
    bool dynamic;         // a `with` or a direct `eval` inside: names may resolve anywhere
    JsScopePtrArray kids;
    JsVarPtrArray vars;
    StrMap names;         // name -> JsVar *
};

bool jslsp_scope_function_like(const JsScope *s);
JsVar *jslsp_scope_find(const JsScope *s, StrView n);

// What an identifier at a position is (for hover, definition, rename).
typedef struct JsHit {
    uint32_t start, end;
    const JsNode *node;  // the identifier
    JsVar *var;          // declared or referenced variable
    JsRef *ref;          // the reference (NULL for a declaration)
    bool member;         // a non-computed property name (a.b's b, {b: 1}'s b, class member b)
    bool label;          // a statement label
} JsHit;

typedef ARRAY(JsHit) JsHitArray;

// `// eslint-disable-line`, `// eslint-disable-next-line`, `/* eslint-disable */` regions.
typedef struct JsDirRegion {
    uint32_t from, to;  // byte offsets; `to` is UINT32_MAX while open
    StrList rules;      // empty: every rule
} JsDirRegion;

typedef ARRAY(JsDirRegion) JsDirRegionArray;
typedef ARRAY(StrList) JsRuleListArray;  // a line's rule lists ({} = all)

typedef struct JsDirectives {
    JsDirRegionArray regions;
    IntMap lines;        // line -> JsRuleListArray
    StrMap globals;      // /* global a, b */ and /* eslint-env */'s sets (value: one unused byte)
    StrMap exported;     // /* exported a */ (value: one unused byte)
    StrList envs;
} JsDirectives;

typedef ARRAY(int) JsIntArray;

struct JsLspDoc {
    StrList lines;
    Str text;
    JsIntArray line_starts;
    JsLspDialectKind dialect;
    bool lint;
    bool typescript;  // a .ts/.tsx/.d.ts document (parsed with js_parse's TypeScript dialect)
    bool dts;         // a declaration file
    JsParseResult parse;

    JsScopePtrArray scopes;  // owned; scopes.items[0] is the global/module scope
    JsVarPtrArray vars;      // owned
    JsRefPtrArray refs;      // owned
    JsRefPtrArray through;   // references nothing declares (globals)
    // Assigned without a declaration; iterated in std::unordered_set<std::string_view>'s order
    // (keys only, empty values).
    UMap implicit_globals;
    IntMap parent;    // (uintptr_t)node -> const JsNode *
    IntMap decl_var;  // declaring identifier -> JsVar *
    IntMap id_ref;    // referencing identifier -> JsRef *
    JsHitArray hits;  // sorted by start
    JsDirectives directives;
    bool has_jsx;
    bool commonjs;  // require()/module.exports/exports.x: a node script
    bool uses_with_or_eval;
    // The declaration files (js_lsp_dts.h) of the modules this file requires or imports, by
    // specifier -> const JsDtsModule * (a reference; NULL when there is none). Filled by
    // js_lsp_analyze, and lazily for a specifier typed since (completion on a half-typed line).
    Str path;
    StrMap dts_modules;
};

// -- the document: positions --
void jslsp_pos(const JsLspDoc *doc, uint32_t off, int *line, int *col);
uint32_t jslsp_off(const JsLspDoc *doc, int line, int col);
JsLspRange jslsp_range(const JsLspDoc *doc, uint32_t a, uint32_t b);
int jslsp_line_of(const JsLspDoc *doc, uint32_t off);
/** @brief The text from a to b (clamped as JsLspDocument::Slice was), borrowed from doc->text. */
StrView jslsp_slice(const JsLspDoc *doc, uint32_t a, uint32_t b);

// -- the document: queries --
const JsNode *jslsp_parent(const JsLspDoc *doc, const JsNode *n);
JsScope *jslsp_global(const JsLspDoc *doc);
JsScope *jslsp_scope_at(const JsLspDoc *doc, uint32_t off);  // innermost scope containing off
const JsHit *jslsp_hit_at(const JsLspDoc *doc, uint32_t off);
/** @brief The declaring identifier's variable, or NULL (doc.decl_var.find). */
JsVar *jslsp_decl_var(const JsLspDoc *doc, const JsNode *id);
/** @brief The referencing identifier's reference, or NULL (doc.id_ref.find). */
JsRef *jslsp_id_ref(const JsLspDoc *doc, const JsNode *id);
// The JSDoc block (or `//` run) directly above the statement that holds n, as markdown (a new Str).
Str jslsp_doc_comment_for(const JsLspDoc *doc, const JsNode *n);
/** @brief The declaration file of a required/imported specifier, loaded on first use; NULL for none. */
const JsDtsModule *jslsp_dts_module(const JsLspDoc *doc, StrView specifier);

// js_lsp_scope.c
void jslsp_analyze(JsLspDoc *doc);
// A JSDoc block's text (between its opening and closing delimiters) as markdown: `@param` and
// friends set out (a new Str).
Str jslsp_jsdoc_markdown(StrView body);
bool jslsp_is_reserved_word(StrView s);
bool jslsp_is_identifier_name(StrView s);
StrView jslsp_name_of(const JsNode *id);

// js_lsp_vocab use, shared by diagnostics and features (js_lsp_features.c).
typedef ARRAY(const JsLspApi *) JsApiPtrArray;
const JsLspApi *jslsp_find_api(StrView name);
/** @brief The members of `owner` ("Math", "Array.prototype"), sorted by name. */
const JsApiPtrArray *jslsp_api_members(StrView owner);
/** @brief Top-level names (no dot), for undefined-name suggestions and completion. */
const JsApiPtrArray *jslsp_api_globals(void);
/**
 * @brief Globals of the hosts JavaScript runs in that the vocabulary does not list:
 * node's, test runners', bundlers'.
 */
bool jslsp_is_host_global(StrView name);
/**
 * @brief What the expression evaluates to, as a vocabulary class name ("Array", "String",
 * "HTMLElement", ...) or a class declared in the file, or "" (a new Str).
 */
Str jslsp_infer_type(const JsLspDoc *doc, const JsNode *e, int depth);
/** @brief The declared type in a TypeScript signature's return/property position, as a class name (a new Str). */
Str jslsp_type_name_of(StrView ts_type);
/** @brief The return type of a TypeScript signature's first overload, as a class name (a new Str). */
Str jslsp_return_type_of(StrView signature);
/** @brief Optimal string alignment distance, capped. */
int jslsp_edit_distance(StrView a, StrView b, int cap);
/**
 * @brief Structural equality of two expressions (same shape, names, literals). Calls, `new`,
 * functions and literals that make objects differ unless `tokens` (same text, as ESLint's
 * no-duplicate-case compares them).
 */
bool jslsp_same_node(const JsNode *a, const JsNode *b, bool tokens);

#ifdef __cplusplus
}
#endif

#endif  // MEP_JS_LSP_INTERNAL_H
