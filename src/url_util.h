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

#ifdef __cplusplus
extern "C" {
#endif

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

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <string>

#include "base/cxx_shim.h"

namespace urlutil {

struct ParsedUrl {
    std::string scheme;
    std::string host;
    int port = 0;
    std::string path;
    std::string query;
    std::string fragment;
    bool valid = false;
};

namespace shim_detail {
inline ParsedUrl FromC(UrlParts &u) {
    ParsedUrl p;
    p.scheme = mepc::to_std(u.scheme);
    p.host = mepc::to_std(u.host);
    p.port = u.port;
    p.path = mepc::to_std(u.path);
    p.query = mepc::to_std(u.query);
    p.fragment = mepc::to_std(u.fragment);
    p.valid = u.valid;
    url_parts_free(&u);
    return p;
}
inline Str Copy(const std::string &s) { return str_from(mepc::sv(s)); }
inline UrlParts ToC(const ParsedUrl &p) {
    UrlParts u;
    u.scheme = Copy(p.scheme);
    u.host = Copy(p.host);
    u.port = p.port;
    u.path = Copy(p.path);
    u.query = Copy(p.query);
    u.fragment = Copy(p.fragment);
    u.valid = p.valid;
    return u;
}
template <void (*Fn)(Str *, const UrlParts *)>
inline std::string Render(const ParsedUrl &p) {
    UrlParts u = ToC(p);
    Str out = STR_INIT;
    Fn(&out, &u);
    url_parts_free(&u);
    return mepc::take_std(out);
}
}  // namespace shim_detail

inline int DefaultPort(const std::string &scheme) { return url_default_port(mepc::sv(scheme)); }
inline bool HasScheme(const std::string &s) { return url_has_scheme(mepc::sv(s)); }
inline bool IsHttpUrl(const std::string &s) { return url_is_http(mepc::sv(s)); }
inline ParsedUrl ParseUrl(const std::string &url) {
    UrlParts u = url_parse(mepc::sv(url));
    return shim_detail::FromC(u);
}
inline std::string HostWithPort(const ParsedUrl &u) { return shim_detail::Render<url_host_with_port>(u); }
inline std::string Origin(const ParsedUrl &u) { return shim_detail::Render<url_origin>(u); }
inline std::string ToString(const ParsedUrl &u) { return shim_detail::Render<url_to_string>(u); }
inline std::string RemoveDotSegments(const std::string &path) {
    Str s = url_remove_dot_segments(mepc::sv(path));
    return mepc::take_std(s);
}
inline std::string ResolveUrl(const std::string &base, const std::string &ref) {
    Str s = url_resolve(mepc::sv(base), mepc::sv(ref));
    return mepc::take_std(s);
}
inline bool SameOrigin(const std::string &a, const std::string &b) { return url_same_origin(mepc::sv(a), mepc::sv(b)); }
inline std::string NormalizeOmnibarInput(const std::string &input) {
    Str s = url_normalize_omnibar_input(mepc::sv(input));
    return mepc::take_std(s);
}

}  // namespace urlutil
#endif

#endif  // MEP_URL_UTIL_H
