#ifndef MEP_LUA_LSP_META_H
#define MEP_LUA_LSP_META_H

// LuaCATS "meta" stubs for mep-lua-lsp: the files lua-language-server reads
// to document a module it cannot see (a native C module, typically), in the
// format
//
//     ---@meta datamunge
//     ---@class datamunge
//     local datamunge = {}
//
//     ---Adds two numbers.
//     ---@param a integer first term
//     ---@param b? integer second term
//     ---@return integer # the sum
//     function datamunge.add(a, b) end
//
//     ---@class datamunge.Dual: datamunge.Base
//     ---@field x number
//     ---@overload fun(value: number): datamunge.Dual
//     datamunge.Dual = {}
//     function datamunge.Dual:multiply(other) end
//
//     ---@enum datamunge.Alternative
//     datamunge.Alternative = { Less = 0, Greater = 1 }
//
//     return datamunge
//
// Only the annotations, never run. Where they come from is the
// lua-language-server convention: the `workspace.library` directories of the
// nearest `.luarc.json` / `.luarc.jsonc` above a document (relative to that
// file's directory), plus `$MEP_LUA_LIBRARY` (directories separated by ':',
// searched first). `require("a.b")` finds `<lib>/a/b.lua` or
// `<lib>/a/b/init.lua` when the file says `---@meta` near its top.
//
// Parsed stubs are cached by path and modification time, so a stub of
// several megabytes is read once per change, whatever the number of edits.
//
// A module is reference-counted (a cache entry and every document using it
// hold one); everything in it lives in its arena, as StrViews.

#include <stdbool.h>
#include <stddef.h>

#include "base/array.h"
#include "base/map.h"
#include "base/mem.h"
#include "base/str.h"

typedef ARRAY(StrView) LmStrList;

typedef struct LmParam {
    StrView name;
    StrView type;  // "" when not annotated
    StrView doc;
    bool optional;
} LmParam;

typedef ARRAY(LmParam) LmParamList;

typedef struct LmReturn {
    StrView type;
    StrView name;
    StrView doc;
} LmReturn;

typedef ARRAY(LmReturn) LmReturnList;

typedef struct LmFunc {
    StrView owner;  // the type it belongs to ("datamunge", "datamunge.Dual")
    StrView name;
    bool method;    // defined with ':' (an implicit self)
    LmParamList params;
    LmReturnList returns;
    LmStrList overloads;  // extra "fun(...): T" signatures
    StrView doc;
    bool deprecated;
    int line;  // 0-based line in the stub
} LmFunc;

typedef struct LmField {
    StrView name;
    StrView type;
    StrView doc;
} LmField;

typedef ARRAY(LmField) LmFieldList;

typedef struct LmClass {
    StrView name;
    LmStrList bases;
    StrView doc;
    LmFieldList fields;
    LmStrList overloads;  // "fun(...): T": calling the class table constructs
    int line;
} LmClass;

typedef struct LmEnumMember {
    StrView name;
    StrView value;  // as written
} LmEnumMember;

typedef ARRAY(LmEnumMember) LmEnumMemberList;

typedef struct LmEnum {
    StrView name;
    StrView doc;
    LmEnumMemberList members;
    int line;
} LmEnum;

typedef enum LmMemberKind { LM_MEMBER_FUNCTION, LM_MEMBER_FIELD, LM_MEMBER_CLASS, LM_MEMBER_ENUM } LmMemberKind;

/** @brief A member of a type: what `T.name` / `obj:name` can be. */
typedef struct LmMember {
    LmMemberKind kind;
    StrView name;
    StrView type;          // Field: its type; Class / Enum: the type's name
    StrView doc;           // Field: its doc
    const LmFunc *func;    // Function
} LmMember;

typedef ARRAY(LmMember) LmMemberList;
typedef ARRAY(const LmMember *) LmMemberRefs;

typedef struct LmModule {
    StrView path;
    StrView meta_name;   // ---@meta NAME
    StrView root_type;   // the type of what the stub returns (the module table)
    StrMap classes;      // name -> LmClass *
    StrMap enums;        // name -> LmEnum *
    ARRAY(LmFunc *) funcs;
    StrMap members;      // owner type -> LmMemberList *, in stub order
    Arena arena;
    int refs;
} LmModule;

/** @brief Parses a stub's text (exposed for tests). The result holds one reference. */
LmModule *lua_meta_parse(StrView text, StrView path);
void lua_meta_module_ref(LmModule *m);
/** @brief Drops a reference; the last one frees the module. Null is fine. */
void lua_meta_module_unref(LmModule *m);

const LmClass *lua_meta_class(const LmModule *m, StrView name);
const LmEnum *lua_meta_enum(const LmModule *m, StrView name);
/** @brief Whether `type` has members of its own in the stub. */
bool lua_meta_has_members(const LmModule *m, StrView type);
/** @brief The member `name` of `type`, following `---@class T: Base` (own members first). */
const LmMember *lua_meta_member(const LmModule *m, StrView type, StrView name);
/** @brief Appends every member of `type` and its bases, nearest first, each name once. */
void lua_meta_members(const LmModule *m, StrView type, LmMemberRefs *out);

/** @brief Appends the library directories for a document: $MEP_LUA_LIBRARY, then the nearest .luarc.json's. */
void lua_meta_library_dirs(StrView doc_path, StrList *out);

/** @brief The stub for `require(name)` in those directories (parsed, cached by mtime), as a new reference, or null. */
LmModule *lua_meta_find(const StrList *dirs, StrView name);

// --- rendering (each appends to `out`) ----------------------------------------------------------------------------

/** @brief The type with `?`, `[]`, generics and unions reduced to the one class it names, or "". */
void lua_meta_class_of_type(Str *out, StrView type);
/** @brief lua_meta_class_of_type as a view into `type` (it is always a piece of it). */
StrView lua_meta_class_of_type_view(StrView type);
/** @brief `b?: integer`, as a signature shows a parameter. */
void lua_meta_param_text(Str *out, const LmParam *p);
/** @brief `name(a: T, b?: U)` (the label signature help shows); `display` "" for the function's own name. */
void lua_meta_signature(Str *out, const LmFunc *f, StrView display);
/** @brief Hover markdown for a function shown as `display` (e.g. "m.add" or "x:multiply"). */
void lua_meta_func_hover(Str *out, const LmModule *m, const LmFunc *f, StrView display);
void lua_meta_class_hover(Str *out, const LmModule *m, const LmClass *c);
void lua_meta_enum_hover(Str *out, const LmModule *m, const LmEnum *e);
/** @brief The parameter names and types out of a `fun(a: T, b?: U): R` overload (views into `fun`). */
void lua_meta_fun_params(StrView fun, LmParamList *out);
/** @brief What a `fun(...): R` overload returns ("" for none). */
void lua_meta_fun_return(Str *out, StrView fun);

#endif  // MEP_LUA_LSP_META_H
