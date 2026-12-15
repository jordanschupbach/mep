#include "html_doc.h"
#include "js_engine.h"
#include "svg_doc.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "base/fs.h"
#include "base/str.h"
#include "base/umap.h"

static void Check(bool condition, const char *expression, int line) {
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) Check((condition), #condition, __LINE__)

static DomNode *FindById(DomNode *node, const char *id) {
    if (!node) return NULL;
    if (sv_eq_cstr(dom_node_id(node), id)) return node;
    for (size_t i = 0; i < node->children.len; i++) {
        DomNode *found = FindById(node->children.items[i], id);
        if (found) return found;
    }
    return NULL;
}

/** @brief ParseHtml's defaults: a full document, styles computed. */
static void parse_html(const char *html, HtmlDoc *doc) { html_parse(sv_from_cstr(html), doc, true, true); }

static bool str_is(const Str *s, const char *want) { return sv_eq_cstr(str_view(s), want); }
static bool str_has(const Str *s, const char *needle) { return sv_find(str_view(s), sv_from_cstr(needle), 0) != SV_NPOS; }

/** @brief Whether attribute `name` contains `needle` (a missing attribute reads as ""). */
static bool attr_has(const DomNode *n, const char *name, const char *needle) {
    const Str *v = dom_attr(n, name);
    return v && str_has(v, needle);
}

/** @brief How many nodes under `root` match `selector`. */
static size_t query_count(DomNode *root, const char *selector) {
    DomNodePtrList l = {NULL, 0, 0};
    html_query_selector_all(root, sv_from_cstr(selector), &l);
    const size_t n = l.len;
    free(l.items);
    return n;
}

/** @brief Replaces the document's script list with the one script `js`. */
static void set_script(HtmlDoc *doc, const char *js) {
    strlist_free(&doc->scripts);
    strlist_push_cstr(&doc->scripts, js);
}

static void ignore_line(void *ctx, StrView line) {
    (void)ctx;
    (void)line;
}

/** @brief The error hook most scripts use: print the message and abort. */
static void err_nl(void *ctx, StrView line) {
    (void)ctx;
    Str s = str_from(line);
    fprintf(stderr, "%s\n", str_cstr(&s));
    str_free(&s);
    abort();
}

/** @brief The same hook as some scripts spell it: the format ends in a literal backslash-n (kept as it was). */
static void err_bs(void *ctx, StrView line) {
    (void)ctx;
    Str s = str_from(line);
    fprintf(stderr, "%s\\n", str_cstr(&s));
    str_free(&s);
    abort();
}

static void run_scripts(HtmlDoc *doc, JsLineFn on_error) { js_run_scripts(doc, ignore_line, NULL, on_error, NULL); }

static bool mentions_xml(const DomNode *d) {
    if (sv_find(str_view(&d->text), SV_LIT("xml"), 0) != SV_NPOS) return true;
    for (size_t i = 0; i < d->children.len; i++)
        if (mentions_xml(d->children.items[i])) return true;
    return false;
}

/** @brief The temp-dir path `name` (std::filesystem::temp_directory_path() / name). */
static Str temp_path(const char *name) {
    Str dir = STR_INIT;
    fs_temp_dir(&dir);
    Str p = path_join(str_view(&dir), sv_from_cstr(name));
    str_free(&dir);
    return p;
}

static void put_le(Str *wav, unsigned v, int bytes) {
    for (int i = 0; i < bytes; ++i) str_push(wav, (char)(unsigned char)((v >> (8 * i)) & 0xffU));
}

/** @brief BuildSvgDisplayList's default currentColor: opaque black. */
/** @brief ComputedStyle::Invisible(): laid out but not painted. */
static bool invisible(const ComputedStyle *st) { return st->visibility_hidden || st->faded; }

static const SvgPaint kBlackPaint = {true, 0, 0, 0, 255};

int main(void) {
    HtmlDoc doc;
    html_doc_init(&doc);
    parse_html("\n"
              "      <style>\n"
              "        .shell .card { color: red; padding: 1em 2px 3% 4px; }\n"
              "        main > .card[data-kind~=\"featured\"] { color: blue; width: 50%; box-sizing: border-box; }\n"
              "        #winner { color: green; margin: 2px auto; border: 3px solid #123456; font-family: serif; text-align: center; line-height: 2; letter-spacing: 2px; white-space: nowrap; }\n"
              "        li:nth-child(2) { font-weight: bold; }\n"
              "      </style>\n"
              "      <main class=\"shell\"><div id=\"winner\" class=\"card\" data-kind=\"new featured\">card</div></main>\n"
              "      <ul><li id=\"first\">one</li><li id=\"second\">two</li></ul>\n"
              "      <input id=\"check\" type=\"checkbox\" checked><textarea id=\"memo\">hello form</textarea><select id=\"choice\"><option value=\"a\">A</option><option value=\"b\" selected>B</option></select><details id=\"more\" open><summary>More</summary></details>\n"
              "    ", &doc);
    DomNode *winner = FindById(doc.root, "winner");
    DomNode *second = FindById(doc.root, "second");
    DomNode *first = FindById(doc.root, "first");
    DomNode *check = FindById(doc.root, "check");
    DomNode *memo = FindById(doc.root, "memo");
    DomNode *choice = FindById(doc.root, "choice");
    DomNode *more = FindById(doc.root, "more");
    CHECK(winner && second && first && check && memo && choice && more);
    CHECK(winner->style.has_color && winner->style.color_g == 158);
    CHECK(winner->style.width.set && winner->style.width.unit == CSS_UNIT_PERCENT && winner->style.width.value == 50.0f);
    CHECK(winner->style.border_box);
    CHECK(winner->style.margin.left.auto_value && winner->style.margin.right.auto_value);
    CHECK(winner->style.padding.top.unit == CSS_UNIT_EM && winner->style.padding.top.value == 1.0f);
    CHECK(winner->style.padding.bottom.unit == CSS_UNIT_PERCENT && winner->style.padding.bottom.value == 3.0f);
    CHECK(winner->style.border_top.present && winner->style.border_top.width_px == 3.0f && winner->style.border_top.r == 0x12);
    CHECK(winner->style.font_family == HTML_FAMILY_SERIF);
    CHECK(winner->style.text_align == HTML_ALIGN_CENTER);
    CHECK(winner->style.line_height_multiplier == 2.0f && winner->style.letter_spacing.set &&
          winner->style.letter_spacing.value == 2.0f && winner->style.white_space == HTML_WS_NOWRAP);
    CHECK(second->style.bold && !first->style.bold);
    CHECK(!first->style.list_marker_none);
    CHECK(check->form_checked && str_is(&memo->form_value, "hello form") && str_is(&choice->form_value, "b") && more->details_open);
    set_script(&doc, "document.querySelector('.card').textContent = 'selected'; document.title = document.querySelectorAll('li').length;");
    run_scripts(&doc, err_nl);
    CHECK(winner->children.len == 1 && str_is(&winner->children.items[0]->text, "selected"));
    CHECK(str_is(&doc.title, "2"));
    set_script(&doc, "var made = document.createElement('p'); made.setAttribute('id', 'made'); made.appendChild(document.createTextNode('created')); document.querySelector('main').appendChild(made);");
    run_scripts(&doc, err_nl);
    DomNode *made = FindById(doc.root, "made");
    CHECK(made && made->parent && str_is(&made->parent->tag, "main") && made->children.len == 1 && str_is(&made->children.items[0]->text, "created"));
    set_script(&doc, "document.querySelector('#made').classList.add('active'); document.querySelector('#made').style.backgroundColor = 'red'; document.querySelector('#made').value = 'live'; document.title = document.querySelector('#first').nextElementSibling.textContent;");
    run_scripts(&doc, err_nl);
    CHECK(sv_eq_cstr(dom_node_class(made), "active") && str_is(&made->form_value, "live") && str_is(&doc.title, "two") && attr_has(made, "style", "background-color: red"));
    set_script(&doc, "document.title = window.getComputedStyle(document.querySelector('#winner')).color;");
    run_scripts(&doc, err_nl);
    CHECK(str_is(&doc.title, "#2e9e4a"));
    set_script(&doc, "document.querySelector('#made').innerHTML = '<span id=\"nested\">serialized</span>'; document.title = document.querySelector('#made').innerHTML;");
    run_scripts(&doc, err_nl);
    DomNode *nested = FindById(doc.root, "nested");
    CHECK(nested && nested->parent == made && str_has(&doc.title, "serialized"));
    set_script(&doc, "document.querySelector('#more').open = false;");
    run_scripts(&doc, err_nl);
    CHECK(!more->details_open);
    // element.querySelector(':scope > ...') is rooted at the element: it matches
    // only its own direct-child chain, NOT a matching descendant deeper in the
    // subtree. (The nav-menu regression: `:scope` used to match any element, so
    // `:scope > .nav-row > a` leaked into nested lists and returned the wrong
    // node.) Here #outer has its own .nav-row>a plus a nested one; the scoped
    // query must see 1, the plain descendant query 2.
    HtmlDoc scope_doc;
    html_doc_init(&scope_doc);
    parse_html("<ul><li id=\"outer\"><div class=\"nav-row\"><a>OUTER</a></div>"
              "<ul><li><div class=\"nav-row\"><a>INNER</a></div></li></ul></li></ul>"
              "<script>var o=document.getElementById('outer');"
              "document.title=o.querySelectorAll(':scope > .nav-row > a').length+':'"
              "+o.querySelectorAll('.nav-row > a').length+':'"
              "+o.querySelector(':scope > .nav-row > a').textContent;</script>",
              &scope_doc);
    run_scripts(&scope_doc, err_nl);
    CHECK(str_is(&scope_doc.title, "1:2:OUTER"));
    // CSS transform parsing + reactive re-cascade on a class toggle -- the
    // off-canvas drawer idiom: hidden by translateX(-100%), revealed when <body>
    // gains .nav-open. Verifies (a) transform parses to a Percent length, (b) a
    // scripted classList change flags a restyle (TakeHtmlStyleDirty), and (c)
    // after re-cascading, the drawer's transform swaps to translateX(0).
    HtmlDoc drawer;
    html_doc_init(&drawer);
    parse_html("<style>#d{position:fixed;transform:translateX(-100%)} body.nav-open #d{transform:translateX(0)}</style>"
              "<div id=\"d\">drawer</div>",
              &drawer);
    DomNode *d = FindById(drawer.root, "d");
    CHECK(d && d->style.has_transform && d->style.transform_x.set);
    CHECK(d->style.transform_x.value == -100.0f && d->style.transform_x.unit == CSS_UNIT_PERCENT);
    (void)js_take_html_style_dirty();  // clear any state from parse/prior tests
    set_script(&drawer, "document.body.classList.add('nav-open');");
    run_scripts(&drawer, err_nl);
    CHECK(js_take_html_style_dirty());  // the class mutation flagged a restyle...
    html_compute_styles(&drawer);  // ...which the host answers by re-cascading
    CHECK(d->style.has_transform && d->style.transform_x.value == 0.0f);
    // classList.toggle's optional `force` argument pins the outcome instead
    // of flipping -- pages use toggle(name, state) as an idempotent sync
    // (yappopotamus's `toggle('nav-collapsed', contains('nav-collapsed'))`
    // startup call must be a no-op, not an add).
    HtmlDoc toggle_force;
    html_doc_init(&toggle_force);
    parse_html("<div id=\"t\"></div><script>var t=document.getElementById('t');"
              "document.title=[t.classList.toggle('a',false),t.classList.contains('a'),"
              "t.classList.toggle('a',true),t.classList.contains('a'),"
              "t.classList.toggle('a',true),t.classList.contains('a'),"
              "t.classList.toggle('a')].join(':');</script>",
              &toggle_force);
    run_scripts(&toggle_force, err_nl);
    CHECK(str_is(&toggle_force.title, "false:false:true:true:true:true:false"));
    // CSS ::before/::after generated content, viewport units, and px/rem
    // calc() folding -- the sidebar/collapse-button idioms: an icon-only
    // button's glyph exists only as `content`, the sidebar's height is 100vh
    // (what makes it independently scrollable), and the button is placed by
    // `left: calc(220px - 2.3rem)` (= 183.2 CSS px).
    HtmlDoc pseudo;
    html_doc_init(&pseudo);
    parse_html("<style>#b::before{content:\"\\2039\"} #b::after{content:'!'}"
              " #s{height:100vh;width:82vw} #p{left:calc(220px - 2.3rem)}</style>"
              "<button id=\"b\"></button><div id=\"s\"></div><div id=\"p\"></div>",
              &pseudo);
    DomNode *pb = FindById(pseudo.root, "b");
    CHECK(pb && str_is(&pb->style.content_before, "\xE2\x80\xB9") && str_is(&pb->style.content_after, "!"));
    DomNode *ps = FindById(pseudo.root, "s");
    CHECK(ps && ps->style.height.set && ps->style.height.unit == CSS_UNIT_VH && ps->style.height.value == 100.0f);
    CHECK(ps->style.width.set && ps->style.width.unit == CSS_UNIT_VW && ps->style.width.value == 82.0f);
    DomNode *pp = FindById(pseudo.root, "p");
    CHECK(pp && pp->style.pos_left.set && pp->style.pos_left.unit == CSS_UNIT_PX);
    CHECK(pp->style.pos_left.value > 183.1f && pp->style.pos_left.value < 183.3f);
    // querySelector never matches a pseudo-element selector.
    CHECK(query_count(pseudo.root, "#b::before") == 0);
    // Attribute-selector operators: ^= prefix (the `a[href^="#"]` in-page
    // anchor idiom scroll-spies are built from), $= suffix, *= substring,
    // |= exact-or-dash-prefix.
    HtmlDoc attrops;
    html_doc_init(&attrops);
    parse_html("<a id=\"x\" href=\"#intro\" lang=\"en-US\" class=\"c\"></a>"
              "<a id=\"y\" href=\"/page.html\"></a>",
              &attrops);
    CHECK(query_count(attrops.root, "a[href^=\"#\"]") == 1);
    CHECK(query_count(attrops.root, "a[href$=\".html\"]") == 1);
    CHECK(query_count(attrops.root, "a[href*=\"age\"]") == 1);
    CHECK(query_count(attrops.root, "a[lang|=\"en\"]") == 1);
    CHECK(query_count(attrops.root, "a[lang|=\"e\"]") == 0);
    // An XML prolog (an SVG file's first line) is not text.
    HtmlDoc prolog;
    html_doc_init(&prolog);
    parse_html("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<svg width=\"10\" height=\"10\"></svg>", &prolog);
    CHECK(query_count(prolog.root, "svg") == 1);
    CHECK(!mentions_xml(prolog.root));
    // The Firefox-look CSS pass: border-radius/box-shadow (rounded shadowed
    // cards), flex centering flags, text-transform, multi-column, and
    // border-collapse all parse into ComputedStyle; array elision parses in
    // scripts (MathJax's minified `[,,x]` idiom).
    HtmlDoc slick;
    html_doc_init(&slick);
    parse_html("<style>#card{border-radius:8px;box-shadow:0 6px 18px rgba(0,0,0,0.5);"
              "align-items:center;justify-content:center;text-transform:uppercase;letter-spacing:2px}"
              " #cols{columns:2;column-gap:1.6rem} #t{border-collapse:collapse}</style>"
              "<div id=\"card\"><span id=\"kid\">hi</span></div><div id=\"cols\"></div><table id=\"t\"></table>"
              "<script>var a=[,,3]; document.title=a.length+':'+(a[0]===undefined)+':'+a[2];</script>",
              &slick);
    DomNode *card = FindById(slick.root, "card");
    CHECK(card && card->style.border_radius.set && card->style.border_radius.value == 8.0f);
    CHECK(card->style.has_shadow && card->style.shadow_blur.set && card->style.shadow_blur.value == 18.0f);
    CHECK(card->style.shadow_a == 128 || card->style.shadow_a == 127);  // rgba .5 alpha
    CHECK(card->style.align_items_center && card->style.justify_content_center);
    CHECK(card->style.text_transform == CSS_TT_UPPER);
    DomNode *kid = FindById(slick.root, "kid");
    CHECK(kid && kid->style.text_transform == CSS_TT_UPPER);  // inherits
    DomNode *cols = FindById(slick.root, "cols");
    CHECK(cols && cols->style.column_count == 2 && cols->style.column_gap.set &&
          cols->style.column_gap.unit == CSS_UNIT_REM);
    DomNode *tbl = FindById(slick.root, "t");
    CHECK(tbl && tbl->style.border_collapse);
    run_scripts(&slick, err_nl);
    CHECK(str_is(&slick.title, "3:true:3"));
    // EventSource is stubbed (SSE unsupported) rather than undefined, so a page's
    // live-reload client constructs + uses it without a ReferenceError killing the
    // rest of its <script>. If it threw, RunScripts' error hook would abort below.
    HtmlDoc sse;
    html_doc_init(&sse);
    parse_html("<script>var es = new EventSource('/events'); es.addEventListener('message', function(){}); es.close();"
              " document.title = 'sse:' + (es.url) + ':' + es.readyState;</script>",
              &sse);
    run_scripts(&sse, err_nl);
    CHECK(str_is(&sse.title, "sse:/events:2"));  // url echoed; close() set readyState=CLOSED(2)
    HtmlDoc document_roots;
    html_doc_init(&document_roots);
    parse_html("<html><head><title>roots</title></head><body id=\"body\">body</body></html><script>document.title = document.documentElement.tagName + document.head.tagName + document.body.tagName;</script>", &document_roots);
    run_scripts(&document_roots, err_nl);
    CHECK(str_is(&document_roots.title, "HTMLHEADBODY"));  // tagName is uppercase for HTML elements
    HtmlDoc modern_operators;
    html_doc_init(&modern_operators);
    parse_html("<script>var missing = null?.name ?? 'fallback'; var zero = ({x: 0})?.x ?? 7; var called = null?.fn() ?? 'not-called'; document.title = missing + ':' + zero + ':' + called;</script>", &modern_operators);
    run_scripts(&modern_operators, err_nl);
    CHECK(str_is(&modern_operators.title, "fallback:0:not-called"));
    HtmlDoc iteration;
    html_doc_init(&iteration);
    parse_html("<script>var sum = 0; for (let value of [1, 2, 3]) { sum += value; } var count = 0; for (var key in {a: 1, b: 2}) { count++; } var last = 0; for (last of [4]) {} document.title = sum + ':' + count + ':' + last;</script>", &iteration);
    run_scripts(&iteration, err_nl);
    CHECK(str_is(&iteration.title, "6:2:4"));
    HtmlDoc switch_doc;
    html_doc_init(&switch_doc);
    parse_html("<script>var result = ''; switch (2) { case 1: result = 'one'; break; case 2: result = 'two'; case 3: result += '-fallthrough'; break; default: result = 'default'; } document.title = result;</script>", &switch_doc);
    run_scripts(&switch_doc, err_nl);
    CHECK(str_is(&switch_doc.title, "two-fallthrough"));
    HtmlDoc labels;
    html_doc_init(&labels);
    parse_html("<script>var sum = 0; outer: for (let i = 0; i < 3; i++) { for (let j = 0; j < 3; j++) { if (j == 1) continue outer; sum++; } } done: { sum++; break done; sum += 100; } document.title = sum;</script>", &labels);
    run_scripts(&labels, err_nl);
    CHECK(str_is(&labels.title, "4"));
    HtmlDoc default_params;
    html_doc_init(&default_params);
    parse_html("<script>function greet(name = 'world', punctuation = '!') { return name + punctuation; } var add = function(a, b = a) { return a + b; }; var twice = (n = 2) => n * 2; var x = 4; var packed = {x}; var property = 'answer'; var enhanced = {[property]: 42, triple(n) { return n * 3; }}; document.title = greet() + ':' + greet('mep', '?') + ':' + add(3) + ':' + twice() + ':' + packed.x + ':' + enhanced.answer + ':' + enhanced.triple(2);</script>", &default_params);
    run_scripts(&default_params, err_nl);
    CHECK(str_is(&default_params.title, "world!:mep?:6:4:4:42:6"));
    HtmlDoc spread_rest;
    html_doc_init(&spread_rest);
    parse_html("<script>function sum(first, ...rest) { return first + rest[0] + rest[1]; } var tailCount = (...items) => items.length; var tail = [2, 3]; var values = [1, ...tail, 4]; var base = {a: 1}; var extended = {...base, b: 2}; document.title = values.length + ':' + sum(...values) + ':' + tailCount(...values) + ':' + extended.a + ':' + extended.b;</script>", &spread_rest);
    run_scripts(&spread_rest, err_nl);
    CHECK(str_is(&spread_rest.title, "4:6:4:1:2"));
    HtmlDoc destructuring;
    html_doc_init(&destructuring);
    parse_html("<script>var [first, , {value: nested = 9}] = [1, 2, {}]; var {a, b: renamed = 4, deep: [last]} = {a: 3, deep: [7]}; document.title = first + ':' + nested + ':' + a + ':' + renamed + ':' + last;</script>", &destructuring);
    run_scripts(&destructuring, err_bs);
    CHECK(str_is(&destructuring.title, "1:9:3:4:7"));
    HtmlDoc destructuring_assignment;
    html_doc_init(&destructuring_assignment);
    parse_html("<script>var x = 0, y = 0, label = ''; ([x, {deep: [y = 8]}] = [5, {deep: []}]); ({label} = {label: 'named'}); document.title = x + ':' + y + ':' + label;</script>", &destructuring_assignment);
    run_scripts(&destructuring_assignment, err_bs);
    CHECK(str_is(&destructuring_assignment.title, "5:8:named"));
    HtmlDoc destructuring_params;
    html_doc_init(&destructuring_params);
    parse_html("<script>function describe([first, {name = 'none'}], {count}) { return first + ':' + name + ':' + count; } var read = ({value}) => value; document.title = describe([2, {}], {count: 3}) + ':' + read({value: 4});</script>", &destructuring_params);
    run_scripts(&destructuring_params, err_bs);
    CHECK(str_is(&destructuring_params.title, "2:none:3:4"));
    HtmlDoc classes;
    html_doc_init(&classes);
    parse_html("<script>class Counter { static count = 2; constructor(value) { this.value = value; } add(amount) { this.value += amount; return this.value; } static named() { return 'counter'; } } var counter = new Counter(2); document.title = counter.add(3) + ':' + Counter.named() + ':' + Counter.count;</script>", &classes);
    run_scripts(&classes, err_bs);
    CHECK(str_is(&classes.title, "5:counter:2"));
    HtmlDoc class_inheritance;
    html_doc_init(&class_inheritance);
    parse_html("<script>class Base { constructor(value) { this.value = value; } describe() { return this.value; } } class Child extends Base { constructor(value) { super(value + 1); } describe() { return super.describe() + 1; } double() { return this.value * 2; } } var child = new Child(4); document.title = child.describe() + ':' + child.double();</script>", &class_inheritance);
    run_scripts(&class_inheritance, err_bs);
    CHECK(str_is(&class_inheritance.title, "6:10"));
    HtmlDoc class_accessors;
    html_doc_init(&class_accessors);
    parse_html("<script>class Box { constructor(value) { this.raw = value; } get value() { return this.raw + 1; } set value(next) { this.raw = next * 2; } } var box = new Box(2); var before = box.value; box.value = 4; document.title = before + ':' + box.value;</script>", &class_accessors);
    run_scripts(&class_accessors, err_bs);
    CHECK(str_is(&class_accessors.title, "3:9"));
    HtmlDoc class_private_fields;
    html_doc_init(&class_private_fields);
    parse_html("<script>class Secret { #value = 2; constructor(value) { this.#value = value; } reveal() { return this.#value; } } class DefaultSecret { #value = 3; reveal() { return this.#value; } } var secret = new Secret(7); var defaultSecret = new DefaultSecret(); document.title = secret.reveal() + ':' + defaultSecret.reveal();</script>", &class_private_fields);
    run_scripts(&class_private_fields, err_bs);
    CHECK(str_is(&class_private_fields.title, "7:3"));
    HtmlDoc generators;
    html_doc_init(&generators);
    parse_html("<script>function* sequence(start) { yield start; yield start + 1; } var iterator = sequence(4); var first = iterator.next(); var second = iterator.next(); var done = iterator.next(); document.title = first.value + ':' + first.done + ':' + second.value + ':' + done.done;</script>", &generators);
    run_scripts(&generators, err_bs);
    CHECK(str_is(&generators.title, "4:false:5:true"));
    HtmlDoc object_prototypes;
    html_doc_init(&object_prototypes);
    parse_html("<script>var proto = {greet: function() { return this.name; }}; var item = Object.create(proto); item.name = 'mep'; var same = Object.getPrototypeOf(item) === proto; Object.setPrototypeOf(item, proto); var data = {value: 2}; Object.defineProperty(data, 'double', {get: function() { return this.value * 2; }, set: function(next) { this.value = next / 2; }}); var before = data.double; data.double = 10; var descriptor = Object.getOwnPropertyDescriptor(data, 'double'); Object.freeze(item); item.name = 'blocked'; document.title = item.greet() + ':' + same + ':' + before + ':' + data.value + ':' + (descriptor.get !== undefined) + ':' + item.hasOwnProperty('name') + ':' + item.toString() + ':' + (Object.getPrototypeOf({}) === Object.prototype);</script>", &object_prototypes);
    run_scripts(&object_prototypes, err_bs);
    CHECK(str_is(&object_prototypes.title, "mep:true:4:5:true:true:[object Object]:true"));
    HtmlDoc array_mutators;
    html_doc_init(&array_mutators);
    parse_html("<script>var values = [3, 1, 2]; var removed = values.splice(1, 1, 8, 9); values.sort(); var flattened = [1, [2, [3]]].flat(2); document.title = removed[0] + ':' + values.join(',') + ':' + flattened.join(',');</script>", &array_mutators);
    run_scripts(&array_mutators, err_bs);
    CHECK(str_is(&array_mutators.title, "1:2,3,8,9:1,2,3"));
    HtmlDoc array_callbacks;
    html_doc_init(&array_callbacks);
    parse_html("<script>var values = [1, 2, 3, 4]; var mapped = values.map(function(value) { return value * 2; }); var filtered = mapped.filter(function(value) { return value > 4; }); var total = filtered.reduce(function(sum, value) { return sum + value; }, 0); var found = values.find(function(value) { return value > 2; }); var index = values.findIndex(function(value) { return value === 4; }); document.title = filtered.join(',') + ':' + total + ':' + found + ':' + index + ':' + values.some(function(value) { return value === 2; }) + ':' + values.every(function(value) { return value > 0; });</script>", &array_callbacks);
    run_scripts(&array_callbacks, err_bs);
    CHECK(str_is(&array_callbacks.title, "6,8:14:3:3:true:true"));
    HtmlDoc string_methods;
    html_doc_init(&string_methods);
    parse_html("<script>var text = '  hello world  '; var words = text.trim().split(' '); document.title = words[0].toUpperCase() + ':' + words[1].slice(1) + ':' + 'x'.padStart(3, '0') + ':' + 'ha'.repeat(2) + ':' + 'one one'.replaceAll('one', 'two') + ':' + 'hello'.includes('ell');</script>", &string_methods);
    run_scripts(&string_methods, err_bs);
    CHECK(str_is(&string_methods.title, "HELLO:orld:00x:haha:two two:true"));
    HtmlDoc tagged_templates;
    html_doc_init(&tagged_templates);
    parse_html("<script>function tag(parts, name) { return '[' + parts[0] + name + parts[1] + ']'; } var name = 'mep'; document.title = tag`hello ${name}!`;</script>", &tagged_templates);
    run_scripts(&tagged_templates, err_bs);
    CHECK(str_is(&tagged_templates.title, "[hello mep!]"));
    HtmlDoc number_predicates;
    html_doc_init(&number_predicates);
    parse_html("<script>document.title = Number.isInteger(3) + ':' + Number.isInteger(3.5) + ':' + Number.isFinite(4) + ':' + (3.14159).toFixed(2) + ':' + (12.345).toPrecision(4);</script>", &number_predicates);
    run_scripts(&number_predicates, err_bs);
    CHECK(str_is(&number_predicates.title, "true:false:true:3.14:12.35"));
    HtmlDoc json_values;
    html_doc_init(&json_values);
    parse_html("<script>var parsed = JSON.parse('{\"name\":\"mep\",\"values\":[1,true,null]}'); document.title = parsed.name + ':' + parsed.values[0] + ':' + JSON.stringify({ok: true, items: [2, 'x']});</script>", &json_values);
    run_scripts(&json_values, err_bs);
    CHECK(str_is(&json_values.title, "mep:1:{\"ok\":true,\"items\":[2,\"x\"]}") || str_is(&json_values.title, "mep:1:{\"items\":[2,\"x\"],\"ok\":true}"));
    HtmlDoc regexp;
    html_doc_init(&regexp);
    parse_html("<script>var expression = RegExp('(me)p', 'i'); var match = expression.exec('xxMEPyy'); var global = RegExp('a', 'g'); var first = global.exec('aba'); var second = global.exec('aba'); document.title = expression.test('Mep') + ':' + match[0] + ':' + match[1] + ':' + match.index + ':' + 'mep mep'.replaceAll(expression, 'X') + ':' + 'mep'.match(expression)[1] + ':' + first.index + ':' + second.index + ':' + global.lastIndex;</script>", &regexp);
    run_scripts(&regexp, err_bs);
    CHECK(str_is(&regexp.title, "true:MEP:ME:2:X X:me:0:2:3"));
    // An exception thrown inside a callback a native function calls (map,
    // forEach, call) reaches the catch as itself -- it used to arrive as
    // an Error with an empty message. And a Unicode property escape, which
    // mep_regex would read as literals, is an error rather than a regex
    // silently matching something else (mep-ts-generate relies on both).
    HtmlDoc rethrow;
    html_doc_init(&rethrow);
    parse_html("<script>var log = [];"
              "try { [1].map(function () { throw new TypeError('boom'); }); } catch (e) { log.push(e instanceof TypeError && e.message); }"
              "var thrown = {}; try { [1].forEach(function () { throw thrown; }); } catch (e) { log.push(e === thrown); }"
              "try { (function () { throw 7; }).call(null); } catch (e) { log.push(e); }"
              "try { 'abc'.replace(/\\p{L}/gu, 'x'); } catch (e) { log.push(e.message.indexOf('property escapes') >= 0); }"
              "try { new RegExp('\\\\P{L}', 'u'); } catch (e) { log.push('ctor'); }"
              "document.title = log.join(':');</script>",
              &rethrow);
    run_scripts(&rethrow, err_nl);
    CHECK(str_is(&rethrow.title, "boom:true:7:true:ctor"));
    HtmlDoc function_helpers;
    html_doc_init(&function_helpers);
    parse_html("<script>function add(a, b) { return this.base + a + b; } var context = {base: 2}; var bound = add.bind(context, 3); document.title = add.call(context, 1, 2) + ':' + add.apply(context, [2, 3]) + ':' + bound(4);</script>", &function_helpers);
    run_scripts(&function_helpers, err_bs);
    CHECK(str_is(&function_helpers.title, "5:7:9"));
    HtmlDoc collections;
    html_doc_init(&collections);
    parse_html("<script>var map = new Map([['a', 1]]); map.set('b', 2); var set = new Set([1, 2, 1]); set.add(3); var weak = new WeakMap(); weak.set('key', 4); var total = 0; for (var item of set) total += item; var key = ''; for (var pair of map) key += pair[0]; document.title = map.get('a') + ':' + map.size + ':' + set.has(2) + ':' + set.size + ':' + map.delete('b') + ':' + weak.get('key') + ':' + total + ':' + key;</script>", &collections);
    run_scripts(&collections, err_bs);
    CHECK(str_is(&collections.title, "1:2:true:3:true:4:6:ab"));
    HtmlDoc error_objects;
    html_doc_init(&error_objects);
    parse_html("<script>var error = new TypeError('invalid value'); document.title = error.name + ':' + error.message + ':' + error.stack;</script>", &error_objects);
    run_scripts(&error_objects, err_bs);
    CHECK(str_is(&error_objects.title, "TypeError:invalid value:TypeError: invalid value"));
    HtmlDoc exceptions;
    html_doc_init(&exceptions);
    parse_html("<script>var order = ''; try { throw new RangeError('bad'); } catch (error) { order = error.name + ':' + error.message; } finally { order += ':finally'; } document.title = order;</script>", &exceptions);
    run_scripts(&exceptions, err_bs);
    CHECK(str_is(&exceptions.title, "RangeError:bad:finally"));
    HtmlDoc reflect;
    html_doc_init(&reflect);
    parse_html("<script>var value = {a: 1}; Reflect.set(value, 'b', 2); var keys = Reflect.ownKeys(value); document.title = Reflect.get(value, 'b') + ':' + Reflect.has(value, 'a') + ':' + Reflect.deleteProperty(value, 'a') + ':' + Reflect.has(value, 'a') + ':' + keys.length;</script>", &reflect);
    run_scripts(&reflect, err_bs);
    CHECK(str_is(&reflect.title, "2:true:true:false:2"));
    HtmlDoc symbols;
    html_doc_init(&symbols);
    parse_html("<script>var first = Symbol('token'); var second = Symbol('token'); document.title = (first === second) + ':' + (Symbol.iterator === Symbol.iterator) + ':' + first.description;</script>", &symbols);
    run_scripts(&symbols, err_bs);
    CHECK(str_is(&symbols.title, "false:true:token"));
    HtmlDoc proxy;
    html_doc_init(&proxy);
    parse_html("<script>var target = {value: 2}; var proxy = new Proxy(target, {get: function(object, key) { return key === 'value' ? object[key] * 2 : object[key]; }, set: function(object, key, value) { object[key] = value + 1; return true; }}); var before = proxy.value; proxy.value = 4; document.title = before + ':' + target.value;</script>", &proxy);
    run_scripts(&proxy, err_bs);
    CHECK(str_is(&proxy.title, "4:5"));
    HtmlDoc storage;
    html_doc_init(&storage);
    parse_html("<script>localStorage.setItem('theme', 'dark'); sessionStorage.setItem('step', 2); var theme = window.localStorage.getItem('theme'); sessionStorage.removeItem('step'); document.title = theme + ':' + (sessionStorage.getItem('step') === null);</script>", &storage);
    run_scripts(&storage, err_bs);
    CHECK(str_is(&storage.title, "dark:true"));
    HtmlDoc cookies;
    html_doc_init(&cookies);
    parse_html("<script>document.cookie = 'theme=dark'; document.title = document.cookie;</script>", &cookies);
    run_scripts(&cookies, err_bs);
    CHECK(str_is(&cookies.title, "theme=dark"));
    HtmlDoc history;
    html_doc_init(&history);
    parse_html("<script>history.pushState({page: 2}, '', '/settings?tab=general#theme'); window.location = '/home#top'; document.title = window.location.pathname + ':' + location.search + ':' + location.hash + ':' + history.state.page;</script>", &history);
    run_scripts(&history, err_bs);
    CHECK(str_is(&history.title, "/home::#top:2"));
    HtmlDoc history_navigation;
    html_doc_init(&history_navigation);
    parse_html("<script>var event_log = ''; window.onpopstate = function(event) { event_log = event.state.page + ':' + location.pathname; }; history.pushState({page: 1}, '', '/one'); history.pushState({page: 2}, '', '/two'); history.back(); document.title = event_log + ':' + history.state.page + ':' + history.length;</script>", &history_navigation);
    run_scripts(&history_navigation, err_bs);
    CHECK(str_is(&history_navigation.title, "1:/one:1:3"));
    HtmlDoc location_methods;
    html_doc_init(&location_methods);
    parse_html("<script>location.assign('/first?query=yes#anchor'); location.replace('/final#done'); location.reload(); document.title = location.href + ':' + location.pathname + ':' + location.search + ':' + location.hash;</script>", &location_methods);
    run_scripts(&location_methods, err_bs);
    CHECK(str_is(&location_methods.title, "/final#done:/final::#done"));
    HtmlDoc focus;
    html_doc_init(&focus);
    parse_html("<style>input:focus { color: red; }</style><input id=\"field\"><script>document.getElementById('field').focus(); document.title = document.activeElement.tagName;</script>", &focus);
    run_scripts(&focus, err_bs);
    DomNode *focused_field = FindById(focus.root, "field");
    CHECK(focused_field && focused_field->interaction_focus && str_is(&focus.title, "INPUT") && focused_field->style.has_color && focused_field->style.color_r == 0xdc && focused_field->style.color_g == 0x32);
    HtmlDoc microtasks;
    html_doc_init(&microtasks);
    parse_html("<script>var order = 'sync'; queueMicrotask(function() { order += ':first'; queueMicrotask(function() { document.title = order + ':second'; }); });</script>", &microtasks);
    run_scripts(&microtasks, err_bs);
    CHECK(str_is(&microtasks.title, "sync:first:second"));
    HtmlDoc timers;
    html_doc_init(&timers);
    parse_html("<script>var order = 'sync'; queueMicrotask(function() { order += ':micro'; }); var canceled = setTimeout(function() { order += ':canceled'; }, 0); clearTimeout(canceled); setTimeout(function(label) { document.title = order + ':' + label; }, 0, 'timer');</script>", &timers);
    run_scripts(&timers, err_bs);
    CHECK(str_is(&timers.title, "sync:micro:timer"));
    HtmlDoc animation_frames;
    html_doc_init(&animation_frames);
    parse_html("<script>var canceled = requestAnimationFrame(function() { document.title = 'canceled'; }); cancelAnimationFrame(canceled); requestAnimationFrame(function(timestamp) { document.title = typeof timestamp; });</script>", &animation_frames);
    run_scripts(&animation_frames, err_bs);
    CHECK(str_is(&animation_frames.title, "number"));
    HtmlDoc promises;
    html_doc_init(&promises);
    parse_html("<script>var order = 'sync'; Promise.resolve(2).then(function(value) { order += ':' + value; return value + 1; }).then(function(value) { order += ':' + value; return Promise.reject('no'); }).catch(function(reason) { order += ':' + reason; return Promise.all([Promise.resolve(4), 5]); }).then(function(values) { return Promise.race([values[0], 9]); }).then(function(value) { return Promise.allSettled([Promise.resolve(value), Promise.reject('bad')]); }).finally(function() { order += ':final'; }).then(function(values) { document.title = order + ':' + values[0].value + ':' + values[0].status + ':' + values[1].reason; });</script>", &promises);
    run_scripts(&promises, err_bs);
    CHECK(str_is(&promises.title, "sync:2:3:no:final:4:fulfilled:bad"));
    HtmlDoc async_functions;
    html_doc_init(&async_functions);
    parse_html("<script>async function increment() { var value = await new Promise(function(resolve) { queueMicrotask(function() { resolve(6); }); }); return value + 1; } increment().then(function(value) { document.title = 'async:' + value; });</script>", &async_functions);
    run_scripts(&async_functions, err_bs);
    CHECK(str_is(&async_functions.title, "async:7"));
    HtmlDoc events;
    html_doc_init(&events);
    parse_html("<div id='outer'><button id='button'></button></div><script>var log = ''; var outer = document.getElementById('outer'); var button = document.getElementById('button'); outer.addEventListener('go', function(event) { log += 'capture:'; }, true); button.addEventListener('go', function(event) { log += 'target:'; event.preventDefault(); }); button.addEventListener('go', function(event) { log += 'once:'; }, {once: true}); outer.addEventListener('go', function(event) { log += 'bubble'; }); var first = button.dispatchEvent(new Event('go', {bubbles: true, cancelable: true})); button.dispatchEvent(new Event('go', {bubbles: true})); document.title = log + ':' + first;</script>", &events);
    run_scripts(&events, err_bs);
    CHECK(str_is(&events.title, "capture:target:once:bubblecapture:target:bubble:false"));
    HtmlDoc custom_events;
    html_doc_init(&custom_events);
    parse_html("<div id='target'></div><script>var target = document.getElementById('target'); target.addEventListener('message', function(event) { document.title = event.detail.text; }); target.dispatchEvent(new CustomEvent('message', {detail: {text: 'received'}}));</script>", &custom_events);
    run_scripts(&custom_events, err_bs);
    CHECK(str_is(&custom_events.title, "received"));
    HtmlDoc pointer_events;
    html_doc_init(&pointer_events);
    parse_html("<style>button:hover { color: blue; } button:active { background: red; }</style><button id='button'></button><script>var button = document.getElementById('button'); button.addEventListener('mouseover', function(event) { document.title = event.clientX + ':' + event.ctrlKey; }); button.dispatchEvent(new MouseEvent('mouseover', {clientX: 12, ctrlKey: true})); button.dispatchEvent(new MouseEvent('mousedown'));</script>", &pointer_events);
    run_scripts(&pointer_events, err_bs);
    DomNode *pointer_button = FindById(pointer_events.root, "button");
    CHECK(pointer_button && pointer_button->interaction_hover && pointer_button->interaction_active && pointer_button->interaction_focus && str_is(&pointer_events.title, "12:true"));
    HtmlDoc keyboard_events;
    html_doc_init(&keyboard_events);
    parse_html("<input id='field'><script>var field = document.getElementById('field'); field.addEventListener('keydown', function(event) { document.title = event.key + ':' + event.code + ':' + event.shiftKey + ':' + event.altKey; }); field.dispatchEvent(new KeyboardEvent('keydown', {key: 'A', code: 'KeyA', shiftKey: true, altKey: true}));</script>", &keyboard_events);
    run_scripts(&keyboard_events, err_bs);
    CHECK(str_is(&keyboard_events.title, "A:KeyA:true:true"));
    HtmlDoc propagation_events;
    html_doc_init(&propagation_events);
    parse_html("<div id='outer'><button id='button'></button></div><script>var log = ''; var outer = document.getElementById('outer'); var button = document.getElementById('button'); function removed(event) { log += 'removed'; } button.addEventListener('go', removed); button.removeEventListener('go', removed); button.addEventListener('go', function(event) { log += 'first'; event.stopImmediatePropagation(); }); button.addEventListener('go', function(event) { log += 'second'; }); outer.addEventListener('go', function(event) { log += 'outer'; }); button.dispatchEvent(new Event('go', {bubbles: true})); document.title = log;</script>", &propagation_events);
    run_scripts(&propagation_events, err_bs);
    CHECK(str_is(&propagation_events.title, "first"));
    HtmlDoc property_events;
    html_doc_init(&property_events);
    parse_html("<button id='button'></button><script>var button = document.getElementById('button'); button.onclick = function(event) { document.title = event.currentTarget.tagName; }; button.dispatchEvent(new MouseEvent('click'));</script>", &property_events);
    run_scripts(&property_events, err_bs);
    CHECK(str_is(&property_events.title, "BUTTON"));
    HtmlDoc shared_scripts;
    html_doc_init(&shared_scripts);
    parse_html("<script>var shared = 'global'; function suffix() { return shared + '-scope'; }</script><script>document.title = suffix();</script>", &shared_scripts);
    run_scripts(&shared_scripts, err_nl);
    CHECK(str_is(&shared_scripts.title, "global-scope"));
    {
        Str resource_dir = temp_path("mep_html_resource_test");
        fs_mkdir_p(str_cstr(&resource_dir));
        {
            Str css = path_join(str_view(&resource_dir), SV_LIT("page.css"));
            fs_write_file(str_cstr(&css), SV_LIT("#styled { color: red; }"));
            str_free(&css);
        }
        {
            Str script = path_join(str_view(&resource_dir), SV_LIT("external.js"));
            fs_write_file(str_cstr(&script), SV_LIT("trace += ':external';"));
            str_free(&script);
        }
        {
            Str json = path_join(str_view(&resource_dir), SV_LIT("data.json"));
            fs_write_file(str_cstr(&json), SV_LIT("{\"name\":\"resource\",\"count\":3}"));
            str_free(&json);
        }
        HtmlDoc local_resources;
        html_doc_init(&local_resources);
        parse_html("<link rel='stylesheet' href='page.css'><p id='styled'>text</p><script>var trace = 'inline';</script><script src='external.js'></script><script>document.title = trace;</script>", &local_resources);
        html_load_local_resources(&local_resources, str_view(&resource_dir));
        run_scripts(&local_resources, err_bs);
        DomNode *styled = FindById(local_resources.root, "styled");
        CHECK(styled && styled->style.has_color && styled->style.color_r == 0xdc && str_is(&local_resources.title, "inline:external"));
        HtmlDoc fetched_resource;
        html_doc_init(&fetched_resource);
        parse_html("<script>var content_type = ''; fetch('data.json').then(function(response) { content_type = response.headers.entries()[0][1]; return response.json(); }).then(function(value) { document.title = content_type + ':' + value.name + ':' + value.count; });</script>", &fetched_resource);
        html_load_local_resources(&fetched_resource, str_view(&resource_dir));
        run_scripts(&fetched_resource, err_bs);
        CHECK(str_is(&fetched_resource.title, "application/json:resource:3"));
        HtmlDoc blocked_fetch;
        html_doc_init(&blocked_fetch);
        parse_html("<script>fetch('../outside.json').catch(function(error) { document.title = 'blocked'; });</script>", &blocked_fetch);
        html_load_local_resources(&blocked_fetch, str_view(&resource_dir));
        run_scripts(&blocked_fetch, err_bs);
        CHECK(str_is(&blocked_fetch.title, "blocked"));
        HtmlDoc missing_fetch;
        html_doc_init(&missing_fetch);
        parse_html("<script>fetch('missing.json').then(function(response) { document.title = response.ok + ':' + response.status + ':' + response.statusText; });</script>", &missing_fetch);
        html_load_local_resources(&missing_fetch, str_view(&resource_dir));
        run_scripts(&missing_fetch, err_bs);
        CHECK(str_is(&missing_fetch.title, "false:404:Not Found"));
        HtmlDoc xhr_resource;
        html_doc_init(&xhr_resource);
        parse_html("<script>var request = new XMLHttpRequest(); request.open('GET', 'data.json'); request.responseType = 'json'; request.onload = function() { document.title = request.status + ':' + request.response.name + ':' + request.readyState; }; request.send();</script>", &xhr_resource);
        html_load_local_resources(&xhr_resource, str_view(&resource_dir));
        run_scripts(&xhr_resource, err_bs);
        CHECK(str_is(&xhr_resource.title, "200:resource:4"));
        HtmlDoc aborted_xhr;
        html_doc_init(&aborted_xhr);
        parse_html("<script>var request = new XMLHttpRequest(); request.onabort = function() { document.title = request.readyState + ':' + request.status; }; request.abort();</script>", &aborted_xhr);
        html_load_local_resources(&aborted_xhr, str_view(&resource_dir));
        run_scripts(&aborted_xhr, err_bs);
        CHECK(str_is(&aborted_xhr.title, "0:0"));
        fs_remove_all(str_cstr(&resource_dir));
        str_free(&resource_dir);
        html_doc_free(&aborted_xhr);
        html_doc_free(&xhr_resource);
        html_doc_free(&missing_fetch);
        html_doc_free(&blocked_fetch);
        html_doc_free(&fetched_resource);
        html_doc_free(&local_resources);
    }
    HtmlDoc arrays;
    html_doc_init(&arrays);
    parse_html("<script>var values = [1]; values.push(2); values.unshift(0); values.shift(); values.reverse(); values.reverse(); document.title = values.slice(0, 1).concat(3).join('-') + ':' + values.indexOf(2) + ':' + values.includes(1) + ':' + Array.isArray(values);</script>", &arrays);
    run_scripts(&arrays, err_nl);
    CHECK(str_is(&arrays.title, "1-3:1:true:true"));
    HtmlDoc objects;
    html_doc_init(&objects);
    parse_html("<script>var target = Object.assign({a: 1}, {b: 2}); document.title = Object.keys(target).length + ':' + Object.values(target).join('-') + ':' + Object.entries(target).length;</script>", &objects);
    run_scripts(&objects, err_nl);
    CHECK(str_is(&objects.title, "2:1-2:2") || str_is(&objects.title, "2:2-1:2"));
    HtmlDoc math;
    html_doc_init(&math);
    parse_html("<script>document.title = Math.abs(-3) + ':' + Math.floor(1.9) + ':' + Math.ceil(1.1) + ':' + Math.max(2, 5);</script>", &math);
    run_scripts(&math, err_nl);
    CHECK(str_is(&math.title, "3:1:2:5"));
    HtmlDoc math_extra;
    html_doc_init(&math_extra);
    parse_html("<script>document.title = Math.sqrt(16) + ':' + Math.round(Math.sin(Math.PI / 2)) + ':' + Math.pow(2, 10) + ':' + Math.hypot(3, 4) + ':' + Math.sign(-2) + ':' + (Math.random() < 1);</script>", &math_extra);
    run_scripts(&math_extra, err_nl);
    CHECK(str_is(&math_extra.title, "4:1:1024:5:-1:true"));
    HtmlDoc numbers;
    html_doc_init(&numbers);
    parse_html("<script>document.title = parseInt('42') + ':' + Number.parseFloat('1.5') + ':' + Number.isFinite(3);</script>", &numbers);
    run_scripts(&numbers, err_nl);
    CHECK(str_is(&numbers.title, "42:1.5:true"));
    HtmlDoc canvas;
    html_doc_init(&canvas);
    parse_html("<canvas id=\"paint\" width=\"40\" height=\"20\"></canvas><script>var c = document.getElementById('paint'); var ctx = c.getContext('2d'); ctx.fillStyle = '#123'; ctx.fillRect(1, 2, 3, 4); ctx.strokeStyle = 'red'; ctx.lineWidth = 2; ctx.strokeRect(5, 6, 7, 8); ctx.beginPath(); ctx.moveTo(0, 1); ctx.lineTo(9, 10); ctx.quadraticCurveTo(12, 2, 15, 8); ctx.bezierCurveTo(16, 2, 18, 12, 20, 8); ctx.arc(10, 10, 3, 0, 3.14); ctx.ellipse(10, 8, 3, 2, 0, 0, 6.28); ctx.closePath(); ctx.stroke(); ctx.fill(); ctx.fillText('hi', 2, 12); ctx.save(); ctx.fillStyle = 'blue'; ctx.restore(); var pixels = ctx.createImageData(2, 1); pixels.data[0] = 7; pixels.data[3] = 255; ctx.putImageData(pixels, 4, 5); ctx.beginPath(); ctx.rect(1, 1, 2, 2); document.title = c.width + ':' + c.height + ':' + ctx.fillStyle + ':' + ctx.strokeStyle + ':' + ctx.measureText('ab').width + ':' + pixels.data.length + ':' + pixels.data[3] + ':' + ctx.isPointInPath(1.5, 1.5);</script>", &canvas);
    run_scripts(&canvas, err_nl);
    DomNode *paint = FindById(canvas.root, "paint");
    CHECK(paint && paint->canvas_width == 40 && paint->canvas_height == 20 && paint->canvas_commands.len == 6);
    CHECK(paint->canvas_commands.items[0].kind == CANVAS_FILL_RECT && paint->canvas_commands.items[0].r == 0x11 && paint->canvas_commands.items[0].g == 0x22 && paint->canvas_commands.items[0].b == 0x33);
    CHECK(paint->canvas_commands.items[1].kind == CANVAS_STROKE_RECT && paint->canvas_commands.items[1].r == 255 && paint->canvas_commands.items[1].g == 0 && paint->canvas_commands.items[1].line_width == 2.0f);
    CHECK(paint->canvas_commands.items[2].kind == CANVAS_STROKE_PATH && paint->canvas_commands.items[2].points.len > 120 && paint->canvas_commands.items[2].r == 255);
    CHECK(paint->canvas_commands.items[3].kind == CANVAS_FILL_PATH && paint->canvas_commands.items[3].points.len > 8 && paint->canvas_commands.items[3].r == 0x11 && paint->canvas_commands.items[3].triangles.len != 0);
    CHECK(paint->canvas_commands.items[4].kind == CANVAS_FILL_TEXT && str_is(&paint->canvas_commands.items[4].text, "hi") && paint->canvas_commands.items[4].font_size == 16.0f);
    CHECK(paint->canvas_commands.items[5].kind == CANVAS_IMAGE_DATA && paint->canvas_commands.items[5].x == 4.0f && paint->canvas_commands.items[5].pixels.items[0] == 7 && paint->canvas_commands.items[5].pixels.items[3] == 255);
    CHECK(str_is(&canvas.title, "40:20:#112233:#ff0000:19.2:8:255:true"));
    // Transforms are baked in at record time; gradients snapshot their stops;
    // multiple subpaths survive a second moveTo; globalAlpha scales paint.
    HtmlDoc canvas_transform;
    html_doc_init(&canvas_transform);
    parse_html("<canvas id=\"t\" width=\"100\" height=\"100\"></canvas><script>var c = document.getElementById('t'); var ctx = c.getContext('2d'); ctx.translate(10, 20); ctx.scale(2, 2); ctx.fillRect(1, 1, 5, 5); ctx.save(); ctx.rotate(Math.PI / 2); ctx.fillRect(0, 0, 4, 2); ctx.restore(); var g = ctx.createLinearGradient(0, 0, 100, 0); g.addColorStop(1, 'blue'); g.addColorStop(0, 'rgba(255, 0, 0, 0.5)'); ctx.fillStyle = g; ctx.globalAlpha = 0.5; ctx.fillRect(0, 0, 10, 10); ctx.resetTransform(); ctx.beginPath(); ctx.moveTo(0, 0); ctx.lineTo(10, 0); ctx.moveTo(0, 5); ctx.lineTo(10, 5); ctx.strokeStyle = 'rgb(0, 0, 255)'; ctx.stroke(); var m = ctx.getTransform(); document.title = (ctx.fillStyle === g) + ':' + m.a + ':' + m.e + ':' + ctx.globalAlpha;</script>", &canvas_transform);
    run_scripts(&canvas_transform, err_nl);
    DomNode *transformed = FindById(canvas_transform.root, "t");
    CHECK(transformed && transformed->canvas_commands.len == 5 && str_is(&canvas_transform.title, "true:1:0:0.5"));
    const CanvasCommand *scaled = &transformed->canvas_commands.items[0];
    CHECK(scaled->kind == CANVAS_FILL_RECT && scaled->x == 12.0f && scaled->y == 22.0f && scaled->w == 10.0f && scaled->h == 10.0f);
    const CanvasCommand *rotated_rect = &transformed->canvas_commands.items[1];
    CHECK(rotated_rect->kind == CANVAS_FILL_PATH && rotated_rect->points.len == 8 && rotated_rect->triangles.len == 6);
    CHECK(fabsf(rotated_rect->points.items[2] - 10.0f) < 0.01f && fabsf(rotated_rect->points.items[3] - 28.0f) < 0.01f);  // (4,0) rotated 90deg then scaled/translated
    const CanvasCommand *shaded = &transformed->canvas_commands.items[2];
    CHECK(shaded->gradient.present && !shaded->gradient.radial && shaded->gradient.stops.len == 2 && shaded->gradient.stops.items[0].offset == 0.0f && shaded->gradient.stops.items[0].r == 255 && shaded->gradient.stops.items[0].a == 63 && shaded->gradient.stops.items[1].b == 255 && shaded->gradient.stops.items[1].a == 127);
    unsigned char gr, gg, gb, ga;
    CHECK(canvas_gradient_color_at(&shaded->gradient, 50.0f, 0.0f, &gr, &gg, &gb, &ga) && gr == 127 && gb == 127 && ga == 95);
    CHECK(canvas_gradient_color_at(&shaded->gradient, -5.0f, 0.0f, &gr, &gg, &gb, &ga) && gr == 255 && gb == 0);
    CHECK(transformed->canvas_commands.items[3].kind == CANVAS_STROKE_PATH && transformed->canvas_commands.items[4].kind == CANVAS_STROKE_PATH && transformed->canvas_commands.items[4].points.items[1] == 5.0f && transformed->canvas_commands.items[4].b == 255 && transformed->canvas_commands.items[4].a == 127);
    HtmlDoc accessibility;
    html_doc_init(&accessibility);
    parse_html("<main aria-label=\"Workspace\"><h1 id=\"heading\">Welcome</h1><span id=\"help\">Saves your work</span><button disabled>Save</button><input type=\"checkbox\" checked aria-label=\"Publish\"><button aria-labelledby=\"heading\" aria-describedby=\"help\">ignored</button></main>", &accessibility);
    HtmlA11yNode accessible_root;
    html_build_accessibility_tree(&accessibility, &accessible_root);
    CHECK(str_is(&accessible_root.role, "document") && accessible_root.children.len == 1);
    CHECK(str_is(&accessible_root.children.items[0].role, "main") && str_is(&accessible_root.children.items[0].name, "Workspace"));
    CHECK(accessible_root.children.items[0].children.len == 5 && str_is(&accessible_root.children.items[0].children.items[2].role, "button") && accessible_root.children.items[0].children.items[2].disabled);
    CHECK(str_is(&accessible_root.children.items[0].children.items[3].role, "checkbox") && str_is(&accessible_root.children.items[0].children.items[3].name, "Publish") && accessible_root.children.items[0].children.items[3].checked);
    CHECK(str_is(&accessible_root.children.items[0].children.items[4].name, "Welcome") && str_is(&accessible_root.children.items[0].children.items[4].description, "Saves your work"));
    HtmlDoc hidden_accessibility;
    html_doc_init(&hidden_accessibility);
    parse_html("<main><button aria-hidden=\"true\">Hidden</button><button>Visible</button></main>", &hidden_accessibility);
    HtmlA11yNode hidden_root;
    html_build_accessibility_tree(&hidden_accessibility, &hidden_root);
    CHECK(hidden_root.children.len == 1 && hidden_root.children.items[0].children.len == 1 && str_is(&hidden_root.children.items[0].children.items[0].name, "Visible"));
    HtmlDoc shadow;
    html_doc_init(&shadow);
    parse_html("<div id=\"host\"><b slot=\"title\">light</b></div><script>var host = document.getElementById('host'); var root = host.attachShadow({mode: 'open'}); root.innerHTML = '<slot name=\"title\">fallback</slot>'; document.title = host.shadowRoot.children[0].tagName;</script>", &shadow);
    run_scripts(&shadow, err_nl);
    DomNode *host = FindById(shadow.root, "host");
    CHECK(host && host->shadow_root && host->shadow_root->children.len == 1 && str_is(&host->shadow_root->children.items[0]->tag, "slot") && str_is(&shadow.title, "SLOT"));
    HtmlDoc custom_elements;
    html_doc_init(&custom_elements);
    parse_html("<script>var definition = {}; customElements.define('x-card', definition); document.title = customElements.get('x-card') == definition;</script>", &custom_elements);
    run_scripts(&custom_elements, err_nl);
    CHECK(str_is(&custom_elements.title, "true"));
    HtmlDoc wasm;
    html_doc_init(&wasm);
    // Empty module; garbage; a real (module (func)) with type/function/code
    // sections; the same with a leading custom section; sections out of
    // order; function/code count mismatch; a section size past the end.
    parse_html("<script>var head = [0, 97, 115, 109, 1, 0, 0, 0]; var body = [1, 4, 1, 96, 0, 0, 3, 2, 1, 0, 10, 4, 1, 2, 0, 11];"
              "document.title = WebAssembly.validate(head) + ':' + WebAssembly.validate([1, 2]) + ':' + WebAssembly.validate(head.concat(body))"
              " + ':' + WebAssembly.validate(head.concat([0, 3, 2, 104, 105]).concat(body)) + ':' + WebAssembly.validate(head.concat([10, 4, 1, 2, 0, 11, 3, 2, 1, 0]))"
              " + ':' + WebAssembly.validate(head.concat([3, 2, 1, 0])) + ':' + WebAssembly.validate(head.concat([1, 9, 1]));</script>", &wasm);
    run_scripts(&wasm, err_nl);
    CHECK(str_is(&wasm.title, "true:false:true:true:false:false:false"));
    HtmlDoc svg_dom;
    html_doc_init(&svg_dom);
    parse_html("<html><body></body></html><script>var rect = document.createElementNS('http://www.w3.org/2000/svg', 'rect'); rect.setAttribute('width', 12); document.body.appendChild(rect); document.title = rect.tagName + ':' + rect.getAttribute('xmlns') + ':' + rect.getAttribute('width');</script>", &svg_dom);
    run_scripts(&svg_dom, err_nl);
    CHECK(str_is(&svg_dom.title, "rect:http://www.w3.org/2000/svg:12"));
    HtmlDoc media;
    html_doc_init(&media);
    parse_html("<audio id=\"track\"></audio><script>var track = document.getElementById('track'); track.play(); track.currentTime = 4.5; track.volume = 2; track.muted = true; document.title = track.paused + ':' + track.currentTime + ':' + track.volume + ':' + track.muted; track.pause();</script>", &media);
    run_scripts(&media, err_nl);
    DomNode *track = FindById(media.root, "track");
    CHECK(track && track->media_paused && track->media_current_time == 4.5 && track->media_volume == 1.0 && track->media_muted && str_is(&media.title, "false:4.5:1:true"));
    // --- media pipeline: a real PCM16 WAV on disk drives duration/readyState/ended ---
    {
        Str wav_path = temp_path("mep_html_doc_test.wav");
        const unsigned rate = 8000, frames = 4000;  // 0.5 s mono
        Str wav = STR_INIT;
        str_append(&wav, SV_LIT("RIFF")); put_le(&wav, 36 + frames * 2, 4); str_append(&wav, SV_LIT("WAVE"));
        str_append(&wav, SV_LIT("fmt ")); put_le(&wav, 16, 4); put_le(&wav, 1, 2); put_le(&wav, 1, 2); put_le(&wav, rate, 4); put_le(&wav, rate * 2, 4); put_le(&wav, 2, 2); put_le(&wav, 16, 2);
        str_append(&wav, SV_LIT("data")); put_le(&wav, frames * 2, 4);
        for (unsigned i = 0; i < frames; ++i) put_le(&wav, i % 2 ? 1000u : 64536u, 2);
        fs_write_file(str_cstr(&wav_path), str_view(&wav));
        str_free(&wav);
        HtmlDoc page;
        html_doc_init(&page);
        parse_html("<audio id=\"clip\" src=\"mep_html_doc_test.wav\"></audio><video id=\"movie\" src=\"mep_html_doc_test.wav\"></video><audio id=\"missing\"><source src=\"nope.wav\"></audio>"
                  "<script>var clip = document.getElementById('clip'); clip.play(); document.title = clip.duration + ':' + clip.readyState + ':' + clip.canPlayType('audio/wav') + ':' + clip.canPlayType('audio/mpeg') + ':' + (clip.error === null) + ':' + (document.getElementById('movie').error !== null);</script>", &page);
        html_load_media(&page, path_dirname(str_view(&wav_path)));
        run_scripts(&page, err_nl);
        DomNode *clip = FindById(page.root, "clip");
        DomNode *missing = FindById(page.root, "missing");
        CHECK(clip && clip->media_ready_state == 4 && clip->media_duration == 0.5 && sv_eq(str_view(&clip->media_source_path), str_view(&wav_path)) && !clip->media_paused);
        CHECK(missing && missing->media_ready_state == 0 && str_has(&missing->media_error, "cannot open"));
        CHECK(str_is(&page.title, "0.5:4:probably::true:true"));
        html_advance_media_clock(&page, 0.3);
        CHECK(!clip->media_paused && !clip->media_ended && fabs(clip->media_current_time - 0.3) < 1e-9);
        html_advance_media_clock(&page, 0.3);
        CHECK(clip->media_paused && clip->media_ended && clip->media_current_time == 0.5);
        set_script(&page, "var clip = document.getElementById('clip'); clip.loop = true; clip.play(); document.title = clip.currentTime + ':' + clip.ended + ':' + clip.loop;");
        run_scripts(&page, err_nl);
        CHECK(str_is(&page.title, "0:false:true"));
        html_advance_media_clock(&page, 0.6);
        CHECK(!clip->media_paused && !clip->media_ended && fabs(clip->media_current_time - 0.1) < 1e-6);
        fs_remove(str_cstr(&wav_path));
        str_free(&wav_path);
        html_doc_free(&page);
    }
    // --- SVG display list (svg_doc.cpp) ---
    {
        SvgSubpathList subpaths = {NULL, 0, 0};
        svg_parse_path_data(SV_LIT("M1 2 L3 4 5 6 Z M7 8"), &subpaths);
        CHECK(subpaths.len == 2 && subpaths.items[0].closed && subpaths.items[0].points.len == 6 && subpaths.items[0].points.items[4] == 5.0f && !subpaths.items[1].closed && subpaths.items[1].points.len == 2);
        SvgSubpathList glued = {NULL, 0, 0};
        svg_parse_path_data(SV_LIT("M0 0A1 1 0 1110 0"), &glued);  // arc flags run together with the endpoint
        CHECK(glued.len == 1 && glued.items[0].points.len > 4 && glued.items[0].points.items[glued.items[0].points.len - 2] == 10.0f && glued.items[0].points.items[glued.items[0].points.len - 1] == 0.0f);
        SvgSubpathList curves = {NULL, 0, 0};
        svg_parse_path_data(SV_LIT("m0,0 c1,1 2,1 3,0 s2,-1 3,0 q1,1 2,0 t2,0"), &curves);
        CHECK(curves.len == 1 && curves.items[0].points.len == 2 * (1 + 16 + 16 + 12 + 12) && curves.items[0].points.items[curves.items[0].points.len - 2] == 10.0f);
        const float pts[] = {0, 0, 4, 0, 4, 1, 1, 1, 1, 4, 0, 4};
        HtmlUintList tris = {NULL, 0, 0};
        svg_triangulate_polygon(pts, 12, &tris);  // concave "L"
        CHECK(tris.len == 12);
        for (size_t i = 0; i < tris.len; i += 3) {
            float ax = pts[tris.items[i] * 2], ay = pts[tris.items[i] * 2 + 1], bx = pts[tris.items[i + 1] * 2], by = pts[tris.items[i + 1] * 2 + 1], cx = pts[tris.items[i + 2] * 2], cy = pts[tris.items[i + 2] * 2 + 1];
            CHECK((bx - ax) * (cy - ay) - (by - ay) * (cx - ax) < 0.0f);  // screen counter-clockwise, raylib's DrawTriangle order
            CHECK(!((ax + bx + cx) / 3.0f > 1.0f && (ay + by + cy) / 3.0f > 1.0f));  // no triangle covers the notch
        }
        free(tris.items);
        svg_subpath_list_free(&curves);
        svg_subpath_list_free(&glued);
        svg_subpath_list_free(&subpaths);
    }
    HtmlDoc svg;
    html_doc_init(&svg);
    parse_html("<svg id=\"icon\" viewBox=\"0 0 24 24\" width=\"48\"><g fill=\"red\" transform=\"translate(2 2)\"><rect x=\"0\" y=\"0\" width=\"10\" height=\"10\"/><circle cx=\"5\" cy=\"5\" r=\"2\" fill=\"none\" stroke=\"#00f\" stroke-width=\"2\"/></g><path d=\"M0 20 h4 v-4 z\" fill=\"currentColor\"/><path d=\"M10 10 C 12 0, 18 0, 20 10 A5 5 0 1 0 15 15 q1 1 2 2 t 2 2\" fill=\"none\" style=\"stroke: rgb(0, 128, 0); opacity: 0.5\"/><text x=\"12\" y=\"20\" text-anchor=\"middle\" font-size=\"4\">Hi</text><defs><linearGradient id=\"g\"><stop stop-color=\"#fff\"/><stop stop-color=\"#000\"/></linearGradient></defs><rect x=\"0\" y=\"0\" width=\"1\" height=\"1\" fill=\"url(#g)\"/><use href=\"#missing\"/><rect display=\"none\" width=\"5\" height=\"5\"/></svg>", &svg);
    DomNode *icon = FindById(svg.root, "icon");
    float intrinsic_w = 0, intrinsic_h = 0;
    CHECK(icon && svg_intrinsic_size(icon, &intrinsic_w, &intrinsic_h) && intrinsic_w == 48.0f && intrinsic_h == 48.0f);
    SvgDisplayList list;
    svg_display_list_init(&list);
    {
        const SvgPaint current = {true, 9, 8, 7, 255};
        svg_build_display_list(icon, 48.0f, 48.0f, &current, &list);
    }
    CHECK(list.shapes.len == 6);
    CHECK(list.shapes.items[0].kind == SVG_SHAPE_POLYGON && list.shapes.items[0].fill.r == 255 && list.shapes.items[0].fill.g == 0 && list.shapes.items[0].points.len == 8 && list.shapes.items[0].points.items[0] == 4.0f && list.shapes.items[0].points.items[4] == 24.0f && list.shapes.items[0].triangles.len == 6 && !list.shapes.items[0].stroke.present);
    CHECK(list.shapes.items[1].kind == SVG_SHAPE_POLYLINE && list.shapes.items[1].closed && !list.shapes.items[1].fill.present && list.shapes.items[1].stroke.b == 255 && list.shapes.items[1].stroke_width == 4.0f && list.shapes.items[1].points.len >= 24);
    CHECK(list.shapes.items[2].kind == SVG_SHAPE_POLYGON && list.shapes.items[2].fill.r == 9 && list.shapes.items[2].fill.b == 7 && list.shapes.items[2].points.len == 6 && list.shapes.items[2].points.items[1] == 40.0f && list.shapes.items[2].triangles.len == 3);
    CHECK(list.shapes.items[3].kind == SVG_SHAPE_POLYLINE && !list.shapes.items[3].closed && list.shapes.items[3].stroke.g == 128 && list.shapes.items[3].stroke.a == 127 && list.shapes.items[3].points.len > 80);
    CHECK(list.shapes.items[4].kind == SVG_SHAPE_TEXT && str_is(&list.shapes.items[4].text, "Hi") && list.shapes.items[4].points.items[0] == 24.0f && list.shapes.items[4].points.items[1] == 40.0f && list.shapes.items[4].font_size == 8.0f && str_is(&list.shapes.items[4].text_anchor, "middle"));
    CHECK(list.shapes.items[4].rotation == 0.0f);
    CHECK(list.shapes.items[5].fill.r == 127 && list.shapes.items[5].fill.g == 127 && list.shapes.items[5].points.len == 8);
    HtmlDoc svg_rotated;
    html_doc_init(&svg_rotated);
    parse_html("<svg id=\"r\" width=\"10\" height=\"10\"><rect width=\"10\" height=\"10\" transform=\"rotate(90 5 5)\" fill=\"#123456\"/><symbol id=\"s\"><circle r=\"1\"/></symbol><use href=\"#s\" x=\"3\" y=\"3\"/></svg>", &svg_rotated);
    SvgDisplayList rotated;
    svg_display_list_init(&rotated);
    svg_build_display_list(FindById(svg_rotated.root, "r"), 20.0f, 20.0f, &kBlackPaint, &rotated);
    CHECK(rotated.shapes.len == 2 && rotated.shapes.items[0].fill.r == 0x12 && rotated.shapes.items[0].fill.b == 0x56);
    // The rotated square still covers the same 20x20 box after scaling by 2.
    CHECK(fabsf(rotated.shapes.items[0].points.items[0] - 20.0f) < 0.01f && fabsf(rotated.shapes.items[0].points.items[1]) < 0.01f);
    CHECK(rotated.shapes.items[1].kind == SVG_SHAPE_POLYGON && fabsf(rotated.shapes.items[1].points.items[0] - 8.0f) < 0.01f && fabsf(rotated.shapes.items[1].points.items[1] - 6.0f) < 0.01f);
    // A rotated label keeps its angle (clockwise on screen) for the drawer.
    HtmlDoc svg_label;
    html_doc_init(&svg_label);
    parse_html("<svg id=\"y\" width=\"10\" height=\"10\"><text x=\"2\" y=\"5\" transform=\"rotate(-90 2 5)\">y</text></svg>", &svg_label);
    SvgDisplayList label;
    svg_display_list_init(&label);
    svg_build_display_list(FindById(svg_label.root, "y"), 10.0f, 10.0f, &kBlackPaint, &label);
    CHECK(label.shapes.len == 1 && fabsf(label.shapes.items[0].rotation + 1.5707964f) < 1e-4f);
    CHECK(fabsf(label.shapes.items[0].points.items[0] - 2.0f) < 0.01f && fabsf(label.shapes.items[0].points.items[1] - 5.0f) < 0.01f);
    // list-style:none suppresses the <li> marker and inherits into nested
    // lists (the common "list styled as a plain nav menu" pattern); a plain
    // sibling list keeps its marker.
    HtmlDoc lists;
    html_doc_init(&lists);
    parse_html("\n"
              "      <style> nav ul.menu { list-style: none; } </style>\n"
              "      <nav><ul class=\"menu\"><li id=\"m1\">a</li><li id=\"m2\"><ul class=\"menu\"><li id=\"m3\">b</li></ul></li></ul></nav>\n"
              "      <ul><li id=\"p1\">plain</li></ul>\n"
              "    ", &lists);
    DomNode *m1 = FindById(lists.root, "m1");
    DomNode *m3 = FindById(lists.root, "m3");
    DomNode *p1 = FindById(lists.root, "p1");
    CHECK(m1 && m3 && p1);
    CHECK(m1->style.is_list_item && m1->style.list_marker_none);
    CHECK(m3->style.is_list_item && m3->style.list_marker_none);  // inherited into the nested list
    CHECK(p1->style.is_list_item && !p1->style.list_marker_none);

    // Custom properties + var(): the theme pattern -- :root defines the
    // variables, a [data-theme] attribute selector overrides them, and every
    // color is a var() reference. Also exercises comment stripping (a comment
    // glued to the first selector used to break the whole sheet) and @media
    // nesting (a flat brace scan misaligns every rule after it).
    HtmlDoc vars;
    html_doc_init(&vars);
    parse_html("\n"
              "      <style>\n"
              "        /* theme comment { with a brace to trip a naive parser } */\n"
              "        :root { --fg: #112233; --bg: #445566; }\n"
              "        :root[data-theme=\"dark\"] { --fg: #aabbcc; }\n"
              "        body { color: var(--fg); background: var(--bg); }\n"
              "        @media screen { .card { color: var(--fg, #000); } }\n"
              "        @keyframes spin { from { color: #ff0000; } to { color: #00ff00; } }\n"
              "        .gap { color: var(--missing, #010203); }\n"
              "      </style>\n"
              "      <html data-theme=\"dark\"><body id=\"b\"><p class=\"card\" id=\"c\">x</p><p class=\"gap\" id=\"g\">y</p></body></html>\n"
              "    ", &vars);
    DomNode *vb = FindById(vars.root, "b");
    DomNode *vc = FindById(vars.root, "c");
    DomNode *vg = FindById(vars.root, "g");
    CHECK(vb && vc && vg);
    // dark override wins on <html>, inherited to <body>: --fg == #aabbcc.
    CHECK(vb->style.has_color && vb->style.color_r == 0xaa && vb->style.color_g == 0xbb && vb->style.color_b == 0xcc);
    CHECK(vb->style.has_bg && vb->style.bg_r == 0x44 && vb->style.bg_g == 0x55 && vb->style.bg_b == 0x66);
    // Rule inside @media still applies; var() picks the variable over its fallback.
    CHECK(vc->style.has_color && vc->style.color_r == 0xaa);
    // Undefined variable falls back to the literal given in var(..., fallback).
    CHECK(vg->style.has_color && vg->style.color_r == 0x01 && vg->style.color_g == 0x02 && vg->style.color_b == 0x03);
    // @keyframes block was skipped whole, not misparsed into a stray rule.

    // A slideshow's needs: a later display undoes an earlier none, @media
    // blocks are matched as blocks (print's rules stay out, and the rule
    // after one still applies), unknown pseudo-classes match nothing, and
    // visibility/opacity/position: fixed are read.
    {
        HtmlDoc page;
        html_doc_init(&page);
        parse_html("<style>.s { display: none } .s.on { display: flex }"
                  "@media print { .p { display: none } @page { margin: 0 } } .after { visibility: hidden }"
                  "@media screen and (min-width: 600px) { .wide { display: none } } @media (prefers-color-scheme: dark) { .p { display: none } }"
                  "/* @media print { */ .fade { opacity: 0 } .fade i { opacity: 1 } .shown { visibility: visible }"
                  "button:disabled { display: none } div:focus-within { display: none } .fx { position: fixed; bottom: 0 }</style>"
                  "<div id='a' class='s'></div><div id='b' class='s on'></div><p id='p' class='p'></p><p id='after' class='after'><b id='shown' class='shown'></b></p>"
                  "<p id='wide' class='wide'></p><div id='fade' class='fade'><i id='under'></i></div><button id='btn'></button><div id='fw'></div>"
                  "<nav id='fx' class='fx'></nav>", &page);
        CHECK(FindById(page.root, "a")->style.display_none && !FindById(page.root, "b")->style.display_none && FindById(page.root, "b")->style.block);
        CHECK(!FindById(page.root, "p")->style.display_none && FindById(page.root, "wide")->style.display_none);
        CHECK(invisible(&FindById(page.root, "after")->style) && !invisible(&FindById(page.root, "shown")->style));
        CHECK(invisible(&FindById(page.root, "fade")->style) && invisible(&FindById(page.root, "under")->style));
        CHECK(!FindById(page.root, "btn")->style.display_none && !FindById(page.root, "fw")->style.display_none);
        CHECK(FindById(page.root, "fx")->style.position == CSS_POS_FIXED && FindById(page.root, "fx")->style.pos_bottom.set && !FindById(page.root, "fx")->style.pos_top.set);
        FindById(page.root, "fw")->interaction_focus = true;
        html_compute_styles(&page);
        CHECK(FindById(page.root, "fw")->style.display_none);
        html_doc_free(&page);
    }
    // A CSS-only tab strip (mepml's \tabs export): in a wrapping row, the
    // 100%-basis panel stays a block while the labels flow inline, `order`
    // is read, and checking another radio of the group moves :checked.
    {
        HtmlDoc page;
        html_doc_init(&page);
        parse_html("<style>.t { display: flex; flex-wrap: wrap } .r { position: absolute } .l { order: 0 }"
                  ".p { order: 1; flex: 0 0 100%; display: none } .r:checked + .l + .p { display: block }</style>"
                  "<div class='t'><input type='radio' class='r' name='g' id='r1' checked><label class='l' id='l1' for='r1'>A</label>"
                  "<div class='p' id='p1'></div><input type='radio' class='r' name='g' id='r2'><label class='l' for='r2'>B</label>"
                  "<div class='p' id='p2'></div></div>",
                  &page);
        CHECK(!FindById(page.root, "l1")->style.block && FindById(page.root, "p1")->style.block && !FindById(page.root, "p1")->style.display_none);
        CHECK(FindById(page.root, "p1")->style.flex_order == 1 && FindById(page.root, "l1")->style.flex_order == 0 && FindById(page.root, "p2")->style.display_none);
        HtmlDoc fonts;
        html_doc_init(&fonts);
        parse_html("<style>.f { font: italic 600 .85em/1.2 system-ui, sans-serif } .g { font: 700 1em serif; font-weight: normal }</style>"
                  "<p class='f' id='f'>a</p><p class='g' id='g'>b</p>", &fonts);
        const DomNode *f = FindById(fonts.root, "f"), *g = FindById(fonts.root, "g");
        CHECK(f->style.bold && f->style.italic && fabsf(f->style.font_scale - 0.85f) < 1e-4f && f->style.font_family == HTML_FAMILY_SANS);
        CHECK(!g->style.bold && g->style.font_family == HTML_FAMILY_SERIF);
        html_check_radio(FindById(page.root, "r2"));
        html_compute_styles(&page);
        CHECK(!FindById(page.root, "r1")->form_checked && FindById(page.root, "r2")->form_checked);
        CHECK(FindById(page.root, "p1")->style.display_none && !FindById(page.root, "p2")->style.display_none);
        html_doc_free(&fonts);
        html_doc_free(&page);
    }
    // classList.toggle(name, force), style.setProperty, and a keystroke a
    // listener cancels (the host then skips its own binding for it).
    {
        HtmlDoc page;
        html_doc_init(&page);
        parse_html("<body><div id='x' class='on'></div><script>var x = document.getElementById('x');"
                  "x.classList.toggle('on', true); x.classList.toggle('off', false);"
                  "x.style.setProperty('--scale', '2'); x.style.setProperty('margin-top', '3px');"
                  "var seen = ''; document.addEventListener('keydown', function (e) { seen += e.key; document.title = seen; if (e.key === 'l') e.preventDefault(); });"
                  "</script></body>", &page);
        JsRuntime *js = js_start_scripts(&page, ignore_line, NULL, err_nl, NULL);
        DomNode *x = FindById(page.root, "x");
        CHECK(sv_eq_cstr(dom_node_class(x), "on") && attr_has(x, "style", "--scale: 2;") && attr_has(x, "style", "margin-top: 3px;"));
        DomNode *body = x->parent;
        CHECK(!js_scripts_dispatch_key(js, body, SV_LIT("keydown"), SV_LIT("l"), SV_LIT("KeyL"), false, false, false));
        CHECK(js_scripts_dispatch_key(js, body, SV_LIT("keydown"), SV_LIT("j"), SV_LIT("KeyJ"), false, false, false));
        CHECK(str_is(&page.title, "lj"));
        js_runtime_free(js);
        html_doc_free(&page);
    }
    printf("html_doc_test passed\n");
    html_doc_free(&vars);
    html_doc_free(&lists);
    svg_display_list_free(&label);
    html_doc_free(&svg_label);
    svg_display_list_free(&rotated);
    html_doc_free(&svg_rotated);
    svg_display_list_free(&list);
    html_doc_free(&svg);
    html_doc_free(&media);
    html_doc_free(&svg_dom);
    html_doc_free(&wasm);
    html_doc_free(&custom_elements);
    html_doc_free(&shadow);
    html_a11y_node_free(&hidden_root);
    html_doc_free(&hidden_accessibility);
    html_a11y_node_free(&accessible_root);
    html_doc_free(&accessibility);
    html_doc_free(&canvas_transform);
    html_doc_free(&canvas);
    html_doc_free(&numbers);
    html_doc_free(&math_extra);
    html_doc_free(&math);
    html_doc_free(&objects);
    html_doc_free(&arrays);
    html_doc_free(&shared_scripts);
    html_doc_free(&property_events);
    html_doc_free(&propagation_events);
    html_doc_free(&keyboard_events);
    html_doc_free(&pointer_events);
    html_doc_free(&custom_events);
    html_doc_free(&events);
    html_doc_free(&async_functions);
    html_doc_free(&promises);
    html_doc_free(&animation_frames);
    html_doc_free(&timers);
    html_doc_free(&microtasks);
    html_doc_free(&focus);
    html_doc_free(&location_methods);
    html_doc_free(&history_navigation);
    html_doc_free(&history);
    html_doc_free(&cookies);
    html_doc_free(&storage);
    html_doc_free(&proxy);
    html_doc_free(&symbols);
    html_doc_free(&reflect);
    html_doc_free(&exceptions);
    html_doc_free(&error_objects);
    html_doc_free(&collections);
    html_doc_free(&function_helpers);
    html_doc_free(&rethrow);
    html_doc_free(&regexp);
    html_doc_free(&json_values);
    html_doc_free(&number_predicates);
    html_doc_free(&tagged_templates);
    html_doc_free(&string_methods);
    html_doc_free(&array_callbacks);
    html_doc_free(&array_mutators);
    html_doc_free(&object_prototypes);
    html_doc_free(&generators);
    html_doc_free(&class_private_fields);
    html_doc_free(&class_accessors);
    html_doc_free(&class_inheritance);
    html_doc_free(&classes);
    html_doc_free(&destructuring_params);
    html_doc_free(&destructuring_assignment);
    html_doc_free(&destructuring);
    html_doc_free(&spread_rest);
    html_doc_free(&default_params);
    html_doc_free(&labels);
    html_doc_free(&switch_doc);
    html_doc_free(&iteration);
    html_doc_free(&modern_operators);
    html_doc_free(&document_roots);
    html_doc_free(&sse);
    html_doc_free(&slick);
    html_doc_free(&prolog);
    html_doc_free(&attrops);
    html_doc_free(&pseudo);
    html_doc_free(&toggle_force);
    html_doc_free(&drawer);
    html_doc_free(&scope_doc);
    html_doc_free(&doc);
    return 0;
}

