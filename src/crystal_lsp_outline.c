#include "crystal_lsp_outline.h"

#include <ctype.h>

#include "crystal_lsp_positions.h"

static int symbol_kind(CrystalOutlineDefinition def) {
    /* LSP SymbolKind values. */
    static const struct { const char* name; int kind; } kinds[] = {
        {"class", 5}, {"struct", 23}, {"union", 23}, {"module", 2}, {"enum", 10},
        {"lib", 3}, {"const", 14}, {"member", 22}, {"getter", 7}, {"setter", 7},
        {"macro", 12}, {"fun", 12}, {"alias", 11}, {"annotation", 11},
    };
    for (size_t i = 0; i < sizeof(kinds) / sizeof(kinds[0]); ++i) {
        if (sv_eq_cstr(def.kind, kinds[i].name)) return kinds[i].kind;
    }
    if (sv_eq_cstr(def.name, "initialize")) return 9;
    if (def.name.len && !isalpha((unsigned char)def.name.ptr[0]) && def.name.ptr[0] != '_') return 25;
    return def.owner.len ? 6 : 12;
}

void crystal_lsp_outline(size_t count, CrystalOutlineRead read, CrystalOutlineEmit emit, void* context) {
    Str qualified_name = {0};
    for (size_t i = 0; i < count; ++i) {
        const CrystalOutlineDefinition def = read(context, i);
        CrystalOutlineSymbol symbol = {
            def.name, def.detail, symbol_kind(def),
            def.parent >= 0 && (size_t)def.parent < i ? def.parent : -1,
            def.range, def.selection,
        };
        if (def.class_method && sv_eq_cstr(def.kind, "def")) {
            str_set(&qualified_name, SV_LIT("self."));
            str_append(&qualified_name, def.name);
            symbol.name = str_view(&qualified_name);
        }
        if (crystal_lsp_position_before(def.selection.start_line, def.selection.start_col,
                                        def.range.start_line, def.range.start_col) ||
            crystal_lsp_position_before(def.range.end_line, def.range.end_col,
                                        def.selection.end_line, def.selection.end_col)) {
            symbol.range = def.selection;
        }
        emit(context, symbol);
    }
    str_free(&qualified_name);
}
