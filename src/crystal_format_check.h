#pragma once
#include "crystal_parser.h"

typedef struct {
    CrAst ast;
    CrNode *root;
    CrStrings comments;
    CrError error;
    StrView source;
} CrChecked;

// Source must remain live until the comparison finishes. Free ast.arena afterwards.
CrChecked cr_parse_for_check(StrView source, bool comments);
bool cr_same_program(const CrChecked *before, const CrChecked *after);
bool cr_same_comments(CrStrings before, CrStrings after);
