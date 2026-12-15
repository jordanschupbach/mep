#ifndef MEP_UI_MEDIA_H
#define MEP_UI_MEDIA_H

// Media panes and players: the video pane (a .mov's frames over a
// transport bar), a mepml \video(path) row drawn inside a document, the
// music player, the YouTube player pane, the status bar pill's
// miniplayer popup and the floating always-on-top viewer (with its keys).
// The GPU textures behind the pictures (video frames, inline clips,
// YouTube frames and result thumbnails) are cached here; the models are
// editor_video.h, editor_inline_video.h, editor_music.h and
// editor_youtube_state.h.

#include <stdbool.h>

#include "base/str.h"
#include "editor_music.h"
#include "editor_org_render.h"
#include "editor_video.h"
#include "editor_youtube_state.h"
#include "gfx/types.h"
#include "org_doc.h"

#ifdef __cplusplus
extern "C" {
#endif

// Height of the video pane's transport bar (play/pause button, scrub bar,
// status text) -- shared with DrawPane's own catch-all pane-focus click
// region, which must leave this strip alone.
#define UI_VIDEO_TRANSPORT_H 32.0f

/**
 * @brief Draws a mepml \video(path) row: the clip's frame letterboxed in the figure's box (a click
 * plays or pauses it) and a one-line transport bar under it (play/pause, a scrub bar that drags,
 * the time readout).
 * @param img The row's registry entry (its path resolved).
 * @param lay The row's layout (the picture's height plus one line for the bar).
 */
void ui_media_draw_inline_video_row(const OrgImageRender *img, const OrgImageLayout *lay, float text_x, float ly,
                                    int line_height, bool is_active);

/** @brief Draws a video pane: the current frame letterboxed above the transport bar. */
void ui_media_draw_video_pane(int pane_id, int buffer_id, VideoSession *sess, float x, float y, float w, float h,
                              bool is_active);

/** @brief Draws a music-player pane: the entry list above the transport bar. */
void ui_media_draw_music_pane(int pane_id, int buffer_id, MusicSession *sess, float x, float y, float w, float h,
                              bool is_active);

/** @brief Draws a YouTube-player pane: video, result list, transport bar, footer and key sheet. */
void ui_media_draw_youtube_pane(int pane_id, int buffer_id, YoutubeSession *sess, float x, float y, float w, float h,
                                bool is_active);

/** @brief Draws the status bar pill's miniplayer popup when it is open (and folds it up when the pill is gone). */
void ui_media_draw_youtube_miniplayer(void);

/** @brief Closes the floating viewer; playback itself is untouched. */
void ui_media_close_youtube_pip(void);

/** @brief Draws the floating always-on-top YouTube viewer when it is open. */
void ui_media_draw_youtube_pip(void);

/** @brief The floating viewer's keys, ahead of the editor's own input; true when this frame's input was consumed. */
bool ui_media_handle_youtube_pip_input(void);

/** @brief `s` for the ASCII chrome atlas: each run of non-ASCII bytes becomes one '?'. */
void ui_media_youtube_ui_text(StrView s, Str *out);

/** @brief `s` cut with "..." (byte by byte) to fit `max_w` at `font_size`; "" when max_w <= 0. */
void ui_media_youtube_fit_text(StrView s, float max_w, float font_size, Str *out);

#ifdef __cplusplus
}
#endif

#endif  // MEP_UI_MEDIA_H
