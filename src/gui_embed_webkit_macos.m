// gui_embed.h's web view on macOS: a WKWebView -- the system's own WebKit,
// the engine Safari runs on -- inside mep's window. What :Browser shows.
//
// Unlike gui_embed_macos.m (another program's window, floated over the
// pane through the Accessibility API), this page is a view of mep's own:
// a subview of mep's GL content view, laid over the pane's text area. No
// permission is involved, the pane's edge clips it for real, and it moves
// and hides with the pane like anything else mep draws. The view is
//
//   container  (clips to the pane's area; hidden when nothing placed it)
//     page     (the whole area: the address bar over the web view)
//       bar      back / forward / reload buttons and the address field
//       web      the WKWebView
//
// The keyboard: a click into the page (or gui_embed_app_focus) makes the
// web view the window's first responder, so AppKit hands it the keys
// directly -- mep's GL view sees none of them. A local key monitor (no
// permission: it only sees mep's own events) keeps back what is still
// mep's: Ctrl-\ gives the keyboard back, and mep's mod1 chords are kept
// from the page and handed to mep (take_reserved_chord), as the
// Accessibility backend's event tap does for a Mac app. It also gives the
// page the browser's usual Command keys, since mep's menu bar has no Edit
// menu to route copy/paste through.
//
// The theme (set_theme): the address bar is drawn in mep's colours, the
// page's prefers-color-scheme follows mep's theme, and web_theme_script.h,
// run in every page in a script world of its own, recolours the page.
//
// Plain Objective-C (ARC) on gui_embed.h's C API (C_MIGRATION_PLAN.md D7).

#include "gui_embed.h"

#if defined(MEP_GUI_EMBED_MACOS)

#import <Cocoa/Cocoa.h>
#import <WebKit/WebKit.h>

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "base/mem.h"
#include "gfx/native_window_handle.h"
#include "web_theme_script.h"

@class MepMacWebView;

// Flipped, so frames inside it are in mep's own top-left-origin pixels.
@interface MepWebContainer : NSView
@end

@implementation MepWebContainer
- (BOOL)isFlipped {
    return YES;
}
@end

// The web view's and the address bar's delegate: forwards to the view.
@interface MepWebDelegate : NSObject <WKNavigationDelegate, WKUIDelegate, NSTextFieldDelegate> {
  @public
    __unsafe_unretained MepMacWebView *owner;
}
@end

static const CGFloat kBarHeight = 30.0;

// `s`, or "" for nil.
static NSString *or_empty(NSString *s) { return s ? s : @""; }

// `v` as an NSString ("" when it is not UTF-8). Up to a NUL, as a C
// string would be.
static NSString *ns_from(StrView v) {
    Str z = str_from(v);
    NSString *s = or_empty([NSString stringWithUTF8String:str_cstr(&z)]);
    str_free(&z);
    return s;
}

// `s`'s UTF-8 appended to `out` (nothing for nil).
static void append_ns(Str *out, NSString *s) {
    if (!s) return;
    const char *u = s.UTF8String;
    if (u) str_append_cstr(out, u);
}

static bool is_trim_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

static StrView trim_view(StrView s) {
    size_t b = 0, e = s.len;
    while (b < e && is_trim_space(s.ptr[b])) b++;
    while (e > b && is_trim_space(s.ptr[e - 1])) e--;
    return sv_sub(s, b, e - b);
}

// The same names the Accessibility backend's event tap gives a key code
// (set_reserved_chords's terms); NULL for the rest.
static const char *key_name(unsigned short code) {
    static const struct {
        unsigned short code;
        const char *name;
    } kNames[] = {
        {0, "a"},  {11, "b"}, {8, "c"},  {2, "d"},  {14, "e"}, {3, "f"},  {5, "g"},  {4, "h"},  {34, "i"},
        {38, "j"}, {40, "k"}, {37, "l"}, {46, "m"}, {45, "n"}, {31, "o"}, {35, "p"}, {12, "q"}, {15, "r"},
        {1, "s"},  {17, "t"}, {32, "u"}, {9, "v"},  {13, "w"}, {7, "x"},  {16, "y"}, {6, "z"},  {29, "0"},
        {18, "1"}, {19, "2"}, {20, "3"}, {21, "4"}, {23, "5"}, {22, "6"}, {26, "7"}, {28, "8"}, {25, "9"},
        {48, "Tab"}, {36, "CR"}, {76, "CR"}};
    for (size_t k = 0; k < sizeof kNames / sizeof kNames[0]; k++)
        if (kNames[k].code == code) return kNames[k].name;
    return NULL;
}

static bool is_all_digits(StrView s) {
    if (s.len == 0) return false;
    for (size_t k = 0; k < s.len; k++)
        if (s.ptr[k] < '0' || s.ptr[k] > '9') return false;
    return true;
}

static NSURL *url_with_prefix(const char *prefix, StrView t) {
    Str s = str_from_cstr(prefix);
    str_append(&s, t);
    NSURL *url = [NSURL URLWithString:ns_from(str_view(&s))];
    str_free(&s);
    return url;
}

// std::filesystem::absolute: the working directory joined with a relative
// path ("" when the working directory cannot be had).
static void absolute_path(StrView t, Str *out) {
    str_clear(out);
    char cwd[PATH_MAX];
    if (!getcwd(cwd, sizeof cwd)) return;
    str_append_cstr(out, cwd);
    if (out->len == 0 || out->ptr[out->len - 1] != '/') str_push(out, '/');
    str_append(out, t);
}

// What the address bar (and load) makes of what was typed.
static NSURL *url_for(StrView typed) {
    Str t = str_from(trim_view(typed));
    NSURL *result = nil;
    if (t.len == 0) {
        result = [NSURL URLWithString:@"about:blank"];
        goto done;
    }
    if (t.ptr[0] == '~') {
        const char *home = getenv("HOME");
        if (home) {
            Str n = str_from_cstr(home);
            str_append(&n, sv_tail(str_view(&t), 1));
            str_free(&t);
            t = n;
        }
    }
    if (str_cstr(&t)[0] == '/') {
        result = [NSURL fileURLWithPath:ns_from(str_view(&t))];
        goto done;
    }
    {
        Str lower = STR_INIT;
        append_ns(&lower, [ns_from(str_view(&t)) lowercaseString]);
        const StrView lv = str_view(&lower);
        // A scheme of its own: as it is.
        if (sv_find(lv, SV_LIT("://"), 0) != SV_NPOS || sv_starts_with(lv, SV_LIT("about:")) || sv_starts_with(lv, SV_LIT("data:")) ||
            sv_starts_with(lv, SV_LIT("file:")) || sv_starts_with(lv, SV_LIT("javascript:"))) {
            NSURL *url = [NSURL URLWithString:ns_from(str_view(&t))];
            if (url) {
                result = url;
                str_free(&lower);
                goto done;
            }
        }
        const bool has_space = sv_find_any(str_view(&t), " \t", 0) != SV_NPOS;
        if (!has_space) {
            // ":8000/app" and "localhost:8000": a server on this machine.
            if (str_cstr(&t)[0] == ':') {
                result = url_with_prefix("http://localhost", str_view(&t));
                str_free(&lower);
                goto done;
            }
            const size_t host_end = sv_find_any(lv, "/?#", 0);
            const StrView host = host_end == SV_NPOS ? lv : sv_sub(lv, 0, host_end);
            const size_t colon = sv_find_char(host, ':', 0);
            const StrView name = colon == SV_NPOS ? host : sv_sub(host, 0, colon);
            const StrView port = colon == SV_NPOS ? sv_make("", 0) : sv_tail(host, colon + 1);
            if (sv_eq_cstr(name, "localhost") || sv_starts_with(name, SV_LIT("127.")) || sv_eq_cstr(name, "0.0.0.0")) {
                result = url_with_prefix("http://", str_view(&t));
                str_free(&lower);
                goto done;
            }
            // A file under mep's working directory ("index.html" is one
            // before it is a host name).
            struct stat st;
            if (stat(str_cstr(&t), &st) == 0) {
                Str abs = STR_INIT;
                absolute_path(str_view(&t), &abs);
                result = [NSURL fileURLWithPath:ns_from(str_view(&abs))];
                str_free(&abs);
                str_free(&lower);
                goto done;
            }
            // "example.com", "news.ycombinator.com/item?id=1": a host name.
            const size_t dot = sv_rfind_char(name, '.');
            if (dot != SV_NPOS && dot > 0 && dot + 2 <= name.len && (port.len == 0 || is_all_digits(port))) {
                NSURL *url = url_with_prefix("https://", str_view(&t));
                if (url) {
                    result = url;
                    str_free(&lower);
                    goto done;
                }
            }
        }
        str_free(&lower);
    }
    {
        // Anything else is a search.
        NSString *q = [ns_from(str_view(&t)) stringByAddingPercentEncodingWithAllowedCharacters:[NSCharacterSet URLQueryAllowedCharacterSet]];
        q = [q stringByReplacingOccurrencesOfString:@"&" withString:@"%26"];
        q = [q stringByReplacingOccurrencesOfString:@"+" withString:@"%2B"];
        result = [NSURL URLWithString:[@"https://duckduckgo.com/?q=" stringByAppendingString:or_empty(q)]];
    }
done:
    str_free(&t);
    return result;
}

static NSColor *color_of(GuiEmbedRgb c) { return [NSColor colorWithSRGBRed:c.r / 255.0 green:c.g / 255.0 blue:c.b / 255.0 alpha:1.0]; }

static void append_hex(Str *out, GuiEmbedRgb c) { str_appendf(out, "\"#%02x%02x%02x\"", c.r, c.g, c.b); }

// web_theme_script.h's MEP_THEME, appended to `out`.
static void theme_json(const GuiEmbedTheme *t, Str *out) {
    str_append_cstr(out, "{\"recolor\":");
    str_append_cstr(out, t->recolor ? "true" : "false");
    str_append_cstr(out, ",\"dark\":");
    str_append_cstr(out, t->dark ? "true" : "false");
    str_append_cstr(out, ",\"bg\":");
    append_hex(out, t->bg);
    str_append_cstr(out, ",\"fg\":");
    append_hex(out, t->fg);
    str_append_cstr(out, ",\"dim\":");
    append_hex(out, t->dim);
    str_append_cstr(out, ",\"selection\":");
    append_hex(out, t->selection);
    str_append_cstr(out, ",\"border\":");
    append_hex(out, t->border);
    str_append_cstr(out, ",\"pal\":{\"red\":");
    append_hex(out, t->red);
    str_append_cstr(out, ",\"green\":");
    append_hex(out, t->green);
    str_append_cstr(out, ",\"yellow\":");
    append_hex(out, t->yellow);
    str_append_cstr(out, ",\"blue\":");
    append_hex(out, t->blue);
    str_append_cstr(out, ",\"purple\":");
    append_hex(out, t->purple);
    str_append_cstr(out, ",\"cyan\":");
    append_hex(out, t->cyan);
    str_append_cstr(out, ",\"orange\":");
    append_hex(out, t->orange);
    str_append_cstr(out, "}}");
}

static NSButton *bar_button(NSString *symbol, NSString *tip, id target, SEL action) {
    NSImage *image = [NSImage imageWithSystemSymbolName:symbol accessibilityDescription:tip];
    NSButton *b = [NSButton buttonWithImage:(image ? image : [[NSImage alloc] init]) target:target action:action];
    b.bordered = NO;
    b.toolTip = tip;
    b.refusesFirstResponder = YES;
    return b;
}

// The theme script's own: the page cannot reach into it.
static WKContentWorld *theme_world(void) { return [WKContentWorld worldWithName:@"mep-theme"]; }

// Capture's pictures: shared with WebKit's completion handler, which may
// run after the view is gone (both on the main thread).
@interface MepWebSnapState : NSObject {
  @public
    GuiEmbedSnapshot latest;
    bool pending;
    double asked_at;  // systemUptime of the outstanding request
}
@end

@implementation MepWebSnapState
- (instancetype)init {
    self = [super init];
    if (self) latest = (GuiEmbedSnapshot)GUI_EMBED_SNAPSHOT_INIT;
    return self;
}
- (void)dealloc {
    gui_embed_snapshot_free(&latest);
}
@end

typedef enum WebPending { WEB_PENDING_NONE, WEB_PENDING_PAGE, WEB_PENDING_ADDRESS } WebPending;

@interface MepMacWebView : NSObject {
  @public
    NSWindow *host;
    GuiEmbedChordFn reserved;
    void *reserved_ctx;
    MepWebDelegate *delegate;
    MepWebContainer *container;
    MepWebContainer *page;
    NSView *bar;
    NSButton *back_button, *forward_button, *reload_button;
    NSTextField *address;
    WKWebView *web;
    id monitor;
    bool alive;
    bool release_request;
    Str chord_key;
    unsigned chord_mods;
    WebPending pending;
    GuiEmbedRect full_rect, box_rect;
    MepWebSnapState *snap;
}
- (instancetype)initWithHost:(NSWindow *)h reserved:(GuiEmbedChordFn)fn ctx:(void *)ctx;
- (void)back;
- (void)forward;
- (void)reload;
- (void)addressEntered;
- (void)addressCancelled;
- (void)updateButtons;
- (void)navigationChanged;
- (void)navigationFailed:(NSError *)error;
- (void)editAddress;
- (NSEvent *)onKey:(NSEvent *)e;
@end

@implementation MepMacWebView

- (instancetype)initWithHost:(NSWindow *)h reserved:(GuiEmbedChordFn)fn ctx:(void *)ctx {
    self = [super init];
    if (!self) return nil;
    host = h;
    reserved = fn;
    reserved_ctx = ctx;
    alive = true;
    str_init(&chord_key);
    pending = WEB_PENDING_NONE;
    snap = [[MepWebSnapState alloc] init];

    delegate = [[MepWebDelegate alloc] init];
    delegate->owner = self;

    container = [[MepWebContainer alloc] initWithFrame:NSZeroRect];
    container.clipsToBounds = YES;
    container.hidden = YES;
    page = [[MepWebContainer alloc] initWithFrame:NSZeroRect];
    [container addSubview:page];

    bar = [[NSView alloc] initWithFrame:NSZeroRect];
    bar.wantsLayer = YES;
    bar.layer.backgroundColor = NSColor.windowBackgroundColor.CGColor;
    back_button = bar_button(@"chevron.left", @"Back (Cmd-[)", delegate, @selector(goBack:));
    forward_button = bar_button(@"chevron.right", @"Forward (Cmd-])", delegate, @selector(goForward:));
    reload_button = bar_button(@"arrow.clockwise", @"Reload (Cmd-R)", delegate, @selector(reloadOrStop:));
    address = [[NSTextField alloc] initWithFrame:NSZeroRect];
    address.placeholderString = @"Search or enter address";
    address.bezelStyle = NSTextFieldRoundedBezel;
    address.font = [NSFont systemFontOfSize:12];
    address.lineBreakMode = NSLineBreakByTruncatingTail;
    address.usesSingleLineMode = YES;
    address.target = delegate;
    address.action = @selector(addressEntered:);
    address.delegate = delegate;
    for (NSView *v in @[ back_button, forward_button, reload_button, address ]) [bar addSubview:v];
    [page addSubview:bar];

    WKWebViewConfiguration *config = [[WKWebViewConfiguration alloc] init];
    // Without a "Safari" in the user agent, many sites serve a cut-down
    // page to what they take for an embedded browser.
    config.applicationNameForUserAgent = @"Version/18.0 Safari/605.1.15";
    config.preferences.javaScriptCanOpenWindowsAutomatically = YES;
    @try {
        // "Inspect Element" in the page's context menu.
        [config.preferences setValue:@YES forKey:@"developerExtrasEnabled"];
    } @catch (NSException *ex) {
        (void)ex;
    }
    web = [[WKWebView alloc] initWithFrame:NSZeroRect configuration:config];
    web.navigationDelegate = delegate;
    web.UIDelegate = delegate;
    web.allowsBackForwardNavigationGestures = YES;
    web.allowsMagnification = YES;
    if (@available(macOS 13.3, *)) web.inspectable = YES;
    [page addSubview:web];

    [host.contentView addSubview:container];
    [self updateButtons];

    __unsafe_unretained MepWebDelegate *weak_delegate = delegate;
    monitor = [NSEvent addLocalMonitorForEventsMatchingMask:NSEventMaskKeyDown
                                                    handler:^NSEvent *(NSEvent *e) {
                                                      MepMacWebView *view = weak_delegate ? weak_delegate->owner : nil;
                                                      return view ? [view onKey:e] : e;
                                                    }];
    return self;
}

- (void)tearDown {
    if (!alive) return;
    alive = false;
    if (monitor) [NSEvent removeMonitor:monitor];
    monitor = nil;
    if (container && [host.firstResponder isKindOfClass:[NSView class]] &&
        [(NSView *)host.firstResponder isDescendantOf:container])
        [host makeFirstResponder:host.contentView];
    [web stopLoading];
    web.navigationDelegate = nil;
    web.UIDelegate = nil;
    address.delegate = nil;
    address.target = nil;
    back_button.target = forward_button.target = reload_button.target = nil;
    delegate->owner = nil;
    [container removeFromSuperview];
}

- (void)dealloc {
    [self tearDown];
    str_free(&chord_key);
}

// True for a responder inside this page (the web view, the address field
// or the field editor typing into it).
- (bool)inside:(NSResponder *)r {
    if (!alive || ![r isKindOfClass:[NSView class]]) return false;
    return [(NSView *)r isDescendantOf:container];
}

- (bool)editing {
    NSResponder *r = host.firstResponder;
    return [r isKindOfClass:[NSText class]] && ((NSText *)r).delegate == (id)address;
}

- (void)layout {
    const CGFloat w = full_rect.w, h = full_rect.h;
    const CGFloat bar_h = kBarHeight < h ? kBarHeight : h;
    bar.frame = NSMakeRect(0, 0, w, bar_h);
    // (bar is not flipped: y counts from its bottom.)
    const CGFloat b = 24.0, by = (bar_h - b) / 2.0;
    back_button.frame = NSMakeRect(6, by, b, b);
    forward_button.frame = NSMakeRect(6 + b, by, b, b);
    reload_button.frame = NSMakeRect(6 + 2 * b + 2, by, b, b);
    const CGFloat ax = 6 + 3 * b + 10;
    const CGFloat fh = 22.0;
    const CGFloat aw = w - ax - 8;
    address.frame = NSMakeRect(ax, (bar_h - fh) / 2.0, aw > 40 ? aw : 40, fh);
    web.frame = NSMakeRect(0, bar_h, w, h - bar_h > 0 ? h - bar_h : 0);
}

// --- The window's half --------------------------------------------------------

- (bool)isAlive {
    return alive;
}

- (void)hide {
    if (!alive || container.hidden) return;
    if ([self inside:host.firstResponder]) [host makeFirstResponder:host.contentView];
    container.hidden = YES;
}

- (void)placeFull:(GuiEmbedRect)full clip:(GuiEmbedRect)clip {
    if (!alive) return;
    GuiEmbedRect box;
    box.x = full.x > clip.x ? full.x : clip.x;
    box.y = full.y > clip.y ? full.y : clip.y;
    const int right = full.x + full.w < clip.x + clip.w ? full.x + full.w : clip.x + clip.w;
    const int bottom = full.y + full.h < clip.y + clip.h ? full.y + full.h : clip.y + clip.h;
    box.w = right - box.x;
    box.h = bottom - box.y;
    if (gui_embed_rect_empty(box)) {
        [self hide];
        return;
    }
    if (!gui_embed_rect_eq(full, full_rect) || !gui_embed_rect_eq(box, box_rect)) {
        full_rect = full;
        box_rect = box;
        container.frame = NSMakeRect(box.x, box.y, box.w, box.h);
        page.frame = NSMakeRect(full.x - box.x, full.y - box.y, full.w, full.h);
        [self layout];
    }
    if (container.hidden) container.hidden = NO;
    // What was asked for before the page was ever on screen.
    if (pending == WEB_PENDING_ADDRESS) {
        [host makeFirstResponder:address];
        [address selectText:nil];
    } else if (pending == WEB_PENDING_PAGE) {
        [host makeFirstResponder:web];
    }
    pending = WEB_PENDING_NONE;
}

- (void)focus:(bool)on {
    if (!alive) return;
    if (on) {
        if ([self inside:host.firstResponder]) return;
        if (container.hidden) pending = WEB_PENDING_PAGE;
        else [host makeFirstResponder:web];
    } else {
        pending = WEB_PENDING_NONE;
        if ([self inside:host.firstResponder]) [host makeFirstResponder:host.contentView];
    }
}

- (bool)hasFocus {
    return alive && (pending != WEB_PENDING_NONE || [self inside:host.firstResponder]);
}

- (bool)takeReleaseRequest {
    const bool r = release_request;
    release_request = false;
    return r;
}

- (bool)takeReservedChord:(Str *)key mods:(unsigned *)mods {
    if (chord_key.len == 0) return false;
    if (key) str_set(key, str_view(&chord_key));
    *mods = chord_mods;
    str_clear(&chord_key);
    return true;
}

- (bool)requestClose {
    [self tearDown];
    return true;
}

// The page's picture, for a mepml results=web run (an :exec pane keeps
// none, so is never asked). WebKit draws one asynchronously: this hands
// back the last one finished and asks for the next. The page is drawn
// whole even where the pane's edge cuts the view off, at 1x, as mep lays
// everything out. `*out` is empty on entry.
- (void)capture:(GuiEmbedSnapshot *)out {
    if (!alive) {
        gui_embed_snapshot_copy(out, &snap->latest);
        return;
    }
    const CGSize size = web.bounds.size;
    // (WebKit may never answer for a view that has no page yet -- a web
    // app's, until its server says where it listens -- so nothing is
    // asked before there is one, and an answer that never came is given
    // up on.)
    const double now = [NSProcessInfo processInfo].systemUptime;
    if (snap->pending && now - snap->asked_at > 3.0) snap->pending = false;
    if (!snap->pending && !container.hidden && web.URL && !web.loading && size.width >= 1 && size.height >= 1) {
        snap->pending = true;
        snap->asked_at = now;
        WKSnapshotConfiguration *cfg = [[WKSnapshotConfiguration alloc] init];
        cfg.afterScreenUpdates = NO;
        MepWebSnapState *st = snap;
        const size_t w = (size_t)size.width, h = (size_t)size.height;
        [web takeSnapshotWithConfiguration:cfg
                         completionHandler:^(NSImage *image, NSError *error) {
                           (void)error;
                           st->pending = false;
                           CGImageRef cg = image ? [image CGImageForProposedRect:NULL context:nil hints:nil] : NULL;
                           if (!cg) return;
                           unsigned char *rgba = (unsigned char *)xcalloc(w * h * 4, 1);
                           CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
                           CGContextRef ctx = CGBitmapContextCreate(rgba, w, h, 8, w * 4, cs,
                                                                    (CGBitmapInfo)kCGImageAlphaPremultipliedLast | kCGBitmapByteOrder32Big);
                           CGColorSpaceRelease(cs);
                           if (!ctx) {
                               free(rgba);
                               return;
                           }
                           CGContextSetInterpolationQuality(ctx, kCGInterpolationHigh);
                           CGContextDrawImage(ctx, CGRectMake(0, 0, (CGFloat)w, (CGFloat)h), cg);
                           CGContextRelease(ctx);
                           GuiEmbedSnapshot shot = GUI_EMBED_SNAPSHOT_INIT;
                           shot.width = (int)w;
                           shot.height = (int)h;
                           shot.rgba = rgba;
                           shot.rgba_len = w * h * 4;
                           gui_embed_snapshot_move(&st->latest, &shot);
                         }];
    }
    gui_embed_snapshot_copy(out, &snap->latest);
}

- (void)title:(Str *)out {
    if (!alive) return;
    // (Asked every frame. A single-page app moving through its own
    // history -- pushState -- commits no navigation: this is where the
    // address bar catches up with it.)
    if (![self editing] && ![address.stringValue isEqualToString:or_empty(web.URL.absoluteString)]) [self navigationChanged];
    Str t = STR_INIT;
    append_ns(&t, web.title);
    StrView v = trim_view(str_view(&t));
    if (v.len == 0) {
        str_clear(&t);
        append_ns(&t, web.URL.host);
        v = str_view(&t);
    }
    str_append(out, v);
    str_free(&t);
}

// --- The web view's half --------------------------------------------------------

- (void)load:(StrView)target {
    if (!alive) return;
    NSURL *url = url_for(target);
    if (url.isFileURL) {
        NSURL *dir = url.hasDirectoryPath ? url : url.URLByDeletingLastPathComponent;
        [web loadFileURL:url allowingReadAccessToURL:dir];
    } else {
        [web loadRequest:[NSURLRequest requestWithURL:url]];
    }
    address.stringValue = or_empty(url.absoluteString);
    [self updateButtons];
}

- (void)back {
    if (alive && web.canGoBack) [web goBack];
}

- (void)forward {
    if (alive && web.canGoForward) [web goForward];
}

- (void)reload {
    if (!alive) return;
    if (web.loading) [web stopLoading];
    else if (web.URL) [web reload];
    [self updateButtons];
}

- (void)editAddress {
    if (!alive) return;
    if (container.hidden) {
        pending = WEB_PENDING_ADDRESS;
        return;
    }
    [host makeFirstResponder:address];
    [address selectText:nil];
}

- (void)url:(Str *)out {
    if (alive) append_ns(out, web.URL.absoluteString);
}

- (void)setTheme:(const GuiEmbedTheme *)t {
    if (!alive) return;
    NSAppearance *look = [NSAppearance appearanceNamed:t->dark ? NSAppearanceNameDarkAqua : NSAppearanceNameAqua];
    // The address bar: always mep's.
    bar.appearance = look;
    bar.layer.backgroundColor = color_of(t->bar).CGColor;
    address.bezeled = NO;
    address.drawsBackground = YES;
    address.backgroundColor = color_of(t->bg);
    address.textColor = color_of(t->fg);
    address.wantsLayer = YES;
    address.layer.cornerRadius = 5;
    address.layer.borderWidth = 1;
    address.layer.borderColor = color_of(t->border).CGColor;
    address.placeholderAttributedString = [[NSAttributedString alloc]
        initWithString:@"Search or enter address"
            attributes:@{NSForegroundColorAttributeName : color_of(t->dim), NSFontAttributeName : address.font}];
    for (NSButton *b in @[ back_button, forward_button, reload_button ]) b.contentTintColor = color_of(t->fg);
    // The page: prefers-color-scheme says what mep's theme is (or,
    // recolouring off, what the system's is), and the script does the
    // rest -- in pages to come, and in this one.
    web.appearance = t->recolor ? look : nil;
    web.underPageBackgroundColor = t->recolor ? color_of(t->bg) : nil;
    Str src = STR_INIT;
    str_append_cstr(&src, "{ const MEP_THEME = ");
    theme_json(t, &src);
    str_append_cstr(&src, ";\n");
    str_append_cstr(&src, kWebThemeScript);
    str_append_cstr(&src, "}\n");
    NSString *source = ns_from(str_view(&src));
    str_free(&src);
    WKUserContentController *ucc = web.configuration.userContentController;
    [ucc removeAllUserScripts];
    [ucc addUserScript:[[WKUserScript alloc] initWithSource:source
                                              injectionTime:WKUserScriptInjectionTimeAtDocumentStart
                                           forMainFrameOnly:NO
                                             inContentWorld:theme_world()]];
    if (web.URL) [web evaluateJavaScript:source inFrame:nil inContentWorld:theme_world() completionHandler:nil];
}

// --- From the delegate --------------------------------------------------------

// The page has moved on (a link, a redirect, history): the address bar
// shows where it is now, unless the user is typing in it.
- (void)navigationChanged {
    if (!alive) return;
    if (![self editing]) address.stringValue = or_empty(web.URL.absoluteString);
    [self updateButtons];
}

- (void)navigationFailed:(NSError *)error {
    if (!alive) return;
    [self updateButtons];
    // A link that started a download, or a page left before it loaded.
    if ([error.domain isEqualToString:NSURLErrorDomain] && error.code == NSURLErrorCancelled) return;
    if ([error.domain isEqualToString:@"WebKitErrorDomain"] && error.code == 102) return;
    NSURL *failed_url = error.userInfo[NSURLErrorFailingURLErrorKey];
    NSString *failed = failed_url ? failed_url.absoluteString : address.stringValue;
    NSString *html = [NSString
        stringWithFormat:@"<html><body style='font:14px -apple-system;color:#888;padding:3em'><h3>Cannot open this page</h3>"
                         @"<p>%@</p><p style='word-break:break-all'>%@</p></body></html>",
                         [error.localizedDescription stringByReplacingOccurrencesOfString:@"<" withString:@"&lt;"],
                         [failed stringByReplacingOccurrencesOfString:@"<" withString:@"&lt;"]];
    [web loadHTMLString:html baseURL:nil];
    address.stringValue = failed;
}

- (void)addressEntered {
    Str typed = STR_INIT;
    append_ns(&typed, address.stringValue);
    if (trim_view(str_view(&typed)).len == 0) {
        str_free(&typed);
        return;
    }
    [self load:str_view(&typed)];
    str_free(&typed);
    [host makeFirstResponder:web];
}

// Escape in the address bar: back to what the page is, and into it.
- (void)addressCancelled {
    address.stringValue = or_empty(web.URL.absoluteString);
    [host makeFirstResponder:web];
}

- (void)updateButtons {
    if (!alive) return;
    back_button.enabled = web.canGoBack;
    forward_button.enabled = web.canGoForward;
    NSString *symbol = web.loading ? @"xmark" : @"arrow.clockwise";
    reload_button.image = [NSImage imageWithSystemSymbolName:symbol accessibilityDescription:web.loading ? @"Stop" : @"Reload"];
    reload_button.toolTip = web.loading ? @"Stop" : @"Reload (Cmd-R)";
}

- (NSEvent *)onKey:(NSEvent *)e {
    if (!alive || e.window != host || ![self inside:host.firstResponder]) return e;
    const NSEventModifierFlags f = e.modifierFlags;
    const unsigned mods = ((f & NSEventModifierFlagShift) ? (unsigned)GUI_EMBED_MOD_SHIFT : 0u) |
                          ((f & NSEventModifierFlagControl) ? (unsigned)GUI_EMBED_MOD_CTRL : 0u) |
                          ((f & NSEventModifierFlagOption) ? (unsigned)GUI_EMBED_MOD_ALT : 0u) |
                          ((f & NSEventModifierFlagCommand) ? (unsigned)GUI_EMBED_MOD_SUPER : 0u);
    // Ctrl-\ (kVK_ANSI_Backslash, or "\" wherever the layout has it): the
    // keyboard back to mep.
    if ((mods & GUI_EMBED_MOD_CTRL) && (e.keyCode == 42 || [e.charactersIgnoringModifiers isEqualToString:@"\\"])) {
        release_request = true;
        return nil;
    }
    const char *key = key_name(e.keyCode);
    if (key && reserved && reserved(reserved_ctx, key, mods)) {
        str_set(&chord_key, sv_from_cstr(key));
        chord_mods = mods;
        release_request = true;
        return nil;
    }
    // The browser's Command keys.
    if ((mods & GUI_EMBED_MOD_SUPER) && !(mods & (GUI_EMBED_MOD_CTRL | GUI_EMBED_MOD_ALT))) {
        NSString *c = e.charactersIgnoringModifiers.lowercaseString;
        const bool shift = (mods & GUI_EMBED_MOD_SHIFT) != 0;
        SEL action = NULL;
        if ([c isEqualToString:@"l"]) {
            [self editAddress];
            return nil;
        }
        if ([c isEqualToString:@"["]) {
            [self back];
            return nil;
        }
        if ([c isEqualToString:@"]"]) {
            [self forward];
            return nil;
        }
        if ([c isEqualToString:@"r"]) {
            if (web.URL) [web reload];
            return nil;
        }
        if ([c isEqualToString:@"="] || [c isEqualToString:@"+"]) {
            const CGFloat z = web.pageZoom * 1.1;
            web.pageZoom = z < 5.0 ? z : 5.0;
            return nil;
        }
        if ([c isEqualToString:@"-"]) {
            const CGFloat z = web.pageZoom / 1.1;
            web.pageZoom = z > 0.25 ? z : 0.25;
            return nil;
        }
        if ([c isEqualToString:@"0"]) {
            web.pageZoom = 1.0;
            return nil;
        }
        if ([c isEqualToString:@"c"]) action = @selector(copy:);
        else if ([c isEqualToString:@"v"]) action = @selector(paste:);
        else if ([c isEqualToString:@"x"]) action = @selector(cut:);
        else if ([c isEqualToString:@"a"]) action = @selector(selectAll:);
        else if ([c isEqualToString:@"z"]) action = shift ? @selector(redo:) : @selector(undo:);
        if (action) {
            [NSApp sendAction:action to:nil from:nil];
            return nil;
        }
    }
    return e;
}

@end

@implementation MepWebDelegate

- (void)goBack:(id)sender {
    (void)sender;
    if (owner) [owner back];
}
- (void)goForward:(id)sender {
    (void)sender;
    if (owner) [owner forward];
}
- (void)reloadOrStop:(id)sender {
    (void)sender;
    if (owner) [owner reload];
}
- (void)addressEntered:(id)sender {
    (void)sender;
    if (owner) [owner addressEntered];
}

- (BOOL)control:(NSControl *)control textView:(NSTextView *)textView doCommandBySelector:(SEL)command {
    (void)control;
    (void)textView;
    if (command == @selector(cancelOperation:) && owner) {
        [owner addressCancelled];
        return YES;
    }
    return NO;
}

// --- WKNavigationDelegate ---------------------------------------------------

- (void)webView:(WKWebView *)webView didStartProvisionalNavigation:(WKNavigation *)navigation {
    (void)webView;
    (void)navigation;
    if (owner) [owner updateButtons];
}
- (void)webView:(WKWebView *)webView didCommitNavigation:(WKNavigation *)navigation {
    (void)webView;
    (void)navigation;
    if (owner) [owner navigationChanged];
}
- (void)webView:(WKWebView *)webView didFinishNavigation:(WKNavigation *)navigation {
    (void)webView;
    (void)navigation;
    if (owner) [owner navigationChanged];
}
- (void)webView:(WKWebView *)webView didFailNavigation:(WKNavigation *)navigation withError:(NSError *)error {
    (void)webView;
    (void)navigation;
    if (owner) [owner navigationFailed:error];
}
- (void)webView:(WKWebView *)webView didFailProvisionalNavigation:(WKNavigation *)navigation withError:(NSError *)error {
    (void)webView;
    (void)navigation;
    if (owner) [owner navigationFailed:error];
}
- (void)webView:(WKWebView *)webView didReceiveServerRedirectForProvisionalNavigation:(WKNavigation *)navigation {
    (void)webView;
    (void)navigation;
    if (owner) [owner navigationChanged];
}
- (void)webView:(WKWebView *)webView
    decidePolicyForNavigationAction:(WKNavigationAction *)action
                    decisionHandler:(void (^)(WKNavigationActionPolicy))decisionHandler {
    (void)webView;
    // A link to something that is not the web's (mailto:, an app's own
    // scheme) goes to whatever handles it on this Mac.
    NSString *scheme = action.request.URL.scheme.lowercaseString;
    if (action.targetFrame.isMainFrame && scheme && ![@[ @"http", @"https", @"file", @"about", @"data", @"blob" ] containsObject:scheme]) {
        [[NSWorkspace sharedWorkspace] openURL:action.request.URL];
        decisionHandler(WKNavigationActionPolicyCancel);
        return;
    }
    decisionHandler(WKNavigationActionPolicyAllow);
}

// --- WKUIDelegate -------------------------------------------------------------

// target=_blank and window.open(): one page per pane, so it opens here.
- (WKWebView *)webView:(WKWebView *)webView
    createWebViewWithConfiguration:(WKWebViewConfiguration *)configuration
               forNavigationAction:(WKNavigationAction *)action
                    windowFeatures:(WKWindowFeatures *)features {
    (void)configuration;
    (void)features;
    if (action.request.URL) [webView loadRequest:action.request];
    return nil;
}

- (void)webView:(WKWebView *)webView
    runJavaScriptAlertPanelWithMessage:(NSString *)message
                      initiatedByFrame:(WKFrameInfo *)frame
                     completionHandler:(void (^)(void))completionHandler {
    (void)webView;
    NSAlert *alert = [[NSAlert alloc] init];
    alert.messageText = frame.request.URL.host ? frame.request.URL.host : @"This page says";
    alert.informativeText = message;
    [alert runModal];
    completionHandler();
}

- (void)webView:(WKWebView *)webView
    runJavaScriptConfirmPanelWithMessage:(NSString *)message
                        initiatedByFrame:(WKFrameInfo *)frame
                       completionHandler:(void (^)(BOOL))completionHandler {
    (void)webView;
    NSAlert *alert = [[NSAlert alloc] init];
    alert.messageText = frame.request.URL.host ? frame.request.URL.host : @"This page says";
    alert.informativeText = message;
    [alert addButtonWithTitle:@"OK"];
    [alert addButtonWithTitle:@"Cancel"];
    completionHandler([alert runModal] == NSAlertFirstButtonReturn);
}

- (void)webView:(WKWebView *)webView
    runOpenPanelWithParameters:(WKOpenPanelParameters *)parameters
              initiatedByFrame:(WKFrameInfo *)frame
             completionHandler:(void (^)(NSArray<NSURL *> *))completionHandler {
    (void)webView;
    (void)frame;
    NSOpenPanel *panel = [NSOpenPanel openPanel];
    panel.allowsMultipleSelection = parameters.allowsMultipleSelection;
    panel.canChooseDirectories = parameters.allowsDirectories;
    completionHandler([panel runModal] == NSModalResponseOK ? panel.URLs : nil);
}

@end

// --- The C side ------------------------------------------------------------------

typedef struct MacWebViewC {
    GuiEmbedWindow base;
    void *obj;  // a retained MepMacWebView
} MacWebViewC;

static MepMacWebView *view_of(GuiEmbedWindow *self) { return (__bridge MepMacWebView *)((MacWebViewC *)self)->obj; }

static void wv_destroy(GuiEmbedWindow *self) {
    MacWebViewC *w = (MacWebViewC *)self;
    @autoreleasepool {
        (void)CFBridgingRelease(w->obj);
    }
    free(w);
}
static bool wv_alive(GuiEmbedWindow *self) { return [view_of(self) isAlive]; }
static void wv_place(GuiEmbedWindow *self, GuiEmbedRect full, GuiEmbedRect clip) { [view_of(self) placeFull:full clip:clip]; }
static void wv_hide(GuiEmbedWindow *self) { [view_of(self) hide]; }
static void wv_focus(GuiEmbedWindow *self, bool on) { [view_of(self) focus:on]; }
static bool wv_has_focus(GuiEmbedWindow *self) { return [view_of(self) hasFocus]; }
static bool wv_take_release_request(GuiEmbedWindow *self) { return [view_of(self) takeReleaseRequest]; }
static bool wv_take_reserved_chord(GuiEmbedWindow *self, Str *key, unsigned *mods) {
    return [view_of(self) takeReservedChord:key mods:mods];
}
static bool wv_request_close(GuiEmbedWindow *self) { return [view_of(self) requestClose]; }
static void wv_capture(GuiEmbedWindow *self, GuiEmbedSnapshot *out) { [view_of(self) capture:out]; }
static void wv_title(GuiEmbedWindow *self, Str *out) { [view_of(self) title:out]; }

static void wv_load(GuiEmbedWindow *self, StrView target) { [view_of(self) load:target]; }
static void wv_back(GuiEmbedWindow *self) { [view_of(self) back]; }
static void wv_forward(GuiEmbedWindow *self) { [view_of(self) forward]; }
static void wv_reload(GuiEmbedWindow *self) { [view_of(self) reload]; }
static void wv_edit_address(GuiEmbedWindow *self) { [view_of(self) editAddress]; }
static void wv_url(GuiEmbedWindow *self, Str *out) { [view_of(self) url:out]; }
static void wv_set_theme(GuiEmbedWindow *self, const GuiEmbedTheme *theme) { [view_of(self) setTheme:theme]; }

static const GuiEmbedWebViewOps kMacWebOps = {
    .load = wv_load,
    .back = wv_back,
    .forward = wv_forward,
    .reload = wv_reload,
    .edit_address = wv_edit_address,
    .url = wv_url,
    .set_theme = wv_set_theme,
};

static const GuiEmbedWindowOps kMacWebViewOps = {
    .destroy = wv_destroy,
    .alive = wv_alive,
    .place = wv_place,
    .hide = wv_hide,
    .focus = wv_focus,
    .set_pointer_through = NULL,
    .has_focus = wv_has_focus,
    .take_release_request = wv_take_release_request,
    .take_reserved_chord = wv_take_reserved_chord,
    .request_close = wv_request_close,
    .capture = wv_capture,
    .title = wv_title,
    .drawn_by_mep = NULL,
    .live_frame = NULL,
    .pointer_move = NULL,
    .pointer_button = NULL,
    .key = NULL,
    .text = NULL,
    .web = &kMacWebOps,
};

// gui_embed.h's entry point. The backend is not needed: the view is mep's
// own.
GuiEmbedWindow *gui_embed_create_web_view(GuiEmbedBackend *backend, void *native_window_handle, GuiEmbedChordFn reserved,
                                          void *ctx, Str *why) {
    (void)backend;
    const GfxNativeWindowHandle *handle = (const GfxNativeWindowHandle *)native_window_handle;
    NSWindow *host = handle ? (__bridge NSWindow *)handle->display : nil;
    if (!host || !host.contentView) {
        if (why) str_set(why, SV_LIT("mep has no Cocoa window to show a web page in"));
        return NULL;
    }
    MacWebViewC *w = (MacWebViewC *)xcalloc(1, sizeof *w);
    w->base.ops = &kMacWebViewOps;
    w->obj = (void *)CFBridgingRetain([[MepMacWebView alloc] initWithHost:host reserved:reserved ctx:ctx]);
    return &w->base;
}

#endif  // MEP_GUI_EMBED_MACOS
