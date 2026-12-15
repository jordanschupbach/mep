#ifndef MEP_MAXIMA_FORMAT_COMMENTS_H
#define MEP_MAXIMA_FORMAT_COMMENTS_H

#include "maxima_format_source.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct MxFormatComment {
    StrView text;
    int blanks_before;
} MxFormatComment;

typedef ARRAY(MxFormatComment) MxFormatComments;

typedef struct MxFormatStatement {
    MxAstStatement statement;
    MxFormatComments leading, after;
    StrView trailing;
    int blanks_before, blanks_after_leading;
} MxFormatStatement;

typedef struct MxFormatNodeComments {
    MxFormatComments leading;
    bool deep;
} MxFormatNodeComments;

typedef struct MxFormatCommentPlan {
    Arena text;
    ARRAY(MxFormatStatement) statements;
    ARRAY(MxFormatNodeComments) nodes;
    MxFormatComments tail;
} MxFormatCommentPlan;

// Replaces an initialized comment plan. The plan owns its comment spellings.
void mx_format_plan_comments(const MxDocument *doc, const MxFormatLines *lines, MxFormatCommentPlan *out);
void mx_format_comment_plan_free(MxFormatCommentPlan *plan);

#ifdef __cplusplus
}
#endif

#endif
