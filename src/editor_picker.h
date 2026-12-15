#ifndef MEP_EDITOR_PICKER_H
#define MEP_EDITOR_PICKER_H

#include "base/array.h"
#include "base/str.h"

#include <stdbool.h>

#ifdef __cplusplus
#include "base/cxx_fields.h"
#define MEP_PICKER_FIELD(cxx, c) cxx
#else
#define MEP_PICKER_FIELD(cxx, c) c
#endif

// One highlight span over a picker's item display text or its preview
// column (Treesitter-backed syntax highlighting for `/`'s buffer-search
// picker, kBuiltinPickerSources' mep.buffer_search -- see
// Editor::SetPickerPreview and DrawPickerOverlay). `row` is unused (always
// 0) on a PickerItem's own single-line `display`; for the preview column it
// indexes into SplitLines(PickerPreview()) the same way Decoration::row
// indexes into buffer lines. col_start/col_end are byte offsets,
// [col_start, col_end) exclusive, matching Decoration's own convention.
// SidebarWidget and SidebarLine reuse the same shape for per-span colors.
// Pattern 2: a C record; C++ gets value semantics and a string-like field.
typedef struct PickerHlSpan {
#ifdef __cplusplus
    PickerHlSpan();
    ~PickerHlSpan();
    PickerHlSpan(const PickerHlSpan &other);
    PickerHlSpan &operator=(const PickerHlSpan &other);
    PickerHlSpan(PickerHlSpan &&other) noexcept;
    PickerHlSpan &operator=(PickerHlSpan &&other) noexcept;
#endif
    int row;
    int col_start;
    int col_end;
    MEP_PICKER_FIELD(mep_cxx::StrField, Str) hl_group;
    // A background tint in hl_group's colour behind the text, which keeps
    // the colour other spans give it (only the picker preview draws these).
    bool bg;
} PickerHlSpan;

#undef MEP_PICKER_FIELD

typedef ARRAY(PickerHlSpan) PickerHlSpanList;

// One picker entry as Lua hands it over (the editor's own PickerItem is
// still C++): what is shown and matched, what on_select receives, the
// optional primary match text and the highlight spans over `display`.
typedef struct PickerItemRecord {
    Str display, data, key;
    PickerHlSpanList spans;
} PickerItemRecord;

typedef ARRAY(PickerItemRecord) PickerItemRecordList;

#ifdef __cplusplus
extern "C" {
#endif

void editor_picker_span_init(PickerHlSpan *span);
void editor_picker_span_free(PickerHlSpan *span);
void editor_picker_span_copy(PickerHlSpan *span, const PickerHlSpan *source);
void editor_picker_span_move(PickerHlSpan *span, PickerHlSpan *source);
// Frees every span and the list itself.
void editor_picker_span_list_free(PickerHlSpanList *list);
void editor_picker_item_records_free(PickerItemRecordList *list);

typedef struct PickerMatchText {
    StrView display;
    StrView key;
} PickerMatchText;

/* On success, writes query.len byte positions when positions is supplied. */
int editor_picker_fuzzy_score(StrView text, StrView query, int *positions);
/* Writes ranked indices into an output array with count slots. */
size_t editor_picker_rank(const PickerMatchText *items, size_t count, StrView query, size_t *order);

enum { PICKER_PREVIEW_CACHE_SIZE = 16 };

typedef struct PickerPreviewEntry {
    Str path;
    long long mtime;
    Str rgba, info;
    int width, height;
} PickerPreviewEntry;

typedef struct PickerPreviewCache {
    PickerPreviewEntry entries[PICKER_PREVIEW_CACHE_SIZE];
    size_t len;
} PickerPreviewCache;

/* A hit moves the entry to the newest position and returns a borrowed view. */
const PickerPreviewEntry *editor_picker_preview_find(PickerPreviewCache *cache, StrView path, long long mtime);
void editor_picker_preview_add(PickerPreviewCache *cache, StrView path, long long mtime,
                               StrView rgba, int width, int height, StrView info);
void editor_picker_preview_clear(PickerPreviewCache *cache);
bool editor_picker_preview_due(double requested_at, double now);

struct EditorState;

typedef struct PickerInput {
    bool escape, enter, backspace, tab, shift, next, previous;
    char shortcut;
} PickerInput;

typedef struct PickerInputOps {
    bool (*selection)(void *context, StrView *data);
    size_t (*result_count)(void *context);
    int (*next_char)(void *context);
    void (*call_string)(void *context, int reference, StrView text);
    void (*close)(void *context);
    void (*selected)(void *context, int reference, bool present, StrView data);
    void (*unref)(void *context, int reference);
} PickerInputOps;

void editor_picker_input(struct EditorState *state, Str *query, PickerInput input, bool has_lua,
                         const PickerInputOps *ops, void *context);

#ifdef __cplusplus
}

inline PickerHlSpan::PickerHlSpan() { editor_picker_span_init(this); }
inline PickerHlSpan::~PickerHlSpan() { editor_picker_span_free(this); }
inline PickerHlSpan::PickerHlSpan(const PickerHlSpan &other) : PickerHlSpan() { editor_picker_span_copy(this, &other); }
inline PickerHlSpan &PickerHlSpan::operator=(const PickerHlSpan &other) {
    editor_picker_span_copy(this, &other);
    return *this;
}
inline PickerHlSpan::PickerHlSpan(PickerHlSpan &&other) noexcept : PickerHlSpan() { editor_picker_span_move(this, &other); }
inline PickerHlSpan &PickerHlSpan::operator=(PickerHlSpan &&other) noexcept {
    editor_picker_span_move(this, &other);
    return *this;
}
#endif

#endif
