#include "editor_sidebar.h"
#include "editor_state.h"

#include <ctype.h>

StrList editor_sidebar_wrap(StrView text, int width) {
    StrList out = STRLIST_INIT;
    Str line = {0};
    for (size_t i = 0; i < text.len;) {
        while (i < text.len && isspace((unsigned char)text.ptr[i])) ++i;
        size_t start = i;
        while (i < text.len && !isspace((unsigned char)text.ptr[i])) ++i;
        if (i == start) break;
        StrView word = sv_sub(text, start, i - start);
        if (line.len && (width <= 0 || line.len + 1 + word.len > (size_t)width)) {
            strlist_push(&out, str_view(&line));
            str_clear(&line);
        }
        if (line.len) str_push(&line, ' ');
        str_append(&line, word);
    }
    if (line.len || !out.len) strlist_push(&out, str_view(&line));
    str_free(&line);
    return out;
}

SidebarStoredSection *editor_sidebar_add_section(SidebarPayload *payload, StrView id, StrView title, bool collapsed) {
    SidebarStoredSection section = {.collapsed = collapsed};
    str_set(&section.id, id);
    str_set(&section.title, title);
    array_push(payload, section);
    return &array_last(payload);
}

SidebarStoredWidget *editor_sidebar_add_widget(SidebarStoredSection *section, const SidebarWidgetView *view) {
    SidebarStoredWidget widget = {
        .on_click_ref = view->on_click_ref, .trailing_on_click_ref = view->trailing_on_click_ref,
        .drag_buffer_id = view->drag_buffer_id, .image_rows = view->image_rows, .wrap_indent = view->wrap_indent,
        .current = view->current, .wrap = view->wrap,
    };
    str_set(&widget.id, view->id);
    str_set(&widget.text, view->text);
    str_set(&widget.icon, view->icon);
    str_set(&widget.image, view->image);
    str_set(&widget.highlight, view->highlight);
    str_set(&widget.tooltip, view->tooltip);
    str_set(&widget.trailing_icon, view->trailing_icon);
    array_push(&section->widgets, widget);
    return &array_last(&section->widgets);
}

void editor_sidebar_add_span(SidebarStoredWidget *widget, int row, int start, int end, StrView highlight, bool background) {
    SidebarStoredSpan span = {.row = row, .start = start, .end = end, .background = background};
    str_set(&span.highlight, highlight);
    array_push(&widget->spans, span);
}

void editor_sidebar_payload_free(SidebarPayload *payload, SidebarReleaseRef release, void *context) {
    for (size_t i = 0; i < payload->len; ++i) {
        SidebarStoredSection *section = &payload->items[i];
        for (size_t j = 0; j < section->widgets.len; ++j) {
            SidebarStoredWidget *widget = &section->widgets.items[j];
            if (release && widget->on_click_ref > 0) release(context, widget->on_click_ref);
            if (release && widget->trailing_on_click_ref > 0) release(context, widget->trailing_on_click_ref);
            str_free(&widget->id);
            str_free(&widget->text);
            str_free(&widget->icon);
            str_free(&widget->image);
            str_free(&widget->highlight);
            str_free(&widget->tooltip);
            str_free(&widget->trailing_icon);
            for (size_t k = 0; k < widget->spans.len; ++k) str_free(&widget->spans.items[k].highlight);
            array_free(&widget->spans);
        }
        array_free(&section->widgets);
        str_free(&section->id);
        str_free(&section->title);
    }
    array_free(payload);
}

void editor_sidebar_payload_replace(SidebarPayload *payload, SidebarPayload *next, SidebarReleaseRef release, void *context) {
    editor_sidebar_payload_free(payload, release, context);
    *payload = *next;
    *next = (SidebarPayload)ARRAY_INIT;
}

static void flatten_widget(int columns, SidebarEmitRow emit, void *context, SidebarRowView row,
                           const SidebarStoredWidget *widget) {
    if (widget->image.len) {
        row.image = str_view(&widget->image);
        row.image_rows = widget->image_rows;
        for (int index = 0; index < row.image_rows; ++index) {
            row.image_index = index;
            emit(context, &row);
        }
        return;
    }

    Str text = {0};
    str_append(&text, SV_LIT("  "));
    if (widget->icon.len) {
        str_append(&text, str_view(&widget->icon));
        str_push(&text, ' ');
    }
    size_t prefix = text.len;
    row.highlight = str_view(&widget->highlight);
    row.current = widget->current;
    if (!widget->wrap) {
        str_append(&text, str_view(&widget->text));
        row.text = str_view(&text);
        row.include_spans = true;
        row.span_offset = (int)prefix;
        emit(context, &row);
    } else {
        size_t indent = widget->wrap_indent > 0 ? (size_t)widget->wrap_indent : 0;
        if (indent > widget->text.len) indent = widget->text.len;
        int width = columns - 1 - (int)prefix - (int)indent;
        StrView content = str_view(&widget->text);
        StrList lines = editor_sidebar_wrap(sv_tail(content, indent), width > 4 ? width : 4);
        for (size_t i = 0; i < lines.len; ++i) {
            str_truncate(&text, prefix);
            if (!i) str_append(&text, sv_sub(content, 0, indent));
            else for (size_t j = 0; j < indent; ++j) str_push(&text, ' ');
            str_append(&text, str_view(&lines.items[i]));
            row.text = str_view(&text);
            emit(context, &row);
        }
        strlist_free(&lines);
    }
    str_free(&text);
}

void editor_sidebar_flatten(const SidebarPayload *payload, int columns, SidebarEmitRow emit, void *context) {
    for (size_t index = 0; index < payload->len; ++index) {
        const SidebarStoredSection *section = &payload->items[index];
        SidebarRowView row = {.section = (int)index, .widget = -1};
        if (section->title.len) {
            Str text = {0};
            str_append(&text, section->collapsed ? SV_LIT("+ ") : SV_LIT("- "));
            str_append(&text, str_view(&section->title));
            row.text = str_view(&text);
            emit(context, &row);
            str_free(&text);
            row.text = (StrView){0};
        }
        if (section->collapsed) continue;
        for (size_t i = 0; i < section->widgets.len; ++i) {
            row.widget = (int)i;
            flatten_widget(columns, emit, context, row, &section->widgets.items[i]);
        }
    }
}

void editor_sidebar_scroll(int *offset, int *last_current, int total, int visible_lines,
                           bool focused, int cursor, int current) {
    if (visible_lines < 1) visible_lines = 1;
    int max_scroll = total > visible_lines ? total - visible_lines : 0;
    if (focused) {
        if (cursor < *offset) *offset = cursor;
        else if (cursor >= *offset + visible_lines) *offset = cursor - visible_lines + 1;
    }
    if (current != *last_current) {
        *last_current = current;
        if (!focused && current >= 0 && (current < *offset || current >= *offset + visible_lines)) {
            int context = visible_lines / 3;
            *offset = current - (context < 3 ? context : 3);
        }
    }
    if (*offset < 0) *offset = 0;
    if (*offset > max_scroll) *offset = max_scroll;
}

static bool dock_entry(SidebarDockSource source, size_t index, StrView position, SidebarDockEntry *entry) {
    source.get(source.context, index, entry);
    return entry->open && !entry->popout_only && sv_eq(entry->position, position);
}

size_t editor_sidebar_group_ids(SidebarDockSource source, StrView position, StrView group, int *ids) {
    if (!group.len) return 0;
    size_t count = 0;
    for (size_t i = 0; i < source.count; ++i) {
        SidebarDockEntry entry;
        if (dock_entry(source, i, position, &entry) && sv_eq(entry.group, group)) ids[count++] = entry.id;
    }
    return count;
}

int editor_sidebar_group_active(SidebarDockSource source, StrView position, StrView group) {
    if (!group.len) return 0;
    int first = 0;
    int preferred = source.preferred(source.context, group);
    for (size_t i = 0; i < source.count; ++i) {
        SidebarDockEntry entry;
        if (!dock_entry(source, i, position, &entry) || !sv_eq(entry.group, group)) continue;
        if (entry.id == preferred) return preferred;
        if (!first) first = entry.id;
    }
    return first;
}

size_t editor_sidebar_dock_ids(SidebarDockSource source, StrView position, int *ids) {
    size_t count = 0;
    for (size_t i = 0; i < source.count; ++i) {
        SidebarDockEntry entry;
        if (!dock_entry(source, i, position, &entry)) continue;
        if (!entry.group.len) {
            ids[count++] = entry.id;
            continue;
        }
        // Only the first member consumes a slot, even when another member is active.
        bool seen = false;
        for (size_t j = 0; j < i; ++j) {
            SidebarDockEntry previous;
            if (dock_entry(source, j, position, &previous) && sv_eq(previous.group, entry.group)) {
                seen = true;
                break;
            }
        }
        if (!seen) ids[count++] = editor_sidebar_group_active(source, position, entry.group);
    }
    return count;
}

int editor_sidebar_dock_size(SidebarDockSource source, StrView position) {
    int size = 0;
    for (size_t i = 0; i < source.count; ++i) {
        SidebarDockEntry entry;
        if (dock_entry(source, i, position, &entry) && entry.size > size) size = entry.size;
    }
    return size;
}

int editor_sidebar_dock_neighbor(const int *ids, size_t count, int id, StrView direction) {
    bool up = sv_eq(direction, SV_LIT("up"));
    if (!up && !sv_eq(direction, SV_LIT("down"))) return 0;
    for (size_t i = 0; i < count; ++i) {
        if (ids[i] != id) continue;
        if (up) return i ? ids[i - 1] : 0;
        return i + 1 < count ? ids[i + 1] : 0;
    }
    return 0;
}

void editor_sidebar_stack_shares(float *upper, float *lower, float fraction) {
    float total = *upper + *lower;
    if (total <= 0.0f) total = 2.0f;
    const float minimum = 0.1f;
    if (fraction < minimum) fraction = minimum;
    else if (fraction > 1.0f - minimum) fraction = 1.0f - minimum;
    *upper = fraction * total;
    *lower = total - *upper;
}

static int clamp_row(int64_t row, int64_t maximum) {
    if (row <= 0 || maximum <= 0) return 0;
    if (row > maximum) row = maximum;
    return (int)row;
}

static void page_sidebar(SidebarInput input, int *cursor, int *scroll) {
    if (!scroll) return;
    int page = input.visible_lines / 2;
    int64_t delta = (int64_t)input.half_pages * (page > 0 ? page : 1);
    *cursor = clamp_row(*cursor + delta, (int64_t)input.rows - 1);
    *scroll = clamp_row(*scroll + delta, (int64_t)input.rows - input.visible_lines);
}

static bool navigate_sidebar(int key, int rows, int *cursor, bool *pending_g) {
    if (key == 'G') {
        *cursor = rows > 0 ? rows - 1 : 0;
    } else if (key == 'g') {
        if (*pending_g) *cursor = 0;
        *pending_g = !*pending_g;
        return true;
    } else if (key == 'j' && *cursor < rows - 1) {
        ++*cursor;
    } else if (key == 'k' && *cursor > 0) {
        --*cursor;
    } else {
        return false;
    }
    *pending_g = false;
    return true;
}

void editor_sidebar_input(SidebarInput input, int *cursor, bool *pending_g, int *scroll,
                          const SidebarInputOps *ops, void *context) {
    if (input.pane && input.half_pages && !input.escape && !input.enter) {
        page_sidebar(input, cursor, scroll);
        *pending_g = false;
        return;
    }
    if (input.help) {
        if (input.escape) {
            ops->action(context, SIDEBAR_HELP, 0);
            return;
        }
    } else if (!input.pane && input.tab_delta) {
        *pending_g = false;
        ops->action(context, SIDEBAR_TAB, input.tab_delta);
        return;
    } else if (!input.pane && input.escape) {
        *pending_g = false;
        if (input.popout) ops->action(context, SIDEBAR_UNZOOM, 0);
        return;
    } else if (input.enter) {
        *pending_g = false;
        ops->action(context, SIDEBAR_ACTIVATE, *cursor);
        return;
    } else if (!input.pane && input.control_key) {
        const char chord[] = {'C', '-', input.control_key};
        ops->on_key(context, sv_make(chord, sizeof chord));
        return;
    }

    for (int cp = ops->next_char(context); cp > 0; cp = ops->next_char(context)) {
        if (cp == '?' || (input.help && cp == 'q')) {
            ops->action(context, SIDEBAR_HELP, 0);
            return;
        }
        if (!input.help && ((!input.pane && cp == 'q') || (input.pane && cp == ':'))) {
            *pending_g = false;
            SidebarInputAction action = input.pane ? SIDEBAR_COMMAND : input.popout ? SIDEBAR_UNZOOM : SIDEBAR_CLOSE;
            ops->action(context, action, 0);
            return;
        }
        if (navigate_sidebar(cp, input.rows, cursor, pending_g)) continue;
        if (input.help || input.has_lua) *pending_g = false;
        if (!input.help && input.has_lua && cp >= 32 && cp < 127) {
            char key = (char)cp;
            if (!ops->on_key(context, sv_make(&key, 1))) return;
        }
    }
    if (input.down && *cursor < input.rows - 1) ++*cursor;
    if (input.up && *cursor > 0) --*cursor;
}

void editor_sidebar_focus(EditorState *state, int id, int row) {
    // Switching between focused sidebars keeps the original overlay return mode.
    if (state->mode_ != EDITOR_MODE_SIDEBAR) state->overlay_previous_mode_ = state->mode_;
    state->pending_g_ = false;
    state->focused_sidebar_id_ = id;
    state->sidebar_cursor_ = row;
    state->mode_ = EDITOR_MODE_SIDEBAR;
}

int editor_sidebar_tab_index(int index, int count, bool wrap) {
    if (count <= 0) return 0;
    if (!wrap) return clamp_row(index, count - 1);
    int remainder = index % count;
    return remainder < 0 ? remainder + count : remainder;
}

void editor_sidebar_tab_reset(EditorState *state, int id, bool pane_hosted) {
    if (state->focused_sidebar_id_ == id) state->sidebar_cursor_ = 0;
    if (pane_hosted) state->sidebar_pane_cursor_ = 0;
    if (state->sidebar_popout_id_ == id) state->sidebar_popout_preview_dirty_ = true;
}
