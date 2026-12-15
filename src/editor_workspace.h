#ifndef MEP_EDITOR_WORKSPACE_H
#define MEP_EDITOR_WORKSPACE_H

#include "editor_layout_state.h"
#include "folds.h"
#include "json.h"

#ifdef __cplusplus
extern "C" {
#endif

struct EditorState;
struct BufferCore;

typedef enum WorkspaceActivation {
    WORKSPACE_NOT_FOUND,
    WORKSPACE_CREATING,
    WORKSPACE_ALREADY_ACTIVE,
    WORKSPACE_ACTIVATED,
} WorkspaceActivation;

int editor_workspace_project_index(const struct EditorState *state, int id);
bool editor_workspace_indices(const struct EditorState *state, int id, size_t *project, size_t *workspace);
WorkspaceActivation editor_workspace_activate(struct EditorState *state, int id, Workspace **workspace);
WorkspaceActivation editor_workspace_activate_project(struct EditorState *state, int id, Project **project);
int editor_workspace_neighbor_id(const Project *project, bool forward);
int editor_workspace_neighbor_project_id(const struct EditorState *state, bool forward);

typedef enum WorkspaceMutation {
    WORKSPACE_MUTATION_OK,
    WORKSPACE_MUTATION_MISSING,
    WORKSPACE_MUTATION_PRIMARY,
    WORKSPACE_MUTATION_CREATING,
    WORKSPACE_MUTATION_MODIFIED,
    WORKSPACE_MUTATION_INVALID_NAME,
    WORKSPACE_MUTATION_DUPLICATE_NAME,
} WorkspaceMutation;

WorkspaceMutation editor_workspace_check_mutation(struct EditorState *state, int id, bool deleting, bool force,
    bool (*modified)(const void *context, int id), const void *context, Workspace **workspace);
WorkspaceMutation editor_workspace_rename(struct EditorState *state, int id, StrView name);
const Workspace *editor_workspace_find_name(const Project *project, StrView name);
bool editor_workspace_delete_at(struct EditorState *state, int id);
bool editor_workspace_reset_layout(struct EditorState *state, int id, Tab *tab);
bool editor_workspace_close_project(struct EditorState *state, int id);

void editor_workspace_worktree_add_args(StrList *args, StrView path, StrView branch, bool attach_existing);
void editor_workspace_worktree_remove_args(StrList *args, StrView path, bool force);

typedef enum WorkspacePathOperation {
    WORKSPACE_PATH_CANONICAL,
    WORKSPACE_PATH_PARENT,
    WORKSPACE_PATH_BASENAME,
} WorkspacePathOperation;

typedef struct WorkspaceDiscoveryOps {
    Str (*path)(StrView value, WorkspacePathOperation operation);
    int (*create)(void *context, Project *project, StrView name, StrView path, StrView branch);
} WorkspaceDiscoveryOps;

typedef enum WorkspaceAdoptResult {
    WORKSPACE_ADOPT_UNMATCHED,
    WORKSPACE_ADOPT_EXISTS,
    WORKSPACE_ADOPT_INVALID_NAME,
    WORKSPACE_ADOPT_CREATE_FAILED,
    WORKSPACE_ADOPT_CREATED,
} WorkspaceAdoptResult;

bool editor_workspace_detect_git(Project *project, int code, StrView output);
bool editor_workspace_finish_add(Workspace *workspace, int code, StrView path, StrView branch);
Str editor_workspace_worktree_error(StrView error, int code, StrView name, bool adding);
bool editor_workspace_worktree_needs_force(StrView error, bool force);
void editor_workspace_discover(struct EditorState *state, Project *project, StrView text, StrView override_dir,
                               const WorkspaceDiscoveryOps *ops, void *context);
WorkspaceAdoptResult editor_workspace_adopt(Project *project, StrView text, StrView request,
    const WorkspaceDiscoveryOps *ops, void *context, Str *path, Str *name, int *id);

typedef struct WorkspaceProjectOps {
    bool (*pristine)(const void *context, const Project *project);
    void (*switch_to)(void *context, int id);
    void (*make_primary)(void *context, Workspace *workspace, StrView root);
    void (*activate)(void *context);
    void (*restore)(void *context, int id, bool layouts);
    void (*detect_git)(void *context, int id);
} WorkspaceProjectOps;

typedef enum WorkspaceProjectCloseResult {
    WORKSPACE_PROJECT_CLOSE_OK,
    WORKSPACE_PROJECT_CLOSE_LAST,
    WORKSPACE_PROJECT_CLOSE_MISSING,
    WORKSPACE_PROJECT_CLOSE_MODIFIED,
    WORKSPACE_PROJECT_CLOSE_CREATING,
} WorkspaceProjectCloseResult;

typedef ARRAY(int) WorkspaceIds;

int editor_workspace_load_project(struct EditorState *state, StrView root, StrView name, bool *restored,
                                 const WorkspaceProjectOps *ops, void *context);
WorkspaceProjectCloseResult editor_workspace_check_project_close(const struct EditorState *state, int id,
    bool force, bool (*modified)(const void *context, int id), const void *context,
    const Project **project, const Workspace **workspace);
void editor_workspace_collect_vanished(const Project *project, bool (*is_directory)(StrView path), WorkspaceIds *out);

typedef struct WorkspaceRestoreSummary {
    int pruned, missing_files, restored_layouts;
    bool any;
} WorkspaceRestoreSummary;

typedef struct WorkspaceProjectRestoreOps {
    void (*folds)(void *context, const JsonValue *workspace, StrView root);
    bool (*is_directory)(void *context, StrView root);
    int (*create)(void *context, Project *project, StrView name, StrView root, StrView branch);
    bool (*layout)(void *context, int workspace, const JsonValue *saved, int *missing_files);
} WorkspaceProjectRestoreOps;

WorkspaceRestoreSummary editor_workspace_restore_project(struct EditorState *state, Project *project,
    const JsonValue *session, bool keep_primary_tabs, bool restore_layouts,
    const WorkspaceProjectRestoreOps *ops, void *context);
bool editor_workspace_persistence_due(struct EditorState *state, double now,
    const struct BufferCore *(*buffer_core)(const struct BufferCore *buffer));

typedef struct WorkspaceSessionBuffer {
    bool file;
    bool terminal;
    bool omit_from_tabs;
    Str path;
} WorkspaceSessionBuffer;

typedef WorkspaceSessionBuffer (*WorkspaceSessionBufferFn)(const void *context, const Workspace *workspace, int id);

typedef struct WorkspaceSavedPane {
    int id;
    StrView kind, file;
    CursorPos cursor;
    int scroll;
    const StrView *tabs;
    size_t tab_count;
} WorkspaceSavedPane;

typedef struct WorkspaceRestoreOps {
    SplitNode *(*new_split)(void *context);
    void (*restore_pane)(void *context, Pane *pane, const WorkspaceSavedPane *saved);
} WorkspaceRestoreOps;

SplitNode *editor_workspace_read_split(const JsonValue *node, const WorkspaceRestoreOps *ops, void *context);
void editor_workspace_scan_files(const JsonValue *node, void (*visit)(void *context, StrView path), void *context);

typedef struct WorkspaceSavedFold {
    int start, end;
    bool closed;
    StrView provider, head, tail, before, after;
} WorkspaceSavedFold;

typedef ARRAY(FoldAnchorC) WorkspaceFoldAnchors;

typedef struct WorkspaceFoldFile {
    Str root;
    FoldList folds;
    WorkspaceFoldAnchors anchors;
} WorkspaceFoldFile;

typedef struct WorkspaceFoldIndex WorkspaceFoldIndex;
typedef void (*WorkspaceFoldVisit)(void *context, StrView path, const WorkspaceFoldFile *file);
typedef bool (*WorkspaceFoldPredicate)(void *context, StrView path);

void editor_workspace_fold_index_free(WorkspaceFoldIndex *index);
WorkspaceFoldFile *editor_workspace_fold_index_put(WorkspaceFoldIndex **index, StrView path);
const WorkspaceFoldFile *editor_workspace_fold_index_get(const WorkspaceFoldIndex *index, StrView path);
void editor_workspace_fold_index_remove(WorkspaceFoldIndex *index, StrView path);
void editor_workspace_fold_index_visit(const WorkspaceFoldIndex *index, WorkspaceFoldVisit visit, void *context);
void editor_workspace_fold_index_prune(WorkspaceFoldIndex *index, WorkspaceFoldPredicate keep, void *context);

void editor_workspace_fold_file_free(WorkspaceFoldFile *file);
void editor_workspace_fold_file_read(WorkspaceFoldFile *file, StrView root, const JsonValue *ranges);
void editor_workspace_fold_file_capture(WorkspaceFoldFile *file, StrView root, const FoldSpan *folds,
                                        size_t count, const StrList *lines);
void editor_workspace_fold_file_write(const WorkspaceFoldFile *file, JsonValue *ranges);
int editor_workspace_fold_file_apply(const WorkspaceFoldFile *file, FoldList *folds, const StrList *lines);

void editor_workspace_write_pane(JsonValue *out, const Workspace *workspace, const Pane *pane,
                                 int buffer, CursorPos cursor, int scroll,
                                 WorkspaceSessionBufferFn lookup, const void *context);
bool editor_workspace_read_fold(const JsonValue *range, WorkspaceSavedFold *fold);

typedef struct WorkspaceSessionOps {
    void (*pane)(const void *context, const Workspace *workspace, const Pane *pane, JsonValue *out);
    void (*folds)(const void *context, const Workspace *workspace, JsonValue *out);
} WorkspaceSessionOps;

void editor_workspace_session(JsonValue *session, int version, const Project *project,
                              const WorkspaceSessionOps *ops, const void *context);
bool editor_workspace_owns_buffer(int workspace, bool primary, int buffer_workspace);
bool editor_workspace_persist_fold(const FoldSpan *fold);
void editor_workspace_append_fold(JsonValue *ranges, const FoldSpan *fold, StrView head, StrView tail,
                                  StrView before, StrView after);
void editor_workspace_append_fold_file(JsonValue *files, StrView path, JsonValue *ranges);

#ifdef __cplusplus
}
#endif

#endif
