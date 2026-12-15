#ifndef MEP_RUBY_LSP_SOURCE_H
#define MEP_RUBY_LSP_SOURCE_H

#include "base/array.h"
#include "base/str.h"
#include <tree_sitter/api.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    RUBY_PARAM_REQ,
    RUBY_PARAM_OPT,
    RUBY_PARAM_REST,
    RUBY_PARAM_KEY_REQ,
    RUBY_PARAM_KEY,
    RUBY_PARAM_KEY_REST,
    RUBY_PARAM_BLOCK,
    RUBY_PARAM_FORWARD,
    RUBY_PARAM_DESTRUCTURED,
} RubyParamKind;

typedef struct {
    Str name, def;
    RubyParamKind kind;
} RubyParam;

typedef ARRAY(RubyParam) RubyParams;
typedef struct {
    RubyParamKind kind;
    StrView name, value;
} RubyParamView;

typedef struct YardDoc YardDoc;

typedef struct {
    StrView text;
    bool comment;
} RubySourceLine;

typedef struct {
    StrView text;
    ARRAY(RubySourceLine) lines;
} RubySource;

typedef struct {
    StrView name;
    TSNode location;
    bool relative, conditional;
} RubySourceRequire;

typedef struct {
    ARRAY(RubySourceRequire) required_files;
    ARRAY(TSNode) load_paths;
} RubyDependencies;

RubySource ruby_source_init(StrView text, TSNode root);
void ruby_source_free(RubySource *source);
YardDoc *ruby_source_doc_above(const RubySource *source, size_t row);
RubyParams ruby_source_node_params(StrView source, TSNode node);
RubyDependencies ruby_source_dependencies(StrView source, TSNode root);
void ruby_source_dependencies_free(RubyDependencies *dependencies);
StrList ruby_source_cmd_paths(const RubySource *source);

TSTree *ruby_lsp_parse_tree(StrView text);
RubyParams ruby_lsp_parse_params(StrView text);
void ruby_lsp_params_free(RubyParams *params);
Str ruby_lsp_param_label(RubyParamKind kind, StrView name, StrView value);
Str ruby_lsp_signature(StrView name, const RubyParamView *params, size_t count);
bool ruby_lsp_magic_comment(StrView body);

#ifdef __cplusplus
}
#endif
#endif
