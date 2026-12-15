#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "editor_activity.h"

#include "base/mem.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

bool editor_activity_org_path(StrView path) {
    return sv_ends_with(path, SV_LIT(".org"));
}

static void append_plain_item(OrgDocTodoItemArray *items, StrView line) {
    if (line.len < 2 || !isdigit((unsigned char)line.ptr[0]) || line.ptr[1] != '|') return;
    OrgDocTodoItem item;
    org_todo_item_init(&item);
    item.done = line.ptr[0] == '1';
    item.text = str_from(sv_tail(line, 2));
    array_push(items, item);
}

void editor_activity_load_plain(const char *path, OrgDocTodoItemArray *items) {
    FILE *file = fopen(path, "r");
    if (!file) return;
    Str line = {0};
    int c;
    while ((c = fgetc(file)) != EOF) {
        if (c == '\n') {
            append_plain_item(items, str_view(&line));
            str_clear(&line);
        } else {
            str_push(&line, (char)c);
        }
    }
    append_plain_item(items, str_view(&line));
    str_free(&line);
    fclose(file);
}

void editor_activity_save_plain(const char *path, const OrgDocTodoItem *items, size_t count) {
    FILE *file = fopen(path, "w");
    if (!file) return;
    for (size_t i = 0; i < count; ++i) {
        const Str *text = &items[i].text;
        if (fputs(items[i].done ? "1|" : "0|", file) == EOF ||
            fwrite(str_cstr(text), 1, text->len, file) != text->len || fputc('\n', file) == EOF) break;
    }
    fclose(file);
}

bool editor_activity_failure_line(StrView line) {
    for (size_t i = 0; i + 4 <= line.len; ++i)
        if (sv_eq_ignore_ascii_case(sv_sub(line, i, 4), SV_LIT("fail"))) return true;
    return false;
}

void editor_activity_clock_status(const StrView *lines, size_t count, EditorActivityClock *out) {
    out->line = -1;
    OrgDocOpenClock clock;
    org_open_clock_init(&clock);
    org_find_open_clock(lines, count, &clock);
    if (clock.line >= 0 && clock.headline_line >= 0 && (size_t)clock.headline_line < count) {
        out->line = clock.headline_line;
        out->start_ts = str_from(str_view(&clock.start_ts));
        int year, month, day, hour, minute;
        if (org_parse_clock_timestamp(str_view(&clock.start_ts), &year, &month, &day, &hour, &minute)) {
            struct tm time = {.tm_year = year - 1900, .tm_mon = month - 1, .tm_mday = day,
                              .tm_hour = hour, .tm_min = minute, .tm_isdst = -1};
            out->start_epoch = (long long)mktime(&time);
        }

        OrgDocOutline outline;
        org_outline_init(&outline);
        org_parse_outline(lines, count, &outline);
        StrView title = lines[out->line];
        for (size_t i = 0; i < outline.headlines.len; ++i) {
            const OrgDocHeadline *headline = &outline.headlines.items[i];
            if (headline->line_start == out->line) {
                title = str_view(&headline->title);
                break;
            }
        }
        out->title = str_from(title);
        org_outline_free(&outline);
    }
    org_open_clock_free(&clock);
}

void editor_activity_clock_free(EditorActivityClock *clock) {
    str_free(&clock->start_ts);
    str_free(&clock->title);
}

bool editor_activity_write_lines(const char *path, const StrView *lines, size_t count) {
    FILE *file = fopen(path, "wb");
    if (!file) return false;
    bool ok = true;
    for (size_t i = 0; i < count; ++i) {
        if ((lines[i].len && fwrite(lines[i].ptr, 1, lines[i].len, file) != lines[i].len) ||
            fputc('\n', file) == EOF) {
            ok = false;
            break;
        }
    }
    return fclose(file) == 0 && ok;
}

int editor_activity_edit(EditorActivityEdit edit, const StrView *lines, size_t count,
                         int row, int delta, StrView text, StrList *out) {
    int result = row;
    switch (edit) {
        case EDITOR_ACTIVITY_CLOCK_START:
            org_clock_start_lines(lines, count, row, text, out);
            break;
        case EDITOR_ACTIVITY_CLOCK_STOP:
            result = -1;
            org_clock_stop_lines(lines, count, text, &result, out);
            return result;
        case EDITOR_ACTIVITY_RETITLE:
            org_todo_list_retitle(lines, count, row, text, out);
            break;
        case EDITOR_ACTIVITY_ARCHIVE:
            org_todo_list_archive(lines, count, row, out);
            break;
        case EDITOR_ACTIVITY_MOVE:
            org_todo_list_move(lines, count, row, delta, &result, out);
            break;
    }
    if (out->len != count) return result;
    for (size_t i = 0; i < count; ++i)
        if (!sv_eq(lines[i], str_view(&out->items[i]))) return result;
    return -1;
}

static StrView *borrow_lines(const StrList *lines) {
    StrView *views = lines->len ? xcalloc(lines->len, sizeof(*views)) : NULL;
    for (size_t i = 0; i < lines->len; ++i) views[i] = str_view(&lines->items[i]);
    return views;
}

static bool lines_changed(const StrView *before, size_t count, const StrList *after) {
    if (count != after->len) return true;
    for (size_t i = 0; i < count; ++i)
        if (!sv_eq(before[i], str_view(&after->items[i]))) return true;
    return false;
}

void editor_activity_todo_load(const struct EditorState *editor, const char *path, OrgDocTodoItemArray *items) {
    if (!editor_activity_org_path(sv_from_cstr(path))) {
        editor_activity_load_plain(path, items);
        return;
    }
    StrList lines = {0};
    if (editor_activity_read_path(editor, path, &lines)) {
        StrView *views = borrow_lines(&lines);
        org_todo_list_items(views, lines.len, items);
        free(views);
    }
    strlist_free(&lines);
}

void editor_activity_todo_save(struct EditorState *editor, const char *path, const OrgDocTodoItemArray *items) {
    if (!editor_activity_org_path(sv_from_cstr(path))) {
        editor_activity_save_plain(path, items->items, items->len);
        return;
    }
    StrList before = {0}, after = {0};
    bool existed = editor_activity_read_path(editor, path, &before);
    StrView *views = borrow_lines(&before);
    org_todo_list_apply(views, before.len, items->items, items->len, &after);
    if (!existed || lines_changed(views, before.len, &after)) editor_activity_write_path(editor, path, &after);
    free(views);
    strlist_free(&after);
    strlist_free(&before);
}

void editor_activity_clock_read(const struct EditorState *editor, const char *path, EditorActivityClock *clock) {
    clock->line = -1;
    if (!editor_activity_org_path(sv_from_cstr(path))) return;
    StrList lines = {0};
    if (editor_activity_read_path(editor, path, &lines)) {
        StrView *views = borrow_lines(&lines);
        editor_activity_clock_status(views, lines.len, clock);
        free(views);
    }
    strlist_free(&lines);
}

int editor_activity_edit_path(struct EditorState *editor, const char *path, EditorActivityEdit edit,
                              int row, int delta, StrView text) {
    if (!editor_activity_org_path(sv_from_cstr(path))) return -1;
    StrList before = {0}, after = {0};
    if (!editor_activity_read_path(editor, path, &before)) {
        strlist_free(&before);
        return -1;
    }
    char stamp[32] = {0};
    if (edit == EDITOR_ACTIVITY_CLOCK_START || edit == EDITOR_ACTIVITY_CLOCK_STOP) {
        time_t now = time(NULL);
        struct tm local = {0};
#ifdef _WIN32
        localtime_s(&local, &now);
#else
        localtime_r(&now, &local);
#endif
        strftime(stamp, sizeof(stamp), "%Y-%m-%d %a %H:%M", &local);
        text = sv_from_cstr(stamp);
    }
    StrView *views = borrow_lines(&before);
    int result = editor_activity_edit(edit, views, before.len, row, delta, text, &after);
    if (result >= 0 && !editor_activity_write_path(editor, path, &after)) result = -1;
    free(views);
    strlist_free(&after);
    strlist_free(&before);
    return result;
}
