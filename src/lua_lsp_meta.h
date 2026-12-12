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

#ifdef __cplusplus
extern "C" {
#endif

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

#ifdef __cplusplus
}
#endif

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// The old names and std:: types for lua_lsp_test.cpp: a module converted to
// C++ values at the boundary, its lookups answered by the C functions above.

#ifdef __cplusplus

#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "base/cxx_shim.h"

struct LuaMetaParam {
    std::string name;
    std::string type;  // "" when not annotated
    std::string doc;
    bool optional = false;
};

struct LuaMetaReturn {
    std::string type;
    std::string name;
    std::string doc;
};

struct LuaMetaFunc {
    std::string owner;
    std::string name;
    bool method = false;
    std::vector<LuaMetaParam> params;
    std::vector<LuaMetaReturn> returns;
    std::vector<std::string> overloads;
    std::string doc;
    bool deprecated = false;
    int line = 0;
};

struct LuaMetaField {
    std::string name;
    std::string type;
    std::string doc;
};

struct LuaMetaClass {
    std::string name;
    std::vector<std::string> bases;
    std::string doc;
    std::vector<LuaMetaField> fields;
    std::vector<std::string> overloads;
    int line = 0;
};

struct LuaMetaEnum {
    std::string name;
    std::string doc;
    std::vector<std::pair<std::string, std::string>> members;  // name, value as written
    int line = 0;
};

struct LuaMetaMember {
    enum KindT { Function = LM_MEMBER_FUNCTION, Field = LM_MEMBER_FIELD, Class = LM_MEMBER_CLASS, Enum = LM_MEMBER_ENUM };
    KindT kind = Function;
    std::string name;
    std::string type;
    std::string doc;
    const LuaMetaFunc *func = nullptr;
};

namespace lua_meta_cxx {

inline LuaMetaParam param(const LmParam &p) {
    return {mepc::to_std(p.name), mepc::to_std(p.type), mepc::to_std(p.doc), p.optional};
}
inline std::vector<std::string> strs(const LmStrList &l) {
    std::vector<std::string> out;
    for (size_t i = 0; i < l.len; i++) out.push_back(mepc::to_std(l.items[i]));
    return out;
}

}  // namespace lua_meta_cxx

/** @brief A C module seen through C++ values: the lookups convert the C answer (and keep it alive here). */
struct LuaMetaModule {
    LmModule *c = nullptr;
    std::string path, meta_name, root_type;
    // Converted on demand; a std::map node never moves, so pointers handed out stay valid.
    mutable std::map<const void *, LuaMetaFunc> funcs_;
    mutable std::map<const void *, LuaMetaClass> classes_;
    mutable std::map<const void *, LuaMetaEnum> enums_;
    mutable std::map<const void *, LuaMetaMember> members_;

    explicit LuaMetaModule(LmModule *m)
        : c(m), path(mepc::to_std(m->path)), meta_name(mepc::to_std(m->meta_name)), root_type(mepc::to_std(m->root_type)) {}
    ~LuaMetaModule() { lua_meta_module_unref(c); }
    LuaMetaModule(const LuaMetaModule &) = delete;
    LuaMetaModule &operator=(const LuaMetaModule &) = delete;

    const LuaMetaFunc *Func(const LmFunc *f) const {
        if (!f) return nullptr;
        auto it = funcs_.find(f);
        if (it != funcs_.end()) return &it->second;
        LuaMetaFunc &o = funcs_[f];
        o.owner = mepc::to_std(f->owner);
        o.name = mepc::to_std(f->name);
        o.method = f->method;
        for (size_t i = 0; i < f->params.len; i++) o.params.push_back(lua_meta_cxx::param(f->params.items[i]));
        for (size_t i = 0; i < f->returns.len; i++) {
            const LmReturn &r = f->returns.items[i];
            o.returns.push_back({mepc::to_std(r.type), mepc::to_std(r.name), mepc::to_std(r.doc)});
        }
        o.overloads = lua_meta_cxx::strs(f->overloads);
        o.doc = mepc::to_std(f->doc);
        o.deprecated = f->deprecated;
        o.line = f->line;
        return &o;
    }
    const LuaMetaClass *Class(const std::string &name) const {
        const LmClass *k = lua_meta_class(c, mepc::sv(name));
        if (!k) return nullptr;
        auto it = classes_.find(k);
        if (it != classes_.end()) return &it->second;
        LuaMetaClass &o = classes_[k];
        o.name = mepc::to_std(k->name);
        o.bases = lua_meta_cxx::strs(k->bases);
        o.doc = mepc::to_std(k->doc);
        for (size_t i = 0; i < k->fields.len; i++) {
            const LmField &f = k->fields.items[i];
            o.fields.push_back({mepc::to_std(f.name), mepc::to_std(f.type), mepc::to_std(f.doc)});
        }
        o.overloads = lua_meta_cxx::strs(k->overloads);
        o.line = k->line;
        return &o;
    }
    const LuaMetaEnum *Enum(const std::string &name) const {
        const LmEnum *e = lua_meta_enum(c, mepc::sv(name));
        if (!e) return nullptr;
        auto it = enums_.find(e);
        if (it != enums_.end()) return &it->second;
        LuaMetaEnum &o = enums_[e];
        o.name = mepc::to_std(e->name);
        o.doc = mepc::to_std(e->doc);
        for (size_t i = 0; i < e->members.len; i++)
            o.members.emplace_back(mepc::to_std(e->members.items[i].name), mepc::to_std(e->members.items[i].value));
        o.line = e->line;
        return &o;
    }
    const LuaMetaMember *Member(const LmMember *m) const {
        if (!m) return nullptr;
        auto it = members_.find(m);
        if (it != members_.end()) return &it->second;
        LuaMetaMember &o = members_[m];
        o.kind = static_cast<LuaMetaMember::KindT>(m->kind);
        o.name = mepc::to_std(m->name);
        o.type = mepc::to_std(m->type);
        o.doc = mepc::to_std(m->doc);
        o.func = Func(m->func);
        return &o;
    }
    const LuaMetaMember *Member(const std::string &type, const std::string &name) const {
        return Member(lua_meta_member(c, mepc::sv(type), mepc::sv(name)));
    }
    std::vector<const LuaMetaMember *> Members(const std::string &type) const {
        LmMemberRefs refs = ARRAY_INIT;
        lua_meta_members(c, mepc::sv(type), &refs);
        std::vector<const LuaMetaMember *> out;
        for (size_t i = 0; i < refs.len; i++) out.push_back(Member(refs.items[i]));
        array_free(&refs);
        return out;
    }
};

inline std::shared_ptr<const LuaMetaModule> LuaMetaParse(const std::string &text, const std::string &path) {
    return std::make_shared<const LuaMetaModule>(lua_meta_parse(mepc::sv(text), mepc::sv(path)));
}

inline std::vector<std::string> LuaMetaLibraryDirs(const std::string &doc_path) {
    StrList l = STRLIST_INIT;
    lua_meta_library_dirs(mepc::sv(doc_path), &l);
    std::vector<std::string> out = mepc::to_std(l);
    strlist_free(&l);
    return out;
}

inline std::shared_ptr<const LuaMetaModule> LuaMetaFind(const std::vector<std::string> &dirs, const std::string &name) {
    StrList l = mepc::to_strlist(dirs);
    LmModule *m = lua_meta_find(&l, mepc::sv(name));
    strlist_free(&l);
    return m ? std::make_shared<const LuaMetaModule>(m) : nullptr;
}

inline std::string LuaMetaClassOfType(const std::string &type) {
    Str s = STR_INIT;
    lua_meta_class_of_type(&s, mepc::sv(type));
    return mepc::take_std(s);
}

inline std::vector<LuaMetaParam> LuaMetaFunParams(const std::string &fun) {
    LmParamList l = ARRAY_INIT;
    lua_meta_fun_params(mepc::sv(fun), &l);
    std::vector<LuaMetaParam> out;
    for (size_t i = 0; i < l.len; i++) out.push_back(lua_meta_cxx::param(l.items[i]));
    array_free(&l);
    return out;
}

inline std::string LuaMetaFunReturn(const std::string &fun) {
    Str s = STR_INIT;
    lua_meta_fun_return(&s, mepc::sv(fun));
    return mepc::take_std(s);
}

#endif  // __cplusplus

#endif  // MEP_LUA_LSP_META_H
