#ifndef MEP_RUBY_LSP_WORLD_H
#define MEP_RUBY_LSP_WORLD_H

#include "ruby_lsp_extract.h"
#include "ruby_lsp_diagnostic.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct RubyWorld RubyWorld;
typedef struct YardDoc YardDoc;

typedef struct {
    StrView name, owner, fqn, superclass, attr;
    const StrView *nesting, *includes, *extends;
    size_t nesting_count, include_count, extend_count;
    RubyDefinitionKind kind;
    bool singleton, builtin, builtin_file;
    const void *definition;
    StrView return_annotation, constant_annotation;
    bool has_constant_annotation;
    const YardDoc *doc;
    const void *file;
    uint32_t line, column, selection_line, selection_column;
    RubySourceRange selection;
    const RubyParamView *params;
    size_t param_count;
    StrView path, value, alias_of, visibility, declared_return;
} RubyWorldSymbol;

typedef ARRAY(const void *) RubyWorldMatches;
typedef enum {
    RUBY_WORLD_NAMESPACES,
    RUBY_WORLD_CONSTANTS,
    RUBY_WORLD_MEMBERS,
    RUBY_WORLD_TOP_LEVEL,
} RubyWorldGroup;

RubyWorld *ruby_world_new(void);
void ruby_world_free(RubyWorld *world);
bool ruby_world_add_file(RubyWorld *world, StrView path);
bool ruby_world_has_file(const RubyWorld *world, StrView path);
/* The world copies the view arrays and borrows their text and definition. */
void ruby_world_add_symbol(RubyWorld *world, const RubyWorldSymbol *symbol);
const RubyWorldSymbol *ruby_world_symbol(const RubyWorld *world, const void *definition);
const RubyWorldSymbol *ruby_world_method_at(const RubyWorld *world, const void *file, TSPoint start);
const RubyWorldSymbol *ruby_world_method_selection(const RubyWorld *world, const void *file, TSPoint start);
size_t ruby_world_symbol_count(const RubyWorld *world);
const RubyWorldSymbol *ruby_world_symbol_at(const RubyWorld *world, size_t index);
bool ruby_world_has_namespace(const RubyWorld *world, StrView name);
RubyWorldMatches ruby_world_group(const RubyWorld *world, RubyWorldGroup group, StrView name);
Str ruby_world_resolve(const RubyWorld *world, StrView name, const StrView *nesting, size_t count);
StrList ruby_world_ancestors(const RubyWorld *world, StrView name);
RubyWorldMatches ruby_world_methods(const RubyWorld *world, StrView owner, bool singleton, const StrView *name);
RubyWorldMatches ruby_world_methods_named(const RubyWorld *world, StrView name);
RubyWorldMatches ruby_world_public_methods(const RubyWorld *world);
void ruby_world_matches_free(RubyWorldMatches *matches);

#ifdef __cplusplus
}
#endif
#endif
