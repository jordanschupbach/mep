#ifndef MEP_APL_LSP_VOCAB_H
#define MEP_APL_LSP_VOCAB_H

// APL's built-in vocabulary for mep-apl-lsp: the primitive glyphs (with
// their monadic and dyadic meanings, the names they are completed from and
// the key that types them), the system names (⎕IO, ⎕NA, ...), the
// )commands and the Dyalog control words. Hand-written from the GNU APL
// 1.9 info manual and Dyalog APL 19/20's Language Reference.

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief A primitive glyph: function, operator or syntax. */
typedef struct AplGlyph {
    const char *glyph;      // UTF-8, one code point
    const char *kind;       // "function", "operator", "syntax", "constant"
    const char *monadic;    // name of the monadic form ("" when there is none)
    const char *dyadic;     // name of the dyadic form ("" when there is none)
    const char *names;      // space-separated completion names: rho reshape shape
    const char *key;        // the backtick key that types it (Dyalog US layout), "" if none
    const char *doc;        // one or two sentences
} AplGlyph;

/** @brief A system name (⎕X): function or variable. */
typedef struct AplSystemName {
    const char *name;     // with ⎕, canonical case: "⎕IO"
    const char *kind;     // "variable", "function", "constant", "namespace"
    const char *dialect;  // "both", "gnu", "dyalog"
    const char *syntax;   // e.g. "R←⎕NA 'decl'"
    const char *doc;
} AplSystemName;

typedef struct AplSystemCommand {
    const char *name;     // ")LOAD"
    const char *dialect;  // "both", "gnu", "dyalog"
    const char *doc;
} AplSystemCommand;

typedef struct AplControlWord {
    const char *name;  // ":If"
    const char *doc;
} AplControlWord;

extern const AplGlyph apl_glyphs[];
extern const size_t apl_glyph_count;
extern const AplSystemName apl_system_names[];
extern const size_t apl_system_name_count;
extern const AplSystemCommand apl_system_commands[];
extern const size_t apl_system_command_count;
extern const AplControlWord apl_control_words[];
extern const size_t apl_control_word_count;

/** @brief Looks up a UTF-8 glyph by its exact spelling. */
const AplGlyph *apl_find_glyph(StrView glyph);
/** @brief Looks up a system name case-insensitively, with or without ⎕. */
const AplSystemName *apl_find_system_name(StrView name);
/** @brief Looks up a control word case-insensitively, including the ':'. */
const AplControlWord *apl_find_control_word(StrView name);
/** @brief Looks up a system command case-insensitively, including the ')'. */
const AplSystemCommand *apl_find_system_command(StrView name);

/** @brief Returns owned Markdown for hover, completion or --doc. */
Str apl_glyph_markdown(const AplGlyph *glyph);
Str apl_system_name_markdown(const AplSystemName *name);

/** @brief Returns the static glyph for a backtick key, or the empty string. */
const char *apl_glyph_for_key(char key);

#ifdef __cplusplus
}

#endif

#endif  // MEP_APL_LSP_VOCAB_H
