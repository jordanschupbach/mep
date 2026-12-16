#pragma once
#include "bash_parse.h"
#include "bash_lsp_records.h"
#include "indexed_lsp_text.h"

// The index owns the tree, scoped occurrences and all query results.
typedef struct {
    BashParseResult parse;
    BashStrings lines;
    BashIndexRecords records;
    BashIndexScopes *scopes;
} BashIndex;

BashIndex bash_build_index(StrView source);
void bash_index_free(BashIndex *ix);
bool bash_plain_word(const BashWord *word, StrView *text);
