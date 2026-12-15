#ifndef MEP_C_FORMAT_BRANCHES_H
#define MEP_C_FORMAT_BRANCHES_H

#include "base/array.h"
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CFmtBranchLevel {
    int selected, count;
} CFmtBranchLevel;

typedef struct CFmtBranches {
    ARRAY(CFmtBranchLevel) levels;
    ARRAY(int) chain;
    ARRAY(bool) unreachable;
    int level;
} CFmtBranches;

// Reset before each run, including the first. Retains branch selections and counts.
void cfmt_branches_reset_run(CFmtBranches *branches);
void cfmt_branches_start(CFmtBranches *branches, bool unreachable);
void cfmt_branches_alternative(CFmtBranches *branches);
void cfmt_branches_end(CFmtBranches *branches);
bool cfmt_branches_unreachable(const CFmtBranches *branches);
size_t cfmt_branches_estimate(const CFmtBranches *branches);
bool cfmt_branches_next_run(CFmtBranches *branches);
void cfmt_branches_free(CFmtBranches *branches);

#ifdef __cplusplus
}
#endif

#endif
