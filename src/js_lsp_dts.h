#ifndef MEP_JS_LSP_DTS_H
#define MEP_JS_LSP_DTS_H

// TypeScript declaration files for mep-js-lsp: the `.d.ts` TypeScript
// itself reads to type a module it cannot see -- a native Node addon
// (`.node`), typically, whose only documentation is the declarations
// generated beside it:
//
//     /** Shape kinds. */
//     export declare enum Kind { circle = 0, square = 1 }
//
//     export declare abstract class Shape {
//         /** Area of the shape. */
//         area(): number;
//     }
//
//     /** A circle with area 3r². */
//     export declare class Circle extends Shape {
//         /** @param radius distance from the centre */
//         constructor(radius: number);
//         static unit(): Circle;
//     }
//
//     /** Adds three integers. @param a first term */
//     export declare function add(a: number, b?: number, c?: number): number;
//     export declare function pick(arg0: number): string;   // overloads: one
//     export declare function pick(arg0: string): string;   // declaration each
//
// Read with js_parse's TypeScript dialect (as a `.d.ts` document is), and
// kept as the few things hover, completion and signature help need: each
// declaration with its signatures as written, its JSDoc as markdown, a
// class's `extends` and members, an enum's members, a namespace's contents,
// and what the file exports under which name (`export { A as B }`,
// `export default`, `export =`). Nothing is type-checked.
//
// Which file a `require(...)` / `import` of a JavaScript document reads is
// TypeScript's own lookup (moduleResolution "node10"/"bundler", types only),
// from the document's path:
//
//   - `$MEP_JS_TYPES` (directories separated by ':', ';' on Windows) first:
//     `<dir>/<specifier>.d.ts`, then `<dir>/<specifier>/index.d.ts`;
//   - a relative specifier (`./x`, `../x`, or an absolute path): `x.d.ts`
//     beside `x.js` (`x.d.mts` for `x.mjs`, `x.d.cts` for `x.cjs`, and
//     `x.d.ts` beside a native `x.node`), `x.d.ts` for an extensionless
//     `x`, then the directory `x/`: its package.json's `types` / `typings`
//     (or `exports["."].types`), else `x/index.d.ts`;
//   - a bare one (`pkg`, `@scope/pkg`, `pkg/sub`): the package itself when
//     the nearest package.json above the document is named `pkg` (a
//     package's own tests and examples), then `node_modules/pkg` and
//     `node_modules/@types/pkg` (`@types/scope__pkg`) in each directory up
//     from the document, a package's root read as a directory above and a
//     subpath as a relative specifier inside it.
//
// Parsed files are cached by path and modification time, so a declaration
// file of several megabytes is read once per change, whatever the number of
// edits to the documents that use it. A module is reference-counted: the
// cache holds one reference, each document that loaded it another.
//
// The structs are one layout for C and C++ (C sees Str / arrays / StrMap;
// C++, through MEP_DTS_FIELD, base/cxx_fields.h's std::-shaped views), so
// js_lsp_test.cpp reads `decl->sigs[1].params` as it did.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/array.h"
#include "base/map.h"
#include "base/str.h"
#include "base/thread.h"

#ifdef __cplusplus
#include "base/cxx_fields.h"
#define MEP_DTS_FIELD(cxx, c) cxx
#else
#define MEP_DTS_FIELD(cxx, c) c
#endif

#ifdef __cplusplus
extern "C" {
#endif

/** @brief One call or construct signature, as written. */
typedef struct JsDtsSignature {
    MEP_DTS_FIELD(mep_cxx::StrField, Str) type_params;  // "<T>" or ""
    MEP_DTS_FIELD(mep_cxx::StrField, Str) params;       // "(a: number, b?: number)"
    MEP_DTS_FIELD(mep_cxx::StrField, Str) ret;          // "number"; "" for a constructor
    MEP_DTS_FIELD(mep_cxx::StrField, Str) doc;          // its JSDoc, as markdown
} JsDtsSignature;

typedef ARRAY(JsDtsSignature) JsDtsSignatureArray;

typedef enum JsDtsMemberKind { JS_DTS_METHOD, JS_DTS_PROPERTY, JS_DTS_ENUM_MEMBER } JsDtsMemberKind;

/** @brief A member of a class or interface, or an enum's member. */
typedef struct JsDtsMember {
#ifdef __cplusplus
    enum KindT { Method, Property, EnumMember };
#endif
    int kind;  // JsDtsMemberKind
    MEP_DTS_FIELD(mep_cxx::StrField, Str) name;
    bool is_static;
    bool readonly;
    bool optional;
    bool abstract_;
    MEP_DTS_FIELD(mep_cxx::StrField, Str) access;  // "protected", "private" or ""
    MEP_DTS_FIELD(mep_cxx::StrField, Str) type;    // Property: its type; EnumMember: its value as written
    MEP_DTS_FIELD(mep_cxx::ListField<JsDtsSignature>, JsDtsSignatureArray) sigs;  // Method: every overload
    MEP_DTS_FIELD(mep_cxx::StrField, Str) doc;     // Property / EnumMember: the JSDoc
} JsDtsMember;

typedef ARRAY(JsDtsMember) JsDtsMemberArray;

typedef enum JsDtsDeclKind {
    JS_DTS_FUNCTION,
    JS_DTS_CLASS,
    JS_DTS_INTERFACE,
    JS_DTS_ENUM,
    JS_DTS_VARIABLE,
    JS_DTS_NAMESPACE,
    JS_DTS_TYPE_ALIAS
} JsDtsDeclKind;

typedef struct JsDtsScope JsDtsScope;
typedef struct JsDtsModule JsDtsModule;

/** @brief A declared name, with every declaration of it merged (overloads, `interface` + `class`, + `namespace`). */
typedef struct JsDtsDecl {
#ifdef __cplusplus
    enum KindT { Function, Class, Interface, Enum, Variable, Namespace, TypeAlias };
#endif
    int kind;  // JsDtsDeclKind
    MEP_DTS_FIELD(mep_cxx::StrField, Str) name;
    MEP_DTS_FIELD(mep_cxx::StrField, Str) doc;
    bool abstract_;                                     // Class
    bool const_enum;                                    // Enum
    MEP_DTS_FIELD(mep_cxx::StrField, Str) var_kind;     // Variable: "const", "let" or "var"
    MEP_DTS_FIELD(mep_cxx::StrField, Str) type_params;  // Class / Interface / TypeAlias: "<T = any>" or ""
    MEP_DTS_FIELD(mep_cxx::StrListField, StrList) bases;  // Class: its `extends`; Interface: each `extends`
    MEP_DTS_FIELD(mep_cxx::ListField<JsDtsSignature>, JsDtsSignatureArray) sigs;  // Function: overloads; Class: ctors
    MEP_DTS_FIELD(mep_cxx::ListField<JsDtsMember>, JsDtsMemberArray) members;     // in file order
    MEP_DTS_FIELD(mep_cxx::StrField, Str) type;  // Variable: its type; TypeAlias: what it names
    JsDtsScope *ns;          // owned: Namespace, or a namespace merged into a function/class/enum
    const JsDtsScope *scope; // where it is declared (names in its types resolve from there)
    int line;                // 0-based line of its first declaration
} JsDtsDecl;

/** @brief An exported name and its declaration (js_dts_scope_exports). */
typedef struct JsDtsExport {
    StrView name;  // borrowed from the scope
    const JsDtsDecl *decl;
} JsDtsExport;

typedef ARRAY(JsDtsExport) JsDtsExportArray;

/** @brief A member and the class / interface that declares it (js_dts_members). */
typedef struct JsDtsOwnedMember {
    const JsDtsDecl *owner;
    const JsDtsMember *member;
} JsDtsOwnedMember;

typedef ARRAY(JsDtsOwnedMember) JsDtsOwnedMemberArray;

const JsDtsDecl *js_dts_scope_find(const JsDtsScope *s, StrView name);
const JsDtsDecl *js_dts_scope_export(const JsDtsScope *s, StrView name);
void js_dts_scope_exports(const JsDtsScope *s, JsDtsExportArray *out);
const JsDtsDecl *js_dts_scope_export_equals(const JsDtsScope *s);

/** @brief The declarations of a file, a namespace or a `declare module "x"` body. */
struct JsDtsScope {
    const JsDtsScope *parent;
    StrMap decls;    // by local name -> JsDtsDecl * (owned); iterated in name order
    // Exported name -> local name (Str); "default" for `export default X`, "export=" for `export = X`.
    StrMap exports;
    bool explicit_exports;  // has export syntax (else everything declared is visible)
#ifdef __cplusplus
    /** @brief The declaration `name` names here, or in an enclosing scope. */
    const JsDtsDecl *Find(const std::string &name) const { return js_dts_scope_find(this, mepc_dts_sv(name)); }
    /** @brief What `name` is to an importer of this scope ("" names nothing). */
    const JsDtsDecl *Export(const std::string &name) const { return js_dts_scope_export(this, mepc_dts_sv(name)); }
    /** @brief `export = X`'s X, or null. */
    const JsDtsDecl *ExportEquals() const { return js_dts_scope_export_equals(this); }
    static StrView mepc_dts_sv(const std::string &s) { return sv_make(s.data(), s.size()); }
#endif
};

const JsDtsDecl *js_dts_class_of_type(const JsDtsModule *m, const JsDtsScope *in, StrView type);
const JsDtsMember *js_dts_member(const JsDtsModule *m, const JsDtsDecl *cls, StrView name, bool statics,
                                 const JsDtsDecl **owner);

struct JsDtsModule {
    MEP_DTS_FIELD(mep_cxx::StrField, Str) path;
    JsDtsScope root;
    StrMap ambient;  // `declare module "name" { ... }` -> JsDtsScope * (owned)
    AtomicInt refs;  // js_dts_module_retain / js_dts_module_release
#ifdef __cplusplus
    /** @brief The class or interface a type names (`Circle`, `Shape | null`, `ns.Base<T>`), or null. */
    const JsDtsDecl *ClassOfType(const JsDtsScope *in, const std::string &type) const {
        return js_dts_class_of_type(this, in, sv_make(type.data(), type.size()));
    }
    /** @brief The member `name` of a class / interface, looking through `extends` (nearest first). */
    const JsDtsMember *Member(const JsDtsDecl *cls, const std::string &name, bool statics,
                              const JsDtsDecl **owner = nullptr) const {
        return js_dts_member(this, cls, sv_make(name.data(), name.size()), statics, owner);
    }
#endif
};

/** @brief Every member of a class / interface and its bases, nearest first, each name once (appended). */
void js_dts_members(const JsDtsModule *m, const JsDtsDecl *cls, bool statics, JsDtsOwnedMemberArray *out);

/** @brief Parses a declaration file's text (exposed for tests); one reference, the caller's. */
JsDtsModule *js_dts_parse(StrView text, StrView path);
void js_dts_module_retain(const JsDtsModule *m);
/** @brief Drops a reference; the last one frees the module. NULL is a no-op. */
void js_dts_module_release(const JsDtsModule *m);

/** @brief `$MEP_JS_TYPES`'s directories, appended. */
void js_dts_type_dirs(StrList *out);

/** @brief The declaration file for `specifier` imported by the document at `doc_path`, or "" (into `*out`). */
void js_dts_resolve(Str *out, StrView doc_path, StrView specifier);

/** @brief The parsed declaration file at `path` (cached by modification time), or NULL; a reference for the caller. */
const JsDtsModule *js_dts_load(StrView path);

// --- rendering (hover markdown); each appends to `out` ----------------------------------------------------------

/** @brief `name<T>(a: T): R` (`name(a: T)` for a constructor). */
void js_dts_signature_label(Str *out, const JsDtsSignature *s, StrView name);
void js_dts_decl_hover(Str *out, const JsDtsModule *m, const JsDtsDecl *d);
void js_dts_member_hover(Str *out, const JsDtsModule *m, const JsDtsDecl *owner, const JsDtsMember *mem);
/** @brief What a module is, for the variable it is bound to: its file and its exports. */
void js_dts_module_note(Str *out, const JsDtsModule *m, const JsDtsScope *scope);

#ifdef __cplusplus
}
#endif

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// js_lsp_test.cpp reads the parsed structs through the C++ views above;
// JsDtsParse hands it a module that releases itself.

#ifdef __cplusplus

#include <memory>
#include <string>

static_assert(sizeof(JsDtsSignature) == 4 * sizeof(Str), "JsDtsSignature: one layout for C and C++");

inline std::shared_ptr<const JsDtsModule> JsDtsParse(const std::string &text, const std::string &path) {
    return std::shared_ptr<const JsDtsModule>(
        js_dts_parse(sv_make(text.data(), text.size()), sv_make(path.data(), path.size())),
        [](const JsDtsModule *m) { js_dts_module_release(m); });
}

#endif  // __cplusplus

#endif  // MEP_JS_LSP_DTS_H
