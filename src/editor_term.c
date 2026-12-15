#include "editor_term.h"
#include "editor_state.h"
#include "gfx/input.h"
#include "platform_compat.h"

#include <inttypes.h>
#include "base/mem.h"
#include "base/array.h"
#include <stdlib.h>

#if !defined(__EMSCRIPTEN__) && !defined(_WIN32)
#include <pwd.h>
#include <unistd.h>
#endif

#if defined(__EMSCRIPTEN__)
#include <emscripten.h>
#include "json.h"
#else
#include "job.h"
#endif

#if defined(__EMSCRIPTEN__)
// `:terminal`/`:term` under wasm (see TerminalSpawn's wasm branch,
// Editor::TerminalWrite/TerminalResizeBackend/TerminalKillBackend,
// Editor::PollTerminals below): the wasm sandbox has no subprocess/PTY
// concept at all, so this tunnels through launcher/serve.ts's `/pty`
// WebSocket endpoint, which spawns the real process server-side. Unlike
// this file's other bridge calls (request/response HTTP, now synchronous
// XHR -- see the comment above mep_js_read_file for why), a WebSocket is
// long-lived and event-driven and can't be made synchronous the same way,
// so connecting is split into a start call plus a polled status call
// rather than one round trip:
//   - mep_js_pty_connect_start: opens the connection and sends the spawn
//     request, but returns the slot id immediately without waiting for
//     the server's ready/spawn_error response.
//   - mep_js_pty_connect_status: polled from Editor::PollTerminals (once/
//     frame, already-existing poll loop -- EditorTerminalSession::connecting)
//     until it reports ready or failed, mirroring how mep_js_pty_poll
//     below already drains output without blocking. This used to be one
//     EM_ASYNC_JS call that awaited a Promise across the open/ready round
//     trip -- the only async bridge call in this file -- but that meant
//     it was also the only thing requiring Asyncify to be linked at all,
//     and Asyncify's whole-program instrumentation is what caused the
//     leak described above mep_js_read_file. Splitting this one call
//     into start+poll let every EM_ASYNC_JS in this file go away.
//   - mep_js_pty_write/_resize: fire-and-forget sends (already fine pre-
//     connect: state.ws.readyState !== OPEN just no-ops until ready).
//   - mep_js_pty_poll + mep_js_pty_poll_len: drains whatever raw output
//     bytes have arrived since the last poll. Two calls instead of one
//     because PTY output is an arbitrary byte stream (may contain
//     embedded NULs) -- unlike every other bridge call here, it can't be
//     handed back as a null-terminated C string without risking silent
//     truncation, and EM_JS can only return one value.
//   - mep_js_pty_exited/_exit_code: whether the process has ended.
/**
 * @brief Opens a WebSocket to the launcher's `/pty` endpoint and sends the spawn request, without waiting for readiness (wasm build only).
 * @param payload_json_ptr UTF-8 JSON spawn-request payload to send once the socket opens.
 * @return The new PTY slot id (poll with mep_js_pty_connect_status), or -1 if the socket could not be created.
 */
EM_JS(int, mep_js_pty_connect_start, (const char *payload_json_ptr), {
    const payloadJson = UTF8ToString(payload_json_ptr);
    if (!window.__mepBridgeBase) {
        window.__mepLastPtyError = "no file bridge (not launched via `just run-wasm`)";
        return -1;
    }
    const wsBase = window.__mepBridgeBase.replace(/^http/, "ws");
    let ws;
    try {
        ws = new WebSocket(wsBase + "/pty");
    } catch (e) {
        window.__mepLastPtyError = String(e);
        return -1;
    }
    ws.binaryType = "arraybuffer";
    if (!window.__mepPtys) {
        window.__mepPtys = {};
        window.__mepPtyNextId = 1;
    }
    const id = window.__mepPtyNextId++;
    // connectStatus: 0 = still connecting, 1 = ready, -1 = failed --
    // mep_js_pty_connect_status() below reads this each frame.
    const state = { ws, queue: [], exited: false, exitCode: -1, connectStatus: 0 };
    window.__mepPtys[id] = state;
    ws.onopen = () => {
        ws.send(payloadJson);
    };
    ws.onmessage = (ev) => {
        if (typeof ev.data === "string") {
            try {
                const msg = JSON.parse(ev.data);
                if (msg.type === "ready") {
                    if (state.connectStatus === 0) state.connectStatus = 1;
                } else if (msg.type === "spawn_error") {
                    if (state.connectStatus === 0) {
                        state.connectStatus = -1;
                        window.__mepLastPtyError = msg.error;
                    }
                } else if (msg.type === "exit") {
                    state.exited = true;
                    state.exitCode = msg.code;
                }
            } catch (e) {
                // malformed control message -- ignore
            }
        } else {
            state.queue.push(new Uint8Array(ev.data));
        }
    };
    ws.onerror = () => {
        if (state.connectStatus === 0) {
            state.connectStatus = -1;
            window.__mepLastPtyError = "WebSocket connection to the `/pty` bridge failed";
        }
    };
    ws.onclose = () => {
        state.exited = true;
    };
    return id;
})

/**
 * @brief Polls whether a PTY connection started by mep_js_pty_connect_start has become ready or failed (wasm build only).
 * @param id The PTY slot id returned by mep_js_pty_connect_start.
 * @return 0 while still connecting, 1 once ready, or -1 if the slot is unknown or the connection failed.
 */
EM_JS(int, mep_js_pty_connect_status, (int id), {
    const state = window.__mepPtys && window.__mepPtys[id];
    if (!state) return -1;
    if (state.connectStatus === -1) delete window.__mepPtys[id];
    return state.connectStatus;
})

// Set by mep_js_pty_connect whenever it resolves to -1 -- read once, right
// after, for a status message more useful than a generic "failed."
/**
 * @brief Retrieves the error message from the most recent failed PTY connect attempt (wasm build only).
 * @return A malloc'd C string with the error message (or "unknown error" if none was recorded); caller must free().
 */
EM_JS(char *, mep_js_pty_last_error, (void), {
    const text = window.__mepLastPtyError || "unknown error";
    const len = lengthBytesUTF8(text) + 1;
    const ptr = _malloc(len);
    stringToUTF8(text, ptr, len);
    return ptr;
})

/**
 * @brief Sends raw bytes to a connected PTY's WebSocket; a no-op if the socket isn't open yet (wasm build only).
 * @param id The PTY slot id.
 * @param bytes_ptr Pointer to the raw bytes to send.
 * @param len Number of bytes to send.
 */
EM_JS(void, mep_js_pty_write, (int id, const char *bytes_ptr, int len), {
    const state = window.__mepPtys && window.__mepPtys[id];
    if (!state || state.ws.readyState !== WebSocket.OPEN) return;
    state.ws.send(HEAPU8.slice(bytes_ptr, bytes_ptr + len));
})

/**
 * @brief Sends a terminal resize message to a connected PTY's WebSocket; a no-op if the socket isn't open yet (wasm build only).
 * @param id The PTY slot id.
 * @param cols The new column count.
 * @param rows The new row count.
 */
EM_JS(void, mep_js_pty_resize, (int id, int cols, int rows), {
    const state = window.__mepPtys && window.__mepPtys[id];
    if (!state || state.ws.readyState !== WebSocket.OPEN) return;
    state.ws.send(JSON.stringify({ type: "resize", cols, rows }));
})

/**
 * @brief Closes a PTY's WebSocket and discards its tracked state (wasm build only).
 * @param id The PTY slot id to close.
 */
EM_JS(void, mep_js_pty_close, (int id), {
    const state = window.__mepPtys && window.__mepPtys[id];
    if (!state) return;
    try {
        state.ws.close();
    } catch (e) {
        // already closed
    }
    delete window.__mepPtys[id];
})

// Returns a malloc'd raw-byte buffer (NOT a C string) or 0 if nothing has
// arrived since the last poll; byte count is fetched right after via
// mep_js_pty_poll_len(), before any other mep_js_pty_* call.
/**
 * @brief Drains and merges any raw output bytes a PTY has received since the last poll (wasm build only).
 * @param id The PTY slot id to poll.
 * @return A malloc'd raw byte buffer (not a null-terminated string; length is read separately via mep_js_pty_poll_len), or 0 if nothing has arrived; caller must free() a non-zero result.
 */
EM_JS(char *, mep_js_pty_poll, (int id), {
    const state = window.__mepPtys && window.__mepPtys[id];
    if (!state || state.queue.length === 0) {
        window.__mepLastPtyPollLen = 0;
        return 0;
    }
    let total = 0;
    for (const chunk of state.queue) total += chunk.length;
    const merged = new Uint8Array(total);
    let off = 0;
    for (const chunk of state.queue) {
        merged.set(chunk, off);
        off += chunk.length;
    }
    state.queue = [];
    const ptr = _malloc(total);
    HEAPU8.set(merged, ptr);
    window.__mepLastPtyPollLen = total;
    return ptr;
})

/**
 * @brief Returns the byte length of the buffer most recently returned by mep_js_pty_poll (wasm build only).
 * @return The number of bytes in the last poll's buffer, or 0 if none.
 */
EM_JS(int, mep_js_pty_poll_len, (void), { return window.__mepLastPtyPollLen || 0; })

/**
 * @brief Checks whether a PTY's process has exited (or its slot no longer exists) (wasm build only).
 * @param id The PTY slot id to check.
 * @return 1 if the process has exited or the slot is unknown, 0 if it is still running.
 */
EM_JS(int, mep_js_pty_exited, (int id), {
    const state = window.__mepPtys && window.__mepPtys[id];
    return !state || state.exited ? 1 : 0;
})

/**
 * @brief Retrieves the exit code of a PTY's process, if it has exited (wasm build only).
 * @param id The PTY slot id to check.
 * @return The process exit code, or -1 if the slot is unknown or the process hasn't exited.
 */
EM_JS(int, mep_js_pty_exit_code, (int id), {
    const state = window.__mepPtys && window.__mepPtys[id];
    return state ? state.exitCode : -1;
})
#endif

void editor_term_encode_key(Str *out, GfxKey key, int codepoint, bool ctrl, bool shift, bool app_mode) {
    if (codepoint > 0) {
        char bytes[4];
        uint32_t cp = (uint32_t)codepoint;
        size_t count = utf8_encode(cp, bytes);
        str_append_n(out, bytes, count);
        return;
    }
    if (ctrl && key >= GFX_KEY_A && key <= GFX_KEY_Z) {
        str_push(out, (char)(1 + (key - GFX_KEY_A)));
        return;
    }
    const char *sequence;
    switch (key) {
        case GFX_KEY_ESCAPE:
            sequence = "\x1b";
            break;
        case GFX_KEY_ENTER:
        case GFX_KEY_KP_ENTER:
            sequence = "\r";
            break;
        case GFX_KEY_BACKSPACE:
            sequence = "\x7f";
            break;
        case GFX_KEY_TAB:
            // Shift+Tab is CBT (Cursor Backward Tabulation, CSI Z) in
            // every xterm-class terminal -- a distinct byte sequence
            // from plain Tab (0x09), not the same byte with a
            // modifier flag the child could inspect. Previously this
            // sent a plain "\t" regardless of shift, so any program
            // relying on Shift+Tab as its own binding (readline's
            // reverse completion, or Claude Code's own "shift+tab to
            // cycle" modes, reported broken here) saw indistinguishable
            // plain-Tab input and could never react to it.
            sequence = shift ? "\x1b[Z" : "\t";
            break;
        case GFX_KEY_UP:
            sequence = app_mode ? "\x1bOA" : "\x1b[A";
            break;
        case GFX_KEY_DOWN:
            sequence = app_mode ? "\x1bOB" : "\x1b[B";
            break;
        case GFX_KEY_RIGHT:
            sequence = app_mode ? "\x1bOC" : "\x1b[C";
            break;
        case GFX_KEY_LEFT:
            sequence = app_mode ? "\x1bOD" : "\x1b[D";
            break;
        case GFX_KEY_HOME:
            sequence = app_mode ? "\x1bOH" : "\x1b[H";
            break;
        case GFX_KEY_END:
            sequence = app_mode ? "\x1bOF" : "\x1b[F";
            break;
        case GFX_KEY_PAGE_UP:
            sequence = "\x1b[5~";
            break;
        case GFX_KEY_PAGE_DOWN:
            sequence = "\x1b[6~";
            break;
        case GFX_KEY_DELETE:
            sequence = "\x1b[3~";
            break;
        case GFX_KEY_INSERT:
            sequence = "\x1b[2~";
            break;
        default:
            return;
    }
    str_append_cstr(out, sequence);
}

static char legacy_coordinate(int coordinate) {
    return coordinate >= 222 ? (char)255 : (char)(coordinate + 33);
}

void editor_term_encode_mouse(Str *out, int button, int col, int row, bool pressed, bool motion, bool sgr) {
    if (col < 0) col = 0;
    if (row < 0) row = 0;
    int64_t cb = (int64_t)button + (motion ? 32 : 0);
    if (sgr) {
        str_appendf(out, "\x1b[<%" PRId64 ";%" PRId64 ";%" PRId64 "%c",
                    cb, (int64_t)col + 1, (int64_t)row + 1, pressed ? 'M' : 'm');
    } else {
        // Legacy input has 1-based coordinates offset by 32 and reports
        // releases with the bottom two button bits set.
        int64_t reported = pressed ? cb : ((cb & ~INT64_C(3)) | INT64_C(3));
        str_append_cstr(out, "\x1b[M");
        str_push(out, (char)(32 + reported));
        str_push(out, legacy_coordinate(col));
        str_push(out, legacy_coordinate(row));
    }
}

void editor_term_encode_paste(Str *out, StrView text, bool bracketed) {
    if (bracketed) str_append_cstr(out, "\x1b[200~");
    size_t body = out->len;
    str_append(out, text);
    for (size_t i = body; i < out->len; i++)
        if (out->ptr[i] == '\n') out->ptr[i] = '\r';
    if (bracketed) str_append_cstr(out, "\x1b[201~");
}

static unsigned char color_ramp(int component) {
    return (unsigned char)(component == 0 ? 0 : component * 40 + 55);
}

ThemeColor editor_term_resolve_color(const EditorState *editor, const VTermColor *c, bool is_fg) {
    static const ThemeColor kAnsi16[16] = {
        {0, 0, 0, 255},       {205, 49, 49, 255},   {13, 188, 121, 255}, {229, 229, 16, 255},
        {36, 114, 200, 255},  {188, 63, 188, 255},  {17, 168, 205, 255}, {229, 229, 229, 255},
        {102, 102, 102, 255}, {241, 76, 76, 255},   {35, 209, 139, 255}, {245, 245, 67, 255},
        {59, 142, 234, 255},  {214, 112, 214, 255}, {41, 184, 219, 255}, {255, 255, 255, 255},
    };
    switch (c->kind) {
        case VTERM_COLOR_DEFAULT: {
            ThemeColor tc = {0, 0, 0, 255};
            editor_theme_resolve(editor, is_fg ? SV_LIT("Normal") : SV_LIT("NormalBg"), &tc);
            return tc;
        }
        case VTERM_COLOR_RGB:
            return (ThemeColor){c->r, c->g, c->b, 255};
        case VTERM_COLOR_INDEXED:
        default: {
            int idx = c->index;
            if (idx < 16) return kAnsi16[idx];
            if (idx < 232) {
                int n = idx - 16;
                int r = n / 36, g = (n / 6) % 6, b = n % 6;
                return (ThemeColor){color_ramp(r), color_ramp(g), color_ramp(b), 255};
            }
            unsigned char v = (unsigned char)(8 + (idx - 232) * 10);
            return (ThemeColor){v, v, v, 255};
        }
    }
}

// The coordinates index the combined scrollback and visible screen.
void editor_term_copy_selection(Str *out, const Vt *terminal, int start_row, int start_col, int end_row, int end_col) {
    if (start_row > end_row || (start_row == end_row && start_col > end_col)) {
        int row = start_row, col = start_col;
        start_row = end_row;
        start_col = end_col;
        end_row = row;
        end_col = col;
    }

    int scrollback = vt_scrollback_lines(terminal), cols = vt_cols(terminal);
    for (int64_t row = start_row; row <= end_row; row++) {
        int first = row == start_row && start_col > 0 ? start_col : 0;
        int last = row == end_row && end_col < cols ? end_col : cols - 1;
        if (row != start_row) str_push(out, '\n');
        size_t line_start = out->len;
        if (row >= 0) {
            for (int col = first; col <= last; col++) {
                const VTermCell *cell = row < scrollback ? vt_scrollback_at(terminal, (int)row, col) :
                                                           vt_at(terminal, (int)row - scrollback, col);
                if (cell->width) str_append_cstr(out, cell->ch[0] ? cell->ch : " ");
            }
        }
        size_t trimmed = out->len;
        while (trimmed > line_start && out->ptr[trimmed - 1] == ' ') trimmed--;
        str_truncate(out, trimmed);
    }
}

void editor_term_session_init(EditorTerminalSession *session) {
    *session = (EditorTerminalSession){0};
    run_timer_init(&session->run_timer);
}

void editor_term_session_free(EditorTerminalSession *session) {
    if (session->vterm) vt_free(session->vterm);
    str_free(&session->title);
    run_timer_free(&session->run_timer);
    session->vterm = NULL;
}

void editor_term_session_move(EditorTerminalSession *target, EditorTerminalSession *source) {
    if (target == source) return;
    editor_term_session_free(target);
    *target = *source;
    editor_term_session_init(source);
}

StrView editor_term_session_title(const EditorTerminalSession *session) {
    StrView title = session->vterm ? vt_title(session->vterm) : (StrView){0};
    return title.len ? title : str_view(&session->title);
}

void editor_term_set_grid(EditorTerminalSession *session, float x, float y, float w, float h, int cols, int rows) {
    session->grid_x = x;
    session->grid_y = y;
    session->cell_w = w;
    session->cell_h = h;
    session->grid_cols = cols;
    session->grid_rows = rows;
}

// The selection is anchored in combined scrollback and grid coordinates.
static int combined_row(const EditorTerminalSession *session, int row) {
    return vt_scrollback_lines(session->vterm) - session->scroll_offset + row;
}

void editor_term_selection_press(EditorTerminalSession *session, int col, int row) {
    if (!session->vterm) return;
    session->sel_active = true;
    session->sel_anchor_row = session->sel_head_row = combined_row(session, row);
    session->sel_anchor_col = session->sel_head_col = col;
}

void editor_term_selection_drag(EditorTerminalSession *session, int col, int row) {
    if (!session->vterm || !session->sel_active) return;
    session->sel_head_row = combined_row(session, row);
    session->sel_head_col = col;
}

bool editor_term_selection_release(EditorTerminalSession *session) {
    if (!session->sel_active) return false;
    // Clicking without dragging drops the selection quietly.
    if (session->sel_anchor_row == session->sel_head_row && session->sel_anchor_col == session->sel_head_col) {
        session->sel_active = false;
        return false;
    }
    return true;
}

bool editor_term_selection_text(const EditorTerminalSession *session, Str *out) {
    if (!session || !session->vterm || !session->sel_active) return false;
    editor_term_copy_selection(out, session->vterm, session->sel_anchor_row, session->sel_anchor_col,
                               session->sel_head_row, session->sel_head_col);
    return true;
}

VtMouseTracking editor_term_mouse_tracking(const EditorTerminalSession *session) {
    return session && session->vterm ? vt_mouse_tracking(session->vterm) : VT_MOUSE_OFF;
}

bool editor_term_timer_start(EditorTerminalSession *session, double now, StrView label) {
#ifdef __EMSCRIPTEN__
    (void)session;
    (void)now;
    (void)label;
    return false;
#else
    if (!session || session->exited || job_manager_pty_foreground_busy(session->job_id) < 0) return false;
    run_timer_start(&session->run_timer, now, label);
    return true;
#endif
}

void editor_term_timer_clear(EditorTerminalSession *session) {
    if (session) run_timer_clear(&session->run_timer);
}

double editor_term_timer_elapsed(const EditorTerminalSession *session, double now) {
    return session && run_timer_active(&session->run_timer) ? run_timer_elapsed(&session->run_timer, now) : 0.0;
}

bool editor_term_any_timer_active(const EditorState *editor) {
    const size_t count = editor_term_count(editor);
    for (size_t i = 0; i < count; ++i) {
        if (run_timer_active(&editor_term_at(editor, i)->run_timer)) return true;
    }
    return false;
}

void editor_term_timer_update(EditorState *editor, EditorTerminalSession *session, double now, int busy) {
    if (!run_timer_update(&session->run_timer, now, busy)) return;
    double duration = session->run_timer.duration;
    if (duration < 0) {
        editor_status_set(editor, SV_LIT("Run finished (too quick to time)"));
    } else {
        Str status = str_from(SV_LIT("Run finished in "));
        run_timer_format_duration(&status, duration, true);
        editor_status_set(editor, str_view(&status));
        str_free(&status);
    }
}

void editor_term_timer_text(const EditorTerminalSession *session, double now, Str *out, bool *running) {
    bool active = session && run_timer_active(&session->run_timer);
    if (running) *running = active;
    if (active) {
        run_timer_format_duration(out, run_timer_elapsed(&session->run_timer, now), false);
    } else if (session && session->run_timer.state == RUN_TIMER_DONE) {
        if (session->run_timer.duration < 0) str_append_cstr(out, "done");
        else run_timer_format_duration(out, session->run_timer.duration, true);
    }
}

EditorTerminalSession *editor_term_find(const EditorState *editor, int buffer_id) {
    EditorTerminalSession **slot = intmap_get(&editor->terminals_, (uint64_t)buffer_id);
    return slot ? *slot : NULL;
}

EditorTerminalSession *editor_term_at(const EditorState *editor, size_t index) {
    EditorTerminalSession **slot = intmap_value_at(&editor->terminals_, index);
    return *slot;
}

size_t editor_term_count(const EditorState *editor) { return intmap_len(&editor->terminals_); }

void editor_term_store(EditorState *editor, EditorTerminalSession *session) {
    IntMap *map = &editor->terminals_;
    if (!map->core.value_size) intmap_init(map, sizeof(EditorTerminalSession *));
    bool added;
    EditorTerminalSession **slot = intmap_put(map, (uint64_t)session->buffer_id, &added);
    if (added) {
        *slot = xmalloc(sizeof **slot);
        editor_term_session_init(*slot);
    }
    editor_term_session_move(*slot, session);
}

void editor_term_remove(EditorState *editor, int buffer_id) {
    EditorTerminalSession *session;
    if (intmap_remove(&editor->terminals_, (uint64_t)buffer_id, &session)) {
        editor_term_session_free(session);
        free(session);
    }
}

void editor_term_free_all(EditorState *editor) {
    for (size_t i = 0; i < editor_term_count(editor); i++) {
        EditorTerminalSession *session = editor_term_at(editor, i);
        editor_term_session_free(session);
        free(session);
    }
    intmap_free(&editor->terminals_);
}

static bool forwards_key(GfxKey key, bool ctrl) {
    if (ctrl && key >= GFX_KEY_A && key <= GFX_KEY_Z) return true;
    switch (key) {
        case GFX_KEY_ESCAPE: case GFX_KEY_ENTER: case GFX_KEY_KP_ENTER:
        case GFX_KEY_BACKSPACE: case GFX_KEY_TAB: case GFX_KEY_UP: case GFX_KEY_DOWN:
        case GFX_KEY_LEFT: case GFX_KEY_RIGHT: case GFX_KEY_HOME: case GFX_KEY_END:
        case GFX_KEY_PAGE_UP: case GFX_KEY_PAGE_DOWN: case GFX_KEY_DELETE: case GFX_KEY_INSERT:
            return true;
        default: return false;
    }
}

static EditorTermInput terminal_typing(EditorTerminalSession *session) {
    session->scroll_offset = 0;
    session->sel_active = false;
    return session->exited ? EDITOR_TERM_IGNORE : EDITOR_TERM_SEND;
}

EditorTermInput editor_term_key_input(EditorState *editor, EditorTerminalSession *session,
                                     GfxKey key, bool ctrl, bool shift, bool *flush_chord) {
    *flush_chord = false;
    if (editor->terminal_pending_ctrl_bs_) {
        editor->terminal_pending_ctrl_bs_ = false;
        if (key == GFX_KEY_N && ctrl) return EDITOR_TERM_NORMAL;
        *flush_chord = !session->exited;
    }
    if (key == GFX_KEY_BACKSLASH && ctrl) {
        editor->terminal_pending_ctrl_bs_ = true;
        return EDITOR_TERM_IGNORE;
    }
    if (key == GFX_KEY_V && ctrl && shift) return EDITOR_TERM_PASTE;
    if (shift && (key == GFX_KEY_PAGE_UP || key == GFX_KEY_PAGE_DOWN) && session->vterm) {
        int rows = vt_rows(session->vterm);
        if (key == GFX_KEY_PAGE_UP) {
            int max_scroll = vt_scrollback_lines(session->vterm);
            int64_t next = (int64_t)session->scroll_offset + rows;
            session->scroll_offset = next < max_scroll ? (int)next : max_scroll;
        } else {
            session->scroll_offset = session->scroll_offset > rows ? session->scroll_offset - rows : 0;
        }
        return EDITOR_TERM_IGNORE;
    }
    return forwards_key(key, ctrl) ? terminal_typing(session) : EDITOR_TERM_IGNORE;
}

EditorTermInput editor_term_text_input(EditorTerminalSession *session, int codepoint, bool embedded) {
    // Tab arrives through the key queue as well.
    if (codepoint <= 0 || codepoint == '\t') return EDITOR_TERM_IGNORE;
    if (session->sel_active && codepoint == 'y' && !embedded) return EDITOR_TERM_YANK;
    return terminal_typing(session);
}

static Project *active_project(const EditorState *editor) {
    return &editor->projects_.items[editor->active_project_];
}

static Workspace *active_workspace(const Project *project) {
    return &project->workspaces.items[project->active_workspace];
}

static Tab *active_tab(const EditorState *editor) {
    const Workspace *workspace = active_workspace(active_project(editor));
    return &workspace->tabs.items[workspace->active_tab];
}

#ifndef __EMSCRIPTEN__

typedef struct EditorTermJob {
    EditorState *editor;
    int buffer_id;
    int job_id;
} EditorTermJob;

static EditorTerminalSession *job_session(const EditorTermJob *job) {
    EditorTerminalSession *session = editor_term_find(job->editor, job->buffer_id);
    return session && session->job_id == job->job_id ? session : NULL;
}

static void terminal_job_output(void *context, StrView chunk) {
    EditorTermJob *job = context;
    EditorTerminalSession *session = job_session(job);
    if (!session || !session->vterm) return;
    Str reply = STR_INIT;
    vt_feed(session->vterm, chunk.ptr, chunk.len, &reply);
    if (vt_queries_osc_default_colors(session->vterm)) session->ignore_ansi_backgrounds = true;
    if (reply.len) job_manager_write_stdin(job->job_id, str_view(&reply));
    str_free(&reply);
}

static bool terminal_job_visible(void *context) {
    const EditorTermJob *job = context;
    // A replaced session must still drain its old job so its exit can be reaped.
    return !job_session(job) || editor_split_find_buffer(active_tab(job->editor)->root, job->buffer_id) >= 0;
}

static void terminal_job_exit(void *context, int code) {
    EditorTerminalSession *session = job_session(context);
    if (session) {
        session->exited = true;
        session->exit_code = code;
    }
}

void editor_term_spawn_native(EditorState *editor, EditorTerminalSession *session,
                              const char *const *argv, size_t argc, StrView agent_socket) {
    const Project *project = active_project(editor);
    const Workspace *workspace = active_workspace(project);
    EditorTermJob *job = xmalloc(sizeof *job);
    *job = (EditorTermJob){editor, session->buffer_id, 0};
    JobCallbacks callbacks = {
        .on_exit = terminal_job_exit,
        .on_stdout_raw = terminal_job_output,
        .should_poll_raw = terminal_job_visible,
        .max_raw_bytes_per_poll = 128u * 1024u,
        .max_raw_newlines_per_poll = 3000,
        .ctx = job,
        .ctx_free = free,
    };
    // Keep workspace and project labels distinct from the MEP_PROJECT startup override.
    Str buffer = STR_INIT;
    str_appendf(&buffer, "%d", session->buffer_id);
    StrView env[] = {SV_LIT("TERM"), SV_LIT("xterm-256color"), SV_LIT("COLORTERM"), SV_LIT("truecolor"),
                     SV_LIT("MEP_WORKSPACE_NAME"), str_view(&workspace->name),
                     SV_LIT("MEP_PROJECT_NAME"), str_view(&project->name),
                     SV_LIT("MEP_TERMINAL_BUFFER"), str_view(&buffer), SV_LIT("MEP_AGENT_SOCKET"), agent_socket};
    session->job_id = job_manager_spawn(argv, argc, str_cstr(&workspace->root), &callbacks, true, env, agent_socket.len ? 6 : 5, false);
    job->job_id = session->job_id;
    str_free(&buffer);

    if (!session->job_id || job_manager_spawn_failed(session->job_id)) {
        session->exited = true;
        session->exit_code = -1;
        editor_status_set(editor, SV_LIT("Failed to start terminal"));
    }
}
#endif

void editor_term_write(const EditorTerminalSession *session, StrView bytes) {
    if (session->job_id <= 0) return;
#if defined(__EMSCRIPTEN__)
    mep_js_pty_write(session->job_id, bytes.ptr, (int)bytes.len);
#else
    job_manager_write_stdin(session->job_id, bytes);
#endif
}

void editor_term_resize_backend(const EditorTerminalSession *session, int cols, int rows) {
    if (session->job_id <= 0) return;
#if defined(__EMSCRIPTEN__)
    mep_js_pty_resize(session->job_id, cols, rows);
#else
    job_manager_resize_pty(session->job_id, cols, rows);
#endif
}

#if defined(__EMSCRIPTEN__)
static void remote_start_failed(EditorState *editor, EditorTerminalSession *session) {
    session->exited = true;
    session->exit_code = -1;
    char *error = mep_js_pty_last_error();
    Str message = str_from(SV_LIT("Failed to start terminal: "));
    str_append_cstr(&message, error);
    editor_status_set(editor, str_view(&message));
    str_free(&message);
    free(error);
}

void editor_term_spawn_remote(EditorState *editor, EditorTerminalSession *session,
                              const char *const *argv, size_t argc) {
    JsonValue payload = {0};
    JsonValue *args = json_object_set(&payload, SV_LIT("cmd"));
    json_set_array(args);
    for (size_t i = 0; i < argc; i++)
        json_set_string(json_array_push(args), sv_from_cstr(argv[i]));
    // A bare shell has no local tty from which to infer interactivity.
    if (argc == 1) json_set_string(json_array_push(args), SV_LIT("-i"));
    Str encoded = STR_INIT;
    json_dump(&encoded, &payload);
    session->job_id = mep_js_pty_connect_start(str_cstr(&encoded));
    str_free(&encoded);
    json_free(&payload);

    if (session->job_id <= 0) remote_start_failed(editor, session);
    else session->connecting = true;
}

void editor_term_poll_remote(EditorState *editor) {
    for (size_t i = 0; i < editor_term_count(editor); i++) {
        EditorTerminalSession *session = editor_term_at(editor, i);
        if (session->job_id <= 0 || session->exited) continue;
        if (session->connecting) {
            int status = mep_js_pty_connect_status(session->job_id);
            if (status == 0) continue;
            session->connecting = false;
            if (status < 0) {
                remote_start_failed(editor, session);
                continue;
            }
        }

        char *bytes = mep_js_pty_poll(session->job_id);
        int len = mep_js_pty_poll_len();
        if (bytes && len > 0 && session->vterm) {
            Str reply = STR_INIT;
            vt_feed(session->vterm, bytes, (size_t)len, &reply);
            if (reply.len) editor_term_write(session, str_view(&reply));
            str_free(&reply);
        }
        free(bytes);
        if (mep_js_pty_exited(session->job_id)) {
            session->exited = true;
            session->exit_code = mep_js_pty_exit_code(session->job_id);
        }
    }
}
#endif

static int snapshot_clamp(int value, int upper) {
    return value < 0 ? 0 : value > upper ? upper : value;
}

static bool same_rgb(ThemeColor a, ThemeColor b) {
    return a.r == b.r && a.g == b.g && a.b == b.b;
}

static void snapshot_row(const EditorState *editor, const Vt *terminal, int scrollback, int row,
                         int cols, ThemeColor default_fg, ThemeColor *colors, EditorTermSnapshot *out) {
    Str text = STR_INIT;
    str_reserve(&text, (size_t)cols);
    for (int col = 0; col < cols; col++) {
        const VTermCell *cell = row < scrollback ? vt_scrollback_at(terminal, row, col) :
                                                  vt_at(terminal, row - scrollback, col);
        str_append_cstr(&text, cell->ch[0] ? cell->ch : " ");
        ThemeColor fg = editor_term_resolve_color(editor, cell->reverse ? &cell->bg : &cell->fg, true);
        if (cell->faint) {
            fg.r /= 2;
            fg.g /= 2;
            fg.b /= 2;
        }
        colors[col] = fg;
    }
    // Each trimmed ASCII space corresponds to one terminal column, even
    // when the earlier glyphs take more than one byte.
    int visible = cols;
    size_t end = text.len;
    while (end && text.ptr[end - 1] == ' ') {
        --end;
        --visible;
    }
    str_truncate(&text, end);
    array_push(&out->lines, text);
    for (int begin = 0; begin < visible;) {
        int next = begin + 1;
        while (next < visible && same_rgb(colors[begin], colors[next])) next++;
        if (!same_rgb(colors[begin], default_fg)) {
            EditorTermColorRun run = {row, begin, next, colors[begin]};
            array_push(&out->colors, run);
        }
        begin = next;
    }
}

void editor_term_snapshot(const EditorState *editor, const EditorTerminalSession *session,
                          EditorTermSnapshot *out) {
    const Vt *terminal = session->vterm;
    if (!terminal) {
        strlist_push_cstr(&out->lines, "");
        return;
    }

    int scrollback = vt_scrollback_lines(terminal);
    int rows = vt_rows(terminal), cols = vt_cols(terminal);
    ThemeColor default_fg = {0, 0, 0, 255};
    editor_theme_resolve(editor, SV_LIT("Normal"), &default_fg);
    ThemeColor *colors = xmalloc(xmul((size_t)cols, sizeof *colors));
    for (int row = 0; row < scrollback + rows; row++)
        snapshot_row(editor, terminal, scrollback, row, cols, default_fg, colors, out);
    free(colors);

    out->cursor_row = snapshot_clamp(scrollback + vt_cursor_row(terminal), (int)out->lines.len - 1);
    // Keep the cursor's own line even when the unused grid below it is blank.
    while (out->lines.len > (size_t)out->cursor_row + 1 && !out->lines.items[out->lines.len - 1].len)
        str_free(&out->lines.items[--out->lines.len]);
    out->cursor_col = snapshot_clamp(vt_cursor_col(terminal), (int)out->lines.items[out->cursor_row].len);
    out->scroll_row = snapshot_clamp(scrollback - session->scroll_offset, (int)out->lines.len - 1);
    // Keep the cursor in view when entering Normal mode from scrollback.
    if (out->cursor_row >= out->scroll_row + rows) {
        out->cursor_row = out->scroll_row;
        out->cursor_col = snapshot_clamp(out->cursor_col, (int)out->lines.items[out->cursor_row].len);
    }
}

void editor_term_snapshot_free(EditorTermSnapshot *snapshot) {
    strlist_free(&snapshot->lines);
    array_free(&snapshot->colors);
    *snapshot = (EditorTermSnapshot){0};
}

static void send_input(const EditorTerminalSession *session, GfxKey key, int codepoint, bool ctrl, bool shift) {
    Str bytes = STR_INIT;
    editor_term_encode_key(&bytes, key, codepoint, ctrl, shift,
                           session->vterm && vt_application_cursor_keys(session->vterm));
    if (bytes.len) editor_term_write(session, str_view(&bytes));
    str_free(&bytes);
}

void editor_term_handle_input(EditorState *editor, EditorTermEmbeddedFn embedded_session,
                              EditorTermActionFn dispatch, void *context) {
    EditorTerminalSession *session = NULL;
    const bool embedded = editor->mepml_term_focus_ >= 0;
    if (embedded) {
        session = embedded_session(context, editor->mepml_term_focus_);
        if (!session || session->exited) {
            editor->mepml_term_focus_ = -1;
            editor->mode_ = EDITOR_MODE_NORMAL;
            return;
        }
    } else {
        const Tab *tab = active_tab(editor);
        const SplitNode *node = editor->float_node_ ? editor->float_node_ : editor_split_find(tab->root, tab->active_pane_id);
        if (node) session = editor_term_find(editor, node->pane.buffer_id);
    }
    if (session) editor_term_input_frame(editor, session, embedded, dispatch, context);
    else editor->mode_ = EDITOR_MODE_NORMAL;
}

void editor_term_input_frame(EditorState *editor, EditorTerminalSession *session, bool embedded,
                             EditorTermActionFn dispatch, void *context) {
    bool ctrl = gfx_is_key_down(GFX_KEY_LEFT_CONTROL) || gfx_is_key_down(GFX_KEY_RIGHT_CONTROL);
    bool shift = gfx_is_key_down(GFX_KEY_LEFT_SHIFT) || gfx_is_key_down(GFX_KEY_RIGHT_SHIFT);
    for (GfxKey key = gfx_get_key_pressed(); key != GFX_KEY_NONE; key = gfx_get_key_pressed()) {
        bool flush_chord;
        EditorTermInput action = editor_term_key_input(editor, session, key, ctrl, shift, &flush_chord);
        if (flush_chord) editor_term_write(session, SV_LIT("\x1c"));
        if (action == EDITOR_TERM_NORMAL) {
            if (embedded) {
                editor->mepml_term_focus_ = -1;
                editor->mode_ = EDITOR_MODE_NORMAL;
            } else {
                dispatch(context, session, action);
            }
            return;
        }
        if (action == EDITOR_TERM_PASTE) dispatch(context, session, action);
        if (action == EDITOR_TERM_SEND) send_input(session, key, 0, ctrl, shift);
    }

    if (!session->exited) {
        static const GfxKey repeat_keys[] = {GFX_KEY_BACKSPACE, GFX_KEY_UP, GFX_KEY_DOWN, GFX_KEY_LEFT, GFX_KEY_RIGHT};
        // The initial press is already in the key queue.
        for (size_t i = 0; i < sizeof repeat_keys / sizeof repeat_keys[0]; i++) {
            GfxKey key = repeat_keys[i];
            if (gfx_is_key_pressed_repeat(key) && !gfx_is_key_pressed(key))
                send_input(session, key, 0, false, false);
        }
    }

    for (int cp = gfx_get_char_pressed(); cp > 0; cp = gfx_get_char_pressed()) {
        EditorTermInput action = editor_term_text_input(session, cp, embedded);
        if (action == EDITOR_TERM_YANK) {
            dispatch(context, session, action);
            session->sel_active = false;
        }
        if (action == EDITOR_TERM_SEND) send_input(session, GFX_KEY_NONE, cp, false, false);
    }
}

void editor_term_poll(EditorState *editor, double now) {
#if defined(__EMSCRIPTEN__)
    (void)now;
    editor_term_poll_remote(editor);
#else
    for (size_t i = 0; i < editor_term_count(editor); i++) {
        EditorTerminalSession *session = editor_term_at(editor, i);
        if (!run_timer_active(&session->run_timer)) continue;
        int busy = session->exited ? -1 : job_manager_pty_foreground_busy(session->job_id);
        editor_term_timer_update(editor, session, now, busy);
    }
#endif
}

int editor_term_paste(EditorTerminalSession *session, StrView text, bool clipboard) {
    if (!session || session->exited) return -1;
    if (clipboard && !text.len) return 0;
    session->scroll_offset = 0;
    if (clipboard) session->sel_active = false;
    bool bracketed = session->vterm && vt_bracketed_paste(session->vterm);
    Str bytes = STR_INIT;
    editor_term_encode_paste(&bytes, text, bracketed);
    editor_term_write(session, str_view(&bytes));
    str_free(&bytes);
    return bracketed ? 1 : 0;
}

void editor_term_resize(EditorTerminalSession *session, int rows, int cols) {
    if (!session || (session->last_rows == rows && session->last_cols == cols)) return;
    session->last_rows = rows;
    session->last_cols = cols;
    if (session->vterm) vt_resize(session->vterm, rows, cols);
    if (!session->exited) editor_term_resize_backend(session, cols, rows);
}

void editor_term_scroll(EditorTerminalSession *session, int steps) {
    if (!session || !session->vterm || !steps) return;
    int64_t offset = (int64_t)session->scroll_offset + steps;
    int max_offset = vt_scrollback_lines(session->vterm);
    session->scroll_offset = offset < 0 ? 0 : offset > max_offset ? max_offset : (int)offset;
}

void editor_term_send_mouse(const EditorTerminalSession *session, int button, int col, int row, bool pressed, bool motion) {
    if (!session->vterm || vt_mouse_tracking(session->vterm) == VT_MOUSE_OFF) return;
    Str bytes = STR_INIT;
    editor_term_encode_mouse(&bytes, button, col, row, pressed, motion, vt_mouse_sgr(session->vterm));
    editor_term_write(session, str_view(&bytes));
    str_free(&bytes);
}

static bool terminal_has_other_buffer(const EditorState *editor, int except, const EditorTermReapOps *ops,
                                      void *context) {
    for (size_t i = 0; i < editor->buffers_.len; ++i) {
        const int id = (int)i;
        if (id == except) continue;
        const BufferCore *buffer = ops->buffer_at(context, id);
        if (!buffer || buffer->deleted || buffer->unlisted) continue;

        const EditorTerminalSession *session = editor_term_find(editor, id);
        if (session) {
            if (!session->exited) return true;
            continue;
        }
        // A blank, unmodified scratch buffer does not keep the editor open.
        if (buffer->filename.len || buffer->modified || buffer->lines.len > 1 ||
            (buffer->lines.len == 1 && buffer->lines.items[0].len)) return true;
    }
    return false;
}

void editor_term_reap(EditorState *editor, const EditorTermReapOps *ops, void *context) {
    ARRAY(int) dead = ARRAY_INIT;
    for (size_t i = 0; i < editor_term_count(editor); i++) {
        const EditorTerminalSession *session = editor_term_at(editor, i);
        if (session->exited) array_push(&dead, session->buffer_id);
    }
    // Deleting a buffer can remove its session as well as alter the pane tree.
    for (size_t i = 0; i < dead.len; i++) {
        int buffer = dead.items[i];
        const BufferCore *core = ops->buffer_at(context, buffer);
        const bool live = core && !core->deleted;
        if (live && !terminal_has_other_buffer(editor, buffer, ops, context)) {
            editor->should_quit_ = true;
            break;
        }
#ifndef __EMSCRIPTEN__
        const EditorTerminalSession *session = editor_term_find(editor, buffer);
        if (session && session->job_id > 0) job_manager_kill(session->job_id);
#endif
        if (live) ops->delete_buffer(context, buffer);
        editor_term_remove(editor, buffer);
    }
    array_free(&dead);
}

void editor_term_shell_argv(StrView command, StrList *argv) {
#if defined(_WIN32)
    const char *shell = NULL;
    const char *const powershell[] = {"pwsh.exe", "powershell.exe"};
    for (size_t i = 0; i < sizeof powershell / sizeof powershell[0]; i++) {
        if (platform_program_on_path(powershell[i])) {
            shell = powershell[i];
            break;
        }
    }
    bool use_powershell = shell != NULL;
    if (!shell) {
        shell = getenv("COMSPEC");
        if (!shell || !*shell) shell = "cmd.exe";
    }
    strlist_push_cstr(argv, shell);
    if (command.len) {
        if (use_powershell) strlist_push_cstr(argv, "-Command");
        else {
            strlist_push_cstr(argv, "/d");
            strlist_push_cstr(argv, "/s");
            strlist_push_cstr(argv, "/c");
        }
    }
#else
    const char *shell = NULL;
#if !defined(__EMSCRIPTEN__)
    // Prefer the login shell over SHELL, which build environments may
    // set to a non-interactive shell without readline support.
    const struct passwd *user = getpwuid(getuid());
    if (user && user->pw_shell && *user->pw_shell) shell = user->pw_shell;
#endif
    if (!shell) shell = getenv("SHELL");
    strlist_push_cstr(argv, shell && *shell ? shell : "/bin/sh");
    if (command.len) strlist_push_cstr(argv, "-c");
#endif
    if (command.len) strlist_push(argv, command);
}

static bool is_codex_command(StrView command) {
    size_t slash = sv_rfind_char(command, '/');
    StrView name = slash == SV_NPOS ? command : sv_tail(command, slash + 1);
    return sv_eq_cstr(name, "codex") || sv_starts_with(name, SV_LIT("codex "));
}

void editor_term_prepare(EditorState *editor, EditorTerminalSession *session,
                         int buffer_id, StrView program, StrView title) {
    session->buffer_id = buffer_id;
    str_set(&session->title, title.len ? title : program);
    session->ignore_ansi_backgrounds = is_codex_command(program) || is_codex_command(str_view(&session->title));
    // The pane sets the real cell count on the first draw.
    if (session->vterm) vt_free(session->vterm);
    session->vterm = vt_new(24, 80);
    ThemeColor fg = {0, 0, 0, 255}, bg = fg;
    editor_theme_resolve(editor, SV_LIT("Normal"), &fg);
    editor_theme_resolve(editor, SV_LIT("NormalBg"), &bg);
    vt_set_osc_default_colors(session->vterm, (VTermColor){VTERM_COLOR_RGB, 0, fg.r, fg.g, fg.b},
                           (VTermColor){VTERM_COLOR_RGB, 0, bg.r, bg.g, bg.b});
}

void editor_term_activate(EditorState *editor, EditorTerminalSession *session) {
    editor_term_store(editor, session);
    editor->mode_ = EDITOR_MODE_TERMINAL;
}

void editor_term_enter_normal(EditorState *editor, EditorTerminalSession *session,
                              BufferCore *buffer, Pane *pane, int color_ns) {
    session->sel_active = false;
    editor_buffer_undo_reset(buffer, false);
    buffer->mark_mask = 0;
    buffer->modified = false;
    editor_decorations_remove(&buffer->decorations, color_ns);

    EditorTermSnapshot snapshot = {0};
    editor_term_snapshot(editor, session, &snapshot);
    editor_buffer_lines_splice(&buffer->lines, 0, buffer->lines.len, &snapshot.lines);
    for (size_t i = 0; i < snapshot.colors.len; ++i) {
        const EditorTermColorRun *run = &snapshot.colors.items[i];
        Decoration decoration;
        editor_decoration_init(&decoration);
        decoration.row = run->row;
        decoration.col_start = run->begin;
        decoration.col_end = run->end;
        decoration.has_fg_color = true;
        decoration.fg_color = run->foreground;
        editor_buffer_add_decoration(buffer, color_ns, &decoration);
    }
    pane->cursor = (CursorPos){snapshot.cursor_row, snapshot.cursor_col};
    pane->scroll_row = snapshot.scroll_row;
    // Let the first Normal-mode frame correct the viewport in one step.
    pane->scroll_follow_last_cursor_row = -1;
    editor_term_snapshot_free(&snapshot);
    editor->mode_ = EDITOR_MODE_NORMAL;
}

void editor_term_open(EditorState *editor, const char *const *argv, size_t argc, StrView program, StrView title,
                      const EditorTermOpenOps *ops, void *context) {
    if (!argc) {
        editor_status_set(editor, SV_LIT("Failed to start terminal: empty command"));
        return;
    }
    const Tab *tab = active_tab(editor);
    SplitNode *node = editor_split_find(tab->root, tab->active_pane_id);
    if (!node) return;

    const int buffer_id = ops->create_buffer(context);
    if (buffer_id < 0) return;
    editor_pane_replace_buffer(&node->pane, buffer_id);

    EditorTerminalSession session;
    editor_term_session_init(&session);
    editor_term_prepare(editor, &session, buffer_id, program, title);
    ops->spawn(context, &session, argv, argc);
    editor_term_activate(editor, &session);
}

void editor_term_open_shell(EditorState *editor, StrView command, const EditorTermOpenOps *ops, void *context) {
    StrList shell = STRLIST_INIT;
    editor_term_shell_argv(command, &shell);
    const char **argv = xmalloc(shell.len * sizeof *argv);
    for (size_t i = 0; i < shell.len; ++i) argv[i] = str_cstr(&shell.items[i]);
    editor_term_open(editor, argv, shell.len, str_view(&shell.items[0]), command, ops, context);
    free(argv);
    strlist_free(&shell);
}
