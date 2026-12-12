#ifndef MEP_LUA_PARSE_H
#define MEP_LUA_PARSE_H

// The Lua 5.4 parser behind mep-lua-lsp (and the tree mep's Lua formatter
// prints). It follows Lua's own llex.c and lparser.c decision for decision,
// so that what it accepts, and the first error it reports on what it does
// not, are `luac -p`'s -- same message, same "near" token, same line:
//
//   - the lexer reads numerals, escapes, long brackets and line breaks as
//     llex.c does, and shows a token in a message the way Lua's scanner
//     buffer holds it ("near '\"abc'" for an unfinished string);
//   - the parser makes the same checks at the same moments: `goto` and
//     labels, `<const>`/`<close>`, `...` outside a vararg function, the
//     200-locals / 255-upvalues limits, assignment to a call ("syntax
//     error"), and reports a line as `ls->linenumber` would be then.
//
// It also resolves every name the way the compiler does (locals, upvalues
// through enclosing functions, else a global), which is what the server's
// lints and navigation are built on.
//
// Unlike luac it does not stop at the first error: after a syntax error it
// skips to the next statement and goes on, so an editor keeps an outline,
// completion and navigation in a half-typed file. Only the first error is
// Lua's; LuaParseResult.first_error_offset says where that was.
//
// Offsets are bytes into the source; lines are 1-based like Lua's.
//
// The whole tree (nodes, variables, strings, lists) lives in the result's
// arena: lua_parse_result_free releases it in one go. Strings are StrViews
// into that arena (a String node's `value` may hold NUL bytes).

#include <stdbool.h>
#include <stddef.h>

#include "base/array.h"
#include "base/mem.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct LuaNode LuaNode;
typedef struct LuaVar LuaVar;
typedef struct LuaFuncBody LuaFuncBody;

typedef enum LuaKind {
    // expressions
    LP_NIL, LP_TRUE, LP_FALSE, LP_VARARG, LP_NUMBER, LP_STRING, LP_FUNCTION, LP_TABLE, LP_BINARY, LP_UNARY, LP_PAREN,
    LP_NAME,     // a variable: `var` is the local it resolves to, null for a global
    LP_INDEX,    // obj[key]
    LP_FIELD,    // obj.name
    LP_CALL,     // fn(args) / fn"s" / fn{...}; method: obj:name(args)
    // statements
    LP_LOCAL, LP_ASSIGN, LP_CALL_STAT, LP_DO, LP_WHILE, LP_REPEAT, LP_IF, LP_NUM_FOR, LP_GEN_FOR, LP_FUNCTION_STAT,
    LP_LOCAL_FUNCTION, LP_RETURN, LP_BREAK, LP_GOTO, LP_LABEL, LP_EMPTY,
    LP_ERROR,    // what was skipped after a syntax error
} LuaKind;

typedef enum LuaArgStyle { LP_ARGS_PARENS, LP_ARGS_STRING, LP_ARGS_TABLE } LuaArgStyle;

typedef ARRAY(LuaNode *) LuaNodeList;
typedef ARRAY(LuaVar *) LuaVarList;

typedef enum LuaFieldKind { LP_FIELD_POSITIONAL, LP_FIELD_NAMED, LP_FIELD_KEYED } LuaFieldKind;

typedef struct LuaTableField {
    LuaFieldKind kind;
    StrView name;                 // Named
    int name_start, name_end;
    LuaNode *key;                 // Keyed: [key]
    LuaNode *value;
    int start, end;
    char sep;                     // the ',' or ';' after the field, 0 for none
} LuaTableField;

typedef ARRAY(LuaTableField) LuaTableFieldList;

typedef struct LuaBlock {
    LuaNodeList stats;
    int start, end;
} LuaBlock;

struct LuaFuncBody {
    LuaVarList params;            // includes the implicit `self` of a method first
    bool is_method;
    bool vararg;
    int open_paren, close_paren;
    LuaBlock body;
    int end_kw;                   // the `end` offset (-1 before it is read)
    int line, last_line;          // linedefined / lastlinedefined
};

typedef struct LuaIfClause {
    LuaNode *cond;                // null for `else`
    LuaBlock body;
    int kw;                       // offset of if/elseif/else
} LuaIfClause;

typedef ARRAY(LuaIfClause) LuaIfClauseList;

struct LuaNode {
    LuaKind kind;
    int start, end;               // byte range
    int line;                     // line of the first token
    StrView text;                 // Name: the name; Number: as written; String: as written; Binary/Unary: operator;
                                  // Field/method Call: the field name; Goto/Label: the label
    StrView value;                // String: the value (escapes processed)
    int name_start, name_end;     // Field / method Call / Goto / Label: where the name is written
    LuaVar *var;                  // Name: its local (null: global)
    bool is_write;                // Name: an assignment target
    bool custom_env;              // Name (global): a local `_ENV` is in scope, so it indexes that table

    LuaNode *a;                   // Binary lhs / Unary operand / Paren inner / Index,Field,Call object / NumFor start
    LuaNode *b;                   // Binary rhs / Index key / NumFor limit / Repeat cond / While cond
    LuaNode *c;                   // NumFor step
    LuaNodeList list;             // Call args / Local,Assign,Return,GenFor exprs
    LuaNodeList targets;          // Assign targets; FunctionStat: the name path (Name then Fields)
    LuaVarList vars;              // Local / NumFor / GenFor / LocalFunction
    LuaArgStyle args;
    bool method;                  // Call with ':'; FunctionStat `a:b`
    LuaTableFieldList fields;
    LuaFuncBody *func;            // Function / FunctionStat / LocalFunction
    LuaBlock block;               // Do / While / Repeat / NumFor / GenFor body
    LuaIfClauseList clauses;
    bool semicolon;               // Return followed by ';'
    int open, close;              // Paren / Table / Call-paren / Index brackets offsets (-1: none)
};

typedef enum LuaVarKind { LP_VAR_LOCAL, LP_VAR_PARAM, LP_VAR_SELF, LP_VAR_FOR, LP_VAR_LOCAL_FUNCTION } LuaVarKind;
typedef enum LuaVarAttrib { LP_ATTRIB_NONE, LP_ATTRIB_CONST, LP_ATTRIB_CLOSE } LuaVarAttrib;

struct LuaVar {
    LuaVarKind kind;
    LuaVarAttrib attrib;
    StrView name;
    int start, end;               // where it is declared (Self: the method name's span)
    LuaNode *decl;                // the Local / LocalFunction / For / Function node that declares it
    LuaFuncBody *owner;           // the function whose local it is (null: the main chunk)
    LuaNodeList reads;
    LuaNodeList writes;           // assignments after the declaration
    LuaNodeList upvalue_uses;     // reads/writes from inside a nested function
    int scope_start, scope_end;   // where the name is visible
    LuaVar *shadows;              // an outer variable of the same name visible at the declaration
};

typedef struct LuaComment {
    int start, end;
    bool block;                   // --[[ ]]
    int line;
} LuaComment;

typedef ARRAY(LuaComment) LuaCommentList;

typedef struct LuaParseError {
    int line;                     // Lua's line
    int start, end;               // the range to underline
    StrView message;              // without "file:line: "
    StrView code;                 // syntax-error, goto, const-assign, limit, ...
} LuaParseError;

typedef ARRAY(LuaParseError) LuaParseErrorList;

typedef struct LuaParseResult {
    LuaBlock chunk;
    LuaParseErrorList errors;     // errors[0] (when present) is what luac reports; later ones are guesses
    bool has_error;
    int first_error_offset;       // where Lua stopped: analysis after this point is on a repaired tree (-1: none)
    LuaCommentList comments;
    LuaVarList vars;              // every local, in declaration order
    LuaNodeList globals;          // every Name that resolved to a global
    int shebang_end;              // a first line starting with '#' (skipped, as luaL_loadfile does)
    Arena arena;                  // owns everything above
} LuaParseResult;

/** @brief Parses a Lua chunk. Never fails: errors are in the result. Free it with lua_parse_result_free. */
LuaParseResult *lua_parse(StrView src);
void lua_parse_result_free(LuaParseResult *r);

/** @brief Appends "file:line: message", as luac prints it after "luac: ". */
void lua_parse_format_error(Str *out, StrView chunkname, const LuaParseError *e);

bool lua_parse_is_reserved(StrView s);

#ifdef __cplusplus
}
#endif

#endif  // MEP_LUA_PARSE_H
