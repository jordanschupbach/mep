#ifndef MEP_PATH_UTIL_H
#define MEP_PATH_UTIL_H

#include <cctype>
#include <string>

// Shared by doc_export.cpp/office_doc.cpp/sheet_doc.cpp, which each used to
// carry their own identical copy of this -- harmless until
// BUILD_PERFORMANCE_PLAN.md Round 2 Phase C's unity build merges several
// .cpp files into one translation unit, where duplicate same-named
// anonymous-namespace helpers collide (`-Werror=unused-function` on
// whichever copy loses name lookup). One `inline` definition here avoids
// that. (It was briefly a C++20 module; C_MIGRATION_PLAN.md Stage 0 made
// it a header again.)

/**
 * @brief Returns a path's file extension, lowercased and without the leading dot.
 * @param path File path to extract the extension from.
 * @return The lowercased extension, or an empty string if `path` has no '.'.
 */
inline std::string LowerExt(const std::string &path) {
    const size_t dot = path.find_last_of('.');
    if (dot == std::string::npos) return "";
    std::string ext = path.substr(dot + 1);
    for (char &c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return ext;
}

#endif  // MEP_PATH_UTIL_H
