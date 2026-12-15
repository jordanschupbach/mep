#ifndef MEP_BASH_LSP_INDEX_SCAN_H
#define MEP_BASH_LSP_INDEX_SCAN_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct BashIndexArithmeticRef {
    size_t start;
    StrView name;
    bool assigned;
} BashIndexArithmeticRef;

typedef struct BashIndexScopes BashIndexScopes;

typedef struct BashIndexVarInfo {
#ifdef __cplusplus
    bool array = false, scalar = false, readonly = false, exported = false, nameref = false, integer = false;
#else
    bool array, scalar, readonly, exported, nameref, integer;
#endif
} BashIndexVarInfo;

BashIndexScopes *bash_index_scopes_new(void);
void bash_index_scopes_free(BashIndexScopes *scopes);
void bash_index_add_local(BashIndexScopes *scopes, const void *function, StrView name);
bool bash_index_has_local(const BashIndexScopes *scopes, const void *function, StrView name);
void bash_index_merge_var(BashIndexScopes *scopes, const void *scope, StrView name, BashIndexVarInfo flags);
const BashIndexVarInfo *bash_index_find_var(const BashIndexScopes *scopes, const void *scope, StrView name);

typedef enum BashIndexBuiltin {
    BASH_INDEX_OTHER, BASH_INDEX_DECLARATION, BASH_INDEX_READ, BASH_INDEX_MAPFILE, BASH_INDEX_GETOPTS,
    BASH_INDEX_PRINTF, BASH_INDEX_WAIT, BASH_INDEX_UNSET, BASH_INDEX_EVAL, BASH_INDEX_SOURCE, BASH_INDEX_SET,
    BASH_INDEX_COMPLETE, BASH_INDEX_TRAP, BASH_INDEX_TEST, BASH_INDEX_LET,
} BashIndexBuiltin;

BashIndexBuiltin bash_index_builtin(StrView name);
bool bash_index_errexit_option(StrView word, StrView next);

typedef struct BashIndexDeclaration {
    bool local, array, associative, readonly, exported, nameref, integer, functions, print;
} BashIndexDeclaration;

typedef enum BashIndexOperandKind {
    BASH_INDEX_OPERAND_NAME, BASH_INDEX_OPERAND_END_OPTIONS, BASH_INDEX_OPERAND_OPTION,
    BASH_INDEX_OPERAND_SKIP_VALUE, BASH_INDEX_OPERAND_ARRAY, BASH_INDEX_OPERAND_CALLBACK,
} BashIndexOperandKind;

typedef struct BashIndexShebang {
    bool present, posix, errexit;
} BashIndexShebang;

BashIndexDeclaration bash_index_declaration(StrView command, bool in_function);
void bash_index_declaration_option(BashIndexDeclaration *declaration, StrView word);
BashIndexOperandKind bash_index_read_operand(StrView word, bool names, bool has_next);
BashIndexOperandKind bash_index_mapfile_operand(StrView word, bool has_next);
BashIndexShebang bash_index_shebang(StrView line);

void bash_index_string_refs(StrView text, void (*visit)(void *context, StrView name), void *context);
bool bash_index_arithmetic_ref(StrView text, size_t *cursor, BashIndexArithmeticRef *out);
bool bash_index_is_plain_literal(StrView text);
StrView bash_index_option_letters(StrView text);
int bash_index_first_nonblank(StrView line);
bool bash_index_known_variable(StrView name);

#ifdef __cplusplus
}
#endif

#endif
