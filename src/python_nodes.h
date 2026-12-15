#ifndef MEP_PYTHON_NODES_H
#define MEP_PYTHON_NODES_H

#include "base/array.h"
#include "base/mem.h"
#include "base/str.h"

#ifdef __cplusplus
#include "base/cxx_fields.h"
#include <memory>
#define PYTHON_FIELD(cxx, c) cxx
enum class PyNodeKind : int {
#define PYTHON_NODE_KIND(name, native) name,
#include "python_node_kinds.inc"
#undef PYTHON_NODE_KIND
};
#else
#define PYTHON_FIELD(cxx, c) c
typedef enum {
#define PYTHON_NODE_KIND(name, native) PY_NODE_##native,
#include "python_node_kinds.inc"
#undef PYTHON_NODE_KIND
} PyNodeKind;
#endif

typedef struct PyPos {
    int line PYTHON_FIELD(= 0, );
    int col PYTHON_FIELD(= 0, );
} PyPos;

typedef struct PyNode PyNode;
typedef ARRAY(PyNode *) PyNodeArray;

#ifdef __cplusplus
using PyNodeList = mep_cxx::OwnedPtrList<PyNode>;
using PyNodeSlot = mep_cxx::OwnedPtr<PyNode>;
extern "C" {
#endif

void python_node_free(PyNode *node);
void python_node_shift(PyNode *node, int base_line, int base_col);

// Named lists preserve structural roles. Positional operands live in kids.
struct PyNode {
    PyNodeKind kind;
    PyPos start, end;
    PYTHON_FIELD(mep_cxx::StrField, Str) name, str_value;
    PyPos name_pos;
    bool is_async;
    PYTHON_FIELD(PyNodeList, PyNodeArray) kids, targets, body, orelse, finalbody, handlers, decorators, params;
};

#ifdef __cplusplus
}
struct PyNodeDeleter {
    void operator()(PyNode *node) const { python_node_free(node); }
};
using PyNodePtr = std::unique_ptr<PyNode, PyNodeDeleter>;
static_assert(sizeof(PyNodeKind) == sizeof(int));
static_assert(sizeof(PyNodeSlot) == sizeof(PyNode *));
static_assert(sizeof(PyNodeList) == sizeof(PyNodeArray));
static_assert(alignof(PyNodeList) == alignof(PyNodeArray));
#endif

#undef PYTHON_FIELD
#endif
