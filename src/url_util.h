#ifndef MEP_URL_UTIL_H
#define MEP_URL_UTIL_H

// A small, dependency-free URL model shared by the browser pane's
// networking pieces: the HTTP client (what host/port/path to request),
// the resource loader and page-side fetch() (resolving a relative href
// against the document URL, same-origin checks), window.location (its
// protocol/host/pathname/... parts) and the omnibar (turning what was
// typed into something loadable).
//
// Deliberately not a WHATWG URL parser: it handles the hierarchical
// `scheme://host[:port]/path?query#fragment` shape the browser pane
// actually navigates (http, https, file), dot-segment removal and the
// reference-resolution cases a page really uses (absolute, scheme-
// relative, root-relative, path-relative, query-only, fragment-only). No
// userinfo, no IDNA/punycode, no percent-encoding normalisation -- a URL
// is carried through byte for byte apart from the path's dot segments.

#include <stdbool.h>

#include "base/str.h"

typedef struct UrlParts {
    Str scheme;    // lowercase, without "://" ("http")
    Str host;      // lowercase ("localhost"); empty for file:
    int port;      // 0 = not given (use url_default_port)
    Str path;      // always begins with "/" for a hierarchical URL
    Str query;     // includes the leading "?", or empty
    Str fragment;  // includes the leading "#", or empty
    bool valid;
} UrlParts;

void url_parts_free(UrlParts *u);
/** @brief The scheme's well-known port (80 http, 443 https), or 0. */
int url_default_port(StrView scheme);
/** @brief True when `s` starts with an URL scheme followed by "://". */
bool url_has_scheme(StrView s);
/** @brief True for an http:// or https:// URL. */
bool url_is_http(StrView s);
/** @brief Parses an absolute hierarchical URL; `valid` is false when there is no `scheme://`. Free with url_parts_free. */
UrlParts url_parse(StrView url);
/** @brief Appends "host" or "host:port" (the port only when it isn't the scheme's default). */
void url_host_with_port(Str *out, const UrlParts *u);
/** @brief Appends "scheme://host[:port]" -- what window.location.origin reports and same-origin checks compare. */
void url_origin(Str *out, const UrlParts *u);
/** @brief Appends the URL reassembled from its parts. */
void url_to_string(Str *out, const UrlParts *u);
/** @brief Removes "." and ".." segments from an absolute path (RFC 3986 5.2.4). */
Str url_remove_dot_segments(StrView path);
/**
 * @brief Resolves a reference against an absolute base URL (RFC 3986 5.2, the cases pages use):
 * `ref` may be an absolute URL, `//host/path`, `/path`, `path`, `?query` or `#fragment`. Returns
 * `ref` unchanged when `base` isn't a parseable URL.
 */
Str url_resolve(StrView base, StrView ref);
/** @brief True when two absolute URLs share scheme, host and effective port. */
bool url_same_origin(StrView a, StrView b);
/**
 * @brief Turns omnibar input into something loadable: a URL with a scheme is kept; an existing-looking
 * local path (starts with `/`, `./`, `../` or `~`) is kept; `:8080/x` becomes `http://localhost:8080/x`;
 * `localhost...`, an IPv4 address or a `host:port` gets `http://`; any other dotted host gets `https://`.
 */
Str url_normalize_omnibar_input(StrView input);

#endif  // MEP_URL_UTIL_H
