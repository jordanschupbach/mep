#include "editor_register.h"

void editor_register_init(Register *reg) { *reg = (Register){0}; }

void editor_register_free(Register *reg) {
    str_free(&reg->text);
    editor_register_init(reg);
}

void editor_register_copy(Register *reg, const Register *source) {
    if (reg == source) return;
    str_set(&reg->text, sv_make(source->text.ptr, source->text.len));
    reg->linewise = source->linewise;
    reg->blockwise = source->blockwise;
}

void editor_register_move(Register *reg, Register *source) {
    if (reg == source) return;
    str_free(&reg->text);
    *reg = *source;
    editor_register_init(source);
}
