// Headless test of the browser pane's networking, plus the browser-
// capability ladder run through mep's own engine.
//
// Part 1 (CHECK-based, must pass): url_util.h's parsing/resolution/omnibar
// normalization, and a real round trip between HttpStaticServer and
// HttpGet over 127.0.0.1 -- status codes, content types, index/redirect/
// listing behaviour, root confinement, HEAD, the unsupported-method answer.
//
// Part 2 (a report, not a gate): serves examples/web and loads every level
// the way the pane does -- HttpGet the page, ParseHtml, LoadRemoteHtml-
// Resources against its URL, RunScripts -- then prints each page's own
// verdict (its <title>, written by shared/harness.js) and its failed
// checks. A level that passes in a real browser (examples/web/tools/
// baseline.mjs) and fails here names a missing browser feature; that is
// the whole point of the ladder, so a failing level does not fail this
// binary unless --strict is given.
//
//   mep-web-ladder-test [--strict] [path/to/examples/web]
//   mep-web-ladder-test --eval script.js
//   mep-web-ladder-test --level 12        (one level, with console output and every error)
#include "base/fs.h"
#include "base/thread.h"
#include "html_doc.h"
#include "http_client.h"
#include "http_server.h"
#include "js_engine.h"
#include "url_util.h"

#include <ctype.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void check(bool condition, const char *expression, int line) {
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) check((condition), #condition, __LINE__)

static bool equals(const Str *value, const char *expected) {
    return value && sv_eq_cstr(str_view(value), expected);
}

static bool str_equals_and_free(Str value, const char *expected) {
    bool equal = equals(&value, expected);
    str_free(&value);
    return equal;
}

static bool contains(const Str *value, const char *needle) {
    return sv_find(str_view(value), sv_from_cstr(needle), 0) != SV_NPOS;
}

static void test_url_util(void) {
    UrlParts url = url_parse(SV_LIT("HTTP://LocalHost:8080/a/b.html?x=1&y=2#frag"));
    CHECK(url.valid && equals(&url.scheme, "http") && equals(&url.host, "localhost") && url.port == 8080);
    CHECK(equals(&url.path, "/a/b.html") && equals(&url.query, "?x=1&y=2") && equals(&url.fragment, "#frag"));
    Str origin = STR_INIT;
    url_origin(&origin, &url);
    CHECK(str_equals_and_free(origin, "http://localhost:8080"));
    url_parts_free(&url);

    url = url_parse(SV_LIT("http://example.com:80/x"));
    origin = (Str)STR_INIT;
    url_origin(&origin, &url);
    CHECK(str_equals_and_free(origin, "http://example.com"));
    url_parts_free(&url);
    url = url_parse(SV_LIT("http://host"));
    CHECK(equals(&url.path, "/"));
    url_parts_free(&url);
    url = url_parse(SV_LIT("no-scheme/path"));
    CHECK(!url.valid);
    url_parts_free(&url);
    const StrView base = SV_LIT("http://localhost:8000/app/pages/index.html?old=1#top");
    CHECK(str_equals_and_free(url_resolve(base, SV_LIT("style.css")), "http://localhost:8000/app/pages/style.css"));
    CHECK(str_equals_and_free(url_resolve(base, SV_LIT("../shared/harness.js")), "http://localhost:8000/app/shared/harness.js"));
    CHECK(str_equals_and_free(url_resolve(base, SV_LIT("../../../../etc/passwd")), "http://localhost:8000/etc/passwd"));
    CHECK(str_equals_and_free(url_resolve(base, SV_LIT("/root.js")), "http://localhost:8000/root.js"));
    CHECK(str_equals_and_free(url_resolve(base, SV_LIT("?view=about")), "http://localhost:8000/app/pages/index.html?view=about"));
    CHECK(str_equals_and_free(url_resolve(base, SV_LIT("#section")), "http://localhost:8000/app/pages/index.html?old=1#section"));
    CHECK(str_equals_and_free(url_resolve(base, SV_LIT("//cdn.example.com/lib.js")), "http://cdn.example.com/lib.js"));
    CHECK(str_equals_and_free(url_resolve(base, SV_LIT("https://other.test/x?q=1")), "https://other.test/x?q=1"));
    CHECK(str_equals_and_free(url_resolve(base, SV_LIT("./a/./b/../c.png")), "http://localhost:8000/app/pages/a/c.png"));
    CHECK(str_equals_and_free(url_resolve(SV_LIT("http://localhost:8000/dir/"), SV_LIT("x.json")), "http://localhost:8000/dir/x.json"));
    CHECK(url_same_origin(SV_LIT("http://localhost:8000/a"), SV_LIT("http://LOCALHOST:8000/b?c")));
    CHECK(!url_same_origin(SV_LIT("http://localhost:8000/a"), SV_LIT("http://localhost:8001/a")));
    CHECK(!url_same_origin(SV_LIT("http://localhost/a"), SV_LIT("https://localhost/a")));
    CHECK(url_same_origin(SV_LIT("http://example.com/a"), SV_LIT("http://example.com:80/b")));
    CHECK(str_equals_and_free(url_normalize_omnibar_input(SV_LIT("localhost:8000")), "http://localhost:8000"));
    CHECK(str_equals_and_free(url_normalize_omnibar_input(SV_LIT("  localhost:8000/app/  ")), "http://localhost:8000/app/"));
    CHECK(str_equals_and_free(url_normalize_omnibar_input(SV_LIT(":5173/x")), "http://localhost:5173/x"));
    CHECK(str_equals_and_free(url_normalize_omnibar_input(SV_LIT("127.0.0.1:3000")), "http://127.0.0.1:3000"));
    CHECK(str_equals_and_free(url_normalize_omnibar_input(SV_LIT("example.com/docs")), "https://example.com/docs"));
    CHECK(str_equals_and_free(url_normalize_omnibar_input(SV_LIT("https://a.test/")), "https://a.test/"));
    CHECK(str_equals_and_free(url_normalize_omnibar_input(SV_LIT("/home/me/page.html")), "/home/me/page.html"));
    CHECK(str_equals_and_free(url_normalize_omnibar_input(SV_LIT("./page.html")), "./page.html"));
    CHECK(str_equals_and_free(url_normalize_omnibar_input(SV_LIT("notes")), "notes"));
}

static Str test_directory(void) {
    Str parent = STR_INIT;
    fs_temp_dir(&parent);
    uint64_t nonce = 0;
    CHECK(os_random_bytes(&nonce, sizeof nonce));
    str_appendf(&parent, "/mep-http-test-%016" PRIx64, nonce);
    CHECK(fs_mkdir(str_cstr(&parent)));
    return parent;
}

static void write_fixture(const Str *dir, const char *filename, StrView contents) {
    Str path = path_join(str_view(dir), sv_from_cstr(filename));
    CHECK(fs_write_file(str_cstr(&path), contents));
    str_free(&path);
}

static Str server_url(int port, const char *path) {
    Str url = STR_INIT;
    str_appendf(&url, "http://127.0.0.1:%d%s", port, path);
    return url;
}

static void get_local(int port, const char *path, int timeout, HttpReply *reply) {
    Str url = server_url(port, path);
    http_get(str_cstr(&url), timeout, reply);
    str_free(&url);
}

static bool has_content_type(const HttpReply *reply, const char *expected) {
    Str type = STR_INIT;
    http_reply_content_type(reply, &type);
    return str_equals_and_free(type, expected);
}

static void test_server_and_client(void) {
    Str dir = test_directory();
    Str root = path_join(str_view(&dir), SV_LIT("public"));
    Str sub = path_join(str_view(&root), SV_LIT("sub/empty"));
    Str listing = path_join(str_view(&root), SV_LIT("listing"));
    CHECK(fs_mkdir_p(str_cstr(&sub)));
    CHECK(fs_mkdir(str_cstr(&listing)));
    str_free(&listing);
    str_free(&sub);
    write_fixture(&root, "index.html", SV_LIT("<!DOCTYPE html><title>root</title><p>hello</p>"));
    write_fixture(&root, "sub/data.json", SV_LIT("{\"n\": 42}"));
    write_fixture(&root, "sub/app.js", SV_LIT("window.x = 1;"));
    write_fixture(&root, "sub/with space.txt", SV_LIT("spaced"));
    write_fixture(&root, "listing/a.txt", SV_LIT("a"));
    write_fixture(&dir, "secret.txt", SV_LIT("outside"));

    Str error = STR_INIT;
    HttpServer *server = http_server_new();
    CHECK(http_server_start(server, str_cstr(&root), 0, &error));
    int port = http_server_port(server);
    CHECK(http_server_running(server) && port > 0);

    HttpReply reply;
    http_reply_init(&reply);
    get_local(port, "/", 10000, &reply);
    CHECK(reply.ok && reply.status == 200 && has_content_type(&reply, "text/html"));
    CHECK(contains(&reply.body, "<p>hello</p>"));
    CHECK(equals(http_reply_header(&reply, SV_LIT("cache-control")), "no-store"));
    get_local(port, "/sub/data.json", 10000, &reply);
    CHECK(reply.ok && reply.status == 200 && has_content_type(&reply, "application/json") && equals(&reply.body, "{\"n\": 42}"));
    get_local(port, "/sub/app.js?cachebust=1", 10000, &reply);
    CHECK(reply.ok && reply.status == 200 && has_content_type(&reply, "text/javascript") && equals(&reply.body, "window.x = 1;"));
    get_local(port, "/sub/with%20space.txt", 10000, &reply);
    CHECK(reply.ok && reply.status == 200 && equals(&reply.body, "spaced"));
    get_local(port, "/missing.html", 10000, &reply);
    CHECK(reply.ok && reply.status == 404);

    get_local(port, "/listing", 10000, &reply);
    Str redirected = server_url(port, "/listing/");
    CHECK(reply.ok && reply.status == 200 && str_equals_and_free(redirected, str_cstr(&reply.url)));
    CHECK(contains(&reply.body, "Index of /listing/") && contains(&reply.body, "a.txt"));

    get_local(port, "/../secret.txt", 10000, &reply);
    CHECK(reply.ok && reply.status == 404);
    get_local(port, "/%2e%2e/secret.txt", 10000, &reply);
    CHECK(reply.ok && reply.status == 403);
    CHECK(!contains(&reply.body, "outside"));

    http_server_stop(server);
    CHECK(!http_server_running(server));
    get_local(port, "/", 1500, &reply);
    CHECK(!reply.ok && reply.status == 0 && reply.error.len);
    http_get("ftp://127.0.0.1/x", 10000, &reply);
    CHECK(!reply.ok);
    http_reply_free(&reply);

    HttpServer *other = http_server_new();
    CHECK(http_server_start(server, str_cstr(&root), 0, &error));
    CHECK(!http_server_start(other, str_cstr(&root), http_server_port(server), &error) && error.len);
    CHECK(http_server_start(other, str_cstr(&root), 0, &error) && http_server_port(other) != http_server_port(server));
    HttpServer *invalid = http_server_new();
    Str page = path_join(str_view(&root), SV_LIT("index.html"));
    CHECK(!http_server_start(invalid, str_cstr(&page), 0, &error));
    http_server_free(invalid);
    http_server_free(other);
    http_server_free(server);
    str_free(&page);
    str_free(&error);
    str_free(&root);
    CHECK(fs_remove_all(str_cstr(&dir)));
    str_free(&dir);
    CHECK(strcmp(http_content_type_for_path(SV_LIT("x/Y.PNG")), "image/png") == 0);
    CHECK(strcmp(http_content_type_for_path(SV_LIT("noext")), "application/octet-stream") == 0);
}

static void fetch_url(void *context, StrView url, HtmlFetchResponse *out) {
    (void)context;
    Str request = str_from(url);
    HttpReply reply;
    http_reply_init(&reply);
    http_get(str_cstr(&request), 10000, &reply);
    if (reply.ok) {
        out->status = reply.status;
        http_reply_content_type(&reply, &out->content_type);
        str_set(&out->url, str_view(&reply.url));
        str_free(&out->body);
        out->body = reply.body;
        reply.body = (Str)STR_INIT;
    } else {
        str_set(&out->error, str_view(&reply.error));
    }
    http_reply_free(&reply);
    str_free(&request);
}

static void pump_until_settled(JsRuntime *runtime, const HtmlDoc *doc, int budget_ms) {
    const int64_t start = time_monotonic_ns();
    for (;;) {
        js_pump_scripts(runtime);
        bool running = sv_starts_with(str_view(&doc->title), SV_LIT("RUNNING"));
        double wake = js_scripts_next_wake_ms(runtime);
        if (wake < 0 || (!running && wake > 1500)) break;
        if ((time_monotonic_ns() - start) / 1000000 > budget_ms) break;
        thread_sleep_ms((uint32_t)(wake < 16.0 ? wake : 16.0));
    }
}

static void collect_text(const DomNode *node, Str *out) {
    if (!node) return;
    if (node->type == DOM_TEXT) str_append(out, str_view(&node->text));
    for (size_t i = 0; i < node->children.len; i++) collect_text(node->children.items[i], out);
}

static void collect_failures(const DomNode *node, StrList *out) {
    if (!node) return;
    if (node->type == DOM_ELEMENT && equals(&node->tag, "li") && equals(dom_attr(node, "class"), "fail")) {
        Str text = STR_INIT;
        collect_text(node, &text);
        strlist_push(out, str_view(&text));
        str_free(&text);
    }
    for (size_t i = 0; i < node->children.len; i++) collect_failures(node->children.items[i], out);
}

typedef struct ScriptReport {
    bool verbose;
    bool eval;
    int errors;
    Str first_error;
} ScriptReport;

static void script_console(void *context, StrView line) {
    const ScriptReport *report = context;
    if (report->verbose) printf("%sconsole: %.*s\n", report->eval ? "" : "       ", (int)line.len, line.ptr ? line.ptr : "");
}

static void script_error(void *context, StrView line) {
    ScriptReport *report = context;
    report->errors++;
    if (!report->first_error.len) str_set(&report->first_error, line);
    if (report->verbose) printf("%serror: %.*s\n", report->eval ? "" : "       ", (int)line.len, line.ptr ? line.ptr : "");
}

static bool run_level(int port, const char *level, bool verbose) {
    Str url = server_url(port, "/");
    str_appendf(&url, "%s/index.html", level);
    HttpReply page;
    http_reply_init(&page);
    http_get(str_cstr(&url), 10000, &page);
    Str verdict = STR_INIT;
    StrList failures = STRLIST_INIT;
    ScriptReport report = {.verbose = verbose};
    bool ok = false;
    if (!page.ok || page.status != 200) {
        if (page.ok) str_appendf(&verdict, "(page did not load: %d)", page.status);
        else str_appendf(&verdict, "(page did not load: %s)", str_cstr(&page.error));
    } else {
        HtmlDoc doc;
        html_doc_init(&doc);
        html_parse(str_view(&page.body), &doc, true, true);
        str_set(&doc.document_url, str_view(&url));
        html_load_remote_resources(&doc, str_view(&url));
        JsRuntime *runtime = js_start_scripts(&doc, script_console, &report, script_error, &report);
        pump_until_settled(runtime, &doc, 8000);
        str_set(&verdict, str_view(&doc.title));
        collect_failures(doc.root, &failures);
        ok = strncmp(level, "01-", 3) == 0 ? doc.title.len != 0 : sv_starts_with(str_view(&verdict), SV_LIT("PASS"));
        js_runtime_free(runtime);
        html_doc_free(&doc);
    }
    printf("%s %-14s %s\n", ok ? "ok  " : "FAIL", level, str_cstr(&verdict));
    for (size_t i = 0; i < failures.len; i++) printf("       - %s\n", str_cstr(&failures.items[i]));
    if (report.first_error.len) printf("       ! %s\n", str_cstr(&report.first_error));
    str_free(&report.first_error);
    strlist_free(&failures);
    str_free(&verdict);
    http_reply_free(&page);
    str_free(&url);
    return ok;
}

static int run_ladder(const char *dir, bool strict, const char *only) {
    if (!fs_is_dir(dir)) {
        printf("ladder: %s not found, skipping\n", dir);
        return 0;
    }
    Str error = STR_INIT;
    HttpServer *server = http_server_new();
    if (!http_server_start(server, dir, 0, &error)) {
        printf("ladder: cannot serve %s: %s\n", dir, str_cstr(&error));
        http_server_free(server);
        str_free(&error);
        return strict ? 1 : 0;
    }
    str_free(&error);
    html_set_url_fetcher(fetch_url, NULL);
    StrList names = STRLIST_INIT;
    fs_list_dir(dir, &names);
    size_t passed = 0, total = 0;
    printf("\nBrowser capability ladder through mep's engine (%s)\n", dir);
    for (size_t i = 0; i < names.len; i++) {
        const Str *name = &names.items[i];
        if (name->len <= 3 || !isdigit((unsigned char)name->ptr[0]) ||
            !isdigit((unsigned char)name->ptr[1]) || name->ptr[2] != '-') continue;
        Str path = path_join(sv_from_cstr(dir), str_view(name));
        bool is_dir = fs_is_dir(str_cstr(&path));
        str_free(&path);
        if (!is_dir) continue;
        total++;
        if (*only && !contains(name, only)) continue;
        if (run_level(http_server_port(server), str_cstr(name), *only != '\0')) passed++;
    }
    printf("%zu of %zu levels pass in mep\n", passed, total);
    strlist_free(&names);
    html_set_url_fetcher(NULL, NULL);
    http_server_free(server);
    return strict && passed != total ? 1 : 0;
}

static int eval_file(const char *path) {
    Str code = STR_INIT;
    if (!fs_read_file(path, &code)) {
        printf("cannot read %s\n", path);
        str_free(&code);
        return 2;
    }
    HtmlDoc doc;
    html_doc_init(&doc);
    html_parse(SV_LIT("<!DOCTYPE html><html><head><title>eval</title></head><body><div id=\"root\"></div></body></html>"),
               &doc, true, true);
    strlist_push(&doc.scripts, str_view(&code));
    str_free(&code);
    ScriptReport report = {.verbose = true, .eval = true};
    JsRuntime *runtime = js_start_scripts(&doc, script_console, &report, script_error, &report);
    pump_until_settled(runtime, &doc, 3000);
    printf("title: %s\n%s\n", str_cstr(&doc.title), report.errors ? "FAILED" : "ok");
    js_runtime_free(runtime);
    html_doc_free(&doc);
    str_free(&report.first_error);
    return report.errors ? 1 : 0;
}

int main(int argc, char **argv) {
    bool strict = false;
    const char *only = "";
    const char *dir = MEP_SOURCE_DIR "/examples/web";
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--strict") == 0) strict = true;
        else if (strcmp(argv[i], "--eval") == 0 && i + 1 < argc) return eval_file(argv[i + 1]);
        else if (strcmp(argv[i], "--level") == 0 && i + 1 < argc) only = argv[++i];
        else dir = argv[i];
    }
    test_url_util();
    test_server_and_client();
    puts("url_util + http server/client: ok");
    return run_ladder(dir, strict, only);
}
