#include "editor.h"
#include "base/mem.h"
#include "editor_org_cards.h"
#include "editor_org.h"

OrgDocBlockPlayInput OrgBlockPlayInputOf(const OrgBlockCard *card) {
    OrgDocBlockPlayInput input = {.is_src = card->is_src, .closed = card->end_row >= 0, .lang = str_view(&card->lang)};
    // Local arguments follow inherited headers, so the last :eval wins.
    for (size_t i = 0; i < card->options.len; ++i) {
        const OrgBlockOption *opt = &card->options.items[i];
        if (sv_eq_cstr(str_view(&opt->key), "eval")) input.eval_arg = str_view(&opt->value);
    }
    return input;
}

BufferContentKey ed_content_key_of(EditorState *e, const BufferCore *buf) {
    BufferContentKey key = {0};
    key.epoch = e->change_epoch_;
    key.lines = buf->lines.len;
    for (size_t i = 0; i < key.lines; i++) key.bytes += buf->lines.items[i].len;
    key.filetype = LspFiletype(str_view(&buf->filename));
    return key;
}

static const OrgBlockCardList no_cards = {0};

const OrgBlockCardList *ed_org_block_cards(EditorState *e, int buffer_id) {
    if (buffer_id < 0 || (size_t)buffer_id >= e->buffers_.len) return &no_cards;
    BufferContentKey key = ed_content_key_of(e, ed_buffer_at(e, (size_t)buffer_id));
    if (sv_eq(str_view(&key.filetype), SV_LIT("mepml"))) {
        // MepmlScan already built these, so the frame loop can borrow them.
        buffer_content_key_free(&key);
        OrgBlockCardList **cards = intmap_get(&e->mepml_block_cards_, (uint64_t)buffer_id);
        return cards ? *cards : &no_cards;
    }
    ed_refresh_doc_sheets(e);
    bool rmd = IsMarkdownFiletype(str_view(&key.filetype)) && ed_is_rmd_notebook(e, buffer_id);
    bool added;
    OrgCardsCache **slot = intmap_put(&e->org_cards_cache_, (uint64_t)buffer_id, &added);
    if (added) {
        *slot = xmalloc(sizeof **slot);
        org_cards_cache_init(*slot);
    }
    OrgCardsCache *cache = *slot;
    if (buffer_content_key_equal(&cache->key, &key) && sv_eq(str_view(&cache->sheets), ed_doc_sheets_signature(e)) &&
        cache->theme == e->theme_epoch_ && cache->rmd_notebook == rmd) {
        buffer_content_key_free(&key);
        return &cache->cards;
    }
    org_block_card_list_copy(&cache->cards, ed_scan_org_block_cards(e, buffer_id));
    buffer_content_key_free(&cache->key);
    cache->key = key;
    // Styles may be resolved during the scan. Cache the resulting signature.
    str_set(&cache->sheets, ed_doc_sheets_signature(e));
    cache->theme = e->theme_epoch_;
    cache->rmd_notebook = rmd;
    return &cache->cards;
}

const OrgBlockCardList *ed_scan_org_block_cards(EditorState *e, int buffer_id) {
    OrgBlockCardList *out = &e->org_block_cards_;
    org_block_cards_free(out);
    if (buffer_id < 0 || (size_t)buffer_id >= e->buffers_.len) return out;
    const BufferCore *buf = ed_buffer_at(e, (size_t)buffer_id);
    Str ft = LspFiletype(str_view(&buf->filename));
    if (sv_eq(str_view(&ft), SV_LIT("mepml"))) {
        str_free(&ft);
        OrgBlockCardList **cards = intmap_get(&e->mepml_block_cards_, (uint64_t)buffer_id);
        if (cards) org_block_card_list_copy(out, *cards);
        return out;
    }
    bool md = IsMarkdownFiletype(str_view(&ft));
    str_free(&ft);
    StrView *lines = xmalloc(xmul(buf->lines.len, sizeof *lines));
    for (size_t i = 0; i < buf->lines.len; ++i) lines[i] = str_view(&buf->lines.items[i]);
    editor_org_scan_block_cards(e, lines, buf->lines.len, md ? EDITOR_CARDS_MARKDOWN : EDITOR_CARDS_ORG,
                                md && ed_is_rmd_notebook(e, buffer_id), out);
    free(lines);
    return out;
}

void ed_run_org_babel_block_at(EditorState *e, int begin_row) {
    if (begin_row < 0 || (size_t)begin_row >= ed_buf(e)->lines.len) return;
    // Keep the header concealed except in an empty block, where the next
    // row would be the closing marker and the parser would reject it.
    OrgSrcBlock block = ed_org_src_block_at(e, begin_row + 1);
    bool has_body = block.found && block.end_row - block.start_row > 1;
    editor_org_src_block_free(&block);
    ed_set_cursor_for_lua(e, has_body ? begin_row + 1 : begin_row, 0);
    ed_try_run_org_babel_at_cursor(e);
}
