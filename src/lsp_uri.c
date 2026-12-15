#include "lsp_uri.h"

#include "base/fs.h"

#include <ctype.h>

static unsigned hex_value(unsigned char c) {
    return c >= '0' && c <= '9' ? (unsigned)(c - '0') : (unsigned)(tolower(c) - 'a' + 10);
}

Str lsp_uri_to_path(StrView uri) {
    if (!sv_starts_with(uri, SV_LIT("file://"))) return str_from(uri);
    Str path = {0};
    for (size_t i = 7; i < uri.len; i++) {
        const char c = uri.ptr[i];
        if (c == '%' && uri.len - i > 2 && isxdigit((unsigned char)uri.ptr[i + 1]) &&
            isxdigit((unsigned char)uri.ptr[i + 2])) {
            str_push(&path, (char)(hex_value((unsigned char)uri.ptr[i + 1]) * 16 +
                                   hex_value((unsigned char)uri.ptr[i + 2])));
            i += 2;
        } else {
            str_push(&path, c);
        }
    }
    return path;
}

Str lsp_path_to_uri(StrView path) {
    static const char hex[] = "0123456789ABCDEF";
    Str uri = str_from(SV_LIT("file://"));
    for (size_t i = 0; i < path.len; i++) {
        const unsigned char c = (unsigned char)path.ptr[i];
        if (isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.' || c == '~') {
            str_push(&uri, (char)c);
        } else {
            str_push(&uri, '%');
            str_push(&uri, hex[c >> 4]);
            str_push(&uri, hex[c & 15]);
        }
    }
    return uri;
}

void lsp_document_path_parts(StrView path, StrView *directory, StrView *filename) {
    if (!path.len || path.ptr[0] != '/') path = SV_LIT("");
    path_split_parent(path, directory, filename);
}
