#ifndef MEP_GIT_ODB_H
#define MEP_GIT_ODB_H

// The object database: loose objects and packfiles (.idx v1/v2, OFS/REF
// deltas), plus alternates. Internal to mep::git (a repo owns one).

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/str.h"
#include "git/git.h"

#ifdef __cplusplus
extern "C" {
#endif

GitOdb *git_odb_new(StrView objects_dir);
void git_odb_free(GitOdb *odb);
/** @brief `data` replaced. */
bool git_odb_read(GitOdb *odb, const GitOid *oid, GitObjType *type, Str *data);
bool git_odb_has(GitOdb *odb, const GitOid *oid);
bool git_odb_write_loose(GitOdb *odb, GitObjType type, StrView data, GitOid *out, Str *err);
uint64_t git_odb_approx_count(GitOdb *odb);
// All object ids starting with the hex prefix (stops after `limit`); replaces `out`.
void git_odb_find_prefix(GitOdb *odb, StrView hex, GitOids *out, size_t limit);
// Longest common hex-prefix length between `oid` and any *other* object.
int git_odb_max_common_prefix(GitOdb *odb, const GitOid *oid);
void git_odb_reload(GitOdb *odb);

#ifdef __cplusplus
}
#endif

#endif  // MEP_GIT_ODB_H
