#ifndef MEP_PYTHON_NODE_QUERIES_H
#define MEP_PYTHON_NODE_QUERIES_H

#include "python_nodes.h"
#include "python_lexer.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const PyNode *owner;
    StrView name;
    PythonPosition pos;
    int end_col;
    bool found, is_attribute;
} PythonNameHit;

// The returned name borrows storage from the tree.
PythonNameHit python_node_name_at(const PyNode *node, PyPos pos);
bool python_cursor_in_text(const PyNode *module, const PythonLexResult *lex, PythonPosition pos);
const PythonToken *python_cursor_keyword(const PythonTokens *tokens, PythonPosition pos);
bool python_node_in_interpolation(const PyNode *node, PyPos pos);
const PyNode *python_node_receiver_at_dot(const PyNode *node, PyPos dot);

#ifdef __cplusplus
}
#endif
#endif
