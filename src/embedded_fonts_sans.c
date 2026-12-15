#include "embedded_fonts.h"

// Generated font headers can contain comment delimiters in their provenance.
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic ignored "-Wcomment"
#endif
#include "office_font_data.h"

const EmbeddedFont kLiberationSansRegularBytes = {kLiberationSansRegularTtf, sizeof kLiberationSansRegularTtf};
const EmbeddedFont kLiberationSansBoldBytes = {kLiberationSansBoldTtf, sizeof kLiberationSansBoldTtf};
const EmbeddedFont kLiberationSansItalicBytes = {kLiberationSansItalicTtf, sizeof kLiberationSansItalicTtf};
const EmbeddedFont kLiberationSansBoldItalicBytes = {kLiberationSansBoldItalicTtf, sizeof kLiberationSansBoldItalicTtf};
