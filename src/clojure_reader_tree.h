#ifndef MEP_CLOJURE_READER_TREE_H
#define MEP_CLOJURE_READER_TREE_H

#include "base/array.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum CljNodeKind {
    CLJ_NODE_ERROR,
    CLJ_NODE_SYMBOL,
    CLJ_NODE_KEYWORD,
    CLJ_NODE_NUMBER,
    CLJ_NODE_STRING,
    CLJ_NODE_CHARACTER,
    CLJ_NODE_REGEX,
    CLJ_NODE_NIL,
    CLJ_NODE_BOOL,
    CLJ_NODE_SYMBOLIC_VALUE,
    CLJ_NODE_LIST,
    CLJ_NODE_VECTOR,
    CLJ_NODE_MAP,
    CLJ_NODE_SET,
    CLJ_NODE_FN,
    CLJ_NODE_QUOTE,
    CLJ_NODE_SYNTAX_QUOTE,
    CLJ_NODE_UNQUOTE,
    CLJ_NODE_UNQUOTE_SPLICING,
    CLJ_NODE_DEREF,
    CLJ_NODE_VAR,
    CLJ_NODE_READ_EVAL,
    CLJ_NODE_READ_COND,
    CLJ_NODE_READ_COND_SPLICING,
    CLJ_NODE_NS_MAP,
    CLJ_NODE_TAGGED,
} CljNodeKind;

typedef struct CljNodeView {
    CljNodeKind kind;
    StrView text, ns, name;
    bool auto_resolve;
    const int *kids;
    size_t count;
} CljNodeView;

typedef CljNodeView (*CljGetNode)(const void *ctx, int index);
typedef ARRAY(int) CljNodeIndices;

typedef struct CljEntryHooks {
    void *ctx;
    CljGetNode get;
    Str (*printed)(void *ctx, int index);
    void (*error)(void *ctx, int index, const char *code, StrView message);
} CljEntryHooks;

CljNodeIndices clj_effective_kids(const void *ctx, CljGetNode get, int index);
bool clj_check_feature(const CljEntryHooks *hooks, int parent, int child);
void clj_check_entries(const CljEntryHooks *hooks, int index);

#ifdef __cplusplus
}
#endif
#endif
