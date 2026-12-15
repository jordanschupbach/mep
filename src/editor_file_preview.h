#ifndef MEP_EDITOR_FILE_PREVIEW_H
#define MEP_EDITOR_FILE_PREVIEW_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

struct EditorState;

typedef struct FilePreviewImage {
    Str rgba, info;
    int width, height;
} FilePreviewImage;

typedef bool (*FilePreviewReadPrefix)(const char *path, char *buffer, size_t capacity, size_t *length);

const char *editor_file_preview_kind(const char *path, FilePreviewReadPrefix read_prefix);

/* Writes pixels and information into a zero-initialized result. */
void editor_file_preview_decode(const struct EditorState *editor, const char *path, FilePreviewImage *result);
void editor_file_preview_image_free(FilePreviewImage *result);

#ifdef __cplusplus
}
#endif

#endif
