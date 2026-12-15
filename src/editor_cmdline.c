#include "editor_cmdline.h"

CmdlineAction editor_cmdline_input(Str *line, const StrList *history, Str *saved, int *index,
                                   bool *completion_open, bool *register_pending, CmdlineInput input) {
    if (input.escape || input.enter || input.backspace || input.up || input.down || input.tab ||
        input.clipboard) {
        *register_pending = false;
    }

    if (*completion_open) {
        if (input.escape) {
            *completion_open = false;
            return CMDLINE_HANDLED;
        }
        if (input.next) return CMDLINE_NEXT_COMPLETION;
        if (input.previous) return CMDLINE_PREVIOUS_COMPLETION;
        if (input.tab || input.enter) return CMDLINE_ACCEPT_COMPLETION;
        if (input.backspace || input.up || input.down || input.first_char > 0) *completion_open = false;
    }

    if (input.tab) return CMDLINE_COMPLETE;
    if (input.escape) return CMDLINE_CANCEL;
    if (input.enter) return CMDLINE_SUBMIT;
    if (input.backspace || input.repeat_backspace) {
        if (!line->len) return CMDLINE_CANCEL;
        str_truncate(line, line->len - 1);
        return CMDLINE_HANDLED;
    }

    if (input.up && history->len) {
        if (*index == -1) {
            str_set(saved, str_view(line));
            *index = (int)history->len;
        }
        if (*index > 0) {
            --*index;
            str_set(line, str_view(&history->items[*index]));
        }
        return CMDLINE_HANDLED;
    }
    if (input.down && *index != -1) {
        ++*index;
        if ((size_t)*index >= history->len) {
            *index = -1;
            str_set(line, str_view(saved));
        } else {
            str_set(line, str_view(&history->items[*index]));
        }
        return CMDLINE_HANDLED;
    }

    if (input.clipboard) return CMDLINE_PASTE_CLIPBOARD;
    if (input.register_prefix) {
        *register_pending = true;
        return CMDLINE_HANDLED;
    }
    return CMDLINE_TYPE;
}

void editor_cmdline_record(StrList *history, StrView command) {
    if (command.len && (!history->len || !sv_eq(str_view(&history->items[history->len - 1]), command)))
        strlist_push(history, command);
}

void editor_cmdline_type(Str *line, int codepoint) {
    if (codepoint >= 32 && codepoint < 127) str_push(line, (char)codepoint);
}

void editor_cmdline_paste(Str *line, StrView text) {
    for (size_t i = 0; i < text.len; ++i)
        editor_cmdline_type(line, text.ptr[i] == '\n' ? ' ' : (unsigned char)text.ptr[i]);
}
