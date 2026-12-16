#ifndef MEP_PYTHON_NODES_H
#define MEP_PYTHON_NODES_H

#include "base/array.h"
#include "base/mem.h"
#include "base/str.h"

typedef enum {
#define PYTHON_NODE_KIND(name, native) PY_NODE_##native,
#include "python_node_kinds.inc"
#undef PYTHON_NODE_KIND
} PyNodeKind;

typedef struct PyPos {
    int line;
    int col;
} PyPos;

typedef struct PyNode PyNode;
typedef ARRAY(PyNode *) PyNodeArray;

void python_node_free(PyNode *node);
void python_node_shift(PyNode *node, int base_line, int base_col);

// Named lists preserve structural roles. Positional operands live in kids.
struct PyNode {
    PyNodeKind kind;
    PyPos start, end;
    Str name, str_value;
    PyPos name_pos;
    bool is_async;
    PyNodeArray kids, targets, body, orelse, finalbody, handlers, decorators, params;
};

#endif
