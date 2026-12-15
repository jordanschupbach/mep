#ifndef MEP_C_FORMAT_INDENT_LIST_H
#define MEP_C_FORMAT_INDENT_LIST_H

#include "c_format_indent_scope.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CFmtListColumns {
    unsigned columns, width, rows;
    ARRAY(unsigned) sizes;
} CFmtListColumns;

typedef struct CFmtIndentList {
    ARRAY(const void *) commas;
    ARRAY(unsigned) lengths;
    ARRAY(CFmtListColumns) formats;
    bool nested;
} CFmtIndentList;

typedef struct CFmtListPlacement {
    void *context;
    CFmtIndentDescribe describe;
    const void *(*next)(void *context);
    unsigned (*advance)(void *context, bool newline, unsigned extra_spaces);
    unsigned column, column_limit;
} CFmtListPlacement;

void cfmt_indent_list_free(CFmtIndentList *list);
void cfmt_indent_list_comma(CFmtIndentList *list, const void *token);
void cfmt_indent_list_measure(CFmtIndentList *list, CFmtIndentDescribe describe,
                              const void *opener, unsigned limit);
void cfmt_indent_list_start(const CFmtIndentList *list, CFmtIndentFrame *frame);
unsigned cfmt_indent_list_place(const CFmtIndentList *list, const CFmtListPlacement *placement);

#ifdef __cplusplus
}
#endif

#endif
