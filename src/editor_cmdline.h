#ifndef MEP_EDITOR_CMDLINE_H
#define MEP_EDITOR_CMDLINE_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CmdlineInput {
    bool escape, enter, backspace, repeat_backspace, up, down, tab;
    bool previous, next, register_prefix, clipboard;
    int first_char;
} CmdlineInput;

typedef enum CmdlineAction {
    CMDLINE_HANDLED,
    CMDLINE_TYPE,
    CMDLINE_CANCEL,
    CMDLINE_SUBMIT,
    CMDLINE_COMPLETE,
    CMDLINE_ACCEPT_COMPLETION,
    CMDLINE_NEXT_COMPLETION,
    CMDLINE_PREVIOUS_COMPLETION,
    CMDLINE_PASTE_CLIPBOARD,
} CmdlineAction;

CmdlineAction editor_cmdline_input(Str *line, const StrList *history, Str *saved, int *index,
                                   bool *completion_open, bool *register_pending, CmdlineInput input);
void editor_cmdline_record(StrList *history, StrView command);
void editor_cmdline_paste(Str *line, StrView text);
void editor_cmdline_type(Str *line, int codepoint);

#ifdef __cplusplus
}
#endif

#endif
