// gui_embed.h's C++ shim (C_MIGRATION_PLAN.md): the old classes over the C
// objects, and C ops tables over C++ objects -- what lets the C++ callers
// (editor, main.cpp) and C++ implementors (gui_embed_test.cpp's fakes, the
// macOS .mm backends) keep working against gui_embed.c. Goes when the
// last C++ caller does.
//
// Crossing is never stacked: a C object wrapped for C++ and handed back to
// C is unwrapped (ToC), and so is a C++ object wrapped for C and handed
// back to C++ (FromC).

#include <cstdlib>
#include <cstring>

#include "base/cxx_shim.h"
#include "gui_embed.h"

namespace mep::gui_embed {

Snapshot FromC(const GuiEmbedSnapshot &s) {
    Snapshot o;
    o.width = s.width;
    o.height = s.height;
    o.clipped = s.clipped;
    if (s.rgba_len) o.rgba.assign(s.rgba, s.rgba + s.rgba_len);
    return o;
}

void ToC(const Snapshot &s, GuiEmbedSnapshot *out) {
    gui_embed_snapshot_free(out);
    out->width = s.width;
    out->height = s.height;
    out->clipped = s.clipped;
    if (!s.rgba.empty()) {
        out->rgba = static_cast<unsigned char *>(std::malloc(s.rgba.size()));
        if (!out->rgba) std::abort();
        std::memcpy(out->rgba, s.rgba.data(), s.rgba.size());
        out->rgba_len = s.rgba.size();
    }
}

namespace {
GuiEmbedRgb C(WebView::Rgb c) { return GuiEmbedRgb{c.r, c.g, c.b}; }
WebView::Rgb Cxx(GuiEmbedRgb c) {
    WebView::Rgb o;
    o.r = c.r;
    o.g = c.g;
    o.b = c.b;
    return o;
}
}  // namespace

GuiEmbedTheme ToC(const WebView::Theme &t) {
    GuiEmbedTheme o;
    o.recolor = t.recolor;
    o.dark = t.dark;
    o.bg = C(t.bg);
    o.fg = C(t.fg);
    o.dim = C(t.dim);
    o.selection = C(t.selection);
    o.border = C(t.border);
    o.bar = C(t.bar);
    o.red = C(t.red);
    o.green = C(t.green);
    o.yellow = C(t.yellow);
    o.blue = C(t.blue);
    o.purple = C(t.purple);
    o.cyan = C(t.cyan);
    o.orange = C(t.orange);
    return o;
}

WebView::Theme FromC(const GuiEmbedTheme &t) {
    WebView::Theme o;
    o.recolor = t.recolor;
    o.dark = t.dark;
    o.bg = Cxx(t.bg);
    o.fg = Cxx(t.fg);
    o.dim = Cxx(t.dim);
    o.selection = Cxx(t.selection);
    o.border = Cxx(t.border);
    o.bar = Cxx(t.bar);
    o.red = Cxx(t.red);
    o.green = Cxx(t.green);
    o.yellow = Cxx(t.yellow);
    o.blue = Cxx(t.blue);
    o.purple = Cxx(t.purple);
    o.cyan = Cxx(t.cyan);
    o.orange = Cxx(t.orange);
    return o;
}

namespace {

// --- C objects for C++ -----------------------------------------------------------

// What every C++ wrapper of a C window is too, so ToC can find the C one.
class CWindowHolder {
public:
    CWindowHolder(GuiEmbedWindow *w, bool owned) : w_(w), owned_(owned) {}
    virtual ~CWindowHolder() {
        if (owned_) gui_embed_window_free(w_);
    }
    CWindowHolder(const CWindowHolder &) = delete;
    CWindowHolder &operator=(const CWindowHolder &) = delete;
    GuiEmbedWindow *w_;
    bool owned_;
    Snapshot live_;
    const GuiEmbedSnapshot *live_of_ = nullptr;
    uint64_t live_version_ = 0;
    bool live_valid_ = false;
};

template <class Base>
class CWindowT : public Base, public CWindowHolder {
public:
    CWindowT(GuiEmbedWindow *w, bool owned) : CWindowHolder(w, owned) {}
    bool Alive() override { return gui_embed_window_alive(w_); }
    void Place(const Rect &full, const Rect &clip) override { gui_embed_window_place(w_, ToC(full), ToC(clip)); }
    void Hide() override { gui_embed_window_hide(w_); }
    void Focus(bool on) override { gui_embed_window_focus(w_, on); }
    void SetPointerThrough(bool on) override { gui_embed_window_set_pointer_through(w_, on); }
    bool HasFocus() override { return gui_embed_window_has_focus(w_); }
    bool TakeReleaseRequest() override { return gui_embed_window_take_release_request(w_); }
    bool TakeReservedChord(std::string *key, unsigned *mods) override {
        Str k = STR_INIT;
        if (key) str_set(&k, mepc::sv(*key));
        const bool r = gui_embed_window_take_reserved_chord(w_, &k, mods);
        if (key) *key = mepc::to_std(k);
        str_free(&k);
        return r;
    }
    bool RequestClose() override { return gui_embed_window_request_close(w_); }
    Snapshot Capture() override {
        GuiEmbedSnapshot s = GUI_EMBED_SNAPSHOT_INIT;
        gui_embed_window_capture(w_, &s);
        Snapshot o = FromC(s);
        gui_embed_snapshot_free(&s);
        return o;
    }
    std::string Title() override {
        Str t = STR_INIT;
        gui_embed_window_title(w_, &t);
        return mepc::take_std(t);
    }
    bool DrawnByMep() const override { return gui_embed_window_drawn_by_mep(w_); }
    const Snapshot *LiveFrame(uint64_t *version) override {
        // (`*version` is the window's to set, or to leave as it was.)
        uint64_t v = version ? *version : 0;
        const GuiEmbedSnapshot *f = gui_embed_window_live_frame(w_, &v);
        if (version) *version = v;
        if (!f) return nullptr;
        if (!live_valid_ || f != live_of_ || v != live_version_) {
            live_ = FromC(*f);
            live_of_ = f;
            live_version_ = v;
            live_valid_ = true;
        }
        return &live_;
    }
    void PointerMove(int x, int y) override { gui_embed_window_pointer_move(w_, x, y); }
    void PointerButton(int button, bool down) override { gui_embed_window_pointer_button(w_, button, down); }
    void Key(unsigned keysym, unsigned mods) override { gui_embed_window_key(w_, keysym, mods); }
    void Text(char32_t cp) override { gui_embed_window_text(w_, static_cast<uint32_t>(cp)); }
};

class CWebView final : public CWindowT<WebView> {
public:
    using CWindowT<WebView>::CWindowT;
    void Load(const std::string &target) override { gui_embed_web_view_load(w_, mepc::sv(target)); }
    void Back() override { gui_embed_web_view_back(w_); }
    void Forward() override { gui_embed_web_view_forward(w_); }
    void Reload() override { gui_embed_web_view_reload(w_); }
    void EditAddress() override { gui_embed_web_view_edit_address(w_); }
    std::string Url() override {
        Str u = STR_INIT;
        gui_embed_web_view_url(w_, &u);
        return mepc::take_std(u);
    }
    void SetTheme(const Theme &theme) override {
        const GuiEmbedTheme t = ToC(theme);
        gui_embed_web_view_set_theme(w_, &t);
    }
};

using CWindow = CWindowT<EmbeddedWindow>;

class CBackend final : public Backend {
public:
    explicit CBackend(GuiEmbedBackend *b) : b_(b) {}
    ~CBackend() override { gui_embed_backend_free(b_); }
    CBackend(const CBackend &) = delete;
    CBackend &operator=(const CBackend &) = delete;

    GuiEmbedBackend *Release() {
        GuiEmbedBackend *b = b_;
        b_ = nullptr;
        return b;
    }
    GuiEmbedBackend *get() const { return b_; }

    std::string Name() const override {
        Str n = STR_INIT;
        gui_embed_backend_name(b_, &n);
        return mepc::take_std(n);
    }
    bool Usable(std::string *why) const override {
        Str w = STR_INIT;
        if (why) str_set(&w, mepc::sv(*why));
        const bool r = gui_embed_backend_usable(b_, why ? &w : nullptr);
        if (why) *why = mepc::to_std(w);
        str_free(&w);
        return r;
    }
    std::vector<std::pair<std::string, std::string>> ChildEnv() override {
        StrList env = STRLIST_INIT;
        gui_embed_backend_child_env(b_, &env);
        std::vector<std::pair<std::string, std::string>> out;
        for (size_t k = 0; k + 1 < env.len; k += 2) out.emplace_back(mepc::to_std(env.items[k]), mepc::to_std(env.items[k + 1]));
        strlist_free(&env);
        return out;
    }
    void ChildStarted(int pid) override { gui_embed_backend_child_started(b_, pid); }
    void ChildEnded(int pid) override { gui_embed_backend_child_ended(b_, pid); }
    std::string WhyNoWindow() const override {
        Str w = STR_INIT;
        gui_embed_backend_why_no_window(b_, &w);
        return mepc::take_std(w);
    }
    bool PointerThroughOnly() const override { return gui_embed_backend_pointer_through_only(b_); }
    void NoteExistingWindows() override { gui_embed_backend_note_existing_windows(b_); }
    std::unique_ptr<EmbeddedWindow> Adopt(const std::vector<int> &pids, bool allow_unowned) override {
        return FromC(gui_embed_backend_adopt(b_, pids.data(), pids.size(), allow_unowned));
    }
    std::unique_ptr<EmbeddedWindow> AdoptHandoff(const std::vector<std::string> &executables, const std::vector<int> &own_pids) override {
        StrList exes = mepc::to_strlist(executables);
        GuiEmbedWindow *w = gui_embed_backend_adopt_handoff(b_, &exes, own_pids.data(), own_pids.size());
        strlist_free(&exes);
        return FromC(w);
    }
    std::string ResolveApplication(const std::string &name) const override {
        Str r = STR_INIT;
        gui_embed_backend_resolve_application(b_, mepc::sv(name), &r);
        return mepc::take_std(r);
    }
    void SetReservedChords(ReservedChords reserved) override {
        // (Kept here: the C backend holds only the pointer. Set before the
        // one it replaces goes, which nothing holds once this returns.)
        auto next = std::make_unique<ReservedChords>(std::move(reserved));
        gui_embed_backend_set_reserved_chords(b_, &CallReserved, next.get());
        reserved_ = std::move(next);
    }
    void Pump() override { gui_embed_backend_pump(b_); }
    void Flush() override { gui_embed_backend_flush(b_); }

    static bool CallReserved(void *ctx, const char *key, unsigned mods) {
        const auto *fn = static_cast<const ReservedChords *>(ctx);
        return *fn && (*fn)(key, mods);
    }

private:
    GuiEmbedBackend *b_;
    std::unique_ptr<ReservedChords> reserved_;
};

// --- C++ objects for C -------------------------------------------------------------

struct CxxWindow {
    GuiEmbedWindow base;
    EmbeddedWindow *obj;
    bool owned;
    GuiEmbedSnapshot live;
};

EmbeddedWindow *Obj(GuiEmbedWindow *self) { return reinterpret_cast<CxxWindow *>(self)->obj; }
WebView *Web(GuiEmbedWindow *self) { return static_cast<WebView *>(Obj(self)); }

void CxxWindowDestroy(GuiEmbedWindow *self) {
    auto *w = reinterpret_cast<CxxWindow *>(self);
    if (w->owned) delete w->obj;
    gui_embed_snapshot_free(&w->live);
    delete w;
}

const GuiEmbedWebViewOps kCxxWebOps = {
    [](GuiEmbedWindow *self, StrView target) { Web(self)->Load(mepc::to_std(target)); },
    [](GuiEmbedWindow *self) { Web(self)->Back(); },
    [](GuiEmbedWindow *self) { Web(self)->Forward(); },
    [](GuiEmbedWindow *self) { Web(self)->Reload(); },
    [](GuiEmbedWindow *self) { Web(self)->EditAddress(); },
    [](GuiEmbedWindow *self, Str *out) { str_append(out, mepc::sv(Web(self)->Url())); },
    [](GuiEmbedWindow *self, const GuiEmbedTheme *theme) { Web(self)->SetTheme(FromC(*theme)); },
};

#define MEP_CXX_WINDOW_OPS(web)                                                                                        \
    {                                                                                                                  \
        CxxWindowDestroy, [](GuiEmbedWindow *self) { return Obj(self)->Alive(); },                                    \
            [](GuiEmbedWindow *self, GuiEmbedRect full, GuiEmbedRect clip) { Obj(self)->Place(FromC(full), FromC(clip)); }, \
            [](GuiEmbedWindow *self) { Obj(self)->Hide(); }, [](GuiEmbedWindow *self, bool on) { Obj(self)->Focus(on); }, \
            [](GuiEmbedWindow *self, bool on) { Obj(self)->SetPointerThrough(on); },                                    \
            [](GuiEmbedWindow *self) { return Obj(self)->HasFocus(); },                                                 \
            [](GuiEmbedWindow *self) { return Obj(self)->TakeReleaseRequest(); },                                       \
            [](GuiEmbedWindow *self, Str *key, unsigned *mods) {                                                        \
                std::string k = key ? mepc::to_std(*key) : std::string();                                               \
                const bool r = Obj(self)->TakeReservedChord(key ? &k : nullptr, mods);                                  \
                if (key) str_set(key, mepc::sv(k));                                                                     \
                return r;                                                                                               \
            },                                                                                                          \
            [](GuiEmbedWindow *self) { return Obj(self)->RequestClose(); },                                             \
            [](GuiEmbedWindow *self, GuiEmbedSnapshot *out) { ToC(Obj(self)->Capture(), out); },                         \
            [](GuiEmbedWindow *self, Str *out) { str_append(out, mepc::sv(Obj(self)->Title())); },                      \
            [](GuiEmbedWindow *self) { return Obj(self)->DrawnByMep(); },                                               \
            [](GuiEmbedWindow *self, uint64_t *version) -> const GuiEmbedSnapshot * {                                   \
                const Snapshot *f = Obj(self)->LiveFrame(version);                                                      \
                if (!f) return nullptr;                                                                                 \
                auto *w = reinterpret_cast<CxxWindow *>(self);                                                          \
                ToC(*f, &w->live);                                                                                      \
                return &w->live;                                                                                        \
            },                                                                                                          \
            [](GuiEmbedWindow *self, int x, int y) { Obj(self)->PointerMove(x, y); },                                   \
            [](GuiEmbedWindow *self, int button, bool down) { Obj(self)->PointerButton(button, down); },                \
            [](GuiEmbedWindow *self, unsigned keysym, unsigned mods) { Obj(self)->Key(keysym, mods); },                 \
            [](GuiEmbedWindow *self, uint32_t cp) { Obj(self)->Text(static_cast<char32_t>(cp)); }, web                  \
    }

const GuiEmbedWindowOps kCxxWindowOps = MEP_CXX_WINDOW_OPS(nullptr);
const GuiEmbedWindowOps kCxxWebViewOps = MEP_CXX_WINDOW_OPS(&kCxxWebOps);
#undef MEP_CXX_WINDOW_OPS

bool IsCxxWindow(const GuiEmbedWindow *w) { return w->ops == &kCxxWindowOps || w->ops == &kCxxWebViewOps; }

GuiEmbedWindow *WrapCxx(EmbeddedWindow *obj, bool owned) {
    auto *w = new CxxWindow{};
    w->base.ops = dynamic_cast<WebView *>(obj) ? &kCxxWebViewOps : &kCxxWindowOps;
    w->obj = obj;
    w->owned = owned;
    w->live = GUI_EMBED_SNAPSHOT_INIT;
    return &w->base;
}

struct CxxBackend {
    GuiEmbedBackend base;
    Backend *obj;
    bool owned;
};

Backend *Obj(GuiEmbedBackend *self) { return reinterpret_cast<CxxBackend *>(self)->obj; }

std::vector<int> Pids(const int *pids, size_t n) { return n ? std::vector<int>(pids, pids + n) : std::vector<int>(); }

const GuiEmbedBackendOps kCxxBackendOps = {
    [](GuiEmbedBackend *self) {
        auto *b = reinterpret_cast<CxxBackend *>(self);
        if (b->owned) delete b->obj;
        delete b;
    },
    [](GuiEmbedBackend *self, Str *out) { str_append(out, mepc::sv(Obj(self)->Name())); },
    [](GuiEmbedBackend *self, Str *why) {
        std::string w = why ? mepc::to_std(*why) : std::string();
        const bool r = Obj(self)->Usable(why ? &w : nullptr);
        if (why) str_set(why, mepc::sv(w));
        return r;
    },
    [](GuiEmbedBackend *self, StrList *env) {
        for (const auto &kv : Obj(self)->ChildEnv()) {
            strlist_push(env, mepc::sv(kv.first));
            strlist_push(env, mepc::sv(kv.second));
        }
    },
    [](GuiEmbedBackend *self, int pid) { Obj(self)->ChildStarted(pid); },
    [](GuiEmbedBackend *self, int pid) { Obj(self)->ChildEnded(pid); },
    [](GuiEmbedBackend *self, Str *out) { str_append(out, mepc::sv(Obj(self)->WhyNoWindow())); },
    [](GuiEmbedBackend *self) { return Obj(self)->PointerThroughOnly(); },
    [](GuiEmbedBackend *self) { Obj(self)->NoteExistingWindows(); },
    [](GuiEmbedBackend *self, const int *pids, size_t n, bool allow_unowned) {
        return ToC(Obj(self)->Adopt(Pids(pids, n), allow_unowned));
    },
    [](GuiEmbedBackend *self, const StrList *exes, const int *own, size_t n) {
        return ToC(Obj(self)->AdoptHandoff(mepc::to_std(*exes), Pids(own, n)));
    },
    [](GuiEmbedBackend *self, StrView name, Str *out) { str_append(out, mepc::sv(Obj(self)->ResolveApplication(mepc::to_std(name)))); },
    [](GuiEmbedBackend *self, GuiEmbedChordFn reserved, void *ctx) {
        Obj(self)->SetReservedChords([reserved, ctx](const std::string &key, unsigned mods) {
            return reserved && reserved(ctx, key.c_str(), mods);
        });
    },
    [](GuiEmbedBackend *self) { Obj(self)->Pump(); },
    [](GuiEmbedBackend *self) { Obj(self)->Flush(); },
};

GuiEmbedBackend *WrapCxx(Backend *obj, bool owned) {
    auto *b = new CxxBackend{};
    b->base.ops = &kCxxBackendOps;
    b->obj = obj;
    b->owned = owned;
    return &b->base;
}

// The C++ object `w` stands for without taking it: the C++ window it wraps,
// else a non-owning wrapper kept in `holder`.
EmbeddedWindow *View(GuiEmbedWindow *w, std::unique_ptr<EmbeddedWindow> *holder) {
    holder->reset();
    if (!w) return nullptr;
    if (IsCxxWindow(w)) return Obj(w);
    if (gui_embed_window_is_web_view(w)) *holder = std::make_unique<CWebView>(w, false);
    else *holder = std::make_unique<CWindow>(w, false);
    return holder->get();
}

}  // namespace

std::unique_ptr<EmbeddedWindow> FromC(GuiEmbedWindow *w) {
    if (!w) return nullptr;
    if (IsCxxWindow(w)) {
        auto *cw = reinterpret_cast<CxxWindow *>(w);
        EmbeddedWindow *obj = cw->obj;
        cw->owned = false;
        gui_embed_window_free(w);
        return std::unique_ptr<EmbeddedWindow>(obj);
    }
    if (gui_embed_window_is_web_view(w)) return std::make_unique<CWebView>(w, true);
    return std::make_unique<CWindow>(w, true);
}

std::unique_ptr<Backend> FromC(GuiEmbedBackend *b) {
    if (!b) return nullptr;
    if (b->ops == &kCxxBackendOps) {
        auto *cb = reinterpret_cast<CxxBackend *>(b);
        Backend *obj = cb->obj;
        cb->owned = false;
        gui_embed_backend_free(b);
        return std::unique_ptr<Backend>(obj);
    }
    return std::make_unique<CBackend>(b);
}

GuiEmbedWindow *ToC(std::unique_ptr<EmbeddedWindow> w) {
    if (!w) return nullptr;
    if (auto *holder = dynamic_cast<CWindowHolder *>(w.get()); holder && holder->owned_) {
        holder->owned_ = false;
        return holder->w_;
    }
    return WrapCxx(w.release(), true);
}

GuiEmbedBackend *ToC(std::unique_ptr<Backend> b) {
    if (!b) return nullptr;
    if (auto *cb = dynamic_cast<CBackend *>(b.get())) return cb->Release();
    return WrapCxx(b.release(), true);
}

GuiEmbedBackend *UnwrapC(Backend &b) {
    auto *cb = dynamic_cast<CBackend *>(&b);
    return cb ? cb->get() : nullptr;
}

BackendRef::BackendRef(Backend &b) : c_(UnwrapC(b)) {
    if (!c_) {
        c_ = WrapCxx(&b, false);
        owned_ = true;
    }
}

BackendRef::~BackendRef() {
    if (owned_) gui_embed_backend_free(c_);
}

std::unique_ptr<WebView> CreateWebView(Backend &backend, void *native_window_handle, ReservedChords reserved, std::string *why) {
    // The view keeps the backend (X11: whose windows it adopts) and the
    // chords for as long as it lives: both go with its C++ wrapper.
    class OwningWebView final : public WebView {
    public:
        OwningWebView(std::unique_ptr<BackendRef> ref, std::unique_ptr<ReservedChords> chords)
            : ref_(std::move(ref)), chords_(std::move(chords)) {}
        ~OwningWebView() override { inner_.reset(); }
        bool Attach(GuiEmbedWindow *w) {
            if (!w) return false;
            inner_ = std::make_unique<CWebView>(w, true);
            return true;
        }
        bool Alive() override { return inner_->Alive(); }
        void Place(const Rect &full, const Rect &clip) override { inner_->Place(full, clip); }
        void Hide() override { inner_->Hide(); }
        void Focus(bool on) override { inner_->Focus(on); }
        void SetPointerThrough(bool on) override { inner_->SetPointerThrough(on); }
        bool HasFocus() override { return inner_->HasFocus(); }
        bool TakeReleaseRequest() override { return inner_->TakeReleaseRequest(); }
        bool TakeReservedChord(std::string *key, unsigned *mods) override { return inner_->TakeReservedChord(key, mods); }
        bool RequestClose() override { return inner_->RequestClose(); }
        Snapshot Capture() override { return inner_->Capture(); }
        std::string Title() override { return inner_->Title(); }
        bool DrawnByMep() const override { return inner_->DrawnByMep(); }
        const Snapshot *LiveFrame(uint64_t *version) override { return inner_->LiveFrame(version); }
        void PointerMove(int x, int y) override { inner_->PointerMove(x, y); }
        void PointerButton(int button, bool down) override { inner_->PointerButton(button, down); }
        void Key(unsigned keysym, unsigned mods) override { inner_->Key(keysym, mods); }
        void Text(char32_t cp) override { inner_->Text(cp); }
        void Load(const std::string &target) override { inner_->Load(target); }
        void Back() override { inner_->Back(); }
        void Forward() override { inner_->Forward(); }
        void Reload() override { inner_->Reload(); }
        void EditAddress() override { inner_->EditAddress(); }
        std::string Url() override { return inner_->Url(); }
        void SetTheme(const Theme &theme) override { inner_->SetTheme(theme); }

    private:
        std::unique_ptr<BackendRef> ref_;
        std::unique_ptr<ReservedChords> chords_;
        std::unique_ptr<CWebView> inner_;
    };

    auto ref = std::make_unique<BackendRef>(backend);
    auto chords = std::make_unique<ReservedChords>(std::move(reserved));
    Str w = STR_INIT;
    GuiEmbedBackend *c = ref->get();
    GuiEmbedChordFn fn = &CBackend::CallReserved;
    void *ctx = chords.get();
    GuiEmbedWindow *view = gui_embed_create_web_view(c, native_window_handle, fn, ctx, &w);
    if (!view) {
        if (why) *why = mepc::to_std(w);
        str_free(&w);
        return nullptr;
    }
    str_free(&w);
    auto out = std::make_unique<OwningWebView>(std::move(ref), std::move(chords));
    out->Attach(view);
    return out;
}

std::unique_ptr<Backend> CreateBackend(void *native_window_handle) { return FromC(gui_embed_create_backend(native_window_handle)); }

std::unique_ptr<Backend> CreateLayeredBackend(std::unique_ptr<Backend> first, std::unique_ptr<Backend> second) {
    return FromC(gui_embed_create_layered_backend(ToC(std::move(first)), ToC(std::move(second))));
}

std::unique_ptr<Backend> CreateUnsupportedBackend(std::string why) { return FromC(gui_embed_create_unsupported_backend(mepc::sv(why))); }

std::vector<int> ProcessTree(int pid) {
    GuiEmbedPids pids = {nullptr, 0, 0};
    gui_embed_process_tree(pid, &pids);
    std::vector<int> out = Pids(pids.items, pids.len);
    gui_embed_pids_free(&pids);
    return out;
}

bool SplitCommandLine(const std::string &line, std::vector<std::string> *words) {
    StrList w = STRLIST_INIT;
    const bool r = gui_embed_split_command_line(mepc::sv(line), &w);
    *words = mepc::to_std(w);
    strlist_free(&w);
    return r;
}

std::string FindProgram(const std::string &name) {
    Str out = STR_INIT;
    gui_embed_find_program(mepc::sv(name), &out);
    return mepc::take_std(out);
}

std::string ProcessExecutable(int pid) {
    Str out = STR_INIT;
    gui_embed_process_executable(pid, &out);
    return mepc::take_std(out);
}

std::vector<std::string> LauncherTargets(const std::string &path) {
    StrList out = STRLIST_INIT;
    gui_embed_launcher_targets(mepc::sv(path), &out);
    std::vector<std::string> v = mepc::to_std(out);
    strlist_free(&out);
    return v;
}

// --- EmbeddedApp --------------------------------------------------------------------

EmbeddedApp::EmbeddedApp(Backend &backend) : backend_(backend), app_(gui_embed_app_new(backend_.get())) {}

EmbeddedApp::~EmbeddedApp() {
    gui_embed_app_free(app_);
    app_ = nullptr;
}

bool EmbeddedApp::Start(const std::vector<std::string> &argv, const std::string &cwd, std::string *error) {
    std::vector<const char *> a;
    for (const std::string &s : argv) a.push_back(s.c_str());
    Str e = STR_INIT;
    if (error) str_set(&e, mepc::sv(*error));
    const bool r = gui_embed_app_start(app_, a.data(), a.size(), cwd.c_str(), error ? &e : nullptr);
    if (error) *error = mepc::to_std(e);
    str_free(&e);
    return r;
}

void EmbeddedApp::StartWindow(std::unique_ptr<EmbeddedWindow> window) {
    // The caller may hold on to the object it handed over (a web view it
    // goes on loading pages into), so the C++ object stays alive as this
    // app's view of the window for as long as the C one does.
    GuiEmbedWindow *c = nullptr;
    bool kept = false;
    if (auto *holder = dynamic_cast<CWindowHolder *>(window.get()); holder && holder->owned_) {
        holder->owned_ = false;  // the wrapper stays, owning nothing now
        c = holder->w_;
        view_ = std::move(window);
        view_of_ = c;
        kept = true;
    } else {
        c = ToC(std::move(window));  // (a C++ window: Window() is the object itself)
    }
    gui_embed_app_start_window(app_, c);
    if (kept) view_serial_ = gui_embed_app_window_serial(app_);
}

EmbeddedWindow *EmbeddedApp::Window() const {
    GuiEmbedWindow *w = gui_embed_app_window(app_);
    if (!w) return nullptr;
    if (IsCxxWindow(w)) return Obj(w);
    const uint64_t serial = gui_embed_app_window_serial(app_);
    if (!view_ || view_of_ != w || view_serial_ != serial) {
        View(w, &view_);
        view_of_ = w;
        view_serial_ = serial;
    }
    return view_.get();
}

void EmbeddedApp::SetHandoff(const std::string &executable) { gui_embed_app_set_handoff(app_, mepc::sv(executable)); }

const Snapshot *EmbeddedApp::LiveFrame(uint64_t *version) {
    // (`*version` is the window's to set, or to leave as it was.)
    uint64_t v = version ? *version : 0;
    const GuiEmbedSnapshot *f = gui_embed_app_live_frame(app_, &v);
    if (version) *version = v;
    if (!f) return nullptr;
    const uint64_t serial = gui_embed_app_window_serial(app_);
    if (f != live_of_ || v != live_version_ || serial != live_serial_) {
        live_ = FromC(*f);
        live_of_ = f;
        live_version_ = v;
        live_serial_ = serial;
    }
    return &live_;
}

bool EmbeddedApp::TakeReservedChord(std::string *key, unsigned *mods) {
    Str k = STR_INIT;
    if (key) str_set(&k, mepc::sv(*key));
    const bool r = gui_embed_app_take_reserved_chord(app_, &k, mods);
    if (key) *key = mepc::to_std(k);
    str_free(&k);
    return r;
}

const std::string &EmbeddedApp::Title() const {
    const Str *t = gui_embed_app_title(app_);
    if (mepc::view(*t) != title_) title_ = mepc::to_std(*t);
    return title_;
}

const Snapshot &EmbeddedApp::LastSnapshot() const {
    const uint64_t serial = gui_embed_app_snapshot_serial(app_);
    if (serial != snapshot_serial_) {
        snapshot_ = FromC(*gui_embed_app_last_snapshot(app_));
        snapshot_serial_ = serial;
    }
    return snapshot_;
}

void EmbeddedApp::SyncOutput() const {
    const uint64_t serial = gui_embed_app_output_serial(app_);
    if (serial == output_serial_) return;
    out_ = mepc::to_std(*gui_embed_app_stdout(app_));
    err_ = mepc::to_std(*gui_embed_app_stderr(app_));
    output_serial_ = serial;
}

const std::vector<std::string> &EmbeddedApp::Stdout() const {
    SyncOutput();
    return out_;
}

const std::vector<std::string> &EmbeddedApp::Stderr() const {
    SyncOutput();
    return err_;
}

}  // namespace mep::gui_embed
