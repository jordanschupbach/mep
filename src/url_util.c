#include "url_util.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"

static void ascii_lower_inplace(Str *s) { str_ascii_lower(s); }

void url_parts_free(UrlParts *u) {
    str_free(&u->scheme);
    str_free(&u->host);
    str_free(&u->path);
    str_free(&u->query);
    str_free(&u->fragment);
    u->port = 0;
    u->valid = false;
}

int url_default_port(StrView scheme) {
    if (sv_eq(scheme, SV_LIT("http"))) return 80;
    if (sv_eq(scheme, SV_LIT("https"))) return 443;
    return 0;
}

bool url_has_scheme(StrView s) {
    size_t i = 0;
    while (i < s.len && (isalnum((unsigned char)s.ptr[i]) || s.ptr[i] == '+' || s.ptr[i] == '-' || s.ptr[i] == '.')) i++;
    return i > 0 && sv_starts_with(sv_tail(s, i), SV_LIT("://"));
}

bool url_is_http(StrView s) { return sv_starts_with(s, SV_LIT("http://")) || sv_starts_with(s, SV_LIT("https://")); }

static size_t min_size(size_t a, size_t b) { return a < b ? a : b; }

UrlParts url_parse(StrView url) {
    UrlParts out;
    memset(&out, 0, sizeof out);
    if (!url_has_scheme(url)) return out;
    const size_t scheme_end = sv_find(url, SV_LIT("://"), 0);
    str_set(&out.scheme, sv_sub(url, 0, scheme_end));
    ascii_lower_inplace(&out.scheme);
    size_t pos = scheme_end + 3;
    const size_t authority_end = sv_find_any(url, "/?#", pos);
    StrView authority = sv_sub(url, pos, authority_end == SV_NPOS ? SV_NPOS : authority_end - pos);
    const size_t at = sv_rfind_char(authority, '@');
    if (at != SV_NPOS) authority = sv_tail(authority, at + 1);
    const size_t colon = sv_rfind_char(authority, ':');
    if (colon != SV_NPOS && sv_find_char(authority, ']', 0) == SV_NPOS) {
        const StrView port_text = sv_tail(authority, colon + 1);
        bool digits = port_text.len > 0;
        for (size_t i = 0; i < port_text.len; i++) digits = digits && isdigit((unsigned char)port_text.ptr[i]);
        if (digits) {
            long port = 0;
            for (size_t i = 0; i < port_text.len && port < 1000000; i++) port = port * 10 + (port_text.ptr[i] - '0');
            out.port = (int)port;
            authority = sv_sub(authority, 0, colon);
        }
    }
    str_set(&out.host, authority);
    ascii_lower_inplace(&out.host);
    pos = authority_end == SV_NPOS ? url.len : authority_end;
    const size_t hash = sv_find_char(url, '#', pos);
    const size_t query = sv_find_char(url, '?', pos);
    const size_t path_end = min_size(query == SV_NPOS ? url.len : query, hash == SV_NPOS ? url.len : hash);
    str_set(&out.path, sv_sub(url, pos, path_end - pos));
    if (out.path.len == 0) str_set(&out.path, SV_LIT("/"));
    if (query != SV_NPOS && (hash == SV_NPOS || query < hash))
        str_set(&out.query, sv_sub(url, query, (hash == SV_NPOS ? url.len : hash) - query));
    if (hash != SV_NPOS) str_set(&out.fragment, sv_tail(url, hash));
    out.valid = true;
    return out;
}

void url_host_with_port(Str *out, const UrlParts *u) {
    str_append(out, str_view(&u->host));
    if (u->port == 0 || u->port == url_default_port(str_view(&u->scheme))) return;
    str_appendf(out, ":%d", u->port);
}

void url_origin(Str *out, const UrlParts *u) {
    str_append(out, str_view(&u->scheme));
    str_append(out, SV_LIT("://"));
    url_host_with_port(out, u);
}

void url_to_string(Str *out, const UrlParts *u) {
    url_origin(out, u);
    str_append(out, str_view(&u->path));
    str_append(out, str_view(&u->query));
    str_append(out, str_view(&u->fragment));
}

Str url_remove_dot_segments(StrView path) {
    // Segments are views into `path`; only the kept ones are joined.
    StrView *segs = NULL;
    size_t n = 0, cap = 0;
    size_t i = 0;
    const bool trailing_slash = path.len > 0 && path.ptr[path.len - 1] == '/';
    while (i <= path.len) {
        const size_t next = sv_find_char(path, '/', i);
        const StrView seg = sv_sub(path, i, next == SV_NPOS ? SV_NPOS : next - i);
        if (sv_eq(seg, SV_LIT(".."))) {
            if (n > 0) n--;
        } else if (seg.len > 0 && !sv_eq(seg, SV_LIT("."))) {
            segs = (StrView *)array_grow_(segs, &cap, n + 1, sizeof *segs);
            segs[n++] = seg;
        }
        if (next == SV_NPOS) break;
        i = next + 1;
    }
    Str joined = str_from(SV_LIT("/"));
    for (size_t k = 0; k < n; k++) {
        str_append(&joined, segs[k]);
        if (k + 1 < n) str_push(&joined, '/');
    }
    free(segs);
    const bool ends_in_dots = sv_ends_with(path, SV_LIT("/.")) || sv_ends_with(path, SV_LIT("/.."));
    if ((trailing_slash || ends_in_dots) && joined.ptr[joined.len - 1] != '/') str_push(&joined, '/');
    return joined;
}

static Str to_string_and_free(UrlParts *u) {
    Str s = STR_INIT;
    url_to_string(&s, u);
    url_parts_free(u);
    return s;
}

Str url_resolve(StrView base, StrView ref) {
    if (url_has_scheme(ref)) {
        UrlParts r = url_parse(ref);
        if (!r.valid) {
            url_parts_free(&r);
            return str_from(ref);
        }
        Str p = url_remove_dot_segments(str_view(&r.path));
        str_free(&r.path);
        r.path = p;
        return to_string_and_free(&r);
    }
    UrlParts b = url_parse(base);
    if (!b.valid) {
        url_parts_free(&b);
        return str_from(ref);
    }
    if (ref.len == 0) {
        str_clear(&b.fragment);
        return to_string_and_free(&b);
    }
    if (sv_starts_with(ref, SV_LIT("//"))) {
        Str absolute = STR_INIT;
        str_append(&absolute, str_view(&b.scheme));
        str_push(&absolute, ':');
        str_append(&absolute, ref);
        url_parts_free(&b);
        Str out = url_resolve(base, str_view(&absolute));
        str_free(&absolute);
        return out;
    }
    if (ref.ptr[0] == '#') {
        str_set(&b.fragment, ref);
        return to_string_and_free(&b);
    }
    if (ref.ptr[0] == '?') {
        const size_t hash = sv_find_char(ref, '#', 0);
        str_set(&b.query, sv_sub(ref, 0, hash));
        if (hash == SV_NPOS) str_clear(&b.fragment);
        else str_set(&b.fragment, sv_tail(ref, hash));
        return to_string_and_free(&b);
    }
    const size_t hash = sv_find_char(ref, '#', 0);
    const size_t query = sv_find_char(ref, '?', 0);
    const size_t path_end = min_size(query == SV_NPOS ? ref.len : query, hash == SV_NPOS ? ref.len : hash);
    Str path = str_from(sv_sub(ref, 0, path_end));
    if (path.len == 0 || path.ptr[0] != '/') {
        const size_t slash = sv_rfind_char(str_view(&b.path), '/');
        str_insert(&path, 0, sv_sub(str_view(&b.path), 0, slash == SV_NPOS ? 0 : slash + 1));
    }
    Str clean = url_remove_dot_segments(str_view(&path));
    str_free(&path);
    str_free(&b.path);
    b.path = clean;
    if (query != SV_NPOS && (hash == SV_NPOS || query < hash))
        str_set(&b.query, sv_sub(ref, query, (hash == SV_NPOS ? ref.len : hash) - query));
    else
        str_clear(&b.query);
    if (hash == SV_NPOS) str_clear(&b.fragment);
    else str_set(&b.fragment, sv_tail(ref, hash));
    return to_string_and_free(&b);
}

bool url_same_origin(StrView a, StrView b) {
    UrlParts pa = url_parse(a), pb = url_parse(b);
    bool same = false;
    if (pa.valid && pb.valid) {
        const int port_a = pa.port ? pa.port : url_default_port(str_view(&pa.scheme));
        const int port_b = pb.port ? pb.port : url_default_port(str_view(&pb.scheme));
        same = sv_eq(str_view(&pa.scheme), str_view(&pb.scheme)) && sv_eq(str_view(&pa.host), str_view(&pb.host)) &&
               port_a == port_b;
    }
    url_parts_free(&pa);
    url_parts_free(&pb);
    return same;
}

static Str prefixed(const char *prefix, StrView s) {
    Str out = str_from_cstr(prefix);
    str_append(&out, s);
    return out;
}

Str url_normalize_omnibar_input(StrView input) {
    size_t a = 0, z = input.len;
    while (a < z && isspace((unsigned char)input.ptr[a])) a++;
    while (z > a && isspace((unsigned char)input.ptr[z - 1])) z--;
    const StrView s = sv_sub(input, a, z - a);
    if (s.len == 0 || url_has_scheme(s)) return str_from(s);
    if (s.ptr[0] == '/' || s.ptr[0] == '~' || sv_starts_with(s, SV_LIT("./")) || sv_starts_with(s, SV_LIT("../")))
        return str_from(s);
    if (s.ptr[0] == ':' && s.len > 1 && isdigit((unsigned char)s.ptr[1])) return prefixed("http://localhost", s);
    const size_t host_end = sv_find_any(s, "/?#", 0);
    const StrView host = sv_sub(s, 0, host_end);
    const size_t colon = sv_find_char(host, ':', 0);
    const StrView name = sv_sub(host, 0, colon);
    bool ipv4 = name.len > 0;
    for (size_t i = 0; i < name.len; i++) ipv4 = ipv4 && (isdigit((unsigned char)name.ptr[i]) || name.ptr[i] == '.');
    const bool has_port = colon != SV_NPOS && colon + 1 < host.len && isdigit((unsigned char)host.ptr[colon + 1]);
    if (sv_eq(name, SV_LIT("localhost")) || ipv4 || has_port) return prefixed("http://", s);
    if (sv_find_char(name, '.', 0) != SV_NPOS && sv_find_char(name, ' ', 0) == SV_NPOS) return prefixed("https://", s);
    return str_from(s);
}
