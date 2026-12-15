#ifndef MEP_EDITOR_REGISTER_H
#define MEP_EDITOR_REGISTER_H

#include "base/str.h"

#include <stdbool.h>

#ifdef __cplusplus
#include "base/cxx_fields.h"
#define MEP_REGISTER_FIELD(cxx, c) cxx
#else
#define MEP_REGISTER_FIELD(cxx, c) c
#endif

// The contents of one register (yank/delete target). Registers are global
// to the editor, not per-buffer, matching Vim -- you can yank in one
// buffer and paste in another. Pattern 2: a C record; C++ gets value
// semantics and a string-like `text`.
typedef struct Register {
#ifdef __cplusplus
    Register();
    ~Register();
    Register(const Register &other);
    Register &operator=(const Register &other);
    Register(Register &&other) noexcept;
    Register &operator=(Register &&other) noexcept;
#endif
    MEP_REGISTER_FIELD(mep_cxx::StrField, Str) text;
    bool linewise;
    // Visual Block yank/delete (Phase 9): `text` holds one block row per
    // line (newline-separated, same storage shape as linewise), and this
    // flag is how PasteAfter/PasteBefore tell "paste each row at the same
    // column, one below the other" apart from an ordinary linewise/
    // charwise paste. Mutually exclusive with linewise in practice.
    bool blockwise;
} Register;

#undef MEP_REGISTER_FIELD

#ifdef __cplusplus
extern "C" {
#endif

void editor_register_init(Register *reg);
void editor_register_free(Register *reg);
void editor_register_copy(Register *reg, const Register *source);
void editor_register_move(Register *reg, Register *source);

#ifdef __cplusplus
}

inline Register::Register() { editor_register_init(this); }
inline Register::~Register() { editor_register_free(this); }
inline Register::Register(const Register &other) : Register() { editor_register_copy(this, &other); }
inline Register &Register::operator=(const Register &other) {
    editor_register_copy(this, &other);
    return *this;
}
inline Register::Register(Register &&other) noexcept : Register() { editor_register_move(this, &other); }
inline Register &Register::operator=(Register &&other) noexcept {
    editor_register_move(this, &other);
    return *this;
}
#endif

#endif
