#ifndef MEP_BASH_PARSE_RECOVERY_H
#define MEP_BASH_PARSE_RECOVERY_H

#include "base/array.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct BashOpenCommand {
    const char *keyword;
    int line;
} BashOpenCommand;

typedef ARRAY(BashOpenCommand) BashOpenCommands;

typedef struct BashRecovery {
    BashOpenCommands open;
    int depth;
    bool recovering;
} BashRecovery;

void bash_recovery_free(BashRecovery *state);
/** @brief Records a command with a borrowed keyword and its one-based line number. */
void bash_recovery_open(BashRecovery *state, const char *keyword, int line);
void bash_recovery_close(BashRecovery *state);
bool bash_recovery_enter(BashRecovery *state);
void bash_recovery_leave(BashRecovery *state);
/** @brief Resets nesting and returns the offset of the line where parsing should resume, or SV_NPOS. */
size_t bash_recovery_next_line(BashRecovery *state, StrView source, size_t cursor, size_t error);

typedef struct BashUnexpected {
    size_t end;
    const char *code;
} BashUnexpected;

/** @brief Renders an unexpected token or end of file at the supplied cursor. */
BashUnexpected bash_recovery_unexpected(const BashRecovery *state, StrView text, size_t pos,
                                        bool word_wanted, StrView op, Str *message);

#ifdef __cplusplus
}
#endif
#endif
