#include "embedded_fonts.h"

// Generated font headers can contain comment delimiters in their provenance.
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic ignored "-Wcomment"
#endif
#include "icon_font_data.h"
#include "symbol_font_data.h"

const EmbeddedFont kIconFontBytes = {kIconFontTtf, sizeof kIconFontTtf};
const EmbeddedFont kSymbolFontBytes = {kSymbolFontTtf, sizeof kSymbolFontTtf};
