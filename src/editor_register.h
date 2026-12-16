#ifndef MEP_EDITOR_REGISTER_H
#define MEP_EDITOR_REGISTER_H

#include "base/str.h"

#include <stdbool.h>



// The contents of one register (yank/delete target). Registers are global
// to the editor, not per-buffer, matching Vim -- you can yank in one
// buffer and paste in another.
typedef struct Register {
    Str text;
    bool linewise;
    // Visual Block yank/delete (Phase 9): `text` holds one block row per
    // line (newline-separated, same storage shape as linewise), and this
    // flag is how PasteAfter/PasteBefore tell "paste each row at the same
    // column, one below the other" apart from an ordinary linewise/
    // charwise paste. Mutually exclusive with linewise in practice.
    bool blockwise;
} Register;


void editor_register_init(Register *reg);
void editor_register_free(Register *reg);
void editor_register_copy(Register *reg, const Register *source);
void editor_register_move(Register *reg, Register *source);

#endif
