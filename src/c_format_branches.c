#include "c_format_branches.h"

#include <stdint.h>

void cfmt_branches_reset_run(CFmtBranches *branches)
{
    branches->level = -1;
    array_clear(&branches->chain);
    array_clear(&branches->unreachable);
}

bool cfmt_branches_unreachable(const CFmtBranches *branches)
{
    return branches->unreachable.len && array_last(&branches->unreachable);
}

static void push_branch(CFmtBranches *branches, bool skipped)
{
    bool unreachable = skipped || cfmt_branches_unreachable(branches);
    array_push(&branches->unreachable, unreachable);
}

void cfmt_branches_start(CFmtBranches *branches, bool unreachable)
{
    size_t level = (size_t)++branches->level;
    if (level == branches->levels.len) array_push(&branches->levels, ((CFmtBranchLevel){0}));
    array_push(&branches->chain, unreachable ? -1 : 0);
    push_branch(branches, unreachable || branches->levels.items[level].selected > 0);
}

void cfmt_branches_alternative(CFmtBranches *branches)
{
    if (branches->level == -1) cfmt_branches_start(branches, true);
    if (branches->unreachable.len) --branches->unreachable.len;
    if (branches->chain.len) ++array_last(&branches->chain);
    bool skipped = branches->level >= 0 && branches->chain.len &&
                   branches->levels.items[branches->level].selected != array_last(&branches->chain);
    push_branch(branches, skipped);
}

void cfmt_branches_end(CFmtBranches *branches)
{
    if (branches->level >= 0 && branches->chain.len) {
        CFmtBranchLevel *level = &branches->levels.items[branches->level];
        int count = array_last(&branches->chain) + 1;
        if (count > level->count) level->count = count;
    }
    if (branches->level >= 0) --branches->level;
    if (branches->chain.len) --branches->chain.len;
    if (branches->unreachable.len) --branches->unreachable.len;
}

size_t cfmt_branches_estimate(const CFmtBranches *branches)
{
    size_t predicted = 1;
    for (size_t i = 0; i < branches->levels.len && predicted < (UINT64_C(1) << 40); ++i) {
        int count = branches->levels.items[i].count;
        size_t choices = count > 0 ? (size_t)count : 1;
        if (predicted > SIZE_MAX / choices) return SIZE_MAX;
        predicted *= choices;
    }
    return predicted;
}

bool cfmt_branches_next_run(CFmtBranches *branches)
{
    while (branches->levels.len) {
        CFmtBranchLevel *last = &array_last(&branches->levels);
        if (last->selected + 1 < last->count) {
            ++last->selected;
            return true;
        }
        --branches->levels.len;
    }
    return false;
}

void cfmt_branches_free(CFmtBranches *branches)
{
    array_free(&branches->levels);
    array_free(&branches->chain);
    array_free(&branches->unreachable);
    branches->level = -1;
}
