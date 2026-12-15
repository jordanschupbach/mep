#include "embedded_fonts.h"

// Generated font headers can contain comment delimiters in their provenance.
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic ignored "-Wcomment"
#endif
#include "font_data.h"
#include "emoji_font_data.h"

const EmbeddedFont kJetBrainsMonoRegularBytes = {kJetBrainsMonoRegularTtf, sizeof kJetBrainsMonoRegularTtf};
const EmbeddedFont kEmojiFontBytes = {kEmojiFontTtf, sizeof kEmojiFontTtf};
