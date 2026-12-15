#ifndef MEP_CPP_PP_DIRECTIVE_H
#define MEP_CPP_PP_DIRECTIVE_H

#include "cpp_pp_condition.h"
#include "cpp_pp_expand.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CppPpDirective {
    CppPpDirectiveKind kind;
    CppLexPos start, end;
    int end_line, depth, end_directive_line;
    size_t body_start, next;
    StrView name;
    Str header;
    ARRAY(StrView) params;
    bool angled, function_like, variadic, active, certain;
} CppPpDirective;

// start identifies the opening hash. Name and parameter views borrow token spellings.
void cpp_pp_read_directive(CppPpDirective *out, const CppPpExpandToken *tokens, size_t count, size_t start);
void cpp_pp_directive_free(CppPpDirective *directive);

typedef bool (*CppPpIsDefined)(void *context, StrView name);
// Resolve defined operands before expansion. A branch already taken still consumes expansion budget.
bool cpp_pp_directive_condition(CppPpExpansion *expansion, const CppPpExpandToken *tokens, size_t count,
                                CppPpIsDefined is_defined, bool evaluate, bool *certain);

// if_index points to the opening directive; group_line tracks the current branch.
typedef struct CppPpGroup {
    bool parent_active, taken, active, certain;
    size_t if_index;
    int group_line;
} CppPpGroup;
typedef ARRAY(CppPpGroup) CppPpGroups;

bool cpp_pp_groups_active(const CppPpGroups *groups);
bool cpp_pp_groups_certain(const CppPpGroups *groups);
CppPpGroup *cpp_pp_group_open(CppPpGroups *groups, size_t if_index, int line, bool value, bool certain);
void cpp_pp_group_advance(CppPpGroup *group, int line, bool value, bool certain);

#ifdef __cplusplus
}
#endif
#endif
