#include "ui_html_internal.h"
#include "gfx/audio.h"

void HtmlCollectMediaNodes(const DomNode *node, HtmlConstNodeList *out) {
    if (!node) return;
    if (html_tag(node, "audio") || html_tag(node, "video")) array_push(out, node);
    for (size_t i = 0; i < node->children.len; i++)
        HtmlCollectMediaNodes(node->children.items[i], out);
    HtmlCollectMediaNodes(node->shadow_root, out);
}

static void release_absent(const HtmlConstNodeList *live) {
    for (size_t i = intmap_len(&g_html_media_playback); i > 0; i--) {
        uint64_t key = intmap_key_at(&g_html_media_playback, i - 1);
        size_t j = 0;
        while (j < live->len && (uintptr_t)live->items[j] != key)
            j++;
        if (j < live->len) continue;
        HtmlMediaPlayback old;
        intmap_remove(&g_html_media_playback, key, &old);
        if (old.loaded) gfx_unload_sound(old.sound);
    }
}
void ClearHtmlMediaPlayback(void) {
    HtmlConstNodeList empty = {0};
    release_absent(&empty);
    intmap_free(&g_html_media_playback);
}
void SyncHtmlMediaPlayback(void) {
    HtmlConstNodeList live = {0};
    EdIntList ids = ed_html_buffer_ids(&g_editor);
    for (size_t i = 0; i < ids.len; i++) {
        const HtmlSession *hs = ed_get_html(&g_editor, ids.items[i]);
        if (hs) HtmlCollectMediaNodes(hs->doc.root, &live);
    }
    array_free(&ids);
    release_absent(&live);
    for (size_t i = 0; i < live.len; i++) {
        const DomNode *node = live.items[i];
        if (node->media_ready_state < 4 || !node->media_source_path.len) continue;
        bool added = false;
        HtmlMediaPlayback *p = intmap_put(&g_html_media_playback, (uintptr_t)node, &added);
        if (added) *p = (HtmlMediaPlayback){0};
        if (p->failed) continue;
        if (!p->loaded) {
            if (!gfx_is_audio_device_ready()) gfx_init_audio_device();
            if (gfx_is_audio_device_ready()) p->sound = gfx_load_sound(str_cstr(&node->media_source_path));
            if (!p->sound.frameCount) {
                p->failed = true;
                continue;
            }
            p->loaded = true;
        }
        gfx_set_sound_volume(p->sound, node->media_muted ? 0 : (float)node->media_volume);
        if (!node->media_paused && !p->playing) {
            if (node->media_current_time <= 0 || !gfx_is_sound_playing(p->sound))
                gfx_play_sound(p->sound);
            else
                gfx_resume_sound(p->sound);
            p->playing = true;
        } else if (node->media_paused && p->playing) {
            gfx_pause_sound(p->sound);
            p->playing = false;
        }
    }
    array_free(&live);
}
