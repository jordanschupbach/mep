#ifndef MEP_COBOL_SYNTAX_H
#define MEP_COBOL_SYNTAX_H

// COBOL line structure shared by mep-cobol-lsp (cobol_lsp.h) and mep's
// COBOL formatter (cobol_format.c): which reference format a line is in,
// where its code area is, where a comment starts, and what a doc comment
// says. (Highlighting is the tree-sitter grammar's,
// grammars/tree-sitter-cobol, whose scanner tells the formats apart the
// same way.)
//
// Formats, as GnuCOBOL reads them:
//   - fixed: columns 1-6 are the sequence area (ignored), column 7 the
//     indicator (`*` or `/` comment line, `-` continuation, `D` debugging
//     line), code from column 8. `*>` in columns 7-8 is a comment too.
//   - free: the whole line is code; `*>` starts a comment anywhere outside
//     a literal.
// `>>SOURCE [FORMAT] [IS] FREE|FIXED` (and `$SET SOURCEFORMAT"FREE"`)
// switch format from the next line on. Without a directive the format is
// guessed: fixed (GnuCOBOL's default) unless some line has code in the
// sequence area that is not a sequence number (six characters of anything
// followed by an indicator are a sequence area: GnuCOBOL ignores them).
//
// A doc comment is a line whose comment text starts with `*>>` (rosetta's
// convention; see cobol_lsp.h). It is recognized the same way in both
// formats -- first non-blank `*>>`, or `*>>` at columns 7-9 behind a
// sequence number -- so a copybook in either format documents itself.

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum CobolSourceFormat { COBOL_FORMAT_FIXED, COBOL_FORMAT_FREE } CobolSourceFormat;

/** @brief Writes one format per line. A directive affects subsequent lines. */
void cobol_line_formats(const StrView *lines, size_t count, CobolSourceFormat *formats);

typedef struct CobolLineInfo {
    bool comment_line;
    bool continuation;
    bool directive;
    int code_start;
    int code_end;
    int comment_start;  // -1 if there is no comment
} CobolLineInfo;

CobolLineInfo cobol_classify_line(StrView line, CobolSourceFormat format);
/** @brief Borrows the text following a *>> marker, if present. */
bool cobol_doc_comment_text(StrView line, StrView *text);
bool cobol_is_keyword(StrView word);
/** @brief Returns the static, sorted, unique reserved-word list. */
const char *const *cobol_keywords(size_t *count);
bool cobol_word_char(char c);
/** @brief Returns an owned uppercase copy. */
Str cobol_upper(StrView text);

#ifdef __cplusplus
}

// --- C++ shim for the formatter and server while they migrate. ---
#include "base/cxx_shim.h"

enum class CobolFormat { Fixed = COBOL_FORMAT_FIXED, Free = COBOL_FORMAT_FREE };

inline std::vector<CobolFormat> CobolLineFormats(const std::vector<std::string> &lines) {
    const auto views = mepc::views(lines);
    std::vector<CobolSourceFormat> formats(views.size());
    cobol_line_formats(views.data(), views.size(), formats.data());
    std::vector<CobolFormat> result;
    result.reserve(formats.size());
    for (CobolSourceFormat format : formats) result.push_back(static_cast<CobolFormat>(format));
    return result;
}

inline CobolLineInfo CobolClassifyLine(const std::string &line, CobolFormat format) {
    return cobol_classify_line(mepc::sv(line), static_cast<CobolSourceFormat>(format));
}

inline bool CobolDocCommentText(const std::string &line, std::string *text) {
    StrView view;
    if (!cobol_doc_comment_text(mepc::sv(line), &view)) return false;
    if (text) *text = mepc::to_std(view);
    return true;
}

inline bool CobolIsKeyword(const std::string &word) { return cobol_is_keyword(mepc::sv(word)); }
inline const std::vector<std::string> &CobolKeywords() {
    static const std::vector<std::string> list = [] {
        size_t count;
        const char *const *words = cobol_keywords(&count);
        return std::vector<std::string>(words, words + count);
    }();
    return list;
}

inline bool CobolWordChar(char c) { return cobol_word_char(c); }
inline std::string CobolUpper(const std::string &s) {
    mepc::OwnedStr result;
    *result.get() = cobol_upper(mepc::sv(s));
    return result.str();
}
#endif

#endif  // MEP_COBOL_SYNTAX_H
