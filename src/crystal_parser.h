#pragma once
// Port of the Crystal 1.19 compiler's syntax/parser.cr (Apache-2.0).
#include "crystal_ast.h"
#include "crystal_parse_operator.h"
typedef enum { CR_MODE_Normal, CR_MODE_Lib, CR_MODE_LibStructOrUnion, CR_MODE_Enum } CrParseMode;
typedef ARRAY(CrStrings) CrScopes;
typedef struct {
    CrNode *root;
    bool ok;
    StrView error;
    int error_line, error_column;
    CrStrings warnings;
} CrParseResult;
typedef struct {
    StrView name;
    CrLocation location;
} CrUnclosed;
typedef struct CrParser {
    CrLexer lex;
    CrAst *ast;
    StrView filename;
    CrScopes var_scopes;
    ARRAY(CrUnclosed) unclosed_stack;
    bool calls_super, calls_initialize, calls_previous_def, uses_block_arg;
    bool is_macro_def, assigns_special_var;
    int def_nest, fun_nest, type_nest;
    bool is_constant_assignment;
    ARRAY(CrLocation) call_args_start_locations;
    int temp_arg_count;
    bool in_macro_expression;
    int stop_on_yield;
    bool inside_c_struct, wants_doc;
    int no_type_declaration;
    bool consuming_heredocs, inside_interpolation, stop_on_do;
    CrStrings assigned_vars;
    bool has_visibility;
    CrVisibility visibility;
    bool has_block_arg_name;
    StrView block_arg_name;
    int block_arity;
} CrParser;

void cr_parser_init(CrParser *p, CrAst *ast, StrView src);
CrNode *cr_parse_mode(CrParser *p, CrParseMode mode);
CrParseResult cr_parse(CrAst *ast, StrView src, StrView filename);
