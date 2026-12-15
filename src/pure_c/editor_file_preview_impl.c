#include "editor.h"
#include "base/fs.h"
#include "editor_file_preview.h"
#include "gfx/platform.h"
#include <stdio.h>

static int64_t file_mtime(const char *path) {
    int64_t timestamp = 0;
    return fs_mtime_ns(path, &timestamp) ? timestamp : 0;
}

static bool read_prefix(const char *path, char *bytes, size_t capacity, size_t *length) {
    FILE *file = fopen(path, "rb");
    if (!file) return false;
    *length = fread(bytes, 1, capacity, file);
    fclose(file);
    return true;
}

Str ed_file_preview_kind(StrView path) {
    Str name = str_from(path);
    Str kind = str_from_cstr(editor_file_preview_kind(str_cstr(&name), read_prefix));
    str_free(&name);
    return kind;
}

void ed_set_file_preview_text(EditorState *e, int anchor_buffer, StrView title, StrView text,
                              const PickerHlSpanList *spans) {
    FilePreview *p = &e->file_preview_;
    p->kind = FILE_PREVIEW_KIND_TEXT;
    p->anchor_buffer = anchor_buffer;
    str_set(&p->title, title);
    str_set(&p->text, text);
    if (spans) ed_picker_span_list_copy(&p->spans, spans);
    else editor_picker_span_list_free(&p->spans);
    str_clear(&p->pending_path);
    p->rgba.len = 0;
    p->w = p->h = 0;
    str_clear(&p->info);
}

void ed_set_file_preview_visual(EditorState *e, int anchor_buffer, StrView title, StrView path) {
    e->file_preview_.anchor_buffer = anchor_buffer;
    str_set(&e->file_preview_.title, title);
    ed_request_file_preview(e, &e->file_preview_, path);
}

void ed_request_file_preview(EditorState *e, FilePreview *p, StrView path) {
    Str name = str_from(path);
    p->kind = FILE_PREVIEW_KIND_IMAGE;
    str_clear(&p->text);
    editor_picker_span_list_free(&p->spans);
    p->rgba.len = 0;
    p->w = p->h = 0;
    str_clear(&p->info);
    p->generation++;
    const PickerPreviewEntry *entry =
        editor_picker_preview_find(&e->file_preview_cache_, str_view(&name), file_mtime(str_cstr(&name)));
    if (entry) {
        array_reserve(&p->rgba, entry->rgba.len);
        if (entry->rgba.len) memcpy(p->rgba.items, entry->rgba.ptr, entry->rgba.len);
        p->rgba.len = entry->rgba.len;
        p->w = entry->width;
        p->h = entry->height;
        str_set(&p->info, str_view(&entry->info));
        str_clear(&p->pending_path);
        str_free(&name);
        return;
    }
    str_free(&p->pending_path);
    p->pending_path = name;
    p->requested_at = gfx_get_time();
}

void ed_clear_file_preview(EditorState *e) {
    FilePreview *p = &e->file_preview_;
    p->kind = FILE_PREVIEW_KIND_NONE;
    p->anchor_buffer = -1;
    str_clear(&p->pending_path);
    p->rgba.len = 0;
    str_clear(&p->text);
    editor_picker_span_list_free(&p->spans);
    p->w = p->h = 0;
    p->generation++;
}

void ed_clear_picker_file_preview(EditorState *e) {
    FilePreview *p = &e->picker_file_preview_;
    if (p->kind == FILE_PREVIEW_KIND_NONE) return;
    unsigned generation = p->generation + 1;
    file_preview_reset(p);
    p->generation = generation;
}

void ed_tick_file_preview(EditorState *e) {
    ed_decode_file_preview(e, &e->file_preview_);
    ed_decode_file_preview(e, &e->picker_file_preview_);
}

void ed_decode_file_preview(EditorState *e, FilePreview *p) {
    if (p->kind != FILE_PREVIEW_KIND_IMAGE || !p->pending_path.len) return;
    if (!editor_picker_preview_due(p->requested_at, gfx_get_time())) return;
    Str path = p->pending_path;
    p->pending_path = (Str){0};
    FilePreviewImage image = {0};
    editor_file_preview_decode(e, str_cstr(&path), &image);
    if (image.rgba.len) {
        editor_picker_preview_add(&e->file_preview_cache_, str_view(&path), file_mtime(str_cstr(&path)),
                                  str_view(&image.rgba), image.width, image.height, str_view(&image.info));
        array_free(&p->rgba);
        p->rgba.len = image.rgba.len;
        p->rgba.cap = image.rgba.cap;
        p->rgba.items = (unsigned char *)str_take(&image.rgba);
    } else {
        p->rgba.len = 0;
    }
    p->w = image.width;
    p->h = image.height;
    str_set(&p->info, str_view(&image.info));
    p->generation++;
    editor_file_preview_image_free(&image);
    str_free(&path);
}
